// Nexus Home 3D Web Host (`docs/site/nexus/nexus.js`):
// Persistent WebAssembly C-ABI host + Full WebGPU Renderer (Shadow Map + 3x3 PCF,
// Planar Avatar Mirror, Procedural Sky/Sun/Clouds/Fog, Soft Bloom + ACES, Additive GPU
// Particles, Dirty 3D UI Textures) + Full WebGL2 Parity Renderer + SW Fallback.
//
// Zero-leak 60 FPS architecture:
//   - `nexus_web.wasm` is instantiated ONCE; `WebState` lives persistently on the WASM heap.
//   - Zero per-frame GL/GPU resource creation (`bufferSubData`/`texSubImage2D`/`writeBuffer`/
//     `writeTexture` ONLY — all shadow/mirror/bloom FBOs & textures are allocated once!).

const textDecoder = new TextDecoder("utf-8");
const textEncoder = new TextEncoder();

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
export const ACT_INTERACT = 4096;

const PACKET_WORDS = 11;
const UNIFORM_STRIDE = 256;
const MAT_MIRROR_FLAG = 2;
const SHADOW_SIZE = 1024;
const MIRROR_SIZE = 512;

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
    this.micPtr = 0;
    this.micCapFloats = 0;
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

  withBytes(bytes, fn) {
    const ptr = this.ex.nexus_alloc(bytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, ptr >>> 0, bytes.byteLength).set(bytes);
      return fn(ptr, bytes.byteLength);
    } finally {
      this.ex.nexus_free(ptr, bytes.byteLength);
    }
  }

  withUtf8(str, fn) {
    return this.withBytes(textEncoder.encode(str), fn);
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
    if (!bytes || bytes.byteLength === 0) return this.ex.nexus_load_local_vrm(0, 0);
    return this.withBytes(bytes, (p, n) => this.ex.nexus_load_local_vrm(p, n));
  }

  loadBotVrm(bytes) {
    if (!bytes || bytes.byteLength === 0) return this.ex.nexus_load_bot_vrm(0, 0);
    return this.withBytes(bytes, (p, n) => this.ex.nexus_load_bot_vrm(p, n));
  }

  loadGlbProp(bytes, name) {
    if (!bytes || bytes.byteLength === 0) return -1;
    const nameBytes = textEncoder.encode(name || "GLB_Prop");
    const pData = this.ex.nexus_alloc(bytes.byteLength);
    const pName = this.ex.nexus_alloc(nameBytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, pData >>> 0, bytes.byteLength).set(bytes);
      new Uint8Array(this.memory.buffer, pName >>> 0, nameBytes.byteLength).set(nameBytes);
      return this.ex.nexus_load_glb_prop(pData, bytes.byteLength, pName, nameBytes.byteLength);
    } finally {
      this.ex.nexus_free(pName, nameBytes.byteLength);
      this.ex.nexus_free(pData, bytes.byteLength);
    }
  }

  setTool(id) { this.ex.nexus_set_tool(id | 0); }
  setToolgunShape(id) { this.ex.nexus_set_toolgun_shape(id | 0); }
  setEmote(id) { this.ex.nexus_set_emote(id | 0); }
  setTimeOfDay(id) { this.ex.nexus_set_time_of_day(id | 0); }
  toggleMirror() { this.ex.nexus_toggle_mirror(); }
  setRoom(slug) { this.withUtf8(slug || "sanctuary-01", (p, n) => this.ex.nexus_set_room(p, n)); }
  selectSlot(slotId) { return this.ex.nexus_select_slot(slotId | 0) !== 0; }

  reloadScript(source) {
    const ok = this.withUtf8(source, (p, n) => this.ex.nexus_reload_script(p, n));
    const raw = this.viewU8(this.ex.nexus_script_result_ptr(), this.ex.nexus_script_result_len());
    if (raw.byteLength === 0) return { ok: ok !== 0, error: "" };
    return JSON.parse(textDecoder.decode(raw));
  }

  applyScriptPreset(name) {
    return this.withUtf8(name, (p, n) => this.ex.nexus_apply_script_preset(p, n)) !== 0;
  }

  inspectorJson() {
    this.ex.nexus_refresh_inspector();
    const raw = this.viewU8(this.ex.nexus_inspector_json_ptr(), this.ex.nexus_inspector_json_len());
    if (raw.byteLength === 0) return null;
    return JSON.parse(textDecoder.decode(raw));
  }

  // Zero-allocation per-frame PCM push (reuses single allocated WASM buffer)
  pushMicPcm(floatSamples, sampleRate) {
    const count = Math.min(floatSamples.length, 2048);
    if (count <= 0) return;
    if (count > this.micCapFloats) {
      if (this.micPtr) this.ex.nexus_free(this.micPtr, this.micCapFloats * 4);
      this.micPtr = this.ex.nexus_alloc(count * 4);
      this.micCapFloats = count;
    }
    new Float32Array(this.memory.buffer, this.micPtr >>> 0, count).set(
      floatSamples.subarray(0, count)
    );
    this.ex.nexus_push_mic_pcm(this.micPtr, count | 0, sampleRate | 0);
  }

  pushRelayRx(bytes) {
    if (!bytes || bytes.byteLength === 0) return;
    this.withBytes(bytes, (p, n) => this.ex.nexus_push_relay_rx(p, n));
  }

  step(dt, keys, dx, dy, wheel, actions) {
    return this.ex.nexus_step(dt, keys | 0, dx, dy, wheel, actions | 0);
  }

  decodeExportStr(ptrFn, lenFn) {
    return textDecoder.decode(this.viewU8(this.ex[ptrFn](), this.ex[lenFn]()));
  }

  sceneShadowWgsl() { return this.decodeExportStr("nexus_scene_shadow_wgsl_ptr", "nexus_scene_shadow_wgsl_len"); }
  shadowWgsl() { return this.decodeExportStr("nexus_shadow_wgsl_ptr", "nexus_shadow_wgsl_len"); }
  bloomWgsl() { return this.decodeExportStr("nexus_bloom_wgsl_ptr", "nexus_bloom_wgsl_len"); }
  particleWgsl() { return this.decodeExportStr("nexus_particle_wgsl_ptr", "nexus_particle_wgsl_len"); }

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
// Primary Renderer: Full WebGPU (Shadow Map + PCF, Planar Mirror, Bloom+ACES,
// Procedural Sky/Sun/Clouds/Fog, GPU Particles, Dirty 3D UI Textures)
// =========================================================================

class WebGpuRenderer {
  constructor(canvas, device, ctx, format, pipelines, layouts, samplers, whiteTex) {
    this.kind = "WebGPU";
    this.canvas = canvas;
    this.device = device;
    this.ctx = ctx;
    this.format = format;
    this.pipelines = pipelines;
    this.layouts = layouts;
    this.sampler = samplers.linear;
    this.clampSampler = samplers.clamp;
    this.shadowSampler = samplers.shadow;
    this.whiteTex = whiteTex;
    this.whiteView = whiteTex.createView();
    this.sampleCount = 4;

    // Fixed-size offscreen Shadow Map (1024x1024) & Planar Mirror (512x512) — created ONCE!
    this.shadowTex = device.createTexture({
      size: [SHADOW_SIZE, SHADOW_SIZE, 1],
      format: "depth32float",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING
    });
    this.shadowView = this.shadowTex.createView();

    this.mirrorColorTex = device.createTexture({
      size: [MIRROR_SIZE, MIRROR_SIZE, 1],
      format: "rgba8unorm",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING
    });
    this.mirrorColorView = this.mirrorColorTex.createView();
    this.mirrorDepthTex = device.createTexture({
      size: [MIRROR_SIZE, MIRROR_SIZE, 1],
      format: "depth24plus",
      usage: GPUTextureUsage.RENDER_ATTACHMENT
    });
    this.mirrorDepthView = this.mirrorDepthTex.createView();

    // Viewport-sized MSAA + Scene + Half-res Bloom targets (allocated ONLY on resize!)
    this.targetW = 0;
    this.targetH = 0;
    this.msaaTex = null;
    this.msaaView = null;
    this.sceneTex = null;
    this.sceneView = null;
    this.depthTex = null;
    this.depthView = null;
    this.bloomTexA = null;
    this.bloomViewA = null;
    this.bloomTexB = null;
    this.bloomViewB = null;
    this.bloomW = 0;
    this.bloomH = 0;

    // Bloom uniform buffers (3 fixed presets: threshold, blurH, blurV + composite)
    this.bloomThreshBuf = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.bloomBlurHBuf = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.bloomBlurVBuf = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.bloomCompBuf = device.createBuffer({ size: 32, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.bgBloomThresh = null;
    this.bgBloomBlurH = null;
    this.bgBloomBlurV = null;
    this.bgBloomComp = null;

    // Static GPU caches (updated ONLY when `assetEpoch` or `resetEpoch` changes)
    this.syncedEpoch = -1;
    this.syncedResetEpoch = -1;
    this.meshes = [];
    this.textures = [];
    this.materialBuf = null;
    this.materialBufCap = 0;
    this.texBindGroups = new Map();
    this.mirrorMatBg = null;
    this.particleTexBg = null;
    this.particleTexIdCached = -2;

    // Dynamic per-frame GPU buffers (reused across frames, grown only if needed)
    this.cameraBuf = device.createBuffer({ size: 288, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.mirrorCameraBuf = device.createBuffer({ size: 288, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.skyBuf = device.createBuffer({ size: 176, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.mirrorSkyBuf = device.createBuffer({ size: 176, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.shadowBuf = device.createBuffer({ size: 96, usage: GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST });
    this.lightsBuf = this.makeBuf(512, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.lightsCap = 512;
    this.bonesBuf = this.makeBuf(16384, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.bonesCap = 16384;
    this.drawsBuf = this.makeBuf(65536, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
    this.drawsCap = 65536;
    this.linesBuf = this.makeBuf(8192, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST);
    this.linesCap = 8192;
    this.partVb = this.makeBuf(32768, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST);
    this.partVbCap = 32768;
    this.partIb = this.makeBuf(8192, GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST);
    this.partIbCap = 8192;

    this.bg0Main = null;
    this.bg0Mirror = null;
    this.bgShadow0 = device.createBindGroup({
      layout: this.layouts.bglShadow0,
      entries: [{ binding: 0, resource: { buffer: this.shadowBuf } }]
    });
    this.bgPartCam = device.createBindGroup({
      layout: this.layouts.bglPart0,
      entries: [{ binding: 0, resource: { buffer: this.cameraBuf, offset: 0, size: 64 } }]
    });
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

    const compileMod = async (label, code) => {
      const m = device.createShaderModule({ label, code });
      if (typeof m.getCompilationInfo === "function") {
        const info = await m.getCompilationInfo();
        const errs = info.messages.filter((x) => x.type === "error");
        if (errs.length > 0) throw new Error(`WGSL(${label}): ${errs[0].message}`);
      }
      return m;
    };

    const sceneMod = await compileMod("scene_shadow", wasm.sceneShadowWgsl());
    const shadowMod = await compileMod("shadow", wasm.shadowWgsl());
    const bloomMod = await compileMod("bloom", wasm.bloomWgsl());
    const partMod = await compileMod("particle", wasm.particleWgsl());

    const bgl0 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "read-only-storage" } },
        { binding: 2, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 3, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 4, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "depth" } },
        { binding: 5, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "comparison" } }
      ]
    });

    const bgl1 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 112 } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "float" } },
        { binding: 2, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "filtering" } }
      ]
    });

    const bgl2 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.VERTEX, buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 144 } },
        { binding: 1, visibility: GPUShaderStage.VERTEX, buffer: { type: "read-only-storage" } }
      ]
    });

    const bglShadow0 = device.createBindGroupLayout({
      entries: [{ binding: 0, visibility: GPUShaderStage.VERTEX, buffer: { type: "uniform" } }]
    });

    const bglPart0 = device.createBindGroupLayout({
      entries: [{ binding: 0, visibility: GPUShaderStage.VERTEX, buffer: { type: "uniform" } }]
    });
    const bglPart1 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "float" } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "filtering" } }
      ]
    });

    const bglBloom = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "float" } },
        { binding: 2, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "float" } },
        { binding: 3, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "filtering" } }
      ]
    });

    const meshLayout = device.createPipelineLayout({ bindGroupLayouts: [bgl0, bgl1, bgl2] });
    const pass0Layout = device.createPipelineLayout({ bindGroupLayouts: [bgl0] });
    const shadowLayout = device.createPipelineLayout({ bindGroupLayouts: [bglShadow0, bgl2] });
    const partLayout = device.createPipelineLayout({ bindGroupLayouts: [bglPart0, bglPart1] });
    const bloomLayout = device.createPipelineLayout({ bindGroupLayouts: [bglBloom] });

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

    const makeMeshPipeline = (cullMode, targetFmt, samples) =>
      device.createRenderPipeline({
        layout: meshLayout,
        vertex: { module: sceneMod, entryPoint: "vs_main", buffers: [vertexBufferLayout] },
        fragment: { module: sceneMod, entryPoint: "fs_main", targets: [{ format: targetFmt }] },
        primitive: { topology: "triangle-list", frontFace: "ccw", cullMode },
        depthStencil: { format: "depth24plus", depthWriteEnabled: true, depthCompare: "less" },
        multisample: { count: samples }
      });

    const makeSkyPipeline = (targetFmt, samples) =>
      device.createRenderPipeline({
        layout: pass0Layout,
        vertex: { module: sceneMod, entryPoint: "vs_sky" },
        fragment: { module: sceneMod, entryPoint: "fs_sky", targets: [{ format: targetFmt }] },
        primitive: { topology: "triangle-list", cullMode: "none" },
        depthStencil: { format: "depth24plus", depthWriteEnabled: false, depthCompare: "less-equal" },
        multisample: { count: samples }
      });

    const shadowPipeline = device.createRenderPipeline({
      layout: shadowLayout,
      vertex: { module: shadowMod, entryPoint: "vs_shadow", buffers: [vertexBufferLayout] },
      primitive: { topology: "triangle-list", frontFace: "ccw", cullMode: "none" },
      depthStencil: {
        format: "depth32float",
        depthWriteEnabled: true,
        depthCompare: "less",
        depthBias: 2,
        depthBiasSlopeScale: 1.5
      }
    });

    const linePipeline = device.createRenderPipeline({
      layout: pass0Layout,
      vertex: {
        module: sceneMod,
        entryPoint: "vs_line",
        buffers: [{
          arrayStride: 28,
          stepMode: "vertex",
          attributes: [
            { shaderLocation: 0, offset: 0, format: "float32x3" },
            { shaderLocation: 1, offset: 12, format: "float32x4" }
          ]
        }]
      },
      fragment: { module: sceneMod, entryPoint: "fs_line", targets: [{ format: "rgba8unorm" }] },
      primitive: { topology: "line-list" },
      depthStencil: { format: "depth24plus", depthWriteEnabled: false, depthCompare: "less-equal" },
      multisample: { count: 4 }
    });

    const particlePipeline = device.createRenderPipeline({
      layout: partLayout,
      vertex: {
        module: partMod,
        entryPoint: "vs_particle",
        buffers: [{
          arrayStride: 36,
          stepMode: "vertex",
          attributes: [
            { shaderLocation: 0, offset: 0, format: "float32x3" },
            { shaderLocation: 1, offset: 12, format: "float32x2" },
            { shaderLocation: 2, offset: 20, format: "float32x4" }
          ]
        }]
      },
      fragment: {
        module: partMod,
        entryPoint: "fs_particle",
        targets: [{
          format: "rgba8unorm",
          blend: {
            color: { srcFactor: "src-alpha", dstFactor: "one", operation: "add" },
            alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" }
          }
        }]
      },
      primitive: { topology: "triangle-list", cullMode: "none" },
      depthStencil: { format: "depth24plus", depthWriteEnabled: false, depthCompare: "less-equal" },
      multisample: { count: 4 }
    });

    const makePostPipe = (entryPoint, targetFmt) =>
      device.createRenderPipeline({
        layout: bloomLayout,
        vertex: { module: bloomMod, entryPoint: "vs_post" },
        fragment: { module: bloomMod, entryPoint, targets: [{ format: targetFmt }] },
        primitive: { topology: "triangle-list", cullMode: "none" }
      });

    const whiteTex = device.createTexture({
      size: [1, 1, 1],
      format: "rgba8unorm",
      usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST
    });
    device.queue.writeTexture({ texture: whiteTex }, new Uint8Array([255, 255, 255, 255]), { bytesPerRow: 4 }, [1, 1, 1]);

    const samplers = {
      linear: device.createSampler({ addressModeU: "repeat", addressModeV: "repeat", magFilter: "linear", minFilter: "linear" }),
      clamp: device.createSampler({ addressModeU: "clamp-to-edge", addressModeV: "clamp-to-edge", magFilter: "linear", minFilter: "linear" }),
      shadow: device.createSampler({ compare: "less-equal", magFilter: "linear", minFilter: "linear" })
    };

    return new WebGpuRenderer(
      canvas, device, ctx, format,
      {
        shadow: shadowPipeline,
        skyMain: makeSkyPipeline("rgba8unorm", 4),
        meshCullMain: makeMeshPipeline("back", "rgba8unorm", 4),
        meshNoCullMain: makeMeshPipeline("none", "rgba8unorm", 4),
        skyMirror: makeSkyPipeline("rgba8unorm", 1),
        meshMirror: makeMeshPipeline("none", "rgba8unorm", 1),
        line: linePipeline,
        particle: particlePipeline,
        bloomThresh: makePostPipe("fs_bloom_threshold", "rgba8unorm"),
        bloomBlur: makePostPipe("fs_bloom_blur", "rgba8unorm"),
        bloomComp: makePostPipe("fs_bloom_composite", format)
      },
      { bgl0, bgl1, bgl2, bglShadow0, bglPart0, bglPart1, bglBloom },
      samplers,
      whiteTex
    );
  }

  makeBuf(size, usage) {
    const aligned = Math.max(256, Math.ceil(size / 256) * 256);
    return this.device.createBuffer({ size: aligned, usage });
  }

  rebuildBg0() {
    this.bg0Main = this.device.createBindGroup({
      layout: this.layouts.bgl0,
      entries: [
        { binding: 0, resource: { buffer: this.cameraBuf } },
        { binding: 1, resource: { buffer: this.lightsBuf } },
        { binding: 2, resource: { buffer: this.skyBuf } },
        { binding: 3, resource: { buffer: this.shadowBuf } },
        { binding: 4, resource: this.shadowView },
        { binding: 5, resource: this.shadowSampler }
      ]
    });
    this.bg0Mirror = this.device.createBindGroup({
      layout: this.layouts.bgl0,
      entries: [
        { binding: 0, resource: { buffer: this.mirrorCameraBuf } },
        { binding: 1, resource: { buffer: this.lightsBuf } },
        { binding: 2, resource: { buffer: this.mirrorSkyBuf } },
        { binding: 3, resource: { buffer: this.shadowBuf } },
        { binding: 4, resource: this.shadowView },
        { binding: 5, resource: this.shadowSampler }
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
    if (this.targetW === w && this.targetH === h && this.msaaTex && this.sceneTex) return;
    if (this.msaaTex) this.msaaTex.destroy();
    if (this.sceneTex) this.sceneTex.destroy();
    if (this.depthTex) this.depthTex.destroy();
    if (this.bloomTexA) this.bloomTexA.destroy();
    if (this.bloomTexB) this.bloomTexB.destroy();

    this.targetW = w;
    this.targetH = h;
    this.bloomW = Math.max(32, w >> 2);
    this.bloomH = Math.max(32, h >> 2);

    this.msaaTex = this.device.createTexture({
      size: [w, h, 1], sampleCount: this.sampleCount, format: "rgba8unorm",
      usage: GPUTextureUsage.RENDER_ATTACHMENT
    });
    this.msaaView = this.msaaTex.createView();

    this.sceneTex = this.device.createTexture({
      size: [w, h, 1], format: "rgba8unorm",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING
    });
    this.sceneView = this.sceneTex.createView();

    this.depthTex = this.device.createTexture({
      size: [w, h, 1], sampleCount: this.sampleCount, format: "depth24plus",
      usage: GPUTextureUsage.RENDER_ATTACHMENT
    });
    this.depthView = this.depthTex.createView();

    this.bloomTexA = this.device.createTexture({
      size: [this.bloomW, this.bloomH, 1], format: "rgba8unorm",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING
    });
    this.bloomViewA = this.bloomTexA.createView();

    this.bloomTexB = this.device.createTexture({
      size: [this.bloomW, this.bloomH, 1], format: "rgba8unorm",
      usage: GPUTextureUsage.RENDER_ATTACHMENT | GPUTextureUsage.TEXTURE_BINDING
    });
    this.bloomViewB = this.bloomTexB.createView();

    const tx = 1.0 / this.bloomW;
    const ty = 1.0 / this.bloomH;
    this.device.queue.writeBuffer(this.bloomThreshBuf, 0, new Float32Array([1, 0, tx, ty, 0.80, 0.32, 1.08, 0]));
    this.device.queue.writeBuffer(this.bloomBlurHBuf, 0, new Float32Array([1, 0, tx, ty, 0.80, 0.32, 1.08, 0]));
    this.device.queue.writeBuffer(this.bloomBlurVBuf, 0, new Float32Array([0, 1, tx, ty, 0.80, 0.32, 1.08, 0]));
    this.device.queue.writeBuffer(this.bloomCompBuf, 0, new Float32Array([0, 0, tx, ty, 0.80, 0.28, 1.15, 0]));

    const mkBg = (buf, sView, bView) =>
      this.device.createBindGroup({
        layout: this.layouts.bglBloom,
        entries: [
          { binding: 0, resource: { buffer: buf } },
          { binding: 1, resource: sView },
          { binding: 2, resource: bView },
          { binding: 3, resource: this.clampSampler }
        ]
      });

    this.bgBloomThresh = mkBg(this.bloomThreshBuf, this.sceneView, this.whiteView);
    this.bgBloomBlurH = mkBg(this.bloomBlurHBuf, this.bloomViewA, this.whiteView);
    this.bgBloomBlurV = mkBg(this.bloomBlurVBuf, this.bloomViewB, this.whiteView);
    this.bgBloomComp = mkBg(this.bloomCompBuf, this.sceneView, this.bloomViewA);
  }

  getMaterialBindGroup(texKey, useMirrorTex) {
    if (useMirrorTex) {
      if (!this.mirrorMatBg) {
        this.mirrorMatBg = this.device.createBindGroup({
          layout: this.layouts.bgl1,
          entries: [
            { binding: 0, resource: { buffer: this.materialBuf, offset: 0, size: UNIFORM_STRIDE } },
            { binding: 1, resource: this.mirrorColorView },
            { binding: 2, resource: this.clampSampler }
          ]
        });
      }
      return this.mirrorMatBg;
    }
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
    if (epoch !== this.syncedEpoch || didReset) {
      const meshCount = ex.nexus_mesh_count();
      if (didReset || meshCount < this.meshes.length) {
        for (const m of this.meshes) { if (m) { m.vb.destroy(); m.ib.destroy(); } }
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
        const vb = this.device.createBuffer({
          size: Math.ceil(vbData.byteLength / 4) * 4,
          usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST
        });
        const ib = this.device.createBuffer({
          size: Math.ceil(ibData.byteLength / 4) * 4,
          usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST
        });
        this.device.queue.writeBuffer(vb, 0, vbData);
        this.device.queue.writeBuffer(ib, 0, ibData);
        this.meshes.push({ vb, ib, indexCount });
      }

      const texCount = ex.nexus_texture_count();
      if (didReset || texCount < this.textures.length) {
        for (const t of this.textures) { if (t) t.tex.destroy(); }
        this.textures.length = 0;
        this.texBindGroups.clear();
        this.particleTexBg = null;
        this.particleTexIdCached = -2;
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
          size: [tw, th, 1], format: "rgba8unorm",
          usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST
        });
        this.device.queue.writeTexture({ texture: tex }, pixels, { bytesPerRow: tw * 4, rowsPerImage: th }, [tw, th, 1]);
        this.textures.push({ tex, view: tex.createView(), w: tw, h: th });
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
        this.mirrorMatBg = null;
      }
      if (matsBytes.byteLength > 0) this.device.queue.writeBuffer(this.materialBuf, 0, matsBytes);

      this.syncedEpoch = epoch;
      this.syncedResetEpoch = resetEpoch;
    }

    // In-place material update when live Glorious scripts animate color/emissive
    if (ex.nexus_materials_dirty()) {
      const matsBytes = wasm.viewU8(ex.nexus_materials_ptr(), ex.nexus_materials_len());
      if (matsBytes.byteLength > 0 && matsBytes.byteLength <= this.materialBufCap) {
        this.device.queue.writeBuffer(this.materialBuf, 0, matsBytes);
      }
    }

    // Dirty-tracked dynamic 3D UI screen texture updates (Welcome Board & DevTip Tablet ONLY when changed!)
    const dirtyCnt = ex.nexus_dirty_tex_count();
    if (dirtyCnt > 0) {
      for (let d = 0; d < dirtyCnt; d++) {
        const tid = ex.nexus_dirty_tex_id(d);
        if (tid >= 0 && tid < this.textures.length && this.textures[tid]) {
          const tw = ex.nexus_texture_width(tid);
          const th = ex.nexus_texture_height(tid);
          const pixels = wasm.viewU8(ex.nexus_texture_ptr(tid), ex.nexus_texture_len(tid));
          if (tw === this.textures[tid].w && th === this.textures[tid].h && pixels.byteLength >= tw * th * 4) {
            this.device.queue.writeTexture(
              { texture: this.textures[tid].tex },
              pixels,
              { bytesPerRow: tw * 4, rowsPerImage: th },
              [tw, th, 1]
            );
          }
        }
      }
      ex.nexus_clear_dirty_textures();
    }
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
    const shadowBytes = wasm.viewU8(ex.nexus_shadow_uniforms_ptr(), ex.nexus_shadow_uniforms_len());
    const mirrorActive = ex.nexus_mirror_active() !== 0;
    const mCamBytes = wasm.viewU8(ex.nexus_mirror_camera_ptr(), ex.nexus_mirror_camera_len());
    const mSkyBytes = wasm.viewU8(ex.nexus_mirror_sky_ptr(), ex.nexus_mirror_sky_len());
    const lightsBytes = wasm.viewU8(ex.nexus_lights_ptr(), ex.nexus_lights_len());
    const bonesBytes = wasm.viewU8(ex.nexus_bones_ptr(), ex.nexus_bones_len());
    const drawsBytes = wasm.viewU8(ex.nexus_draws_ptr(), ex.nexus_draws_len());
    const linesBytes = wasm.viewU8(ex.nexus_lines_ptr(), ex.nexus_lines_len());
    const lineVerts = ex.nexus_line_vertex_count();
    const partIdxCount = ex.nexus_particle_index_count();
    const partVbBytes = wasm.viewU8(ex.nexus_particle_verts_ptr(), ex.nexus_particle_verts_len());
    const partIbBytes = wasm.viewU8(ex.nexus_particle_indices_ptr(), ex.nexus_particle_indices_len());
    const packetCount = ex.nexus_packet_count();
    const packets = wasm.viewU32(ex.nexus_packets_ptr(), packetCount * PACKET_WORDS);

    if (camBytes.byteLength > 0) this.device.queue.writeBuffer(this.cameraBuf, 0, camBytes);
    if (skyBytes.byteLength > 0) this.device.queue.writeBuffer(this.skyBuf, 0, skyBytes);
    if (shadowBytes.byteLength > 0) this.device.queue.writeBuffer(this.shadowBuf, 0, shadowBytes);
    if (mirrorActive && mCamBytes.byteLength > 0) {
      this.device.queue.writeBuffer(this.mirrorCameraBuf, 0, mCamBytes);
      if (mSkyBytes.byteLength > 0) this.device.queue.writeBuffer(this.mirrorSkyBuf, 0, mSkyBytes);
    }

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

    if (partIdxCount > 0 && partVbBytes.byteLength > 0 && partIbBytes.byteLength > 0) {
      if (partVbBytes.byteLength > this.partVbCap) {
        this.partVb.destroy();
        this.partVbCap = Math.max(partVbBytes.byteLength, this.partVbCap * 2);
        this.partVb = this.makeBuf(this.partVbCap, GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST);
      }
      if (partIbBytes.byteLength > this.partIbCap) {
        this.partIb.destroy();
        this.partIbCap = Math.max(partIbBytes.byteLength, this.partIbCap * 2);
        this.partIb = this.makeBuf(this.partIbCap, GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST);
      }
      this.device.queue.writeBuffer(this.partVb, 0, partVbBytes);
      this.device.queue.writeBuffer(this.partIb, 0, partIbBytes);
      const ptid = ex.nexus_particle_tex_id();
      if (ptid !== this.particleTexIdCached || !this.particleTexBg) {
        const pv = ptid >= 0 && ptid < this.textures.length && this.textures[ptid] ? this.textures[ptid].view : this.whiteView;
        this.particleTexBg = this.device.createBindGroup({
          layout: this.layouts.bglPart1,
          entries: [{ binding: 0, resource: pv }, { binding: 1, resource: this.clampSampler }]
        });
        this.particleTexIdCached = ptid;
      }
    }

    const encoder = this.device.createCommandEncoder();

    // PASS 1: 1024x1024 Directional Shadow Map Depth Pass
    const shPass = encoder.beginRenderPass({
      colorAttachments: [],
      depthStencilAttachment: {
        view: this.shadowView, depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "store"
      }
    });
    shPass.setPipeline(this.pipelines.shadow);
    shPass.setBindGroup(0, this.bgShadow0);
    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const matFlags = packets[base + 10];
      if ((matFlags & MAT_MIRROR_FLAG) !== 0) continue;
      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;
      shPass.setBindGroup(1, this.bg2, [drawOff]);
      shPass.setVertexBuffer(0, mesh.vb);
      shPass.setIndexBuffer(mesh.ib, "uint32");
      shPass.drawIndexed(idxCount, 1, 0, 0, 0);
    }
    shPass.end();

    // PASS 2: 512x512 Planar Avatar Mirror Reflection Pass (with clip plane!)
    if (mirrorActive) {
      const mPass = encoder.beginRenderPass({
        colorAttachments: [{
          view: this.mirrorColorView,
          clearValue: { r: 0.14, g: 0.22, b: 0.36, a: 1.0 },
          loadOp: "clear", storeOp: "store"
        }],
        depthStencilAttachment: {
          view: this.mirrorDepthView, depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "discard"
        }
      });
      mPass.setPipeline(this.pipelines.skyMirror);
      mPass.setBindGroup(0, this.bg0Mirror);
      mPass.draw(3, 1, 0, 0);

      mPass.setPipeline(this.pipelines.meshMirror);
      mPass.setBindGroup(0, this.bg0Mirror);
      for (let i = 0; i < packetCount; i++) {
        const base = i * PACKET_WORDS;
        const meshId = packets[base];
        const idxCount = packets[base + 2];
        const drawOff = packets[base + 3];
        const matOff = packets[base + 4];
        const hasTex = packets[base + 7];
        const texId = packets[base + 8];
        const matFlags = packets[base + 10];
        if ((matFlags & MAT_MIRROR_FLAG) !== 0) continue;
        const mesh = this.meshes[meshId];
        if (!mesh || idxCount === 0) continue;
        mPass.setBindGroup(1, this.getMaterialBindGroup(hasTex ? texId : -1, false), [matOff]);
        mPass.setBindGroup(2, this.bg2, [drawOff]);
        mPass.setVertexBuffer(0, mesh.vb);
        mPass.setIndexBuffer(mesh.ib, "uint32");
        mPass.drawIndexed(idxCount, 1, 0, 0, 0);
      }
      mPass.end();
    }

    // PASS 3: Main Scene Pass (MSAA 4x -> `sceneTex`)
    const pass = encoder.beginRenderPass({
      colorAttachments: [{
        view: this.msaaView,
        resolveTarget: this.sceneView,
        clearValue: { r: 0.12, g: 0.22, b: 0.42, a: 1.0 },
        loadOp: "clear", storeOp: "discard"
      }],
      depthStencilAttachment: {
        view: this.depthView, depthClearValue: 1.0, depthLoadOp: "clear", depthStoreOp: "discard"
      }
    });

    pass.setPipeline(this.pipelines.skyMain);
    pass.setBindGroup(0, this.bg0Main);
    pass.draw(3, 1, 0, 0);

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
      const matFlags = packets[base + 10];
      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;

      const pipe = doubleSided ? this.pipelines.meshNoCullMain : this.pipelines.meshCullMain;
      if (pipe !== curPipe) {
        pass.setPipeline(pipe);
        pass.setBindGroup(0, this.bg0Main);
        curPipe = pipe;
      }
      const isMirror = mirrorActive && (matFlags & MAT_MIRROR_FLAG) !== 0;
      const bg1 = this.getMaterialBindGroup(hasTex ? texId : -1, isMirror);
      pass.setBindGroup(1, bg1, [matOff]);
      pass.setBindGroup(2, this.bg2, [drawOff]);
      pass.setVertexBuffer(0, mesh.vb);
      pass.setIndexBuffer(mesh.ib, "uint32");
      pass.drawIndexed(idxCount, 1, 0, 0, 0);
    }

    // Additive glowing particles
    if (partIdxCount > 0 && this.particleTexBg) {
      pass.setPipeline(this.pipelines.particle);
      pass.setBindGroup(0, this.bgPartCam);
      pass.setBindGroup(1, this.particleTexBg);
      pass.setVertexBuffer(0, this.partVb);
      pass.setIndexBuffer(this.partIb, "uint32");
      pass.drawIndexed(partIdxCount, 1, 0, 0, 0);
    }

    // Tool lasers & debug lines
    if (lineVerts > 0) {
      pass.setPipeline(this.pipelines.line);
      pass.setBindGroup(0, this.bg0Main);
      pass.setVertexBuffer(0, this.linesBuf);
      pass.draw(lineVerts, 1, 0, 0);
    }
    pass.end();

    // PASS 4: Soft Bloom (Threshold -> Blur H -> Blur V -> ACES Composite onto Swapchain)
    const runPost = (targetView, pipe, bg) => {
      const p = encoder.beginRenderPass({
        colorAttachments: [{ view: targetView, loadOp: "clear", storeOp: "store", clearValue: { r: 0, g: 0, b: 0, a: 1 } }]
      });
      p.setPipeline(pipe);
      p.setBindGroup(0, bg);
      p.draw(3, 1, 0, 0);
      p.end();
    };
    runPost(this.bloomViewA, this.pipelines.bloomThresh, this.bgBloomThresh);
    runPost(this.bloomViewB, this.pipelines.bloomBlur, this.bgBloomBlurH);
    runPost(this.bloomViewA, this.pipelines.bloomBlur, this.bgBloomBlurV);
    runPost(this.ctx.getCurrentTexture().createView(), this.pipelines.bloomComp, this.bgBloomComp);

    this.device.queue.submit([encoder.finish()]);
  }
}

// =========================================================================
// Automatic Fallback #1: Full-Parity WebGL2 (`GLSL ES 3.00`, Shadow Map+PCF,
// Planar Avatar Mirror, Procedural Sky/Clouds/Fog, Emissive/ACES, Particles)
// =========================================================================

const GL2_SHADOW_VS = `#version 300 es
precision highp float;
precision highp int;

layout(std140) uniform ShadowUniforms {
  mat4 light_view_proj;
  vec4 params;
} u_shadow;

layout(std140) uniform DrawUniforms {
  mat4 model;
  mat4 normal_mat;
  uvec4 skin;
} u_draw;

uniform sampler2D u_bones;

layout(location = 0) in vec3 a_pos;
layout(location = 4) in uvec4 a_joints;
layout(location = 5) in vec4 a_weights;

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
  vec4 world = u_draw.model * vec4(local_pos.xyz, 1.0);
  vec4 clip = u_shadow.light_view_proj * world;
  clip.z = clip.z * 2.0 - clip.w;
  gl_Position = clip;
}
`;

const GL2_SHADOW_FS = `#version 300 es
precision highp float;
void main() {}
`;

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
  vec4 clip_plane;
  vec4 fog_color;
  vec4 fog_params;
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
precision highp sampler2DShadow;

layout(std140) uniform CameraUniforms {
  mat4 view_proj;
  mat4 view;
  vec4 eye;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 ambient;
  vec4 ground;
  uvec4 counts;
  vec4 clip_plane;
  vec4 fog_color;
  vec4 fog_params;
} u_cam;

layout(std140) uniform MaterialUniforms {
  vec4 base_color;
  vec4 shade_color;
  vec4 rim_color;
  vec4 params;
  uvec4 flags;
  vec4 emissive;
  uvec4 extra_flags;
} u_mat;

layout(std140) uniform ShadowUniforms {
  mat4 light_view_proj;
  vec4 params;
} u_shadow;

struct PointLightGpu {
  vec4 position_range;
  vec4 color_intensity;
};

layout(std140) uniform PointLights {
  PointLightGpu lights[16];
} u_lights;

uniform sampler2D u_base_tex;
uniform sampler2DShadow u_shadow_map;

in vec3 v_world_pos;
in vec3 v_world_normal;
in vec2 v_uv;
in vec4 v_color;

out vec4 frag_color;

float toonStep(float x) {
  float f = u_mat.params.z;
  return smoothstep(-f, f, x);
}

vec3 acesFilmic(vec3 x) {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

float sampleShadowPcf(vec3 worldPos) {
  if (u_shadow.params.w < 0.5) return 1.0;
  vec4 lp = u_shadow.light_view_proj * vec4(worldPos, 1.0);
  vec3 ndc = lp.xyz / max(lp.w, 0.00001);
  vec2 uv = ndc.xy * 0.5 + 0.5;
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {
    return 1.0;
  }
  float refZ = ndc.z - u_shadow.params.x;
  float texel = u_shadow.params.y;
  float vis = 0.0;
  for (int sy = -1; sy <= 1; sy++) {
    for (int sx = -1; sx <= 1; sx++) {
      vis += texture(u_shadow_map, vec3(uv + vec2(float(sx), float(sy)) * texel, refZ));
    }
  }
  return mix(1.0 - u_shadow.params.z, 1.0, vis / 9.0);
}

void main() {
  if (dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001) {
    if (dot(v_world_pos, u_cam.clip_plane.xyz) + u_cam.clip_plane.w < 0.0) {
      discard;
    }
  }
  vec2 sampleUv = v_uv;
  if ((u_mat.extra_flags.x & 2u) != 0u) {
    vec4 mp = u_cam.view_proj * vec4(v_world_pos, 1.0);
    vec2 mndc = mp.xy / max(mp.w, 0.00001);
    sampleUv = clamp(mndc * 0.5 + 0.5, vec2(0.0), vec2(1.0));
  }
  vec4 texel = texture(u_base_tex, sampleUv);
  vec4 tex = (u_mat.flags.x != 0u || (u_mat.extra_flags.x & 2u) != 0u) ? texel : vec4(1.0);
  vec4 surface = tex * v_color;
  vec4 base = u_mat.base_color * surface;
  vec3 emissiveAdd = u_mat.emissive.rgb * u_mat.emissive.w;
  if (u_mat.flags.w != 0u || (u_mat.extra_flags.x & 1u) != 0u) {
    frag_color = vec4(acesFilmic(base.rgb + emissiveAdd), 1.0);
    return;
  }
  vec4 shade = u_mat.shade_color * surface;
  vec3 n = normalize(v_world_normal);
  if (!gl_FrontFacing) n = -n;
  vec3 l = normalize(u_cam.sun_dir.xyz);
  vec3 viewVec = u_cam.eye.xyz - v_world_pos;
  float camDist = length(viewVec);
  vec3 viewDir = viewVec / max(camDist, 0.00001);
  float ndl = dot(n, l);
  float shadowVis = sampleShadowPcf(v_world_pos);
  vec3 sunRgb = u_cam.sun_color.rgb * u_cam.sun_dir.w;
  vec3 color = vec3(0.0);
  if (u_mat.flags.z != 0u) {
    float litT = toonStep(ndl + u_mat.params.y) * shadowVis;
    color = mix(shade.rgb, base.rgb, litT) * sunRgb + base.rgb * u_cam.ambient.rgb * u_cam.ambient.w;
  } else {
    float ndlC = clamp(ndl, 0.0, 1.0) * shadowVis;
    vec3 h = normalize(l + viewDir);
    bool isWater = (u_mat.extra_flags.x & 4u) != 0u;
    float specPow = isWater ? 128.0 : 48.0;
    float specMul = isWater ? 0.65 : 0.25;
    float spec = (ndl > 0.0) ? pow(clamp(dot(n, h), 0.0, 1.0), specPow) * specMul * shadowVis : 0.0;
    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);
    color = base.rgb * sunRgb * ndlC + sunRgb * spec + base.rgb * hemi * u_cam.ambient.w;
  }
  uint lightCount = min(u_cam.counts.x, 16u);
  for (uint i = 0u; i < lightCount; i++) {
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
    float rim = pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), u_mat.params.x) * u_mat.rim_color.a;
    color += u_mat.rim_color.rgb * rim;
  }
  color += emissiveAdd;
  if (u_cam.fog_color.w > 0.0001) {
    float fogD = max(camDist - u_cam.fog_params.x, 0.0);
    float fogT = 1.0 - exp(-fogD * u_cam.fog_color.w);
    color = mix(color, u_cam.fog_color.rgb, clamp(fogT, 0.0, 0.92));
  }
  frag_color = vec4(acesFilmic(color), 1.0);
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
  vec4 sun_dir;
  vec4 sun_color;
  vec4 cloud_params;
} u_sky;
in vec2 v_ndc;
out vec4 frag_color;

float skyHash(vec2 p) {
  return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123);
}
float skyNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(
    mix(skyHash(i), skyHash(i + vec2(1.0, 0.0)), u.x),
    mix(skyHash(i + vec2(0.0, 1.0)), skyHash(i + vec2(1.0, 1.0)), u.x),
    u.y
  );
}
float skyFbm(vec2 p) {
  float v = 0.0;
  float amp = 0.5;
  vec2 q = p;
  for (int i = 0; i < 4; i++) {
    v += amp * skyNoise(q);
    q = q * 2.03 + vec2(11.7, -5.3);
    amp *= 0.5;
  }
  return v;
}

void main() {
  vec4 nearH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 0.0, 1.0);
  vec4 farH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 1.0, 1.0);
  vec3 dir = normalize(farH.xyz / farH.w - nearH.xyz / nearH.w);
  float e = clamp(dir.y, -1.0, 1.0);
  vec3 c;
  if (e >= 0.0) {
    float t = 1.0 - (1.0 - e) * (1.0 - e);
    c = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, t);
  } else {
    c = mix(u_sky.horizon.rgb, u_sky.ground.rgb, clamp(-e * 4.0, 0.0, 1.0));
  }
  vec3 sunDir = normalize(u_sky.sun_dir.xyz);
  float sunSize = u_sky.sun_dir.w;
  if (sunSize > 0.0001 && dir.y > -0.15) {
    float cosAng = clamp(dot(dir, sunDir), -1.0, 1.0);
    float diskEdge = 1.0 - sunSize * sunSize * 0.5;
    float disk = smoothstep(diskEdge - 0.0015, diskEdge + 0.0008, cosAng);
    float halo = pow(clamp((cosAng + 0.2) / 1.2, 0.0, 1.0), 4.0) * 0.45;
    c += u_sky.sun_color.rgb * (halo + disk * 2.2);
  }
  float coverage = u_sky.cloud_params.x;
  if (coverage > 0.001 && dir.y > 0.03) {
    float invY = 1.0 / (dir.y + 0.18);
    float drift = u_sky.cloud_params.y * 0.035;
    vec2 uv = vec2(dir.x * invY * 1.35 + drift, dir.z * invY * 1.35 + drift * 0.4);
    float fbm = skyFbm(uv);
    float thresh = 1.0 - clamp(coverage, 0.0, 0.95);
    float dens = smoothstep(thresh, thresh + 0.35, fbm) * smoothstep(0.03, 0.24, dir.y);
    vec3 cloudCol = mix(u_sky.horizon.rgb, u_sky.sun_color.rgb, 0.55);
    c = mix(c, cloudCol, clamp(dens * 0.78, 0.0, 0.85));
  }
  frag_color = vec4(clamp(c, 0.0, 1.0), 1.0);
}
`;

const GL2_PARTICLE_VS = `#version 300 es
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
  vec4 clip_plane;
  vec4 fog_color;
  vec4 fog_params;
} u_cam;
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec2 a_uv;
layout(location = 2) in vec4 a_color;
out vec2 v_uv;
out vec4 v_color;
void main() {
  vec4 clip = u_cam.view_proj * vec4(a_pos, 1.0);
  clip.z = clip.z * 2.0 - clip.w;
  gl_Position = clip;
  v_uv = a_uv;
  v_color = a_color;
}
`;

const GL2_PARTICLE_FS = `#version 300 es
precision highp float;
uniform sampler2D u_sprite_tex;
in vec2 v_uv;
in vec4 v_color;
out vec4 frag_color;
void main() {
  vec4 s = texture(u_sprite_tex, v_uv);
  float a = s.a * v_color.a;
  if (a < 0.005) discard;
  frag_color = vec4(v_color.rgb * s.rgb, a);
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
  vec4 clip_plane;
  vec4 fog_color;
  vec4 fog_params;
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

    this.shadowProg = compileGlProgram(gl, GL2_SHADOW_VS, GL2_SHADOW_FS);
    this.meshProg = compileGlProgram(gl, GL2_MESH_VS, GL2_MESH_FS);
    this.skyProg = compileGlProgram(gl, GL2_SKY_VS, GL2_SKY_FS);
    this.partProg = compileGlProgram(gl, GL2_PARTICLE_VS, GL2_PARTICLE_FS);
    this.lineProg = compileGlProgram(gl, GL2_LINE_VS, GL2_LINE_FS);

    // Uniform block bindings: 0=Camera, 1=Material, 2=Draw, 3=Sky, 4=PointLights, 5=Shadow
    gl.uniformBlockBinding(this.shadowProg, gl.getUniformBlockIndex(this.shadowProg, "ShadowUniforms"), 5);
    gl.uniformBlockBinding(this.shadowProg, gl.getUniformBlockIndex(this.shadowProg, "DrawUniforms"), 2);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "CameraUniforms"), 0);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "MaterialUniforms"), 1);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "DrawUniforms"), 2);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "PointLights"), 4);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "ShadowUniforms"), 5);
    gl.uniformBlockBinding(this.skyProg, gl.getUniformBlockIndex(this.skyProg, "SkyUniforms"), 3);
    gl.uniformBlockBinding(this.partProg, gl.getUniformBlockIndex(this.partProg, "CameraUniforms"), 0);
    gl.uniformBlockBinding(this.lineProg, gl.getUniformBlockIndex(this.lineProg, "CameraUniforms"), 0);

    gl.useProgram(this.shadowProg);
    gl.uniform1i(gl.getUniformLocation(this.shadowProg, "u_bones"), 1);
    gl.useProgram(this.meshProg);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_base_tex"), 0);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_bones"), 1);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_shadow_map"), 2);
    gl.useProgram(this.partProg);
    gl.uniform1i(gl.getUniformLocation(this.partProg, "u_sprite_tex"), 0);

    // Persistent Shadow Map 1024x1024 Depth FBO (allocated ONCE!)
    this.shadowTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.shadowTex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.DEPTH_COMPONENT24, SHADOW_SIZE, SHADOW_SIZE, 0, gl.DEPTH_COMPONENT, gl.UNSIGNED_INT, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_COMPARE_MODE, gl.COMPARE_REF_TO_TEXTURE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_COMPARE_FUNC, gl.LEQUAL);
    this.shadowFbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.shadowFbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.TEXTURE_2D, this.shadowTex, 0);
    gl.drawBuffers([gl.NONE]);
    gl.readBuffer(gl.NONE);

    // Persistent Planar Mirror 512x512 RGBA8 + Depth FBO (allocated ONCE!)
    this.mirrorTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.mirrorTex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA8, MIRROR_SIZE, MIRROR_SIZE, 0, gl.RGBA, gl.UNSIGNED_BYTE, null);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    this.mirrorDepthRb = gl.createRenderbuffer();
    gl.bindRenderbuffer(gl.RENDERBUFFER, this.mirrorDepthRb);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, MIRROR_SIZE, MIRROR_SIZE);
    this.mirrorFbo = gl.createFramebuffer();
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.mirrorFbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.mirrorTex, 0);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, this.mirrorDepthRb);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);

    // Pre-sized dynamic UBOs (reused via `bufferSubData`, ZERO per-frame alloc!)
    const mkUbo = (cap) => {
      const b = gl.createBuffer();
      gl.bindBuffer(gl.UNIFORM_BUFFER, b);
      gl.bufferData(gl.UNIFORM_BUFFER, cap, gl.DYNAMIC_DRAW);
      return b;
    };
    this.camUboCap = 288; this.camUbo = mkUbo(this.camUboCap);
    this.skyUboCap = 176; this.skyUbo = mkUbo(this.skyUboCap);
    this.shadowUboCap = 96; this.shadowUbo = mkUbo(this.shadowUboCap);
    this.lightsUbo = mkUbo(512);
    this.matUbo = gl.createBuffer();
    this.matUboCap = 0;
    this.drawUboCap = 65536; this.drawUbo = mkUbo(this.drawUboCap);

    // Bone palette RGBA32F texture
    this.boneTex = gl.createTexture();
    this.boneTexCap = 0;
    gl.bindTexture(gl.TEXTURE_2D, this.boneTex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.NEAREST);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);

    this.whiteTex = gl.createTexture();
    gl.bindTexture(gl.TEXTURE_2D, this.whiteTex);
    gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, 1, 1, 0, gl.RGBA, gl.UNSIGNED_BYTE, new Uint8Array([255, 255, 255, 255]));
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);

    this.skyVao = gl.createVertexArray();

    // Particle VAO/VBO/IBO (36B stride, updated via `bufferSubData`)
    this.partVao = gl.createVertexArray();
    this.partVbo = gl.createBuffer();
    this.partVboCap = 32768;
    this.partIbo = gl.createBuffer();
    this.partIboCap = 8192;
    gl.bindVertexArray(this.partVao);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.partVbo);
    gl.bufferData(gl.ARRAY_BUFFER, this.partVboCap, gl.DYNAMIC_DRAW);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, this.partIbo);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, this.partIboCap, gl.DYNAMIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 36, 0);
    gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 2, gl.FLOAT, false, 36, 12);
    gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 4, gl.FLOAT, false, 36, 20);
    gl.bindVertexArray(null);

    // Line VAO/VBO
    this.lineVao = gl.createVertexArray();
    this.lineVbo = gl.createBuffer();
    this.lineVboCap = 8192;
    gl.bindVertexArray(this.lineVao);
    gl.bindBuffer(gl.ARRAY_BUFFER, this.lineVbo);
    gl.bufferData(gl.ARRAY_BUFFER, this.lineVboCap, gl.DYNAMIC_DRAW);
    gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 28, 0);
    gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 4, gl.FLOAT, false, 28, 12);
    gl.bindVertexArray(null);

    this.syncedEpoch = -1;
    this.syncedResetEpoch = -1;
    this.meshes = [];
    this.textures = [];
  }

  static create(canvas) {
    const gl = canvas.getContext("webgl2", { antialias: true, alpha: false, depth: true, powerPreference: "high-performance" });
    if (!gl) return null;
    return new WebGl2Renderer(canvas, gl);
  }

  syncStaticAssets(wasm, epoch) {
    const gl = this.gl;
    const ex = wasm.ex;
    const resetEpoch = typeof ex.nexus_reset_epoch === "function" ? ex.nexus_reset_epoch() : 0;
    const didReset = this.syncedResetEpoch !== -1 && resetEpoch !== this.syncedResetEpoch;
    if (epoch !== this.syncedEpoch || didReset) {
      const meshCount = ex.nexus_mesh_count();
      if (didReset || meshCount < this.meshes.length) {
        for (const m of this.meshes) {
          if (m) { gl.deleteVertexArray(m.vao); gl.deleteBuffer(m.vb); gl.deleteBuffer(m.ib); }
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
        gl.bindBuffer(gl.ARRAY_BUFFER, vb); gl.bufferData(gl.ARRAY_BUFFER, vbData, gl.STATIC_DRAW);
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, ibData, gl.STATIC_DRAW);
        gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 72, 0);
        gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 72, 12);
        gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 72, 24);
        gl.enableVertexAttribArray(3); gl.vertexAttribPointer(3, 4, gl.FLOAT, false, 72, 32);
        gl.enableVertexAttribArray(4); gl.vertexAttribIPointer(4, 4, gl.UNSIGNED_SHORT, 72, 48);
        gl.enableVertexAttribArray(5); gl.vertexAttribPointer(5, 4, gl.FLOAT, false, 72, 56);
        gl.bindVertexArray(null);
        this.meshes.push({ vao, vb, ib, indexCount });
      }

      const texCount = ex.nexus_texture_count();
      if (didReset || texCount < this.textures.length) {
        for (const t of this.textures) { if (t) gl.deleteTexture(t.tex); }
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
        this.textures.push({ tex, w: tw, h: th });
      }

      const matsBytes = wasm.viewU8(ex.nexus_materials_ptr(), ex.nexus_materials_len());
      if (matsBytes.byteLength > 0) {
        gl.bindBuffer(gl.UNIFORM_BUFFER, this.matUbo);
        gl.bufferData(gl.UNIFORM_BUFFER, matsBytes, gl.DYNAMIC_DRAW);
        this.matUboCap = matsBytes.byteLength;
      }
      this.syncedEpoch = epoch;
      this.syncedResetEpoch = resetEpoch;
    }

    if (ex.nexus_materials_dirty()) {
      const matsBytes = wasm.viewU8(ex.nexus_materials_ptr(), ex.nexus_materials_len());
      if (matsBytes.byteLength > 0 && matsBytes.byteLength <= this.matUboCap) {
        gl.bindBuffer(gl.UNIFORM_BUFFER, this.matUbo);
        gl.bufferSubData(gl.UNIFORM_BUFFER, 0, matsBytes);
      }
    }

    // Dirty-tracked in-place `texSubImage2D` for 3D UI screens
    const dirtyCnt = ex.nexus_dirty_tex_count();
    if (dirtyCnt > 0) {
      gl.activeTexture(gl.TEXTURE0);
      gl.pixelStorei(gl.UNPACK_ALIGNMENT, 1);
      for (let d = 0; d < dirtyCnt; d++) {
        const tid = ex.nexus_dirty_tex_id(d);
        if (tid >= 0 && tid < this.textures.length && this.textures[tid]) {
          const t = this.textures[tid];
          const tw = ex.nexus_texture_width(tid);
          const th = ex.nexus_texture_height(tid);
          const pixels = wasm.viewU8(ex.nexus_texture_ptr(tid), ex.nexus_texture_len(tid));
          if (tw === t.w && th === t.h && pixels.byteLength >= tw * th * 4) {
            gl.bindTexture(gl.TEXTURE_2D, t.tex);
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, tw, th, gl.RGBA, gl.UNSIGNED_BYTE, pixels);
            gl.generateMipmap(gl.TEXTURE_2D);
          }
        }
      }
      ex.nexus_clear_dirty_textures();
    }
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

  drawSceneMeshes(packets, packetCount, mirrorActive, isMirrorPass) {
    const gl = this.gl;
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
      const matFlags = packets[base + 10];
      const isMirrorMat = (matFlags & MAT_MIRROR_FLAG) !== 0;
      if (isMirrorPass && isMirrorMat) continue;

      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;

      const wantCull = isMirrorPass || doubleSided ? 0 : 1;
      if (wantCull !== lastCull) {
        if (wantCull) gl.enable(gl.CULL_FACE);
        else gl.disable(gl.CULL_FACE);
        lastCull = wantCull;
      }

      const texObj = isMirrorMat && mirrorActive
        ? this.mirrorTex
        : (hasTex && texId < this.textures.length && this.textures[texId] ? this.textures[texId].tex : this.whiteTex);
      if (texObj !== lastTex) {
        gl.bindTexture(gl.TEXTURE_2D, texObj);
        lastTex = texObj;
      }

      gl.bindBufferRange(gl.UNIFORM_BUFFER, 1, this.matUbo, matOff, UNIFORM_STRIDE);
      gl.bindBufferRange(gl.UNIFORM_BUFFER, 2, this.drawUbo, drawOff, UNIFORM_STRIDE);
      gl.bindVertexArray(mesh.vao);
      gl.drawElements(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0);
    }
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
    const shadowBytes = wasm.viewU8(ex.nexus_shadow_uniforms_ptr(), ex.nexus_shadow_uniforms_len());
    const mirrorActive = ex.nexus_mirror_active() !== 0;
    const mCamBytes = wasm.viewU8(ex.nexus_mirror_camera_ptr(), ex.nexus_mirror_camera_len());
    const mSkyBytes = wasm.viewU8(ex.nexus_mirror_sky_ptr(), ex.nexus_mirror_sky_len());
    const lightsBytes = wasm.viewU8(ex.nexus_lights_ptr(), ex.nexus_lights_len());
    const bonesPtr = ex.nexus_bones_ptr();
    const bonesLen = ex.nexus_bones_len();
    const drawsBytes = wasm.viewU8(ex.nexus_draws_ptr(), ex.nexus_draws_len());
    const linesBytes = wasm.viewU8(ex.nexus_lines_ptr(), ex.nexus_lines_len());
    const lineVerts = ex.nexus_line_vertex_count();
    const partIdxCount = ex.nexus_particle_index_count();
    const partVbBytes = wasm.viewU8(ex.nexus_particle_verts_ptr(), ex.nexus_particle_verts_len());
    const partIbBytes = wasm.viewU8(ex.nexus_particle_indices_ptr(), ex.nexus_particle_indices_len());
    const packetCount = ex.nexus_packet_count();
    const packets = wasm.viewU32(ex.nexus_packets_ptr(), packetCount * PACKET_WORDS);

    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.shadowUbo, shadowBytes, "shadowUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 5, this.shadowUbo);

    if (lightsBytes.byteLength > 0) {
      const clampedLen = Math.min(512, lightsBytes.byteLength);
      gl.bindBuffer(gl.UNIFORM_BUFFER, this.lightsUbo);
      gl.bufferSubData(gl.UNIFORM_BUFFER, 0, lightsBytes.subarray(0, clampedLen));
    }
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 4, this.lightsUbo);
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.drawUbo, drawsBytes, "drawUboCap");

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

    // PASS 1: 1024x1024 Directional Shadow Map Depth Pass
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.shadowFbo);
    gl.viewport(0, 0, SHADOW_SIZE, SHADOW_SIZE);
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LESS);
    gl.depthMask(true);
    gl.disable(gl.CULL_FACE);
    gl.enable(gl.POLYGON_OFFSET_FILL);
    gl.polygonOffset(1.5, 2.0);
    gl.clear(gl.DEPTH_BUFFER_BIT);
    gl.useProgram(this.shadowProg);
    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const matFlags = packets[base + 10];
      if ((matFlags & MAT_MIRROR_FLAG) !== 0) continue;
      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;
      gl.bindBufferRange(gl.UNIFORM_BUFFER, 2, this.drawUbo, drawOff, UNIFORM_STRIDE);
      gl.bindVertexArray(mesh.vao);
      gl.drawElements(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0);
    }
    gl.disable(gl.POLYGON_OFFSET_FILL);

    // Bind shadow map on TEXTURE2 for Mirror & Main passes
    gl.activeTexture(gl.TEXTURE2);
    gl.bindTexture(gl.TEXTURE_2D, this.shadowTex);

    // PASS 2: 512x512 Planar Avatar Mirror Pass
    if (mirrorActive && mCamBytes.byteLength > 0) {
      this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.camUbo, mCamBytes, "camUboCap");
      gl.bindBufferBase(gl.UNIFORM_BUFFER, 0, this.camUbo);
      this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.skyUbo, mSkyBytes, "skyUboCap");
      gl.bindBufferBase(gl.UNIFORM_BUFFER, 3, this.skyUbo);

      gl.bindFramebuffer(gl.FRAMEBUFFER, this.mirrorFbo);
      gl.viewport(0, 0, MIRROR_SIZE, MIRROR_SIZE);
      gl.clearColor(0.14, 0.22, 0.36, 1.0);
      gl.clearDepth(1.0);
      gl.depthMask(true);
      gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

      gl.disable(gl.CULL_FACE);
      gl.depthFunc(gl.LEQUAL);
      gl.depthMask(false);
      gl.useProgram(this.skyProg);
      gl.bindVertexArray(this.skyVao);
      gl.drawArrays(gl.TRIANGLES, 0, 3);

      gl.depthMask(true);
      gl.depthFunc(gl.LESS);
      this.drawSceneMeshes(packets, packetCount, false, true);
    }

    // PASS 3: Main Scene Pass
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.camUbo, camBytes, "camUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 0, this.camUbo);
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.skyUbo, skyBytes, "skyUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 3, this.skyUbo);

    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    gl.viewport(0, 0, w, h);
    gl.clearColor(0.12, 0.22, 0.42, 1.0);
    gl.clearDepth(1.0);
    gl.depthMask(true);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

    // Sky dome
    gl.disable(gl.CULL_FACE);
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.depthMask(false);
    gl.useProgram(this.skyProg);
    gl.bindVertexArray(this.skyVao);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // Scene meshes (with shadows, mirror reflection, water sheen, emissive, fog, ACES)
    gl.depthMask(true);
    gl.depthFunc(gl.LESS);
    gl.frontFace(gl.CCW);
    gl.cullFace(gl.BACK);
    this.drawSceneMeshes(packets, packetCount, mirrorActive, false);

    // PASS 4: Additive GPU Particle Billboards
    if (partIdxCount > 0 && partVbBytes.byteLength > 0 && partIbBytes.byteLength > 0) {
      gl.enable(gl.BLEND);
      gl.blendFunc(gl.SRC_ALPHA, gl.ONE);
      gl.disable(gl.CULL_FACE);
      gl.depthMask(false);
      gl.depthFunc(gl.LEQUAL);
      gl.useProgram(this.partProg);
      const ptid = ex.nexus_particle_tex_id();
      gl.activeTexture(gl.TEXTURE0);
      gl.bindTexture(
        gl.TEXTURE_2D,
        ptid >= 0 && ptid < this.textures.length && this.textures[ptid] ? this.textures[ptid].tex : this.whiteTex
      );
      gl.bindVertexArray(this.partVao);
      this.uploadDynamicBuf(gl.ARRAY_BUFFER, this.partVbo, partVbBytes, "partVboCap");
      this.uploadDynamicBuf(gl.ELEMENT_ARRAY_BUFFER, this.partIbo, partIbBytes, "partIboCap");
      gl.drawElements(gl.TRIANGLES, partIdxCount, gl.UNSIGNED_INT, 0);
      gl.disable(gl.BLEND);
      gl.depthMask(true);
    }

    // PASS 5: Tool lasers & debug lines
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
// Fallback #2: Software Rasterizer (Canvas 2D)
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
// WebAudio Spatial 3D Audio & Opt-in Mic Lip-Sync
// =========================================================================

class NexusAudio {
  constructor() {
    this.ctx = null;
    this.micStream = null;
    this.analyser = null;
    this.pcmBuf = new Float32Array(512);
    this.micActive = false;
  }

  ensureContext() {
    if (this.ctx) {
      if (this.ctx.state === "suspended") this.ctx.resume().catch(() => {});
      return this.ctx;
    }
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    if (!AudioCtx) return null;
    this.ctx = new AudioCtx();
    return this.ctx;
  }

  updateListener(pos) {
    if (!this.ctx || !pos) return;
    const l = this.ctx.listener;
    if (l.positionX) {
      l.positionX.value = pos[0];
      l.positionY.value = pos[1] + 1.5;
      l.positionZ.value = pos[2];
    }
  }

  playSpatialTone(tone) {
    const ctx = this.ensureContext();
    if (!ctx) return;
    const now = ctx.currentTime;
    const osc = ctx.createOscillator();
    const gain = ctx.createGain();
    const panner = ctx.createPanner();
    panner.panningModel = "HRTF";
    panner.distanceModel = "inverse";
    panner.refDistance = 1.5;
    panner.maxDistance = 24;
    if (panner.positionX && tone.p) {
      panner.positionX.value = tone.p[0];
      panner.positionY.value = tone.p[1];
      panner.positionZ.value = tone.p[2];
    }
    osc.type = "triangle";
    osc.frequency.setValueAtTime(Math.max(80, Math.min(3500, tone.f || 440)), now);
    const vol = Math.max(0.01, Math.min(0.4, (tone.v || 0.3) * 0.45));
    const dur = Math.max(0.04, Math.min(1.0, tone.d || 0.12));
    gain.gain.setValueAtTime(0.001, now);
    gain.gain.exponentialRampToValueAtTime(vol, now + 0.015);
    gain.gain.exponentialRampToValueAtTime(0.0005, now + dur);
    osc.connect(gain);
    gain.connect(panner);
    panner.connect(ctx.destination);
    osc.start(now);
    osc.stop(now + dur + 0.02);
  }

  async toggleMic() {
    if (this.micActive) {
      if (this.micStream) {
        for (const t of this.micStream.getTracks()) t.stop();
        this.micStream = null;
      }
      this.analyser = null;
      this.micActive = false;
      return false;
    }
    if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
      throw new Error("Microphone API unavailable in this browser");
    }
    const ctx = this.ensureContext();
    const stream = await navigator.mediaDevices.getUserMedia({ audio: true });
    const src = ctx.createMediaStreamSource(stream);
    const analyser = ctx.createAnalyser();
    analyser.fftSize = 1024;
    src.connect(analyser);
    this.micStream = stream;
    this.analyser = analyser;
    this.micActive = true;
    return true;
  }

  sampleIntoWasm(wasm) {
    if (!this.micActive || !this.analyser || !this.ctx) return;
    this.analyser.getFloatTimeDomainData(this.pcmBuf);
    wasm.pushMicPcm(this.pcmBuf, this.ctx.sampleRate);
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
  const hudCam = document.getElementById("hud-cam");
  const btnCopyRoom = document.getElementById("btn-copy-room");
  const hudAvatarLabel = document.getElementById("hud-avatar-label");
  const statusDot = document.getElementById("status-dot");
  const btnMenu = document.getElementById("btn-menu");
  const menuDrawer = document.getElementById("menu-drawer");
  const btnInspectorTop = document.getElementById("btn-inspector-top");
  const inspectorDrawer = document.getElementById("inspector-drawer");
  const inspSlotSelect = document.getElementById("insp-slot-select");
  const inspFuel = document.getElementById("insp-fuel");
  const scriptSourceEl = document.getElementById("script-source");
  const scriptStatusEl = document.getElementById("script-status");
  const btnReloadScript = document.getElementById("btn-reload-script");
  const presetSelect = document.getElementById("vrm-preset");
  const btnUploadVrm = document.getElementById("btn-upload-vrm");
  const fileInput = document.getElementById("vrm-file-input");
  const btnMirror = document.getElementById("btn-mirror");
  const btnProp = document.getElementById("btn-prop");
  const btnBot = document.getElementById("btn-bot");
  const btnDebug = document.getElementById("btn-debug");
  const btnReset = document.getElementById("btn-reset");
  const relayUrlInput = document.getElementById("relay-url");
  const btnRelay = document.getElementById("btn-relay");
  const btnShareRoom = document.getElementById("btn-share-room");
  const relayStatus = document.getElementById("relay-status");
  const drawerTris = document.getElementById("drawer-tris");
  const statBodies = document.getElementById("stat-bodies");
  const statScripts = document.getElementById("stat-scripts");
  const statPeers = document.getElementById("stat-peers");
  const statStep = document.getElementById("stat-step");
  const btnMic = document.getElementById("btn-mic");
  const toastEl = document.getElementById("toast");
  const dropOverlay = document.getElementById("drop-overlay");
  const crosshairEl = document.getElementById("crosshair");

  const toolBtns = Array.from(document.querySelectorAll("[data-tool]"));
  const emoteBtns = Array.from(document.querySelectorAll("[data-emote]"));
  const todBtns = Array.from(document.querySelectorAll("[data-tod]"));
  const shapeBtns = Array.from(document.querySelectorAll("[data-shape]"));
  const presetChips = Array.from(document.querySelectorAll("[data-preset]"));

  const audio = new NexusAudio();
  let toastTimer = null;
  function showToast(msg) {
    toastEl.textContent = msg;
    toastEl.classList.add("show");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toastEl.classList.remove("show"), 2400);
  }

  function setMenuOpen(open) {
    menuDrawer.hidden = !open;
    btnMenu.setAttribute("aria-expanded", open ? "true" : "false");
    if (open) { inspectorDrawer.hidden = true; btnInspectorTop.classList.remove("active"); }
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

  // Parse `?room=<slug>` from URL
  const urlParams = new URLSearchParams(window.location.search);
  const initialRoom = urlParams.get("room") || "sanctuary-01";
  wasm.setRoom(initialRoom);

  // 2. Select best GPU renderer: WebGPU -> WebGL2 -> SW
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
  hudBackend.className = "hud-badge " + (renderer.kind === "WebGPU" ? "webgpu" : renderer.kind === "WebGL2" ? "webgl2" : "sw");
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
  if (typeof ResizeObserver !== "undefined") new ResizeObserver(syncCanvasSize).observe(canvas);
  window.addEventListener("resize", syncCanvasSize);

  // 4. Inspector & Live Glorious Script Drawer helpers
  let lastSelectedSlotId = -1;
  function refreshInspectorUi(forceText) {
    const data = wasm.inspectorJson();
    if (!data) return;
    inspSlotSelect.innerHTML = "";
    for (const s of data.slots || []) {
      const opt = document.createElement("option");
      opt.value = String(s.id);
      opt.textContent = s.script ? `${s.name} [${s.script}]` : s.name;
      if (s.id === data.selectedId) opt.selected = true;
      inspSlotSelect.appendChild(opt);
    }
    inspFuel.textContent = `Fuel ${data.fuel || 0}`;
    if (forceText || data.selectedId !== lastSelectedSlotId) {
      scriptSourceEl.value = data.source || "";
      lastSelectedSlotId = data.selectedId;
    }
    if (data.error) {
      scriptStatusEl.textContent = data.error;
      scriptStatusEl.className = "script-status err";
    } else {
      scriptStatusEl.textContent = `OK • Slot #${data.selectedId} (${data.name})`;
      scriptStatusEl.className = "script-status";
    }
  }

  function setInspectorOpen(open) {
    inspectorDrawer.hidden = !open;
    btnInspectorTop.classList.toggle("active", open);
    if (open) {
      setMenuOpen(false);
      refreshInspectorUi(true);
    }
  }
  btnInspectorTop.addEventListener("click", (e) => {
    e.stopPropagation();
    setInspectorOpen(inspectorDrawer.hidden);
  });

  function hotReloadScript() {
    const res = wasm.reloadScript(scriptSourceEl.value);
    if (res.ok) {
      scriptStatusEl.textContent = `Hot-reloaded! (${res.preserved || 0} state vars preserved)`;
      scriptStatusEl.className = "script-status";
      showToast("Glorious script hot-reloaded");
    } else {
      scriptStatusEl.textContent = res.error || "Compile error";
      scriptStatusEl.className = "script-status err";
    }
  }
  btnReloadScript.addEventListener("click", hotReloadScript);
  scriptSourceEl.addEventListener("keydown", (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key === "Enter") {
      e.preventDefault();
      hotReloadScript();
    }
  });
  inspSlotSelect.addEventListener("change", () => {
    wasm.selectSlot(Number(inspSlotSelect.value));
    refreshInspectorUi(true);
  });
  for (const chip of presetChips) {
    chip.addEventListener("click", () => {
      const name = chip.dataset.preset;
      if (wasm.applyScriptPreset(name)) {
        refreshInspectorUi(true);
        showToast(`Applied ${name} script`);
      }
    });
  }

  // 5. Tools, Emotes, Atmosphere, Room Sharing & Mic Lip-Sync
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
  let activeRoomSlug = initialRoom;
  const presetCache = new Map();

  function selectToolUi(id) {
    wasm.setTool(id);
    toolBtns.forEach((b) => b.classList.toggle("active", Number(b.dataset.tool) === id));
    const colors = ["#ffffff", "#38bdf8", "#4ade80", "#c084fc"];
    crosshairEl.style.background = colors[id] || "#ffffff";
    if (id === 1 && inspectorDrawer.hidden) setInspectorOpen(true);
  }
  toolBtns.forEach((b) => b.addEventListener("click", () => selectToolUi(Number(b.dataset.tool))));
  emoteBtns.forEach((b) => b.addEventListener("click", () => {
    const id = Number(b.dataset.emote);
    wasm.setEmote(id);
    emoteBtns.forEach((eb) => eb.classList.toggle("active", id !== 0 && Number(eb.dataset.emote) === id));
  }));
  todBtns.forEach((b) => b.addEventListener("click", () => {
    const id = Number(b.dataset.tod);
    wasm.setTimeOfDay(id);
    todBtns.forEach((tb) => tb.classList.toggle("active", Number(tb.dataset.tod) === id));
  }));
  shapeBtns.forEach((b) => b.addEventListener("click", () => {
    const id = Number(b.dataset.shape);
    wasm.setToolgunShape(id);
    shapeBtns.forEach((sb) => sb.classList.toggle("active", Number(sb.dataset.shape) === id));
  }));
  btnMirror.addEventListener("click", () => wasm.toggleMirror());

  function copyRoomLink() {
    const url = new URL(window.location.href);
    url.searchParams.set("room", activeRoomSlug);
    window.history.replaceState({}, "", url.toString());
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(url.toString()).then(
        () => showToast(`Copied invite link: ?room=${activeRoomSlug}`),
        () => showToast(`Room URL: ?room=${activeRoomSlug}`)
      );
    } else {
      showToast(`Room: ?room=${activeRoomSlug}`);
    }
  }
  btnCopyRoom.addEventListener("click", copyRoomLink);
  btnShareRoom.addEventListener("click", copyRoomLink);

  btnMic.addEventListener("click", async () => {
    try {
      const on = await audio.toggleMic();
      btnMic.textContent = on ? "Mic: Live" : "Mic: Off";
      btnMic.classList.toggle("mic-on", on);
      showToast(on ? "Voice lip-sync active" : "Microphone muted");
    } catch (err) {
      showToast(`Mic error: ${err.message}`);
    }
  });

  async function applyPreset(key) {
    if (key === "builtin") {
      const ep = wasm.loadLocalVrm(null);
      if (ep > 0) { currentEpoch = ep; statusDot.className = "menu-avatar-dot"; showToast("Equipped Built-in VRM 1.0"); }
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
        presetSelect.value = key;
        statusDot.className = "menu-avatar-dot";
        showToast(`Equipped ${key.replace(/\.vrm$/i, "")}`);
      } else {
        statusDot.className = "menu-avatar-dot err";
        showToast(`Failed to parse ${key}`);
      }
    } else {
      statusDot.className = "menu-avatar-dot";
      showToast(`Using fallback VRM (${key} offline)`);
    }
  }

  async function handleAssetFile(file) {
    if (!file) return;
    const ab = await file.arrayBuffer();
    const bytes = new Uint8Array(ab);
    const lower = file.name.toLowerCase();
    if (lower.endsWith(".glb")) {
      const ep = wasm.loadGlbProp(bytes, file.name.replace(/\.glb$/i, ""));
      if (ep > 0) {
        currentEpoch = ep;
        showToast(`Spawned .glb prop: ${file.name}`);
      } else {
        showToast(`Failed to parse .glb: ${file.name}`);
      }
      return;
    }
    hudAvatarLabel.textContent = "Parsing…";
    statusDot.className = "menu-avatar-dot loading";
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
      if (e.code === "Digit1") selectToolUi(0);
      else if (e.code === "Digit2") selectToolUi(1);
      else if (e.code === "Digit3") selectToolUi(2);
      else if (e.code === "Digit4") selectToolUi(3);
      else if (e.code === "Digit5") wasm.setEmote(1);
      else if (e.code === "Digit6") wasm.setEmote(2);
      else if (e.code === "Digit7") wasm.setEmote(3);
      else if (e.code === "Digit8") wasm.setEmote(4);
      else if (e.code === "Digit9") wasm.setEmote(5);
      else if (e.code === "Digit0") wasm.setEmote(0);
      else if (e.code === "KeyE") pendingActions |= ACT_INTERACT;
      else if (e.code === "KeyI") setInspectorOpen(inspectorDrawer.hidden);
      else if (e.code === "KeyP") pendingActions |= ACT_SPAWN_PROP;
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
  window.addEventListener("blur", () => { heldKeys = 0; dragging = false; });

  canvas.addEventListener("mousedown", (e) => {
    audio.ensureContext();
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
      pendingActions |= ACT_THROW;
      if (canvas.requestPointerLock) {
        try { canvas.requestPointerLock(); } catch (_err) {}
      }
    }
    dragging = false;
  });

  window.addEventListener("mousemove", (e) => {
    if (document.pointerLockElement === canvas) {
      accumDx += e.movementX || 0;
      accumDy += e.movementY || 0;
    } else if (dragging) {
      const dx = e.clientX - lastX;
      const dy = e.clientY - lastY;
      if (Math.abs(dx) > 2 || Math.abs(dy) > 2) dragMoved = true;
      accumDx += dx * 1.35;
      accumDy += dy * 1.35;
      lastX = e.clientX;
      lastY = e.clientY;
    }
  });

  document.addEventListener("pointerlockchange", () => {
    document.body.classList.toggle("pointer-locked", document.pointerLockElement === canvas);
  });

  canvas.addEventListener("wheel", (e) => {
    e.preventDefault();
    accumScroll += e.deltaY > 0 ? -1 : 1;
  }, { passive: false });

  presetSelect.addEventListener("change", () => applyPreset(presetSelect.value));
  btnUploadVrm.addEventListener("click", () => fileInput.click());
  fileInput.addEventListener("change", () => {
    if (fileInput.files && fileInput.files[0]) handleAssetFile(fileInput.files[0]);
    fileInput.value = "";
  });

  // Full-window `.vrm` & `.glb` drag-and-drop
  let dragDepth = 0;
  window.addEventListener("dragenter", (e) => {
    e.preventDefault();
    dragDepth++;
    dropOverlay.classList.add("active");
  });
  window.addEventListener("dragover", (e) => { e.preventDefault(); });
  window.addEventListener("dragleave", () => {
    dragDepth = Math.max(0, dragDepth - 1);
    if (dragDepth === 0) dropOverlay.classList.remove("active");
  });
  window.addEventListener("drop", (e) => {
    e.preventDefault();
    dragDepth = 0;
    dropOverlay.classList.remove("active");
    if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0]) {
      handleAssetFile(e.dataTransfer.files[0]);
    }
  });

  btnProp.addEventListener("click", () => { pendingActions |= ACT_SPAWN_PROP; });
  btnBot.addEventListener("click", () => { pendingActions |= ACT_TOGGLE_BOT; });
  btnDebug.addEventListener("click", () => { pendingActions |= ACT_CYCLE_DEBUG; });
  btnReset.addEventListener("click", () => {
    currentEpoch = wasm.reset();
    showToast("Home World reset");
  });

  btnRelay.addEventListener("click", () => {
    if (relayWs && relayWs.readyState <= 1) {
      relayWs.close();
      relayWs = null;
      relayStatus.textContent = "Local P2P";
      btnRelay.textContent = "Connect Relay";
      return;
    }
    const url = relayUrlInput.value.trim();
    if (!url) return;
    try {
      relayStatus.textContent = "Connecting…";
      relayWs = new WebSocket(url);
      relayWs.binaryType = "arraybuffer";
      relayWs.onopen = () => {
        relayStatus.textContent = `Connected (${activeRoomSlug})`;
        btnRelay.textContent = "Disconnect";
        showToast("Connected to Iroh Relay");
      };
      relayWs.onmessage = (ev) => {
        if (ev.data instanceof ArrayBuffer) wasm.pushRelayRx(new Uint8Array(ev.data));
      };
      relayWs.onerror = () => { relayStatus.textContent = "Local P2P"; btnRelay.textContent = "Connect Relay"; };
      relayWs.onclose = () => { relayStatus.textContent = "Local P2P"; btnRelay.textContent = "Connect Relay"; };
    } catch (_err) {
      relayStatus.textContent = "Local P2P";
    }
  });

  // Load default CC0 avatars asynchronously in background
  Promise.all([
    applyPreset("polydancer.vrm"),
    fetchPresetBytes("polybot.vrm").then((bytes) => {
      if (bytes) {
        presetCache.set("polybot.vrm", bytes);
        const ep = wasm.loadBotVrm(bytes);
        if (ep > 0) currentEpoch = ep;
      }
    })
  ]);

  // 6. Locked 60 FPS `requestAnimationFrame` Render Loop (Zero per-frame allocations)
  let lastTs = performance.now();
  let fpsAccum = 0;
  let fpsFrames = 0;
  let hudTick = 0;
  let stepMsSmooth = 0;
  let lastStatusSeen = "";

  function frame(now) {
    const dt = Math.min(0.05, Math.max(0.001, (now - lastTs) / 1000));
    lastTs = now;

    audio.sampleIntoWasm(wasm);

    const dx = accumDx;
    const dy = accumDy;
    const wheel = accumScroll;
    const acts = pendingActions;
    accumDx = 0;
    accumDy = 0;
    accumScroll = 0;
    pendingActions = 0;

    const t0 = performance.now();
    currentEpoch = wasm.step(dt, heldKeys, dx, dy, wheel, acts);
    const stepMs = performance.now() - t0;
    stepMsSmooth = stepMsSmooth * 0.9 + stepMs * 0.1;

    renderer.render(wasm, currentEpoch);

    if (relayWs && relayWs.readyState === WebSocket.OPEN) {
      const tx = wasm.relayTxBytes();
      if (tx.byteLength > 0) relayWs.send(tx.slice());
    }

    fpsAccum += dt;
    fpsFrames++;
    if (fpsAccum >= 0.4) {
      hudFps.textContent = `${Math.round(fpsFrames / fpsAccum)} FPS`;
      fpsAccum = 0;
      fpsFrames = 0;
    }

    hudTick++;
    const needEventCheck = acts !== 0 || (hudTick & 7) === 0;
    if (needEventCheck) {
      const hud = wasm.hudJson();
      if (hud) {
        activeRoomSlug = hud.room || activeRoomSlug;
        btnCopyRoom.textContent = `?room=${activeRoomSlug}`;
        hudCam.textContent = hud.firstPerson ? "1P" : "3P";
        hudAvatarLabel.textContent = hud.vrmName;
        drawerTris.textContent = `${hud.vrmTris} tris`;
        statBodies.textContent = `B:${hud.bodies} J:${hud.joints}`;
        statScripts.textContent = `S:${hud.scripts} P:${hud.particles}`;
        statPeers.textContent = `Peers:${hud.peers}`;
        statStep.textContent = `${stepMsSmooth.toFixed(1)} ms`;
        btnMirror.textContent = hud.mirror ? "Mirror: ON" : "Mirror: OFF";
        btnMirror.classList.toggle("active", !!hud.mirror);
        todBtns.forEach((tb) => tb.classList.toggle("active", Number(tb.dataset.tod) === hud.todId));
        toolBtns.forEach((b) => b.classList.toggle("active", Number(b.dataset.tool) === hud.toolId));

        if (hud.avatarRequest) {
          applyPreset(hud.avatarRequest);
        }
        if (hud.tones && hud.tones.length > 0) {
          audio.updateListener(hud.pos);
          for (const tn of hud.tones) audio.playSpatialTone(tn);
        }
        if (hud.status && hud.status !== lastStatusSeen && acts !== 0) {
          lastStatusSeen = hud.status;
          showToast(hud.status);
        }
        if (!inspectorDrawer.hidden && hud.selectedSlot !== lastSelectedSlotId) {
          refreshInspectorUi(false);
        }
      }
    }

    requestAnimationFrame(frame);
  }

  requestAnimationFrame(frame);
}

bootBrowserApp();
