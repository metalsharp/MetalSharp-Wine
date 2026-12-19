/*
 * MACDRV Cocoa headset screen declarations
 *
 * Copyright 2026 Avery Felts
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

#import <QuartzCore/QuartzCore.h>
#import <IOSurface/IOSurface.h>

#import "cocoa_app.h"
#import "cocoa_window.h"

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#endif

@class WineContentView;

/* cocoa_headset.m: a layer whose window is in another process */
void macdrv_headset_share_layer(CALayer* layer, unsigned int context_id);
void macdrv_headset_share_image(CALayer* layer, unsigned int context_id, CGImageRef image);

/* cocoa_window.m: what a view shows, in its own points */
void macdrv_headset_content_view_surface(WineContentView* view, void (^block)(IOSurfaceRef surface, CGRect rect, BOOL opaque));
void macdrv_headset_content_view_hosts(WineContentView* view, void (^block)(unsigned int context_id, CGRect rect));

/* cocoa_app.m: whether the program is in the headset by itself */
BOOL macdrv_headset_hides_program(void);

@interface WineApplicationController (WineHeadset)

    /* Where a controller points, in Mac points from the top left of the primary screen: the cursor, until it points
       elsewhere or the Mac's mouse moves */
    - (void) headsetPointerAt:(CGPoint)point in:(WineWindow*)window;
    - (void) headsetPointerLeft;
    - (void) headsetButton:(int)button pressed:(BOOL)pressed in:(WineWindow*)window;
    - (void) headsetScrollX:(int)x y:(int)y in:(WineWindow*)window;
    - (void) headsetEscapeIn:(WineWindow*)window;

@end
