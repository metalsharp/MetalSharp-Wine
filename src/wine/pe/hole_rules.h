/* Which parts of a GL window's layer show: which child windows get a hole in
 * it, when its visible region is used, and which window events change it.
 *
 * Plain C with no Windows headers, so the host tests can include it. */
#pragma once

/* WS_EX_TRANSPARENT (winuser.h). */
#define WMGL_EX_STYLE_TRANSPARENT 0x00000020UL

/* A child window's hole lets what Wine painted for the child show through the
 * GL layer. A WS_EX_TRANSPARENT child does not hide what is under it, and an
 * application can draw that child's content with GL into the parent: the GL
 * layer must show through it, so it gets no hole. */
static inline int wmgl_ex_style_needs_hole( unsigned long ex_style )
{
    return !(ex_style & WMGL_EX_STYLE_TRANSPARENT);
}

/* A visible region of `count` rectangles masks the layer when it fits in the
 * placement (`max` rectangles); none at all means the window is wholly
 * covered. A larger one leaves the window to the holes. */
static inline int wmgl_visible_region_fits( unsigned long count, unsigned long max )
{
    return count <= max;
}

/* EVENT_OBJECT_* (winuser.h) after which a window may cover a GL window or
 * stop covering it: created, destroyed, shown, hidden, put above or below
 * another, moved or resized, given to another parent. */
static inline int wmgl_event_changes_cover( unsigned long event )
{
    switch (event)
    {
    case 0x8000: case 0x8001: case 0x8002: case 0x8003: case 0x8004: case 0x800b: case 0x800f:
        return 1;
    }
    return 0;
}

/* Whether a window that changed (left, top, right, bottom, in screen
 * pixels) overlaps a GL window's: only then can it have changed what of
 * the GL window shows. Rectangles that only touch do not overlap. */
static inline int wmgl_rects_overlap( int l1, int t1, int r1, int b1, int l2, int t2, int r2, int b2 )
{
    return l1 < r2 && l2 < r1 && t1 < b2 && t2 < b1;
}
