/* archs: x86_64 */
/* libs: d3d11 dxgi dxguid */
/* sharednt: a texture drawn on one Direct3D 11 device and read on another, shared through an NT handle
 * (IDXGIResource1::CreateSharedHandle, ID3D11Device1::OpenSharedResource1), as AVPro Video hands a video's frames to a
 * game, and through a legacy handle, each with and without a keyed mutex. No window. Run it on each graphics lane
 * (GRAPHICS_BACKEND). Prints "passed" or what went wrong; exits 0 on success. */
#define COBJMACROS
#include <windows.h>
#include <stdio.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>

#define EXPECTED 0xffff8040u

static const char *step;
static HRESULT hr;
/* runs a call and leaves the test with its name when it fails */
#define TRY(name, call) do { step = name; hr = (call); if (FAILED(hr)) return FALSE; } while (0)

static BOOL share(UINT misc) {
  static const float color[4] = {1.0f, 0.502f, 0.251f, 1.0f};
  D3D11_TEXTURE2D_DESC desc = {256, 256, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                               D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, misc};
  ID3D11Device *a, *b;
  ID3D11Device1 *b1;
  ID3D11DeviceContext *ca, *cb;
  ID3D11Texture2D *texture, *opened, *copy;
  ID3D11RenderTargetView *rtv;
  IDXGIKeyedMutex *mutex = NULL, *opened_mutex = NULL;
  D3D11_MAPPED_SUBRESOURCE map;
  HANDLE handle = NULL;
  UINT pixel;

  TRY("D3D11CreateDevice", D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                             NULL, 0, D3D11_SDK_VERSION, &a, NULL, &ca));
  TRY("the second D3D11CreateDevice", D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                                        D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION,
                                                        &b, NULL, &cb));
  TRY("ID3D11Device1", ID3D11Device_QueryInterface(b, &IID_ID3D11Device1, (void **)&b1));
  TRY("CreateTexture2D", ID3D11Device_CreateTexture2D(a, &desc, NULL, &texture));
  if (misc & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) {
    TRY("IDXGIKeyedMutex", ID3D11Texture2D_QueryInterface(texture, &IID_IDXGIKeyedMutex, (void **)&mutex));
    TRY("AcquireSync", IDXGIKeyedMutex_AcquireSync(mutex, 0, 1000));
  }
  TRY("CreateRenderTargetView", ID3D11Device_CreateRenderTargetView(a, (ID3D11Resource *)texture, NULL, &rtv));
  ID3D11DeviceContext_ClearRenderTargetView(ca, rtv, color);
  ID3D11DeviceContext_Flush(ca);
  if (mutex) TRY("ReleaseSync", IDXGIKeyedMutex_ReleaseSync(mutex, 0));

  if (misc & D3D11_RESOURCE_MISC_SHARED_NTHANDLE) {
    IDXGIResource1 *resource;
    TRY("IDXGIResource1", ID3D11Texture2D_QueryInterface(texture, &IID_IDXGIResource1, (void **)&resource));
    TRY("CreateSharedHandle", IDXGIResource1_CreateSharedHandle(resource, NULL, DXGI_SHARED_RESOURCE_READ |
                                                                DXGI_SHARED_RESOURCE_WRITE, NULL, &handle));
    TRY("OpenSharedResource1", ID3D11Device1_OpenSharedResource1(b1, handle, &IID_ID3D11Texture2D, (void **)&opened));
    CloseHandle(handle);
  } else {
    IDXGIResource *resource;
    TRY("IDXGIResource", ID3D11Texture2D_QueryInterface(texture, &IID_IDXGIResource, (void **)&resource));
    TRY("GetSharedHandle", IDXGIResource_GetSharedHandle(resource, &handle));
    TRY("OpenSharedResource", ID3D11Device_OpenSharedResource(b, handle, &IID_ID3D11Texture2D, (void **)&opened));
  }
  Sleep(50); /* without a mutex nothing orders the two devices' work */
  if (mutex) {
    TRY("the opened texture's IDXGIKeyedMutex",
        ID3D11Texture2D_QueryInterface(opened, &IID_IDXGIKeyedMutex, (void **)&opened_mutex));
    TRY("the opened texture's AcquireSync", IDXGIKeyedMutex_AcquireSync(opened_mutex, 0, 1000));
  }
  desc.Usage = D3D11_USAGE_STAGING;
  desc.BindFlags = desc.MiscFlags = 0;
  desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  TRY("CreateTexture2D for reading", ID3D11Device_CreateTexture2D(b, &desc, NULL, &copy));
  ID3D11DeviceContext_CopyResource(cb, (ID3D11Resource *)copy, (ID3D11Resource *)opened);
  TRY("Map", ID3D11DeviceContext_Map(cb, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &map));
  pixel = *(UINT *)map.pData;
  ID3D11DeviceContext_Unmap(cb, (ID3D11Resource *)copy, 0);
  if (pixel == EXPECTED) return TRUE;
  step = "the other device's copy";
  hr = pixel;
  return FALSE;
}

int main(void) {
  static const struct { UINT misc; const char *name; } kinds[] = {
    {D3D11_RESOURCE_MISC_SHARED, "legacy handle"},
    {D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, "legacy handle, keyed mutex"},
    {D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED, "NT handle"},
    {D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX, "NT handle, keyed mutex"},
  };
  int failures = 0;

  setvbuf(stdout, NULL, _IONBF, 0);
  for (int i = 0; i < 4; i++)
    if (!share(kinds[i].misc)) {
      printf("wrong: %s: %s gave %#lx\n", kinds[i].name, step, hr);
      failures++;
    }
  printf(failures ? "failed: %d of 4\n" : "passed: 0 wrong results\n", failures);
  TerminateProcess(GetCurrentProcess(), failures != 0);
}
