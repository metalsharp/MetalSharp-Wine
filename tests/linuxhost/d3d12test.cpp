/* libs: d3d12 dxgi user32 gdi32 */
// d3d12test: Direct3D 12 through the Linux engine. 1) device, queue, a committed render target cleared through a
// command list, copied to a readback buffer, fence-waited with a Win32 event, pixel checked; 2) a window with a
// D3D12 flip swapchain, cleared to changing colours and presented for about 3 s. Exit 0 when every step worked.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdio>

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
  if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
  return DefWindowProcW(h, m, w, l);
}

#define CHECK(what, call) do { HRESULT hr_ = (call); printf("%s: %08lx\n", what, hr_); if (FAILED(hr_)) return 1; } while (0)

static ID3D12Device *dev;
static ID3D12CommandQueue *queue;
static ID3D12Fence *fence;
static UINT64 fence_value;
static HANDLE fence_event;

static bool wait_gpu() {
  fence_value++;
  queue->Signal(fence, fence_value);
  if (fence->GetCompletedValue() >= fence_value) return true;
  fence->SetEventOnCompletion(fence_value, fence_event);
  return WaitForSingleObject(fence_event, 5000) == WAIT_OBJECT_0;
}

int main() {
  IDXGIFactory4 *factory;
  CHECK("CreateDXGIFactory2", CreateDXGIFactory2(0, __uuidof(IDXGIFactory4), (void **)&factory));
  CHECK("D3D12CreateDevice", D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void **)&dev));
  D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
  dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
  printf("resource binding tier %d, tiled resources tier %d\n", opts.ResourceBindingTier, opts.TiledResourcesTier);
  D3D12_COMMAND_QUEUE_DESC qd = {D3D12_COMMAND_LIST_TYPE_DIRECT};
  CHECK("CreateCommandQueue", dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void **)&queue));
  CHECK("CreateFence", dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void **)&fence));
  fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  ID3D12CommandAllocator *alloc;
  CHECK("CreateCommandAllocator", dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, __uuidof(ID3D12CommandAllocator), (void **)&alloc));
  ID3D12GraphicsCommandList *list;
  CHECK("CreateCommandList", dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, __uuidof(ID3D12GraphicsCommandList), (void **)&list));

  D3D12_DESCRIPTOR_HEAP_DESC hd = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4};
  ID3D12DescriptorHeap *rtvs;
  CHECK("CreateDescriptorHeap", dev->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void **)&rtvs));
  UINT rtv_size = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

  D3D12_HEAP_PROPERTIES def = {D3D12_HEAP_TYPE_DEFAULT}, rb = {D3D12_HEAP_TYPE_READBACK};
  D3D12_RESOURCE_DESC td = {};
  td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; td.Width = 64; td.Height = 64; td.DepthOrArraySize = 1;
  td.MipLevels = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
  td.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
  ID3D12Resource *rt;
  CHECK("CreateCommittedResource(texture)", dev->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &td,
      D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, __uuidof(ID3D12Resource), (void **)&rt));
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; UINT64 total;
  dev->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &total);
  D3D12_RESOURCE_DESC bd = {};
  bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = total; bd.Height = 1; bd.DepthOrArraySize = 1;
  bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  ID3D12Resource *readback;
  CHECK("CreateCommittedResource(readback)", dev->CreateCommittedResource(&rb, D3D12_HEAP_FLAG_NONE, &bd,
      D3D12_RESOURCE_STATE_COPY_DEST, nullptr, __uuidof(ID3D12Resource), (void **)&readback));

  D3D12_CPU_DESCRIPTOR_HANDLE h = rtvs->GetCPUDescriptorHandleForHeapStart();
  dev->CreateRenderTargetView(rt, nullptr, h);
  const float color[4] = {0.25f, 1.0f, 0.5f, 1.0f};
  list->ClearRenderTargetView(h, color, 0, nullptr);
  D3D12_RESOURCE_BARRIER b = {};
  b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = rt;
  b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET; b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  list->ResourceBarrier(1, &b);
  D3D12_TEXTURE_COPY_LOCATION dst = {readback, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT}, src = {rt, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
  dst.PlacedFootprint = fp; src.SubresourceIndex = 0;
  list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  CHECK("Close", list->Close());
  queue->ExecuteCommandLists(1, (ID3D12CommandList **)&list);
  bool waited = wait_gpu();
  printf("fence wait through a Win32 event: %s\n", waited ? "signaled" : "TIMED OUT");
  unsigned char *p; D3D12_RANGE range = {0, (SIZE_T)total};
  CHECK("Map(readback)", readback->Map(0, &range, (void **)&p));
  printf("clear readback: pixel %02x %02x %02x %02x (expect 40 ff 80 ff)\n", p[0], p[1], p[2], p[3]);
  bool ok = waited && p[0] >= 0x3f && p[0] <= 0x40 && p[1] == 0xff && p[2] >= 0x7f && p[2] <= 0x80;
  readback->Unmap(0, nullptr);

  WNDCLASSW wc = {}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleW(nullptr); wc.lpszClassName = L"d3d12test";
  RegisterClassW(&wc);
  HWND hwnd = CreateWindowW(L"d3d12test", L"d3d12test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 160, 160, 640, 360, nullptr,
                            nullptr, wc.hInstance, nullptr);
  DXGI_SWAP_CHAIN_DESC1 sd = {}; sd.Width = 640; sd.Height = 360; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2;
  sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  IDXGISwapChain1 *sc1;
  CHECK("CreateSwapChainForHwnd", factory->CreateSwapChainForHwnd(queue, hwnd, &sd, nullptr, nullptr, &sc1));
  IDXGISwapChain3 *sc; sc1->QueryInterface(__uuidof(IDXGISwapChain3), (void **)&sc);
  ID3D12Resource *back[2];
  for (UINT i = 0; i < 2; i++) {
    sc->GetBuffer(i, __uuidof(ID3D12Resource), (void **)&back[i]);
    D3D12_CPU_DESCRIPTOR_HANDLE bh = {h.ptr + (1 + i) * rtv_size};
    dev->CreateRenderTargetView(back[i], nullptr, bh);
  }
  int presented = 0;
  DWORD start = GetTickCount();
  while (GetTickCount() - start < 3000) {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    UINT i = sc->GetCurrentBackBufferIndex();
    alloc->Reset(); list->Reset(alloc, nullptr);
    D3D12_RESOURCE_BARRIER t = b; t.Transition.pResource = back[i];
    t.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT; t.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    list->ResourceBarrier(1, &t);
    float f = (GetTickCount() - start) / 3000.0f;
    const float c[4] = {1.0f - f, f, 0.4f, 1.0f};
    D3D12_CPU_DESCRIPTOR_HANDLE bh = {h.ptr + (1 + i) * rtv_size};
    list->ClearRenderTargetView(bh, c, 0, nullptr);
    t.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET; t.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    list->ResourceBarrier(1, &t);
    list->Close();
    queue->ExecuteCommandLists(1, (ID3D12CommandList **)&list);
    if (SUCCEEDED(sc->Present(1, 0))) presented++;
    if (!wait_gpu()) { printf("frame fence TIMED OUT\n"); ok = false; break; }
  }
  printf("presented %d frames in 3 s\n", presented);
  ok = ok && presented >= 20 && presented <= 6000;   // more than any display shows: the frames were dropped
  printf("d3d12test: %s\n", ok ? "PASS" : "FAIL");
  return ok ? 0 : 3;
}
