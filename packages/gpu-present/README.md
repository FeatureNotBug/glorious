# `gpu_present` — Zero-Copy Vulkan <-> CUDA Presenter for Glorious

Reusable, domain-agnostic GPU presentation library for Glorious programs:

- **Zero-Copy VRAM Swapchain**: Exports a device-local Vulkan buffer (`VK_KHR_external_memory_fd`) directly into CUDA (`cuImportExternalMemory`) so PTX render kernels write straight into the presentation framebuffer with zero host copies.
- **GPU-to-GPU Synchronization**: Uses exported binary semaphores (`VK_KHR_external_semaphore_fd` <-> `cuImportExternalSemaphore`) so CUDA and Vulkan synchronize entirely on the GPU.
- **CUDA Green Contexts**: Automatically partitions SMs (`cuDevSmResourceSplitByCount` + `cuGreenCtxCreate`) into a dedicated compute stream and a low-latency render stream (gracefully falling back to async CUDA streams on older drivers/GPUs).
- **Linear Resource Safety**: `Presenter`, `FrameToken`, `CudaModule`, `CudaEvent`, and `DeviceBuf` are linear `Use<[1, 1]>` types in Glorious — forgetting to shut down, present a begun frame, or destroy a GPU resource is a compile-time error.
- **Interactive Window + Headless Mode**: Live resize, fullscreen toggle, VSync modes (`Fifo`, `Mailbox`, `Immediate`), standard tool cursors, edge/hold keyboard & mouse polling, plus headless CUDA VRAM mode and `.ppm` screenshot dumps.

## 15-Line Zero-Copy GPU Kernel Window

```glorious
use gpu_present::{Presenter, FrameToken, CudaModule, Grid3, KEY_ESC};
use std::vec::{Vec};

fn run(ptx: &str) -> Result<(), i32> {
    let mut pres = Presenter::init(1280u32, 720u32, "Zero-Copy GPU Window")?;
    let module = CudaModule::load_ptx(ptx)?;
    let kernel = CudaModule::get_func(&module, "render_frame")?;
    let rstream = Presenter::render_stream(&pres);
    let mut frame = 0u64;
    while({ not(Presenter::should_close(&pres)) }) {
        let inp = Presenter::poll_events(&mut pres);
        if(InputState::key_pressed(inp, KEY_ESC)) { break };
        let tok = Presenter::begin_frame(&mut pres)?;
        let mut args: Vec<u64> = Vec::new();
        Vec::push(&mut args, FrameToken::fb_dptr(&tok));
        Vec::push(&mut args, FrameToken::width(&tok) as u64);
        Vec::push(&mut args, FrameToken::height(&tok) as u64);
        Vec::push(&mut args, frame);
        let gx = (FrameToken::width(&tok) + 15u32) / 16u32;
        let gy = (FrameToken::height(&tok) + 15u32) / 16u32;
        CudaStream::launch(rstream, kernel, Grid3::d2(gx, gy), Grid3::d2(16u32, 16u32), 0u32, &args)?;
        Presenter::present(&mut pres, tok)?;
        frame = frame + 1u64
    };
    CudaModule::unload(module);
    Presenter::shutdown(pres);
    Ok(())
}
```

## Building & Linking

Compile the native C backend (0 warnings with `-Wall -Wextra`):

```bash
CUDA_INC="${CUDA_INC:-/usr/local/cuda/include}"
clang -O3 -Wall -Wextra -I"$CUDA_INC" \
    -c packages/gpu-present/native/gpu_present.c \
    -o target/gpu_present.o
```

Link into any Glorious native binary:

```bash
glorious2 native my_app.glorious -o target/my_app \
    --link-arg target/gpu_present.o \
    -l glfw -l vulkan -l cuda
```

### Environment Variables

- `GLFW_PLATFORM`: Explicit GLFW backend override (`x11` or `wayland`).
- `GPU_PRESENT_WAYLAND=1`: Opt into native Wayland when `GLFW_PLATFORM` is unset (defaults to X11/XWayland when `DISPLAY` is available for DPMS hotplug stability).
