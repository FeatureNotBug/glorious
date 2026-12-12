// Nexus 3D Web Host (`docs/site/nexus/nexus.js`):
// Persistent WebAssembly C-ABI host + Real WebGPU renderer (using WGSL emitted by
// `nexus_render::webgpu::scene_wgsl()`) + Automatic Real WebGL2 fallback + SW fallback.
//
// Performance architecture:
//   - `nexus_web.wasm` is instantiated ONCE; `NexusApp` stays alive on the WASM heap.
//   - Static GPU assets (meshes, RGBA8 textures, MToon/PBR materials) are uploaded to the
//     GPU ONLY when `asset_epoch` changes (initial load, avatar switch, or reset).
//   - Every `requestAnimationFrame` steps `nexus_step(...)` (~1-3 ms) and uploads ONLY tiny
//     per-frame dynamic buffers (camera, sky, point lights, bone matrices, draw uniforms).

const textDecoder = new TextDecoder("utf-8");

// Input & action bitmasks (must match `packages/nexus/client/web.glorious`)
export const KEY_W = 1;
export const KEY_S = 2;
export const KEY_A = 4;
export const KEY_D = 8;
export const KEY_JUMP = 16;
export const KEY_SPRINT = 32;
export const KEY_CROUCH = 64;
export const ACT_THROW = 128;
export const ACT_SPAWN_PROP = 256;
export const ACT_CYCLE_DEBUG = 512;
export const ACT_TOGGLE_BOT = 1024;
export const ACT_RESET = 2048;

const PACKET_WORDS = 10;
const UNIFORM_STRIDE = 256;

const CC0_PRESETS = {
  "polydancer.vrm": {
    localUrl: "./assets/polydancer.vrm",
    fallbackUrl: "https://arweave.net/jPOg-G0MPH55ZQmamFhT9f8cHn-hjeAQ0mRO5gWeKMQ"
  },
  "polybot.vrm": {
    localUrl: "./assets/polybot.vrm",
    fallbackUrl: "https://arweave.net/DUR8v-IugXppdMBxPdE1rDO2dZCJJ7ZgBTXSRgPJFNo"
  },
  "astrodisco.vrm": {
    localUrl: "./assets/astrodisco.vrm",
    fallbackUrl: "https://arweave.net/uS4wvZn6sURMWJuwWzWnCqGaqDtZSiQQdTwci0f6hmM"
  }
};

// =========================================================================
// Persistent WASM Instance Wrapper
// =========================================================================

export function createWasiImports(getMemory, options = {}) {
  return {
    wasi_snapshot_preview1: {
      fd_write(fd, iovs, iovsLen, nwrittenPtr) {
        const mem = getMemory();
        const dv = new DataView(mem.buffer);
        const u8 = new Uint8Array(mem.buffer);
        let total = 0;
        let text = "";
        for (let i = 0; i < iovsLen; i++) {
          const ptr = dv.getUint32(iovs + i * 8, true);
          const len = dv.getUint32(iovs + i * 8 + 4, true);
          text += textDecoder.decode(u8.subarray(ptr, ptr + len));
          total += len;
        }
        if (fd === 1 && typeof options.onPrint === "function") options.onPrint(text);
        else if (fd === 2 && typeof options.onError === "function") options.onError(text);
        dv.setUint32(nwrittenPtr, total, true);
        return 0;
      },
      fd_read(_fd, _iovs, _iovsLen, nreadPtr) {
        const mem = getMemory();
        new DataView(mem.buffer).setUint32(nreadPtr, 0, true);
        return 0;
      },
      proc_exit(code) {
        if (code !== 0) {
          const err = new Error(`WASM exited with code ${code}`);
          err.exitCode = code;
          throw err;
        }
      },
      clock_time_get(clk, _prec, outPtr) {
        const mem = getMemory();
        const ms = clk === 0 ? Date.now() : performance.now();
        new DataView(mem.buffer).setBigUint64(outPtr, BigInt(Math.round(ms * 1e6)), true);
        return 0;
      },
      random_get(buf, len) {
        const mem = getMemory();
        globalThis.crypto.getRandomValues(new Uint8Array(mem.buffer, buf >>> 0, len >>> 0));
        return 0;
      },
      args_sizes_get(argcPtr, bufSzPtr) {
        const mem = getMemory();
        const dv = new DataView(mem.buffer);
        dv.setUint32(argcPtr, 0, true);
        dv.setUint32(bufSzPtr, 0, true);
        return 0;
      },
      args_get() {
        return 0;
      }
    }
  };
}

export class NexusWasmHost {
  constructor(instance) {
    this.instance = instance;
    this.ex = instance.exports;
    this.memory = this.ex.memory;
  }

  static async instantiate(wasmBytes, options = {}) {
    let mem = null;
    const imports = createWasiImports(() => mem, options);
    const { instance } = await WebAssembly.instantiate(wasmBytes, imports);
    mem = instance.exports.memory;
    return new NexusWasmHost(instance);
  }

  viewU8(ptr, len) {
    if (!ptr || len <= 0) return new Uint8Array(0);
    return new Uint8Array(this.memory.buffer, ptr >>> 0, len >>> 0);
  }

  viewU32(ptr, count) {
    if (!ptr || count <= 0) return new Uint32Array(0);
    return new Uint32Array(this.memory.buffer, ptr >>> 0, count >>> 0);
  }

  init(width, height) {
    return this.ex.nexus_init(width | 0, height | 0);
  }

  resize(width, height) {
    this.ex.nexus_resize(width | 0, height | 0);
  }

  reset() {
    return this.ex.nexus_reset();
  }

  loadLocalVrm(bytes) {
    if (!bytes || bytes.byteLength === 0) {
      return this.ex.nexus_load_local_vrm(0, 0);
    }
    const ptr = this.ex.nexus_alloc(bytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, ptr >>> 0, bytes.byteLength).set(bytes);
      return this.ex.nexus_load_local_vrm(ptr, bytes.byteLength);
    } finally {
      this.ex.nexus_free(ptr, bytes.byteLength);
    }
  }

  loadBotVrm(bytes) {
    if (!bytes || bytes.byteLength === 0) {
      return this.ex.nexus_load_bot_vrm(0, 0);
    }
    const ptr = this.ex.nexus_alloc(bytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, ptr >>> 0, bytes.byteLength).set(bytes);
      return this.ex.nexus_load_bot_vrm(ptr, bytes.byteLength);
    } finally {
      this.ex.nexus_free(ptr, bytes.byteLength);
    }
  }

  pushRelayRx(bytes) {
    if (!bytes || bytes.byteLength === 0) return;
    const ptr = this.ex.nexus_alloc(bytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, ptr >>> 0, bytes.byteLength).set(bytes);
      this.ex.nexus_push_relay_rx(ptr, bytes.byteLength);
    } finally {
      this.ex.nexus_free(ptr, bytes.byteLength);
    }
  }

  step(dt, keys, dx, dy, wheel, actions) {
    return this.ex.nexus_step(dt, keys | 0, dx, dy, wheel, actions | 0);
  }

  sceneWgsl() {
    return textDecoder.decode(
      this.viewU8(this.ex.nexus_scene_wgsl_ptr(), this.ex.nexus_scene_wgsl_len())
    );
  }

  hudJson() {
    const raw = this.viewU8(this.ex.nexus_hud_json_ptr(), this.ex.nexus_hud_json_len());
    if (raw.byteLength === 0) return null;
    return JSON.parse(textDecoder.decode(raw));
  }

  relayTxBytes() {
    return this.viewU8(this.ex.nexus_relay_tx_ptr(), this.ex.nexus_relay_tx_len());
  }

  renderSoftwareRgba() {
    const ptr = this.ex.nexus_render_sw();
    const len = this.ex.nexus_sw_rgba_len();
    return this.viewU8(ptr, len);
  }
}

// =========================================================================
// Primary Renderer: Real WebGPU (`navigator.gpu` + WGSL from `nexus_render`)
// =========================================================================

class WebGpuRenderer {
  constructor(canvas, device, ctx, format, pipelines, layouts, whiteTex, sampler) {
    this.kind = "WebGPU";
    this.canvas = canvas;
    this.device = device;
    this.ctx = ctx;
    this.format = format;
    this.pipelines = pipelines;
    this.layouts = layouts;
    this.whiteTex = whiteTex;
    this.whiteView = whiteTex.createView();
    this.sampler = sampler;
    this.sampleCount = 4;

    this.targetW = 0;
    this.targetH = 0;
    this.msaaTex = null;
    this.msaaView = null;
    this.depthTex = null;
    this.depthView = null;

    // Static GPU caches (updated ONLY when `assetEpoch` or `resetEpoch` changes)
    this.syncedEpoch = -1;
    this.syncedResetEpoch = -1;
    this.meshes = [];
    this.textures = [];
    this.materialBuf = null;
    this.materialBufCap = 0;
    this.texBindGroups = new Map(); // texKey (-1 for white, or >= 0) -> GPUBindGroup

    // Dynamic per-frame GPU buffers (reused across frames, grown only if needed)
    this.cameraBuf = device.createBuffer({
      size: 256,
      usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST
    });
    this.skyBuf = device.createBuffer({
      size: 128,
      usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST
    });
    this.lightsBuf = this.makeBuf(256, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.lightsCap = 256;
    this.bonesBuf = this.makeBuf(16384, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.bonesCap = 16384;
    this.drawsBuf = this.makeBuf(32768, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
    this.drawsCap = 32768;
    this.linesBuf = this.makeBuf(4096, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST);
    this.linesCap = 4096;

    this.bg0 = null;
    this.bg2 = null;
    this.rebuildBg0();
    this.rebuildBg2();
  }

  static async create(canvas, wasm) {
    if (typeof navigator === "undefined" || !navigator.gpu) return null;
    const adapter = await navigator.gpu.requestAdapter({ powerPreference: "high-performance" });
    if (!adapter) return null;
    const device = await adapter.requestDevice();
    const ctx = canvas.getContext("webgpu");
    if (!ctx) return null;
    const format = navigator.gpu.getPreferredCanvasFormat();
    ctx.configure({ device, format, alphaMode: "opaque" });

    const wgslCode = wasm.sceneWgsl();
    const module = device.createShaderModule({ label: "nexus_scene_wgsl", code: wgslCode });
    if (typeof module.getCompilationInfo === "function") {
      const info = await module.getCompilationInfo();
      const errs = info.messages.filter((m) => m.type === "error");
      if (errs.length > 0) {
        throw new Error(`WGSL compile error: ${errs[0].message}`);
      }
    }

    const bgl0 = device.createBindGroupLayout({
      entries: [
        {
          binding: 0,
          visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT,
          buffer: { type: "uniform" }
        },
        {
          binding: 1,
          visibility: GPUShaderStage.FRAGMENT,
          buffer: { type: "read-only-storage" }
        },
        {
          binding: 2,
          visibility: GPUShaderStage.FRAGMENT,
          buffer: { type: "uniform" }
        }
      ]
    });

    const bgl1 = device.createBindGroupLayout({
      entries: [
        {
          binding: 0,
          visibility: GPUShaderStage.FRAGMENT,
          buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 80 }
        },
        {
          binding: 1,
          visibility: GPUShaderStage.FRAGMENT,
          texture: { sampleType: "float" }
        },
        {
          binding: 2,
          visibility: GPUShaderStage.FRAGMENT,
          sampler: { type: "filtering" }
        }
      ]
    });

    const bgl2 = device.createBindGroupLayout({
      entries: [
        {
          binding: 0,
          visibility: GPUShaderStage.VERTEX,
          buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 144 }
        },
        {
          binding: 1,
          visibility: GPUShaderStage.VERTEX,
          buffer: { type: "read-only-storage" }
        }
      ]
    });

    const meshLayout = device.createPipelineLayout({ bindGroupLayouts: [bgl0, bgl1, bgl2] });
    const pass0Layout = device.createPipelineLayout({ bindGroupLayouts: [bgl0] });

    const vertexBufferLayout = {
      arrayStride: 72,
      stepMode: "vertex",
      attributes: [
        { shaderLocation: 0, offset: 0, format: "float32x3" },
        { shaderLocation: 1, offset: 12, format: "float32x3" },
        { shaderLocation: 2, offset: 24, format: "float32x2" },
        { shaderLocation: 3, offset: 32, format: "float32x4" },
        { shaderLocation: 4, offset: 48, format: "uint16x4" },
        { shaderLocation: 5, offset: 56, format: "float32x4" }
      ]
    };

    const makeMeshPipeline = (cullMode) =>
      device.createRenderPipeline({
        layout: meshLayout,
        vertex: { module, entryPoint: "vs_main", buffers: [vertexBufferLayout] },
        fragment: { module, entryPoint: "fs_main", targets: [{ format }] },
        primitive: { topology: "triangle-list", frontFace: "ccw", cullMode },
        depthStencil: { format: "depth24plus", depthWriteEnabled: true, depthCompare: "less" },
        multisample: { count: 4 }
      });

    const skyPipeline = device.createRenderPipeline({
      layout: pass0Layout,
      vertex: { module, entryPoint: "vs_sky" },
      fragment: { module, entryPoint: "fs_sky", targets: [{ format }] },
      primitive: { topology: "triangle-list", cullMode: "none" },
      depthStencil: { format: "depth24plus", depthWriteEnabled: false, depthCompare: "less-equal" },
      multisample: { count: 4 }
    });

    const linePipeline = device.createRenderPipeline({
      layout: pass0Layout,
      vertex: {
        module,
        entryPoint: "vs_line",
        buffers: [
          {
            arrayStride: 28,
            stepMode: "vertex",
            attributes: [
              { shaderLocation: 0, offset: 0, format: "float32x3" },
              { shaderLocation: 1, offset: 12, format: "float32x4" }
            ]
          }
        ]
      },
      fragment: { module, entryPoint: "fs_line", targets: [{ format }] },
      primitive: { topology: "line-list" },
      depthStencil: { format: "depth24plus", depthWriteEnabled: false, depthCompare: "less-equal" },
      multisample: { count: 4 }
    });

    const whiteTex = device.createTexture({
      size: [1, 1, 1],
      format: "rgba8unorm",
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST
    });
    device.queue.writeTexture(
      { texture: whiteTex },
      new Uint8Array([255, 255, 255, 255]),
      { bytesPerRow: 4 },
      [1, 1, 1]
    );

    const sampler = device.createSampler({
      addressModeU: "repeat",
      addressModeV: "repeat",
      magFilter: "linear",
      minFilter: "linear"
    });

    return new WebGpuRenderer(
      canvas,
      device,
      ctx,
      format,
      {
        sky: skyPipeline,
        meshCull: makeMeshPipeline("back"),
        meshNoCull: makeMeshPipeline("none"),
        line: linePipeline
      },
      { bgl0, bgl1, bgl2 },
      whiteTex,
      sampler
    );
  }

  makeBuf(size, usage) {
    const aligned = Math.max(256, Math.ceil(size / 256) * 256);
    return this.device.createBuffer({ size: aligned, usage });
  }

  rebuildBg0() {
    this.bg0 = this.device.createBindGroup({
      layout: this.layouts.bgl0,
      entries: [
        { binding: 0, resource: { buffer: this.cameraBuf } },
        { binding: 1, resource: { buffer: this.lightsBuf } },
        { binding: 2, resource: { buffer: this.skyBuf } }
      ]
    });
  }

  rebuildBg2() {
    this.bg2 = this.device.createBindGroup({
      layout: this.layouts.bgl2,
      entries: [
        { binding: 0, resource: { buffer: this.drawsBuf, offset: 0, size: UNIFORM_STRIDE } },
        { binding: 1, resource: { buffer: this.bonesBuf } }
      ]
    });
  }

  ensureTargets(w, h) {
    if (this.targetW === w && this.targetH === h && this.msaaTex && this.depthTex) return;
    if (this.msaaTex) this.msaaTex.destroy();
    if (this.depthTex) this.depthTex.destroy();
    this.targetW = w;
    this.targetH = h;
    this.msaaTex = this.device.createTexture({
      size: [w, h, 1],
      sampleCount: this.sampleCount,
      format: this.format,
      usage: GPUTextureUsage.RENDER_ATTACHMENT
    });
    this.msaaView = this.msaaTex.createView();
    this.depthTex = this.device.createTexture({
      size: [w, h, 1],
      sampleCount: this.sampleCount,
      format: "depth24plus",
      usage: GPUTextureUsage.RENDER_ATTACHMENT
    });
    this.depthView = this.depthTex.createView();
  }

  getMaterialBindGroup(texKey) {
    let bg = this.texBindGroups.get(texKey);
    if (bg) return bg;
    const texEntry = texKey >= 0 && texKey < this.textures.length ? this.textures[texKey] : null;
    const view = texEntry ? texEntry.view : this.whiteView;
    bg = this.device.createBindGroup({
      layout: this.layouts.bgl1,
      entries: [
        { binding: 0, resource: { buffer: this.materialBuf, offset: 0, size: UNIFORM_STRIDE } },
        { binding: 1, resource: view },
        { binding: 2, resource: this.sampler }
      ]
    });
    this.texBindGroups.set(texKey, bg);
    return bg;
  }

  syncStaticAssets(wasm, epoch) {
    const ex = wasm.ex;
    const resetEpoch = typeof ex.nexus_reset_epoch === "function" ? ex.nexus_reset_epoch() : 0;
    const didReset = this.syncedResetEpoch !== -1 && resetEpoch !== this.syncedResetEpoch;
    if (epoch === this.syncedEpoch && !didReset) return;

    // Handle world reset (indices may be reordered even when counts stay identical)
    const meshCount = ex.nexus_mesh_count();
    if (didReset || meshCount < this.meshes.length) {
      for (const m of this.meshes) {
        if (m) {
          m.vb.destroy();
          m.ib.destroy();
        }
      }
      this.meshes.length = 0;
    }

    for (let i = this.meshes.length; i < meshCount; i++) {
      const vbData = wasm.viewU8(ex.nexus_mesh_vb_ptr(i), ex.nexus_mesh_vb_len(i));
      const ibData = wasm.viewU8(ex.nexus_mesh_ib_ptr(i), ex.nexus_mesh_ib_len(i));
      const indexCount = ex.nexus_mesh_index_count(i);
      if (vbData.byteLength === 0 || ibData.byteLength === 0 || indexCount === 0) {
        this.meshes.push(null);
        continue;
      }
      const vbSize = Math.ceil(vbData.byteLength / 4) * 4;
      const ibSize = Math.ceil(ibData.byteLength / 4) * 4;
      const vb = this.device.createBuffer({
        size: vbSize,
        usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST
      });
      const ib = this.device.createBuffer({
        size: ibSize,
        usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST
      });
      this.device.queue.writeBuffer(vb, 0, vbData);
      this.device.queue.writeBuffer(ib, 0, ibData);
      this.meshes.push({ vb, ib, indexCount });
    }

    const texCount = ex.nexus_texture_count();
    if (didReset || texCount < this.textures.length) {
      for (const t of this.textures) {
        if (t) t.tex.destroy();
      }
      this.textures.length = 0;
      this.texBindGroups.clear();
    }

    for (let i = this.textures.length; i < texCount; i++) {
      const tw = ex.nexus_texture_width(i);
      const th = ex.nexus_texture_height(i);
      const pixels = wasm.viewU8(ex.nexus_texture_ptr(i), ex.nexus_texture_len(i));
      if (tw <= 0 || th <= 0 || pixels.byteLength < tw * th * 4) {
        this.textures.push(null);
        continue;
      }
      const tex = this.device.createTexture({
        size: [tw, th, 1],
        format: "rgba8unorm",
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST
      });
      this.device.queue.writeTexture(
        { texture: tex },
        pixels,
        { bytesPerRow: tw * 4, rowsPerImage: th },
        [tw, th, 1]
      );
      this.textures.push({ tex, view: tex.createView() });
    }

    const matsBytes = wasm.viewU8(ex.nexus_materials_ptr(), ex.nexus_materials_len());
    const needed = Math.max(UNIFORM_STRIDE, Math.ceil(matsBytes.byteLength / UNIFORM_STRIDE) * UNIFORM_STRIDE);
    if (!this.materialBuf || needed > this.materialBufCap) {
      if (this.materialBuf) this.materialBuf.destroy();
      this.materialBufCap = Math.max(needed, this.materialBufCap * 2);
      this.materialBuf = this.device.createBuffer({
        size: this.materialBufCap,
        usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST
      });
      this.texBindGroups.clear();
    }
    if (matsBytes.byteLength > 0) {
      this.device.queue.writeBuffer(this.materialBuf, 0, matsBytes);
    }

    this.syncedEpoch = epoch;
    this.syncedResetEpoch = resetEpoch;
  }

  render(wasm, epoch) {
    const w = this.canvas.width;
    const h = this.canvas.height;
    if (w < 2 || h < 2) return;
    this.ensureTargets(w, h);
    this.syncStaticAssets(wasm, epoch);

    const ex = wasm.ex;
    const camBytes = wasm.viewU8(ex.nexus_camera_ptr(), ex.nexus_camera_len());
    const skyBytes = wasm.viewU8(ex.nexus_sky_ptr(), ex.nexus_sky_len());
    const lightsBytes = wasm.viewU8(ex.nexus_lights_ptr(), ex.nexus_lights_len());
    const bonesBytes = wasm.viewU8(ex.nexus_bones_ptr(), ex.nexus_bones_len());
    const drawsBytes = wasm.viewU8(ex.nexus_draws_ptr(), ex.nexus_draws_len());
    const linesBytes = wasm.viewU8(ex.nexus_lines_ptr(), ex.nexus_lines_len());
    const lineVerts = ex.nexus_line_vertex_count();
    const packetCount = ex.nexus_packet_count();
    const packets = wasm.viewU32(ex.nexus_packets_ptr(), packetCount * PACKET_WORDS);

    if (camBytes.byteLength > 0) this.device.queue.writeBuffer(this.cameraBuf, 0, camBytes);
    if (skyBytes.byteLength > 0) this.device.queue.writeBuffer(this.skyBuf, 0, skyBytes);

    let needBg0 = false;
    if (lightsBytes.byteLength > this.lightsCap) {
      this.lightsBuf.destroy();
      this.lightsCap = Math.max(lightsBytes.byteLength, this.lightsCap * 2);
      this.lightsBuf = this.makeBuf(this.lightsCap, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
      needBg0 = true;
    }
    if (lightsBytes.byteLength > 0) this.device.queue.writeBuffer(this.lightsBuf, 0, lightsBytes);
    if (needBg0) this.rebuildBg0();

    let needBg2 = false;
    if (bonesBytes.byteLength > this.bonesCap) {
      this.bonesBuf.destroy();
      this.bonesCap = Math.max(bonesBytes.byteLength, this.bonesCap * 2);
      this.bonesBuf = this.makeBuf(this.bonesCap, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
      needBg2 = true;
    }
    if (drawsBytes.byteLength > this.drawsCap) {
      this.drawsBuf.destroy();
      this.drawsCap = Math.max(drawsBytes.byteLength, this.drawsCap * 2);
      this.drawsBuf = this.makeBuf(this.drawsCap, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
      needBg2 = true;
    }
    if (bonesBytes.byteLength > 0) this.device.queue.writeBuffer(this.bonesBuf, 0, bonesBytes);
    if (drawsBytes.byteLength > 0) this.device.queue.writeBuffer(this.drawsBuf, 0, drawsBytes);
    if (needBg2) this.rebuildBg2();

    if (lineVerts > 0 && linesBytes.byteLength > 0) {
      if (linesBytes.byteLength > this.linesCap) {
        this.linesBuf.destroy();
        this.linesCap = Math.max(linesBytes.byteLength, this.linesCap * 2);
        this.linesBuf = this.makeBuf(this.linesCap, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST);
      }
      this.device.queue.writeBuffer(this.linesBuf, 0, linesBytes);
    }

    const encoder = this.device.createCommandEncoder();
    const pass = encoder.beginRenderPass({
      colorAttachments: [
        {
          view: this.msaaView,
          resolveTarget: this.ctx.getCurrentTexture().createView(),
          clearValue: { r: 0.12, g: 0.24, b: 0.48, a: 1.0 },
          loadOp: "clear",
          storeOp: "discard"
        }
      ],
      depthStencilAttachment: {
        view: this.depthView,
        depthClearValue: 1.0,
        depthLoadOp: "clear",
        depthStoreOp: "discard"
      }
    });

    // 1. Sky dome fullscreen triangle
    pass.setPipeline(this.pipelines.sky);
    pass.setBindGroup(0, this.bg0);
    pass.draw(3, 1, 0, 0);

    // 2. Meshes (skinned MToon + PBR-lite)
    let curPipe = null;
    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const matOff = packets[base + 4];
      const hasTex = packets[base + 7];
      const texId = packets[base + 8];
      const doubleSided = packets[base + 9];

      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;

      const pipe = doubleSided ? this.pipelines.meshNoCull : this.pipelines.meshCull;
      if (pipe !== curPipe) {
        pass.setPipeline(pipe);
        pass.setBindGroup(0, this.bg0);
        curPipe = pipe;
      }

      const bg1 = this.getMaterialBindGroup(hasTex ? texId : -1);
      pass.setBindGroup(1, bg1, [matOff]);
      pass.setBindGroup(2, this.bg2, [drawOff]);
      pass.setVertexBuffer(0, mesh.vb);
      pass.setIndexBuffer(mesh.ib, "uint32");
      pass.drawIndexed(idxCount, 1, 0, 0, 0);
    }

    // 3. Optional debug lines (`V`)
    if (lineVerts > 0) {
      pass.setPipeline(this.pipelines.line);
      pass.setBindGroup(0, this.bg0);
      pass.setVertexBuffer(0, this.linesBuf);
      pass.draw(lineVerts, 1, 0, 0);
    }

    pass.end();
    this.device.queue.submit([encoder.finish()]);
  }
}

// =========================================================================
// Automatic Fallback #1: Real WebGL2 (`GLSL ES 3.00`, Skinned MToon + PBR)
// =========================================================================

const GL2_MESH_VS = `#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform CameraUniforms {
  mat4 view_proj;
  mat4 view;
  vec4 eye;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 ambient;
  vec4 ground;
  uvec4 counts;
} u_cam;

layout(std140) uniform DrawUniforms {
  mat4 model;
  mat4 normal_mat;
  uvec4 skin;
} u_draw;

uniform sampler2D u_bones;

layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;
layout(location = 4) in uvec4 a_joints;
layout(location = 5) in vec4 a_weights;

out vec3 v_world_pos;
out vec3 v_world_normal;
out vec2 v_uv;
out vec4 v_color;

mat4 fetchBone(uint joint) {
  uint j = min(joint, u_draw.skin.y - 1u);
  int row = int(u_draw.skin.x + j);
  return mat4(
    texelFetch(u_bones, ivec2(0, row), 0),
    texelFetch(u_bones, ivec2(1, row), 0),
    texelFetch(u_bones, ivec2(2, row), 0),
    texelFetch(u_bones, ivec2(3, row), 0)
  );
}

mat4 skinMatrix(uvec4 joints, vec4 weights) {
  uint count = u_draw.skin.y;
  if (count == 0u) return mat4(1.0);
  vec4 valid = vec4(
    joints.x < count ? 1.0 : 0.0,
    joints.y < count ? 1.0 : 0.0,
    joints.z < count ? 1.0 : 0.0,
    joints.w < count ? 1.0 : 0.0
  );
  vec4 w = max(weights, vec4(0.0)) * valid;
  float total = w.x + w.y + w.z + w.w;
  if (total < 0.000001) return mat4(1.0);
  vec4 nw = w / total;
  return fetchBone(joints.x) * nw.x
       + fetchBone(joints.y) * nw.y
       + fetchBone(joints.z) * nw.z
       + fetchBone(joints.w) * nw.w;
}

void main() {
  mat4 sm = skinMatrix(a_joints, a_weights);
  vec4 local_pos = sm * vec4(a_pos, 1.0);
  vec3 local_nrm = (sm * vec4(a_normal, 0.0)).xyz;
  vec4 world = u_draw.model * vec4(local_pos.xyz, 1.0);
  vec4 clip = u_cam.view_proj * world;
  // Convert [0, 1] ZO depth clip space to WebGL [-1, 1] clip space
  clip.z = clip.z * 2.0 - clip.w;
  gl_Position = clip;
  v_world_pos = world.xyz;
  vec3 wn = (u_draw.normal_mat * vec4(local_nrm, 0.0)).xyz;
  v_world_normal = length(wn) > 0.00001 ? normalize(wn) : vec3(0.0, 1.0, 0.0);
  v_uv = a_uv;
  v_color = a_color;
}
`;

const GL2_MESH_FS = `#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform CameraUniforms {
  mat4 view_proj;
  mat4 view;
  vec4 eye;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 ambient;
  vec4 ground;
  uvec4 counts;
} u_cam;

layout(std140) uniform MaterialUniforms {
  vec4 base_color;
  vec4 shade_color;
  vec4 rim_color;
  vec4 params;
  uvec4 flags;
} u_mat;

struct PointLightGpu {
  vec4 position_range;
  vec4 color_intensity;
};

layout(std140) uniform PointLights {
  PointLightGpu lights[8];
} u_lights;

uniform sampler2D u_base_tex;

in vec3 v_world_pos;
in vec3 v_world_normal;
in vec2 v_uv;
in vec4 v_color;

out vec4 frag_color;

float toonStep(float x) {
  float f = u_mat.params.z;
  return smoothstep(-f, f, x);
}

void main() {
  vec4 texel = texture(u_base_tex, v_uv);
  vec4 tex = (u_mat.flags.x != 0u) ? texel : vec4(1.0);
  vec4 surface = tex * v_color;
  vec4 base = u_mat.base_color * surface;
  if (u_mat.flags.w != 0u) {
    frag_color = vec4(base.rgb, 1.0);
    return;
  }
  vec4 shade = u_mat.shade_color * surface;
  vec3 n = normalize(v_world_normal);
  if (!gl_FrontFacing) n = -n;
  vec3 l = normalize(u_cam.sun_dir.xyz);
  vec3 view_dir = normalize(u_cam.eye.xyz - v_world_pos);
  float ndl = dot(n, l);
  vec3 sun_rgb = u_cam.sun_color.rgb * u_cam.sun_dir.w;
  vec3 color = vec3(0.0);
  if (u_mat.flags.z != 0u) {
    float lit_t = toonStep(ndl + u_mat.params.y);
    color = mix(shade.rgb, base.rgb, lit_t) * sun_rgb + base.rgb * u_cam.ambient.rgb * u_cam.ambient.w;
  } else {
    float ndl_c = clamp(ndl, 0.0, 1.0);
    vec3 h = normalize(l + view_dir);
    float spec = (ndl > 0.0) ? pow(clamp(dot(n, h), 0.0, 1.0), 48.0) * 0.25 : 0.0;
    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);
    color = base.rgb * sun_rgb * ndl_c + sun_rgb * spec + base.rgb * hemi * u_cam.ambient.w;
  }
  uint light_count = min(u_cam.counts.x, 8u);
  for (uint i = 0u; i < light_count; i++) {
    PointLightGpu pl = u_lights.lights[i];
    vec3 d = pl.position_range.xyz - v_world_pos;
    float dist = length(d);
    float rng = pl.position_range.w;
    if (dist < rng && dist > 0.00001) {
      float falloff = 1.0 - dist / rng;
      float att = falloff * falloff * pl.color_intensity.w;
      float pndl = dot(n, d / dist);
      float term = (u_mat.flags.z != 0u) ? toonStep(pndl) : clamp(pndl, 0.0, 1.0);
      color += base.rgb * pl.color_intensity.rgb * (att * term);
    }
  }
  if (u_mat.params.x > 0.0) {
    float rim = pow(1.0 - clamp(dot(n, view_dir), 0.0, 1.0), u_mat.params.x) * u_mat.rim_color.a;
    color += u_mat.rim_color.rgb * rim;
  }
  frag_color = vec4(clamp(color, 0.0, 1.0), 1.0);
}
`;

const GL2_SKY_VS = `#version 300 es
precision highp float;
out vec2 v_ndc;
void main() {
  float x = float((gl_VertexID << 1) & 2) * 2.0 - 1.0;
  float y = float(gl_VertexID & 2) * 2.0 - 1.0;
  gl_Position = vec4(x, y, 1.0, 1.0);
  v_ndc = vec2(x, y);
}
`;

const GL2_SKY_FS = `#version 300 es
precision highp float;
layout(std140) uniform SkyUniforms {
  mat4 inv_view_proj;
  vec4 zenith;
  vec4 horizon;
  vec4 ground;
} u_sky;
in vec2 v_ndc;
out vec4 frag_color;
void main() {
  vec4 near_h = u_sky.inv_view_proj * vec4(0.0, v_ndc.y, 0.0, 1.0);
  vec4 far_h = u_sky.inv_view_proj * vec4(0.0, v_ndc.y, 1.0, 1.0);
  vec3 dir = normalize(far_h.xyz / far_h.w - near_h.xyz / near_h.w);
  float e = clamp(dir.y, -1.0, 1.0);
  vec3 c;
  if (e >= 0.0) {
    float t = 1.0 - (1.0 - e) * (1.0 - e);
    c = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, t);
  } else {
    c = mix(u_sky.horizon.rgb, u_sky.ground.rgb, clamp(-e * 4.0, 0.0, 1.0));
  }
  frag_color = vec4(c, 1.0);
}
`;

const GL2_LINE_VS = `#version 300 es
precision highp float;
layout(std140) uniform CameraUniforms {
  mat4 view_proj;
  mat4 view;
  vec4 eye;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 ambient;
  vec4 ground;
  uvec4 counts;
} u_cam;
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec4 a_color;
out vec4 v_color;
void main() {
  vec4 clip = u_cam.view_proj * vec4(a_pos, 1.0);
  clip.z = clip.z * 2.0 - clip.w;
  gl_Position = clip;
  v_color = a_color;
}
`;

const GL2_LINE_FS = `#version 300 es
precision highp float;
in vec4 v_color;
out vec4 frag_color;
void main() {
  frag_color = v_color;
}
`;

function compileGlProgram(gl, vsSrc, fsSrc) {
  const compile = (type, src) => {
    const sh = gl.createShader(type);
    gl.shaderSource(sh, src);
    gl.compileShader(sh);
    if (!gl.getShaderParameter(sh, gl.COMPILE_STATUS)) {
      const log = gl.getShaderInfoLog(sh);
      gl.deleteShader(sh);
      throw new Error(`GLSL error: ${log}`);
    }
    return sh;
  };
  const vs = compile(gl.VERTEX_SHADER, vsSrc);
  const fs = compile(gl.FRAGMENT_SHADER, fsSrc);
  const prog = gl.createProgram();
  gl.attachShader(prog, vs);
  gl.attachShader(prog, fs);
  gl.linkProgram(prog);
  gl.deleteShader(vs);
  gl.deleteShader(fs);
  if (!gl.getProgramParameter(prog, gl.LINK_STATUS)) {
    const log = gl.getProgramInfoLog(prog);
    gl.deleteProgram(prog);
    throw new Error(`GLSL link error: ${log}`);
  }
  return prog;
}

class WebGl2Renderer {
  constructor(canvas, gl) {
    this.kind = "WebGL2";
    this.canvas = canvas;
    this.gl = gl;

    this.meshProg = compileGlProgram(gl, GL2_MESH_VS, GL2_MESH_FS);
    this.skyProg = compileGlProgram(gl, GL2_SKY_VS, GL2_SKY_FS);
    this.lineProg = compileGlProgram(gl, GL2_LINE_VS, GL2_LINE_FS);

    // Uniform block bindings: 0 = Camera, 1 = Material, 2 = Draw, 3 = Sky, 4 = PointLights
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "CameraUniforms"), 0);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "MaterialUniforms"), 1);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "DrawUniforms"), 2);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "PointLights"), 4);
    gl.uniformBlockBinding(this.skyProg, gl.getUniformBlockIndex(this.skyProg, "SkyUniforms"), 3);
    gl.uniformBlockBinding(this.lineProg, gl.getUniformBlockIndex(this.lineProg, "CameraUniforms"), 0);

    gl.useProgram(this.meshProg);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_base_tex"), 0);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_bones"), 1);

    // Pre-sized dynamic UBOs (updated in place via `bufferSubData`, grown only if needed)
    this.camUbo = gl.createBuffer();
    this.camUboCap = 256;
    gl.bindBuffer(gl.UNIFORM_BUFFER, this.camUbo);
    gl.bufferData(gl.UNIFORM_BUFFER, this.camUboCap, gl.DYNAMIC_DRAW);

    this.skyUbo = gl.createBuffer();
    this.skyUboCap = 128;
    gl.bindBuffer(gl.UNIFORM_BUFFER, this.skyUbo);
    gl.bufferData(gl.UNIFORM_BUFFER, this.skyUboCap, gl.DYNAMIC_DRAW);

    this.lightsUbo = gl.createBuffer();
    gl.bindBuffer(gl.UNIFORM_BUFFER, this.lightsUbo);
    gl.bufferData(gl.UNIFORM_BUFFER, 256, gl.DYNAMIC_DRAW);

    this.matUbo = gl.createBuffer();

    this.drawUbo = gl.createBuffer();
    this.drawUboCap = 32768;
    gl.bindBuffer(gl.UNIFORM_BUFFER, this.drawUbo);
    gl.bufferData(gl.UNIFORM_BUFFER, this.drawUboCap, gl.DYNAMIC_DRAW);

    // Bone palette RGBA32F texture (4 x boneTexCap, updated in place via `texSubImage2D`)
    this.boneTex = gl.createTexture();
    this.boneTexCap = 0;
    gl.bindTexture(gl.TEXTURE_2D, this.boneTex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);

    // 1x1 white fallback texture
    this.whiteTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.whiteTex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([255, 255, 255, 255]));
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);

    // Sky empty VAO & debug lines VAO/VBO
    this.skyVao = gl.createVertexArray();
    this.lineVao = gl.createVertexArray();
    this.lineVbo = gl.createBuffer();
    this.lineVboCap = 4096;
    gl.bindVertexArray(this.lineVao);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.lineVbo);
    gl.bufferData(gl.ARRAY_BUFFER, this.lineVboCap, gl.DYNAMIC_DRAW);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 28, 0);
    gl.enableVertexAttribArray(1);
    gl.vertexAttribPointer(1, 4, gl.FLOAT, false, 28, 12);
    gl.bindVertexArray(null);

    this.syncedEpoch = -1;
    this.syncedResetEpoch = -1;
    this.meshes = [];
    this.textures = [];
  }

  static create(canvas) {
    const gl = canvas.getContext("webgl2", {
      antialias: true,
      alpha: false,
      depth: true,
      powerPreference: "high-performance"
    });
    if (!gl) return null;
    return new WebGl2Renderer(canvas, gl);
  }

  syncStaticAssets(wasm, epoch) {
    const gl = this.gl;
    const ex = wasm.ex;
    const resetEpoch = typeof ex.nexus_reset_epoch === "function" ? ex.nexus_reset_epoch() : 0;
    const didReset = this.syncedResetEpoch !== -1 && resetEpoch !== this.syncedResetEpoch;
    if (epoch === this.syncedEpoch && !didReset) return;

    const meshCount = ex.nexus_mesh_count();
    if (didReset || meshCount < this.meshes.length) {
      for (const m of this.meshes) {
        if (m) {
          gl.deleteVertexArray(m.vao);
          gl.deleteBuffer(m.vb);
          gl.deleteBuffer(m.ib);
        }
      }
      this.meshes.length = 0;
    }

    for (let i = this.meshes.length; i < meshCount; i++) {
      const vbData = wasm.viewU8(ex.nexus_mesh_vb_ptr(i), ex.nexus_mesh_vb_len(i));
      const ibData = wasm.viewU8(ex.nexus_mesh_ib_ptr(i), ex.nexus_mesh_ib_len(i));
      const indexCount = ex.nexus_mesh_index_count(i);
      if (vbData.byteLength === 0 || ibData.byteLength === 0 || indexCount === 0) {
        this.meshes.push(null);
        continue;
      }
      const vao = gl.createVertexArray();
      const vb = gl.createBuffer();
      const ib = gl.createBuffer();
      gl.bindVertexArray(vao);
      gl.bindBuffer(gl.ARRAY_BUFFER, vb);
      gl.bufferData(gl.ARRAY_BUFFER, vbData, gl.STATIC_DRAW);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib);
      gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, ibData, gl.STATIC_DRAW);

      gl.enableVertexAttribArray(0);
      gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 72, 0);
      gl.enableVertexAttribArray(1);
      gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 72, 12);
      gl.enableVertexAttribArray(2);
      gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 72, 24);
      gl.enableVertexAttribArray(3);
      gl.vertexAttribPointer(3, 4, gl.FLOAT, false, 72, 32);
      gl.enableVertexAttribArray(4);
      gl.vertexAttribIPointer(4, 4, gl.UNSIGNED_SHORT, 72, 48);
      gl.enableVertexAttribArray(5);
      gl.vertexAttribPointer(5, 4, gl.FLOAT, false, 72, 56);

      gl.bindVertexArray(null);
      this.meshes.push({ vao, vb, ib, indexCount });
    }

    const texCount = ex.nexus_texture_count();
    if (didReset || texCount < this.textures.length) {
      for (const t of this.textures) {
        if (t) gl.deleteTexture(t);
      }
      this.textures.length = 0;
    }

    for (let i = this.textures.length; i < texCount; i++) {
      const tw = ex.nexus_texture_width(i);
      const th = ex.nexus_texture_height(i);
      const pixels = wasm.viewU8(ex.nexus_texture_ptr(i), ex.nexus_texture_len(i));
      if (tw <= 0 || th <= 0 || pixels.byteLength < tw * th * 4) {
        this.textures.push(null);
        continue;
      }
      const tex = gl.createTexture();
      gl.bindTexture(gl.TEXTURE_2D, tex);
      gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, tw, th, 0, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.REPEAT);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.generateMipmap(gl.TEXTURE_2D);
      this.textures.push(tex);
    }

    const matsBytes = wasm.viewU8(ex.nexus_materials_ptr(), ex.nexus_materials_len());
    if (matsBytes.byteLength > 0) {
      gl.bindBuffer(gl.UNIFORM_BUFFER, this.matUbo);
      gl.bufferData(gl.UNIFORM_BUFFER, matsBytes, gl.STATIC_DRAW);
    }

    this.syncedEpoch = epoch;
    this.syncedResetEpoch = resetEpoch;
  }

  uploadDynamicBuf(target, buf, bytes, capProp) {
    const gl = this.gl;
    gl.bindBuffer(target, buf);
    if (bytes.byteLength === 0) return;
    if (bytes.byteLength > this[capProp]) {
      const nextCap = Math.max(bytes.byteLength, this[capProp] * 2);
      gl.bufferData(target, nextCap, gl.DYNAMIC_DRAW);
      this[capProp] = nextCap;
    }
    gl.bufferSubData(target, 0, bytes);
  }

  render(wasm, epoch) {
    const gl = this.gl;
    const w = this.canvas.width;
    const h = this.canvas.height;
    if (w < 2 || h < 2) return;
    this.syncStaticAssets(wasm, epoch);

    const ex = wasm.ex;
    const camBytes = wasm.viewU8(ex.nexus_camera_ptr(), ex.nexus_camera_len());
    const skyBytes = wasm.viewU8(ex.nexus_sky_ptr(), ex.nexus_sky_len());
    const lightsBytes = wasm.viewU8(ex.nexus_lights_ptr(), ex.nexus_lights_len());
    const bonesPtr = ex.nexus_bones_ptr();
    const bonesLen = ex.nexus_bones_len();
    const drawsBytes = wasm.viewU8(ex.nexus_draws_ptr(), ex.nexus_draws_len());
    const linesBytes = wasm.viewU8(ex.nexus_lines_ptr(), ex.nexus_lines_len());
    const lineVerts = ex.nexus_line_vertex_count();
    const packetCount = ex.nexus_packet_count();
    const packets = wasm.viewU32(ex.nexus_packets_ptr(), packetCount * PACKET_WORDS);

    // Upload per-frame UBOs in place (zero per-frame GPU reallocation)
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.camUbo, camBytes, "camUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 0, this.camUbo);

    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.skyUbo, skyBytes, "skyUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 3, this.skyUbo);

    if (lightsBytes.byteLength > 0) {
      const clampedLen = Math.min(256, lightsBytes.byteLength);
      gl.bindBuffer(gl.UNIFORM_BUFFER, this.lightsUbo);
      gl.bufferSubData(gl.UNIFORM_BUFFER, 0, lightsBytes.subarray(0, clampedLen));
    }
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 4, this.lightsUbo);

    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.drawUbo, drawsBytes, "drawUboCap");

    // Upload bone palette RGBA32F texture (4 x boneCount) in place via `texSubImage2D`
    const boneCount = bonesLen >>> 6;
    if (bonesPtr && boneCount > 0) {
      const boneFloats = new Float32Array(wasm.memory.buffer, bonesPtr >>> 0, boneCount * 16);
      gl.activeTexture(gl.TEXTURE1);
      gl.bindTexture(gl.TEXTURE_2D, this.boneTex);
      if (boneCount > this.boneTexCap) {
        const nextRows = Math.max(boneCount, this.boneTexCap * 2, 64);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA32F, 4, nextRows, 0, gl.RGBA, gl.FLOAT, null);
        this.boneTexCap = nextRows;
      }
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 4, boneCount, gl.RGBA, gl.FLOAT, boneFloats);
    }

    gl.viewport(0, 0, w, h);
    gl.clearColor(0.12, 0.24, 0.48, 1.0);
    gl.clearDepth(1.0);
    gl.depthMask(true);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

    // 1. Sky dome
    gl.disable(gl.CULL_FACE);
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.depthMask(false);
    gl.useProgram(this.skyProg);
    gl.bindVertexArray(this.skyVao);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // 2. Meshes
    gl.depthMask(true);
    gl.depthFunc(gl.LESS);
    gl.frontFace(gl.CCW);
    gl.cullFace(gl.BACK);
    gl.useProgram(this.meshProg);
    gl.activeTexture(gl.TEXTURE0);

    let lastTex = null;
    let lastCull = -1;
    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const matOff = packets[base + 4];
      const hasTex = packets[base + 7];
      const texId = packets[base + 8];
      const doubleSided = packets[base + 9];

      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;

      const wantCull = doubleSided ? 0 : 1;
      if (wantCull !== lastCull) {
        if (wantCull) gl.enable(gl.CULL_FACE);
        else gl.disable(gl.CULL_FACE);
        lastCull = wantCull;
      }

      const texObj = hasTex && texId < this.textures.length && this.textures[texId] ? this.textures[texId] : this.whiteTex;
      if (texObj !== lastTex) {
        gl.bindTexture(gl.TEXTURE_2D, texObj);
        lastTex = texObj;
      }

      gl.bindBufferRange(gl.UNIFORM_BUFFER, 1, this.matUbo, matOff, UNIFORM_STRIDE);
      gl.bindBufferRange(gl.UNIFORM_BUFFER, 2, this.drawUbo, drawOff, UNIFORM_STRIDE);
      gl.bindVertexArray(mesh.vao);
      gl.drawElements(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0);
    }

    // 3. Debug lines (`V`)
    if (lineVerts > 0 && linesBytes.byteLength > 0) {
      gl.disable(gl.CULL_FACE);
      gl.depthMask(false);
      gl.depthFunc(gl.LEQUAL);
      gl.useProgram(this.lineProg);
      gl.bindVertexArray(this.lineVao);
      this.uploadDynamicBuf(gl.ARRAY_BUFFER, this.lineVbo, linesBytes, "lineVboCap");
      gl.drawArrays(gl.LINES, 0, lineVerts);
      gl.depthMask(true);
    }

    gl.bindVertexArray(null);
  }
}

// =========================================================================
// Fallback #2: Software Rasterizer (Canvas 2D) — ONLY if no GPU available
// =========================================================================

class SoftwareCanvasRenderer {
  constructor(canvas) {
    this.kind = "SW";
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d");
  }

  render(wasm, _epoch) {
    const rgba = wasm.renderSoftwareRgba();
    const w = this.canvas.width;
    const h = this.canvas.height;
    if (rgba.byteLength === w * h * 4) {
      const clamped = new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength);
      this.ctx.putImageData(new ImageData(clamped, w, h), 0, 0);
    }
  }
}

// =========================================================================
// Full-Viewport Browser App Bootstrap
// =========================================================================

async function fetchPresetBytes(key) {
  const meta = CC0_PRESETS[key];
  if (!meta) return null;
  for (const url of [meta.localUrl, meta.fallbackUrl]) {
    try {
      const resp = await fetch(url);
      if (resp.ok) {
        const ab = await resp.arrayBuffer();
        if (ab.byteLength > 100) return new Uint8Array(ab);
      }
    } catch (_err) {
      // Try next mirror
    }
  }
  return null;
}

async function bootBrowserApp() {
  if (typeof document === "undefined") return;

  const canvas = document.getElementById("nexus-canvas");
  const hudFps = document.getElementById("hud-fps");
  const hudBackend = document.getElementById("hud-backend");
  const hudCell = document.getElementById("hud-cell");
  const hudCam = document.getElementById("hud-cam");
  const hudAvatarLabel = document.getElementById("hud-avatar-label");
  const statusDot = document.getElementById("status-dot");
  const btnMenu = document.getElementById("btn-menu");
  const menuDrawer = document.getElementById("menu-drawer");
  const presetSelect = document.getElementById("vrm-preset");
  const btnUploadVrm = document.getElementById("btn-upload-vrm");
  const fileInput = document.getElementById("vrm-file-input");
  const btnProp = document.getElementById("btn-prop");
  const btnBot = document.getElementById("btn-bot");
  const btnDebug = document.getElementById("btn-debug");
  const btnReset = document.getElementById("btn-reset");
  const relayUrlInput = document.getElementById("relay-url");
  const btnRelay = document.getElementById("btn-relay");
  const relayStatus = document.getElementById("relay-status");
  const drawerTris = document.getElementById("drawer-tris");
  const statBodies = document.getElementById("stat-bodies");
  const statPeers = document.getElementById("stat-peers");
  const statT1 = document.getElementById("stat-t1");
  const statStep = document.getElementById("stat-step");
  const toastEl = document.getElementById("toast");
  const dropOverlay = document.getElementById("drop-overlay");

  let toastTimer = null;
  function showToast(msg) {
    toastEl.textContent = msg;
    toastEl.classList.add("show");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toastEl.classList.remove("show"), 2200);
  }

  function setMenuOpen(open) {
    menuDrawer.hidden = !open;
    btnMenu.setAttribute("aria-expanded", open ? "true" : "false");
  }
  btnMenu.addEventListener("click", (e) => {
    e.stopPropagation();
    setMenuOpen(menuDrawer.hidden);
  });

  // 1. Fetch & instantiate persistent WASM module ONCE
  let wasm;
  try {
    const resp = await fetch("./nexus_web.wasm");
    if (!resp.ok) throw new Error(`HTTP ${resp.status} loading ./nexus_web.wasm`);
    const bytes = await resp.arrayBuffer();
    wasm = await NexusWasmHost.instantiate(bytes, {
      onPrint: (s) => console.log("[nexus-web]", s.trim()),
      onError: (s) => console.error("[nexus-web]", s.trim())
    });
  } catch (err) {
    statusDot.className = "menu-avatar-dot err";
    hudAvatarLabel.textContent = "WASM Error";
    showToast(`Failed to load WASM: ${err.message}`);
    return;
  }

  // Compute initial HiDPI viewport size (DPR capped at 2)
  function computeViewportSize(isSoftware) {
    const rect = canvas.getBoundingClientRect();
    const dpr = isSoftware ? 1 : Math.min(window.devicePixelRatio || 1, 2);
    let w = Math.max(64, Math.round((rect.width || window.innerWidth) * dpr));
    let h = Math.max(48, Math.round((rect.height || window.innerHeight) * dpr));
    if (isSoftware) {
      const scale = Math.min(1, 480 / w, 300 / h);
      w = Math.max(64, Math.round(w * scale));
      h = Math.max(48, Math.round(h * scale));
    }
    return [w, h];
  }

  const [initW, initH] = computeViewportSize(false);
  canvas.width = initW;
  canvas.height = initH;
  let currentEpoch = wasm.init(initW, initH);

  // 2. Select best GPU renderer: WebGPU -> WebGL2 -> Software Canvas2D
  let renderer = null;
  try {
    renderer = await WebGpuRenderer.create(canvas, wasm);
  } catch (err) {
    console.warn("[nexus-web] WebGPU init failed, trying WebGL2:", err.message);
  }
  if (!renderer) {
    try {
      renderer = WebGl2Renderer.create(canvas);
    } catch (err) {
      console.warn("[nexus-web] WebGL2 init failed, falling back to SW:", err.message);
    }
  }
  if (!renderer) {
    const [swW, swH] = computeViewportSize(true);
    canvas.width = swW;
    canvas.height = swH;
    wasm.resize(swW, swH);
    renderer = new SoftwareCanvasRenderer(canvas);
  }

  hudBackend.textContent = renderer.kind;
  hudBackend.className =
    "hud-badge " + (renderer.kind === "WebGPU" ? "webgpu" : renderer.kind === "WebGL2" ? "webgl2" : "sw");
  statusDot.className = "menu-avatar-dot";

  // 3. Responsive full-viewport ResizeObserver
  const syncCanvasSize = () => {
    const [w, h] = computeViewportSize(renderer.kind === "SW");
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
      wasm.resize(w, h);
    }
  };
  if (typeof ResizeObserver !== "undefined") {
    new ResizeObserver(syncCanvasSize).observe(canvas);
  }
  window.addEventListener("resize", syncCanvasSize);

  // 4. Input & Camera Controls
  let heldKeys = 0;
  let pendingActions = 0;
  let accumDx = 0;
  let accumDy = 0;
  let accumScroll = 0;
  let dragging = false;
  let lastX = 0;
  let lastY = 0;
  let dragMoved = false;
  let relayWs = null;
  const presetCache = new Map();

  async function applyPreset(key) {
    if (key === "builtin") {
      const ep = wasm.loadLocalVrm(null);
      if (ep > 0) {
        currentEpoch = ep;
        statusDot.className = "menu-avatar-dot";
        showToast("Equipped Built-in Procedural VRM 1.0");
      } else {
        statusDot.className = "menu-avatar-dot err";
        showToast("Failed to equip Built-in VRM");
      }
      return;
    }
    hudAvatarLabel.textContent = "Loading…";
    statusDot.className = "menu-avatar-dot loading";
    let bytes = presetCache.get(key);
    if (!bytes) {
      bytes = await fetchPresetBytes(key);
      if (bytes) presetCache.set(key, bytes);
    }
    if (bytes) {
      const ep = wasm.loadLocalVrm(bytes);
      if (ep > 0) {
        currentEpoch = ep;
        statusDot.className = "menu-avatar-dot";
        showToast(`Loaded ${key.replace(/\.vrm$/i, "")}`);
      } else {
        statusDot.className = "menu-avatar-dot err";
        showToast(`Failed to parse ${key}`);
      }
    } else {
      statusDot.className = "menu-avatar-dot";
      showToast(`Using fallback VRM (${key} offline)`);
    }
  }

  async function handleVrmFile(file) {
    if (!file) return;
    hudAvatarLabel.textContent = "Parsing…";
    statusDot.className = "menu-avatar-dot loading";
    const ab = await file.arrayBuffer();
    const bytes = new Uint8Array(ab);
    const ep = wasm.loadLocalVrm(bytes);
    if (ep > 0) {
      currentEpoch = ep;
      statusDot.className = "menu-avatar-dot";
      showToast(`Equipped ${file.name}`);
    } else {
      statusDot.className = "menu-avatar-dot err";
      showToast(`Invalid VRM: ${file.name}`);
    }
  }

  const keyMap = {
    KeyW: KEY_W, ArrowUp: KEY_W,
    KeyS: KEY_S, ArrowDown: KEY_S,
    KeyA: KEY_A, ArrowLeft: KEY_A,
    KeyD: KEY_D, ArrowRight: KEY_D,
    Space: KEY_JUMP,
    ShiftLeft: KEY_SPRINT, ShiftRight: KEY_SPRINT,
    KeyC: KEY_CROUCH
  };

  window.addEventListener("keydown", (e) => {
    const tag = document.activeElement ? document.activeElement.tagName : "";
    if (tag === "INPUT" || tag === "SELECT" || tag === "TEXTAREA") return;
    const bit = keyMap[e.code];
    if (bit) {
      heldKeys |= bit;
      if (e.code === "Space" || e.code.startsWith("Arrow")) e.preventDefault();
    }
    if (!e.repeat) {
      if (e.code === "KeyP") pendingActions |= ACT_SPAWN_PROP;
      else if (e.code === "KeyV") pendingActions |= ACT_CYCLE_DEBUG;
      else if (e.code === "KeyB") pendingActions |= ACT_TOGGLE_BOT;
      else if (e.code === "KeyM") setMenuOpen(menuDrawer.hidden);
      else if (e.code === "BracketLeft" || e.code === "BracketRight") {
        const opts = Array.from(presetSelect.options).map((o) => o.value);
        const cur = opts.indexOf(presetSelect.value);
        const next = (cur + (e.code === "BracketRight" ? 1 : opts.length - 1)) % opts.length;
        presetSelect.value = opts[next];
        applyPreset(presetSelect.value);
      }
    }
  });

  window.addEventListener("keyup", (e) => {
    const bit = keyMap[e.code];
    if (bit) heldKeys &= ~bit;
  });

  window.addEventListener("blur", () => {
    heldKeys = 0;
    dragging = false;
  });

  canvas.addEventListener("mousedown", (e) => {
    if (!menuDrawer.hidden) setMenuOpen(false);
    canvas.focus();
    if (document.pointerLockElement === canvas) {
      if (e.button === 0) pendingActions |= ACT_THROW;
      return;
    }
    if (e.button === 0) {
      dragging = true;
      dragMoved = false;
      lastX = e.clientX;
      lastY = e.clientY;
    }
  });

  window.addEventListener("mouseup", (e) => {
    if (dragging && !dragMoved && e.target === canvas && document.pointerLockElement !== canvas) {
      if (canvas.requestPointerLock) {
        try {
          canvas.requestPointerLock();
        } catch (_err) {
          // Ignore browsers disallowing pointer lock
        }
      }
    }
    dragging = false;
  });

  window.addEventListener("mousemove", (e) => {
    if (document.pointerLockElement === canvas) {
      accumDx += e.movementX;
      accumDy += e.movementY;
    } else if (dragging) {
      const dx = e.clientX - lastX;
      const dy = e.clientY - lastY;
      if (Math.abs(dx) + Math.abs(dy) > 3) dragMoved = true;
      accumDx += dx * 1.25;
      accumDy += dy * 1.25;
      lastX = e.clientX;
      lastY = e.clientY;
    }
  });

  canvas.addEventListener(
    "wheel",
    (e) => {
      e.preventDefault();
      accumScroll += e.deltaY < 0 ? 1.0 : -1.0;
    },
    { passive: false }
  );

  document.addEventListener("pointerlockchange", () => {
    const locked = document.pointerLockElement === canvas;
    document.body.classList.toggle("pointer-locked", locked);
  });

  // Drawer actions
  presetSelect.addEventListener("change", () => applyPreset(presetSelect.value));
  btnUploadVrm.addEventListener("click", () => fileInput.click());
  fileInput.addEventListener("change", (e) => {
    if (e.target.files && e.target.files[0]) handleVrmFile(e.target.files[0]);
    fileInput.value = "";
  });
  btnProp.addEventListener("click", () => {
    pendingActions |= ACT_SPAWN_PROP;
  });
  btnBot.addEventListener("click", () => {
    pendingActions |= ACT_TOGGLE_BOT;
  });
  btnDebug.addEventListener("click", () => {
    pendingActions |= ACT_CYCLE_DEBUG;
  });
  btnReset.addEventListener("click", () => {
    pendingActions |= ACT_RESET;
    showToast("Plaza reset");
  });

  // Full-window drag-and-drop `.vrm`
  let dragDepth = 0;
  window.addEventListener("dragenter", (e) => {
    e.preventDefault();
    dragDepth++;
    dropOverlay.classList.add("active");
  });
  window.addEventListener("dragover", (e) => {
    e.preventDefault();
  });
  window.addEventListener("dragleave", (e) => {
    e.preventDefault();
    dragDepth = Math.max(0, dragDepth - 1);
    if (dragDepth === 0) dropOverlay.classList.remove("active");
  });
  window.addEventListener("drop", (e) => {
    e.preventDefault();
    dragDepth = 0;
    dropOverlay.classList.remove("active");
    const file = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
    if (file) handleVrmFile(file);
  });

  // Iroh Relay WebSocket
  btnRelay.addEventListener("click", () => {
    if (relayWs) {
      relayWs.close();
      relayWs = null;
      btnRelay.textContent = "Connect";
      relayStatus.textContent = "Local P2P";
      return;
    }
    const url = relayUrlInput.value.trim();
    if (!url) return;
    relayStatus.textContent = "Connecting…";
    try {
      const ws = new WebSocket(url);
      ws.binaryType = "arraybuffer";
      ws.onopen = () => {
        relayWs = ws;
        btnRelay.textContent = "Disconnect";
        relayStatus.textContent = "Connected";
        showToast("Connected to Iroh Relay");
      };
      ws.onmessage = (ev) => {
        if (ev.data instanceof ArrayBuffer) {
          wasm.pushRelayRx(new Uint8Array(ev.data));
        }
      };
      ws.onerror = () => {
        relayStatus.textContent = "Offline (Local P2P)";
      };
      ws.onclose = () => {
        relayWs = null;
        btnRelay.textContent = "Connect";
        if (relayStatus.textContent === "Connected") relayStatus.textContent = "Local P2P";
      };
    } catch (_err) {
      relayStatus.textContent = "Invalid URL";
    }
  });

  // 5. Load default CC0 VRM presets ONCE asynchronously (Polydancer local + Polybot remote)
  applyPreset(presetSelect.value);
  fetchPresetBytes("polybot.vrm").then((b) => {
    if (b) {
      presetCache.set("polybot.vrm", b);
      const ep = wasm.loadBotVrm(b);
      if (ep > 0) currentEpoch = ep;
    }
  });

  // 6. Silky 60+ FPS Main Loop (zero WASM re-instantiation, zero static asset re-upload)
  let lastTs = performance.now();
  let smoothFps = 60;
  let smoothStepMs = 1.0;
  let hudTick = 0;
  let lastStatusMsg = "Ready";

  function tick(now) {
    requestAnimationFrame(tick);
    const rawDt = (now - lastTs) / 1000;
    lastTs = now;
    const dt = Math.min(0.05, Math.max(0.002, rawDt));
    if (rawDt > 0.0005 && rawDt < 0.5) {
      smoothFps = smoothFps * 0.9 + (1 / rawDt) * 0.1;
    }

    const keys = heldKeys;
    const acts = pendingActions;
    pendingActions = 0;
    const dx = accumDx;
    const dy = accumDy;
    const sc = accumScroll;
    accumDx = 0;
    accumDy = 0;
    accumScroll = 0;

    const t0 = performance.now();
    const epoch = wasm.step(dt, keys, dx, dy, sc, acts);
    const stepMs = performance.now() - t0;
    smoothStepMs = smoothStepMs * 0.9 + stepMs * 0.1;
    if (epoch > 0) currentEpoch = epoch;

    // Render on GPU (WebGPU or WebGL2) or fallback SW
    renderer.render(wasm, currentEpoch);

    // Forward outgoing length-prefixed Iroh relay frames if WebSocket is open
    if (relayWs && relayWs.readyState === WebSocket.OPEN) {
      const tx = wasm.relayTxBytes();
      if (tx.byteLength >= 4) {
        const dv = new DataView(tx.buffer, tx.byteOffset, tx.byteLength);
        let off = 0;
        while (off + 4 <= tx.byteLength) {
          const flen = dv.getUint32(off, true);
          off += 4;
          if (flen === 0 || off + flen > tx.byteLength) break;
          relayWs.send(tx.subarray(off, off + flen));
          off += flen;
        }
      }
    }

    // Update minimal DOM HUD at ~10 Hz (never touches DOM every frame unless needed)
    hudTick++;
    if (hudTick >= 6 || acts !== 0) {
      hudTick = 0;
      const h = wasm.hudJson();
      if (h) {
        hudFps.textContent = `${Math.round(smoothFps)} FPS`;
        hudCell.textContent = `(${h.cellX}, ${h.cellZ})`;
        hudCam.textContent = h.firstPerson ? "1P" : "3P";
        if (statusDot.className === "menu-avatar-dot") {
          hudAvatarLabel.textContent = h.vrmName || "Avatar";
        }
        drawerTris.textContent = `${h.vrmTris.toLocaleString()} tris`;
        statBodies.textContent = `Bodies ${h.bodies}`;
        statPeers.textContent = `Peers ${h.peers}`;
        statT1.textContent = `T1 ${h.tier1Props}`;
        statStep.textContent = `${smoothStepMs.toFixed(1)} ms`;
        if (h.status && h.status !== lastStatusMsg && h.status !== "Ready") {
          lastStatusMsg = h.status;
          showToast(h.status);
        }
      }
    }
  }

  requestAnimationFrame(tick);
}

bootBrowserApp();
