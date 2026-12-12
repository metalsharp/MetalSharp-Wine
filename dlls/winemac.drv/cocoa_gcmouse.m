/*
 * MACDRV GameController mouse support
 *
 * Copyright 2026 Elvin Hayatov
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

#import <AppKit/AppKit.h>
#import <GameController/GameController.h>
#include <os/lock.h>

#include "macdrv_cocoa.h"
#import "cocoa_app.h"
#import "cocoa_event.h"
#import "cocoa_window.h"

#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"


static NSMutableSet *configured_mice;
static dispatch_queue_t gcmouse_queue;
static BOOL observing_mice;
static bool gcmouse_active;
static BOOL observing_controllers;


/* The window whose queue GCMouse motion is posted to. AppKit is main-thread-only and the capture window is the main
 * thread's, so only the main thread picks it (update_target); the GCMouse handler only reads it, under the lock.
 * It's the capture window, else the key window, else the front Wine window, and none while another app is active:
 * then the mouse is the other app's. target_time is when it was last picked; the handler has it picked again when
 * it gets old, which catches ordering changes nothing tells us about. */
static os_unfair_lock target_lock = OS_UNFAIR_LOCK_INIT;
static WineWindow *target_window;
static NSTimeInterval target_time;
static bool target_update_pending;

/* When GCMouse last reported motion, in event ticks (see macdrv_gcmouse_moved_since). */
static unsigned long last_motion_time;
static bool seen_motion;


@interface WineApplicationController (GCMouseAccess)

    - (WineWindow *) mouseCaptureWindow;

@end


@interface WineApplicationController (GCMouseNotifications)

    - (void) gcmouseDidConnect:(NSNotification *)notification;
    - (void) gcmouseDidDisconnect:(NSNotification *)notification;
    - (void) gccontrollerDidConnect:(NSNotification *)notification;

@end


/* GCMouse reports fractions of a count; the event carries whole ones. What truncation leaves is carried to the next
 * report, as the NSEvent path does, or slow and steady movement comes out as uneven steps (and none below a count).
 * Only gcmouse_queue, which is serial, touches these. */
static float remainder_x, remainder_y;


/* Main thread only. */
static void update_target(void)
{
    WineApplicationController *controller = [WineApplicationController sharedController];
    WineWindow *window = nil, *old;

    if ([NSApp isActive])
    {
        NSWindow *key = [NSApp keyWindow];

        window = [controller mouseCaptureWindow];
        if (!window && [key isKindOfClass:[WineWindow class]]) window = (WineWindow *)key;
        if (!window) window = [controller frontWineWindow];
    }

    [window retain];
    os_unfair_lock_lock(&target_lock);
    old = target_window;
    target_window = window;
    target_time = [[NSProcessInfo processInfo] systemUptime];
    os_unfair_lock_unlock(&target_lock);
    [old release];
}


static void post_mouse_movement(float delta_x, float delta_y)
{
    WineApplicationController *controller;
    WineEventQueue *queue = nil;
    macdrv_event *event = NULL;
    NSTimeInterval now;
    bool stale;
    int x, y;

    if (!macdrv_gcmouse_input_active() || !NSApp || (!delta_x && !delta_y)) return;

    controller = [WineApplicationController sharedController];
    now = [[NSProcessInfo processInfo] systemUptime];
    __atomic_store_n(&last_motion_time, (unsigned long)[controller ticksForEventTime:now], __ATOMIC_RELEASE);
    __atomic_store_n(&seen_motion, true, __ATOMIC_RELEASE);

    remainder_x += delta_x;
    remainder_y -= delta_y;
    x = (int)remainder_x;
    y = (int)remainder_y;

    /* The event retains the window, so the main thread can let go of it as soon as the lock is released. */
    os_unfair_lock_lock(&target_lock);
    stale = now - target_time > 0.25;
    if (target_window && (x || y))
    {
        event = macdrv_create_event(MOUSE_MOVED_RAW, target_window);
        queue = [target_window.queue retain];
    }
    else if (!target_window)
        remainder_x = remainder_y = 0;
    os_unfair_lock_unlock(&target_lock);

    if (stale && !__atomic_exchange_n(&target_update_pending, true, __ATOMIC_ACQ_REL))
    {
        dispatch_async(dispatch_get_main_queue(), ^{
            __atomic_store_n(&target_update_pending, false, __ATOMIC_RELEASE);
            update_target();
        });
    }

    if (!event) return;

    remainder_x -= x;
    remainder_y -= y;
    event->mouse_moved.x = x;
    event->mouse_moved.y = y;
    event->mouse_moved.time_ms = __atomic_load_n(&last_motion_time, __ATOMIC_RELAXED);
    [queue postEvent:event];
    [queue release];
    macdrv_release_event(event);
}


static void configure_mouse(GCMouse *mouse)
{
    GCMouseInput *input;

    if (!mouse || [configured_mice containsObject:mouse]) return;

    if (!(input = [mouse mouseInput])) return;

    [mouse setHandlerQueue:gcmouse_queue];
    [input setMouseMovedHandler:^(GCMouseInput *input, float delta_x, float delta_y) {
        post_mouse_movement(delta_x, delta_y);
    }];

    [configured_mice addObject:mouse];
    __atomic_store_n(&gcmouse_active, true, __ATOMIC_SEQ_CST);
}


static void remove_mouse(GCMouse *mouse)
{
    if (!mouse || ![configured_mice containsObject:mouse]) return;

    [[mouse mouseInput] setMouseMovedHandler:nil];
    [configured_mice removeObject:mouse];
    __atomic_store_n(&gcmouse_active, [configured_mice count] != 0, __ATOMIC_SEQ_CST);
}


static void start_gcmouse_input(void)
{
    NSNotificationCenter *center;
    WineApplicationController *controller;
    GCMouse *mouse;

    if (!use_gcmouse) return;
    if (observing_mice) return;

    if (@available(macOS 14.0, *))
    {
        if (!NSClassFromString(@"GCMouse")) return;

        center = [NSNotificationCenter defaultCenter];
        controller = [WineApplicationController sharedController];
        gcmouse_queue = dispatch_queue_create("org.winehq.GCMouse", DISPATCH_QUEUE_SERIAL);
        if (!gcmouse_queue) return;
        dispatch_set_target_queue(gcmouse_queue,
                                  dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_HIGH, 0));
        configured_mice = [[NSMutableSet alloc] init];
        observing_mice = TRUE;

        [center addObserver:controller selector:@selector(gcmouseDidConnect:)
                     name:GCMouseDidConnectNotification object:nil];
        [center addObserver:controller selector:@selector(gcmouseDidDisconnect:)
                     name:GCMouseDidDisconnectNotification object:nil];

        for (mouse in [GCMouse mice])
            configure_mouse(mouse);
        update_target();
    }
}


/* The Home button of a pad that GameController supports (Xbox, PS, Switch
 * pads) runs a system gesture, opening Launchpad or the Games app, unless the
 * frontmost app turns it off. The game reads the pad through winebus.sys in
 * winedevice.exe, which is never frontmost, so the game process turns it off
 * here; the button still reaches the game as XINPUT_GAMEPAD_GUIDE. */
static void disable_system_gestures(GCController *controller)
{
    GCPhysicalInputProfile *profile = [controller physicalInputProfile];
    NSDictionary<NSString *, GCControllerButtonInput *> *buttons = [profile buttons];

    for (NSString *name in buttons)
    {
        GCControllerButtonInput *button = [buttons objectForKey:name];
        if ([button isBoundToSystemGesture])
            [button setPreferredSystemGestureState:GCSystemGestureStateDisabled];
    }
}


static void start_controller_gestures(void)
{
    GCController *controller;

    if (!disable_controller_gestures || observing_controllers) return;
    if (!NSClassFromString(@"GCController")) return;
    observing_controllers = TRUE;

    [[NSNotificationCenter defaultCenter] addObserver:[WineApplicationController sharedController]
                                             selector:@selector(gccontrollerDidConnect:)
                                                 name:GCControllerDidConnectNotification object:nil];
    for (controller in [GCController controllers])
        disable_system_gestures(controller);
}


@implementation WineApplicationController (GCMouseNotifications)

    - (void) gcmouseDidConnect:(NSNotification *)notification
    {
        configure_mouse([notification object]);
    }

    - (void) gcmouseDidDisconnect:(NSNotification *)notification
    {
        remove_mouse([notification object]);
    }

    - (void) gccontrollerDidConnect:(NSNotification *)notification
    {
        disable_system_gestures([notification object]);
    }

@end


void macdrv_start_gcmouse_input(void)
{
    OnMainThreadAsync(^{
        start_gcmouse_input();
        start_controller_gestures();
    });
}


bool macdrv_gcmouse_input_active(void)
{
    return __atomic_load_n(&gcmouse_active, __ATOMIC_SEQ_CST);
}


/***********************************************************************
 *              macdrv_gcmouse_update_target
 *
 * Main thread: something that decides where GCMouse motion goes changed (capture, key window, a window closing or
 * ordering out, app activation). When later is set, pick the window after the current event is handled, so a
 * window that is closing or ordering out is gone from the window list.
 */
void macdrv_gcmouse_update_target(bool later)
{
    if (!observing_mice) return;
    if (later)
        dispatch_async(dispatch_get_main_queue(), ^{ update_target(); });
    else
        update_target();
}


/***********************************************************************
 *              macdrv_gcmouse_moved_since
 *
 * Whether a GCMouse reported motion at or after the given event time. The time is in the ticks event times are
 * in, which are Win32 tick counts; they are compared as such, so a wrap of the 32-bit count doesn't matter.
 */
bool macdrv_gcmouse_moved_since(unsigned long time_ms)
{
    unsigned long last;

    if (!macdrv_gcmouse_input_active() || !__atomic_load_n(&seen_motion, __ATOMIC_ACQUIRE)) return false;
    last = __atomic_load_n(&last_motion_time, __ATOMIC_ACQUIRE);
    return (int)((unsigned int)last - (unsigned int)time_ms) >= 0;
}
