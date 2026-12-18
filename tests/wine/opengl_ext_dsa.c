/* GL_EXT_direct_state_access through the Wine module. The commands that
 * write a pointer through a pointer write one of the caller's size: what
 * follows it in a 32-bit program's memory stays as it was.
 * Prints WINEMETALGL_EXT_DSA_OK. */
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <string.h>

#define FUNCS(X) X(PFNGLNAMEDBUFFERDATAEXTPROC, glNamedBufferDataEXT) X(PFNGLMAPNAMEDBUFFEREXTPROC, glMapNamedBufferEXT) \
    X(PFNGLUNMAPNAMEDBUFFEREXTPROC, glUnmapNamedBufferEXT) X(PFNGLGETNAMEDBUFFERPOINTERVEXTPROC, glGetNamedBufferPointervEXT) \
    X(PFNGLGETNAMEDBUFFERSUBDATAEXTPROC, glGetNamedBufferSubDataEXT) \
    X(PFNGLMULTITEXCOORDPOINTEREXTPROC, glMultiTexCoordPointerEXT) X(PFNGLGETPOINTERINDEXEDVEXTPROC, glGetPointerIndexedvEXT) \
    X(PFNGLGETPOINTERI_VEXTPROC, glGetPointeri_vEXT) X(PFNGLGENVERTEXARRAYSPROC, glGenVertexArrays) \
    X(PFNGLVERTEXARRAYVERTEXOFFSETEXTPROC, glVertexArrayVertexOffsetEXT) \
    X(PFNGLVERTEXARRAYVERTEXATTRIBOFFSETEXTPROC, glVertexArrayVertexAttribOffsetEXT) \
    X(PFNGLGETVERTEXARRAYPOINTERVEXTPROC, glGetVertexArrayPointervEXT) \
    X(PFNGLGETVERTEXARRAYPOINTERI_VEXTPROC, glGetVertexArrayPointeri_vEXT) \
    X(PFNGLMATRIXTRANSLATEFEXTPROC, glMatrixTranslatefEXT) X(PFNGLTEXTUREIMAGE2DEXTPROC, glTextureImage2DEXT) \
    X(PFNGLGETTEXTUREIMAGEEXTPROC, glGetTextureImageEXT)
#define DECLARE(type, name) static type p_##name;
FUNCS(DECLARE)
#define LOAD(type, name) if (!(p_##name = (type)wglGetProcAddress( #name ))) { printf( "missing %s\n", #name ); return 1; }

static LRESULT CALLBACK proc( HWND h, UINT m, WPARAM w, LPARAM l ) { return DefWindowProcA( h, m, w, l ); }

/* A pointer and what lies behind it. */
static struct { void *pointer; unsigned int after; } out;

static int wrong( const char *command, const void *want )
{
    const int bad = out.pointer != want || out.after != 0xdeadbeef;
    if (bad) printf( "%s: %p (want %p), then %#x\n", command, out.pointer, want, out.after );
    out.pointer = &out;
    out.after = 0xdeadbeef;
    return bad;
}

int main(void)
{
    static const float coordinates[8];
    static const unsigned char green[4] = {0, 255, 0, 255};
    PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
    WNDCLASSA wc = {0};
    unsigned char texel[4] = {0};
    unsigned int value = 0, *mapped;
    float matrix[16];
    GLuint array = 0;
    HWND hwnd;
    HDC dc;
    HGLRC context;

    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA( NULL );
    wc.lpszClassName = "wmgl";
    wc.style = CS_OWNDC;
    RegisterClassA( &wc );
    hwnd = CreateWindowA( "wmgl", "wmgl", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL );
    dc = GetDC( hwnd );
    SetPixelFormat( dc, ChoosePixelFormat( dc, &pfd ), &pfd );
    if (!(context = wglCreateContext( dc )) || !wglMakeCurrent( dc, context )) { printf( "no context\n" ); return 1; }
    FUNCS(LOAD)
    out.pointer = &out;
    out.after = 0xdeadbeef;

    p_glNamedBufferDataEXT( 41, 16, NULL, GL_STATIC_DRAW );  /* a name glGenBuffers did not give */
    mapped = p_glMapNamedBufferEXT( 41, GL_WRITE_ONLY );
    if (!mapped) { printf( "not mapped\n" ); return 2; }
    mapped[3] = 0x12345678;
    p_glGetNamedBufferPointervEXT( 41, GL_BUFFER_MAP_POINTER, &out.pointer );
    if (wrong( "glGetNamedBufferPointervEXT", mapped )) return 3;
    p_glUnmapNamedBufferEXT( 41 );
    p_glGetNamedBufferSubDataEXT( 41, 12, 4, &value );
    if (value != 0x12345678) { printf( "buffer %#x\n", value ); return 4; }

    p_glMultiTexCoordPointerEXT( GL_TEXTURE2, 2, GL_FLOAT, 0, coordinates );
    p_glGetPointerIndexedvEXT( GL_TEXTURE_COORD_ARRAY_POINTER, 2, &out.pointer );
    if (wrong( "glGetPointerIndexedvEXT", coordinates )) return 5;
    p_glGetPointeri_vEXT( GL_TEXTURE_COORD_ARRAY_POINTER, 2, &out.pointer );
    if (wrong( "glGetPointeri_vEXT", coordinates )) return 6;

    p_glGenVertexArrays( 1, &array );
    p_glVertexArrayVertexOffsetEXT( array, 41, 2, GL_FLOAT, 0, 4 );
    p_glVertexArrayVertexAttribOffsetEXT( array, 41, 6, 1, GL_FLOAT, GL_FALSE, 0, 8 );
    p_glGetVertexArrayPointervEXT( array, GL_VERTEX_ARRAY_POINTER, &out.pointer );
    if (wrong( "glGetVertexArrayPointervEXT", (void *)4 )) return 7;
    p_glGetVertexArrayPointeri_vEXT( array, 6, GL_VERTEX_ATTRIB_ARRAY_POINTER, &out.pointer );
    if (wrong( "glGetVertexArrayPointeri_vEXT", (void *)8 )) return 8;

    p_glMatrixTranslatefEXT( GL_PROJECTION, 1, 2, 3 );
    glGetFloatv( GL_PROJECTION_MATRIX, matrix );
    if (matrix[12] != 1 || matrix[14] != 3) { printf( "matrix %g %g\n", matrix[12], matrix[14] ); return 9; }
    p_glTextureImage2DEXT( 42, GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, green );
    p_glGetTextureImageEXT( 42, GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel );
    if (memcmp( texel, green, 4 )) { printf( "texel %u %u %u\n", texel[0], texel[1], texel[2] ); return 10; }

    value = glGetError();
    if (value != GL_NO_ERROR) { printf( "error %#x\n", value ); return 11; }
    printf( "WINEMETALGL_EXT_DSA_OK\n" );
    wglMakeCurrent( NULL, NULL );
    wglDeleteContext( context );
    ReleaseDC( hwnd, dc );
    DestroyWindow( hwnd );
    return 0;
}
