/*
 * Copyright 2021 Red Hat, Inc.
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the "Software"),
 * to deal in the Software without restriction, including without limitation
 * the rights to use, copy, modify, merge, publish, distribute, sublicense,
 * and/or sell copies of the Software, and to permit persons to whom the
 * Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice (including the next
 * paragraph) shall be included in all copies or substantial portions of the
 * Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
 * FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/** VK_EXT_headless_surface */

#include "util/macros.h"
#include "util/timespec.h"
#include "vk_util.h"
#include "vk_device.h"
#include "vk_instance.h"
#include "vk_physical_device.h"
#include "wsi_common_entrypoints.h"
#include "wsi_common_private.h"

#include "drm-uapi/drm_fourcc.h"

/* MetalSharp's Linux engine (Venus in a Linux Wine run by voile-lkd): there is no X11 or Wayland, and the window server,
 * wsd, shows frames from shared memory. Wine's win32u creates a headless surface for a window and names the window's wsd
 * window in a private struct of its pNext (WSI_WSD_SURFACE_INFO). A swapchain of such a surface renders into CPU
 * images (the GPU blits each frame into host-visible memory, as the X11 and Wayland software paths do); a present waits
 * for that blit, copies the frame into a memfd buffer attached to the wsd window and puts it in the window's overlay
 * plane, through wineobelisk.so's exported wsd connection (as Neptune's nptunix and WineMetalGL do). */
#ifdef __linux__
#include <dlfcn.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

#define WSI_WSD_SURFACE_INFO ((VkStructureType)0x4f424c4b) /* "OBLK" */
struct wsi_wsd_surface_info {
   VkStructureType sType;
   const void *pNext;
   uint32_t window_id;
};

#define WSI_WSD_MAGIC 0x77736431u
struct wsi_headless_surface {
   VkIcdSurfaceHeadless base;
   uint32_t magic;
   uint32_t window_id;
};

/* wsd_protocol.h (voile-lkd), the parts used here */
enum { WSD_BUFFER_ATTACH = 9, WSD_BUFFER_DETACH = 10, WSD_PRESENT_REGION = 18, WSD_WINDOW_DRIVER = 36 };
enum { WSD_FMT_BGRA8 = 1, WSD_FMT_RGBA8 = 2 };
struct wsd_buffer { uint32_t buffer_id; };
struct wsd_buffer_attach {
   uint32_t buffer_id, width, height, stride, format, _pad;
   uint64_t offset, size;
};
struct wsd_present { uint32_t window_id, buffer_id; uint64_t serial, client_time_ns; };
struct wsd_present_region { struct wsd_present present; int32_t x, y; uint32_t width, height; };

static int (*wsd_send)(unsigned type, const void *payload, unsigned len, int fd);
static void (*wsd_set_release_listener)(void (*)(unsigned, unsigned, uint64_t));
static uint64_t (*wsd_next_serial)(void);
static int (*wsd_client_rect)(unsigned window_id, int *x, int *y, unsigned *w, unsigned *h);
static pthread_mutex_t wsd_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wsd_released = PTHREAD_COND_INITIALIZER;

#define WSD_BUFFERS 3
struct wsd_frame_buffer { int fd; void *memory; uint32_t id; int in_use; };
struct wsd_chain_state {
   uint32_t window_id, index, width, height, stride, format;
   size_t size;
   struct wsd_frame_buffer buffers[WSD_BUFFERS];
   unsigned next;
};
static struct wsd_chain_state *wsd_chains[64];

static void
wsd_on_release(unsigned buffer_id, unsigned shown, uint64_t serial)
{
   unsigned c = (buffer_id >> 4) & 0x3f, i = buffer_id & 0xf;
   (void)shown; (void)serial;
   if ((buffer_id & 0xf0000000u) != 0xd0000000u || i >= WSD_BUFFERS) return;
   pthread_mutex_lock(&wsd_lock);
   if (wsd_chains[c] && wsd_chains[c]->buffers[i].id == buffer_id) {
      wsd_chains[c]->buffers[i].in_use = 0;
      pthread_cond_broadcast(&wsd_released);
   }
   pthread_mutex_unlock(&wsd_lock);
}

static bool
wsd_bind(void)
{
   if (wsd_send) return true;
   void *h = dlopen("wineobelisk.so", RTLD_NOW | RTLD_NOLOAD);
   if (!h) return false;
   wsd_set_release_listener = dlsym(h, "obelisk_wsd_set_release_listener");
   wsd_next_serial = dlsym(h, "obelisk_wsd_next_serial");
   wsd_client_rect = dlsym(h, "obelisk_wsd_client_rect");
   wsd_send = dlsym(h, "obelisk_wsd_send");
   if (!wsd_send || !wsd_set_release_listener || !wsd_next_serial || !wsd_client_rect) { wsd_send = NULL; return false; }
   wsd_set_release_listener(wsd_on_release);
   return true;
}

static void
wsd_free_buffers(struct wsd_chain_state *w)
{
   for (unsigned i = 0; i < WSD_BUFFERS; i++) {
      struct wsd_frame_buffer *b = &w->buffers[i];
      if (b->id && wsd_send) {
         struct wsd_buffer d = { b->id };
         wsd_send(WSD_BUFFER_DETACH, &d, sizeof(d), -1);
      }
      if (b->memory) munmap(b->memory, w->size);
      if (b->fd >= 0) close(b->fd);
      memset(b, 0, sizeof(*b));
      b->fd = -1;
   }
}

static struct wsd_chain_state *
wsd_chain_create(uint32_t window_id, uint32_t width, uint32_t height, VkFormat format)
{
   if (!wsd_bind()) return NULL;
   struct wsd_chain_state *w = calloc(1, sizeof(*w));
   if (!w) return NULL;
   w->window_id = window_id;
   w->width = width;
   w->height = height;
   w->format = format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB ? WSD_FMT_RGBA8 : WSD_FMT_BGRA8;
   w->stride = (width * 4 + 255) & ~255u;
   w->size = ((size_t)w->stride * height + 16383) & ~(size_t)16383;
   for (unsigned i = 0; i < WSD_BUFFERS; i++) w->buffers[i].fd = -1;
   pthread_mutex_lock(&wsd_lock);
   unsigned c;
   for (c = 0; c < 64 && wsd_chains[c]; c++) {}
   if (c == 64) { pthread_mutex_unlock(&wsd_lock); free(w); return NULL; }
   w->index = c;
   wsd_chains[c] = w;
   pthread_mutex_unlock(&wsd_lock);
   for (unsigned i = 0; i < WSD_BUFFERS; i++) {
      struct wsd_frame_buffer *b = &w->buffers[i];
      struct wsd_buffer_attach a;
      if ((b->fd = memfd_create("venus-frame", MFD_CLOEXEC)) < 0 || ftruncate(b->fd, w->size) < 0 ||
          (b->memory = mmap(NULL, w->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0)) == MAP_FAILED) {
         b->memory = NULL;
         goto fail;
      }
      memset(&a, 0, sizeof(a));
      a.buffer_id = 0xd0000000u | (c << 4) | i;
      a.width = width;
      a.height = height;
      a.stride = w->stride;
      a.format = w->format;
      a.size = (uint64_t)w->stride * height;
      if (!wsd_send(WSD_BUFFER_ATTACH, &a, sizeof(a), b->fd)) goto fail;
      b->id = a.buffer_id;
   }
   return w;
fail:
   pthread_mutex_lock(&wsd_lock);
   wsd_chains[c] = NULL;
   pthread_mutex_unlock(&wsd_lock);
   wsd_free_buffers(w);
   free(w);
   return NULL;
}

static void
wsd_chain_destroy(struct wsd_chain_state *w)
{
   if (!w) return;
   pthread_mutex_lock(&wsd_lock);
   wsd_chains[w->index] = NULL;
   pthread_mutex_unlock(&wsd_lock);
   wsd_free_buffers(w);
   free(w);
}

/* Names the driver that draws the window in wsd's Metal HUD, from what the Vulkan instance says of itself: DXVK and
 * VKD3D-Proton give their name and version as the engine's. Any other program draws with Vulkan itself, which is
 * MoltenVK's on the host. */
static void
wsd_name_driver(struct wsd_chain_state *w, const struct vk_app_info *app)
{
   struct { uint32_t window_id; char name[96]; } msg = { .window_id = w->window_id };
   const char *engine = app->engine_name ? app->engine_name : "", *name = NULL;
   uint32_t v = app->engine_version;
   int len;

   if (!strcmp(engine, "DXVK")) name = "DXVK";
   else if (!strcmp(engine, "vkd3d") || !strcmp(engine, "VKD3D-Proton")) name = "VKD3D-Proton";
   if (name && v)
      len = snprintf(msg.name, sizeof(msg.name), "%s %u.%u.%u", name, VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v),
                     VK_API_VERSION_PATCH(v));
   else
      len = snprintf(msg.name, sizeof(msg.name), "%s", name ? name : "Vulkan MoltenVK");
   wsd_send(WSD_WINDOW_DRIVER, &msg, sizeof(msg.window_id) + len, -1);
}

static uint64_t
wsd_now_ns(void)
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* Copies a finished frame (CPU image) into a free buffer and shows it. */
/* FIFO: as Neptune's "latch" pacing, the present returns once wsd has taken the frame at a display refresh (its
 * EV_RELEASE), at most 100 ms later, which holds the application to the display rate. */
static VkResult
wsd_present(struct wsd_chain_state *w, const void *pixels, uint32_t row_pitch, bool fifo)
{
   struct wsd_frame_buffer *b = NULL;
   struct timespec deadline;
   clock_gettime(CLOCK_REALTIME, &deadline);
   deadline.tv_nsec += 100000000;
   if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
   pthread_mutex_lock(&wsd_lock);
   for (;;) {
      for (unsigned i = 0; i < WSD_BUFFERS && !b; i++)
         if (!w->buffers[(w->next + i) % WSD_BUFFERS].in_use) b = &w->buffers[(w->next + i) % WSD_BUFFERS];
      if (b || pthread_cond_timedwait(&wsd_released, &wsd_lock, &deadline)) break;
   }
   if (!b) b = &w->buffers[w->next % WSD_BUFFERS];
   w->next = (unsigned)(b - w->buffers) + 1;
   b->in_use = 1;
   pthread_mutex_unlock(&wsd_lock);
   const uint8_t *src = pixels;
   uint8_t *dst = b->memory;
   if (row_pitch == w->stride) {
      memcpy(dst, src, (size_t)w->stride * w->height);
   } else {
      for (uint32_t y = 0; y < w->height; y++)
         memcpy(dst + (size_t)y * w->stride, src + (size_t)y * row_pitch, (size_t)w->width * 4);
   }
   struct wsd_present_region r;
   int x = 0, y = 0;
   unsigned cw = w->width, ch = w->height;
   if (!wsd_client_rect(w->window_id, &x, &y, &cw, &ch)) { x = y = 0; cw = w->width; ch = w->height; }
   memset(&r, 0, sizeof(r));
   r.present.window_id = w->window_id;
   r.present.buffer_id = b->id;
   r.present.serial = wsd_next_serial();
   r.present.client_time_ns = wsd_now_ns();
   r.x = x;
   r.y = y;
   r.width = cw;
   r.height = ch;
   if (!wsd_send(WSD_PRESENT_REGION, &r, sizeof(r), -1)) {
      b->in_use = 0;
      return VK_ERROR_SURFACE_LOST_KHR;
   }
   if (fifo) {
      clock_gettime(CLOCK_REALTIME, &deadline);
      deadline.tv_nsec += 100000000;
      if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
      pthread_mutex_lock(&wsd_lock);
      while (b->in_use && !pthread_cond_timedwait(&wsd_released, &wsd_lock, &deadline)) {}
      pthread_mutex_unlock(&wsd_lock);
   }
   return VK_SUCCESS;
}
#endif /* __linux__ */

struct wsi_headless {
   struct wsi_interface base;
};

static VkResult
wsi_headless_surface_get_support(VkIcdSurfaceBase *surface,
                                 struct wsi_device *wsi_device,
                                 uint32_t queueFamilyIndex,
                                 VkBool32* pSupported)
{
   *pSupported = true;

   return VK_SUCCESS;
}

static const VkPresentModeKHR present_modes[] = {
   VK_PRESENT_MODE_MAILBOX_KHR,
   VK_PRESENT_MODE_FIFO_KHR,
};

static VkResult
wsi_headless_surface_get_capabilities(VkIcdSurfaceBase *surface,
                                      struct wsi_device *wsi_device,
                                      VkSurfaceCapabilitiesKHR* caps)
{
   /* For true mailbox mode, we need at least 4 images:
    *  1) One to scan out from
    *  2) One to have queued for scan-out
    *  3) One to be currently held by the Wayland compositor
    *  4) One to render to
    */
   caps->minImageCount = 4;
   /* There is no real maximum */
   caps->maxImageCount = 0;

   caps->currentExtent = (VkExtent2D) { -1, -1 };
   caps->minImageExtent = (VkExtent2D) { 1, 1 };
   caps->maxImageExtent = (VkExtent2D) {
      wsi_device->maxImageDimension2D,
      wsi_device->maxImageDimension2D,
   };

   caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
   caps->maxImageArrayLayers = 1;

   caps->supportedCompositeAlpha =
      VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR |
      VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;

   caps->supportedUsageFlags = wsi_caps_get_image_usage();

   VK_FROM_HANDLE(vk_physical_device, pdevice, wsi_device->pdevice);
   if (pdevice->supported_extensions.EXT_attachment_feedback_loop_layout)
      caps->supportedUsageFlags |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;

   return VK_SUCCESS;
}

static VkResult
wsi_headless_surface_get_capabilities2(VkIcdSurfaceBase *surface,
                                       struct wsi_device *wsi_device,
                                       const void *info_next,
                                       VkSurfaceCapabilities2KHR* caps)
{
   assert(caps->sType == VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR);

   const VkSurfacePresentModeKHR *present_mode =
      vk_find_struct_const(info_next, SURFACE_PRESENT_MODE_EXT);

   VkResult result =
      wsi_headless_surface_get_capabilities(surface, wsi_device,
                                      &caps->surfaceCapabilities);

   vk_foreach_struct(ext, caps->pNext) {
      switch (ext->sType) {
      case VK_STRUCTURE_TYPE_SURFACE_PROTECTED_CAPABILITIES_KHR: {
         VkSurfaceProtectedCapabilitiesKHR *protected = (void *)ext;
         protected->supportsProtected = VK_FALSE;
         break;
      }
      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_KHR: {
         /* Unsupported */
         VkSurfacePresentScalingCapabilitiesKHR *scaling = (void *)ext;
         scaling->supportedPresentScaling = 0;
         scaling->supportedPresentGravityX = 0;
         scaling->supportedPresentGravityY = 0;
         scaling->minScaledImageExtent = caps->surfaceCapabilities.minImageExtent;
         scaling->maxScaledImageExtent = caps->surfaceCapabilities.maxImageExtent;
         break;
      }
      case VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_KHR: {
         /* Unsupported */
         VkSurfacePresentModeCompatibilityKHR *compat = (void *)ext;
         if (compat->pPresentModes == NULL) {
            if (!present_mode) {
               wsi_common_vk_warn_once("Use of VkSurfacePresentModeCompatibilityKHR "
                                       "without a VkSurfacePresentModeKHR set. This is an "
                                       "application bug.\n");
            }
            compat->presentModeCount = 1;
         } else if (compat->presentModeCount) {
            assert(present_mode);
            compat->presentModeCount = 1;
            compat->pPresentModes[0] = present_mode->presentMode;
         }
         break;
      }

      case VK_STRUCTURE_TYPE_PRESENT_TIMING_SURFACE_CAPABILITIES_EXT: {
         VkPresentTimingSurfaceCapabilitiesEXT *wait = (void *)ext;

         wait->presentStageQueries = 0;
         wait->presentTimingSupported = VK_FALSE;
         wait->presentAtAbsoluteTimeSupported = VK_FALSE;
         wait->presentAtRelativeTimeSupported = VK_FALSE;
         break;
      }

      default:
         /* Ignored */
         break;
      }
   }

   return result;
}

static VkResult
wsi_headless_surface_get_formats(VkIcdSurfaceBase *icd_surface,
                                 struct wsi_device *wsi_device,
                                 uint32_t* pSurfaceFormatCount,
                                 VkSurfaceFormatKHR* pSurfaceFormats)
{
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormatKHR, out, pSurfaceFormats, pSurfaceFormatCount);

   if (wsi_device->force_bgra8_unorm_first) {
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, out_fmt) {
         out_fmt->format = VK_FORMAT_B8G8R8A8_UNORM;
         out_fmt->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, out_fmt) {
         out_fmt->format = VK_FORMAT_R8G8B8A8_UNORM;
         out_fmt->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   } else {
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, out_fmt) {
         out_fmt->format = VK_FORMAT_R8G8B8A8_UNORM;
         out_fmt->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
      vk_outarray_append_typed(VkSurfaceFormatKHR, &out, out_fmt) {
         out_fmt->format = VK_FORMAT_B8G8R8A8_UNORM;
         out_fmt->colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_headless_surface_get_formats2(VkIcdSurfaceBase *icd_surface,
                                  struct wsi_device *wsi_device,
                                  const void *info_next,
                                  uint32_t* pSurfaceFormatCount,
                                  VkSurfaceFormat2KHR* pSurfaceFormats)
{
   VK_OUTARRAY_MAKE_TYPED(VkSurfaceFormat2KHR, out, pSurfaceFormats, pSurfaceFormatCount);

   if (wsi_device->force_bgra8_unorm_first) {
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, out_fmt) {
         out_fmt->surfaceFormat.format = VK_FORMAT_B8G8R8A8_UNORM;
         out_fmt->surfaceFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, out_fmt) {
         out_fmt->surfaceFormat.format = VK_FORMAT_R8G8B8A8_UNORM;
         out_fmt->surfaceFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   } else {
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, out_fmt) {
         out_fmt->surfaceFormat.format = VK_FORMAT_R8G8B8A8_UNORM;
         out_fmt->surfaceFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
      vk_outarray_append_typed(VkSurfaceFormat2KHR, &out, out_fmt) {
         out_fmt->surfaceFormat.format = VK_FORMAT_B8G8R8A8_UNORM;
         out_fmt->surfaceFormat.colorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
      }
   }

   return vk_outarray_status(&out);
}

static VkResult
wsi_headless_surface_get_present_modes(VkIcdSurfaceBase *surface,
                                       struct wsi_device *wsi_device,
                                       uint32_t* pPresentModeCount,
                                       VkPresentModeKHR* pPresentModes)
{
   if (pPresentModes == NULL) {
      *pPresentModeCount = ARRAY_SIZE(present_modes);
      return VK_SUCCESS;
   }

   *pPresentModeCount = MIN2(*pPresentModeCount, ARRAY_SIZE(present_modes));
   typed_memcpy(pPresentModes, present_modes, *pPresentModeCount);

   if (*pPresentModeCount < ARRAY_SIZE(present_modes))
      return VK_INCOMPLETE;
   else
      return VK_SUCCESS;
}

static VkResult
wsi_headless_surface_get_present_rectangles(VkIcdSurfaceBase *surface,
                                            struct wsi_device *wsi_device,
                                            uint32_t* pRectCount,
                                            VkRect2D* pRects)
{
   VK_OUTARRAY_MAKE_TYPED(VkRect2D, out, pRects, pRectCount);

   vk_outarray_append_typed(VkRect2D, &out, rect) {
      /* We don't know a size so just return the usual "I don't know." */
      *rect = (VkRect2D) {
         .offset = { 0, 0 },
         .extent = { UINT32_MAX, UINT32_MAX },
      };
   }

   return vk_outarray_status(&out);
}

struct wsi_headless_image {
   struct wsi_image base;

   /* whether the host side ownership is taken by the app or the display */
   bool busy_on_host;

   /* whether the image may still be worked on by the device
    *
    * The headless display does not involve a presentation queue to wait for
    * the gpu out-fence. To let the app acquire the most likely idle image, we
    * use a second boolean to steer the app to acquire all the swapchain images
    * in a loop.
    */
   bool busy_on_device;
};

struct wsi_headless_swapchain {
   struct wsi_swapchain base;
#ifdef __linux__
   struct wsd_chain_state *wsd;  /* shown in a wsd window (MetalSharp's Linux engine), else NULL */
#endif
   struct wsi_headless_image images[0];
};
VK_DEFINE_NONDISP_HANDLE_CASTS(wsi_headless_swapchain, base.base, VkSwapchainKHR,
                               VK_OBJECT_TYPE_SWAPCHAIN_KHR)

static struct wsi_image *
wsi_headless_swapchain_get_wsi_image(struct wsi_swapchain *wsi_chain,
                                     uint32_t image_index)
{
   struct wsi_headless_swapchain *chain =
      (struct wsi_headless_swapchain *)wsi_chain;
   return &chain->images[image_index].base;
}

static VkResult
wsi_headless_swapchain_release_images(struct wsi_swapchain *wsi_chain,
                                      uint32_t count, const uint32_t *indices)
{
   struct wsi_headless_swapchain *chain =
      (struct wsi_headless_swapchain *)wsi_chain;

   for (uint32_t i = 0; i < count; i++) {
      uint32_t index = indices[i];
      assert(index < chain->base.image_count);
      chain->images[index].busy_on_device = false;
      chain->images[index].busy_on_host = false;
   }

   return VK_SUCCESS;
}

static VkResult
wsi_headless_swapchain_acquire_next_image(struct wsi_swapchain *wsi_chain,
                                          const VkAcquireNextImageInfoKHR *info,
                                          uint32_t *image_index)
{
   struct wsi_headless_swapchain *chain =
      (struct wsi_headless_swapchain *)wsi_chain;
   struct timespec start_time, end_time;
   struct timespec rel_timeout;

   timespec_from_nsec(&rel_timeout, info->timeout);

   clock_gettime(CLOCK_MONOTONIC, &start_time);
   timespec_add(&end_time, &rel_timeout, &start_time);

   while (1) {
      /* Try to find a free image. */
      for (uint32_t i = 0; i < chain->base.image_count; i++) {
         if (!chain->images[i].busy_on_host) {
            if (chain->images[i].busy_on_device) {
               /* simple trick to avoid the just presented image */
               chain->images[i].busy_on_device = false;
               continue;
            }

            /* We found a non-busy image */
            *image_index = i;
            chain->images[i].busy_on_host = true;
            chain->images[i].busy_on_device = true;
            return VK_SUCCESS;
         }
      }

      /* Check for timeout. */
      struct timespec current_time;
      clock_gettime(CLOCK_MONOTONIC, &current_time);
      if (timespec_after(&current_time, &end_time))
         return VK_NOT_READY;
   }
}

static VkResult
wsi_headless_swapchain_queue_present(struct wsi_swapchain *wsi_chain,
                                     uint32_t image_index,
                                     uint64_t present_id,
                                     const VkPresentRegionKHR *damage)
{
   struct wsi_headless_swapchain *chain =
      (struct wsi_headless_swapchain *)wsi_chain;

   assert(image_index < chain->base.image_count);

#ifdef __linux__
   if (chain->wsd) {
      /* the GPU blit of this frame into host memory is done once its fence is */
      VkResult r = chain->base.wsi->WaitForFences(chain->base.device, 1, &chain->base.fences[image_index], true,
                                                  UINT64_MAX);
      if (r == VK_SUCCESS)
         r = wsd_present(chain->wsd, chain->images[image_index].base.cpu_map,
                         chain->images[image_index].base.row_pitches[0],
                         chain->base.present_mode == VK_PRESENT_MODE_FIFO_KHR ||
                            chain->base.present_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR);
      chain->images[image_index].busy_on_host = false;
      return r;
   }
#endif
   chain->images[image_index].busy_on_host = false;

   return VK_SUCCESS;
}

static VkResult
wsi_headless_swapchain_destroy(struct wsi_swapchain *wsi_chain,
                               const VkAllocationCallbacks *pAllocator)
{
   struct wsi_headless_swapchain *chain =
      (struct wsi_headless_swapchain *)wsi_chain;

   for (uint32_t i = 0; i < chain->base.image_count; i++) {
      if (chain->images[i].base.image != VK_NULL_HANDLE)
         wsi_destroy_image(&chain->base, &chain->images[i].base);
   }

   wsi_swapchain_finish(&chain->base);
#ifdef __linux__
   wsd_chain_destroy(chain->wsd);
#endif

   vk_free(pAllocator, chain);

   return VK_SUCCESS;
}

static VkResult
wsi_headless_surface_create_swapchain(VkIcdSurfaceBase *icd_surface,
                                      VkDevice device,
                                      struct wsi_device *wsi_device,
                                      const VkSwapchainCreateInfoKHR* pCreateInfo,
                                      const VkAllocationCallbacks* pAllocator,
                                      struct wsi_swapchain **swapchain_out)
{
   struct wsi_headless_swapchain *chain;
   VkResult result;

   assert(pCreateInfo->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR);

   int num_images = pCreateInfo->minImageCount;

   size_t size = sizeof(*chain) + num_images * sizeof(chain->images[0]);
   chain = vk_zalloc(pAllocator, size, 8, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (chain == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

   VkDrmFormatModifierPropertiesListEXT mod_list = {
      .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT,
   };
   VkFormatProperties2 props = {
      .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2,
      .pNext = &mod_list,
   };
   if (wsi_device->supports_modifiers) {
      wsi_device->GetPhysicalDeviceFormatProperties2(
         wsi_device->pdevice, pCreateInfo->imageFormat, &props);
      assert(mod_list.drmFormatModifierCount > 0);
   }

   STACK_ARRAY(VkDrmFormatModifierPropertiesEXT, mod_props,
               mod_list.drmFormatModifierCount);
   STACK_ARRAY(uint64_t, mods, mod_list.drmFormatModifierCount);

   if (mod_list.drmFormatModifierCount > 0) {
      mod_list.pDrmFormatModifierProperties = mod_props;
      wsi_device->GetPhysicalDeviceFormatProperties2(
         wsi_device->pdevice, pCreateInfo->imageFormat, &props);

      for (uint32_t i = 0; i < mod_list.drmFormatModifierCount; i++)
         mods[i] = mod_props[i].drmFormatModifier;
   }

   struct wsi_drm_image_params drm_params = {
      .base.image_type = WSI_IMAGE_TYPE_DRM,
      .same_gpu = true,
      .num_modifier_lists = mod_list.drmFormatModifierCount > 0 ? 1 : 0,
      .num_modifiers = &mod_list.drmFormatModifierCount,
      .modifiers = (const uint64_t **)&mods,
   };

   struct wsi_base_image_params *image_params = &drm_params.base;
#ifdef __linux__
   struct wsi_headless_surface *headless = (struct wsi_headless_surface *)icd_surface;
   struct wsi_cpu_image_params cpu_params = { .base.image_type = WSI_IMAGE_TYPE_CPU };
   const bool wsd = headless->magic == WSI_WSD_MAGIC && headless->window_id;
   if (wsd) image_params = &cpu_params.base;
#endif
   result = wsi_swapchain_init(wsi_device, &chain->base, device,
                               pCreateInfo, image_params, pAllocator);

   STACK_ARRAY_FINISH(mods);
   STACK_ARRAY_FINISH(mod_props);

   if (result != VK_SUCCESS) {
      vk_free(pAllocator, chain);
      return result;
   }

   chain->base.destroy = wsi_headless_swapchain_destroy;
   chain->base.get_wsi_image = wsi_headless_swapchain_get_wsi_image;
   chain->base.acquire_next_image = wsi_headless_swapchain_acquire_next_image;
   chain->base.release_images = wsi_headless_swapchain_release_images;
   chain->base.queue_present = wsi_headless_swapchain_queue_present;
   chain->base.present_mode = wsi_swapchain_get_present_mode(wsi_device, pCreateInfo);
   chain->base.image_count = num_images;

   for (uint32_t i = 0; i < chain->base.image_count; i++) {
      result = wsi_create_image(&chain->base, &chain->base.image_info,
                                &chain->images[i].base);
      if (result != VK_SUCCESS) {
         /* Record how many images need to be torn down */
         chain->base.image_count = i;
         goto fail;
      }

      chain->images[i].busy_on_host = false;
      chain->images[i].busy_on_device = false;
   }

#ifdef __linux__
   if (wsd && !(chain->wsd = wsd_chain_create(headless->window_id, pCreateInfo->imageExtent.width,
                                              pCreateInfo->imageExtent.height, pCreateInfo->imageFormat))) {
      result = VK_ERROR_SURFACE_LOST_KHR;
      goto fail;
   }
   if (wsd) wsd_name_driver(chain->wsd, &vk_device_from_handle(device)->physical->instance->app_info);
#endif
   *swapchain_out = &chain->base;

   return VK_SUCCESS;

fail:
   wsi_headless_swapchain_destroy(&chain->base, pAllocator);

   return result;
}

VkResult
wsi_headless_init_wsi(struct wsi_device *wsi_device,
                      const VkAllocationCallbacks *alloc,
                      VkPhysicalDevice physical_device)
{
   struct wsi_headless *wsi;
   VkResult result;

   wsi = vk_alloc(alloc, sizeof(*wsi), 8,
                   VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE);
   if (!wsi) {
      result = VK_ERROR_OUT_OF_HOST_MEMORY;
      goto fail;
   }

   wsi->base.get_support = wsi_headless_surface_get_support;
   wsi->base.get_capabilities2 = wsi_headless_surface_get_capabilities2;
   wsi->base.get_formats = wsi_headless_surface_get_formats;
   wsi->base.get_formats2 = wsi_headless_surface_get_formats2;
   wsi->base.get_present_modes = wsi_headless_surface_get_present_modes;
   wsi->base.get_present_rectangles = wsi_headless_surface_get_present_rectangles;
   wsi->base.create_swapchain = wsi_headless_surface_create_swapchain;

   wsi_device->wsi[VK_ICD_WSI_PLATFORM_HEADLESS] = &wsi->base;

   return VK_SUCCESS;

fail:
   wsi_device->wsi[VK_ICD_WSI_PLATFORM_HEADLESS] = NULL;

   return result;
}

void
wsi_headless_finish_wsi(struct wsi_device *wsi_device,
                        const VkAllocationCallbacks *alloc)
{
   struct wsi_headless *wsi =
      (struct wsi_headless *)wsi_device->wsi[VK_ICD_WSI_PLATFORM_HEADLESS];
   if (!wsi)
      return;

   vk_free(alloc, wsi);
}

VkResult wsi_CreateHeadlessSurfaceEXT(
    VkInstance                                  _instance,
    const VkHeadlessSurfaceCreateInfoEXT*       pCreateInfo,
    const VkAllocationCallbacks*                pAllocator,
    VkSurfaceKHR*                               pSurface)
{
   VK_FROM_HANDLE(vk_instance, instance, _instance);
#ifdef __linux__
   struct wsi_headless_surface *surface;
#else
   VkIcdSurfaceHeadless *surface;
#endif

   surface = vk_alloc2(&instance->alloc, pAllocator, sizeof *surface, 8,
                       VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
   if (surface == NULL)
      return VK_ERROR_OUT_OF_HOST_MEMORY;

#ifdef __linux__
   memset(surface, 0, sizeof(*surface));
   surface->base.base.platform = VK_ICD_WSI_PLATFORM_HEADLESS;
   for (const VkBaseInStructure *ext = pCreateInfo->pNext; ext; ext = ext->pNext) {
      if (ext->sType == WSI_WSD_SURFACE_INFO) {
         surface->magic = WSI_WSD_MAGIC;
         surface->window_id = ((const struct wsi_wsd_surface_info *)ext)->window_id;
      }
   }
   *pSurface = VkIcdSurfaceBase_to_handle(&surface->base.base);
#else
   surface->base.platform = VK_ICD_WSI_PLATFORM_HEADLESS;

   *pSurface = VkIcdSurfaceBase_to_handle(&surface->base);
#endif
   return VK_SUCCESS;
}
