/*
 * Mac graphics driver hooks used by D3DMetal (part of the Apple Game Porting Toolkit)
 *
 * Copyright 2025 Brendan Shanks for CodeWeavers, Inc.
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

#if defined(__x86_64__) || defined(__aarch64__)

#include "config.h"

/* WineForge-Internal: d3dmetal-objc-winemac-headers-v1. */
#include "macdrv.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#import "cocoa_app.h"
#import "cocoa_event.h"
#import "cocoa_window.h"
#import "d3dmetal_objc.h"

#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"


@implementation WineMetalLayer

    /* Extend [CAMetalLayer nextDrawable] so client_surface_present() can be
     * called for the corresponding client_surface.
     */
    - (id<CAMetalDrawable>) nextDrawable
    {
        static Class wine_metal_view_class;
        static Class wine_content_view_class;
        static Class wine_window_class;
        static dispatch_once_t once;

        dispatch_once(&once, ^{
            wine_metal_view_class = NSClassFromString(@"WineMetalView");
            wine_content_view_class = NSClassFromString(@"WineContentView");
            wine_window_class = NSClassFromString(@"WineWindow");
        });

        /* CAMetalLayer's delegate is the WineMetalView that contains it (seems like that's always true
         * for an NSView backing layer).
         * That WineMetalView's parent is the client_surface->cocoa_view WineContentView, it has the
         * client_surface set on it as an associated object.
         */
        if ([self.delegate isKindOfClass:wine_metal_view_class])
        {
            NSView *view = (NSView *)self.delegate;
            NSView *superview = view.superview;
            NSWindow *window = view.window;
            if ([superview isKindOfClass:wine_content_view_class] &&
                [window    isKindOfClass:wine_window_class])
            {
                WineContentView *content_view = (WineContentView *)superview;
                WineWindow *wine_window = (WineWindow *)window;
                void *client_surface = macdrv_get_view_d3dmetal_client_surface(content_view);
                if (client_surface &&
                    macdrv_consume_view_d3dmetal_present_needed(content_view, wine_window))
                {
                    macdrv_event *event;
                    event = macdrv_create_event(CLIENT_SURFACE_PRESENTED, wine_window);
                    event->client_surface_presented.client_surface = client_surface;

                    WineEventQueue *queue = [wine_window queue];
                    [queue postEvent:event];
                    macdrv_release_event(event);
                }
            }
        }

        return [super nextDrawable];
    }

@end

#endif
