/*
 * MACDRV Cocoa code: a program's window on a screen in a VR headset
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

/* MetalSharp: while a headset shows MetalVR's home, each program's main window is on a screen there, worked with the
 * controllers: Steam's beside MetalSharp, and a game that is not for VR as in a theater.
 *
 * Nothing of this records the Mac's screen. What GDI draws is in the window's IOSurfaces already. What is drawn with
 * Metal (by every graphics API there is here) reaches the screen through a CAMetalLayer's drawables: once one has been
 * shown, its picture is copied. A child window in another process draws into a layer of that process, which passes its
 * copies on by IOSurface. The parts are put together into a picture MetalVR's server (metalvrd) takes over its
 * protocol (MetalVR's protocol/metalvr_protocol.h has the messages this sends), and it answers with what the
 * controllers did to the window, which goes the way of the mouse's events.
 *
 * The server says by a notification that its home shows. Until it does, nothing here runs. */

#include "config.h"

#import <AppKit/AppKit.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/runtime.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <notify.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "macdrv_cocoa.h"
#import "cocoa_app.h"
#import "cocoa_event.h"
#import "cocoa_headset.h"
#import "cocoa_window.h"

#pragma GCC diagnostic ignored "-Wdeclaration-after-statement"


/* ---- MetalVR's protocol ---- */

enum { MVR_MAGIC = 0x3152564d, MVR_RESPONSE = 0x8000, MVR_VERSION = 2, MVR_PORT = 37913 };
enum { MVR_HELLO = 1, MVR_PANEL_OPEN = 14, MVR_PANEL_POLL = 15 };
enum { MVR_PANEL_WINDOW = 1, MVR_PANEL_GAME = 2 };
enum { MVR_PANEL_VISIBLE = 1 };
enum { MVR_PANEL_MOVE = 1, MVR_PANEL_DOWN, MVR_PANEL_UP, MVR_PANEL_LEAVE, MVR_PANEL_SCROLL, MVR_PANEL_BACK };

#pragma pack(push, 4)
struct mvr_header { uint32_t magic; uint16_t type, reserved; uint32_t size; };
struct mvr_hello { uint32_t version, pid, graphics_api; char application_name[128]; };
struct mvr_open { uint32_t width, height; float scale; uint32_t image_count, iosurface_ids[3], kind; };
struct mvr_poll { uint32_t image, serial; };
struct mvr_event { uint32_t type; float x, y, dx, dy; };
struct mvr_poll_response { uint32_t result, flags, serial, event_count; struct mvr_event events[16]; };
#pragma pack(pop)

#define HOME_NOTIFICATION @"com.metalsharp.metalvr.home."
#define REMOTE_NOTIFICATION @"com.metalsharp.wine.headset.layer."


/* ---- whether a headset shows the home ---- */

static int home_token = -1;
static uint16_t home_port;
static char program_name[128];

/* Seconds since the home was last drawn */
static uint64_t home_age(void)
{
    uint64_t state = 0, now = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) / NSEC_PER_SEC;

    if (home_token < 0 || notify_get_state(home_token, &state) != NOTIFY_STATUS_OK || !state) return UINT64_MAX;
    return now >= state ? now - state : 0;
}

/* Asked for each frame a program draws, so it looks twice a second */
static BOOL home_shows(void)
{
    static _Atomic uint64_t looked;
    static _Atomic BOOL shows;
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW), last = atomic_load(&looked);

    if (now - last > NSEC_PER_SEC / 2 && atomic_compare_exchange_strong(&looked, &last, now))
        atomic_store(&shows, home_age() <= 3);
    return atomic_load(&shows);
}


/* ---- drawing with Metal ---- */

static NSString* const shader_source = @""
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct Quad { float4 rect; float4 uv; float4 clip; int mode; int opaque; };\n"
"struct Out { float4 position [[position]]; float2 uv; };\n"
"vertex Out headset_quad(uint i [[vertex_id]], constant Quad &q [[buffer(0)]]) {\n"
"    float2 c = float2(i & 1, i >> 1), p = mix(q.rect.xy, q.rect.zw, c);\n"
"    Out o;\n"
"    o.position = float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);\n"
"    o.uv = mix(q.uv.xy, q.uv.zw, c);\n"
"    return o;\n"
"}\n"
"static float3 encode(float3 c) {\n"
"    c = saturate(c);\n"
"    return select(1.055 * pow(c, 1.0 / 2.4) - 0.055, c * 12.92, c <= 0.0031308);\n"
"}\n"
"fragment float4 headset_pixel(Out in [[stage_in]], constant Quad &q [[buffer(0)]],\n"
"                              texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {\n"
"    float4 c = t.sample(s, in.uv);\n"
"    if (q.mode == 1) c.rgb = encode(c.rgb);\n" /* linear */
"    else if (q.mode == 2) {\n"                 /* HDR10: white at 203 nits, what is brighter rolled off */
"        float3 e = pow(max(c.rgb, 0.0), 1.0 / 78.84375);\n"
"        float3 n = pow(max(e - 0.8359375, 0.0) / (18.8515625 - 18.6875 * e), 1.0 / 0.1593017578125) * 10000.0 / 203.0;\n"
"        n = float3x3(float3(1.6605, -0.1246, -0.0182), float3(-0.5876, 1.1329, -0.1006), float3(-0.0728, -0.0083, 1.1187)) * n;\n"
"        c.rgb = encode(max(n, 0.0) / (1.0 + max(max(n.r, max(n.g, n.b)) - 0.8, 0.0)));\n"
"    }\n"
"    if (q.opaque) c.a = 1.0;\n"
"    return c;\n"
"}\n";

struct quad { float rect[4], uv[4], clip[4]; int mode, opaque, pad[2]; };

static id<MTLDevice> device;
static id<MTLCommandQueue> command_queue;
static id<MTLRenderPipelineState> pipeline;
static id<MTLSamplerState> sampler;

static BOOL set_up_drawing(void)
{
    static dispatch_once_t once;

    dispatch_once(&once, ^{
    @autoreleasepool
    {
        NSError* error = nil;
        id<MTLLibrary> library;
        MTLRenderPipelineDescriptor* desc;
        MTLSamplerDescriptor* sd;

        if (!(device = MTLCreateSystemDefaultDevice())) return;
        command_queue = [device newCommandQueue];
        command_queue.label = @"winemac-headset";
        if (!(library = [device newLibraryWithSource:shader_source options:nil error:&error]))
        {
            NSLog(@"winemac: headset screens: %@", error);
            return;
        }
        desc = [[[MTLRenderPipelineDescriptor alloc] init] autorelease];
        desc.vertexFunction = [[library newFunctionWithName:@"headset_quad"] autorelease];
        desc.fragmentFunction = [[library newFunctionWithName:@"headset_pixel"] autorelease];
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
        desc.colorAttachments[0].blendingEnabled = YES; /* premultiplied */
        desc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        desc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        sd = [[[MTLSamplerDescriptor alloc] init] autorelease];
        sd.minFilter = sd.magFilter = MTLSamplerMinMagFilterLinear;
        sampler = [device newSamplerStateWithDescriptor:sd];
        if (!(pipeline = [device newRenderPipelineStateWithDescriptor:desc error:&error]))
            NSLog(@"winemac: headset screens: %@", error);
        [library release];
    }
    });
    return pipeline != nil;
}

/* A surface every process can open by its number, as the server and a window's own process do */
static IOSurfaceRef create_shared_surface(int width, int height)
{
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    NSDictionary* properties = @{ (id)kIOSurfaceWidth: @(width), (id)kIOSurfaceHeight: @(height),
                                  (id)kIOSurfaceBytesPerElement: @4, (id)kIOSurfacePixelFormat: @((uint32_t)'BGRA'),
                                  (id)kIOSurfaceIsGlobal: @YES };
#pragma clang diagnostic pop
    return IOSurfaceCreate((CFDictionaryRef)properties);
}

static id<MTLTexture> create_surface_texture(IOSurfaceRef surface, BOOL target)
{
    MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                  width:IOSurfaceGetWidth(surface)
                                                                                 height:IOSurfaceGetHeight(surface)
                                                                              mipmapped:NO];
    td.usage = MTLTextureUsageShaderRead | (target ? MTLTextureUsageRenderTarget : 0);
    td.storageMode = MTLStorageModeShared;
    return [device newTextureWithDescriptor:td iosurface:surface plane:0];
}

static id<MTLRenderCommandEncoder> begin_drawing(id<MTLCommandBuffer> cmd, id<MTLTexture> target)
{
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    id<MTLRenderCommandEncoder> enc;

    pass.colorAttachments[0].texture = target;
    pass.colorAttachments[0].loadAction = MTLLoadActionClear;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    enc = [cmd renderCommandEncoderWithDescriptor:pass];
    [enc setRenderPipelineState:pipeline];
    [enc setFragmentSamplerState:sampler atIndex:0];
    return enc;
}

static void draw_quad(id<MTLRenderCommandEncoder> enc, id<MTLTexture> texture, const struct quad* quad)
{
    [enc setVertexBytes:quad length:sizeof(*quad) atIndex:0];
    [enc setFragmentBytes:quad length:sizeof(*quad) atIndex:0];
    [enc setFragmentTexture:texture atIndex:0];
    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
}


/* ---- what a layer last showed ---- */

enum { MAX_WIDTH = 2560, MAX_HEIGHT = 1600 };

@interface WineHeadsetPicture : NSObject
{
@public
    IOSurfaceRef surfaces[3];
    id<MTLTexture> textures[3];
    int newest;             /* -1 before the first */
    _Atomic uint32_t serial;
    _Atomic BOOL busy;
    uint64_t taken;         /* when the last one was */
    int token;              /* for a layer that another process shows: where its process finds the pictures */
}
    - (BOOL) resizeTo:(CGSize)size;
    - (void) took:(int)index;
    - (void) shareAs:(unsigned int)contextId;
@end

@implementation WineHeadsetPicture

    - (instancetype) init
    {
        if ((self = [super init]))
        {
            newest = -1;
            token = -1;
        }
        return self;
    }

    - (void) dealloc
    {
        for (int i = 0; i < 3; i++)
        {
            [textures[i] release];
            if (surfaces[i]) CFRelease(surfaces[i]);
        }
        if (token >= 0)
        {
            notify_set_state(token, 0);
            notify_cancel(token);
        }
        [super dealloc];
    }

    /* Only while busy is held */
    - (BOOL) resizeTo:(CGSize)size
    {
        double fit = MIN(1.0, MIN(MAX_WIDTH / size.width, MAX_HEIGHT / size.height));
        int width = MAX(1, lround(size.width * fit)), height = MAX(1, lround(size.height * fit));
        IOSurfaceRef new_surfaces[3] = { NULL };
        id<MTLTexture> new_textures[3] = { nil };
        BOOL ok = YES;

        if (surfaces[0] && IOSurfaceGetWidth(surfaces[0]) == width && IOSurfaceGetHeight(surfaces[0]) == height)
            return YES;
        for (int i = 0; i < 3; i++)
        {
            if ((new_surfaces[i] = create_shared_surface(width, height)))
                new_textures[i] = create_surface_texture(new_surfaces[i], YES);
            ok = ok && new_textures[i];
        }
        @synchronized(self)
        {
            for (int i = 0; i < 3; i++)
            {
                IOSurfaceRef surface = ok ? surfaces[i] : new_surfaces[i];
                id<MTLTexture> texture = ok ? textures[i] : new_textures[i];

                if (ok)
                {
                    surfaces[i] = new_surfaces[i];
                    textures[i] = new_textures[i];
                }
                [texture release];
                if (surface) CFRelease(surface);
            }
            if (ok) newest = -1;
        }
        return ok;
    }

    - (void) took:(int)index
    {
        uint32_t count;

        @synchronized(self)
        {
            newest = index;
            count = atomic_fetch_add(&serial, 1) + 1;
            if (token >= 0)
                notify_set_state(token, (uint64_t)IOSurfaceGetID(surfaces[index]) << 32 | count);
        }
    }

    - (void) shareAs:(unsigned int)contextId
    {
        if (token < 0)
            notify_register_check([NSString stringWithFormat:REMOTE_NOTIFICATION "%u", contextId].UTF8String, &token);
    }

@end

static char picture_key, context_key;

static WineHeadsetPicture* picture_of_layer(CALayer* layer, BOOL create)
{
    WineHeadsetPicture* picture;

    @synchronized(layer)
    {
        picture = objc_getAssociatedObject(layer, &picture_key);
        if (!picture && create)
        {
            NSNumber* context = objc_getAssociatedObject(layer, &context_key);

            picture = [[[WineHeadsetPicture alloc] init] autorelease];
            if (context) [picture shareAs:[context unsignedIntValue]];
            objc_setAssociatedObject(layer, &picture_key, picture, OBJC_ASSOCIATION_RETAIN);
        }
        [[picture retain] autorelease];
    }
    return picture;
}

/* How the pixels of a layer say their colour (the shader's mode) */
static int color_mode(CAMetalLayer* layer, MTLPixelFormat format)
{
    NSString* name = nil;

    if (format == MTLPixelFormatBGRA8Unorm_sRGB || format == MTLPixelFormatRGBA8Unorm_sRGB) return 1;
    if (format == MTLPixelFormatBGRA8Unorm || format == MTLPixelFormatRGBA8Unorm) return 0;
    if (layer.colorspace) name = [(NSString*)CGColorSpaceCopyName(layer.colorspace) autorelease];
    if ([name containsString:@"PQ"]) return 2;
    if ([name containsString:@"Linear"]) return 1;
    return 0;
}

/* `drawable` is on the screen, so the GPU is done with it and it is not yet drawn to again: the layer keeps it until
 * the next one is shown, and this block keeps it until the copy is made. */
static void copy_drawable(id<CAMetalDrawable> drawable, WineHeadsetPicture* picture, int mode)
{
    id<MTLTexture> source = drawable.texture;
    struct quad quad = { .rect = { 0, 0, 1, 1 }, .uv = { 0, 0, 1, 1 }, .mode = mode, .opaque = 1 };
    id<MTLCommandBuffer> cmd;
    id<MTLRenderCommandEncoder> enc;
    int index;

    if (!source || source.framebufferOnly || !set_up_drawing() ||
        ![picture resizeTo:CGSizeMake(source.width, source.height)])
    {
        atomic_store(&picture->busy, NO);
        return;
    }
    index = (picture->newest + 1) % 3;
    cmd = [command_queue commandBuffer];
    enc = begin_drawing(cmd, picture->textures[index]);
    draw_quad(enc, source, &quad);
    [enc endEncoding];
    [drawable retain];
    [cmd addCompletedHandler:^(id<MTLCommandBuffer> done) {
        if (done.status == MTLCommandBufferStatusCompleted) [picture took:index];
        atomic_store(&picture->busy, NO);
        [drawable release];
    }];
    [cmd commit];
}

static id<CAMetalDrawable> (*real_nextDrawable)(CAMetalLayer*, SEL);
static void (*real_setFramebufferOnly)(CAMetalLayer*, SEL, BOOL);

static id<CAMetalDrawable> headset_nextDrawable(CAMetalLayer* self, SEL _cmd)
{
    id<CAMetalDrawable> drawable;
    WineHeadsetPicture* picture;
    uint64_t now;
    int mode;

    if (!home_shows()) return real_nextDrawable(self, _cmd);
    /* its pictures are read */
    if (self.framebufferOnly) real_setFramebufferOnly(self, @selector(setFramebufferOnly:), NO);

    if (!(drawable = real_nextDrawable(self, _cmd))) return nil;
    @autoreleasepool
    {
        picture = picture_of_layer(self, YES);
        now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        /* no more than a headset shows */
        if (now - picture->taken >= 9 * NSEC_PER_MSEC && !atomic_exchange(&picture->busy, YES))
        {
            picture->taken = now;
            mode = color_mode(self, drawable.texture.pixelFormat);
            [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
                copy_drawable((id<CAMetalDrawable>)shown, picture, mode);
            }];
        }
        else if (now - picture->taken > NSEC_PER_SEC) atomic_store(&picture->busy, NO); /* it was never shown */
    }
    return drawable;
}

static void headset_setFramebufferOnly(CAMetalLayer* self, SEL _cmd, BOOL only)
{
    real_setFramebufferOnly(self, _cmd, only && !home_shows());
}

static void watch_metal_layers(void)
{
    static dispatch_once_t once;

    dispatch_once(&once, ^{
        Class class = [CAMetalLayer class];
        Method next = class_getInstanceMethod(class, @selector(nextDrawable));
        Method only = class_getInstanceMethod(class, @selector(setFramebufferOnly:));

        real_setFramebufferOnly = (void*)method_getImplementation(only);
        real_nextDrawable = (void*)method_getImplementation(next);
        method_setImplementation(only, (IMP)headset_setFramebufferOnly);
        method_setImplementation(next, (IMP)headset_nextDrawable);
    });
}

void macdrv_headset_share_layer(CALayer* layer, unsigned int context_id)
{
    objc_setAssociatedObject(layer, &context_key, @(context_id), OBJC_ASSOCIATION_RETAIN);
}

/* A remote child window that draws with GDI: its picture, which its layer has as a CGImage */
void macdrv_headset_share_image(CALayer* layer, unsigned int context_id, CGImageRef image)
{
    WineHeadsetPicture* picture;
    CGContextRef context;
    CGColorSpaceRef space;
    int index;

    if (!home_shows() || !set_up_drawing()) return;
    if (!objc_getAssociatedObject(layer, &context_key)) macdrv_headset_share_layer(layer, context_id);
    picture = picture_of_layer(layer, YES);
    if (![picture resizeTo:CGSizeMake(CGImageGetWidth(image), CGImageGetHeight(image))]) return;
    index = (picture->newest + 1) % 3;
    IOSurfaceLock(picture->surfaces[index], 0, NULL);
    space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    context = CGBitmapContextCreate(IOSurfaceGetBaseAddress(picture->surfaces[index]),
                                    IOSurfaceGetWidth(picture->surfaces[index]), IOSurfaceGetHeight(picture->surfaces[index]),
                                    8, IOSurfaceGetBytesPerRow(picture->surfaces[index]), space,
                                    kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    if (context)
    {
        CGContextDrawImage(context, CGRectMake(0, 0, IOSurfaceGetWidth(picture->surfaces[index]),
                                               IOSurfaceGetHeight(picture->surfaces[index])), image);
        CGContextRelease(context);
    }
    CGColorSpaceRelease(space);
    IOSurfaceUnlock(picture->surfaces[index], 0, NULL);
    if (context) [picture took:index];
}


/* ---- a window's picture, put together ---- */

struct part
{
    IOSurfaceRef surface;   /* retained */
    uint32_t version;
    CGRect rect;            /* Mac points from the top left of the primary screen */
    CGRect clip;
    BOOL opaque;
    BOOL metal;
};

struct shown_window
{
    WineWindow* window;     /* retained */
    CGRect rect;
};

@interface WineHeadsetScene : NSObject
{
@public
    struct part parts[48];
    int part_count;
    struct shown_window windows[16]; /* front to back, the main one last */
    int window_count;
    CGRect canvas;
    double scale;           /* pixels a point */
    int kind;
    int missing;            /* parts with no picture yet */
}
@end

@implementation WineHeadsetScene

    - (void) dealloc
    {
        for (int i = 0; i < part_count; i++) CFRelease(parts[i].surface);
        if (window_count)
        {
            /* the main thread has the last word on windows */
            NSMutableArray* array = [[NSMutableArray alloc] init];
            for (int i = 0; i < window_count; i++)
            {
                [array addObject:windows[i].window];
                [windows[i].window release];
            }
            dispatch_async(dispatch_get_main_queue(), ^{ [array release]; });
        }
        [super dealloc];
    }

    - (void) add:(IOSurfaceRef)surface version:(uint32_t)version rect:(CGRect)rect clip:(CGRect)clip
          opaque:(BOOL)opaque metal:(BOOL)metal
    {
        if (part_count == ARRAY_SIZE(parts) || CGRectIsEmpty(CGRectIntersection(rect, clip))) return;
        CFRetain(surface);
        parts[part_count++] = (struct part){ surface, version, rect, clip, opaque, metal };
    }

    - (BOOL) looksLike:(WineHeadsetScene*)other
    {
        if (!other || part_count != other->part_count || !CGRectEqualToRect(canvas, other->canvas) || scale != other->scale)
            return NO;
        for (int i = 0; i < part_count; i++)
        {
            const struct part *a = &parts[i], *b = &other->parts[i];
            if (a->surface != b->surface || a->version != b->version || !CGRectEqualToRect(a->rect, b->rect) ||
                !CGRectEqualToRect(a->clip, b->clip))
                return NO;
        }
        return YES;
    }

@end

/* Opens what another process's layer shows */
static IOSurfaceRef copy_remote_picture(unsigned int context_id, uint32_t* version)
{
    static NSMutableDictionary* tokens; /* main thread */
    NSNumber* token;
    uint64_t state = 0;

    if (!tokens) tokens = [[NSMutableDictionary alloc] init];
    if (!(token = tokens[@(context_id)]))
    {
        int new_token;
        if (notify_register_check([NSString stringWithFormat:REMOTE_NOTIFICATION "%u", context_id].UTF8String, &new_token))
            return NULL;
        if ([tokens count] > 64)
        {
            for (NSNumber* old in [tokens allValues]) notify_cancel([old intValue]);
            [tokens removeAllObjects];
        }
        token = tokens[@(context_id)] = @(new_token);
    }
    if (notify_get_state([token intValue], &state) || !state) return NULL;
    *version = (uint32_t)state;
    return IOSurfaceLookup(state >> 32);
}

static CGRect flipped_rect(NSRect rect)
{
    [[WineApplicationController sharedController] flipRect:&rect];
    return NSRectToCGRect(rect);
}

/* Where `view`'s part in `rect` is, in Mac points from the top left of the primary screen */
static CGRect place_of(NSView* view, CGRect rect)
{
    return flipped_rect([view.window convertRectToScreen:[view convertRect:NSRectFromCGRect(rect) toView:nil]]);
}

static void add_view(WineHeadsetScene* scene, NSView* view, CGRect clip)
{
    CGRect place;

    if (view.hidden) return;
    place = place_of(view, NSRectToCGRect(view.bounds));
    clip = CGRectIntersection(clip, place);
    if (CGRectIsEmpty(clip)) return;

    if ([view isKindOfClass:NSClassFromString(@"WineContentView")])
        macdrv_headset_content_view_surface((WineContentView*)view, ^(IOSurfaceRef surface, CGRect rect, BOOL opaque) {
            [scene add:surface version:IOSurfaceGetSeed(surface) rect:place_of(view, rect) clip:clip opaque:opaque metal:NO];
        });
    else if ([view.layer isKindOfClass:[CAMetalLayer class]])
    {
        WineHeadsetPicture* picture = picture_of_layer(view.layer, NO);
        IOSurfaceRef surface = NULL;
        uint32_t version = 0;

        if (picture)
            @synchronized(picture)
            {
                if (picture->newest >= 0)
                {
                    surface = (IOSurfaceRef)CFRetain(picture->surfaces[picture->newest]);
                    version = atomic_load(&picture->serial);
                }
            }
        if (surface)
        {
            [scene add:surface version:version rect:place clip:clip opaque:YES metal:YES];
            CFRelease(surface);
        }
        else scene->missing++;
    }

    for (NSView* subview in view.subviews) add_view(scene, subview, clip);

    if ([view isKindOfClass:NSClassFromString(@"WineContentView")])
        macdrv_headset_content_view_hosts((WineContentView*)view, ^(unsigned int context_id, CGRect rect) {
            uint32_t version = 0;
            IOSurfaceRef surface = copy_remote_picture(context_id, &version);

            if (surface)
            {
                [scene add:surface version:version rect:place_of(view, rect) clip:clip opaque:YES metal:NO];
                CFRelease(surface);
            }
            else scene->missing++;
        });
}

/* Programs whose windows are nothing to work with in the headset: SteamVR's own, and Wine's */
static BOOL is_ignored_program(void)
{
    static const char* const names[] =
    {
        "explorer.exe", "conhost.exe", "winedbg.exe", "services.exe", "rundll32.exe", "gameoverlayui.exe",
        "gameoverlayui64.exe", "vrmonitor.exe", "vrserver.exe", "vrcompositor.exe", "vrdashboard.exe", "vrstartup.exe",
        "vrwebhelper.exe", "vrprismhost.exe", "vrserverhelper.exe", "steamvr_room_setup.exe", "steamtours.exe",
    };
    for (int i = 0; i < ARRAY_SIZE(names); i++)
        if (!strcasecmp(program_name, names[i])) return YES;
    return NO;
}

/* Programs that draw with Metal and are no game */
static BOOL is_window_program(void)
{
    static const char* const names[] =
    {
        "steam.exe", "steamwebhelper.exe", "upc.exe", "UplayWebCore.exe", "EADesktop.exe", "EpicGamesLauncher.exe",
        "EpicWebHelper.exe", "Battle.net.exe", "Agent.exe", "GalaxyClient.exe", "GalaxyClient Helper.exe",
        "Launcher.exe", "SocialClubHelper.exe", "msedgewebview2.exe", "iexplore.exe",
    };
    for (int i = 0; i < ARRAY_SIZE(names); i++)
        if (!strcasecmp(program_name, names[i])) return YES;
    return NO;
}

/* On the main thread: the program's windows, front to back, also those on another space. What the window server does
 * not list (it leaves some out while the Mac's screen is locked or asleep) goes last. */
static NSArray<NSWindow*>* ordered_windows(void)
{
    static NSArray<NSNumber*>* numbers;
    static uint64_t asked;
    NSMutableArray<NSWindow*>* windows = [NSMutableArray array];
    uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);

    /* asking the window server for each frame of a headset would cost more than the rest */
    if (!numbers || now - asked > NSEC_PER_SEC / 20)
    {
        [numbers release];
        numbers = [[NSWindow windowNumbersWithOptions:NSWindowNumberListAllSpaces] retain];
        asked = now;
    }
    for (NSNumber* number in numbers)
    {
        NSWindow* window = [NSApp windowWithWindowNumber:[number integerValue]];
        if (window) [windows addObject:window];
    }
    for (NSWindow* window in [NSApp windows])
        if ([windows indexOfObjectIdenticalTo:window] == NSNotFound) [windows addObject:window];
    return windows;
}

static BOOL fills_screen(CGRect rect)
{
    for (NSScreen* screen in [NSScreen screens])
    {
        CGRect seen = CGRectIntersection(rect, flipped_rect(screen.frame));
        if (seen.size.width > 0.98 * screen.frame.size.width && seen.size.height > 0.9 * screen.frame.size.height) return YES;
    }
    return NO;
}

/* On the main thread: the program's main window, and what is in front of it */
static WineHeadsetScene* copy_scene(WineWindow* last_main)
{
    WineHeadsetScene* scene;
    NSMutableArray<WineWindow*>* windows = [NSMutableArray array];
    WineWindow* main = nil;
    double largest = 0;
    NSUInteger main_index;
    double density = 1.0, covered = 0;

    if (macdrv_headset_hides_program()) return nil;

    for (NSWindow* window in ordered_windows())
    {
        CGSize size = window.contentView.bounds.size;
        double area = size.width * size.height;

        if (![window isKindOfClass:[WineWindow class]] || !window.visible || window.miniaturized || window.alphaValue < 0.05)
            continue;
        if (area <= 1) continue;
        [windows addObject:(WineWindow*)window];
        if (size.width < 240 || size.height < 160) continue;
        if (window == last_main) area *= 1.6; /* it stays the main one while a dialog is open */
        if (area > largest)
        {
            largest = area;
            main = (WineWindow*)window;
        }
    }
    if (!main) return nil;

    scene = [[WineHeadsetScene alloc] init];
    main_index = [windows indexOfObjectIdenticalTo:main];
    scene->canvas = place_of(main.contentView, NSRectToCGRect(main.contentView.bounds));
    for (NSInteger i = MIN(main_index, ARRAY_SIZE(scene->windows) - 1); i >= 0; i--)
    {
        WineWindow* window = i == MIN(main_index, ARRAY_SIZE(scene->windows) - 1) ? main : windows[i];
        CGRect place = place_of(window.contentView, NSRectToCGRect(window.contentView.bounds));

        if (window != main && !CGRectIntersectsRect(place, scene->canvas)) continue;
        add_view(scene, window.contentView, CGRectIntersection(place, scene->canvas));
        scene->windows[scene->window_count++] = (struct shown_window){ [window retain], place };
    }
    /* front to back */
    for (int i = 0; i < scene->window_count / 2; i++)
    {
        struct shown_window swap = scene->windows[i];
        scene->windows[i] = scene->windows[scene->window_count - 1 - i];
        scene->windows[scene->window_count - 1 - i] = swap;
    }

    for (int i = 0; i < scene->part_count; i++)
    {
        const struct part* part = &scene->parts[i];
        CGRect seen = CGRectIntersection(part->rect, scene->canvas);

        density = MAX(density, IOSurfaceGetWidth(part->surface) / part->rect.size.width);
        if (part->metal) covered = MAX(covered, seen.size.width * seen.size.height);
    }
    if (!is_window_program() &&
        (covered > 0.5 * scene->canvas.size.width * scene->canvas.size.height || fills_screen(scene->canvas)))
        scene->kind = MVR_PANEL_GAME;
    else
        scene->kind = MVR_PANEL_WINDOW;
    scene->scale = MIN(MIN(density, 2.0), MIN(MAX_WIDTH / scene->canvas.size.width, MAX_HEIGHT / scene->canvas.size.height));
    scene->scale = MAX(scene->scale, 0.3);
    return scene;
}


/* ---- the connection ---- */

@interface WineHeadsetScreen : NSObject
{
    dispatch_queue_t work;
    dispatch_source_t timer;    /* main thread */
    BOOL busy;                  /* main thread: a tick's work is not done */
    WineWindow* main_window;    /* main thread; retained */
    uint64_t asked_to_draw;     /* main thread */
    uint64_t missing_since;
    uint64_t looked;
    WineHeadsetScene* scene;    /* main thread: the last one, for finding what is pointed at */
    WineWindow* pressed;        /* main thread: a button is down on it */
    double scroll_x, scroll_y;

    /* on `work` */
    int fd;
    uint64_t tried;
    IOSurfaceRef surfaces[3];
    id<MTLTexture> textures[3];
    int width, height, kind;
    double scale;
    int newest;
    uint32_t serial;
    WineHeadsetScene* drawn;
    uint64_t idle_until;
}
    - (void) start;
@end

static BOOL send_all(int fd, const void* data, size_t size)
{
    while (size)
    {
        ssize_t done = send(fd, data, size, 0);
        if (done < 0 && errno == EINTR) continue;
        if (done <= 0) return NO;
        data = (const char*)data + done;
        size -= done;
    }
    return YES;
}

static BOOL receive_all(int fd, void* data, size_t size)
{
    while (size)
    {
        ssize_t done = recv(fd, data, size, 0);
        if (done < 0 && errno == EINTR) continue;
        if (done <= 0) return NO;
        data = (char*)data + done;
        size -= done;
    }
    return YES;
}

static BOOL exchange(int fd, uint16_t type, const void* request, uint32_t request_size, void* response, uint32_t response_size)
{
    struct mvr_header header = { MVR_MAGIC, type, 0, request_size };
    char message[sizeof(header) + 256], payload[4096];

    if (request_size > sizeof(message) - sizeof(header)) return NO;
    memcpy(message, &header, sizeof(header));
    memcpy(message + sizeof(header), request, request_size);
    if (!send_all(fd, message, sizeof(header) + request_size) || !receive_all(fd, &header, sizeof(header))) return NO;
    if (header.magic != MVR_MAGIC || header.type != (type | MVR_RESPONSE) || header.size > sizeof(payload)) return NO;
    if (!receive_all(fd, payload, header.size) || header.size < response_size) return NO;
    memcpy(response, payload, response_size);
    return *(uint32_t*)response == 0;
}

@implementation WineHeadsetScreen

    - (instancetype) init
    {
        if ((self = [super init]))
        {
            work = dispatch_queue_create("winemac.headset", dispatch_queue_attr_make_with_qos_class(
                                             DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
            fd = -1;
        }
        return self;
    }

    /* On the main thread: the home shows */
    - (void) start
    {
        if (timer) return;
        timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, NSEC_PER_SEC / 90, NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer, ^{ [self tick]; });
        dispatch_resume(timer);
    }

    - (void) stop
    {
        dispatch_source_cancel(timer);
        dispatch_release(timer);
        timer = NULL;
        [scene release];
        scene = nil;
        [self setMainWindow:nil];
        [self forgetPointer];
        dispatch_async(work, ^{ [self disconnect]; });
    }

    - (void) tell:(WineWindow*)window shown:(BOOL)shown redraw:(BOOL)redraw
    {
        macdrv_event* event = macdrv_create_event(WINDOW_ON_HEADSET, window);

        event->window_on_headset.shown = shown;
        event->window_on_headset.redraw = redraw;
        [window.queue postEvent:event];
        macdrv_release_event(event);
    }

    - (void) setMainWindow:(WineWindow*)window
    {
        if (window == main_window) return;
        if (main_window) [self tell:main_window shown:NO redraw:NO];
        [main_window release];
        main_window = [window retain];
        if (window) [self tell:window shown:YES redraw:NO];
    }

    - (void) tick
    {
    @autoreleasepool
    {
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        WineHeadsetScene* current;

        if (busy) return;
        /* most of Wine's programs have no window: they look for one now and then */
        if (!scene && now - looked < NSEC_PER_SEC / 6) return;
        looked = now;
        if (!home_shows() && home_age() > 4)
        {
            [self stop];
            return;
        }
        current = copy_scene(main_window);
        [self setMainWindow:current ? current->windows[current->window_count - 1].window : nil];
        [scene release];
        scene = [current retain];

        /* what was drawn before the home showed was not copied: it is drawn again */
        if (!current || !current->missing) missing_since = 0;
        else
        {
            if (!missing_since) missing_since = now;
            if (now - missing_since > NSEC_PER_SEC / 4 && now - missing_since < 8 * NSEC_PER_SEC && now - asked_to_draw > NSEC_PER_SEC)
            {
                [self tell:main_window shown:YES redraw:YES];
                asked_to_draw = now;
            }
        }

        busy = YES;
        dispatch_async(work, ^{
            @autoreleasepool
            {
                struct mvr_poll_response response = { 0 };
                [self show:current into:&response];
                dispatch_async(dispatch_get_main_queue(), ^{
                    busy = NO;
                    for (uint32_t i = 0; i < response.event_count; i++) [self handle:&response.events[i]];
                });
            }
        });
        [current release];
    }
    }

    /* ---- on `work` ---- */

    - (void) disconnect
    {
        if (fd >= 0) close(fd);
        fd = -1;
        width = height = 0;
        [drawn release];
        drawn = nil;
        for (int i = 0; i < 3; i++)
        {
            [textures[i] release];
            textures[i] = nil;
            if (surfaces[i]) CFRelease(surfaces[i]);
            surfaces[i] = NULL;
        }
    }

    - (BOOL) connect
    {
        struct sockaddr_in address = { .sin_len = sizeof(address), .sin_family = AF_INET, .sin_port = htons(home_port),
                                       .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
        struct mvr_hello hello = { MVR_VERSION, getpid(), 0 };
        struct timeval timeout = { 1, 0 };
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        uint32_t result;
        int on = 1;

        if (now - tried < NSEC_PER_SEC) return NO;
        tried = now;
        if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return NO;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        strlcpy(hello.application_name, program_name, sizeof(hello.application_name));
        if (connect(fd, (struct sockaddr*)&address, sizeof(address)) ||
            !exchange(fd, MVR_HELLO, &hello, sizeof(hello), &result, sizeof(result)))
        {
            [self disconnect];
            return NO;
        }
        return YES;
    }

    - (BOOL) openFor:(WineHeadsetScene*)wanted
    {
        int new_width = MAX(64, lround(wanted->canvas.size.width * wanted->scale));
        int new_height = MAX(64, lround(wanted->canvas.size.height * wanted->scale));
        struct mvr_open request = { new_width, new_height, wanted->scale, 3, { 0 }, wanted->kind };
        uint32_t result;

        if (textures[0] && new_width == width && new_height == height && wanted->kind == kind && wanted->scale == scale)
            return YES;
        for (int i = 0; i < 3; i++)
        {
            [textures[i] release];
            textures[i] = nil;
            if (surfaces[i]) CFRelease(surfaces[i]);
            if (!(surfaces[i] = create_shared_surface(new_width, new_height))) return NO;
            if (!(textures[i] = create_surface_texture(surfaces[i], YES))) return NO;
            request.iosurface_ids[i] = IOSurfaceGetID(surfaces[i]);
        }
        width = new_width;
        height = new_height;
        kind = wanted->kind;
        scale = wanted->scale;
        newest = 2;
        serial = 0;
        [drawn release];
        drawn = nil;
        return exchange(fd, MVR_PANEL_OPEN, &request, sizeof(request), &result, sizeof(result));
    }

    - (BOOL) draw:(WineHeadsetScene*)wanted
    {
        int index = (newest + 1) % 3;
        id<MTLCommandBuffer> cmd = [command_queue commandBuffer];
        id<MTLRenderCommandEncoder> enc = begin_drawing(cmd, textures[index]);
        CGRect canvas = wanted->canvas;

        for (int i = 0; i < wanted->part_count; i++)
        {
            const struct part* part = &wanted->parts[i];
            id<MTLTexture> texture = [create_surface_texture(part->surface, NO) autorelease];
            CGRect seen = CGRectIntersection(part->rect, part->clip);
            struct quad quad = { .opaque = part->opaque };

            if (!texture || CGRectIsEmpty(seen)) continue;
            quad.rect[0] = (seen.origin.x - canvas.origin.x) / canvas.size.width;
            quad.rect[1] = (seen.origin.y - canvas.origin.y) / canvas.size.height;
            quad.rect[2] = quad.rect[0] + seen.size.width / canvas.size.width;
            quad.rect[3] = quad.rect[1] + seen.size.height / canvas.size.height;
            quad.uv[0] = (seen.origin.x - part->rect.origin.x) / part->rect.size.width;
            quad.uv[1] = (seen.origin.y - part->rect.origin.y) / part->rect.size.height;
            quad.uv[2] = quad.uv[0] + seen.size.width / part->rect.size.width;
            quad.uv[3] = quad.uv[1] + seen.size.height / part->rect.size.height;
            draw_quad(enc, texture, &quad);
        }
        [enc endEncoding];
        [cmd commit];
        [cmd waitUntilCompleted];
        if (cmd.status != MTLCommandBufferStatusCompleted) return NO;
        newest = index;
        if (!++serial) serial = 1;
        return YES;
    }

    - (void) show:(WineHeadsetScene*)wanted into:(struct mvr_poll_response*)response
    {
        uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        struct mvr_poll poll;

        if (!wanted || !wanted->part_count)
        {
            /* no window for a moment, as when a launcher gives way to its game: its screen does not go at once */
            if (fd >= 0 && drawn && !idle_until) idle_until = now + NSEC_PER_SEC;
            if (fd >= 0 && now >= idle_until) [self disconnect];
            return;
        }
        idle_until = 0;
        if (!set_up_drawing() || (fd < 0 && ![self connect])) return;
        if (![self openFor:wanted])
        {
            [self disconnect];
            return;
        }
        if (![wanted looksLike:drawn] && [self draw:wanted])
        {
            [wanted retain];
            [drawn release];
            drawn = wanted;
        }
        poll.image = newest;
        poll.serial = serial;
        if (!exchange(fd, MVR_PANEL_POLL, &poll, sizeof(poll), response, sizeof(*response)))
        {
            memset(response, 0, sizeof(*response));
            [self disconnect];
            return;
        }
        response->event_count = MIN(response->event_count, ARRAY_SIZE(response->events));
    }

    /* ---- what the controllers did; on the main thread ---- */

    - (void) forgetPointer
    {
        pressed = nil;
        [[WineApplicationController sharedController] headsetPointerLeft];
    }

    - (void) handle:(const struct mvr_event*)event
    {
        WineApplicationController* controller = [WineApplicationController sharedController];
        WineWindow* window = nil;
        CGPoint point;
        double notch;
        int x, y;

        if (event->type == MVR_PANEL_LEAVE)
        {
            [self forgetPointer];
            return;
        }
        if (!scene) return;
        point = CGPointMake(scene->canvas.origin.x + event->x, scene->canvas.origin.y + event->y);
        for (int i = 0; i < scene->window_count && !window; i++)
            if (CGRectContainsPoint(scene->windows[i].rect, point)) window = scene->windows[i].window;
        if (!window) window = scene->windows[scene->window_count - 1].window;
        if (pressed)
            for (int i = 0; i < scene->window_count; i++)
                if (scene->windows[i].window == pressed) window = pressed;

        switch (event->type)
        {
        case MVR_PANEL_MOVE:
            [controller headsetPointerAt:point in:window];
            break;
        case MVR_PANEL_DOWN:
            pressed = window;
            [controller headsetPointerAt:point in:window];
            [controller headsetButton:0 pressed:YES in:window];
            break;
        case MVR_PANEL_UP:
            [controller headsetPointerAt:point in:window];
            [controller headsetButton:0 pressed:NO in:window];
            pressed = nil;
            break;
        case MVR_PANEL_BACK:
            /* B or Y: a game's menu is under Escape, and a window's under the right button */
            if (scene->kind == MVR_PANEL_GAME) [controller headsetEscapeIn:window];
            else
            {
                [controller headsetPointerAt:point in:window];
                [controller headsetButton:1 pressed:YES in:window];
                [controller headsetButton:1 pressed:NO in:window];
            }
            break;
        case MVR_PANEL_SCROLL:
            /* a notch is about 53 points; a game counts whole ones */
            notch = scene->kind == MVR_PANEL_GAME ? 120 : 30;
            scroll_x -= event->dx * 120 / 53;
            scroll_y += event->dy * 120 / 53;
            x = (int)(scroll_x / notch) * notch;
            y = (int)(scroll_y / notch) * notch;
            scroll_x -= x;
            scroll_y -= y;
            [controller headsetPointerAt:point in:window];
            if (x || y) [controller headsetScrollX:x y:y in:window];
            break;
        }
    }

@end


/***********************************************************************
 *              macdrv_start_headset_screens
 *
 * Waits for a headset to show MetalVR's home.
 */
void macdrv_start_headset_screens(const char* program)
{
@autoreleasepool
{
    static WineHeadsetScreen* screen;
    const char* port = getenv("METALVR_PORT");
    NSString* name;
    dispatch_block_t shows;
    int token;

    strlcpy(program_name, program, sizeof(program_name));
    home_port = port && atoi(port) > 0 ? atoi(port) : MVR_PORT;
    name = [HOME_NOTIFICATION stringByAppendingFormat:@"%u", home_port];
    screen = [[WineHeadsetScreen alloc] init];
    shows = ^{
        if (!home_shows() && home_age() > 3) return;
        watch_metal_layers();
        if (!is_ignored_program()) [screen start];
    };
    if (notify_register_check(name.UTF8String, &home_token) != NOTIFY_STATUS_OK) return;
    notify_register_dispatch(name.UTF8String, &token, dispatch_get_main_queue(), ^(int t) { shows(); });
    dispatch_async(dispatch_get_main_queue(), shows);
}
}
