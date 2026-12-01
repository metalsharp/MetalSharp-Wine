/* libs: user32 gdi32 */
/* vkwin: Vulkan with a window through the Linux engine. Instance with VK_KHR_win32_surface, a swapchain on a window,
 * frames cleared to changing colours and presented for about 3 s. Exit 0 when at least 20 frames were presented (about 10 a second while the window is off screen). */
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <stdio.h>
#include <vulkan/vulkan.h>
#define CHECK(x) do { VkResult r_ = (x); if (r_ < 0) { printf("%s: %d\n", #x, r_); return 1; } } while (0)
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
int main(void) {
  HMODULE lib = LoadLibraryA("vulkan-1.dll"); if (!lib) { printf("no vulkan-1.dll\n"); return 1; }
  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(lib, "vkGetInstanceProcAddr");
#define I(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
  VkInstance inst = NULL; I(vkCreateInstance);
  const char *iexts[] = {"VK_KHR_surface", "VK_KHR_win32_surface"};
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkwin", 1, NULL, 0, VK_API_VERSION_1_3};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 2, iexts};
  CHECK(vkCreateInstance(&ici, NULL, &inst));
  I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceProperties); I(vkCreateWin32SurfaceKHR); I(vkCreateDevice);
  I(vkGetDeviceProcAddr); I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR); I(vkGetPhysicalDeviceSurfaceFormatsKHR);
  I(vkGetPhysicalDeviceSurfaceSupportKHR);
  uint32_t n = 1; VkPhysicalDevice pd; CHECK(vkEnumeratePhysicalDevices(inst, &n, &pd));
  VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
  printf("device: %s, Vulkan %u.%u\n", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion));
  WNDCLASSA wc = {0}; wc.lpfnWndProc = wndproc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "vkwin"; RegisterClassA(&wc);
  HWND hwnd = CreateWindowA("vkwin", "vkwin", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 140, 140, 640, 360, NULL, NULL, wc.hInstance, NULL);
  VkWin32SurfaceCreateInfoKHR sci = {VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, hwnd};
  VkSurfaceKHR surf; CHECK(vkCreateWin32SurfaceKHR(inst, &sci, NULL, &surf));
  VkBool32 sup = 0; vkGetPhysicalDeviceSurfaceSupportKHR(pd, 0, surf, &sup); printf("surface support: %u\n", sup);
  VkSurfaceCapabilitiesKHR caps; CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps));
  printf("surface extent %ux%u, images %u..%u\n", caps.currentExtent.width, caps.currentExtent.height, caps.minImageCount, caps.maxImageCount);
  VkSurfaceFormatKHR fmts[32]; uint32_t nf = 32; vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surf, &nf, fmts);
  float prio = 1.0f; const char *dexts[] = {"VK_KHR_swapchain"};
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio};
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, 1, dexts};
  VkDevice dev; CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
#define D(n) PFN_##n n = (PFN_##n)vkGetDeviceProcAddr(dev, #n)
  D(vkGetDeviceQueue); D(vkCreateSwapchainKHR); D(vkGetSwapchainImagesKHR); D(vkAcquireNextImageKHR); D(vkQueuePresentKHR);
  D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkBeginCommandBuffer); D(vkEndCommandBuffer); D(vkCmdClearColorImage);
  D(vkCmdPipelineBarrier); D(vkQueueSubmit); D(vkCreateSemaphore); D(vkCreateFence); D(vkWaitForFences); D(vkResetFences);
  D(vkResetCommandBuffer);
  VkQueue q; vkGetDeviceQueue(dev, 0, 0, &q);
  VkExtent2D ext = caps.currentExtent.width == 0xffffffff ? (VkExtent2D){640, 360} : caps.currentExtent;
  VkSwapchainCreateInfoKHR swci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, surf, caps.minImageCount < 2 ? 2 : caps.minImageCount,
    fmts[0].format, fmts[0].colorSpace, ext, 1, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
    VK_SHARING_MODE_EXCLUSIVE, 0, NULL, caps.currentTransform, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, VK_TRUE, NULL};
  VkSwapchainKHR sc; CHECK(vkCreateSwapchainKHR(dev, &swci, NULL, &sc));
  VkImage imgs[8]; uint32_t ni = 8; CHECK(vkGetSwapchainImagesKHR(dev, sc, &ni, imgs));
  printf("swapchain: %u images %ux%u format %d\n", ni, ext.width, ext.height, fmts[0].format);
  VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
  VkCommandPool pool; CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
  VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
  VkCommandBuffer cb; CHECK(vkAllocateCommandBuffers(dev, &cai, &cb));
  VkSemaphoreCreateInfo semi = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO}; VkSemaphore acq, done;
  CHECK(vkCreateSemaphore(dev, &semi, NULL, &acq)); CHECK(vkCreateSemaphore(dev, &semi, NULL, &done));
  VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT}; VkFence fence; CHECK(vkCreateFence(dev, &fci, NULL, &fence));
  int frames = 0; DWORD start = GetTickCount();
  while (GetTickCount() - start < 3000) {
    MSG msg; while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX); vkResetFences(dev, 1, &fence);
    uint32_t idx; CHECK(vkAcquireNextImageKHR(dev, sc, UINT64_MAX, acq, NULL, &idx));
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; vkBeginCommandBuffer(cb, &bi);
    VkImageSubresourceRange rng = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, imgs[idx], rng};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    float t = (GetTickCount() - start) / 3000.0f; VkClearColorValue c = {{0.2f, t, 1.0f - t, 1.0f}};
    vkCmdClearColorImage(cb, imgs[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &rng);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = 0; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    vkEndCommandBuffer(cb);
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &acq, &ws, 1, &cb, 1, &done};
    CHECK(vkQueueSubmit(q, 1, &si, fence));
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &done, 1, &sc, &idx};
    if (vkQueuePresentKHR(q, &pi) >= 0) frames++;
  }
  vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX);
  printf("presented %d frames in 3 s\nvkwin: %s\n", frames, frames >= 20 ? "PASS" : "FAIL");
  return frames >= 20 ? 0 : 3;
}
