/* Which child windows get a hole in their parent's GL layer.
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
