/* libs: opengl32 gdi32 user32 */
/* gltest: OpenGL through the Linux engine. A window with a WGL context, GL_VERSION/GL_RENDERER, a clear read back with
 * glReadPixels, a VBO draw read back, then about 3 s of SwapBuffers with changing colours. Exit 0 when all worked. */
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
int main(void) {
  WNDCLASSA wc = {0}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "gltest";
  wc.style = CS_OWNDC; RegisterClassA(&wc);
  HWND hwnd = CreateWindowA("gltest", "gltest", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 120, 120, 640, 360, NULL, NULL, wc.hInstance, NULL);
  HDC dc = GetDC(hwnd);
  PIXELFORMATDESCRIPTOR pfd = {sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32};
  pfd.cDepthBits = 24;
  int format = ChoosePixelFormat(dc, &pfd);
  printf("ChoosePixelFormat: %d, SetPixelFormat: %d\n", format, SetPixelFormat(dc, format, &pfd));
  HGLRC rc = wglCreateContext(dc);
  printf("wglCreateContext: %p, wglMakeCurrent: %d\n", (void *)rc, wglMakeCurrent(dc, rc));
  if (!rc) return 1;
  printf("GL_VERSION: %s\nGL_RENDERER: %s\nGL_VENDOR: %s\n", glGetString(GL_VERSION), glGetString(GL_RENDERER), glGetString(GL_VENDOR));
  glViewport(0, 0, 640, 360);
  glClearColor(1.0f, 0.5f, 0.25f, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
  unsigned char px[4] = {0}; glReadPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  printf("clear readback: %02x %02x %02x %02x (expect ff 80 40 ff), glGetError %#x\n", px[0], px[1], px[2], px[3], glGetError());
  int ok = px[0] == 0xff && px[1] >= 0x7f && px[1] <= 0x80 && px[2] >= 0x3f && px[2] <= 0x40;
  /* a client-array draw (pointers translated by the bridge) */
  static const float tri[] = {-1, -1, 3, -1, -1, 3};
  glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
  glColor4f(0.0f, 1.0f, 0.0f, 1.0f);
  glEnableClientState(GL_VERTEX_ARRAY); glVertexPointer(2, GL_FLOAT, 0, tri); glDrawArrays(GL_TRIANGLES, 0, 3);
  glReadPixels(320, 180, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
  printf("client-array draw readback: %02x %02x %02x %02x (expect 00 ff 00 ff), glGetError %#x\n", px[0], px[1], px[2], px[3], glGetError());
  ok = ok && px[0] == 0 && px[1] == 0xff && px[2] == 0;
  int frames = 0; DWORD start = GetTickCount();
  while (GetTickCount() - start < 3000) {
    MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    float t = (GetTickCount() - start) / 3000.0f;
    glClearColor(t, 0.3f, 1.0f - t, 1.0f); glClear(GL_COLOR_BUFFER_BIT);
    if (SwapBuffers(dc)) frames++;
  }
  printf("swapped %d frames in 3 s\n", frames);
  ok = ok && frames >= 20;
  wglMakeCurrent(NULL, NULL); wglDeleteContext(rc);
  printf("gltest: %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 3;
}
