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
