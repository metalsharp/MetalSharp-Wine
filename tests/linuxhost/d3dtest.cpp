/* libs: d3d11 dxgi user32 gdi32 */
// d3dtest: Direct3D 11 through the Linux engine. 1) device, clear an offscreen target, read a pixel back;
// 2) a window with a flip swapchain, cleared to changing colours and presented for about 3 s.
// Prints each step's result; exit 0 when every step worked.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
  return DefWindowProcW(h, m, w, l);
}

int main() {
  ID3D11Device *dev = nullptr;
  ID3D11DeviceContext *ctx = nullptr;
  D3D_FEATURE_LEVEL got;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev,
                                 &got, &ctx);
  printf("D3D11CreateDevice: %08lx, feature level %x\n", hr, got);
  if (FAILED(hr)) return 1;

  IDXGIDevice *dxgidev; dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgidev);
  IDXGIAdapter *adapter; dxgidev->GetAdapter(&adapter);
  DXGI_ADAPTER_DESC ad; adapter->GetDesc(&ad);
  printf("adapter: %ls, vendor %04x device %04x, %llu MB\n", ad.Description, ad.VendorId, ad.DeviceId,
         (unsigned long long)ad.DedicatedVideoMemory >> 20);

  D3D11_TEXTURE2D_DESC td = {64, 64, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                             D3D11_BIND_RENDER_TARGET, 0, 0};
  ID3D11Texture2D *rt; hr = dev->CreateTexture2D(&td, nullptr, &rt);
  ID3D11RenderTargetView *rtv; dev->CreateRenderTargetView(rt, nullptr, &rtv);
  const float color[4] = {1.0f, 0.5f, 0.25f, 1.0f};
  ctx->ClearRenderTargetView(rtv, color);
  td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
  ID3D11Texture2D *st; dev->CreateTexture2D(&td, nullptr, &st);
  ctx->CopyResource(st, rt);
  D3D11_MAPPED_SUBRESOURCE map; hr = ctx->Map(st, 0, D3D11_MAP_READ, 0, &map);
  unsigned char *p = (unsigned char *)map.pData;
  printf("offscreen clear: map %08lx, pixel %02x %02x %02x %02x (expect ff 80 40 ff)\n", hr, p[0], p[1], p[2], p[3]);
  bool ok = SUCCEEDED(hr) && p[0] == 0xff && p[1] >= 0x7f && p[1] <= 0x80 && p[2] >= 0x3f && p[2] <= 0x40;
  ctx->Unmap(st, 0);

  WNDCLASSW wc = {}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"d3dtest";
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowW(L"d3dtest", L"d3dtest", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 640, 360, nullptr,
                            nullptr, wc.hInstance, nullptr);
  IDXGIFactory2 *factory; adapter->GetParent(__uuidof(IDXGIFactory2), (void **)&factory);
  DXGI_SWAP_CHAIN_DESC1 sd = {}; sd.Width = 640; sd.Height = 360; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  IDXGISwapChain1 *sc = nullptr;
  hr = factory->CreateSwapChainForHwnd(dev, hwnd, &sd, nullptr, nullptr, &sc);
  printf("CreateSwapChainForHwnd: %08lx\n", hr);
  if (FAILED(hr)) return 2;
  int presented = 0;
  DWORD start = GetTickCount();
  while (GetTickCount() - start < 3000) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    ID3D11Texture2D *back; sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back);
    ID3D11RenderTargetView *bv; dev->CreateRenderTargetView(back, nullptr, &bv);
    float t = (GetTickCount() - start) / 3000.0f;
    const float c[4] = {t, 0.3f, 1.0f - t, 1.0f};
    ctx->ClearRenderTargetView(bv, c);
    bv->Release(); back->Release();
    if (SUCCEEDED(sc->Present(1, 0))) presented++;
  }
  printf("presented %d frames in 3 s\n", presented);
  ok = ok && presented >= 20 && presented <= 6000;   // more than any display shows: the frames were dropped
  printf("d3dtest: %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 3;
}
