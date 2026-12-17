/*
 * Native macOS fullscreen lifecycle for Wine windows.
 * WineForge-Internal: fullscreen/native-window-v1.
 *
 * Copyright (C) 2026 Radim Vesely for WineForge
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

#include "config.h"
#import <objc/runtime.h>
#import "cocoa_app.h"
#import "cocoa_window.h"
#import "cocoa_fullscreen.h"

/* Keep Win32 fullscreen intent separate from AppKit transition state. */
@interface WineDarwinFullscreenState : NSObject
{
@public
    BOOL requested, managed, transitioning, failed, suppressed, suspended;
    BOOL restoreResizable;
    NSWindowCollectionBehavior restoreFullscreenBehavior;
    /* MetalSharp: a window with a title bar (NativeFullscreenCaptioned), and what it fills in full screen */
    BOOL captioned;
    NSRect fullscreenFrame;
    NSTimeInterval fillStart;
    int fillCount;
}
@end
@implementation WineDarwinFullscreenState
@end

/* App presentation belongs only to the active managed fullscreen window. */
@interface WineDarwinFullscreenPresentation : NSObject
{
    NSApplicationPresentationOptions savedOptions;
    NSWindow *owner;
    BOOL owned, failed;
    BOOL observingOptions, settingOptions, updateQueued;
    NSTimeInterval burstStart;
    int burstCount;
}
+ (instancetype) sharedController;
- (void) update;
@end

static char presentation_options_context;

int macdrv_cocoa_fullscreen_available(void)
{
    if (!native_fullscreen) return FALSE;
#ifdef MAC_OS_VERSION_27_0
    if (@available(macOS 27.0, *)) return TRUE;
#endif
    return FALSE;
}

static WineDarwinFullscreenState *fullscreen_state(NSWindow *window, BOOL create)
{
    static char state_key;
    WineDarwinFullscreenState *state;

    if (!macdrv_cocoa_fullscreen_available()) return nil;
    state = objc_getAssociatedObject(window, &state_key);
    if (!state && create)
    {
        state = [[[WineDarwinFullscreenState alloc] init] autorelease];
        objc_setAssociatedObject(window, &state_key, state, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
        [WineDarwinFullscreenPresentation sharedController];
    }
    return state;
}

BOOL macdrv_cocoa_fullscreen_managed(NSWindow *window)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    return state && state->managed;
}

@implementation WineDarwinFullscreenPresentation

+ (instancetype) sharedController
{
    static WineDarwinFullscreenPresentation *controller;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ controller = [[self alloc] init]; });
    return controller;
}

- (id) init
{
    self = [super init];
    if (self && macdrv_cocoa_fullscreen_available())
    {
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        for (NSString *name in @[NSApplicationDidBecomeActiveNotification, NSWindowDidBecomeKeyNotification,
                                NSWindowDidDeminiaturizeNotification, NSWindowDidChangeOcclusionStateNotification])
            [center addObserver:self selector:@selector(activated:) name:name object:nil];
        [center addObserver:self selector:@selector(suspended:) name:NSApplicationWillResignActiveNotification object:nil];
        [center addObserver:self selector:@selector(suspended:) name:NSWindowDidResignKeyNotification object:nil];
        [center addObserver:self selector:@selector(closing:) name:NSWindowWillCloseNotification object:nil];
        [[[NSWorkspace sharedWorkspace] notificationCenter] addObserver:self selector:@selector(activated:)
                                                                 name:NSWorkspaceActiveSpaceDidChangeNotification object:nil];
        [NSApp addObserver:self forKeyPath:@"currentSystemPresentationOptions" options:0
                   context:&presentation_options_context];
        observingOptions = YES;
    }
    return self;
}

- (void) dealloc
{
    if (observingOptions)
        [NSApp removeObserver:self forKeyPath:@"currentSystemPresentationOptions" context:&presentation_options_context];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:self];
    [owner release];
    [super dealloc];
}

- (void) setOptions:(NSApplicationPresentationOptions)options
{
    settingOptions = YES;
    @try { NSApp.presentationOptions = options; }
    @finally { settingOptions = NO; }
}

- (void) observeValueForKeyPath:(NSString*)path ofObject:(id)object
                       change:(NSDictionary*)change context:(void*)context
{
    if (context != &presentation_options_context)
    {
        [super observeValueForKeyPath:path ofObject:object change:change context:context];
        return;
    }
    if (settingOptions || updateQueued || !NSApp.active) return;
    updateQueued = YES;
    dispatch_async(dispatch_get_main_queue(), ^{
        updateQueued = NO;
        [self update];
    });
}

- (BOOL) restore
{
    if (!owned) return YES;
    @try
    {
        [self setOptions:savedOptions];
        owned = NO;
        [owner release];
        owner = nil;
        return YES;
    }
    @catch (NSException *exception)
    {
        NSLog(@"Wine fullscreen presentation restore failed: %@", exception.reason);
        return NO;
    }
}

- (void) update
{
    NSWindow *window = NSApp.keyWindow;
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    BOOL eligible = NSApp.active && state && state->managed && !state->transitioning && !state->failed &&
                    window.visible && window.onActiveSpace && !window.miniaturized &&
                    (window.styleMask & NSWindowStyleMaskFullScreen);
    if (!eligible)
    {
        [self restore];
        failed = NO;
        return;
    }
    if (failed) return;
    if (owned && owner != window && ![self restore]) return;
    if (!owned)
    {
        savedOptions = NSApp.presentationOptions;
        owner = [window retain];
        owned = YES;
    }
    @try
    {
        NSApplicationPresentationOptions options = macdrv_cocoa_fullscreen_options(window, savedOptions);
        /* MetalSharp: apply the options when what this app asks for differs, not whenever the system's current
         * options differ: macOS doesn't always take them (while focus moves between apps, say), and setting them
         * notifies this observer again, which looped on the main thread and could hang the display. As a last
         * resort, stop after many changes in a second until the window's state changes. */
        if (NSApp.presentationOptions != options)
        {
            NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
            if (now - burstStart > 1.0)
            {
                burstStart = now;
                burstCount = 0;
            }
            if (++burstCount > 20)
            {
                failed = YES;
                NSLog(@"Wine fullscreen presentation: macOS keeps changing the options; leaving them");
                return;
            }
            [self setOptions:options];
        }
    }
    @catch (NSException *exception)
    {
        [self restore];
        failed = YES;
        NSLog(@"Wine fullscreen presentation rejected: %@", exception.reason);
    }
}

- (void) activated:(NSNotification*)notification
{
    macdrv_cocoa_fullscreen_reconcile(NSApp.keyWindow);
    [self update];
    dispatch_async(dispatch_get_main_queue(), ^{
        macdrv_cocoa_fullscreen_reconcile(NSApp.keyWindow);
        [self update];
    });
}

- (void) suspended:(NSNotification*)notification
{
    if (notification.object == NSApp || notification.object == owner) [self restore];
}

- (void) closing:(NSNotification*)notification
{
    if (notification.object == owner) [self restore];
}

@end

NSRect macdrv_cocoa_fullscreen_confinement(NSWindow *window, NSRect requested)
{
    NSRect screen;

    if (!macdrv_cocoa_fullscreen_managed(window) ||
        !(window.styleMask & NSWindowStyleMaskFullScreen) || !window.screen)
        return requested;

    screen = [window convertRectFromScreen:window.screen.frame];
    if (!NSContainsRect(requested, screen) || NSWidth(screen) <= 4 || NSHeight(screen) <= 4)
        return requested;

    /* Avoid the exact screen boundary for full-monitor confinement. */
    return NSIntersectionRect(requested, NSInsetRect(screen, 2, 2));
}

NSUInteger macdrv_cocoa_fullscreen_style(NSWindow *window, NSUInteger style)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    if (state && state->managed)
    {
        state->restoreResizable = !!(style & NSWindowStyleMaskResizable);
        style |= NSWindowStyleMaskResizable;
    }
    return style;
}

/* MetalSharp: lift the size limits that keep a window of a fixed size at it; its next resize sets them again */
static void lift_size_limits(NSWindow *window)
{
    [window setContentMinSize:NSZeroSize];
    [window setContentMaxSize:NSMakeSize(FLT_MAX, FLT_MAX)];
}

/* MetalSharp: a captioned window's program goes on placing it as a window, with room for the caption, while it is
 * in full screen. Have it fill the screen again, unless the program won't have it. */
static void fill_screen(NSWindow *window, WineDarwinFullscreenState *state)
{
    NSTimeInterval now;

    if (!state->captioned || !state->managed || NSIsEmptyRect(state->fullscreenFrame) ||
        NSEqualRects(window.frame, state->fullscreenFrame)) return;
    now = [NSDate timeIntervalSinceReferenceDate];
    if (now - state->fillStart > 2.0)
    {
        state->fillStart = now;
        state->fillCount = 0;
    }
    if (++state->fillCount > 5) return;
    lift_size_limits(window);
    [window setFrame:state->fullscreenFrame display:YES];
}

void macdrv_cocoa_fullscreen_reconcile(NSWindow *window)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    BOOL native = !!(window.styleMask & NSWindowStyleMaskFullScreen);
    if (!state || state->transitioning || state->failed) return;

    /* MetalSharp: a window in a virtual desktop's frame stays in the desktop. Native fullscreen would take it to a
     * Space of its own at the screen's size, out of the frame and the letterbox (WINEMAC_DESKTOP_FRAME=fullscreen),
     * at a Win32 position outside the desktop. Wine's own fullscreen keeps it in the frame. */
    if (!state->requested || macdrv_desktop_frame_shown())
    {
        if (native && state->managed)
        {
            state->transitioning = TRUE;
            [window toggleFullScreen:nil];
        }
        return;
    }
    if (native) fill_screen(window, state);
    if (native || state->suppressed || !NSApp.active || !window.keyWindow || !window.visible ||
        !window.onActiveSpace || window.miniaturized || window.parentWindow ||
        window.styleMask & (NSWindowStyleMaskUtilityWindow | NSWindowStyleMaskNonactivatingPanel)) return;

    state->restoreResizable = !!(window.styleMask & NSWindowStyleMaskResizable);
    state->restoreFullscreenBehavior = window.collectionBehavior &
        (NSWindowCollectionBehaviorFullScreenAuxiliary | NSWindowCollectionBehaviorFullScreenPrimary);
    state->suspended = FALSE;
    state->managed = TRUE;
    state->transitioning = TRUE;
    [[WineApplicationController sharedController] adjustWindowLevels];
    [window setStyleMask:window.styleMask | NSWindowStyleMaskResizable];
    [window setCollectionBehavior:(window.collectionBehavior & ~NSWindowCollectionBehaviorFullScreenAuxiliary) |
                                 NSWindowCollectionBehaviorFullScreenPrimary];
    if (state->captioned) lift_size_limits(window);
    [window toggleFullScreen:nil];
}

void macdrv_set_window_native_fullscreen(WineWindow *window, int requested)
{
    if (!macdrv_cocoa_fullscreen_available()) return;
    OnMainThreadAsync(^{
        WineDarwinFullscreenState *state = fullscreen_state(window, requested);
        if (!state) return;
        if (state->requested != !!requested)
        {
            state->requested = !!requested;
            state->failed = FALSE;
            state->suppressed = FALSE;
        }
        state->captioned = requested == MACDRV_FULLSCREEN_CAPTIONED;
        macdrv_cocoa_fullscreen_reconcile(window);
        [[WineDarwinFullscreenPresentation sharedController] update];
    });
}

void macdrv_cocoa_fullscreen_transition(NSWindow *window, BOOL entering, BOOL complete, BOOL failed)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    if (!state || !state->managed) return;
    state->transitioning = !complete;
    if (!complete)
    {
        [[WineDarwinFullscreenPresentation sharedController] update];
        return;
    }
    state->failed = failed;
    state->fullscreenFrame = entering && !failed ? window.frame : NSZeroRect;
    if ((!entering && !failed) || (entering && failed))
    {
        state->managed = FALSE;
        [[WineApplicationController sharedController] adjustWindowLevels];
        /* Wine temporarily closes a native window while hiding it. That is
         * not a user request to leave fullscreen when it is shown again. */
        state->suppressed = state->requested && !state->suspended;
        if (!state->restoreResizable)
            [window setStyleMask:window.styleMask & ~NSWindowStyleMaskResizable];
        [window setCollectionBehavior:(window.collectionBehavior & ~(NSWindowCollectionBehaviorFullScreenPrimary |
                                     NSWindowCollectionBehaviorFullScreenAuxiliary)) | state->restoreFullscreenBehavior];
    }
    [[WineDarwinFullscreenPresentation sharedController] update];
    dispatch_async(dispatch_get_main_queue(), ^{
        macdrv_cocoa_fullscreen_reconcile(window);
        [[WineDarwinFullscreenPresentation sharedController] update];
    });
}

void macdrv_cocoa_fullscreen_will_hide(NSWindow *window)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    if (state && state->managed) state->suspended = TRUE;
}

void macdrv_cocoa_fullscreen_close(NSWindow *window)
{
    WineDarwinFullscreenState *state = fullscreen_state(window, NO);
    if (!state) return;
    state->requested = FALSE;
    state->failed = TRUE;
    state->managed = FALSE;
    [[WineDarwinFullscreenPresentation sharedController] update];
}

NSApplicationPresentationOptions macdrv_cocoa_fullscreen_options(NSWindow *window,
                                                                NSApplicationPresentationOptions proposed)
{
    if (!macdrv_cocoa_fullscreen_managed(window)) return proposed;
    proposed &= ~(NSApplicationPresentationAutoHideDock | NSApplicationPresentationAutoHideMenuBar |
                  NSApplicationPresentationAutoHideToolbar);
#ifdef MAC_OS_VERSION_27_0
    if (@available(macOS 27.0, *))
        proposed |= NSApplicationPresentationDisableScreenCornerInteractions;
#endif
    return proposed | NSApplicationPresentationHideDock | NSApplicationPresentationHideMenuBar;
}
