#include "../../src/wine/pe/hole_rules.h"
#include "test.h"

// A WS_EX_TRANSPARENT child window gets no hole in its parent's GL layer: the
// layer must show through it. Other child windows keep theirs.
TEST(wine_transparent_child_gets_no_hole) {
    const unsigned long WS_EX_CLIENTEDGE_ = 0x00000200UL, WS_EX_TOPMOST_ = 0x00000008UL, WS_EX_LAYERED_ = 0x00080000UL;
    CHECK(!wmgl_ex_style_needs_hole(0x00000020UL));
    CHECK(!wmgl_ex_style_needs_hole(0x00000020UL | WS_EX_CLIENTEDGE_));
    CHECK(!wmgl_ex_style_needs_hole(0x00000020UL | WS_EX_LAYERED_ | WS_EX_TOPMOST_));
    CHECK(wmgl_ex_style_needs_hole(0));
    CHECK(wmgl_ex_style_needs_hole(WS_EX_CLIENTEDGE_));
    CHECK(wmgl_ex_style_needs_hole(WS_EX_LAYERED_));
    CHECK(wmgl_ex_style_needs_hole(WS_EX_TOPMOST_));
}

// A GL window's visible region masks its layer when it fits in the placement;
// an empty one (the window wholly covered) fits too. A larger one does not.
TEST(wine_visible_region_fits) {
    CHECK(wmgl_visible_region_fits(0, 128));
    CHECK(wmgl_visible_region_fits(1, 128));
    CHECK(wmgl_visible_region_fits(128, 128));
    CHECK(!wmgl_visible_region_fits(129, 128));
    CHECK(!wmgl_visible_region_fits(100000, 128));
}

// The window events after which another window may cover a GL window or stop
// covering it; focus, name and value changes are not among them.
TEST(wine_events_that_change_cover) {
    const unsigned long CREATE = 0x8000, DESTROY = 0x8001, SHOW = 0x8002, HIDE = 0x8003, REORDER = 0x8004,
                        FOCUS = 0x8005, SELECTION = 0x8006, STATECHANGE = 0x800a, LOCATIONCHANGE = 0x800b,
                        NAMECHANGE = 0x800c, VALUECHANGE = 0x800e, PARENTCHANGE = 0x800f, SYSTEM_FOREGROUND = 0x0003;
    for (unsigned long event : {CREATE, DESTROY, SHOW, HIDE, REORDER, LOCATIONCHANGE, PARENTCHANGE})
        CHECK(wmgl_event_changes_cover(event));
    for (unsigned long event : {FOCUS, SELECTION, STATECHANGE, NAMECHANGE, VALUECHANGE, SYSTEM_FOREGROUND})
        CHECK(!wmgl_event_changes_cover(event));
}

// Only a changed window that overlaps a GL window can change what of it shows;
// one that only touches its edge, or lies apart, cannot.
TEST(wine_changed_window_overlaps_gl_window) {
    // GL window (543, 278)-(2802, 1960); a panel over its left part, a tab strip over its right edge
    CHECK(wmgl_rects_overlap(543, 278, 2802, 1960, 0, 278, 600, 1966));
    CHECK(wmgl_rects_overlap(543, 278, 2802, 1960, 2748, 375, 2802, 711));
    CHECK(wmgl_rects_overlap(543, 278, 2802, 1960, 1000, 500, 1100, 600));   // inside
    CHECK(wmgl_rects_overlap(1000, 500, 1100, 600, 543, 278, 2802, 1960));   // either order
    CHECK(!wmgl_rects_overlap(543, 278, 2802, 1960, 0, 278, 543, 1966));     // touches the left edge
    CHECK(!wmgl_rects_overlap(543, 278, 2802, 1960, 2802, 278, 3420, 2000)); // touches the right edge
    CHECK(!wmgl_rects_overlap(543, 278, 2802, 1960, 0, 0, 3420, 278));       // above, touching
    CHECK(!wmgl_rects_overlap(543, 278, 2802, 1960, 3000, 2100, 3100, 2200));
}
