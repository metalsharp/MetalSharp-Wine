/* A WS_EX_TRANSPARENT child window over a window with a GL drawable: the
 * child gets no hole in the window's layer (src/wine/pe/hole_rules.h). The
 * window keeps rendering and presenting while the child is shown, moved,
 * hidden, shown again and destroyed, next to an ordinary child. */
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
    /* 0.9 is 229.5 of 255, which may be stored as either neighbour. */
    if (abs( px[0] - (int)(red * 255.0f + 0.5f) ) > 1 || abs( px[1] - (int)(green * 255.0f + 0.5f) ) > 1 ||
        abs( px[2] - (int)(blue * 255.0f + 0.5f) ) > 1)
    {
        printf( "read back %u,%u,%u for %.1f,%.1f,%.1f\n", px[0], px[1], px[2], red, green, blue );
        return 0;
    }
    return 1;
}

int main(void)
{
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                 PFD_TYPE_RGBA, 32};
    HWND parent, transparent, ordinary;
    HDC dc;
    HGLRC context;
    int format, round;

    parent = CreateWindowA( "STATIC", "wmgl", WS_POPUP | WS_VISIBLE, 0, 0, 96, 96, NULL, NULL, NULL, NULL );
    if (!parent) return 11;
    dc = GetDC( parent );
    format = ChoosePixelFormat( dc, &pfd );
    if (!format || !SetPixelFormat( dc, format, &pfd )) return 12;
    if (!(context = wglCreateContext( dc )) || !wglMakeCurrent( dc, context )) return 13;
    glViewport( 0, 0, 96, 96 );
    if (!draw( dc, 0.2f, 0.4f, 0.6f )) return 14;

    transparent = CreateWindowExA( WS_EX_TRANSPARENT, "STATIC", "overlay", WS_CHILD | WS_VISIBLE, 16, 16, 48, 48, parent,
                                   NULL, NULL, NULL );
    ordinary = CreateWindowA( "STATIC", "plain", WS_CHILD | WS_VISIBLE, 70, 70, 20, 20, parent, NULL, NULL, NULL );
    if (!transparent || !ordinary) return 15;
    if (!(GetWindowLongW( transparent, GWL_EXSTYLE ) & WS_EX_TRANSPARENT)) return 16;
    printf( "WINEMETALGL_TRANSPARENT_CHILD_CREATED\n" );

    for (round = 0; round < 4; round++)
    {
        if (!draw( dc, 0.1f * (round + 1), 0.5f, 0.9f - 0.1f * round )) return 17;
        MoveWindow( transparent, 8 + round * 4, 8, 48, 48, TRUE );
        ShowWindow( transparent, SW_HIDE );
        if (!draw( dc, 0.9f - 0.1f * round, 0.3f, 0.1f * (round + 1) )) return 18;
        ShowWindow( transparent, SW_SHOW );
    }
    DestroyWindow( transparent );
    if (!draw( dc, 0.5f, 0.5f, 0.5f )) return 19;
    DestroyWindow( ordinary );
    if (!draw( dc, 0.3f, 0.6f, 0.9f )) return 20;
    printf( "WINEMETALGL_TRANSPARENT_CHILD_OK\n" );

    wglMakeCurrent( NULL, NULL );
    wglDeleteContext( context );
    ReleaseDC( parent, dc );
    DestroyWindow( parent );
    return 0;
}
