#include "core/metal/hud.h"

#import <Foundation/Foundation.h>
#include <TargetConditionals.h>

#if TARGET_OS_OSX
#import <objc/message.h>
#import <objc/runtime.h>

#include <cstdint>
#include <mutex>
#endif

namespace wmgl {

#if TARGET_OS_OSX

// The HUD has no public interface for text. QuartzCore's _CADeveloperHUDProperties takes labels, and from macOS 27 on
// the HUD's own MTLHUDService takes metrics, which show a text in the same place (Mullion's winemetal does the same).
// MTLHUDService exists only in a process whose HUD is on. Every method is looked up before it is called, so that a
// macOS that changes them shows no line instead of an exception.
void showNameInMetalHud() {
    static std::once_flag once;
    std::call_once(once, [] {
        const bool metrics = NSProcessInfo.processInfo.operatingSystemVersion.majorVersion >= 27;
        Class service = objc_lookUpClass(metrics ? "MTLHUDService" : "_CADeveloperHUDProperties");
        const SEL instance = sel_registerName("instance");
        const SEL add = sel_registerName(metrics ? "insertMetric:after:name:unit:nameColor:valueColor:visualType:options:"
                                                 : "addLabel:after:");
        const SEL update = sel_registerName("updateLabel:value:");
        if (!service || ![service respondsToSelector:instance]) return;
        id hud = reinterpret_cast<id (*)(id, SEL)>(objc_msgSend)(service, instance);
        if (![hud respondsToSelector:add] || ![hud respondsToSelector:update]) return;

        NSString* const label = @"com.github.metalsharp.winemetalgl-version";
        NSString* const after = @"com.apple.hud-graph.default";
        if (metrics) {
            using Insert = BOOL (*)(id, SEL, id, id, id, id, uint32_t, uint32_t, uint32_t, uint64_t);
            reinterpret_cast<Insert>(objc_msgSend)(hud, add, label, after, @"", @"", UINT32_MAX, UINT32_MAX, 1, 0);
        } else {
            reinterpret_cast<BOOL (*)(id, SEL, id, id)>(objc_msgSend)(hud, add, label, after);
        }
        reinterpret_cast<void (*)(id, SEL, id, id)>(objc_msgSend)(hud, update, label, @"WineMetalGL " WMGL_VERSION);
    });
}

#else

void showNameInMetalHud() {}

#endif

}  // namespace wmgl
