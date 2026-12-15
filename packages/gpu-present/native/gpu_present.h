// Zero-Copy Vulkan <-> CUDA Swapchain Presenter + CUDA Green Contexts + GLFW Input
//
// C ABI header for `packages/gpu-present/native/gpu_present.c`.

#ifndef GPUPRES_GPU_PRESENT_H
#define GPUPRES_GPU_PRESENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// VSync / swapchain present modes
enum {
    GPUPRES_VSYNC_FIFO      = 0, // Rock-solid VSync (zero tearing)
    GPUPRES_VSYNC_MAILBOX   = 1, // Low-latency triple-buffered
    GPUPRES_VSYNC_IMMEDIATE = 2  // Uncapped / tear-allowed
};

// Standard window cursor modes
enum {
    GPUPRES_CURSOR_ARROW     = 0,
    GPUPRES_CURSOR_HAND      = 1,
    GPUPRES_CURSOR_CROSSHAIR = 2,
    GPUPRES_CURSOR_HRESIZE   = 3
};

// Primary key bitmask (returned by gpupres_poll_events / gpupres_key_held)
enum {
    GPUPRES_KEY_SPACE    = 1u << 0,
    GPUPRES_KEY_UP       = 1u << 1,  // Up / = / Numpad +
    GPUPRES_KEY_DOWN     = 1u << 2,  // Down / - / Numpad -
    GPUPRES_KEY_LEFT     = 1u << 3,
    GPUPRES_KEY_RIGHT    = 1u << 4,
    GPUPRES_KEY_V        = 1u << 5,
    GPUPRES_KEY_M        = 1u << 6,
    GPUPRES_KEY_T        = 1u << 7,
    GPUPRES_KEY_R        = 1u << 8,
    GPUPRES_KEY_PRTSCR   = 1u << 9,  // F12 / PrintScreen
    GPUPRES_KEY_ESC      = 1u << 10,
    GPUPRES_KEY_H        = 1u << 11, // H / F1 / /
    GPUPRES_KEY_P        = 1u << 12,
    GPUPRES_KEY_F5       = 1u << 13,
    GPUPRES_KEY_F9       = 1u << 14, // F9 / Backspace
    GPUPRES_KEY_F10      = 1u << 15,
    GPUPRES_KEY_LBRACKET = 1u << 16,
    GPUPRES_KEY_RBRACKET = 1u << 17,
    GPUPRES_KEY_HOME     = 1u << 18, // Home / 0
    GPUPRES_KEY_I        = 1u << 19,
    GPUPRES_KEY_1        = 1u << 20,
    GPUPRES_KEY_2        = 1u << 21,
    GPUPRES_KEY_3        = 1u << 22,
    GPUPRES_KEY_4        = 1u << 23,
    GPUPRES_KEY_5        = 1u << 24,
    GPUPRES_KEY_F        = 1u << 25,
    GPUPRES_KEY_G        = 1u << 26,
    GPUPRES_KEY_TAB      = 1u << 27, // Tab / U
    GPUPRES_KEY_F11      = 1u << 28,
    GPUPRES_KEY_L        = 1u << 29,
    GPUPRES_KEY_Y        = 1u << 30
};

// Extended key bitmask (returned by gpupres_key_edges_ext / gpupres_key_held_ext)
enum {
    GPUPRES_KEY_EXT_W   = 1u << 0,
    GPUPRES_KEY_EXT_A   = 1u << 1,
    GPUPRES_KEY_EXT_S   = 1u << 2,
    GPUPRES_KEY_EXT_D   = 1u << 3,
    GPUPRES_KEY_EXT_6   = 1u << 4,
    GPUPRES_KEY_EXT_7   = 1u << 5,
    GPUPRES_KEY_EXT_8   = 1u << 6,
    GPUPRES_KEY_EXT_B   = 1u << 7,
    GPUPRES_KEY_EXT_O   = 1u << 8,
    GPUPRES_KEY_EXT_N   = 1u << 9,
    GPUPRES_KEY_EXT_F12 = 1u << 10, // F12 / PrintScreen
    GPUPRES_KEY_EXT_Q   = 1u << 11,
    GPUPRES_KEY_EXT_E   = 1u << 12
};

// Mouse button bitmask
enum {
    GPUPRES_MOUSE_LEFT   = 1u << 0,
    GPUPRES_MOUSE_RIGHT  = 1u << 1,
    GPUPRES_MOUSE_MIDDLE = 1u << 2
};

// Lifecycle
int32_t  gpupres_init(uint32_t width, uint32_t height, int32_t headless, const char* title);
int32_t  gpupres_init_ex(uint32_t width, uint32_t height, int32_t headless, const char* title, uint32_t render_sms);
int32_t  gpupres_resize(uint32_t width, uint32_t height);
void     gpupres_shutdown(void);

// Shared zero-copy framebuffer & CUDA Green Context streams
uint64_t gpupres_fb_dptr(void);
uint32_t gpupres_fb_width(void);
uint32_t gpupres_fb_height(void);
uint32_t gpupres_window_width(void);
uint32_t gpupres_window_height(void);
int32_t  gpupres_fb_is_bgra(void);
uint64_t gpupres_compute_stream(void);
uint64_t gpupres_render_stream(void);
int32_t  gpupres_green_ctx_active(void);
uint32_t gpupres_compute_sms(void);
uint32_t gpupres_render_sms(void);

// Zero-copy frame pacing, GPU-to-GPU presentation & readback
int32_t  gpupres_begin_render(void);
int32_t  gpupres_end_and_present(void);
int32_t  gpupres_dump_ppm(const char* path);
int32_t  gpupres_readback_rgba(uint8_t* out_rgba, size_t max_bytes);

// CUDA Driver API helpers (PTX module loading, streams, async transfers, events, memory)
uint64_t gpupres_cu_alloc(uint64_t bytes);
void     gpupres_cu_free(uint64_t dptr);
uint64_t gpupres_cu_load_ptx(const char* ptx, size_t len);
uint64_t gpupres_cu_get_func(uint64_t mod_h, const char* name);
void     gpupres_cu_unload_module(uint64_t mod_h);
int32_t  gpupres_cu_launch(
    uint64_t stream_h,
    uint64_t func_h,
    uint32_t gx, uint32_t gy, uint32_t gz,
    uint32_t bx, uint32_t by, uint32_t bz,
    uint32_t smem_bytes,
    const uint64_t* params,
    uint32_t nparams
);
int32_t  gpupres_cu_launch_pingpong_batch(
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
);
int32_t  gpupres_cu_launch_sim_batch(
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
);
void     gpupres_cu_pingpong_graph_reset(void);
int32_t  gpupres_cu_set_smem_carveout(uint64_t func_h, int32_t pct);
int32_t  gpupres_cu_max_active_blocks_per_sm(
    uint64_t func_h,
    uint32_t block_threads,
    uint32_t dynamic_smem_bytes
);
int32_t  gpupres_cu_tune_occupancy(
    uint64_t func_h,
    uint32_t block_threads,
    uint32_t dynamic_smem_bytes,
    int32_t  preferred_carveout_pct,
    int32_t  target_blocks_per_sm
);
int32_t  gpupres_cu_stream_query(uint64_t stream_h);
int32_t  gpupres_cu_stream_sync(uint64_t stream_h);
int32_t  gpupres_cu_upload_async(uint64_t dst_dptr, uint64_t src_host, uint64_t bytes, uint64_t stream_h);
int32_t  gpupres_cu_copy_d2d_async(uint64_t dst_dptr, uint64_t src_dptr, uint64_t bytes, uint64_t stream_h);
int32_t  gpupres_cu_download_async(uint64_t dst_host, uint64_t src_dptr, uint64_t bytes, uint64_t stream_h);
int32_t  gpupres_cu_zero_async(uint64_t dptr, size_t bytes, uint64_t stream_h);
uint64_t gpupres_cu_event_create(void);
uint64_t gpupres_cu_event_create_timed(void);
void     gpupres_cu_event_destroy(uint64_t ev_h);
int32_t  gpupres_cu_event_record(uint64_t ev_h, uint64_t stream_h);
int32_t  gpupres_cu_event_query(uint64_t ev_h);
float    gpupres_cu_event_elapsed_ms(uint64_t start_ev, uint64_t end_ev);
int32_t  gpupres_cu_stream_wait_event(uint64_t stream_h, uint64_t ev_h);

// Window, VSync, Fullscreen, Cursor & Input polling
void     gpupres_set_vsync(int32_t mode);
int32_t  gpupres_get_vsync(void);
int32_t  gpupres_is_fullscreen(void);
int32_t  gpupres_did_resize(void);
void     gpupres_toggle_fullscreen(void);
void     gpupres_set_cursor_mode(int32_t mode);
void     gpupres_set_title(const char* title);
uint32_t gpupres_poll_events(void);
int32_t  gpupres_should_close(void);
uint32_t gpupres_key_held(void);
uint32_t gpupres_key_edges_ext(void);
uint32_t gpupres_key_held_ext(void);
float    gpupres_mouse_x(void);
float    gpupres_mouse_y(void);
float    gpupres_mouse_dx(void);
float    gpupres_mouse_dy(void);
float    gpupres_scroll_dy(void);
uint32_t gpupres_mouse_buttons(void);
uint32_t gpupres_mouse_click_edges(void);
uint32_t gpupres_mouse_release_edges(void);
uint32_t gpupres_key_queue_len(void);
int32_t  gpupres_pop_key_event(int32_t* out_key, int32_t* out_mods);

#ifdef __cplusplus
}
#endif

#endif // GPUPRES_GPU_PRESENT_H
