/* Windows above a GL window that are not its children: a sibling panel over
 * part of it, and a sibling whose window region (SetWindowRgn) is smaller
 * than its rectangle. The Wine module masks the GL layer to the GL window's
 * visible region (src/wine/pe/winemetalgl.c, visible_region). First checks
 * that region as user32 gives it (what the mask is made from): it leaves out
 * the panel and the region, and keeps the rest, including the corner of the
 * shaped sibling's rectangle outside its region. Then the window keeps
 * rendering and presenting while the siblings are shown, moved, put below
 * and above it, hidden and destroyed. */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>

static int draw( HDC dc, float red, float green, float blue )
{
    unsigned char px[4] = {0};

    glClearColor( red, green, blue, 1.0f );
    glClear( GL_COLOR_BUFFER_BIT );
    glReadPixels( 32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px );
    if (!SwapBuffers( dc )) return 0;
    if (abs( px[0] - (int)(red * 255.0f + 0.5f) ) > 1 || abs( px[1] - (int)(green * 255.0f + 0.5f) ) > 1 ||
        abs( px[2] - (int)(blue * 255.0f + 0.5f) ) > 1)
    {
        printf( "read back %u,%u,%u for %.1f,%.1f,%.1f\n", px[0], px[1], px[2], red, green, blue );
        return 0;
    }
    return 1;
}

/* Whether a point of the GL window's client area (x, y) is in its visible
 * region: -1 when user32 gives no region. */
static int visible_at( HWND gl, int x, int y )
{
    HRGN region = CreateRectRgn( 0, 0, 0, 0 );
    POINT pt = {x, y};
    HDC dc;
    int got = 0, in;

    if ((dc = GetDCEx( gl, NULL, DCX_CACHE | DCX_CLIPSIBLINGS | DCX_CLIPCHILDREN )))
    {
        got = GetRandomRgn( dc, region, SYSRGN );   /* screen coordinates */
        ReleaseDC( gl, dc );
    }
    ClientToScreen( gl, &pt );
    in = got == 1 ? PtInRegion( region, pt.x, pt.y ) != 0 : -1;
    DeleteObject( region );
    return in;
}

int main(void)
{
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                 PFD_TYPE_RGBA, 32};
    HWND top, gl, panel, shaped;
    HDC dc;
    HGLRC context;
    int format, round;

    top = CreateWindowA( "STATIC", "wmgl", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0, 160, 120, NULL, NULL, NULL,
                         NULL );
    if (!top) return 11;
    /* the GL window: a child of the top-level window, clipping its siblings as a GL window must */
    gl = CreateWindowA( "STATIC", "gl", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN, 0, 0, 160, 120, top,
                        NULL, NULL, NULL );
    if (!gl) return 12;
    dc = GetDC( gl );
    format = ChoosePixelFormat( dc, &pfd );
    if (!format || !SetPixelFormat( dc, format, &pfd )) return 13;
    if (!(context = wglCreateContext( dc )) || !wglMakeCurrent( dc, context )) return 14;
    glViewport( 0, 0, 160, 120 );
    if (!draw( dc, 0.2f, 0.4f, 0.6f )) return 15;

    /* above the GL window: a panel over its left part, and a sibling
     * whose 40x40 rectangle at (100,10) shows only the 20x20 region at its top left */
    panel = CreateWindowA( "STATIC", "panel", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 48, 120, top, NULL, NULL,
                           NULL );
    shaped = CreateWindowA( "STATIC", "shaped", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 100, 10, 40, 40, top, NULL,
                            NULL, NULL );
    if (!panel || !shaped) return 16;
    SetWindowPos( panel, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE );
    SetWindowPos( shaped, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE );
    if (!SetWindowRgn( shaped, CreateRectRgn( 0, 0, 20, 20 ), TRUE )) return 17;
    printf( "WINEMETALGL_SIBLING_OVER_GL_CREATED\n" );

    if (visible_at( gl, 80, 60 ) != 1) { printf( "open part: %d\n", visible_at( gl, 80, 60 ) ); return 18; }
    if (visible_at( gl, 20, 60 ) != 0) { printf( "under the panel: %d\n", visible_at( gl, 20, 60 ) ); return 19; }
    if (visible_at( gl, 105, 15 ) != 0) { printf( "under the region: %d\n", visible_at( gl, 105, 15 ) ); return 20; }
    if (visible_at( gl, 135, 45 ) != 1) { printf( "outside the region: %d\n", visible_at( gl, 135, 45 ) ); return 21; }
    printf( "WINEMETALGL_SIBLING_REGION_OK\n" );

    for (round = 0; round < 4; round++)
    {
        if (!draw( dc, 0.1f * (round + 1), 0.5f, 0.9f - 0.1f * round )) return 22;
        MoveWindow( panel, 0, 0, 40 + round * 4, 120, TRUE );
        SetWindowPos( shaped, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE );
        if (visible_at( gl, 105, 15 ) != 1) { printf( "shaped sibling below: %d\n", visible_at( gl, 105, 15 ) ); return 23; }
        ShowWindow( panel, SW_HIDE );
        if (visible_at( gl, 20, 60 ) != 1) { printf( "panel hidden: %d\n", visible_at( gl, 20, 60 ) ); return 24; }
        if (!draw( dc, 0.9f - 0.1f * round, 0.3f, 0.1f * (round + 1) )) return 25;
        ShowWindow( panel, SW_SHOW );
        SetWindowPos( shaped, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE );
    }
    DestroyWindow( shaped );
    if (!draw( dc, 0.5f, 0.5f, 0.5f )) return 26;
    DestroyWindow( panel );
    if (visible_at( gl, 20, 60 ) != 1) return 27;
    if (!draw( dc, 0.3f, 0.6f, 0.9f )) return 28;
    printf( "WINEMETALGL_SIBLING_OVER_GL_OK\n" );

    wglMakeCurrent( NULL, NULL );
    wglDeleteContext( context );
    ReleaseDC( gl, dc );
    DestroyWindow( top );
    return 0;
}
