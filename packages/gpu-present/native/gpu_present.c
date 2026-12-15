// Zero-Copy CUDA <-> Vulkan Swapchain Presenter + CUDA Green Contexts + GLFW Input
//
// Provides:
//   1. Native Linux X11/XWayland/Wayland window via GLFW3 + Vulkan 1.2 swapchain
//      (with live resize, fullscreen toggle, and FIFO/MAILBOX/IMMEDIATE VSync modes)
//   2. Zero-copy VRAM framebuffer shared between Vulkan (`VK_KHR_external_memory_fd`)
//      and CUDA (`cuImportExternalMemory` + `cuExternalMemoryGetMappedBuffer`)
//   3. Zero-copy GPU-to-GPU synchronization via external binary semaphores
//      (`VK_KHR_external_semaphore_fd` <-> `cuImportExternalSemaphore`)
//   4. Hardware SM partitioning via CUDA 13 Green Contexts (`cuDevSmResourceSplitByCount`
//      + `cuGreenCtxCreate` + `cuGreenCtxStreamCreate`), with automatic fallback to
//      non-blocking async CUDA streams when Green Contexts are unavailable.
//   5. Headless mode backed by pure CUDA VRAM for benchmarks, CI, and PPM dumps.

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>
#include <vulkan/vulkan.h>
#include <cuda.h>

#include "gpu_present.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define GPUPRES_MAX_SWAP_IMAGES 8
#define GPUPRES_KEY_QUEUE_CAP   64
#define GPUPRES_GRAPH_MAX_NODES 64u

typedef struct GpuPresenter {
    GLFWwindow* window;
    uint32_t width;
    uint32_t height;
    int headless;
    int is_bgra;

    // Vulkan state
    VkInstance instance;
    VkSurfaceKHR surface;
    VkPhysicalDevice phys_dev;
    VkDevice device;
    uint32_t queue_family;
    VkQueue queue;
    VkSwapchainKHR swapchain;
    VkFormat swap_format;
    VkColorSpaceKHR swap_color_space;
    uint32_t swap_count;
    VkImage swap_images[GPUPRES_MAX_SWAP_IMAGES];
    VkCommandPool cmd_pool;
    VkCommandBuffer cmd_bufs[GPUPRES_MAX_SWAP_IMAGES];
    VkFence in_flight[GPUPRES_MAX_SWAP_IMAGES];
    VkSemaphore img_avail_sem;
    VkSemaphore render_done_sem;

    // Zero-copy shared VRAM framebuffer (Vulkan -> CUDA)
    VkBuffer fb_buf;
    VkDeviceMemory fb_mem;
    size_t fb_bytes;
    int fb_fd;
    CUexternalMemory cu_ext_mem;
    CUdeviceptr cu_fb_dptr;

    // Zero-copy external semaphores (CUDA <-> Vulkan)
    VkSemaphore vk_cu_done_sem;   // signaled by CUDA when render kernel finishes
    VkSemaphore vk_copy_done_sem; // signaled by Vulkan when copy-to-swapchain finishes
    CUexternalSemaphore cu_done_sem;
    CUexternalSemaphore cu_copy_done_sem;
    int first_frame;

    // CUDA Green Contexts / Streams (backed by Device Primary Context)
    CUdevice cu_dev;
    CUcontext primary_ctx;
#if defined(CUDA_VERSION) && CUDA_VERSION >= 12040
    CUgreenCtx compute_gctx;
    CUgreenCtx render_gctx;
#endif
    CUstream compute_stream;
    CUstream render_stream;
    int green_ctx_active;
    uint32_t compute_sms;
    uint32_t render_sms;

    // Input & window resize state
    uint32_t key_edges;     // bitmask of newly-pressed primary keys
    uint32_t key_held;      // bitmask of held primary keys
    uint32_t key_edges_ext; // bitmask of newly-pressed extended keys
    uint32_t key_held_ext;  // bitmask of held extended keys
    double mouse_x;
    double mouse_y;
    double prev_mouse_x;
    double prev_mouse_y;
    double mouse_dx;
    double mouse_dy;
    double scroll_dy;
    uint32_t mouse_buttons;
    uint32_t prev_mouse_buttons;
    uint32_t mouse_click_edges;
    uint32_t mouse_release_edges;
    int should_close;
    int is_fullscreen;
    int saved_wx;
    int saved_wy;
    int saved_ww;
    int saved_wh;
    int resize_pending;
    int did_resize;
    int vsync_mode;

    // Standard GLFW cursors
    GLFWcursor* cursor_arrow;
    GLFWcursor* cursor_hand;
    GLFWcursor* cursor_crosshair;
    GLFWcursor* cursor_hresize;
    int32_t cursor_mode;

    // Raw GLFW key-press ring queue (reset on each gpupres_poll_events)
    int32_t key_queue_keys[GPUPRES_KEY_QUEUE_CAP];
    int32_t key_queue_mods[GPUPRES_KEY_QUEUE_CAP];
    uint32_t key_queue_head;
    uint32_t key_queue_count;
} GpuPresenter;

static GpuPresenter g_pres;

static void gpupres_glfw_error_cb(int code, const char* desc) {
    fprintf(stderr, "[gpu-present] GLFW error %d: %s\n", code, desc ? desc : "(null)");
}

static void gpupres_monitor_cb(GLFWmonitor* monitor, int event) {
    (void)monitor;
    if (event == GLFW_CONNECTED || event == GLFW_DISCONNECTED) {
        g_pres.resize_pending = 1;
    }
}

static void gpupres_window_focus_cb(GLFWwindow* win, int focused) {
    (void)win;
    if (!focused) {
        g_pres.key_held = 0;
        g_pres.key_held_ext = 0;
    }
}

static void gpupres_scroll_cb(GLFWwindow* win, double dx, double dy) {
    (void)win;
    (void)dx;
    g_pres.scroll_dy += dy;
}

static void gpupres_fb_size_cb(GLFWwindow* win, int w, int h) {
    (void)win;
    if (w > 0 && h > 0) g_pres.resize_pending = 1;
}

static uint32_t gpupres_map_glfw_key(int key) {
    switch (key) {
        case GLFW_KEY_SPACE:         return GPUPRES_KEY_SPACE;
        case GLFW_KEY_UP:
        case GLFW_KEY_EQUAL:
        case GLFW_KEY_KP_ADD:        return GPUPRES_KEY_UP;
        case GLFW_KEY_DOWN:
        case GLFW_KEY_MINUS:
        case GLFW_KEY_KP_SUBTRACT:   return GPUPRES_KEY_DOWN;
        case GLFW_KEY_LEFT:          return GPUPRES_KEY_LEFT;
        case GLFW_KEY_RIGHT:         return GPUPRES_KEY_RIGHT;
        case GLFW_KEY_V:             return GPUPRES_KEY_V;
        case GLFW_KEY_M:             return GPUPRES_KEY_M;
        case GLFW_KEY_T:             return GPUPRES_KEY_T;
        case GLFW_KEY_R:             return GPUPRES_KEY_R;
        case GLFW_KEY_F12:
        case GLFW_KEY_PRINT_SCREEN:  return GPUPRES_KEY_PRTSCR;
        case GLFW_KEY_ESCAPE:        return GPUPRES_KEY_ESC;
        case GLFW_KEY_H:
        case GLFW_KEY_F1:
        case GLFW_KEY_SLASH:         return GPUPRES_KEY_H;
        case GLFW_KEY_P:             return GPUPRES_KEY_P;
        case GLFW_KEY_F5:            return GPUPRES_KEY_F5;
        case GLFW_KEY_F9:
        case GLFW_KEY_BACKSPACE:     return GPUPRES_KEY_F9;
        case GLFW_KEY_F10:           return GPUPRES_KEY_F10;
        case GLFW_KEY_LEFT_BRACKET:  return GPUPRES_KEY_LBRACKET;
        case GLFW_KEY_RIGHT_BRACKET: return GPUPRES_KEY_RBRACKET;
        case GLFW_KEY_HOME:
        case GLFW_KEY_0:             return GPUPRES_KEY_HOME;
        case GLFW_KEY_I:             return GPUPRES_KEY_I;
        case GLFW_KEY_1:             return GPUPRES_KEY_1;
        case GLFW_KEY_2:             return GPUPRES_KEY_2;
        case GLFW_KEY_3:             return GPUPRES_KEY_3;
        case GLFW_KEY_4:             return GPUPRES_KEY_4;
        case GLFW_KEY_5:             return GPUPRES_KEY_5;
        case GLFW_KEY_F:             return GPUPRES_KEY_F;
        case GLFW_KEY_G:             return GPUPRES_KEY_G;
        case GLFW_KEY_TAB:
        case GLFW_KEY_U:             return GPUPRES_KEY_TAB;
        case GLFW_KEY_F11:           return GPUPRES_KEY_F11;
        case GLFW_KEY_L:             return GPUPRES_KEY_L;
        case GLFW_KEY_Y:             return GPUPRES_KEY_Y;
        default:                     return 0;
    }
}

static uint32_t gpupres_map_glfw_key_ext(int key) {
    switch (key) {
        case GLFW_KEY_W:             return GPUPRES_KEY_EXT_W;
        case GLFW_KEY_A:             return GPUPRES_KEY_EXT_A;
        case GLFW_KEY_S:             return GPUPRES_KEY_EXT_S;
        case GLFW_KEY_D:             return GPUPRES_KEY_EXT_D;
        case GLFW_KEY_6:             return GPUPRES_KEY_EXT_6;
        case GLFW_KEY_7:             return GPUPRES_KEY_EXT_7;
        case GLFW_KEY_8:             return GPUPRES_KEY_EXT_8;
        case GLFW_KEY_B:             return GPUPRES_KEY_EXT_B;
        case GLFW_KEY_O:             return GPUPRES_KEY_EXT_O;
        case GLFW_KEY_N:             return GPUPRES_KEY_EXT_N;
        case GLFW_KEY_F12:
        case GLFW_KEY_PRINT_SCREEN:  return GPUPRES_KEY_EXT_F12;
        case GLFW_KEY_Q:             return GPUPRES_KEY_EXT_Q;
        case GLFW_KEY_E:             return GPUPRES_KEY_EXT_E;
        default:                     return 0;
    }
}

static void gpupres_key_cb(GLFWwindow* win, int key, int scancode, int action, int mods) {
    (void)win;
    (void)scancode;
    if (action == GLFW_PRESS) {
        if (g_pres.key_queue_count < GPUPRES_KEY_QUEUE_CAP) {
            uint32_t tail = (g_pres.key_queue_head + g_pres.key_queue_count) % GPUPRES_KEY_QUEUE_CAP;
            g_pres.key_queue_keys[tail] = (int32_t)key;
            g_pres.key_queue_mods[tail] = (int32_t)mods;
            g_pres.key_queue_count++;
        } else {
            uint32_t tail = g_pres.key_queue_head;
            g_pres.key_queue_keys[tail] = (int32_t)key;
            g_pres.key_queue_mods[tail] = (int32_t)mods;
            g_pres.key_queue_head = (g_pres.key_queue_head + 1u) % GPUPRES_KEY_QUEUE_CAP;
        }
    }
    uint32_t bit = gpupres_map_glfw_key(key);
    if (bit) {
        if (action == GLFW_PRESS) {
            g_pres.key_edges |= bit;
            g_pres.key_held |= bit;
        } else if (action == GLFW_RELEASE) {
            g_pres.key_held &= ~bit;
        }
    }
    uint32_t ext_bit = gpupres_map_glfw_key_ext(key);
    if (ext_bit) {
        if (action == GLFW_PRESS) {
            g_pres.key_edges_ext |= ext_bit;
            g_pres.key_held_ext |= ext_bit;
        } else if (action == GLFW_RELEASE) {
            g_pres.key_held_ext &= ~ext_bit;
        }
    }
}

static uint32_t gpupres_find_mem_type(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((bits & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & props) == props)) {
            return i;
        }
    }
    return UINT32_MAX;
}

static int gpupres_init_green_contexts(CUdevice dev, uint32_t requested_render_sms) {
    g_pres.cu_dev = dev;
    g_pres.green_ctx_active = 0;
    g_pres.compute_sms = 0;
    g_pres.render_sms = 0;

#if defined(CUDA_VERSION) && CUDA_VERSION >= 12040
    CUdevResource all_sm;
    memset(&all_sm, 0, sizeof(all_sm));
    CUresult rc = cuDeviceGetDevResource(dev, &all_sm, CU_DEV_RESOURCE_TYPE_SM);
    if (rc == CUDA_SUCCESS && all_sm.sm.smCount >= 16) {
        // Reserve a dedicated SM partition for low-latency rendering and dedicate
        // the remaining SMs to concurrent compute kernels.
        CUdevResource render_res;
        CUdevResource compute_res;
        memset(&render_res, 0, sizeof(render_res));
        memset(&compute_res, 0, sizeof(compute_res));
        unsigned int nb = 1;
        unsigned int req_render = requested_render_sms;
        if (req_render == 0) {
            req_render = (all_sm.sm.smCount >= 68) ? 8u : 4u;
        }
        if (req_render + 8u <= all_sm.sm.smCount) {
            rc = cuDevSmResourceSplitByCount(&render_res, &nb, &all_sm, &compute_res, 0, req_render);
            if (rc == CUDA_SUCCESS && nb == 1 && compute_res.sm.smCount >= 8) {
                CUdevResourceDesc compute_desc = NULL;
                CUdevResourceDesc render_desc = NULL;
                if (cuDevResourceGenerateDesc(&compute_desc, &compute_res, 1) == CUDA_SUCCESS &&
                    cuDevResourceGenerateDesc(&render_desc, &render_res, 1) == CUDA_SUCCESS) {
                    if (cuGreenCtxCreate(&g_pres.compute_gctx, compute_desc, dev, CU_GREEN_CTX_DEFAULT_STREAM) == CUDA_SUCCESS &&
                        cuGreenCtxCreate(&g_pres.render_gctx, render_desc, dev, CU_GREEN_CTX_DEFAULT_STREAM) == CUDA_SUCCESS) {
                        if (cuGreenCtxStreamCreate(&g_pres.compute_stream, g_pres.compute_gctx, CU_STREAM_NON_BLOCKING, 0) == CUDA_SUCCESS &&
                            cuGreenCtxStreamCreate(&g_pres.render_stream, g_pres.render_gctx, CU_STREAM_NON_BLOCKING, -1) == CUDA_SUCCESS) {
                            g_pres.green_ctx_active = 1;
                            g_pres.compute_sms = compute_res.sm.smCount;
                            g_pres.render_sms = render_res.sm.smCount;
                            fprintf(stderr, "[gpu-present] CUDA Green Contexts ACTIVE: compute=%u SMs, render=%u SMs (total %u SMs)\n",
                                    g_pres.compute_sms, g_pres.render_sms, all_sm.sm.smCount);
                            return 0;
                        }
                    }
                }
            }
        }
    }
#else
    (void)requested_render_sms;
#endif

    // Graceful fallback: two non-blocking async CUDA streams
    if (cuStreamCreate(&g_pres.compute_stream, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) return -1;
    if (cuStreamCreate(&g_pres.render_stream, CU_STREAM_NON_BLOCKING) != CUDA_SUCCESS) return -2;
    fprintf(stderr, "[gpu-present] CUDA Async Streams fallback active (Green Contexts unavailable)\n");
    return 0;
}

static int gpupres_create_export_sem(VkDevice dev, PFN_vkGetSemaphoreFdKHR pfn_get_fd,
                                     VkSemaphore* out_vk, CUexternalSemaphore* out_cu) {
    VkExportSemaphoreCreateInfo esci = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT
    };
    VkSemaphoreCreateInfo sci = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &esci
    };
    if (vkCreateSemaphore(dev, &sci, NULL, out_vk) != VK_SUCCESS) return -1;

    VkSemaphoreGetFdInfoKHR gfi = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
        .semaphore = *out_vk,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT
    };
    int fd = -1;
    if (pfn_get_fd(dev, &gfi, &fd) != VK_SUCCESS || fd < 0) return -2;

    CUDA_EXTERNAL_SEMAPHORE_HANDLE_DESC desc;
    memset(&desc, 0, sizeof(desc));
    desc.type = CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD;
    desc.handle.fd = fd;
    if (cuImportExternalSemaphore(out_cu, &desc) != CUDA_SUCCESS) {
        close(fd);
        return -3;
    }
    return 0;
}

static void gpupres_destroy_swapchain_internal(void) {
    if (!g_pres.device) return;
    if (g_pres.render_stream) cuStreamSynchronize(g_pres.render_stream);
    if (g_pres.compute_stream) cuStreamSynchronize(g_pres.compute_stream);
    vkDeviceWaitIdle(g_pres.device);
    if (g_pres.cu_fb_dptr) {
        cuMemFree(g_pres.cu_fb_dptr);
        g_pres.cu_fb_dptr = 0;
    }
    if (g_pres.cu_ext_mem) {
        cuDestroyExternalMemory(g_pres.cu_ext_mem);
        g_pres.cu_ext_mem = NULL;
    }
    if (g_pres.cu_done_sem) { cuDestroyExternalSemaphore(g_pres.cu_done_sem); g_pres.cu_done_sem = NULL; }
    if (g_pres.cu_copy_done_sem) { cuDestroyExternalSemaphore(g_pres.cu_copy_done_sem); g_pres.cu_copy_done_sem = NULL; }
    if (g_pres.vk_cu_done_sem) { vkDestroySemaphore(g_pres.device, g_pres.vk_cu_done_sem, NULL); g_pres.vk_cu_done_sem = VK_NULL_HANDLE; }
    if (g_pres.vk_copy_done_sem) { vkDestroySemaphore(g_pres.device, g_pres.vk_copy_done_sem, NULL); g_pres.vk_copy_done_sem = VK_NULL_HANDLE; }
    if (g_pres.img_avail_sem) { vkDestroySemaphore(g_pres.device, g_pres.img_avail_sem, NULL); g_pres.img_avail_sem = VK_NULL_HANDLE; }
    if (g_pres.render_done_sem) { vkDestroySemaphore(g_pres.device, g_pres.render_done_sem, NULL); g_pres.render_done_sem = VK_NULL_HANDLE; }
    if (g_pres.fb_buf) { vkDestroyBuffer(g_pres.device, g_pres.fb_buf, NULL); g_pres.fb_buf = VK_NULL_HANDLE; }
    if (g_pres.fb_mem) { vkFreeMemory(g_pres.device, g_pres.fb_mem, NULL); g_pres.fb_mem = VK_NULL_HANDLE; }
    g_pres.fb_fd = -1;
    for (uint32_t i = 0; i < g_pres.swap_count; i++) {
        if (g_pres.in_flight[i]) {
            vkDestroyFence(g_pres.device, g_pres.in_flight[i], NULL);
            g_pres.in_flight[i] = VK_NULL_HANDLE;
        }
    }
    if (g_pres.cmd_pool && g_pres.swap_count > 0) {
        vkFreeCommandBuffers(g_pres.device, g_pres.cmd_pool, g_pres.swap_count, g_pres.cmd_bufs);
    }
    g_pres.swap_count = 0;
    if (g_pres.swapchain) {
        vkDestroySwapchainKHR(g_pres.device, g_pres.swapchain, NULL);
        g_pres.swapchain = VK_NULL_HANDLE;
    }
}

static int gpupres_recreate_swapchain_internal(uint32_t req_w, uint32_t req_h) {
    VkSurfaceCapabilitiesKHR caps;
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_pres.phys_dev, g_pres.surface, &caps) != VK_SUCCESS) {
        return -27;
    }
    if (caps.maxImageExtent.width == 0 || caps.maxImageExtent.height == 0) {
        return -27;
    }

    gpupres_destroy_swapchain_internal();

    uint32_t img_count = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && img_count > caps.maxImageCount) img_count = caps.maxImageCount;
    if (img_count > GPUPRES_MAX_SWAP_IMAGES) img_count = GPUPRES_MAX_SWAP_IMAGES;

    uint32_t pm_count = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_pres.phys_dev, g_pres.surface, &pm_count, NULL);
    VkPresentModeKHR pms[16];
    if (pm_count > 16) pm_count = 16;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_pres.phys_dev, g_pres.surface, &pm_count, pms);

    VkPresentModeKHR chosen_pm = VK_PRESENT_MODE_FIFO_KHR;
    if (g_pres.vsync_mode == GPUPRES_VSYNC_MAILBOX) {
        for (uint32_t i = 0; i < pm_count; i++) {
            if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) { chosen_pm = VK_PRESENT_MODE_MAILBOX_KHR; break; }
        }
    } else if (g_pres.vsync_mode == GPUPRES_VSYNC_IMMEDIATE) {
        for (uint32_t i = 0; i < pm_count; i++) {
            if (pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) { chosen_pm = VK_PRESENT_MODE_IMMEDIATE_KHR; break; }
        }
    }

    VkExtent2D extent = { req_w, req_h };
    if (caps.currentExtent.width != UINT32_MAX && caps.currentExtent.width > 0 && caps.currentExtent.height > 0) {
        extent = caps.currentExtent;
    } else {
        if (extent.width < caps.minImageExtent.width) extent.width = caps.minImageExtent.width;
        if (extent.width > caps.maxImageExtent.width) extent.width = caps.maxImageExtent.width;
        if (extent.height < caps.minImageExtent.height) extent.height = caps.minImageExtent.height;
        if (extent.height > caps.maxImageExtent.height) extent.height = caps.maxImageExtent.height;
    }
    if (extent.width < 320) extent.width = 320;
    if (extent.height < 240) extent.height = 240;

    g_pres.width = extent.width;
    g_pres.height = extent.height;
    g_pres.fb_bytes = (size_t)g_pres.width * (size_t)g_pres.height * 4u;

    VkSwapchainCreateInfoKHR sc = {
        .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
        .surface = g_pres.surface,
        .minImageCount = img_count,
        .imageFormat = g_pres.swap_format,
        .imageColorSpace = g_pres.swap_color_space,
        .imageExtent = extent,
        .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = caps.currentTransform,
        .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = chosen_pm,
        .clipped = VK_TRUE
    };
    if (vkCreateSwapchainKHR(g_pres.device, &sc, NULL, &g_pres.swapchain) != VK_SUCCESS) {
        fprintf(stderr, "[gpu-present] vkCreateSwapchainKHR failed (%ux%u)\n", extent.width, extent.height);
        return -27;
    }
    vkGetSwapchainImagesKHR(g_pres.device, g_pres.swapchain, &g_pres.swap_count, NULL);
    if (g_pres.swap_count > GPUPRES_MAX_SWAP_IMAGES) g_pres.swap_count = GPUPRES_MAX_SWAP_IMAGES;
    vkGetSwapchainImagesKHR(g_pres.device, g_pres.swapchain, &g_pres.swap_count, g_pres.swap_images);

    VkCommandBufferAllocateInfo cbai = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = g_pres.cmd_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = g_pres.swap_count
    };
    if (vkAllocateCommandBuffers(g_pres.device, &cbai, g_pres.cmd_bufs) != VK_SUCCESS) return -29;

    VkFenceCreateInfo fci = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    for (uint32_t i = 0; i < g_pres.swap_count; i++) {
        if (vkCreateFence(g_pres.device, &fci, NULL, &g_pres.in_flight[i]) != VK_SUCCESS) return -30;
    }

    // Zero-Copy Exportable VRAM Buffer sized exactly to swapchain extent
    VkExternalMemoryBufferCreateInfo embci = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
    };
    VkBufferCreateInfo bci = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .pNext = &embci,
        .size = g_pres.fb_bytes,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE
    };
    if (vkCreateBuffer(g_pres.device, &bci, NULL, &g_pres.fb_buf) != VK_SUCCESS) return -40;

    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g_pres.device, g_pres.fb_buf, &mr);
    uint32_t mem_idx = gpupres_find_mem_type(g_pres.phys_dev, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mem_idx == UINT32_MAX) return -41;

    VkExportMemoryAllocateInfo emai = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
    };
    VkMemoryDedicatedAllocateInfo mdai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .pNext = &emai,
        .buffer = g_pres.fb_buf
    };
    VkMemoryAllocateInfo mai = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &mdai,
        .allocationSize = mr.size,
        .memoryTypeIndex = mem_idx
    };
    if (vkAllocateMemory(g_pres.device, &mai, NULL, &g_pres.fb_mem) != VK_SUCCESS) return -42;
    if (vkBindBufferMemory(g_pres.device, g_pres.fb_buf, g_pres.fb_mem, 0) != VK_SUCCESS) return -43;

    PFN_vkGetMemoryFdKHR pfn_get_mem_fd =
        (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(g_pres.device, "vkGetMemoryFdKHR");
    if (!pfn_get_mem_fd) return -44;
    VkMemoryGetFdInfoKHR mgfi = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR,
        .memory = g_pres.fb_mem,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT
    };
    if (pfn_get_mem_fd(g_pres.device, &mgfi, &g_pres.fb_fd) != VK_SUCCESS || g_pres.fb_fd < 0) return -45;

    CUDA_EXTERNAL_MEMORY_HANDLE_DESC emhd;
    memset(&emhd, 0, sizeof(emhd));
    emhd.type = CU_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD;
    emhd.handle.fd = g_pres.fb_fd;
    emhd.size = mr.size;
    if (cuImportExternalMemory(&g_pres.cu_ext_mem, &emhd) != CUDA_SUCCESS) return -46;

    CUDA_EXTERNAL_MEMORY_BUFFER_DESC embd;
    memset(&embd, 0, sizeof(embd));
    embd.offset = 0;
    embd.size = g_pres.fb_bytes;
    if (cuExternalMemoryGetMappedBuffer(&g_pres.cu_fb_dptr, g_pres.cu_ext_mem, &embd) != CUDA_SUCCESS) return -47;

    // Fresh unsignaled binary semaphores for zero-copy CUDA <-> Vulkan synchronization
    VkSemaphoreCreateInfo sci = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    if (vkCreateSemaphore(g_pres.device, &sci, NULL, &g_pres.img_avail_sem) != VK_SUCCESS) return -31;
    if (vkCreateSemaphore(g_pres.device, &sci, NULL, &g_pres.render_done_sem) != VK_SUCCESS) return -32;
    PFN_vkGetSemaphoreFdKHR pfn_get_sem_fd =
        (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(g_pres.device, "vkGetSemaphoreFdKHR");
    if (!pfn_get_sem_fd) return -44;
    if (gpupres_create_export_sem(g_pres.device, pfn_get_sem_fd, &g_pres.vk_cu_done_sem, &g_pres.cu_done_sem) != 0) return -48;
    if (gpupres_create_export_sem(g_pres.device, pfn_get_sem_fd, &g_pres.vk_copy_done_sem, &g_pres.cu_copy_done_sem) != 0) return -49;

    g_pres.first_frame = 1;
    g_pres.resize_pending = 0;
    fprintf(stderr, "[gpu-present] Swapchain ready (%ux%u, VSync=%d, dptr=0x%llx)\n",
            g_pres.width, g_pres.height, g_pres.vsync_mode, (unsigned long long)g_pres.cu_fb_dptr);
    return 0;
}

int32_t gpupres_init_ex(uint32_t width, uint32_t height, int32_t headless, const char* title, uint32_t render_sms) {
    memset(&g_pres, 0, sizeof(g_pres));
    g_pres.width = width;
    g_pres.height = height;
    g_pres.headless = headless;
    g_pres.fb_bytes = (size_t)width * (size_t)height * 4u;
    g_pres.fb_fd = -1;
    g_pres.first_frame = 1;

    if (cuInit(0) != CUDA_SUCCESS) {
        fprintf(stderr, "[gpu-present] cuInit failed\n");
        return -9;
    }
    CUdevice dev = 0;
    if (cuDeviceGet(&dev, 0) != CUDA_SUCCESS) {
        fprintf(stderr, "[gpu-present] cuDeviceGet failed\n");
        return -10;
    }
    if (cuDevicePrimaryCtxRetain(&g_pres.primary_ctx, dev) != CUDA_SUCCESS ||
        cuCtxSetCurrent(g_pres.primary_ctx) != CUDA_SUCCESS) {
        fprintf(stderr, "[gpu-present] cuDevicePrimaryCtxRetain failed\n");
        return -10;
    }
    if (gpupres_init_green_contexts(dev, render_sms) != 0) {
        fprintf(stderr, "[gpu-present] stream/green-context init failed\n");
        return -11;
    }

    if (headless) {
        if (cuMemAlloc(&g_pres.cu_fb_dptr, g_pres.fb_bytes) != CUDA_SUCCESS) return -12;
        g_pres.is_bgra = 0;
        return 0;
    }

    const char* win_title = (title && title[0] != '\0') ? title : "GPU Present";
    glfwSetErrorCallback(gpupres_glfw_error_cb);

#ifdef GLFW_PLATFORM
    {
        // Prefer X11/XWayland on Linux when DISPLAY is available to avoid libwayland-client
        // proxy crashes on monitor DPMS sleep/hotplug, unless GPU_PRESENT_WAYLAND=1,
        // PELAGIC_WAYLAND=1, or GLFW_PLATFORM is explicitly set.
        const char* env_plat = getenv("GLFW_PLATFORM");
        const char* force_wl = getenv("GPU_PRESENT_WAYLAND");
        if (!force_wl || force_wl[0] == '\0') {
            force_wl = getenv("PELAGIC_WAYLAND");
        }
        int want_wayland = (force_wl && force_wl[0] != '\0' && strcmp(force_wl, "0") != 0);
        if (!env_plat || env_plat[0] == '\0') {
            if (want_wayland && glfwPlatformSupported(GLFW_PLATFORM_WAYLAND)) {
                glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
                fprintf(stderr, "[gpu-present] GLFW platform: Wayland (WAYLAND env opt-in)\n");
            } else if (!want_wayland && getenv("DISPLAY") != NULL && glfwPlatformSupported(GLFW_PLATFORM_X11)) {
                glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_X11);
                fprintf(stderr, "[gpu-present] GLFW platform: X11/XWayland (set GPU_PRESENT_WAYLAND=1 for native Wayland)\n");
            }
        }
    }
#endif

    if (!glfwInit()) {
#ifdef GLFW_PLATFORM
        glfwInitHint(GLFW_PLATFORM, GLFW_ANY_PLATFORM);
        if (!glfwInit()) {
            fprintf(stderr, "[gpu-present] glfwInit failed\n");
            return -20;
        }
#else
        fprintf(stderr, "[gpu-present] glfwInit failed\n");
        return -20;
#endif
    }
    glfwSetMonitorCallback(gpupres_monitor_cb);

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    g_pres.window = glfwCreateWindow((int)width, (int)height, win_title, NULL, NULL);
    if (!g_pres.window) {
        fprintf(stderr, "[gpu-present] glfwCreateWindow failed\n");
        return -21;
    }
    glfwSetKeyCallback(g_pres.window, gpupres_key_cb);
    glfwSetScrollCallback(g_pres.window, gpupres_scroll_cb);
    glfwSetFramebufferSizeCallback(g_pres.window, gpupres_fb_size_cb);
    glfwSetWindowFocusCallback(g_pres.window, gpupres_window_focus_cb);

    g_pres.cursor_arrow     = glfwCreateStandardCursor(GLFW_ARROW_CURSOR);
    g_pres.cursor_hand      = glfwCreateStandardCursor(GLFW_HAND_CURSOR);
    g_pres.cursor_crosshair = glfwCreateStandardCursor(GLFW_CROSSHAIR_CURSOR);
    g_pres.cursor_hresize   = glfwCreateStandardCursor(GLFW_HRESIZE_CURSOR);
    g_pres.cursor_mode      = GPUPRES_CURSOR_ARROW;
    if (g_pres.cursor_arrow) {
        glfwSetCursor(g_pres.window, g_pres.cursor_arrow);
    }

    uint32_t glfw_ext_count = 0;
    const char** glfw_exts = glfwGetRequiredInstanceExtensions(&glfw_ext_count);
    const char* inst_exts[16];
    uint32_t inst_ext_count = 0;
    for (uint32_t i = 0; i < glfw_ext_count && inst_ext_count < 14; i++) {
        inst_exts[inst_ext_count++] = glfw_exts[i];
    }
    inst_exts[inst_ext_count++] = VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME;
    inst_exts[inst_ext_count++] = VK_KHR_EXTERNAL_SEMAPHORE_CAPABILITIES_EXTENSION_NAME;

    VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = win_title,
        .apiVersion = VK_API_VERSION_1_2
    };
    VkInstanceCreateInfo ici = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledExtensionCount = inst_ext_count,
        .ppEnabledExtensionNames = inst_exts
    };
    if (vkCreateInstance(&ici, NULL, &g_pres.instance) != VK_SUCCESS) {
        fprintf(stderr, "[gpu-present] vkCreateInstance failed\n");
        return -22;
    }
    if (glfwCreateWindowSurface(g_pres.instance, g_pres.window, NULL, &g_pres.surface) != VK_SUCCESS) {
        fprintf(stderr, "[gpu-present] glfwCreateWindowSurface failed\n");
        return -23;
    }

    // Match CUDA device 0 UUID so Vulkan & CUDA share the exact same physical GPU
    CUuuid cu_uuid;
    int have_uuid = (cuDeviceGetUuid(&cu_uuid, dev) == CUDA_SUCCESS);

    uint32_t pd_count = 0;
    vkEnumeratePhysicalDevices(g_pres.instance, &pd_count, NULL);
    VkPhysicalDevice pds[16];
    if (pd_count > 16) pd_count = 16;
    vkEnumeratePhysicalDevices(g_pres.instance, &pd_count, pds);

    g_pres.phys_dev = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < pd_count; i++) {
        VkPhysicalDeviceIDProperties idp = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES };
        VkPhysicalDeviceProperties2 p2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &idp };
        vkGetPhysicalDeviceProperties2(pds[i], &p2);
        if (have_uuid && memcmp(idp.deviceUUID, cu_uuid.bytes, 16) == 0) {
            g_pres.phys_dev = pds[i];
            fprintf(stderr, "[gpu-present] Vulkan matched CUDA GPU: %s\n", p2.properties.deviceName);
            break;
        }
        if (p2.properties.vendorID == 0x10DE && g_pres.phys_dev == VK_NULL_HANDLE) {
            g_pres.phys_dev = pds[i];
        }
    }
    if (g_pres.phys_dev == VK_NULL_HANDLE && pd_count > 0) g_pres.phys_dev = pds[0];
    if (g_pres.phys_dev == VK_NULL_HANDLE) return -24;

    uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g_pres.phys_dev, &qf_count, NULL);
    VkQueueFamilyProperties qfs[32];
    if (qf_count > 32) qf_count = 32;
    vkGetPhysicalDeviceQueueFamilyProperties(g_pres.phys_dev, &qf_count, qfs);
    g_pres.queue_family = UINT32_MAX;
    for (uint32_t i = 0; i < qf_count; i++) {
        VkBool32 sup = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(g_pres.phys_dev, i, g_pres.surface, &sup);
        if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) {
            g_pres.queue_family = i;
            break;
        }
    }
    if (g_pres.queue_family == UINT32_MAX) return -25;

    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = g_pres.queue_family,
        .queueCount = 1,
        .pQueuePriorities = &qprio
    };
    const char* dev_exts[] = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
        VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME
    };
    VkDeviceCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &qci,
        .enabledExtensionCount = 5,
        .ppEnabledExtensionNames = dev_exts
    };
    if (vkCreateDevice(g_pres.phys_dev, &dci, NULL, &g_pres.device) != VK_SUCCESS) {
        fprintf(stderr, "[gpu-present] vkCreateDevice failed\n");
        return -26;
    }
    vkGetDeviceQueue(g_pres.device, g_pres.queue_family, 0, &g_pres.queue);

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_pres.phys_dev, g_pres.surface, &fmt_count, NULL);
    VkSurfaceFormatKHR fmts[32];
    if (fmt_count > 32) fmt_count = 32;
    vkGetPhysicalDeviceSurfaceFormatsKHR(g_pres.phys_dev, g_pres.surface, &fmt_count, fmts);
    VkSurfaceFormatKHR chosen = fmts[0];
    for (uint32_t i = 0; i < fmt_count; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM || fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen = fmts[i];
            break;
        }
    }
    g_pres.swap_format = chosen.format;
    g_pres.swap_color_space = chosen.colorSpace;
    g_pres.is_bgra = (chosen.format == VK_FORMAT_B8G8R8A8_UNORM || chosen.format == VK_FORMAT_B8G8R8A8_SRGB) ? 1 : 0;
    g_pres.vsync_mode = GPUPRES_VSYNC_FIFO;

    VkCommandPoolCreateInfo cpci = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = g_pres.queue_family
    };
    if (vkCreateCommandPool(g_pres.device, &cpci, NULL, &g_pres.cmd_pool) != VK_SUCCESS) return -28;

    int sc_rc = gpupres_recreate_swapchain_internal(width, height);
    if (sc_rc != 0) return sc_rc;

    fprintf(stderr, "[gpu-present] Zero-Copy CUDA<->Vulkan Interop READY (%ux%u, BGRA=%d, VSync=FIFO, dptr=0x%llx)\n",
            g_pres.width, g_pres.height, g_pres.is_bgra, (unsigned long long)g_pres.cu_fb_dptr);
    return 0;
}

int32_t gpupres_init(uint32_t width, uint32_t height, int32_t headless, const char* title) {
    return gpupres_init_ex(width, height, headless, title, 0u);
}

int32_t gpupres_resize(uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u) return -1;
    if (g_pres.headless) {
        if (g_pres.render_stream) cuStreamSynchronize(g_pres.render_stream);
        if (g_pres.compute_stream) cuStreamSynchronize(g_pres.compute_stream);
        size_t new_bytes = (size_t)width * (size_t)height * 4u;
        CUdeviceptr new_ptr = 0;
        if (cuMemAlloc(&new_ptr, new_bytes) != CUDA_SUCCESS) return -12;
        if (g_pres.cu_fb_dptr) cuMemFree(g_pres.cu_fb_dptr);
        g_pres.cu_fb_dptr = new_ptr;
        g_pres.width = width;
        g_pres.height = height;
        g_pres.fb_bytes = new_bytes;
        g_pres.did_resize = 1;
        return 0;
    }
    if (!g_pres.device || !g_pres.surface) return -2;
    int rc = gpupres_recreate_swapchain_internal(width, height);
    if (rc == 0) g_pres.did_resize = 1;
    return rc;
}

uint64_t gpupres_fb_dptr(void) { return (uint64_t)g_pres.cu_fb_dptr; }
uint32_t gpupres_fb_width(void) { return g_pres.width; }
uint32_t gpupres_fb_height(void) { return g_pres.height; }
uint32_t gpupres_window_width(void) {
    if (g_pres.headless || !g_pres.window) return g_pres.width;
    int ww = 0, wh = 0;
    glfwGetWindowSize(g_pres.window, &ww, &wh);
    return (ww > 0) ? (uint32_t)ww : g_pres.width;
}
uint32_t gpupres_window_height(void) {
    if (g_pres.headless || !g_pres.window) return g_pres.height;
    int ww = 0, wh = 0;
    glfwGetWindowSize(g_pres.window, &ww, &wh);
    return (wh > 0) ? (uint32_t)wh : g_pres.height;
}
int32_t  gpupres_fb_is_bgra(void) { return g_pres.is_bgra; }
uint64_t gpupres_compute_stream(void) { return (uint64_t)(uintptr_t)g_pres.compute_stream; }
uint64_t gpupres_render_stream(void) { return (uint64_t)(uintptr_t)g_pres.render_stream; }
int32_t  gpupres_green_ctx_active(void) { return g_pres.green_ctx_active; }
uint32_t gpupres_compute_sms(void) { return g_pres.compute_sms; }
uint32_t gpupres_render_sms(void) { return g_pres.render_sms; }

// Wait on Vulkan copy completion on `render_stream` before a render kernel overwrites the framebuffer.
int32_t gpupres_begin_render(void) {
    if (g_pres.headless || g_pres.first_frame) return 0;
    CUDA_EXTERNAL_SEMAPHORE_WAIT_PARAMS wp;
    memset(&wp, 0, sizeof(wp));
    CUresult rc = cuWaitExternalSemaphoresAsync(&g_pres.cu_copy_done_sem, &wp, 1, g_pres.render_stream);
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

// Signal CUDA render completion, copy shared VRAM buffer -> swapchain image on GPU, and present.
int32_t gpupres_end_and_present(void) {
    if (g_pres.headless) {
        return (cuStreamSynchronize(g_pres.render_stream) == CUDA_SUCCESS) ? 0 : -1;
    }
    if (!g_pres.swapchain) {
        g_pres.resize_pending = 1;
        return 0;
    }

    // Acquire swapchain image FIRST so OUT_OF_DATE never orphans a signaled binary semaphore.
    uint32_t img_idx = 0;
    VkResult vr = vkAcquireNextImageKHR(g_pres.device, g_pres.swapchain, UINT64_MAX,
                                        g_pres.img_avail_sem, VK_NULL_HANDLE, &img_idx);
    if (vr == VK_ERROR_OUT_OF_DATE_KHR) {
        cuStreamSynchronize(g_pres.render_stream);
        g_pres.resize_pending = 1;
        return 0;
    }
    if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) return -11;
    if (vr == VK_SUBOPTIMAL_KHR) g_pres.resize_pending = 1;

    CUDA_EXTERNAL_SEMAPHORE_SIGNAL_PARAMS sp;
    memset(&sp, 0, sizeof(sp));
    if (cuSignalExternalSemaphoresAsync(&g_pres.cu_done_sem, &sp, 1, g_pres.render_stream) != CUDA_SUCCESS) {
        return -10;
    }

    vkWaitForFences(g_pres.device, 1, &g_pres.in_flight[img_idx], VK_TRUE, UINT64_MAX);
    vkResetFences(g_pres.device, 1, &g_pres.in_flight[img_idx]);

    VkCommandBuffer cb = g_pres.cmd_bufs[img_idx];
    vkResetCommandBuffer(cb, 0);
    VkCommandBufferBeginInfo bi = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT
    };
    vkBeginCommandBuffer(cb, &bi);

    VkImageMemoryBarrier to_dst = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g_pres.swap_images[img_idx],
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        .srcAccessMask = 0,
        .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT
    };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_dst);

    VkBufferImageCopy region = {
        .bufferOffset = 0,
        .bufferRowLength = 0,
        .bufferImageHeight = 0,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageOffset = { 0, 0, 0 },
        .imageExtent = { g_pres.width, g_pres.height, 1 }
    };
    vkCmdCopyBufferToImage(cb, g_pres.fb_buf, g_pres.swap_images[img_idx],
                           VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

    VkImageMemoryBarrier to_pres = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = g_pres.swap_images[img_idx],
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = 0
    };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                         0, 0, NULL, 0, NULL, 1, &to_pres);
    vkEndCommandBuffer(cb);

    VkSemaphore wait_sems[2] = { g_pres.img_avail_sem, g_pres.vk_cu_done_sem };
    VkPipelineStageFlags wait_stages[2] = { VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT };
    VkSemaphore sig_sems[2] = { g_pres.render_done_sem, g_pres.vk_copy_done_sem };
    VkSubmitInfo si = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = 2,
        .pWaitSemaphores = wait_sems,
        .pWaitDstStageMask = wait_stages,
        .commandBufferCount = 1,
        .pCommandBuffers = &cb,
        .signalSemaphoreCount = 2,
        .pSignalSemaphores = sig_sems
    };
    if (vkQueueSubmit(g_pres.queue, 1, &si, g_pres.in_flight[img_idx]) != VK_SUCCESS) return -12;

    VkPresentInfoKHR pi = {
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &g_pres.render_done_sem,
        .swapchainCount = 1,
        .pSwapchains = &g_pres.swapchain,
        .pImageIndices = &img_idx
    };
    vr = vkQueuePresentKHR(g_pres.queue, &pi);
    g_pres.first_frame = 0;
    if (vr == VK_ERROR_OUT_OF_DATE_KHR || vr == VK_SUBOPTIMAL_KHR) {
        g_pres.resize_pending = 1;
        return 0;
    }
    return (vr == VK_SUCCESS) ? 0 : -13;
}

uint64_t gpupres_cu_alloc(uint64_t bytes) {
    CUdeviceptr ptr = 0;
    if (bytes == 0) return 0;
    if (cuMemAlloc(&ptr, (size_t)bytes) != CUDA_SUCCESS) return 0;
    return (uint64_t)ptr;
}

void gpupres_cu_free(uint64_t dptr) {
    if (dptr) cuMemFree((CUdeviceptr)dptr);
}

uint64_t gpupres_cu_load_ptx(const char* ptx, size_t len) {
    char* copy = (char*)malloc(len + 1);
    if (!copy) return 0;
    memcpy(copy, ptx, len);
    copy[len] = '\0';
    char err_log[4096];
    memset(err_log, 0, sizeof(err_log));
    CUjit_option opts[2] = { CU_JIT_ERROR_LOG_BUFFER, CU_JIT_ERROR_LOG_BUFFER_SIZE_BYTES };
    void* vals[2] = { (void*)err_log, (void*)(uintptr_t)sizeof(err_log) };
    CUmodule mod = NULL;
    CUresult rc = cuModuleLoadDataEx(&mod, copy, 2, opts, vals);
    free(copy);
    if (rc != CUDA_SUCCESS) {
        fprintf(stderr, "[gpu-present] cuModuleLoadDataEx failed (rc=%d): %s\n", (int)rc, err_log);
        return 0;
    }
    return (uint64_t)(uintptr_t)mod;
}

uint64_t gpupres_cu_get_func(uint64_t mod_h, const char* name) {
    CUfunction fn = NULL;
    CUresult rc = cuModuleGetFunction(&fn, (CUmodule)(uintptr_t)mod_h, name);
    if (rc != CUDA_SUCCESS) {
        fprintf(stderr, "[gpu-present] cuModuleGetFunction(%s) failed (rc=%d)\n", name ? name : "(null)", (int)rc);
        return 0;
    }
    return (uint64_t)(uintptr_t)fn;
}

// Double-buffered CUDA Graph cache for zero-bubble GPU-chained ping-pong batches!
typedef struct GpuPresPingPongGraphCache {
    CUgraph graph;
    CUgraphExec exec;
    CUgraphNode nodes[GPUPRES_GRAPH_MAX_NODES];
    uint64_t func_h;
    uint32_t gx, gy, gz;
    uint32_t bx, by, bz;
    uint32_t smem_bytes;
    uint32_t n_launches;
    uint32_t buf_a_param_idx;
    uint32_t buf_b_param_idx;
    int32_t  step_param_idx;
    uint64_t step_stride;
    uint64_t step_mask;
    uint64_t odd_copyback_bytes;
    uint32_t nparams;
    uint64_t params[32];
    int active;
    int disabled;
} GpuPresPingPongGraphCache;

static GpuPresPingPongGraphCache g_pp_graphs[2];
static uint32_t g_pp_graph_slot = 0u;

static void gpupres_pingpong_graph_reset_slot(GpuPresPingPongGraphCache* gc) {
    if (gc->exec)  { cuGraphExecDestroy(gc->exec); gc->exec = NULL; }
    if (gc->graph) { cuGraphDestroy(gc->graph);    gc->graph = NULL; }
    gc->active = 0;
}

void gpupres_cu_pingpong_graph_reset(void) {
    gpupres_pingpong_graph_reset_slot(&g_pp_graphs[0]);
    gpupres_pingpong_graph_reset_slot(&g_pp_graphs[1]);
    g_pp_graphs[0].disabled = 0;
    g_pp_graphs[1].disabled = 0;
    g_pp_graph_slot = 0u;
}

void gpupres_cu_unload_module(uint64_t mod_h) {
    gpupres_cu_pingpong_graph_reset();
    if (mod_h) cuModuleUnload((CUmodule)(uintptr_t)mod_h);
}

int32_t gpupres_cu_launch(
    uint64_t stream_h,
    uint64_t func_h,
    uint32_t gx, uint32_t gy, uint32_t gz,
    uint32_t bx, uint32_t by, uint32_t bz,
    uint32_t smem_bytes,
    const uint64_t* params,
    uint32_t nparams
) {
    void* ptrs[32];
    if (nparams > 32) return -1;
    for (uint32_t i = 0; i < nparams; i++) ptrs[i] = (void*)&params[i];
    CUresult rc = cuLaunchKernel(
        (CUfunction)(uintptr_t)func_h,
        gx, gy, gz, bx, by, bz, smem_bytes,
        (CUstream)(uintptr_t)stream_h,
        ptrs, NULL
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

static int32_t gpupres_cu_launch_pingpong_batch_internal(
    uint64_t stream_h,
    uint64_t func_h,
    uint32_t gx, uint32_t gy, uint32_t gz,
    uint32_t bx, uint32_t by, uint32_t bz,
    uint32_t smem_bytes,
    uint32_t n_launches,
    uint32_t buf_a_param_idx,
    uint32_t buf_b_param_idx,
    int32_t  step_param_idx,
    uint64_t step_stride,
    uint64_t step_mask,
    uint64_t odd_copyback_bytes,
    uint64_t ev_start_h,
    uint64_t ev_end_h,
    const uint64_t* base_params,
    uint32_t nparams
) {
    if (!func_h || !base_params || nparams == 0u || nparams > 32u || n_launches == 0u) return -1;
    if (buf_a_param_idx >= nparams || buf_b_param_idx >= nparams) return -1;
    if (step_param_idx >= 0 && (uint32_t)step_param_idx >= nparams) return -1;

    CUstream stream = (CUstream)(uintptr_t)stream_h;
    CUfunction fn = (CUfunction)(uintptr_t)func_h;
    uint64_t p[32];
    void* ptrs[32];
    for (uint32_t i = 0; i < nparams; i++) {
        p[i] = base_params[i];
        ptrs[i] = (void*)&p[i];
    }

    const uint64_t buf_a = base_params[buf_a_param_idx];
    const uint64_t buf_b = base_params[buf_b_param_idx];
    const uint64_t step0 = (step_param_idx >= 0) ? base_params[(uint32_t)step_param_idx] : 0ull;

    if (ev_start_h) {
        CUresult rc = cuEventRecord((CUevent)(uintptr_t)ev_start_h, stream);
        if (rc != CUDA_SUCCESS) return -(int32_t)rc;
    }

    // Double-buffered CUDA Graph chaining (safe for 2-deep async compute queues)
    // for even ping-pong batches of 4..64 launches.
    int launched_via_graph = 0;
    GpuPresPingPongGraphCache* gc = &g_pp_graphs[g_pp_graph_slot & 1u];
    g_pp_graph_slot ^= 1u;
    if (!gc->disabled && n_launches >= 4u && n_launches <= GPUPRES_GRAPH_MAX_NODES && (n_launches & 1u) == 0u) {
        int match = gc->active
            && gc->func_h == func_h
            && gc->gx == gx && gc->gy == gy && gc->gz == gz
            && gc->bx == bx && gc->by == by && gc->bz == bz
            && gc->smem_bytes == smem_bytes
            && gc->n_launches == n_launches
            && gc->buf_a_param_idx == buf_a_param_idx
            && gc->buf_b_param_idx == buf_b_param_idx
            && gc->step_param_idx == step_param_idx
            && gc->step_stride == step_stride
            && gc->step_mask == step_mask
            && gc->odd_copyback_bytes == odd_copyback_bytes
            && gc->nparams == nparams;
        if (match) {
            for (uint32_t i = 0; i < nparams; i++) {
                if (step_param_idx >= 0 && i == (uint32_t)step_param_idx) continue;
                if (gc->params[i] != p[i]) { match = 0; break; }
            }
        }

        CUDA_KERNEL_NODE_PARAMS kparams;
        memset(&kparams, 0, sizeof(kparams));
        kparams.func = fn;
        kparams.gridDimX = gx; kparams.gridDimY = gy; kparams.gridDimZ = gz;
        kparams.blockDimX = bx; kparams.blockDimY = by; kparams.blockDimZ = bz;
        kparams.sharedMemBytes = smem_bytes;
        kparams.kernelParams = ptrs;
        kparams.extra = NULL;

        if (!match) {
            gpupres_pingpong_graph_reset_slot(gc);
            CUresult grc = cuGraphCreate(&gc->graph, 0u);
            CUgraphNode prev = NULL;
            for (uint32_t pi = 0; grc == CUDA_SUCCESS && pi < n_launches; pi++) {
                if (buf_a_param_idx != buf_b_param_idx) {
                    p[buf_a_param_idx] = ((pi & 1u) == 0u) ? buf_a : buf_b;
                    p[buf_b_param_idx] = ((pi & 1u) == 0u) ? buf_b : buf_a;
                }
                if (step_param_idx >= 0) {
                    uint64_t sv = step0 + (uint64_t)pi * step_stride;
                    if (step_mask != 0ull) sv &= step_mask;
                    p[(uint32_t)step_param_idx] = sv;
                }
                grc = cuGraphAddKernelNode(
                    &gc->nodes[pi], gc->graph,
                    prev ? &prev : NULL, prev ? 1u : 0u, &kparams
                );
                prev = gc->nodes[pi];
            }
            if (grc == CUDA_SUCCESS) {
#if defined(CUDA_VERSION) && CUDA_VERSION < 12000
                grc = cuGraphInstantiate(&gc->exec, gc->graph, NULL, NULL, 0);
#else
                grc = cuGraphInstantiate(&gc->exec, gc->graph, 0ull);
#endif
            }
            if (grc == CUDA_SUCCESS) {
                gc->func_h = func_h;
                gc->gx = gx; gc->gy = gy; gc->gz = gz;
                gc->bx = bx; gc->by = by; gc->bz = bz;
                gc->smem_bytes = smem_bytes;
                gc->n_launches = n_launches;
                gc->buf_a_param_idx = buf_a_param_idx;
                gc->buf_b_param_idx = buf_b_param_idx;
                gc->step_param_idx = step_param_idx;
                gc->step_stride = step_stride;
                gc->step_mask = step_mask;
                gc->odd_copyback_bytes = odd_copyback_bytes;
                gc->nparams = nparams;
                for (uint32_t i = 0; i < nparams; i++) gc->params[i] = base_params[i];
                gc->active = 1;
                if (cuGraphLaunch(gc->exec, stream) == CUDA_SUCCESS) {
                    launched_via_graph = 1;
                } else {
                    gpupres_pingpong_graph_reset_slot(gc);
                    gc->disabled = 1;
                }
            } else {
                gpupres_pingpong_graph_reset_slot(gc);
                gc->disabled = 1;
            }
        } else {
            CUresult urc = CUDA_SUCCESS;
            if (step_param_idx >= 0) {
                for (uint32_t pi = 0; urc == CUDA_SUCCESS && pi < n_launches; pi++) {
                    if (buf_a_param_idx != buf_b_param_idx) {
                        p[buf_a_param_idx] = ((pi & 1u) == 0u) ? buf_a : buf_b;
                        p[buf_b_param_idx] = ((pi & 1u) == 0u) ? buf_b : buf_a;
                    }
                    uint64_t sv = step0 + (uint64_t)pi * step_stride;
                    if (step_mask != 0ull) sv &= step_mask;
                    p[(uint32_t)step_param_idx] = sv;
                    urc = cuGraphExecKernelNodeSetParams(gc->exec, gc->nodes[pi], &kparams);
                }
            }
            if (urc == CUDA_SUCCESS && cuGraphLaunch(gc->exec, stream) == CUDA_SUCCESS) {
                launched_via_graph = 1;
            } else {
                gpupres_pingpong_graph_reset_slot(gc);
                gc->disabled = 1;
            }
        }
    }

    if (!launched_via_graph) {
        for (uint32_t i = 0; i < n_launches; i++) {
            if (buf_a_param_idx != buf_b_param_idx) {
                p[buf_a_param_idx] = ((i & 1u) == 0u) ? buf_a : buf_b;
                p[buf_b_param_idx] = ((i & 1u) == 0u) ? buf_b : buf_a;
            }
            if (step_param_idx >= 0) {
                uint64_t sv = step0 + (uint64_t)i * step_stride;
                if (step_mask != 0ull) sv &= step_mask;
                p[(uint32_t)step_param_idx] = sv;
            }
            CUresult rc = cuLaunchKernel(
                fn, gx, gy, gz, bx, by, bz, smem_bytes, stream, ptrs, NULL
            );
            if (rc != CUDA_SUCCESS) return -(int32_t)rc;
        }

        if ((n_launches & 1u) != 0u && odd_copyback_bytes > 0u && buf_a != 0u && buf_b != 0u && buf_a != buf_b) {
            CUresult rc = cuMemcpyDtoDAsync(
                (CUdeviceptr)buf_a, (CUdeviceptr)buf_b, (size_t)odd_copyback_bytes, stream
            );
            if (rc != CUDA_SUCCESS) return -(int32_t)rc;
        }
    }

    if (ev_end_h) {
        CUresult rc = cuEventRecord((CUevent)(uintptr_t)ev_end_h, stream);
        if (rc != CUDA_SUCCESS) return -(int32_t)rc;
    }

    static int lp_init = 0, lp_on = 0, lp_n = 0;
    if (!lp_init) {
        lp_init = 1;
        lp_on = (getenv("GPU_PRESENT_PROF") != NULL || getenv("PELAGIC_PROF") != NULL);
    }
    if (lp_on && ((++lp_n) % 60) == 0) {
        fprintf(stderr, "[prof] launch batch #%d: n_launches=%u step_stride=%llu gx=%u graph=%d\n",
                lp_n, n_launches, (unsigned long long)step_stride, gx, launched_via_graph);
    }

    return 0;
}

int32_t gpupres_cu_launch_pingpong_batch(
    uint64_t stream_h,
    uint64_t func_h,
    uint32_t gx, uint32_t gy, uint32_t gz,
    uint32_t bx, uint32_t by, uint32_t bz,
    uint32_t smem_bytes,
    uint32_t n_launches,
    uint32_t buf_a_param_idx,
    uint32_t buf_b_param_idx,
    int32_t  step_param_idx,
    uint64_t step_stride,
    uint64_t odd_copyback_bytes,
    uint64_t ev_start_h,
    uint64_t ev_end_h,
    const uint64_t* base_params,
    uint32_t nparams
) {
    return gpupres_cu_launch_pingpong_batch_internal(
        stream_h, func_h,
        gx, gy, gz, bx, by, bz, smem_bytes,
        n_launches, buf_a_param_idx, buf_b_param_idx,
        step_param_idx, step_stride, 0ull,
        odd_copyback_bytes, ev_start_h, ev_end_h,
        base_params, nparams
    );
}

int32_t gpupres_cu_launch_sim_batch(
    uint64_t stream_h,
    uint64_t func_h,
    uint32_t num_basins,
    uint32_t block_threads,
    uint32_t n_launches,
    uint32_t ticks_per_launch,
    uint64_t fluid_bytes,
    uint64_t ev_start_h,
    uint64_t ev_end_h,
    const uint64_t* base_params,
    uint32_t nparams
) {
    if (!func_h || !base_params || nparams < 15u || nparams > 32u || n_launches == 0u) return -1;
    uint64_t params_copy[32];
    for (uint32_t i = 0; i < nparams; i++) params_copy[i] = base_params[i];
    params_copy[13] = (uint64_t)ticks_per_launch;
    int32_t rc = gpupres_cu_launch_pingpong_batch_internal(
        stream_h, func_h,
        num_basins, 1u, 1u,
        block_threads, 1u, 1u,
        0u, n_launches,
        0u, 1u,
        14, (uint64_t)ticks_per_launch, 0xFFFFFFFFull,
        fluid_bytes, ev_start_h, ev_end_h,
        params_copy, nparams
    );
    if (rc != 0) return rc;
    return (int32_t)(n_launches * ticks_per_launch);
}

int32_t gpupres_cu_set_smem_carveout(uint64_t func_h, int32_t pct) {
    if (!func_h) return -1;
    int val = pct;
    if (val < -1) val = CU_SHAREDMEM_CARVEOUT_DEFAULT;
    if (val > 100) val = CU_SHAREDMEM_CARVEOUT_MAX_SHARED;
    CUresult rc = cuFuncSetAttribute(
        (CUfunction)(uintptr_t)func_h,
        CU_FUNC_ATTRIBUTE_PREFERRED_SHARED_MEMORY_CARVEOUT,
        val
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_max_active_blocks_per_sm(
    uint64_t func_h,
    uint32_t block_threads,
    uint32_t dynamic_smem_bytes
) {
    if (!func_h || block_threads == 0u) return -1;
    int blocks = 0;
    CUresult rc = cuOccupancyMaxActiveBlocksPerMultiprocessor(
        &blocks,
        (CUfunction)(uintptr_t)func_h,
        (int)block_threads,
        (size_t)dynamic_smem_bytes
    );
    return (rc == CUDA_SUCCESS) ? (int32_t)blocks : -(int32_t)rc;
}

int32_t gpupres_cu_tune_occupancy(
    uint64_t func_h,
    uint32_t block_threads,
    uint32_t dynamic_smem_bytes,
    int32_t  preferred_carveout_pct,
    int32_t  target_blocks_per_sm
) {
    if (!func_h || block_threads == 0u) return -1;
    CUfunction fn = (CUfunction)(uintptr_t)func_h;
    int blocks = 0;
    (void)gpupres_cu_set_smem_carveout(func_h, preferred_carveout_pct);
    CUresult rc = cuOccupancyMaxActiveBlocksPerMultiprocessor(
        &blocks, fn, (int)block_threads, (size_t)dynamic_smem_bytes
    );
    if (rc == CUDA_SUCCESS && target_blocks_per_sm > 0 && blocks < target_blocks_per_sm) {
        (void)cuFuncSetAttribute(
            fn, CU_FUNC_ATTRIBUTE_PREFERRED_SHARED_MEMORY_CARVEOUT, CU_SHAREDMEM_CARVEOUT_MAX_SHARED
        );
        rc = cuOccupancyMaxActiveBlocksPerMultiprocessor(
            &blocks, fn, (int)block_threads, (size_t)dynamic_smem_bytes
        );
    }
    if (rc != CUDA_SUCCESS) return -(int32_t)rc;
    fprintf(stderr, "[gpu-present] kernel occupancy: %d active blocks/SM (%d threads/SM)\n",
            blocks, blocks * (int)block_threads);
    return (int32_t)blocks;
}

int32_t gpupres_cu_stream_query(uint64_t stream_h) {
    CUresult rc = cuStreamQuery((CUstream)(uintptr_t)stream_h);
    if (rc == CUDA_SUCCESS) return 1;
    if (rc == CUDA_ERROR_NOT_READY) return 0;
    return -(int32_t)rc;
}

int32_t gpupres_cu_stream_sync(uint64_t stream_h) {
    CUresult rc = cuStreamSynchronize((CUstream)(uintptr_t)stream_h);
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_upload_async(uint64_t dst_dptr, uint64_t src_host, uint64_t bytes, uint64_t stream_h) {
    CUresult rc = cuMemcpyHtoDAsync(
        (CUdeviceptr)dst_dptr,
        (const void*)(uintptr_t)src_host,
        (size_t)bytes,
        (CUstream)(uintptr_t)stream_h
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_copy_d2d_async(uint64_t dst_dptr, uint64_t src_dptr, uint64_t bytes, uint64_t stream_h) {
    CUresult rc = cuMemcpyDtoDAsync(
        (CUdeviceptr)dst_dptr,
        (CUdeviceptr)src_dptr,
        (size_t)bytes,
        (CUstream)(uintptr_t)stream_h
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_download_async(uint64_t dst_host, uint64_t src_dptr, uint64_t bytes, uint64_t stream_h) {
    CUresult rc = cuMemcpyDtoHAsync(
        (void*)(uintptr_t)dst_host,
        (CUdeviceptr)src_dptr,
        (size_t)bytes,
        (CUstream)(uintptr_t)stream_h
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_zero_async(uint64_t dptr, size_t bytes, uint64_t stream_h) {
    if (!dptr || bytes == 0u) return 0;
    CUresult rc = cuMemsetD8Async(
        (CUdeviceptr)dptr,
        0u,
        bytes,
        (CUstream)(uintptr_t)stream_h
    );
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

uint64_t gpupres_cu_event_create(void) {
    CUevent ev = NULL;
    if (cuEventCreate(&ev, CU_EVENT_DISABLE_TIMING) != CUDA_SUCCESS) return 0;
    return (uint64_t)(uintptr_t)ev;
}

uint64_t gpupres_cu_event_create_timed(void) {
    CUevent ev = NULL;
    if (cuEventCreate(&ev, CU_EVENT_DEFAULT) != CUDA_SUCCESS) return 0;
    return (uint64_t)(uintptr_t)ev;
}

void gpupres_cu_event_destroy(uint64_t ev_h) {
    if (ev_h) cuEventDestroy((CUevent)(uintptr_t)ev_h);
}

int32_t gpupres_cu_event_record(uint64_t ev_h, uint64_t stream_h) {
    CUresult rc = cuEventRecord((CUevent)(uintptr_t)ev_h, (CUstream)(uintptr_t)stream_h);
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

int32_t gpupres_cu_event_query(uint64_t ev_h) {
    CUresult rc = cuEventQuery((CUevent)(uintptr_t)ev_h);
    if (rc == CUDA_SUCCESS) return 1;
    if (rc == CUDA_ERROR_NOT_READY) return 0;
    fprintf(stderr, "[gpu-present] CUDA event query error: %d\n", (int)rc);
    return -(int32_t)rc;
}

float gpupres_cu_event_elapsed_ms(uint64_t start_ev, uint64_t end_ev) {
    if (!start_ev || !end_ev) return 0.0f;
    float ms = 0.0f;
    if (cuEventElapsedTime(&ms, (CUevent)(uintptr_t)start_ev, (CUevent)(uintptr_t)end_ev) != CUDA_SUCCESS) {
        return 0.0f;
    }
    static int prof_init = 0, prof_on = 0, prof_n = 0;
    static double prof_sum = 0.0;
    if (!prof_init) {
        prof_init = 1;
        prof_on = (getenv("GPU_PRESENT_PROF") != NULL || getenv("PELAGIC_PROF") != NULL);
    }
    if (prof_on) {
        prof_sum += (double)ms;
        prof_n++;
        if ((prof_n % 60) == 0) {
            fprintf(stderr, "[prof] batch avg=%.3f ms (last=%.3f ms, n=%d)\n",
                    prof_sum / (double)prof_n, ms, prof_n);
        }
    }
    return ms;
}

int32_t gpupres_cu_stream_wait_event(uint64_t stream_h, uint64_t ev_h) {
    CUresult rc = cuStreamWaitEvent((CUstream)(uintptr_t)stream_h, (CUevent)(uintptr_t)ev_h, 0);
    return (rc == CUDA_SUCCESS) ? 0 : -(int32_t)rc;
}

void gpupres_set_vsync(int32_t mode) {
    if (mode < 0 || mode > 2) mode = GPUPRES_VSYNC_FIFO;
    if (g_pres.vsync_mode != mode) {
        g_pres.vsync_mode = mode;
        if (!g_pres.headless) g_pres.resize_pending = 1;
    }
}

int32_t gpupres_get_vsync(void) { return g_pres.vsync_mode; }
int32_t gpupres_is_fullscreen(void) { return g_pres.is_fullscreen; }
int32_t gpupres_did_resize(void) {
    int r = g_pres.did_resize;
    g_pres.did_resize = 0;
    return r;
}

void gpupres_toggle_fullscreen(void) {
    if (g_pres.headless || !g_pres.window) return;
    if (!g_pres.is_fullscreen) {
        glfwGetWindowPos(g_pres.window, &g_pres.saved_wx, &g_pres.saved_wy);
        glfwGetWindowSize(g_pres.window, &g_pres.saved_ww, &g_pres.saved_wh);
        GLFWmonitor* mon = glfwGetPrimaryMonitor();
        if (!mon) {
            int mon_count = 0;
            GLFWmonitor** mons = glfwGetMonitors(&mon_count);
            if (mons && mon_count > 0) mon = mons[0];
        }
        if (mon) {
            const GLFWvidmode* mode = glfwGetVideoMode(mon);
            if (mode && mode->width > 0 && mode->height > 0) {
                glfwSetWindowMonitor(g_pres.window, mon, 0, 0, mode->width, mode->height, mode->refreshRate);
                g_pres.is_fullscreen = 1;
                g_pres.resize_pending = 1;
            }
        }
    } else {
        int ww = (g_pres.saved_ww > 320) ? g_pres.saved_ww : 1280;
        int wh = (g_pres.saved_wh > 240) ? g_pres.saved_wh : 720;
        glfwSetWindowMonitor(g_pres.window, NULL, g_pres.saved_wx, g_pres.saved_wy, ww, wh, 0);
        g_pres.is_fullscreen = 0;
        g_pres.resize_pending = 1;
    }
}

void gpupres_set_cursor_mode(int32_t mode) {
    if (g_pres.headless || !g_pres.window) return;
    if (mode < 0 || mode > 3) mode = GPUPRES_CURSOR_ARROW;
    if (g_pres.cursor_mode == mode) return;
    GLFWcursor* cur = NULL;
    switch (mode) {
        case GPUPRES_CURSOR_HAND:      cur = g_pres.cursor_hand;      break;
        case GPUPRES_CURSOR_CROSSHAIR: cur = g_pres.cursor_crosshair; break;
        case GPUPRES_CURSOR_HRESIZE:   cur = g_pres.cursor_hresize;   break;
        default:                       cur = g_pres.cursor_arrow;     break;
    }
    glfwSetCursor(g_pres.window, cur);
    g_pres.cursor_mode = mode;
}

uint32_t gpupres_poll_events(void) {
    if (g_pres.headless) return 0;
    g_pres.key_edges = 0;
    g_pres.key_edges_ext = 0;
    g_pres.key_queue_head = 0;
    g_pres.key_queue_count = 0;
    g_pres.scroll_dy = 0.0;
    glfwPollEvents();
    g_pres.should_close = glfwWindowShouldClose(g_pres.window);

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(g_pres.window, &fbw, &fbh);
    if (fbw > 0 && fbh > 0 && (g_pres.resize_pending || (uint32_t)fbw != g_pres.width || (uint32_t)fbh != g_pres.height)) {
        if (gpupres_recreate_swapchain_internal((uint32_t)fbw, (uint32_t)fbh) == 0) {
            g_pres.did_resize = 1;
        }
    }

    int ww = 1, wh = 1;
    glfwGetWindowSize(g_pres.window, &ww, &wh);
    double sx = (ww > 0) ? ((double)g_pres.width / (double)ww) : 1.0;
    double sy = (wh > 0) ? ((double)g_pres.height / (double)wh) : 1.0;
    double raw_x = 0.0, raw_y = 0.0;
    glfwGetCursorPos(g_pres.window, &raw_x, &raw_y);
    g_pres.prev_mouse_x = g_pres.mouse_x;
    g_pres.prev_mouse_y = g_pres.mouse_y;
    g_pres.mouse_x = raw_x * sx;
    g_pres.mouse_y = raw_y * sy;
    g_pres.mouse_dx = g_pres.mouse_x - g_pres.prev_mouse_x;
    g_pres.mouse_dy = g_pres.mouse_y - g_pres.prev_mouse_y;

    uint32_t mb = 0;
    if (glfwGetMouseButton(g_pres.window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS) mb |= GPUPRES_MOUSE_LEFT;
    if (glfwGetMouseButton(g_pres.window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS) mb |= GPUPRES_MOUSE_RIGHT;
    if (glfwGetMouseButton(g_pres.window, GLFW_MOUSE_BUTTON_MIDDLE) == GLFW_PRESS) mb |= GPUPRES_MOUSE_MIDDLE;
    g_pres.mouse_click_edges = mb & ~g_pres.prev_mouse_buttons;
    g_pres.mouse_release_edges = g_pres.prev_mouse_buttons & ~mb;
    g_pres.prev_mouse_buttons = mb;
    g_pres.mouse_buttons = mb;
    return g_pres.key_edges;
}

int32_t  gpupres_should_close(void) { return g_pres.should_close; }
uint32_t gpupres_key_held(void) { return g_pres.key_held; }
uint32_t gpupres_key_edges_ext(void) { return g_pres.key_edges_ext; }
uint32_t gpupres_key_held_ext(void) { return g_pres.key_held_ext; }
float    gpupres_mouse_x(void) { return (float)g_pres.mouse_x; }
float    gpupres_mouse_y(void) { return (float)g_pres.mouse_y; }
float    gpupres_mouse_dx(void) { return (float)g_pres.mouse_dx; }
float    gpupres_mouse_dy(void) { return (float)g_pres.mouse_dy; }
float    gpupres_scroll_dy(void) { return (float)g_pres.scroll_dy; }
uint32_t gpupres_mouse_buttons(void) { return g_pres.mouse_buttons; }
uint32_t gpupres_mouse_click_edges(void) { return g_pres.mouse_click_edges; }
uint32_t gpupres_mouse_release_edges(void) { return g_pres.mouse_release_edges; }

uint32_t gpupres_key_queue_len(void) { return g_pres.key_queue_count; }

int32_t gpupres_pop_key_event(int32_t* out_key, int32_t* out_mods) {
    if (g_pres.key_queue_count == 0u) return 0;
    uint32_t idx = g_pres.key_queue_head;
    if (out_key)  *out_key  = g_pres.key_queue_keys[idx];
    if (out_mods) *out_mods = g_pres.key_queue_mods[idx];
    g_pres.key_queue_head = (idx + 1u) % GPUPRES_KEY_QUEUE_CAP;
    g_pres.key_queue_count--;
    return 1;
}

void gpupres_set_title(const char* title) {
    if (!g_pres.headless && g_pres.window && title) {
        glfwSetWindowTitle(g_pres.window, title);
    }
}

int32_t gpupres_dump_ppm(const char* path) {
    if (!path || !g_pres.cu_fb_dptr) return -1;
    cuStreamSynchronize(g_pres.render_stream);
    uint8_t* raw = (uint8_t*)malloc(g_pres.fb_bytes);
    if (!raw) return -2;
    if (cuMemcpyDtoH(raw, g_pres.cu_fb_dptr, g_pres.fb_bytes) != CUDA_SUCCESS) {
        free(raw);
        return -3;
    }
    FILE* f = fopen(path, "wb");
    if (!f) {
        free(raw);
        return -4;
    }
    fprintf(f, "P6\n%u %u\n255\n", g_pres.width, g_pres.height);
    size_t npix = (size_t)g_pres.width * (size_t)g_pres.height;
    uint8_t* rgb = (uint8_t*)malloc(npix * 3u);
    if (!rgb) {
        fclose(f);
        free(raw);
        return -5;
    }
    for (size_t i = 0; i < npix; i++) {
        if (g_pres.is_bgra) {
            rgb[i * 3 + 0] = raw[i * 4 + 2];
            rgb[i * 3 + 1] = raw[i * 4 + 1];
            rgb[i * 3 + 2] = raw[i * 4 + 0];
        } else {
            rgb[i * 3 + 0] = raw[i * 4 + 0];
            rgb[i * 3 + 1] = raw[i * 4 + 1];
            rgb[i * 3 + 2] = raw[i * 4 + 2];
        }
    }
    fwrite(rgb, 1, npix * 3u, f);
    fclose(f);
    free(rgb);
    free(raw);
    return 0;
}

int32_t gpupres_readback_rgba(uint8_t* out_rgba, size_t max_bytes) {
    if (!out_rgba || !g_pres.cu_fb_dptr) return -1;
    if (max_bytes < g_pres.fb_bytes) return -2;
    if (g_pres.render_stream) cuStreamSynchronize(g_pres.render_stream);
    if (cuMemcpyDtoH(out_rgba, g_pres.cu_fb_dptr, g_pres.fb_bytes) != CUDA_SUCCESS) {
        return -3;
    }
    if (g_pres.is_bgra) {
        size_t npix = (size_t)g_pres.width * (size_t)g_pres.height;
        for (size_t i = 0; i < npix; i++) {
            uint8_t tmp = out_rgba[i * 4 + 0];
            out_rgba[i * 4 + 0] = out_rgba[i * 4 + 2];
            out_rgba[i * 4 + 2] = tmp;
        }
    }
    return 0;
}

void gpupres_shutdown(void) {
    if (g_pres.compute_stream) cuStreamSynchronize(g_pres.compute_stream);
    if (g_pres.render_stream) cuStreamSynchronize(g_pres.render_stream);
    gpupres_cu_pingpong_graph_reset();
    if (!g_pres.headless && g_pres.device) {
        gpupres_destroy_swapchain_internal();
        if (g_pres.cmd_pool) vkDestroyCommandPool(g_pres.device, g_pres.cmd_pool, NULL);
        vkDestroyDevice(g_pres.device, NULL);
        if (g_pres.surface) vkDestroySurfaceKHR(g_pres.instance, g_pres.surface, NULL);
        if (g_pres.instance) vkDestroyInstance(g_pres.instance, NULL);
        if (g_pres.window) glfwSetCursor(g_pres.window, NULL);
        if (g_pres.cursor_arrow)     { glfwDestroyCursor(g_pres.cursor_arrow);     g_pres.cursor_arrow = NULL; }
        if (g_pres.cursor_hand)      { glfwDestroyCursor(g_pres.cursor_hand);      g_pres.cursor_hand = NULL; }
        if (g_pres.cursor_crosshair) { glfwDestroyCursor(g_pres.cursor_crosshair); g_pres.cursor_crosshair = NULL; }
        if (g_pres.cursor_hresize)   { glfwDestroyCursor(g_pres.cursor_hresize);   g_pres.cursor_hresize = NULL; }
        if (g_pres.window) glfwDestroyWindow(g_pres.window);
        glfwSetMonitorCallback(NULL);
        glfwTerminate();
    } else if (g_pres.headless && g_pres.cu_fb_dptr) {
        cuMemFree(g_pres.cu_fb_dptr);
    }
    if (g_pres.compute_stream) cuStreamDestroy(g_pres.compute_stream);
    if (g_pres.render_stream) cuStreamDestroy(g_pres.render_stream);
#if defined(CUDA_VERSION) && CUDA_VERSION >= 12040
    if (g_pres.compute_gctx) cuGreenCtxDestroy(g_pres.compute_gctx);
    if (g_pres.render_gctx) cuGreenCtxDestroy(g_pres.render_gctx);
#endif
    if (g_pres.primary_ctx) cuDevicePrimaryCtxRelease(g_pres.cu_dev);
    memset(&g_pres, 0, sizeof(g_pres));
}
