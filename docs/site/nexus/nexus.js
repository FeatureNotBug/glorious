// Nexus Home 3D Web Host (`docs/site/nexus/nexus.js`):
// Persistent WebAssembly C-ABI host + Full WebGPU Renderer (Shadow Map + 3x3 PCF,
// Planar Avatar Mirror, Procedural Sky/Sun/Clouds/Fog, Soft Bloom + ACES, Additive GPU
// Particles, Dirty 3D UI Textures) + Full WebGL2 Parity Renderer + SW Fallback.
//
// Zero-leak 60 FPS architecture:
//   - `nexus_web.wasm` is instantiated ONCE; `WebState` lives persistently on the WASM heap.
//   - Zero per-frame GL/GPU resource creation (`bufferSubData`/`texSubImage2D`/`writeBuffer`/
//     `writeTexture` ONLY — all shadow/mirror/bloom FBOs & textures are allocated once!).

import { startXrStereoSession } from "./xr_stereo.js";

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
export const KEY_ROT_LEFT = 8192;
export const KEY_ROT_RIGHT = 16384;
export const KEY_PRIMARY_HELD = 32768;

const PACKET_WORDS = 11;
const UNIFORM_STRIDE = 256;
const MAT_MIRROR_FLAG = 2;
const MAT_WATER_FLAG = 4;
const MAT_DOUBLE_SIDED_FLAG = 128;
const MAT_ALPHA_BLEND_FLAG = 512;
const MAT_HIDE_IN_MAIN_FLAG = 1024;
const SHADOW_SIZE = 1024;
const MIRROR_SIZE = 1024;

export const DEFAULT_PUBLIC_IROH_RELAYS = [
  "wss://use1-1.relay.n0.iroh.link/relay",
  "wss://usw1-1.relay.n0.iroh.link/relay",
  "wss://euc1-1.relay.n0.iroh.link/relay",
  "wss://aps1-1.relay.n0.iroh.link/relay"
];
const IROH_SUBPROTOCOLS = ["iroh-relay-v3", "iroh-relay-v2", "iroh-relay-v1"];
const INV_STORAGE_KEY = "nexus_personal_inventory_v1";
const PROFILE_STORAGE_KEY = "nexus.profile.v1";
const FRIENDS_STORAGE_KEY = "nexus.friends.v1";
const QUALITY_STORAGE_KEY = "nexus.quality.v1";

const CC0_PRESETS = {
  "vita.vrm": {
    localUrl: "./assets/vita.vrm",
    fallbackUrl: "https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/Vita.vrm"
  },
  "shino.vrm": {
    localUrl: "./assets/shino.vrm",
    fallbackUrl: "https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/Sendagaya_Shino.vrm"
  },
  "kai.vrm": {
    localUrl: "./assets/kai.vrm",
    fallbackUrl: "https://raw.githubusercontent.com/madjin/vrm-samples/master/vroid/beta/HairSample_Male.vrm"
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
    this.voiceTxPtr = 0;
    this.voiceTxCap = 0;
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
  setEmote(id) { this.ex.nexus_set_emote(id | 0); }
  toggleMirror() { this.ex.nexus_toggle_mirror(); }
  setRoom(slug) { this.withUtf8(slug || "lobby", (p, n) => this.ex.nexus_set_room(p, n)); }
  setAvatarPresetId(id) {
    if (typeof this.ex.nexus_set_avatar_preset_id === "function") this.ex.nexus_set_avatar_preset_id(id | 0);
  }

  applyScriptPreset(name) {
    return this.withUtf8(name, (p, n) => this.ex.nexus_apply_script_preset(p, n)) !== 0;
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

  // Zero-allocation 16kHz i16 PCM voice frame push -> IMA-ADPCM over Iroh Relay
  pushVoicePcm(pcmInt16OrBytes) {
    if (typeof this.ex.nexus_push_voice_pcm !== "function" || !pcmInt16OrBytes) return 0;
    const bytes = pcmInt16OrBytes instanceof Uint8Array
      ? pcmInt16OrBytes
      : new Uint8Array(pcmInt16OrBytes.buffer, pcmInt16OrBytes.byteOffset, pcmInt16OrBytes.byteLength);
    const len = Math.min(bytes.byteLength, 1280);
    if (len < 4) return 0;
    if (len > this.voiceTxCap) {
      if (this.voiceTxPtr) this.ex.nexus_free(this.voiceTxPtr, this.voiceTxCap);
      this.voiceTxPtr = this.ex.nexus_alloc(len);
      this.voiceTxCap = len;
    }
    new Uint8Array(this.memory.buffer, this.voiceTxPtr >>> 0, len).set(bytes.subarray(0, len));
    return this.ex.nexus_push_voice_pcm(this.voiceTxPtr, len | 0) | 0;
  }

  pollRemoteVoice() {
    if (typeof this.ex.nexus_poll_remote_voice !== "function") return null;
    const n = this.ex.nexus_poll_remote_voice() | 0;
    if (n < 2) return null;
    const raw = this.readOutBytes();
    if (raw.byteLength < 2) return null;
    const x = typeof this.ex.nexus_remote_voice_meta === "function" ? this.ex.nexus_remote_voice_meta(0) : 0;
    const y = typeof this.ex.nexus_remote_voice_meta === "function" ? this.ex.nexus_remote_voice_meta(1) : 1.55;
    const z = typeof this.ex.nexus_remote_voice_meta === "function" ? this.ex.nexus_remote_voice_meta(2) : 0;
    const rms = typeof this.ex.nexus_remote_voice_meta === "function" ? this.ex.nexus_remote_voice_meta(3) : 0;
    const pcm = new Int16Array(raw.buffer, raw.byteOffset, raw.byteLength >> 1);
    return { x, y, z, rms, pcm };
  }

  step(dt, keys, dx, dy, wheel, actions) {
    return this.ex.nexus_step(dt, keys | 0, dx, dy, wheel, actions | 0);
  }

  teleport(x, y, z, camYaw, camPitch, avatarYaw) {
    if (typeof this.ex.nexus_teleport === "function") {
      this.ex.nexus_teleport(x, y, z, camYaw, camPitch, avatarYaw);
    }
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

  readOutBytes() {
    if (typeof this.ex.nexus_out_buf_ptr !== "function") return new Uint8Array(0);
    return this.viewU8(this.ex.nexus_out_buf_ptr(), this.ex.nexus_out_buf_len()).slice();
  }

  readOutText() {
    const raw = this.readOutBytes();
    return raw.byteLength === 0 ? "" : textDecoder.decode(raw);
  }

  readOutJson() {
    const s = this.readOutText();
    if (!s) return null;
    try { return JSON.parse(s); } catch (_e) { return null; }
  }

  setIdentitySeed(seed32) {
    if (typeof this.ex.nexus_set_identity_seed === "function" && seed32 && seed32.byteLength >= 32) {
      this.withBytes(seed32, (p, n) => this.ex.nexus_set_identity_seed(p, n));
    }
  }

  relaySetUrl(url) {
    if (typeof this.ex.nexus_relay_set_url === "function" && url) {
      this.withUtf8(url, (p, n) => this.ex.nexus_relay_set_url(p, n));
    }
  }

  relaySetProtocol(proto) {
    if (typeof this.ex.nexus_relay_set_protocol === "function") {
      this.withUtf8(proto || "iroh-relay-v3", (p, n) => this.ex.nexus_relay_set_protocol(p, n));
    }
  }

  relayOnWsFrame(bytes) {
    if (typeof this.ex.nexus_relay_on_ws_frame !== "function" || !bytes || bytes.byteLength === 0) return false;
    return this.withBytes(bytes, (p, n) => this.ex.nexus_relay_on_ws_frame(p, n)) !== 0;
  }

  drainRelayWsTx() {
    const out = [];
    if (typeof this.ex.nexus_relay_poll_tx_len !== "function") return out;
    for (let guard = 0; guard < 64; guard++) {
      const len = this.ex.nexus_relay_poll_tx_len();
      if (len <= 0) break;
      const ptr = this.ex.nexus_relay_poll_tx_ptr();
      out.push(this.viewU8(ptr, len).slice());
      this.ex.nexus_relay_poll_tx_pop();
    }
    return out;
  }

  relayKeepalive() {
    if (typeof this.ex.nexus_relay_keepalive === "function") this.ex.nexus_relay_keepalive();
  }

  relaySendPose() {
    if (typeof this.ex.nexus_relay_send_pose === "function") this.ex.nexus_relay_send_pose();
  }

  relayPollGone() {
    const out = [];
    if (typeof this.ex.nexus_relay_poll_gone !== "function") return out;
    for (let guard = 0; guard < 16; guard++) {
      const len = this.ex.nexus_relay_poll_gone();
      if (len <= 0) break;
      const hex = this.readOutText();
      if (hex) out.push(hex);
    }
    return out;
  }

  relayDialHost(hex) {
    if (typeof this.ex.nexus_relay_dial_host !== "function" || !hex) return false;
    return this.withUtf8(hex, (p, n) => this.ex.nexus_relay_dial_host(p, n)) !== 0;
  }

  parseJoinUrl(query) {
    if (typeof this.ex.nexus_parse_join_url !== "function") return null;
    this.withUtf8(query || "", (p, n) => this.ex.nexus_parse_join_url(p, n));
    return this.readOutJson();
  }

  roomPkarrUrl(slug) {
    if (typeof this.ex.nexus_room_pkarr_url !== "function") return "";
    this.withUtf8(slug || "sanctuary-01", (p, n) => this.ex.nexus_room_pkarr_url(p, n));
    return this.readOutText();
  }

  encodePkarrPayload(tsUs, ttlSec = 60, extraPeers = []) {
    const big = BigInt(Math.max(0, Math.floor(tsUs)));
    const lo = Number(big & 0xffffffffn) | 0;
    const hi = Number((big >> 32n) & 0xffffffffn) | 0;
    if (
      Array.isArray(extraPeers) &&
      extraPeers.length > 0 &&
      typeof this.ex.nexus_encode_pkarr_payload_with_peers === "function"
    ) {
      const csv = extraPeers.slice(0, 3).join(",");
      const n = this.withUtf8(csv, (p, len) =>
        this.ex.nexus_encode_pkarr_payload_with_peers(lo, hi, ttlSec | 0, p, len)
      );
      return n > 0 ? this.readOutBytes() : new Uint8Array(0);
    }
    if (typeof this.ex.nexus_encode_pkarr_payload !== "function") return new Uint8Array(0);
    const n = this.ex.nexus_encode_pkarr_payload(lo, hi, ttlSec | 0);
    return n > 0 ? this.readOutBytes() : new Uint8Array(0);
  }

  verifyPkarrPayload(bytes) {
    if (typeof this.ex.nexus_verify_pkarr_payload !== "function" || !bytes || bytes.byteLength === 0) return null;
    const ok = this.withBytes(bytes, (p, n) => this.ex.nexus_verify_pkarr_payload(p, n));
    return ok ? this.readOutJson() : null;
  }

  encodeArchipelagoPkarr(tsUs, ttlSec = 60, extraPeers = []) {
    if (typeof this.ex.nexus_encode_archipelago_pkarr !== "function") return new Uint8Array(0);
    const big = BigInt(Math.max(0, Math.floor(tsUs)));
    const lo = Number(big & 0xffffffffn) | 0;
    const hi = Number((big >> 32n) & 0xffffffffn) | 0;
    const csv = Array.isArray(extraPeers) && extraPeers.length > 0 ? extraPeers.slice(0, 3).join(",") : "";
    const n = csv
      ? this.withUtf8(csv, (p, len) => this.ex.nexus_encode_archipelago_pkarr(lo, hi, ttlSec | 0, p, len))
      : this.ex.nexus_encode_archipelago_pkarr(lo, hi, ttlSec | 0, 0, 0);
    return n > 0 ? this.readOutBytes() : new Uint8Array(0);
  }

  verifyArchipelagoPkarr(bytes) {
    if (typeof this.ex.nexus_verify_archipelago_pkarr !== "function" || !bytes || bytes.byteLength === 0) return null;
    const ok = this.withBytes(bytes, (p, n) => this.ex.nexus_verify_archipelago_pkarr(p, n));
    return ok ? this.readOutJson() : null;
  }

  inventoryImport(bytes) {
    if (typeof this.ex.nexus_inventory_import !== "function" || !bytes || bytes.byteLength === 0) return "";
    const ok = this.withBytes(bytes, (p, n) => this.ex.nexus_inventory_import(p, n));
    return ok ? this.readOutText() : "";
  }

  gizmoSetMode(modeId) {
    if (typeof this.ex.nexus_gizmo_set_mode === "function") this.ex.nexus_gizmo_set_mode(modeId | 0);
  }

  gizmoPointer(kind, snap) {
    if (typeof this.ex.nexus_gizmo_pointer !== "function") return false;
    return this.ex.nexus_gizmo_pointer(kind | 0, snap ? 1 : 0) !== 0;
  }

  brushEvent(kind) {
    if (typeof this.ex.nexus_brush_event !== "function") return false;
    return this.ex.nexus_brush_event(kind | 0) !== 0;
  }

  compileLiveShader(source) {
    if (typeof this.ex.nexus_compile_live_shader !== "function") {
      return { ok: false, error: "Live shader export unavailable" };
    }
    const ok = this.withUtf8(source || "", (p, n) => this.ex.nexus_compile_live_shader(p, n));
    return this.readOutJson() || { ok: ok !== 0, error: "" };
  }

  pollRemoteLiveShader() {
    if (typeof this.ex.nexus_poll_remote_shader !== "function") return null;
    if (this.ex.nexus_poll_remote_shader() === 0) return null;
    return this.readOutJson();
  }

  shaderPresetSource(name) {
    if (typeof this.ex.nexus_shader_preset_source !== "function") return "";
    this.withUtf8(name || "", (p, n) => this.ex.nexus_shader_preset_source(p, n));
    return this.readOutText();
  }

  cinemaTexId() {
    return typeof this.ex.nexus_cinema_tex_id === "function" ? this.ex.nexus_cinema_tex_id() : -1;
  }

  cinemaControl(kindId, val = 0) {
    if (typeof this.ex.nexus_cinema_control !== "function") return false;
    return this.ex.nexus_cinema_control(kindId | 0, val) !== 0;
  }

  xrSetActive(on) {
    if (typeof this.ex.nexus_xr_set_active === "function") this.ex.nexus_xr_set_active(on ? 1 : 0);
  }

  xrSetPose(hPos, hRot, lPos, lRot, lTrig, lGrip, lTx, lTy, rPos, rRot, rTrig, rGrip, rTx, rTy, rBtn) {
    if (typeof this.ex.nexus_xr_set_pose !== "function") return;
    this.ex.nexus_xr_set_pose(
      hPos[0], hPos[1], hPos[2], hRot[0], hRot[1], hRot[2], hRot[3],
      lPos[0], lPos[1], lPos[2], lRot[0], lRot[1], lRot[2], lRot[3], lTrig, lGrip, lTx, lTy,
      rPos[0], rPos[1], rPos[2], rRot[0], rRot[1], rRot[2], rRot[3], rTrig, rGrip, rTx, rTy, rBtn ? 1 : 0
    );
  }

  // ---- Stage 2 ABI (feature-detected so page works with older WASM) ----

  // Identity / Profile / Friends
  profileInit(seed32, nonce16, name) {
    if (typeof this.ex.nexus_profile_init !== "function") return null;
    const nameBytes = textEncoder.encode(name || "Traveler");
    const pSeed = this.ex.nexus_alloc(32);
    const pNonce = this.ex.nexus_alloc(16);
    const pName = nameBytes.byteLength > 0 ? this.ex.nexus_alloc(nameBytes.byteLength) : 0;
    try {
      new Uint8Array(this.memory.buffer, pSeed >>> 0, 32).set(seed32.subarray(0, 32));
      new Uint8Array(this.memory.buffer, pNonce >>> 0, 16).set(nonce16.subarray(0, 16));
      if (pName) new Uint8Array(this.memory.buffer, pName >>> 0, nameBytes.byteLength).set(nameBytes);
      const n = this.ex.nexus_profile_init(pSeed, 32, pNonce, 16, pName, nameBytes.byteLength);
      return n > 0 ? this.readOutJson() : null;
    } finally {
      if (pName) this.ex.nexus_free(pName, nameBytes.byteLength);
      this.ex.nexus_free(pNonce, 16);
      this.ex.nexus_free(pSeed, 32);
    }
  }

  friendsLoadJson(jsonStr) {
    if (typeof this.ex.nexus_friends_load_json !== "function" || !jsonStr) return false;
    return this.withUtf8(jsonStr, (p, n) => this.ex.nexus_friends_load_json(p, n)) !== 0;
  }

  // People / Voice / Chat
  peopleJson() {
    if (typeof this.ex.nexus_people_json !== "function") return null;
    const n = this.ex.nexus_people_json();
    return n > 0 ? this.readOutJson() : null;
  }

  peerSetVoiceLevel(nodeHex, level) {
    if (typeof this.ex.nexus_peer_set_voice_level !== "function" || !nodeHex) return;
    this.withUtf8(nodeHex, (p, n) => this.ex.nexus_peer_set_voice_level(p, n, level));
  }

  chatSend(text) {
    if (typeof this.ex.nexus_chat_send !== "function" || !text) return false;
    return this.withUtf8(text, (p, n) => this.ex.nexus_chat_send(p, n)) !== 0;
  }

  // Worlds
  worldsExport(id) {
    if (typeof this.ex.nexus_worlds_export !== "function" || !id) return new Uint8Array(0);
    const n = this.withUtf8(id, (p, len) => this.ex.nexus_worlds_export(p, len));
    return n > 0 ? this.readOutBytes() : new Uint8Array(0);
  }

  worldsImport(bytes) {
    if (typeof this.ex.nexus_worlds_import !== "function" || !bytes || bytes.byteLength === 0) return null;
    const n = this.withBytes(bytes, (p, len) => this.ex.nexus_worlds_import(p, len));
    return n > 0 ? this.readOutJson() : null;
  }

  worldsAutosave() {
    if (typeof this.ex.nexus_worlds_autosave !== "function") return null;
    const n = this.ex.nexus_worlds_autosave();
    return n > 0 ? this.readOutJson() : null;
  }

  // WebRTC Signaling
  rtcSend(dstNodeHex, kind, payloadStr) {
    if (typeof this.ex.nexus_rtc_send !== "function" || !dstNodeHex) return false;
    const dstBytes = textEncoder.encode(dstNodeHex);
    const payBytes = textEncoder.encode(payloadStr || "");
    const pDst = this.ex.nexus_alloc(dstBytes.byteLength);
    const pPay = payBytes.byteLength > 0 ? this.ex.nexus_alloc(payBytes.byteLength) : 0;
    try {
      new Uint8Array(this.memory.buffer, pDst >>> 0, dstBytes.byteLength).set(dstBytes);
      if (pPay) new Uint8Array(this.memory.buffer, pPay >>> 0, payBytes.byteLength).set(payBytes);
      return this.ex.nexus_rtc_send(pDst, dstBytes.byteLength, kind | 0, pPay, payBytes.byteLength) !== 0;
    } finally {
      if (pPay) this.ex.nexus_free(pPay, payBytes.byteLength);
      this.ex.nexus_free(pDst, dstBytes.byteLength);
    }
  }

  rtcPoll() {
    if (typeof this.ex.nexus_rtc_poll !== "function") return null;
    const n = this.ex.nexus_rtc_poll();
    return n > 0 ? this.readOutJson() : null;
  }

  rtcIsPolite(nodeHex) {
    if (typeof this.ex.nexus_rtc_is_polite !== "function" || !nodeHex) return false;
    return this.withUtf8(nodeHex, (p, len) => this.ex.nexus_rtc_is_polite(p, len)) !== 0;
  }

  rtcPeersJson() {
    if (typeof this.ex.nexus_rtc_peers_json !== "function") return [];
    const n = this.ex.nexus_rtc_peers_json();
    return n > 0 ? (this.readOutJson() || []) : [];
  }

  // P2P Asset Streaming
  assetAdvertise(kind, bytes, name) {
    if (typeof this.ex.nexus_asset_advertise !== "function" || !bytes || bytes.byteLength === 0) return "";
    const nameBytes = textEncoder.encode(name || "asset");
    const pData = this.ex.nexus_alloc(bytes.byteLength);
    const pName = this.ex.nexus_alloc(nameBytes.byteLength);
    try {
      new Uint8Array(this.memory.buffer, pData >>> 0, bytes.byteLength).set(bytes);
      new Uint8Array(this.memory.buffer, pName >>> 0, nameBytes.byteLength).set(nameBytes);
      const n = this.ex.nexus_asset_advertise(kind | 0, pData, bytes.byteLength, pName, nameBytes.byteLength);
      return n > 0 ? this.readOutText() : "";
    } finally {
      this.ex.nexus_free(pName, nameBytes.byteLength);
      this.ex.nexus_free(pData, bytes.byteLength);
    }
  }

  assetPollCompleted() {
    if (typeof this.ex.nexus_asset_poll_completed !== "function") return null;
    const n = this.ex.nexus_asset_poll_completed();
    return n > 0 ? this.readOutJson() : null;
  }

  assetTakeBytes() {
    if (typeof this.ex.nexus_asset_take_bytes !== "function") return new Uint8Array(0);
    const n = this.ex.nexus_asset_take_bytes();
    return n > 0 ? this.readOutBytes() : new Uint8Array(0);
  }

  spawnPosterRgba(w, h, rgbaBytes) {
    if (typeof this.ex.nexus_spawn_poster_rgba !== "function" || !rgbaBytes || rgbaBytes.byteLength === 0) return -1;
    return this.withBytes(rgbaBytes, (p, len) => this.ex.nexus_spawn_poster_rgba(w | 0, h | 0, p, len));
  }

  // Builder Undo/Redo / Hover / Db / Script Graph
  builderUndo() {
    if (typeof this.ex.nexus_builder_undo !== "function") return false;
    return this.ex.nexus_builder_undo() !== 0;
  }

  builderRedo() {
    if (typeof this.ex.nexus_builder_redo !== "function") return false;
    return this.ex.nexus_builder_redo() !== 0;
  }

  hoverJson() {
    if (typeof this.ex.nexus_hover_json !== "function") return null;
    const n = this.ex.nexus_hover_json();
    return n > 0 ? this.readOutJson() : null;
  }

  dbStats() {
    if (typeof this.ex.nexus_db_stats_json !== "function") return null;
    const n = this.ex.nexus_db_stats_json();
    return n > 0 ? this.readOutJson() : null;
  }

  scriptGraphJson() {
    if (typeof this.ex.nexus_script_graph_json !== "function") return null;
    const n = this.ex.nexus_script_graph_json();
    return n > 0 ? this.readOutJson() : null;
  }

  // Unified Pure-Glorious All-Worldspace 3D UX (shared identically with Desktop!)
  wsUiPointerMove(nx, ny) {
    return typeof this.ex.nexus_ws_ui_pointer_move === "function"
      ? this.ex.nexus_ws_ui_pointer_move(nx, ny) !== 0 : false;
  }
  wsUiPointerDown(nx, ny, btn) {
    return typeof this.ex.nexus_ws_ui_pointer_down === "function"
      ? this.ex.nexus_ws_ui_pointer_down(nx, ny, btn | 0) !== 0 : false;
  }
  wsUiPointerUp() {
    return typeof this.ex.nexus_ws_ui_pointer_up === "function"
      ? this.ex.nexus_ws_ui_pointer_up() !== 0 : false;
  }
  wsUiWheel(dy) {
    return typeof this.ex.nexus_ws_ui_wheel === "function"
      ? this.ex.nexus_ws_ui_wheel(dy) !== 0 : false;
  }
  wsUiKeyDown(code, ch, ctrl) {
    return typeof this.ex.nexus_ws_ui_key_down === "function"
      ? this.ex.nexus_ws_ui_key_down(code | 0, ch | 0, ctrl ? 1 : 0) !== 0 : false;
  }
  wsUiInsertText(txt) {
    if (typeof this.ex.nexus_ws_ui_insert_text === "function" && txt) {
      this.withUtf8(txt, (p, len) => this.ex.nexus_ws_ui_insert_text(p, len));
    }
  }
  wsUiSetOpen(kind, open, sub = "") {
    if (typeof this.ex.nexus_ws_ui_set_open !== "function") return;
    if (sub) this.withUtf8(sub, (p, len) => this.ex.nexus_ws_ui_set_open(kind | 0, open ? 1 : 0, p, len));
    else this.ex.nexus_ws_ui_set_open(kind | 0, open ? 1 : 0, 0, 0);
  }
  wsUiHasAnyOpen() {
    return typeof this.ex.nexus_ws_ui_has_any_open === "function"
      ? this.ex.nexus_ws_ui_has_any_open() !== 0 : false;
  }
  wsUiIsTextFocused() {
    return typeof this.ex.nexus_ws_ui_is_text_focused === "function"
      ? this.ex.nexus_ws_ui_is_text_focused() !== 0 : false;
  }
  wsUiSetOffline(off) {
    if (typeof this.ex.nexus_ws_ui_set_offline === "function") this.ex.nexus_ws_ui_set_offline(off ? 1 : 0);
  }
  wsUiSetAvatarKey(key) {
    if (typeof this.ex.nexus_ws_ui_set_avatar_key === "function" && key) {
      this.withUtf8(key, (p, len) => this.ex.nexus_ws_ui_set_avatar_key(p, len));
    }
  }
  wsUiSummaryJson() {
    if (typeof this.ex.nexus_ws_ui_summary_json !== "function") return null;
    const n = this.ex.nexus_ws_ui_summary_json();
    return n > 0 ? this.readOutJson() : null;
  }
  e2eStateJson() {
    if (typeof this.ex.nexus_e2e_state_json !== "function") return null;
    const n = this.ex.nexus_e2e_state_json();
    return n > 0 ? this.readOutJson() : null;
  }
  toggleSit() {
    if (typeof this.ex.nexus_toggle_sit === "function") this.ex.nexus_toggle_sit();
  }
  wsUiTakeHostAction() {
    if (typeof this.ex.nexus_ws_ui_take_host_action !== "function") return "";
    const n = this.ex.nexus_ws_ui_take_host_action();
    return n > 0 ? this.readOutText() : "";
  }

  dbExportSnapshot() {
    if (typeof this.ex.nexus_db_export_snapshot !== "function") return new Uint8Array(0);
    const n = this.ex.nexus_db_export_snapshot();
    return n > 0 ? this.readOutBytes().slice() : new Uint8Array(0);
  }

  dbImportSnapshot(bytes) {
    if (typeof this.ex.nexus_db_import_snapshot !== "function" || !bytes || bytes.byteLength === 0) return 0;
    const u8 = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    return this.withBytes(u8, (p, len) => this.ex.nexus_db_import_snapshot(p, len));
  }

  mountedWorldsJson() {
    if (typeof this.ex.nexus_mounted_worlds_json !== "function") return { activeWorld: "", islands: [] };
    const n = this.ex.nexus_mounted_worlds_json();
    return n > 0 ? (this.readOutJson() || { activeWorld: "", islands: [] }) : { activeWorld: "", islands: [] };
  }

  archipelagoJson() {
    if (typeof this.ex.nexus_archipelago_json !== "function") return null;
    const n = this.ex.nexus_archipelago_json();
    return n > 0 ? this.readOutJson() : null;
  }

  worldsDirectoryJson() {
    if (typeof this.ex.nexus_worlds_directory_json !== "function") return [];
    const n = this.ex.nexus_worlds_directory_json();
    return n > 0 ? (this.readOutJson() || []) : [];
  }

  takeRoomSwitch() {
    if (typeof this.ex.nexus_take_room_switch !== "function") return "";
    const n = this.ex.nexus_take_room_switch();
    return n > 0 ? this.readOutText() : "";
  }

  // Settings
  setQuality(level) {
    if (typeof this.ex.nexus_set_quality === "function") {
      this.ex.nexus_set_quality(level | 0);
    }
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
  constructor(canvas, device, ctx, format, pipelines, layouts, samplers, whiteTex, liveExtras) {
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
    this.sceneMod = liveExtras.sceneMod;
    this.meshLayout = liveExtras.meshLayout;
    this.vertexBufferLayout = liveExtras.vertexBufferLayout;
    this.customPipelines = new Map();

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
    this.bonesBuf = this.makeBuf(32768, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.bonesCap = 32768;
    this.drawsBuf = this.makeBuf(262144, GPUBufferUsage.UNIFORM | GPUBufferUsage.COPY_DST);
    this.drawsCap = 262144;
    this.instCap = 2048 * 144;
    this.instBuf = this.makeBuf(this.instCap, GPUBufferUsage.STORAGE | GPUBufferUsage.COPY_DST);
    this.instStage = new Float32Array(2048 * 36);
    this.lastInstancedDraws = 0;
    this.lastInstancedInstances = 0;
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
        { binding: 2, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 3, visibility: GPUShaderStage.FRAGMENT, buffer: { type: "uniform" } },
        { binding: 4, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "depth" } },
        { binding: 5, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "comparison" } }
      ]
    });

    const bgl1 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.VERTEX | GPUShaderStage.FRAGMENT, buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 112 } },
        { binding: 1, visibility: GPUShaderStage.FRAGMENT, texture: { sampleType: "float" } },
        { binding: 2, visibility: GPUShaderStage.FRAGMENT, sampler: { type: "filtering" } }
      ]
    });

    const bgl2 = device.createBindGroupLayout({
      entries: [
        { binding: 0, visibility: GPUShaderStage.VERTEX, buffer: { type: "uniform", hasDynamicOffset: true, minBindingSize: 144 } },
        { binding: 1, visibility: GPUShaderStage.VERTEX, buffer: { type: "read-only-storage" } },
        { binding: 2, visibility: GPUShaderStage.VERTEX, buffer: { type: "read-only-storage" } }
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

    const makeMeshPipeline = (cullMode, targetFmt, samples, alphaBlend = false) =>
      device.createRenderPipeline({
        layout: meshLayout,
        vertex: { module: sceneMod, entryPoint: "vs_main", buffers: [vertexBufferLayout] },
        fragment: {
          module: sceneMod,
          entryPoint: "fs_main",
          targets: [alphaBlend ? {
            format: targetFmt,
            blend: {
              color: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha", operation: "add" },
              alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" }
            }
          } : { format: targetFmt }]
        },
        primitive: { topology: "triangle-list", frontFace: "ccw", cullMode },
        depthStencil: { format: "depth24plus", depthWriteEnabled: !alphaBlend, depthCompare: "less" },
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
        meshCullMain: makeMeshPipeline("back", "rgba8unorm", 4, false),
        meshNoCullMain: makeMeshPipeline("none", "rgba8unorm", 4, false),
        meshBlendCullMain: makeMeshPipeline("back", "rgba8unorm", 4, true),
        meshBlendNoCullMain: makeMeshPipeline("none", "rgba8unorm", 4, true),
        skyMirror: makeSkyPipeline("rgba8unorm", 1),
        meshMirror: makeMeshPipeline("none", "rgba8unorm", 1, false),
        meshBlendMirror: makeMeshPipeline("none", "rgba8unorm", 1, true),
        line: linePipeline,
        particle: particlePipeline,
        bloomThresh: makePostPipe("fs_bloom_threshold", "rgba8unorm"),
        bloomBlur: makePostPipe("fs_bloom_blur", "rgba8unorm"),
        bloomComp: makePostPipe("fs_bloom_composite", format)
      },
      { bgl0, bgl1, bgl2, bglShadow0, bglPart0, bglPart1, bglBloom },
      samplers,
      whiteTex,
      { sceneMod, meshLayout, vertexBufferLayout }
    );
  }

  async setLiveMaterialShader(matId, wgslBody, _glslBody, hasAlpha) {
    const wgslCode = `
struct CameraUniforms {
  view_proj: mat4x4<f32>,
  view: mat4x4<f32>,
  eye: vec4<f32>,
  sun_dir: vec4<f32>,
  sun_color: vec4<f32>,
  ambient: vec4<f32>,
  ground: vec4<f32>,
  counts: vec4<u32>,
  clip_plane: vec4<f32>,
  fog_color: vec4<f32>,
  fog_params: vec4<f32>,
};
struct SkyUniforms {
  inv_view_proj: mat4x4<f32>,
  zenith: vec4<f32>,
  horizon: vec4<f32>,
  ground: vec4<f32>,
  sun_dir: vec4<f32>,
  sun_color: vec4<f32>,
  cloud_params: vec4<f32>,
};
struct MaterialUniforms {
  base_color: vec4<f32>,
  shade_color: vec4<f32>,
  rim_color: vec4<f32>,
  params: vec4<f32>,
  flags: vec4<u32>,
  emissive: vec4<f32>,
  extra_flags: vec4<u32>,
};
struct VertexOutput {
  @builtin(position) clip_position: vec4<f32>,
  @location(0) world_pos: vec3<f32>,
  @location(1) world_normal: vec3<f32>,
  @location(2) uv: vec2<f32>,
  @location(3) color: vec4<f32>,
};
@group(0) @binding(0) var<uniform> cam: CameraUniforms;
@group(0) @binding(2) var<uniform> sky: SkyUniforms;
@group(1) @binding(0) var<uniform> mat: MaterialUniforms;
@fragment
fn fs_live(in_v: VertexOutput) -> @location(0) vec4<f32> {
  let in_uv = in_v.uv;
  let in_world_pos = in_v.world_pos;
  let in_normal = normalize(in_v.world_normal);
  let in_view_dir = normalize(cam.eye.xyz - in_v.world_pos);
  let u_time = sky.cloud_params.y;
  ${wgslBody}
  let n = in_normal;
  let l = normalize(cam.sun_dir.xyz);
  let ndl = clamp(dot(n, l), 0.0, 1.0);
  let lit = out_color * (0.35 + 0.65 * ndl) + out_emissive;
  return vec4<f32>(lit, clamp(out_alpha, 0.0, 1.0));
}
`;
    const mod = this.device.createShaderModule({ label: `live_gpu_${matId}`, code: wgslCode });
    if (typeof mod.getCompilationInfo === "function") {
      const info = await mod.getCompilationInfo();
      const errs = info.messages.filter((x) => x.type === "error");
      if (errs.length > 0) throw new Error(errs[0].message);
    }
    const mk = (cullMode) => this.device.createRenderPipeline({
      layout: this.meshLayout,
      vertex: { module: this.sceneMod, entryPoint: "vs_main", buffers: [this.vertexBufferLayout] },
      fragment: {
        module: mod,
        entryPoint: "fs_live",
        targets: [hasAlpha ? {
          format: "rgba8unorm",
          blend: {
            color: { srcFactor: "src-alpha", dstFactor: "one-minus-src-alpha", operation: "add" },
            alpha: { srcFactor: "one", dstFactor: "one-minus-src-alpha", operation: "add" }
          }
        } : { format: "rgba8unorm" }]
      },
      primitive: { topology: "triangle-list", frontFace: "ccw", cullMode },
      depthStencil: { format: "depth24plus", depthWriteEnabled: !hasAlpha, depthCompare: "less" },
      multisample: { count: 4 }
    });
    this.customPipelines.set(matId, { cull: mk("back"), noCull: mk("none") });
  }

  uploadVideoToTexture(texId, videoEl) {
    if (!videoEl || videoEl.readyState < 2 || texId < 0 || texId >= this.textures.length) return;
    const entry = this.textures[texId];
    if (!entry) return;
    const vw = videoEl.videoWidth | 0;
    const vh = videoEl.videoHeight | 0;
    if (vw < 2 || vh < 2) return;
    if (entry.w !== vw || entry.h !== vh) {
      entry.tex.destroy();
      const tex = this.device.createTexture({
        size: [vw, vh, 1], format: "rgba8unorm",
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT
      });
      this.textures[texId] = { tex, view: tex.createView(), w: vw, h: vh };
      this.texBindGroups.delete(texId);
    }
    try {
      this.device.queue.copyExternalImageToTexture(
        { source: videoEl },
        { texture: this.textures[texId].tex },
        [vw, vh]
      );
    } catch (_err) {}
  }

  uploadCanvasToTexture(texId, canvasEl) {
    if (!canvasEl || texId < 0 || texId >= this.textures.length) return false;
    const entry = this.textures[texId];
    if (!entry) return false;
    const cw = canvasEl.width | 0;
    const ch = canvasEl.height | 0;
    if (cw < 2 || ch < 2) return false;
    if (entry.w !== cw || entry.h !== ch) {
      entry.tex.destroy();
      const tex = this.device.createTexture({
        size: [cw, ch, 1], format: "rgba8unorm",
        usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT
      });
      this.textures[texId] = { tex, view: tex.createView(), w: cw, h: ch };
      this.texBindGroups.delete(texId);
    }
    try {
      this.device.queue.copyExternalImageToTexture(
        { source: canvasEl },
        { texture: this.textures[texId].tex },
        [cw, ch]
      );
      return true;
    } catch (_err) {
      return false;
    }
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
        { binding: 1, resource: { buffer: this.bonesBuf } },
        { binding: 2, resource: { buffer: this.instBuf } }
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
    this.device.queue.writeBuffer(this.bloomThreshBuf, 0, new Float32Array([1, 0, tx, ty, 0.88, 0.30, 1.08, 0.14]));
    this.device.queue.writeBuffer(this.bloomBlurHBuf, 0, new Float32Array([1, 0, tx, ty, 0.88, 0.30, 1.08, 0.14]));
    this.device.queue.writeBuffer(this.bloomBlurVBuf, 0, new Float32Array([0, 1, tx, ty, 0.88, 0.30, 1.08, 0.14]));
    this.device.queue.writeBuffer(this.bloomCompBuf, 0, new Float32Array([0, 0, tx, ty, 0.88, 0.28, 1.08, 0.14]));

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
        const vbCap = Math.ceil(vbData.byteLength / 4) * 4;
        const ibCap = Math.ceil(ibData.byteLength / 4) * 4;
        const vb = this.device.createBuffer({
          size: vbCap,
          usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST
        });
        const ib = this.device.createBuffer({
          size: ibCap,
          usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST
        });
        this.device.queue.writeBuffer(vb, 0, vbData);
        this.device.queue.writeBuffer(ib, 0, ibData);
        this.meshes.push({ vb, ib, vbCap, ibCap, indexCount });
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
          usage: GPUTextureUsage.TEXTURE_BINDING | GPUTextureUsage.COPY_DST | GPUTextureUsage.RENDER_ATTACHMENT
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

    // O(1) in-place dynamic terrain chunk mesh buffer recycling (ZERO unbounded growth!)
    if (typeof ex.nexus_dirty_mesh_count === "function") {
      const dirtyMeshCnt = ex.nexus_dirty_mesh_count();
      if (dirtyMeshCnt > 0) {
        for (let d = 0; d < dirtyMeshCnt; d++) {
          const mid = ex.nexus_dirty_mesh_id(d);
          if (mid >= 0 && mid < this.meshes.length) {
            const vbData = wasm.viewU8(ex.nexus_mesh_vb_ptr(mid), ex.nexus_mesh_vb_len(mid));
            const ibData = wasm.viewU8(ex.nexus_mesh_ib_ptr(mid), ex.nexus_mesh_ib_len(mid));
            const indexCount = ex.nexus_mesh_index_count(mid);
            if (vbData.byteLength === 0 || ibData.byteLength === 0 || indexCount === 0) continue;
            const vbNeed = Math.ceil(vbData.byteLength / 4) * 4;
            const ibNeed = Math.ceil(ibData.byteLength / 4) * 4;
            let m = this.meshes[mid];
            if (!m) {
              const vb = this.device.createBuffer({ size: vbNeed, usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST });
              const ib = this.device.createBuffer({ size: ibNeed, usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST });
              m = { vb, ib, vbCap: vbNeed, ibCap: ibNeed, indexCount };
              this.meshes[mid] = m;
            } else {
              if (vbNeed > m.vbCap) {
                m.vb.destroy();
                m.vbCap = Math.max(vbNeed, m.vbCap * 2);
                m.vb = this.device.createBuffer({ size: m.vbCap, usage: GPUBufferUsage.VERTEX | GPUBufferUsage.COPY_DST });
              }
              if (ibNeed > m.ibCap) {
                m.ib.destroy();
                m.ibCap = Math.max(ibNeed, m.ibCap * 2);
                m.ib = this.device.createBuffer({ size: m.ibCap, usage: GPUBufferUsage.INDEX | GPUBufferUsage.COPY_DST });
              }
              m.indexCount = indexCount;
            }
            this.device.queue.writeBuffer(m.vb, 0, vbData);
            this.device.queue.writeBuffer(m.ib, 0, ibData);
          }
        }
        ex.nexus_clear_dirty_meshes();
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
    // Pre-pack instanced transform runs for non-skinned consecutive matching packets
    const drawsF32 = new Float32Array(drawsBytes.buffer, drawsBytes.byteOffset, drawsBytes.byteLength >>> 2);
    const instRuns = new Map(); // packetIdx -> { runLen, firstInst }
    let instCursor = 0;
    const maxInstSlots = this.instStage.length / 36;
    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const matId = packets[base + 1];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const boneCnt = packets[base + 6];
      const hasTex = packets[base + 7];
      const texId = packets[base + 8];
      const doubleSided = packets[base + 9];
      const matFlags = packets[base + 10];
      if (boneCnt !== 0 || idxCount === 0 || this.customPipelines.has(matId)) continue;
      let runLen = 1;
      while (i + runLen < packetCount && instCursor + runLen < maxInstSlots) {
        const qb = (i + runLen) * PACKET_WORDS;
        if (packets[qb] !== meshId || packets[qb + 1] !== matId || packets[qb + 2] !== idxCount ||
            packets[qb + 6] !== 0 || packets[qb + 7] !== hasTex || packets[qb + 8] !== texId ||
            packets[qb + 9] !== doubleSided || packets[qb + 10] !== matFlags) {
          break;
        }
        runLen++;
      }
      if (runLen > 1) {
        const firstInst = instCursor + 1;
        for (let k = 0; k < runLen; k++) {
          const dOffF32 = packets[(i + k) * PACKET_WORDS + 3] >>> 2;
          const dst = (instCursor + k) * 36;
          this.instStage.set(drawsF32.subarray(dOffF32, dOffF32 + 32), dst);
          this.instStage[dst + 32] = 1.0;
          this.instStage[dst + 33] = 1.0;
          this.instStage[dst + 34] = 1.0;
          this.instStage[dst + 35] = 1.0;
        }
        instRuns.set(i, { runLen, firstInst });
        instCursor += runLen;
        i += runLen - 1;
      }
    }
    if (instCursor > 0) {
      this.device.queue.writeBuffer(this.instBuf, 0, this.instStage.buffer, 0, instCursor * 144);
    }
    this.lastInstancedDraws = 0;
    this.lastInstancedInstances = 0;

    for (let i = 0; i < packetCount; i++) {
      const base = i * PACKET_WORDS;
      const meshId = packets[base];
      const idxCount = packets[base + 2];
      const drawOff = packets[base + 3];
      const matFlags = packets[base + 10];
      if ((matFlags & (MAT_MIRROR_FLAG | MAT_WATER_FLAG | MAT_ALPHA_BLEND_FLAG)) !== 0) continue;
      const mesh = this.meshes[meshId];
      if (!mesh || idxCount === 0) continue;
      const run = instRuns.get(i);
      shPass.setBindGroup(1, this.bg2, [drawOff]);
      shPass.setVertexBuffer(0, mesh.vb);
      shPass.setIndexBuffer(mesh.ib, "uint32");
      if (run) {
        shPass.drawIndexed(idxCount, run.runLen, 0, 0, run.firstInst);
        i += run.runLen - 1;
      } else {
        shPass.drawIndexed(idxCount, 1, 0, 0, 0);
      }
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

      for (let blendPass = 0; blendPass < 2; blendPass++) {
        mPass.setPipeline(blendPass === 0 ? this.pipelines.meshMirror : this.pipelines.meshBlendMirror);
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
          const isBlend = (matFlags & MAT_ALPHA_BLEND_FLAG) !== 0;
          if ((blendPass === 1) !== isBlend) continue;
          const mesh = this.meshes[meshId];
          if (!mesh || idxCount === 0) continue;
          mPass.setBindGroup(1, this.getMaterialBindGroup(hasTex ? texId : -1, false), [matOff]);
          mPass.setBindGroup(2, this.bg2, [drawOff]);
          mPass.setVertexBuffer(0, mesh.vb);
          mPass.setIndexBuffer(mesh.ib, "uint32");
          mPass.drawIndexed(idxCount, 1, 0, 0, 0);
        }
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
    for (let blendPass = 0; blendPass < 2; blendPass++) {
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
        if ((matFlags & MAT_HIDE_IN_MAIN_FLAG) !== 0) continue;
        const isBlend = (matFlags & MAT_ALPHA_BLEND_FLAG) !== 0;
        if ((blendPass === 1) !== isBlend) continue;
        const mesh = this.meshes[meshId];
        if (!mesh || idxCount === 0) continue;

        const noCull = doubleSided || (matFlags & MAT_DOUBLE_SIDED_FLAG) !== 0;
        const matId = packets[base + 1];
        const customPipe = this.customPipelines.get(matId);
        const pipe = customPipe
          ? (noCull ? customPipe.noCull : customPipe.cull)
          : (blendPass === 0
            ? (noCull ? this.pipelines.meshNoCullMain : this.pipelines.meshCullMain)
            : (noCull ? this.pipelines.meshBlendNoCullMain : this.pipelines.meshBlendCullMain));
        if (pipe !== curPipe) {
          pass.setPipeline(pipe);
          pass.setBindGroup(0, this.bg0Main);
          curPipe = pipe;
        }
        const isMirror = mirrorActive && (matFlags & MAT_MIRROR_FLAG) !== 0;
        const bg1 = this.getMaterialBindGroup(hasTex ? texId : -1, isMirror);
        const run = instRuns.get(i);
        pass.setBindGroup(1, bg1, [matOff]);
        pass.setBindGroup(2, this.bg2, [drawOff]);
        pass.setVertexBuffer(0, mesh.vb);
        pass.setIndexBuffer(mesh.ib, "uint32");
        if (run) {
          pass.drawIndexed(idxCount, run.runLen, 0, 0, run.firstInst);
          this.lastInstancedDraws++;
          this.lastInstancedInstances += run.runLen;
          i += run.runLen - 1;
        } else {
          pass.drawIndexed(idxCount, 1, 0, 0, 0);
        }
      }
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

layout(std140) uniform InstanceModels {
  mat4 models[64];
  mat4 normals[64];
} u_inst;
uniform int u_instanced;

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
  if (u_instanced != 0) return mat4(1.0);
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
  mat4 modelMat = (u_instanced != 0) ? u_inst.models[gl_InstanceID] : u_draw.model;
  vec4 world = modelMat * vec4(local_pos.xyz, 1.0);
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

layout(std140) uniform MaterialUniforms {
  vec4 base_color;
  vec4 shade_color;
  vec4 rim_color;
  vec4 params;
  uvec4 flags;
  vec4 emissive;
  uvec4 extra_flags;
} u_mat;

layout(std140) uniform DrawUniforms {
  mat4 model;
  mat4 normal_mat;
  uvec4 skin;
} u_draw;

layout(std140) uniform SkyUniforms {
  mat4 inv_view_proj;
  vec4 zenith;
  vec4 horizon;
  vec4 ground;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 cloud_params;
} u_sky;

layout(std140) uniform InstanceModels {
  mat4 models[64];
  mat4 normals[64];
} u_inst;
uniform int u_instanced;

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
  if (u_instanced != 0) return mat4(1.0);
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
  mat4 modelMat = (u_instanced != 0) ? u_inst.models[gl_InstanceID] : u_draw.model;
  mat4 normMat  = (u_instanced != 0) ? u_inst.normals[gl_InstanceID] : u_draw.normal_mat;
  vec4 world = modelMat * vec4(local_pos.xyz, 1.0);
  if ((u_mat.extra_flags.x & 32u) != 0u) {
    float t = u_sky.cloud_params.y;
    float phase = world.x * 0.75 + world.z * 0.65 + t * 1.8;
    float gust = sin(phase) * 0.055 + cos(phase * 1.9 + world.y) * 0.025;
    float swayW = clamp((world.y - 0.5) * 0.25, 0.0, 1.0);
    world.x += gust * swayW;
    world.z += cos(phase * 0.85) * 0.035 * swayW;
  }
  vec4 clip = u_cam.view_proj * world;
  clip.z = clip.z * 2.0 - clip.w;
  gl_Position = clip;
  v_world_pos = world.xyz;
  vec3 wn = (normMat * vec4(local_nrm, 0.0)).xyz;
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

layout(std140) uniform SkyUniforms {
  mat4 inv_view_proj;
  vec4 zenith;
  vec4 horizon;
  vec4 ground;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 cloud_params;
} u_sky;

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
uniform float u_apply_tonemap;

in vec3 v_world_pos;
in vec3 v_world_normal;
in vec2 v_uv;
in vec4 v_color;

out vec4 frag_color;

float toonStep(float x) {
  float f = max(u_mat.params.z, 0.02);
  return smoothstep(-f, f, x);
}

vec3 acesFilmic(vec3 x) {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

float fragHash(vec2 p) {
  return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453123);
}

float fragNoise(vec2 p) {
  vec2 i = floor(p);
  vec2 f = fract(p);
  vec2 u = f * f * (3.0 - 2.0 * f);
  return mix(
    mix(fragHash(i), fragHash(i + vec2(1.0, 0.0)), u.x),
    mix(fragHash(i + vec2(0.0, 1.0)), fragHash(i + vec2(1.0, 1.0)), u.x),
    u.y
  );
}

float fragFbm(vec2 p) {
  float v = 0.0;
  float amp = 0.5;
  vec2 q = p;
  for (int i = 0; i < 4; i++) {
    v += amp * fragNoise(q);
    q = q * 2.03 + vec2(11.7, -5.3);
    amp *= 0.5;
  }
  return v;
}

float ggxSpecular(vec3 n, vec3 l, vec3 v, float rough, float f0) {
  float ndl = dot(n, l);
  if (ndl <= 0.0) return 0.0;
  float ndv = max(dot(n, v), 0.001);
  vec3 h = normalize(l + v);
  float ndh = clamp(dot(n, h), 0.0, 1.0);
  float vdh = clamp(dot(v, h), 0.0, 1.0);
  float a = rough * rough;
  float a2 = a * a;
  float denom = ndh * ndh * (a2 - 1.0) + 1.0;
  float dGgx = a2 / (3.14159265 * denom * denom + 0.0001);
  float fres = f0 + (1.0 - f0) * pow(1.0 - vdh, 5.0);
  float vis = 1.0 / (4.0 * ndl * ndv + 0.12);
  return clamp(dGgx * fres * vis * ndl, 0.0, 3.5);
}

vec3 evalTerrainAlbedo(vec3 worldPos, vec3 n, vec3 vertCol) {
  float slope = clamp(1.0 - n.y, 0.0, 1.0);
  float macroN = fragFbm(worldPos.xz * 0.042);
  float detailN = fragFbm(worldPos.xz * 0.26 + vec2(5.1, -3.7));
  float microN = fragNoise(worldPos.xz * 1.35 + vec2(-2.4, 8.3));
  float blade = 0.5 + 0.5 * sin(worldPos.x * 3.8 + detailN * 5.2) * cos(worldPos.z * 3.5 - microN * 2.1);
  vec3 grassRich = vec3(0.20, 0.42, 0.16);
  vec3 grassSun = vec3(0.46, 0.62, 0.24);
  vec3 grassClover = vec3(0.28, 0.52, 0.25);
  vec3 albedo = mix(grassRich, grassSun, smoothstep(0.28, 0.72, macroN));
  albedo = mix(albedo, grassClover, detailN * 0.45 + blade * 0.18);
  albedo *= (0.88 + 0.24 * microN);
  float shoreT = 1.0 - smoothstep(-1.75, -0.45, worldPos.y + (detailN - 0.5) * 0.30);
  vec3 sand = vec3(0.84, 0.76, 0.57) + vec3(0.10, 0.08, 0.06) * (detailN - 0.5);
  albedo = mix(albedo, sand, shoreT);
  float strata = 0.5 + 0.5 * sin(worldPos.y * 2.8 + macroN * 3.5);
  vec3 cliff = mix(vec3(0.42, 0.39, 0.35), vec3(0.68, 0.61, 0.52), strata * 0.65 + detailN * 0.35);
  albedo = mix(albedo, cliff, smoothstep(0.15, 0.40, slope));
  float peakT = smoothstep(9.5, 18.5, worldPos.y + (macroN - 0.5) * 2.5);
  albedo = mix(albedo, vec3(0.76, 0.76, 0.78), peakT * 0.72);
  float snowT = smoothstep(18.5, 24.5, worldPos.y) * smoothstep(0.55, 0.82, n.y);
  albedo = mix(albedo, vec3(0.93, 0.95, 0.98), snowT);
  return mix(albedo, vertCol, 0.26);
}

vec3 evalSkyReflection(vec3 dir) {
  float e = clamp(dir.y, 0.0, 1.0);
  vec3 midSky = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, 0.50);
  vec3 c = mix(
    mix(u_sky.horizon.rgb, midSky, smoothstep(0.0, 0.28, e)),
    u_sky.zenith.rgb,
    smoothstep(0.18, 0.88, e)
  );
  vec3 sdir = normalize(u_sky.sun_dir.xyz);
  float cs = clamp(dot(dir, sdir), 0.0, 1.0);
  c += u_sky.sun_color.rgb * (pow(cs, 6.0) * 0.45 + pow(cs, 64.0) * 1.4);
  return c;
}

const vec2 POISSON_DISK[16] = vec2[16](
  vec2(-0.94201624, -0.39906216), vec2(0.94558609, -0.76890725),
  vec2(-0.09418410, -0.92938870), vec2(0.34495938, 0.29387760),
  vec2(-0.91588581, 0.45771432), vec2(-0.81544232, -0.87912464),
  vec2(-0.38277543, 0.27676845), vec2(0.97484398, 0.75648379),
  vec2(0.44323325, -0.97511554), vec2(0.53742981, -0.47373420),
  vec2(-0.26496911, -0.41893023), vec2(0.79197514, 0.19090188),
  vec2(-0.24188840, 0.99706507), vec2(-0.81409955, 0.91437590),
  vec2(0.19984126, 0.78641367), vec2(0.14383161, -0.14100790)
);

float sampleShadowPcf(vec3 worldPos, vec3 worldNormal) {
  if (u_shadow.params.w < 0.5) return 1.0;
  vec3 l = normalize(u_cam.sun_dir.xyz);
  float slopeBias = clamp(1.0 - clamp(dot(worldNormal, l), 0.0, 1.0), 0.0, 1.0);
  vec3 offsetPos = worldPos + worldNormal * (0.025 + slopeBias * 0.055);
  vec4 lp = u_shadow.light_view_proj * vec4(offsetPos, 1.0);
  vec3 ndc = lp.xyz / max(lp.w, 0.00001);
  vec2 uv = ndc.xy * 0.5 + 0.5;
  if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {
    return 1.0;
  }
  float refZ = ndc.z - u_shadow.params.x * (1.0 + slopeBias * 1.5);
  float radius = u_shadow.params.y * 2.2;
  float ang = fragHash(floor(worldPos.xz * 12.0)) * 6.2831853;
  float sa = sin(ang);
  float ca = cos(ang);
  float vis = 0.0;
  for (int k = 0; k < 16; k++) {
    vec2 p = POISSON_DISK[k];
    vec2 rot = vec2(p.x * ca - p.y * sa, p.x * sa + p.y * ca) * radius;
    vis += texture(u_shadow_map, vec3(uv + rot, refZ));
  }
  return mix(1.0 - u_shadow.params.z, 1.0, vis / 16.0);
}

// Derivative-adaptive 3D UI crisp text helper (matching nexus_render::shaders::ui_crisp_glsl_330_helper).
vec4 ui_crisp_sample_fw(sampler2D tex, vec2 uv, vec2 uvFw) {
  vec2 tdim = vec2(textureSize(tex, 0));
  vec2 invT = vec2(1.0) / max(tdim, vec2(1.0));
  vec2 footprint = max(uvFw * tdim, vec2(0.0001));
  float pxScale = max(footprint.x, footprint.y);
  vec2 tc = uv * tdim;
  vec2 aaFw = clamp(footprint, vec2(0.08), vec2(1.0));
  vec2 f = fract(tc) - vec2(0.5);
  vec2 sub = clamp(f / aaFw, vec2(-0.5), vec2(0.5));
  vec2 smoothSub = smoothstep(vec2(-0.5), vec2(0.5), sub) - vec2(0.5);
  float snapBlend = 1.0 - smoothstep(0.85, 1.65, pxScale);
  vec2 snapped = floor(tc) + vec2(0.5) + mix(f, smoothSub, snapBlend);
  vec2 u = clamp(snapped * invT, vec2(0.0), vec2(1.0));
  vec2 tap = invT * clamp(pxScale * 0.55, 0.65, 1.25);
  vec4 c0 = textureLod(tex, u, 0.0);
  vec4 sN = textureLod(tex, clamp(u + vec2(0.0, -tap.y), vec2(0.0), vec2(1.0)), 0.0);
  vec4 sS = textureLod(tex, clamp(u + vec2(0.0, tap.y), vec2(0.0), vec2(1.0)), 0.0);
  vec4 sW = textureLod(tex, clamp(u + vec2(-tap.x, 0.0), vec2(0.0), vec2(1.0)), 0.0);
  vec4 sE = textureLod(tex, clamp(u + vec2(tap.x, 0.0), vec2(0.0), vec2(1.0)), 0.0);
  vec3 avg = (sN.rgb + sS.rgb + sW.rgb + sE.rgb) * 0.25;
  vec3 mn = min(c0.rgb, min(min(sN.rgb, sS.rgb), min(sW.rgb, sE.rgb)));
  vec3 mx = max(c0.rgb, max(max(sN.rgb, sS.rgb), max(sW.rgb, sE.rgb)));
  float closeGain = smoothstep(0.10, 0.45, pxScale);
  float farFade = 1.0 - smoothstep(1.50, 3.50, pxScale);
  float sharpW = mix(0.14, 0.42, closeGain * farFade);
  float contrast = clamp(dot(mx - mn, vec3(0.3333)) * 2.5, 0.0, 1.0);
  vec3 sharpRgb = clamp(c0.rgb + (c0.rgb - avg) * (sharpW * contrast), mn, mx);
  float aMin = min(c0.a, min(min(sN.a, sS.a), min(sW.a, sE.a)));
  float aMax = max(c0.a, max(max(sN.a, sS.a), max(sW.a, sE.a)));
  float aAvg = (sN.a + sS.a + sW.a + sE.a) * 0.25;
  float aCas = clamp(c0.a + (c0.a - aAvg) * (sharpW * 0.85), aMin, aMax);
  float aEdge = smoothstep(0.15, 0.55, aMax - aMin) * (1.0 - smoothstep(0.85, 1.85, pxScale));
  float aaBand = clamp(pxScale * 0.35, 0.06, 0.45);
  float aSdf = smoothstep(0.5 - aaBand, 0.5 + aaBand, aCas);
  return vec4(sharpRgb, mix(aCas, aSdf, aEdge));
}

void main() {
  vec2 uvFw = fwidth(v_uv);
  if (dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001) {
    if (dot(v_world_pos, u_cam.clip_plane.xyz) + u_cam.clip_plane.w < 0.0) {
      discard;
    }
  }
  uint mflags = u_mat.extra_flags.x;
  vec2 sampleUv = v_uv;
  if ((mflags & 2u) != 0u) {
    vec4 mp = u_cam.view_proj * vec4(v_world_pos, 1.0);
    vec2 mndc = mp.xy / max(mp.w, 0.00001);
    sampleUv = clamp(mndc * 0.5 + 0.5, vec2(0.0), vec2(1.0));
  }
  bool isUiPanel = (mflags & 8u) != 0u;
  vec4 texel = (isUiPanel && u_mat.flags.x != 0u) ? ui_crisp_sample_fw(u_base_tex, sampleUv, uvFw) : texture(u_base_tex, sampleUv);
  vec4 tex = (u_mat.flags.x != 0u || (mflags & 2u) != 0u) ? texel : vec4(1.0);
  vec4 surface = tex * v_color;
  vec4 base = u_mat.base_color * surface;
  if ((mflags & 256u) != 0u && base.a < u_mat.params.w) {
    discard;
  }
  vec3 emissiveAdd = u_mat.emissive.rgb * u_mat.emissive.w;
  float outA = (mflags & 512u) != 0u ? base.a : 1.0;
  if (u_mat.flags.w != 0u || (mflags & 1u) != 0u) {
    vec3 unlitCol = base.rgb + emissiveAdd;
    if (isUiPanel) {
      frag_color = vec4(clamp(unlitCol, 0.0, 1.0), outA);
      return;
    }
    frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmic(unlitCol) : unlitCol, outA);
    return;
  }
  vec4 shade = u_mat.shade_color * surface;
  vec3 n = normalize(v_world_normal);
  bool isMirrorCam = dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001;
  bool isFront = isMirrorCam ? !gl_FrontFacing : gl_FrontFacing;
  if (!isFront) n = -n;
  vec3 l = normalize(u_cam.sun_dir.xyz);
  vec3 viewVec = u_cam.eye.xyz - v_world_pos;
  float camDist = length(viewVec);
  vec3 viewDir = viewVec / max(camDist, 0.00001);
  vec3 sunRgb = u_cam.sun_color.rgb * u_cam.sun_dir.w;
  float shadowVis = sampleShadowPcf(v_world_pos, n);
  if ((mflags & 16u) != 0u) {
    base = vec4(evalTerrainAlbedo(v_world_pos, n, v_color.rgb), base.a);
  }
  vec3 color = vec3(0.0);
  if ((mflags & 2u) != 0u) {
    float ndvM = clamp(dot(n, viewDir), 0.0, 1.0);
    float edgeFres = pow(1.0 - ndvM, 4.0) * 0.14;
    color = tex.rgb * vec3(0.95, 0.97, 1.0) + vec3(0.82, 0.90, 1.0) * edgeFres;
  } else if ((mflags & 4u) != 0u) {
    float t = u_sky.cloud_params.y;
    float wx = sin(v_world_pos.x * 1.45 + v_world_pos.z * 0.95 + t * 1.35) * 0.045
             + cos(v_world_pos.x * 3.10 - v_world_pos.z * 2.40 - t * 1.85) * 0.022;
    float wz = cos(v_world_pos.z * 1.65 - v_world_pos.x * 0.85 - t * 1.10) * 0.045
             + sin(v_world_pos.z * 3.40 + v_world_pos.x * 2.10 + t * 1.60) * 0.022;
    vec3 nw = normalize(vec3(n.x + wx, n.y, n.z + wz));
    float ndv = clamp(dot(nw, viewDir), 0.0, 1.0);
    float fres = clamp(0.05 + 0.95 * pow(1.0 - ndv, 4.0), 0.05, 0.92);
    vec3 reflD = normalize(reflect(-viewDir, nw));
    vec3 skyR = evalSkyReflection(vec3(reflD.x, max(reflD.y, 0.02), reflD.z));
    float depthT = smoothstep(3.0, 42.0, camDist);
    vec3 body = mix(vec3(0.10, 0.52, 0.58), vec3(0.05, 0.19, 0.36), depthT) * (0.78 + 0.36 * base.g);
    color = mix(body, skyR, fres * 0.80);
    float glint = (ggxSpecular(nw, l, viewDir, 0.16, 0.04) * 0.55
                 + ggxSpecular(nw, l, viewDir, 0.055, 0.06) * 1.05) * shadowVis;
    color += sunRgb * glint;
    float edgeR = length(v_world_pos.xz - vec2(0.0, 16.5));
    float foamW = 0.5 + 0.5 * sin(edgeR * 3.8 - t * 2.1);
    float foam = smoothstep(9.0, 12.2, edgeR) * (1.0 - smoothstep(12.2, 14.0, edgeR))
               * smoothstep(0.55, 0.92, foamW) * 0.42;
    color = mix(color, vec3(0.95, 0.96, 0.98), foam);
  } else if ((mflags & 32u) != 0u) {
    float ndl = dot(n, l);
    float wrapNdl = clamp((ndl + 0.35) / 1.35, 0.0, 1.0);
    float litT = smoothstep(0.10, 0.65, wrapNdl) * (0.35 + 0.65 * shadowVis);
    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);
    float backDot = clamp(dot(viewDir, -l), 0.0, 1.0);
    float sss = pow(backDot, 2.5) * (0.45 + 0.55 * clamp(1.0 - ndl, 0.0, 1.0)) * 0.48 * shadowVis;
    color = mix(shade.rgb, base.rgb, litT) * sunRgb
          + base.rgb * sunRgb * vec3(1.18, 1.12, 0.72) * sss
          + base.rgb * hemi * (u_cam.ambient.w * 0.92);
  } else if (u_mat.flags.z != 0u || (mflags & 64u) != 0u) {
    float ndl = dot(n, l);
    float litT = toonStep(ndl + u_mat.params.y) * (0.32 + 0.68 * shadowVis);
    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);
    color = mix(shade.rgb, base.rgb, litT) * (sunRgb * 0.72) + base.rgb * hemi * (u_cam.ambient.w * 0.78);
  } else {
    float ndl = dot(n, l);
    float ndlC = clamp(ndl, 0.0, 1.0) * shadowVis;
    bool isTerr = (mflags & 16u) != 0u;
    float rough = isTerr ? 0.84 : 0.40;
    float specMul = isTerr ? 0.14 : 0.36;
    float spec = ggxSpecular(n, l, viewDir, rough, 0.04) * specMul * shadowVis;
    vec3 hemi = mix(u_cam.ground.rgb, u_cam.ambient.rgb, n.y * 0.5 + 0.5);
    float glaze = isTerr ? 0.0 : pow(1.0 - clamp(dot(n, viewDir), 0.0, 1.0), 4.2) * 0.08 * clamp(n.y * 0.5 + 0.5, 0.0, 1.0);
    color = base.rgb * sunRgb * ndlC + sunRgb * spec + base.rgb * hemi * u_cam.ambient.w + u_cam.ambient.rgb * glaze;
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
      float term = (u_mat.flags.z != 0u || (mflags & 64u) != 0u) ? toonStep(pndl) : clamp(pndl, 0.0, 1.0);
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
    float sunSc = pow(clamp(dot(-viewDir, l), 0.0, 1.0), 4.0) * 0.35;
    vec3 aerial = mix(u_cam.fog_color.rgb, u_cam.sun_color.rgb * vec3(1.0, 0.92, 0.80), sunSc);
    color = mix(color, aerial, clamp(fogT, 0.0, 0.92));
  }
  frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmic(color) : color, outA);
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
uniform float u_apply_tonemap;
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
vec3 acesSky(vec3 x) {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
  vec4 nearH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 0.0, 1.0);
  vec4 farH = u_sky.inv_view_proj * vec4(v_ndc.x, v_ndc.y, 1.0, 1.0);
  vec3 dir = normalize(farH.xyz / farH.w - nearH.xyz / nearH.w);
  float e = clamp(dir.y, -1.0, 1.0);
  vec3 c;
  if (e >= 0.0) {
    vec3 midSky = mix(u_sky.horizon.rgb, u_sky.zenith.rgb, vec3(0.58, 0.48, 0.40)) * vec3(0.94, 1.02, 1.10);
    c = mix(
      mix(u_sky.horizon.rgb, midSky, smoothstep(0.0, 0.28, e)),
      u_sky.zenith.rgb,
      smoothstep(0.18, 0.88, e)
    );
  } else {
    c = mix(u_sky.horizon.rgb, u_sky.ground.rgb, clamp(-e * 3.5, 0.0, 1.0));
  }
  vec3 sunDir = normalize(u_sky.sun_dir.xyz);
  float sunSize = u_sky.sun_dir.w;
  float cosAng = clamp(dot(dir, sunDir), -1.0, 1.0);
  if (sunSize > 0.0001 && dir.y > -0.15) {
    float diskEdge = 1.0 - sunSize * sunSize * 0.5;
    float disk = smoothstep(diskEdge - 0.0018, diskEdge + 0.0007, cosAng);
    float haloWide = pow(clamp((cosAng + 0.30) / 1.30, 0.0, 1.0), 3.0) * 0.34;
    float haloTight = pow(clamp((cosAng - 0.80) / 0.20, 0.0, 1.0), 3.0) * 0.65;
    float hBoost = (1.0 - smoothstep(0.0, 0.45, max(dir.y, 0.0))) * 0.24;
    float glow = haloWide * (1.0 + hBoost) + haloTight;
    c += u_sky.sun_color.rgb * vec3(1.0, 0.86, 0.64) * glow + u_sky.sun_color.rgb * (disk * 2.4);
  }
  float tod = u_sky.sun_color.w;
  if ((tod >= 18.8 || tod <= 6.2) && dir.y > 0.08) {
    vec2 sg = floor((dir.xz / (dir.y + 0.25)) * 42.0);
    float sh = skyHash(sg);
    if (sh > 0.986) {
      float tw = 0.65 + 0.35 * sin(u_sky.cloud_params.y * 2.4 + sh * 180.0);
      float sb = ((sh - 0.986) / 0.014) * smoothstep(0.08, 0.38, dir.y) * tw * 0.85;
      c += vec3(0.92, 0.95, 1.0) * sb;
    }
  }
  float coverage = u_sky.cloud_params.x;
  if (coverage > 0.001 && dir.y > 0.025) {
    float invY = 1.0 / (dir.y + 0.17);
    float drift = u_sky.cloud_params.y * 0.032;
    vec2 uv = vec2(dir.x * invY * 1.25 + drift, dir.z * invY * 1.25 + drift * 0.35);
    float fbm1 = skyFbm(uv);
    float fbm2 = skyFbm(uv * 1.85 + vec2(7.3 - drift * 0.4, 3.1));
    float combined = fbm1 * 0.72 + fbm2 * 0.28;
    float thresh = 1.0 - clamp(coverage, 0.0, 0.92);
    float dens = smoothstep(thresh, thresh + 0.32, combined) * smoothstep(0.025, 0.22, dir.y);
    float sunFwd = clamp((cosAng + 0.25) / 1.25, 0.0, 1.0);
    float rim = sunFwd * sunFwd * (1.0 - dens * 0.45);
    vec3 cTop = mix(u_sky.horizon.rgb, u_sky.sun_color.rgb, 0.55 + rim * 0.45);
    vec3 cBelly = mix(u_sky.zenith.rgb, u_sky.horizon.rgb, 0.45);
    float litMix = clamp(0.40 + (fbm1 - thresh) * 1.15 + rim * 0.45, 0.15, 1.0);
    c = mix(c, mix(cBelly, cTop, litMix), clamp(dens * 0.84, 0.0, 0.88));
  }
  frag_color = vec4(u_apply_tonemap > 0.5 ? acesSky(c) : min(c, vec3(3.5)), 1.0);
}
`;

const GL2_POST_VS = `#version 300 es
precision highp float;
out vec2 v_uv;
void main() {
  float x = float((gl_VertexID << 1) & 2) * 2.0 - 1.0;
  float y = float(gl_VertexID & 2) * 2.0 - 1.0;
  gl_Position = vec4(x, y, 0.0, 1.0);
  v_uv = vec2(x * 0.5 + 0.5, y * 0.5 + 0.5);
}
`;

const GL2_BLOOM_THRESH_FS = `#version 300 es
precision highp float;
uniform sampler2D u_src_tex;
uniform vec4 u_bloom_params;
in vec2 v_uv;
out vec4 frag_color;
void main() {
  vec3 c = texture(u_src_tex, v_uv).rgb;
  float lum = dot(c, vec3(0.2126, 0.7152, 0.0722));
  float thresh = u_bloom_params.x;
  float soft = clamp(lum - thresh + 0.25, 0.0, 0.50);
  float contrib = max(lum - thresh, soft * soft) / max(lum, 0.0001);
  frag_color = vec4(c * clamp(contrib, 0.0, 1.0), 1.0);
}
`;

const GL2_BLOOM_BLUR_FS = `#version 300 es
precision highp float;
uniform sampler2D u_src_tex;
uniform vec4 u_dir_texel;
in vec2 v_uv;
out vec4 frag_color;
void main() {
  vec2 stepUv = u_dir_texel.xy * u_dir_texel.zw;
  vec3 acc = texture(u_src_tex, v_uv).rgb * 0.204164;
  acc += texture(u_src_tex, v_uv + stepUv * 1.407333).rgb * 0.304005;
  acc += texture(u_src_tex, v_uv - stepUv * 1.407333).rgb * 0.304005;
  acc += texture(u_src_tex, v_uv + stepUv * 3.294215).rgb * 0.093913;
  acc += texture(u_src_tex, v_uv - stepUv * 3.294215).rgb * 0.093913;
  frag_color = vec4(acc, 1.0);
}
`;

const GL2_BLOOM_COMP_FS = `#version 300 es
precision highp float;
uniform sampler2D u_src_tex;
uniform sampler2D u_bloom_tex;
uniform vec4 u_bloom_params;
in vec2 v_uv;
out vec4 frag_color;
vec3 acesFilmic(vec3 x) {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}
// FXAA 3.11 luma-based edge anti-aliasing helper (matches nexus_render::fxaa_glsl_330_helper).
float fxaa311_luma(vec3 rgb) {
  return dot(rgb, vec3(0.299, 0.587, 0.114));
}
vec3 fxaa311_sample(sampler2D tex, vec2 uv, vec2 rcpFrame) {
  vec3 rgbM = texture(tex, uv).rgb;
  float lumaM = fxaa311_luma(rgbM);
  float lumaN = fxaa311_luma(texture(tex, uv + vec2(0.0, -rcpFrame.y)).rgb);
  float lumaS = fxaa311_luma(texture(tex, uv + vec2(0.0, rcpFrame.y)).rgb);
  float lumaW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, 0.0)).rgb);
  float lumaE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, 0.0)).rgb);
  float lumaMin = min(lumaM, min(min(lumaN, lumaS), min(lumaW, lumaE)));
  float lumaMax = max(lumaM, max(max(lumaN, lumaS), max(lumaW, lumaE)));
  float lumaRange = lumaMax - lumaMin;
  if (lumaRange < max(0.0312, lumaMax * 0.0625)) {
    return rgbM;
  }
  float lumaNW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, -rcpFrame.y)).rgb);
  float lumaNE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, -rcpFrame.y)).rgb);
  float lumaSW = fxaa311_luma(texture(tex, uv + vec2(-rcpFrame.x, rcpFrame.y)).rgb);
  float lumaSE = fxaa311_luma(texture(tex, uv + vec2(rcpFrame.x, rcpFrame.y)).rgb);
  float lumaNS = lumaN + lumaS;
  float lumaWE = lumaW + lumaE;
  float lumaL = (2.0 * (lumaNS + lumaWE) + lumaNW + lumaNE + lumaSW + lumaSE) / 12.0;
  float subpixA = clamp(abs(lumaL - lumaM) / max(lumaRange, 0.0001), 0.0, 1.0);
  float subpixB = (-2.0 * subpixA + 3.0) * subpixA * subpixA;
  float subpixOffset = subpixB * subpixB * 0.75;
  float edgeH = abs(-2.0 * lumaW + lumaNW + lumaSW) + abs(-2.0 * lumaM + lumaNS) * 2.0 + abs(-2.0 * lumaE + lumaNE + lumaSE);
  float edgeV = abs(-2.0 * lumaN + lumaNW + lumaNE) + abs(-2.0 * lumaM + lumaWE) * 2.0 + abs(-2.0 * lumaS + lumaSW + lumaSE);
  bool isHoriz = edgeH >= edgeV;
  float lumaNeg = isHoriz ? lumaN : lumaW;
  float lumaPos = isHoriz ? lumaS : lumaE;
  float gradNeg = abs(lumaNeg - lumaM);
  float gradPos = abs(lumaPos - lumaM);
  bool negSteepest = gradNeg >= gradPos;
  float gradScaled = 0.25 * max(gradNeg, gradPos);
  float stepLen = isHoriz ? rcpFrame.y : rcpFrame.x;
  float stepSigned = negSteepest ? -stepLen : stepLen;
  float lumaLocalAvg = 0.5 * ((negSteepest ? lumaNeg : lumaPos) + lumaM);
  vec2 curUv = uv;
  if (isHoriz) { curUv.y += stepSigned * 0.5; } else { curUv.x += stepSigned * 0.5; }
  vec2 off = isHoriz ? vec2(rcpFrame.x, 0.0) : vec2(0.0, rcpFrame.y);
  vec2 uv1 = curUv - off;
  vec2 uv2 = curUv + off;
  float end1 = fxaa311_luma(texture(tex, uv1).rgb) - lumaLocalAvg;
  float end2 = fxaa311_luma(texture(tex, uv2).rgb) - lumaLocalAvg;
  bool reached1 = abs(end1) >= gradScaled;
  bool reached2 = abs(end2) >= gradScaled;
  float steps[6] = float[6](1.0, 1.5, 2.0, 2.0, 4.0, 8.0);
  for (int i = 0; i < 6; ++i) {
    if (reached1 && reached2) { break; }
    float s = steps[i];
    if (!reached1) {
      uv1 -= off * s;
      end1 = fxaa311_luma(texture(tex, uv1).rgb) - lumaLocalAvg;
      reached1 = abs(end1) >= gradScaled;
    }
    if (!reached2) {
      uv2 += off * s;
      end2 = fxaa311_luma(texture(tex, uv2).rgb) - lumaLocalAvg;
      reached2 = abs(end2) >= gradScaled;
    }
  }
  float dist1 = isHoriz ? (uv.x - uv1.x) : (uv.y - uv1.y);
  float dist2 = isHoriz ? (uv2.x - uv.x) : (uv2.y - uv.y);
  bool dir1 = dist1 < dist2;
  float distMin = min(dist1, dist2);
  float span = max(dist1 + dist2, 0.0001);
  float edgeOffset = -distMin / span + 0.5;
  bool mSmaller = lumaM < lumaLocalAvg;
  bool correctVar = ((dir1 ? end1 : end2) < 0.0) != mSmaller;
  float finalOffset = max(correctVar ? edgeOffset : 0.0, subpixOffset);
  vec2 finalUv = uv;
  if (isHoriz) { finalUv.y += finalOffset * stepSigned; } else { finalUv.x += finalOffset * stepSigned; }
  return texture(tex, clamp(finalUv, vec2(0.0), vec2(1.0))).rgb;
}
void main() {
  vec2 rcpFrame = 1.0 / max(vec2(textureSize(u_src_tex, 0)), vec2(1.0));
  vec3 hdr = fxaa311_sample(u_src_tex, v_uv, rcpFrame);
  vec3 glow = texture(u_bloom_tex, v_uv).rgb;
  vec3 combined = hdr + glow * u_bloom_params.y;
  vec3 mapped = acesFilmic(combined * max(u_bloom_params.z, 0.01));
  float vigStr = clamp(u_bloom_params.w, 0.0, 0.5);
  vec2 d = v_uv * 2.0 - vec2(1.0, 1.0);
  float vig = 1.0 - clamp(dot(d, d) * 0.42, 0.0, 1.0) * vigStr;
  frag_color = vec4(clamp(mapped * vig, 0.0, 1.0), 1.0);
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

export function buildGl2LiveShaderFs(glslBody) {
  return `#version 300 es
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

layout(std140) uniform MaterialUniforms {
  vec4 base_color;
  vec4 shade_color;
  vec4 rim_color;
  vec4 params;
  uvec4 flags;
  vec4 emissive;
  uvec4 extra_flags;
} u_mat;

layout(std140) uniform SkyUniforms {
  mat4 inv_view_proj;
  vec4 zenith;
  vec4 horizon;
  vec4 ground;
  vec4 sun_dir;
  vec4 sun_color;
  vec4 cloud_params;
} u_sky;

uniform float u_apply_tonemap;

in vec3 v_world_pos;
in vec3 v_world_normal;
in vec2 v_uv;
in vec4 v_color;

out vec4 frag_color;

vec3 acesFilmicLive(vec3 x) {
  return clamp((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0);
}

void main() {
  if (dot(u_cam.clip_plane.xyz, u_cam.clip_plane.xyz) > 0.0001) {
    if (dot(v_world_pos, u_cam.clip_plane.xyz) + u_cam.clip_plane.w < 0.0) {
      discard;
    }
  }
  vec3 v_normal = normalize(v_world_normal);
  vec3 viewVec = u_cam.eye.xyz - v_world_pos;
  float camDist = length(viewVec);
  vec3 v_view_dir = viewVec / max(camDist, 0.00001);
  float u_time = u_sky.cloud_params.y;
  ${glslBody}
  vec3 l = normalize(u_cam.sun_dir.xyz);
  float ndl = clamp(dot(v_normal, l), 0.0, 1.0);
  vec3 color = out_color * (0.35 + 0.65 * ndl) + out_emissive;
  if (u_cam.fog_color.w > 0.0001) {
    float fogD = max(camDist - u_cam.fog_params.x, 0.0);
    float fogT = 1.0 - exp(-fogD * u_cam.fog_color.w);
    color = mix(color, u_cam.fog_color.rgb, clamp(fogT, 0.0, 0.92));
  }
  frag_color = vec4(u_apply_tonemap > 0.5 ? acesFilmicLive(color) : color, clamp(out_alpha, 0.0, 1.0));
}
`;
}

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
    this.bloomThreshProg = compileGlProgram(gl, GL2_POST_VS, GL2_BLOOM_THRESH_FS);
    this.bloomBlurProg = compileGlProgram(gl, GL2_POST_VS, GL2_BLOOM_BLUR_FS);
    this.bloomCompProg = compileGlProgram(gl, GL2_POST_VS, GL2_BLOOM_COMP_FS);

    // Uniform block bindings: 0=Camera, 1=Material, 2=Draw, 3=Sky, 4=PointLights, 5=Shadow, 6=InstanceModels
    gl.uniformBlockBinding(this.shadowProg, gl.getUniformBlockIndex(this.shadowProg, "ShadowUniforms"), 5);
    gl.uniformBlockBinding(this.shadowProg, gl.getUniformBlockIndex(this.shadowProg, "DrawUniforms"), 2);
    gl.uniformBlockBinding(this.shadowProg, gl.getUniformBlockIndex(this.shadowProg, "InstanceModels"), 6);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "CameraUniforms"), 0);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "MaterialUniforms"), 1);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "DrawUniforms"), 2);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "SkyUniforms"), 3);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "PointLights"), 4);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "ShadowUniforms"), 5);
    gl.uniformBlockBinding(this.meshProg, gl.getUniformBlockIndex(this.meshProg, "InstanceModels"), 6);
    gl.uniformBlockBinding(this.skyProg, gl.getUniformBlockIndex(this.skyProg, "SkyUniforms"), 3);
    gl.uniformBlockBinding(this.partProg, gl.getUniformBlockIndex(this.partProg, "CameraUniforms"), 0);
    gl.uniformBlockBinding(this.lineProg, gl.getUniformBlockIndex(this.lineProg, "CameraUniforms"), 0);

    gl.useProgram(this.shadowProg);
    gl.uniform1i(gl.getUniformLocation(this.shadowProg, "u_bones"), 1);
    this.shadowInstancedLoc = gl.getUniformLocation(this.shadowProg, "u_instanced");
    if (this.shadowInstancedLoc) gl.uniform1i(this.shadowInstancedLoc, 0);
    gl.useProgram(this.meshProg);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_base_tex"), 0);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_bones"), 1);
    gl.uniform1i(gl.getUniformLocation(this.meshProg, "u_shadow_map"), 2);
    this.meshTonemapLoc = gl.getUniformLocation(this.meshProg, "u_apply_tonemap");
    this.meshInstancedLoc = gl.getUniformLocation(this.meshProg, "u_instanced");
    if (this.meshInstancedLoc) gl.uniform1i(this.meshInstancedLoc, 0);
    gl.useProgram(this.skyProg);
    this.skyTonemapLoc = gl.getUniformLocation(this.skyProg, "u_apply_tonemap");
    gl.useProgram(this.partProg);
    gl.uniform1i(gl.getUniformLocation(this.partProg, "u_sprite_tex"), 0);
    gl.useProgram(this.bloomThreshProg);
    gl.uniform1i(gl.getUniformLocation(this.bloomThreshProg, "u_src_tex"), 0);
    this.bloomThreshParamsLoc = gl.getUniformLocation(this.bloomThreshProg, "u_bloom_params");
    gl.useProgram(this.bloomBlurProg);
    gl.uniform1i(gl.getUniformLocation(this.bloomBlurProg, "u_src_tex"), 0);
    this.bloomBlurDirLoc = gl.getUniformLocation(this.bloomBlurProg, "u_dir_texel");
    gl.useProgram(this.bloomCompProg);
    gl.uniform1i(gl.getUniformLocation(this.bloomCompProg, "u_src_tex"), 0);
    gl.uniform1i(gl.getUniformLocation(this.bloomCompProg, "u_bloom_tex"), 1);
    this.bloomCompParamsLoc = gl.getUniformLocation(this.bloomCompProg, "u_bloom_params");

    // Reusable HDR/RGBA8 offscreen scene & half-res bloom FBOs (allocated ONLY on init/resize!)
    const hasFloatRt = !!gl.getExtension("EXT_color_buffer_float");
    const hasFloatLin = !!gl.getExtension("OES_texture_float_linear");
    this.useHdrFbo = hasFloatRt && hasFloatLin;
    this.postW = 0;
    this.postH = 0;
    this.bloomW = 0;
    this.bloomH = 0;
    this.sceneFbo = gl.createFramebuffer();
    this.sceneColorTex = gl.createTexture();
    this.sceneDepthRb = gl.createRenderbuffer();
    this.bloomFboA = gl.createFramebuffer();
    this.bloomTexA = gl.createTexture();
    this.bloomFboB = gl.createFramebuffer();
    this.bloomTexB = gl.createTexture();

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
    this.drawUboCap = 262144; this.drawUbo = mkUbo(this.drawUboCap);
    this.instUbo = mkUbo(64 * 128);
    this.instStage = new Uint8Array(64 * 128);
    this.lastInstancedDraws = 0;
    this.lastInstancedInstances = 0;
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 6, this.instUbo);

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
    this.customProgs = new Map();
  }

  async setLiveMaterialShader(matId, _wgslBody, glslBody, _hasAlpha) {
    const gl = this.gl;
    const prog = compileGlProgram(gl, GL2_MESH_VS, buildGl2LiveShaderFs(glslBody));
    const bindUbo = (name, slot) => {
      const idx = gl.getUniformBlockIndex(prog, name);
      if (idx !== gl.INVALID_INDEX) gl.uniformBlockBinding(prog, idx, slot);
    };
    bindUbo("CameraUniforms", 0);
    bindUbo("MaterialUniforms", 1);
    bindUbo("DrawUniforms", 2);
    bindUbo("SkyUniforms", 3);
    gl.useProgram(prog);
    const bonesLoc = gl.getUniformLocation(prog, "u_bones");
    if (bonesLoc) gl.uniform1i(bonesLoc, 1);
    const tmLoc = gl.getUniformLocation(prog, "u_apply_tonemap");
    const prev = this.customProgs.get(matId);
    if (prev) gl.deleteProgram(prev.prog);
    this.customProgs.set(matId, { prog, tmLoc });
  }

  uploadVideoToTexture(texId, videoEl) {
    if (!videoEl || videoEl.readyState < 2 || texId < 0 || texId >= this.textures.length) return;
    const t = this.textures[texId];
    if (!t) return;
    const vw = videoEl.videoWidth | 0;
    const vh = videoEl.videoHeight | 0;
    if (vw < 2 || vh < 2) return;
    const gl = this.gl;
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, t.tex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    if (t.w !== vw || t.h !== vh) {
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, videoEl);
      t.w = vw;
      t.h = vh;
    } else {
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, videoEl);
    }
  }

  uploadCanvasToTexture(texId, canvasEl) {
    if (!canvasEl || texId < 0 || texId >= this.textures.length) return false;
    const t = this.textures[texId];
    if (!t) return false;
    const cw = canvasEl.width | 0;
    const ch = canvasEl.height | 0;
    if (cw < 2 || ch < 2) return false;
    const gl = this.gl;
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, t.tex);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    if (t.w !== cw || t.h !== ch) {
      gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA, gl.RGBA, gl.UNSIGNED_BYTE, canvasEl);
      t.w = cw;
      t.h = ch;
    } else {
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, gl.RGBA, gl.UNSIGNED_BYTE, canvasEl);
    }
    return true;
  }

  static create(canvas) {
    const gl = canvas.getContext("webgl2", { antialias: true, alpha: false, depth: true, powerPreference: "high-performance" });
    if (!gl) return null;
    return new WebGl2Renderer(canvas, gl);
  }

  ensurePostTargets(w, h) {
    if (this.postW === w && this.postH === h) return;
    const gl = this.gl;
    this.postW = w;
    this.postH = h;
    this.bloomW = Math.max(32, w >> 1);
    this.bloomH = Math.max(32, h >> 1);
    const intFmt = this.useHdrFbo ? gl.RGBA16F : gl.RGBA8;
    const texType = this.useHdrFbo ? gl.HALF_FLOAT : gl.UNSIGNED_BYTE;

    const allocRtTex = (tex, tw, th) => {
      gl.bindTexture(gl.TEXTURE_2D, tex);
      gl.texImage2D(gl.TEXTURE_2D, 0, intFmt, tw, th, 0, gl.RGBA, texType, null);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
      gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
    };

    allocRtTex(this.sceneColorTex, w, h);
    gl.bindRenderbuffer(gl.RENDERBUFFER, this.sceneDepthRb);
    gl.renderbufferStorage(gl.RENDERBUFFER, gl.DEPTH_COMPONENT24, w, h);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.sceneFbo);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.sceneColorTex, 0);
    gl.framebufferRenderbuffer(gl.FRAMEBUFFER, gl.DEPTH_ATTACHMENT, gl.RENDERBUFFER, this.sceneDepthRb);

    allocRtTex(this.bloomTexA, this.bloomW, this.bloomH);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomFboA);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.bloomTexA, 0);

    allocRtTex(this.bloomTexB, this.bloomW, this.bloomH);
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomFboB);
    gl.framebufferTexture2D(gl.FRAMEBUFFER, gl.COLOR_ATTACHMENT0, gl.TEXTURE_2D, this.bloomTexB, 0);
    gl.bindFramebuffer(gl.FRAMEBUFFER, null);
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
        gl.bindBuffer(gl.ARRAY_BUFFER, vb); gl.bufferData(gl.ARRAY_BUFFER, vbData, gl.DYNAMIC_DRAW);
        gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, ibData, gl.DYNAMIC_DRAW);
        gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 72, 0);
        gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 72, 12);
        gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 72, 24);
        gl.enableVertexAttribArray(3); gl.vertexAttribPointer(3, 4, gl.FLOAT, false, 72, 32);
        gl.enableVertexAttribArray(4); gl.vertexAttribIPointer(4, 4, gl.UNSIGNED_SHORT, 72, 48);
        gl.enableVertexAttribArray(5); gl.vertexAttribPointer(5, 4, gl.FLOAT, false, 72, 56);
        gl.bindVertexArray(null);
        this.meshes.push({ vao, vb, ib, vbCap: vbData.byteLength, ibCap: ibData.byteLength, indexCount });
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

    // O(1) in-place dynamic terrain chunk mesh buffer recycling (ZERO unbounded growth!)
    if (typeof ex.nexus_dirty_mesh_count === "function") {
      const dirtyMeshCnt = ex.nexus_dirty_mesh_count();
      if (dirtyMeshCnt > 0) {
        gl.bindVertexArray(null);
        for (let d = 0; d < dirtyMeshCnt; d++) {
          const mid = ex.nexus_dirty_mesh_id(d);
          if (mid >= 0 && mid < this.meshes.length) {
            const vbData = wasm.viewU8(ex.nexus_mesh_vb_ptr(mid), ex.nexus_mesh_vb_len(mid));
            const ibData = wasm.viewU8(ex.nexus_mesh_ib_ptr(mid), ex.nexus_mesh_ib_len(mid));
            const indexCount = ex.nexus_mesh_index_count(mid);
            let m = this.meshes[mid];
            if (vbData.byteLength === 0 || ibData.byteLength === 0 || indexCount === 0) {
              if (m) m.indexCount = 0;
              continue;
            }
            if (!m) {
              const vao = gl.createVertexArray();
              const vb = gl.createBuffer();
              const ib = gl.createBuffer();
              gl.bindVertexArray(vao);
              gl.bindBuffer(gl.ARRAY_BUFFER, vb); gl.bufferData(gl.ARRAY_BUFFER, vbData, gl.DYNAMIC_DRAW);
              gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, ib); gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, ibData, gl.DYNAMIC_DRAW);
              gl.enableVertexAttribArray(0); gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 72, 0);
              gl.enableVertexAttribArray(1); gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 72, 12);
              gl.enableVertexAttribArray(2); gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 72, 24);
              gl.enableVertexAttribArray(3); gl.vertexAttribPointer(3, 4, gl.FLOAT, false, 72, 32);
              gl.enableVertexAttribArray(4); gl.vertexAttribIPointer(4, 4, gl.UNSIGNED_SHORT, 72, 48);
              gl.enableVertexAttribArray(5); gl.vertexAttribPointer(5, 4, gl.FLOAT, false, 72, 56);
              gl.bindVertexArray(null);
              this.meshes[mid] = { vao, vb, ib, vbCap: vbData.byteLength, ibCap: ibData.byteLength, indexCount };
              continue;
            }
            gl.bindBuffer(gl.ARRAY_BUFFER, m.vb);
            if (vbData.byteLength <= m.vbCap) {
              gl.bufferSubData(gl.ARRAY_BUFFER, 0, vbData);
            } else {
              m.vbCap = Math.max(vbData.byteLength, m.vbCap * 2);
              gl.bufferData(gl.ARRAY_BUFFER, m.vbCap, gl.DYNAMIC_DRAW);
              gl.bufferSubData(gl.ARRAY_BUFFER, 0, vbData);
            }
            gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, m.ib);
            if (ibData.byteLength <= m.ibCap) {
              gl.bufferSubData(gl.ELEMENT_ARRAY_BUFFER, 0, ibData);
            } else {
              m.ibCap = Math.max(ibData.byteLength, m.ibCap * 2);
              gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, m.ibCap, gl.DYNAMIC_DRAW);
              gl.bufferSubData(gl.ELEMENT_ARRAY_BUFFER, 0, ibData);
            }
            m.indexCount = indexCount;
          }
        }
        ex.nexus_clear_dirty_meshes();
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

  drawSceneMeshes(packets, packetCount, drawsBytes, mirrorActive, isMirrorPass) {
    const gl = this.gl;
    let activeProg = this.meshProg;
    gl.useProgram(this.meshProg);
    gl.uniform1f(this.meshTonemapLoc, isMirrorPass ? 1.0 : 0.0);
    if (this.meshInstancedLoc) gl.uniform1i(this.meshInstancedLoc, 0);
    gl.activeTexture(gl.TEXTURE0);
    let lastTex = null;
    let lastCull = -1;
    let curInstanced = 0;
    const drawsLen = drawsBytes ? drawsBytes.byteLength : 0;
    for (let blendPass = 0; blendPass < 2; blendPass++) {
      if (blendPass === 1) {
        gl.enable(gl.BLEND);
        gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
        gl.depthMask(false);
      } else {
        gl.disable(gl.BLEND);
        gl.depthMask(true);
      }
      for (let i = 0; i < packetCount; i++) {
        const base = i * PACKET_WORDS;
        const meshId = packets[base];
        const matId = packets[base + 1];
        const idxCount = packets[base + 2];
        const drawOff = packets[base + 3];
        const matOff = packets[base + 4];
        const boneCnt = packets[base + 6];
        const hasTex = packets[base + 7];
        const texId = packets[base + 8];
        const doubleSided = packets[base + 9];
        const matFlags = packets[base + 10];
        const isMirrorMat = (matFlags & MAT_MIRROR_FLAG) !== 0;
        if (isMirrorPass && isMirrorMat) continue;
        if (!isMirrorPass && (matFlags & MAT_HIDE_IN_MAIN_FLAG) !== 0) continue;
        const isBlend = (matFlags & MAT_ALPHA_BLEND_FLAG) !== 0;
        if ((blendPass === 1) !== isBlend) continue;

        const mesh = this.meshes[meshId];
        if (!mesh || idxCount === 0) continue;

        const custom = this.customProgs.get(matId);
        const wantProg = custom ? custom.prog : this.meshProg;
        if (wantProg !== activeProg) {
          gl.useProgram(wantProg);
          const tmLoc = custom ? custom.tmLoc : this.meshTonemapLoc;
          if (tmLoc) gl.uniform1f(tmLoc, isMirrorPass ? 1.0 : 0.0);
          activeProg = wantProg;
          curInstanced = -1;
        }

        const noCull = isMirrorPass || doubleSided || (matFlags & MAT_DOUBLE_SIDED_FLAG) !== 0;
        const wantCull = noCull ? 0 : 1;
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
        gl.bindVertexArray(mesh.vao);

        let runLen = 1;
        if (!custom && boneCnt === 0 && drawsBytes && drawOff + 128 <= drawsLen) {
          while (i + runLen < packetCount && runLen < 64) {
            const qb = (i + runLen) * PACKET_WORDS;
            if (packets[qb] !== meshId || packets[qb + 1] !== matId || packets[qb + 2] !== idxCount ||
                packets[qb + 6] !== 0 || packets[qb + 7] !== hasTex || packets[qb + 8] !== texId ||
                packets[qb + 9] !== doubleSided || packets[qb + 10] !== matFlags ||
                packets[qb + 3] + 128 > drawsLen) {
              break;
            }
            runLen++;
          }
        }
        if (runLen > 1) {
          for (let k = 0; k < runLen; k++) {
            const off = packets[(i + k) * PACKET_WORDS + 3];
            this.instStage.set(drawsBytes.subarray(off, off + 64), k * 64);
            this.instStage.set(drawsBytes.subarray(off + 64, off + 128), 64 * 64 + k * 64);
          }
          gl.bindBuffer(gl.UNIFORM_BUFFER, this.instUbo);
          gl.bufferSubData(gl.UNIFORM_BUFFER, 0, this.instStage.subarray(0, runLen * 64));
          gl.bufferSubData(gl.UNIFORM_BUFFER, 64 * 64, this.instStage.subarray(64 * 64, 64 * 64 + runLen * 64));
          if (curInstanced !== 1 && this.meshInstancedLoc) {
            gl.uniform1i(this.meshInstancedLoc, 1);
            curInstanced = 1;
          }
          gl.drawElementsInstanced(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0, runLen);
          if (!isMirrorPass) {
            this.lastInstancedDraws++;
            this.lastInstancedInstances += runLen;
          }
          i += runLen - 1;
        } else {
          if (!custom && curInstanced !== 0 && this.meshInstancedLoc) {
            gl.uniform1i(this.meshInstancedLoc, 0);
            curInstanced = 0;
          }
          gl.bindBufferRange(gl.UNIFORM_BUFFER, 2, this.drawUbo, drawOff, UNIFORM_STRIDE);
          gl.drawElements(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0);
        }
      }
    }
    if (activeProg === this.meshProg && this.meshInstancedLoc) gl.uniform1i(this.meshInstancedLoc, 0);
    gl.disable(gl.BLEND);
    gl.depthMask(true);
  }

  renderEye(wasm, epoch, targetFbo, viewport, eyeIdx) {
    this.render(wasm, epoch, targetFbo, viewport, eyeIdx);
  }

  render(wasm, epoch, targetFbo = null, targetViewport = null, eyeIdx = 0) {
    const gl = this.gl;
    const w = targetViewport ? Math.max(2, targetViewport.width | 0) : this.canvas.width;
    const h = targetViewport ? Math.max(2, targetViewport.height | 0) : this.canvas.height;
    if (w < 2 || h < 2) return;
    this.ensurePostTargets(w, h);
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
      gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
      if (boneCount > this.boneTexCap) {
        const nextRows = Math.max(boneCount, this.boneTexCap * 2, 512);
        gl.texImage2D(gl.TEXTURE_2D, 0, gl.RGBA32F, 4, nextRows, 0, gl.RGBA, gl.FLOAT, null);
        this.boneTexCap = nextRows;
      }
      gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, 0, 4, boneCount, gl.RGBA, gl.FLOAT, boneFloats);
    }

    // PASS 1: 1024x1024 Directional Shadow Map Depth Pass (eye 0 / mono only)
    this.lastInstancedDraws = 0;
    this.lastInstancedInstances = 0;
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 6, this.instUbo);
    if (eyeIdx === 0) {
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
      let shInst = 0;
      if (this.shadowInstancedLoc) gl.uniform1i(this.shadowInstancedLoc, 0);
      for (let i = 0; i < packetCount; i++) {
        const base = i * PACKET_WORDS;
        const meshId = packets[base];
        const idxCount = packets[base + 2];
        const drawOff = packets[base + 3];
        const boneCnt = packets[base + 6];
        const matFlags = packets[base + 10];
        if ((matFlags & (MAT_MIRROR_FLAG | MAT_WATER_FLAG | MAT_ALPHA_BLEND_FLAG)) !== 0) continue;
        const mesh = this.meshes[meshId];
        if (!mesh || idxCount === 0) continue;
        gl.bindVertexArray(mesh.vao);
        let runLen = 1;
        if (boneCnt === 0 && drawOff + 64 <= drawsBytes.byteLength) {
          while (i + runLen < packetCount && runLen < 64) {
            const qb = (i + runLen) * PACKET_WORDS;
            if (packets[qb] !== meshId || packets[qb + 2] !== idxCount || packets[qb + 6] !== 0 ||
                (packets[qb + 10] & (MAT_MIRROR_FLAG | MAT_WATER_FLAG | MAT_ALPHA_BLEND_FLAG)) !== 0 ||
                packets[qb + 3] + 64 > drawsBytes.byteLength) {
              break;
            }
            runLen++;
          }
        }
        if (runLen > 1) {
          for (let k = 0; k < runLen; k++) {
            const off = packets[(i + k) * PACKET_WORDS + 3];
            this.instStage.set(drawsBytes.subarray(off, off + 64), k * 64);
          }
          gl.bindBuffer(gl.UNIFORM_BUFFER, this.instUbo);
          gl.bufferSubData(gl.UNIFORM_BUFFER, 0, this.instStage.subarray(0, runLen * 64));
          if (shInst !== 1 && this.shadowInstancedLoc) {
            gl.uniform1i(this.shadowInstancedLoc, 1);
            shInst = 1;
          }
          gl.drawElementsInstanced(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0, runLen);
          i += runLen - 1;
        } else {
          if (shInst !== 0 && this.shadowInstancedLoc) {
            gl.uniform1i(this.shadowInstancedLoc, 0);
            shInst = 0;
          }
          gl.bindBufferRange(gl.UNIFORM_BUFFER, 2, this.drawUbo, drawOff, UNIFORM_STRIDE);
          gl.drawElements(gl.TRIANGLES, idxCount, gl.UNSIGNED_INT, 0);
        }
      }
      if (this.shadowInstancedLoc) gl.uniform1i(this.shadowInstancedLoc, 0);
      gl.disable(gl.POLYGON_OFFSET_FILL);
    }

    // Bind shadow map on TEXTURE2 for Mirror & Main passes
    gl.activeTexture(gl.TEXTURE2);
    gl.bindTexture(gl.TEXTURE_2D, this.shadowTex);

    // PASS 2: 512x512 Planar Avatar Mirror Pass (eye 0 / mono only)
    if (eyeIdx === 0 && mirrorActive && mCamBytes.byteLength > 0) {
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
      gl.uniform1f(this.skyTonemapLoc, 1.0);
      gl.bindVertexArray(this.skyVao);
      gl.drawArrays(gl.TRIANGLES, 0, 3);

      gl.depthMask(true);
      gl.depthFunc(gl.LESS);
      this.drawSceneMeshes(packets, packetCount, drawsBytes, false, true);
    }

    // PASS 3: Main HDR Scene Pass into reusable offscreen `sceneFbo`
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.camUbo, camBytes, "camUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 0, this.camUbo);
    this.uploadDynamicBuf(gl.UNIFORM_BUFFER, this.skyUbo, skyBytes, "skyUboCap");
    gl.bindBufferBase(gl.UNIFORM_BUFFER, 3, this.skyUbo);

    gl.bindFramebuffer(gl.FRAMEBUFFER, this.sceneFbo);
    gl.viewport(0, 0, w, h);
    gl.clearColor(0.12, 0.22, 0.42, 1.0);
    gl.clearDepth(1.0);
    gl.depthMask(true);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);

    // Sky dome (Rayleigh+Mie gradient, sunlit billowing clouds, twilight stars)
    gl.disable(gl.CULL_FACE);
    gl.enable(gl.DEPTH_TEST);
    gl.depthFunc(gl.LEQUAL);
    gl.depthMask(false);
    gl.useProgram(this.skyProg);
    gl.uniform1f(this.skyTonemapLoc, 0.0);
    gl.bindVertexArray(this.skyVao);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // Scene meshes (GGX PBR, MToon, terrain splat, Fresnel water, backlit foliage, 16-tap PCF, alpha passes)
    gl.depthMask(true);
    gl.depthFunc(gl.LESS);
    gl.frontFace(gl.CCW);
    gl.cullFace(gl.BACK);
    this.drawSceneMeshes(packets, packetCount, drawsBytes, mirrorActive, false);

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

    // PASS 6: Multi-pass Half-Res Emissive Bloom + ACES Filmic Tone Mapping + Subtle Vignette
    gl.disable(gl.DEPTH_TEST);
    gl.disable(gl.CULL_FACE);
    gl.disable(gl.BLEND);
    gl.bindVertexArray(this.skyVao);
    const bThresh = this.useHdrFbo ? 0.96 : 0.84;
    const bIntens = this.useHdrFbo ? 0.30 : 0.24;
    const tx = 1.0 / this.bloomW;
    const ty = 1.0 / this.bloomH;

    // 6a. Threshold -> bloomFboA
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomFboA);
    gl.viewport(0, 0, this.bloomW, this.bloomH);
    gl.useProgram(this.bloomThreshProg);
    gl.uniform4f(this.bloomThreshParamsLoc, bThresh, bIntens, 1.06, 0.14);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.sceneColorTex);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // 6b. Horizontal Gaussian Blur -> bloomFboB
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomFboB);
    gl.useProgram(this.bloomBlurProg);
    gl.uniform4f(this.bloomBlurDirLoc, 1.0, 0.0, tx, ty);
    gl.bindTexture(gl.TEXTURE_2D, this.bloomTexA);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // 6c. Vertical Gaussian Blur -> bloomFboA
    gl.bindFramebuffer(gl.FRAMEBUFFER, this.bloomFboA);
    gl.uniform4f(this.bloomBlurDirLoc, 0.0, 1.0, tx, ty);
    gl.bindTexture(gl.TEXTURE_2D, this.bloomTexB);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    // 6d. Composite HDR Scene + Bloom -> ACES Filmic + Vignette onto Swapchain or XR eye viewport
    gl.bindFramebuffer(gl.FRAMEBUFFER, targetFbo || null);
    if (targetViewport) {
      gl.viewport(targetViewport.x, targetViewport.y, targetViewport.width, targetViewport.height);
    } else {
      gl.viewport(0, 0, w, h);
    }
    gl.useProgram(this.bloomCompProg);
    gl.uniform4f(this.bloomCompParamsLoc, bThresh, bIntens, 1.06, 0.14);
    gl.activeTexture(gl.TEXTURE0);
    gl.bindTexture(gl.TEXTURE_2D, this.sceneColorTex);
    gl.activeTexture(gl.TEXTURE1);
    gl.bindTexture(gl.TEXTURE_2D, this.bloomTexA);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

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
    this.micSource = null;
    this.micProcessor = null;
    this.micSinkGain = null;
    this.micVoiceQueue = [];
    this.micResampAcc = [];
    this.micResampPhase = 0;
    this.analyser = null;
    this.pcmBuf = new Float32Array(512);
    this.micActive = false;
    this.muted = false;
    this.voicePanner = null;
    this.voiceGain = null;
    this.voicePlayheadTime = 0;
    this.ambientReady = false;
    this.surfGain = null;
    this.windGain = null;
    this.hearthGain = null;
    this.noiseBuf = null;
  }

  ensureContext() {
    if (this.ctx) {
      if (this.ctx.state === "suspended") this.ctx.resume().catch(() => {});
      if (!this.ambientReady && this.ctx.state === "running") this.initAmbientBeds();
      return this.ctx;
    }
    const AudioCtx = window.AudioContext || window.webkitAudioContext;
    if (!AudioCtx) return null;
    this.ctx = new AudioCtx();
    if (this.ctx.state === "running") this.initAmbientBeds();
    return this.ctx;
  }

  initAmbientBeds() {
    if (this.ambientReady || !this.ctx) return;
    this.ambientReady = true;
    const ctx = this.ctx;
    const sr = ctx.sampleRate;
    const len = sr * 2;
    const buf = ctx.createBuffer(1, len, sr);
    const data = buf.getChannelData(0);
    let last = 0;
    for (let i = 0; i < len; i++) {
      const w = Math.random() * 2 - 1;
      last = (last + 0.04 * w) / 1.04;
      data[i] = Math.max(-1, Math.min(1, last * 2.8));
    }
    this.noiseBuf = buf;

    const mkBed = (type, freq, q) => {
      const src = ctx.createBufferSource();
      src.buffer = buf;
      src.loop = true;
      const filt = ctx.createBiquadFilter();
      filt.type = type;
      filt.frequency.value = freq;
      filt.Q.value = q;
      const gain = ctx.createGain();
      gain.gain.value = 0.0001;
      src.connect(filt);
      filt.connect(gain);
      gain.connect(ctx.destination);
      src.start();
      return gain;
    };
    this.surfGain = mkBed("lowpass", 260, 0.8);
    this.windGain = mkBed("bandpass", 520, 1.4);
    this.hearthGain = mkBed("bandpass", 1550, 2.2);
  }

  updateAmbient(amb) {
    if (!this.ctx || this.ctx.state !== "running" || !amb) return;
    if (!this.ambientReady) this.initAmbientBeds();
    const now = this.ctx.currentTime;
    if (this.surfGain) this.surfGain.gain.setTargetAtTime(Math.min(0.11, (amb.surf || 0) * 0.10), now, 0.12);
    if (this.windGain) this.windGain.gain.setTargetAtTime(Math.min(0.08, (amb.wind || 0) * 0.07), now, 0.12);
    if (this.hearthGain) this.hearthGain.gain.setTargetAtTime(Math.min(0.07, (amb.hearth || 0) * 0.06), now, 0.12);
    if (amb.step) this.playFootstep(amb.mat | 0, amb.gain || 0.45);
  }

  playFootstep(matId, stepGain) {
    if (!this.ctx || this.ctx.state !== "running" || !this.noiseBuf) return;
    const ctx = this.ctx;
    const now = ctx.currentTime;
    const src = ctx.createBufferSource();
    src.buffer = this.noiseBuf;
    const filt = ctx.createBiquadFilter();
    const gain = ctx.createGain();
    // 0=Stone, 1=Wood, 2=Grass, 3=Sand, 4=ShallowWater
    const freqs = [950, 380, 1400, 2100, 1800];
    const durs = [0.065, 0.08, 0.09, 0.11, 0.14];
    filt.type = matId === 1 ? "lowpass" : "bandpass";
    filt.frequency.value = freqs[matId] || 900;
    filt.Q.value = matId === 4 ? 0.9 : 1.6;
    const vol = Math.max(0.02, Math.min(0.22, stepGain * 0.24));
    const dur = durs[matId] || 0.08;
    gain.gain.setValueAtTime(vol, now);
    gain.gain.exponentialRampToValueAtTime(0.0005, now + dur);
    src.connect(filt);
    filt.connect(gain);
    gain.connect(ctx.destination);
    src.start(now, Math.random() * 1.4, dur + 0.02);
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
      if (this.micProcessor) {
        this.micProcessor.onaudioprocess = null;
        try { this.micProcessor.disconnect(); } catch (_err) {}
        this.micProcessor = null;
      }
      if (this.micSinkGain) {
        try { this.micSinkGain.disconnect(); } catch (_err) {}
        this.micSinkGain = null;
      }
      if (this.micSource) {
        try { this.micSource.disconnect(); } catch (_err) {}
        this.micSource = null;
      }
      if (this.micStream) {
        for (const t of this.micStream.getTracks()) t.stop();
        this.micStream = null;
      }
      this.micVoiceQueue.length = 0;
      this.micResampAcc.length = 0;
      this.micResampPhase = 0;
      this.analyser = null;
      this.micActive = false;
      return false;
    }
    if (this.muted) {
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
    this.micSource = src;
    this.micStream = stream;
    this.analyser = analyser;
    this.micVoiceQueue.length = 0;
    this.micResampAcc.length = 0;
    this.micResampPhase = 0;
    if (typeof ctx.createScriptProcessor === "function") {
      const proc = ctx.createScriptProcessor(1024, 1, 1);
      const sink = ctx.createGain();
      sink.gain.value = 0.0;
      const inRate = ctx.sampleRate || 48000;
      const step = inRate / 16000;
      proc.onaudioprocess = (ev) => {
        if (!this.micActive || this.muted) return;
        const input = ev.inputBuffer.getChannelData(0);
        const len = input.length;
        let pos = this.micResampPhase;
        while (pos < len) {
          const i0 = Math.floor(pos);
          const i1 = Math.min(len - 1, i0 + 1);
          const frac = pos - i0;
          const s = input[i0] + (input[i1] - input[i0]) * frac;
          const clamped = Math.max(-1, Math.min(1, s));
          this.micResampAcc.push((clamped * 32767) | 0);
          pos += step;
        }
        this.micResampPhase = pos - len;
        while (this.micResampAcc.length >= 320) {
          const frame = new Int16Array(320);
          for (let i = 0; i < 320; i++) frame[i] = this.micResampAcc[i];
          this.micResampAcc.splice(0, 320);
          if (this.micVoiceQueue.length >= 8) this.micVoiceQueue.shift();
          this.micVoiceQueue.push(frame);
        }
      };
      src.connect(proc);
      proc.connect(sink);
      sink.connect(ctx.destination);
      this.micProcessor = proc;
      this.micSinkGain = sink;
    }
    this.micActive = true;
    return true;
  }

  sampleIntoWasm(wasm) {
    if (!this.micActive || !this.analyser || !this.ctx || this.muted) return;
    this.analyser.getFloatTimeDomainData(this.pcmBuf);
    wasm.pushMicPcm(this.pcmBuf, this.ctx.sampleRate);
  }

  drainMicVoiceFrames(wasm) {
    if (!this.micActive || this.muted || !wasm || this.micVoiceQueue.length === 0) return 0;
    let sent = 0;
    while (sent < 4 && this.micVoiceQueue.length > 0) {
      const frame = this.micVoiceQueue.shift();
      if (wasm.pushVoicePcm(frame) > 0) sent++;
    }
    return sent;
  }

  playRemoteVoiceFrame(frame) {
    if (!frame || !frame.pcm || frame.pcm.length === 0 || this.muted) return;
    if (!this.ctx || this.ctx.state !== "running") return;
    const ctx = this.ctx;
    if (!this.voicePanner) {
      const panner = ctx.createPanner();
      panner.panningModel = "HRTF";
      panner.distanceModel = "inverse";
      panner.refDistance = 1.5;
      panner.maxDistance = 32;
      panner.rolloffFactor = 1.0;
      const gain = ctx.createGain();
      gain.gain.value = 0.92;
      gain.connect(panner);
      panner.connect(ctx.destination);
      this.voicePanner = panner;
      this.voiceGain = gain;
      this.voicePlayheadTime = ctx.currentTime + 0.02;
    }
    if (this.voicePanner.positionX) {
      this.voicePanner.positionX.value = Number.isFinite(frame.x) ? frame.x : 0;
      this.voicePanner.positionY.value = Number.isFinite(frame.y) ? frame.y : 1.55;
      this.voicePanner.positionZ.value = Number.isFinite(frame.z) ? frame.z : 0;
    }
    const pcm = frame.pcm;
    const buf = ctx.createBuffer(1, pcm.length, 16000);
    const ch = buf.getChannelData(0);
    for (let i = 0; i < pcm.length; i++) {
      ch[i] = pcm[i] / 32768.0;
    }
    const now = ctx.currentTime;
    if (this.voicePlayheadTime < now + 0.008 || this.voicePlayheadTime > now + 0.18) {
      this.voicePlayheadTime = now + 0.02;
    }
    const src = ctx.createBufferSource();
    src.buffer = buf;
    src.connect(this.voiceGain);
    src.start(this.voicePlayheadTime);
    this.voicePlayheadTime += buf.duration;
  }

  updateListenerPose(listener) {
    if (!this.ctx || !listener) return;
    const l = this.ctx.listener;
    if (l.positionX) {
      l.positionX.value = listener.x || 0;
      l.positionY.value = listener.y || 1.5;
      l.positionZ.value = listener.z || 0;
    }
    if (l.forwardX && typeof listener.fx === "number") {
      l.forwardX.value = listener.fx;
      l.forwardY.value = listener.fy || 0;
      l.forwardZ.value = listener.fz || -1;
      l.upX.value = 0;
      l.upY.value = 1;
      l.upZ.value = 0;
    }
  }
}

// =========================================================================
// Stage 2 Helpers: Hex/Profile, PNG Decode, IndexedDB Worlds, WebRTC Voice/Screen
// =========================================================================

function bytesToHex(u8) {
  let s = "";
  for (let i = 0; i < u8.length; i++) s += u8[i].toString(16).padStart(2, "0");
  return s;
}

function hexToBytes(hex) {
  if (typeof hex !== "string" || (hex.length & 1) !== 0) return null;
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) {
    const v = parseInt(hex.slice(i * 2, i * 2 + 2), 16);
    if (!Number.isFinite(v)) return null;
    out[i] = v;
  }
  return out;
}

function loadOrCreateProfile() {
  let stored = null;
  try {
    const raw = localStorage.getItem(PROFILE_STORAGE_KEY);
    if (raw) stored = JSON.parse(raw);
  } catch (_err) {}
  let seedBytes = stored && typeof stored.seedHex === "string" && stored.seedHex.length === 64
    ? hexToBytes(stored.seedHex)
    : null;
  if (!seedBytes || seedBytes.byteLength !== 32) {
    seedBytes = new Uint8Array(32);
    crypto.getRandomValues(seedBytes);
    stored = null;
  }
  const seedHex = bytesToHex(seedBytes);
  const profile = {
    seedHex,
    name: (stored && typeof stored.name === "string" && stored.name.trim())
      ? stored.name.trim().slice(0, 32)
      : `Traveler-${seedHex.slice(0, 4)}`,
    avatar: (stored && typeof stored.avatar === "string") ? stored.avatar : "vita.vrm"
  };
  try {
    localStorage.setItem(PROFILE_STORAGE_KEY, JSON.stringify(profile));
  } catch (_err) {}
  return { profile, seedBytes };
}

function saveProfileToStorage(profile) {
  try {
    localStorage.setItem(PROFILE_STORAGE_KEY, JSON.stringify(profile));
  } catch (_err) {}
}

async function decodePngToRgba(bytes) {
  const blob = new Blob([bytes], { type: "image/png" });
  const bmp = await createImageBitmap(blob);
  try {
    const w = bmp.width;
    const h = bmp.height;
    let ctx;
    if (typeof OffscreenCanvas !== "undefined") {
      const c = new OffscreenCanvas(w, h);
      ctx = c.getContext("2d");
    } else {
      const c = document.createElement("canvas");
      c.width = w;
      c.height = h;
      ctx = c.getContext("2d");
    }
    ctx.drawImage(bmp, 0, 0);
    const img = ctx.getImageData(0, 0, w, h);
    return { w, h, rgba: new Uint8Array(img.data.buffer) };
  } finally {
    if (typeof bmp.close === "function") bmp.close();
  }
}

class NexusWorldsDB {
  constructor() {
    this.db = null;
  }

  async open() {
    if (this.db) return this.db;
    if (typeof indexedDB === "undefined") return null;
    try {
      this.db = await new Promise((resolve, reject) => {
        const req = indexedDB.open("nexus", 1);
        req.onupgradeneeded = () => {
          const db = req.result;
          if (!db.objectStoreNames.contains("worlds")) {
            db.createObjectStore("worlds", { keyPath: "worldId" });
          }
        };
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => reject(req.error);
      });
      return this.db;
    } catch (_err) {
      return null;
    }
  }

  async getAll() {
    const db = await this.open();
    if (!db) return [];
    try {
      return await new Promise((resolve, reject) => {
        const tx = db.transaction("worlds", "readonly");
        const req = tx.objectStore("worlds").getAll();
        req.onsuccess = () => resolve(req.result || []);
        req.onerror = () => reject(req.error);
      });
    } catch (_err) {
      return [];
    }
  }

  async put(worldId, bytes, title = "") {
    const db = await this.open();
    if (!db || !worldId || !bytes || bytes.byteLength === 0) return false;
    try {
      const copy = bytes instanceof Uint8Array ? bytes.slice() : new Uint8Array(bytes);
      await new Promise((resolve, reject) => {
        const tx = db.transaction("worlds", "readwrite");
        tx.objectStore("worlds").put({
          worldId,
          title,
          bytes: copy,
          updatedMs: Date.now()
        });
        tx.oncomplete = () => resolve(true);
        tx.onerror = () => reject(tx.error);
      });
      return true;
    } catch (_err) {
      return false;
    }
  }

  async delete(worldId) {
    const db = await this.open();
    if (!db || !worldId) return false;
    try {
      await new Promise((resolve, reject) => {
        const tx = db.transaction("worlds", "readwrite");
        tx.objectStore("worlds").delete(worldId);
        tx.oncomplete = () => resolve(true);
        tx.onerror = () => reject(tx.error);
      });
      return true;
    } catch (_err) {
      return false;
    }
  }
}

class NexusRtcManager {
  constructor(wasm, audio, flushRelayFn, onRemoteScreenFn) {
    this.wasm = wasm;
    this.audio = audio;
    this.flushRelay = flushRelayFn;
    this.onRemoteScreen = onRemoteScreenFn;
    this.peers = new Map(); // peerHex -> { pc, polite, makingOffer, ignoreOffer, isSettingRemoteAnswerPending, audioSender, videoSender, remoteAudio, remoteScreenStream }
    this.peerMix = new Map(); // peerHex -> { muted, volume }
    this.localAudioStream = null;
    this.localScreenStream = null;
    this.iceConfig = { iceServers: [{ urls: "stun:stun.l.google.com:19302" }] };
  }

  getPeerMix(peerHex) {
    let m = this.peerMix.get(peerHex);
    if (!m) {
      m = { muted: false, volume: 1.0 };
      this.peerMix.set(peerHex, m);
    }
    return m;
  }

  setPeerMuted(peerHex, muted) {
    const m = this.getPeerMix(peerHex);
    m.muted = !!muted;
    const p = this.peers.get(peerHex);
    if (p && p.remoteAudio && p.remoteAudio.gain) {
      p.remoteAudio.gain.gain.value = m.muted ? 0 : m.volume;
    }
  }

  setPeerVolume(peerHex, volume) {
    const m = this.getPeerMix(peerHex);
    m.volume = Math.max(0, Math.min(2, Number(volume) || 0));
    const p = this.peers.get(peerHex);
    if (p && p.remoteAudio && p.remoteAudio.gain) {
      p.remoteAudio.gain.gain.value = m.muted ? 0 : m.volume;
    }
  }

  hasActiveMediaOrPeers() {
    return this.peers.size > 0 || !!this.localAudioStream || !!this.localScreenStream;
  }

  hasRemoteAudio() {
    for (const p of this.peers.values()) {
      if (p.remoteAudio) return true;
    }
    return false;
  }

  ensurePeer(peerHex) {
    if (!peerHex || typeof RTCPeerConnection === "undefined") return null;
    const existing = this.peers.get(peerHex);
    if (existing) return existing;

    const pc = new RTCPeerConnection(this.iceConfig);
    const state = {
      peerHex,
      pc,
      polite: this.wasm.rtcIsPolite(peerHex),
      makingOffer: false,
      ignoreOffer: false,
      isSettingRemoteAnswerPending: false,
      audioSender: null,
      videoSender: null,
      remoteAudio: null,
      remoteScreenStream: null
    };
    this.peers.set(peerHex, state);

    pc.onnegotiationneeded = async () => {
      try {
        state.makingOffer = true;
        await pc.setLocalDescription();
        if (pc.localDescription) {
          const kind = pc.localDescription.type === "offer" ? 1 : 2;
          this.wasm.rtcSend(peerHex, kind, JSON.stringify({
            type: pc.localDescription.type,
            sdp: pc.localDescription.sdp
          }));
          this.flushRelay();
        }
      } catch (_err) {
      } finally {
        state.makingOffer = false;
      }
    };

    pc.onicecandidate = (ev) => {
      if (!ev.candidate) return;
      this.wasm.rtcSend(peerHex, 3, JSON.stringify({
        candidate: ev.candidate.candidate,
        sdpMid: ev.candidate.sdpMid,
        sdpMLineIndex: ev.candidate.sdpMLineIndex
      }));
      this.flushRelay();
    };

    pc.ontrack = (ev) => {
      const track = ev.track;
      const stream = (ev.streams && ev.streams[0]) ? ev.streams[0] : new MediaStream([track]);
      if (track.kind === "audio") {
        this._attachRemoteAudio(state, stream);
        track.onended = () => this._detachRemoteAudio(state);
      } else if (track.kind === "video") {
        state.remoteScreenStream = stream;
        if (this.onRemoteScreen) this.onRemoteScreen(peerHex, stream);
        track.onended = () => {
          state.remoteScreenStream = null;
          if (this.onRemoteScreen) this.onRemoteScreen(peerHex, null);
        };
      }
    };

    pc.onconnectionstatechange = () => {
      if (pc.connectionState === "failed" || pc.connectionState === "closed") {
        this.closePeer(peerHex, false);
      }
    };

    // Attach current local tracks if active
    if (this.localAudioStream) {
      const t = this.localAudioStream.getAudioTracks()[0];
      if (t) {
        try { state.audioSender = pc.addTrack(t, this.localAudioStream); } catch (_err) {}
      }
    }
    if (this.localScreenStream) {
      const t = this.localScreenStream.getVideoTracks()[0];
      if (t) {
        try { state.videoSender = pc.addTrack(t, this.localScreenStream); } catch (_err) {}
      }
    }

    return state;
  }

  _attachRemoteAudio(state, stream) {
    this._detachRemoteAudio(state);
    try {
      // Hidden muted <audio> element ensures Chromium pumps WebRTC audio into Web Audio API
      const audioEl = document.createElement("audio");
      audioEl.srcObject = stream;
      audioEl.muted = true;
      audioEl.autoplay = true;
      audioEl.playsInline = true;
      audioEl.play().catch(() => {});

      const ctx = this.audio.ensureContext();
      const source = ctx.createMediaStreamSource(stream);
      const analyser = ctx.createAnalyser();
      analyser.fftSize = 256;
      const gain = ctx.createGain();
      const mix = this.getPeerMix(state.peerHex);
      gain.gain.value = mix.muted ? 0 : mix.volume;

      const panner = ctx.createPanner();
      panner.panningModel = "HRTF";
      panner.distanceModel = "inverse";
      panner.refDistance = 1.5;
      panner.maxDistance = 30;
      panner.rolloffFactor = 1.1;

      source.connect(analyser);
      analyser.connect(gain);
      gain.connect(panner);
      panner.connect(ctx.destination);

      state.remoteAudio = {
        audioEl,
        source,
        analyser,
        gain,
        panner,
        rmsBuf: new Float32Array(analyser.fftSize)
      };
    } catch (_err) {}
  }

  _detachRemoteAudio(state) {
    if (!state || !state.remoteAudio) return;
    const ra = state.remoteAudio;
    state.remoteAudio = null;
    try { ra.source.disconnect(); } catch (_err) {}
    try { ra.analyser.disconnect(); } catch (_err) {}
    try { ra.gain.disconnect(); } catch (_err) {}
    try { ra.panner.disconnect(); } catch (_err) {}
    try { ra.audioEl.srcObject = null; } catch (_err) {}
  }

  async handleSignal(msg) {
    if (!msg || !msg.from) return;
    const peerHex = msg.from;
    const kind = msg.kind | 0;
    if (kind === 5) {
      this.closePeer(peerHex, false);
      return;
    }
    if (kind === 4) {
      return; // track_meta informational
    }
    const state = this.ensurePeer(peerHex);
    if (!state) return;
    const pc = state.pc;

    let payload = null;
    try {
      payload = typeof msg.payload === "string" ? JSON.parse(msg.payload) : msg.payload;
    } catch (_err) {
      return;
    }
    if (!payload) return;

    try {
      if (kind === 1 || kind === 2) {
        const desc = { type: payload.type || (kind === 1 ? "offer" : "answer"), sdp: payload.sdp || "" };
        const readyForOffer = !state.makingOffer &&
          (pc.signalingState === "stable" || state.isSettingRemoteAnswerPending);
        const offerCollision = desc.type === "offer" && !readyForOffer;
        state.ignoreOffer = !state.polite && offerCollision;
        if (state.ignoreOffer) return;

        state.isSettingRemoteAnswerPending = desc.type === "answer";
        await pc.setRemoteDescription(desc);
        state.isSettingRemoteAnswerPending = false;
        if (desc.type === "offer") {
          await pc.setLocalDescription();
          if (pc.localDescription) {
            this.wasm.rtcSend(peerHex, 2, JSON.stringify({
              type: pc.localDescription.type,
              sdp: pc.localDescription.sdp
            }));
            this.flushRelay();
          }
        }
      } else if (kind === 3) {
        try {
          await pc.addIceCandidate(payload);
        } catch (err) {
          if (!state.ignoreOffer) {
            // Ignore late/stale candidates quietly
          }
        }
      }
    } catch (_err) {
      state.isSettingRemoteAnswerPending = false;
    }
  }

  pollSignals() {
    if (typeof this.wasm.ex.nexus_rtc_poll !== "function") return;
    for (let i = 0; i < 16; i++) {
      const msg = this.wasm.rtcPoll();
      if (!msg) break;
      this.handleSignal(msg);
    }
  }

  syncPeers(peerHexList) {
    if (!Array.isArray(peerHexList)) return;
    const activeSet = new Set(peerHexList);
    for (const peerHex of activeSet) {
      if (peerHex && !this.peers.has(peerHex)) {
        this.ensurePeer(peerHex);
      }
    }
    for (const peerHex of Array.from(this.peers.keys())) {
      if (!activeSet.has(peerHex)) {
        this.closePeer(peerHex, false);
      }
    }
  }

  setLocalAudioStream(stream) {
    this.localAudioStream = stream || null;
    const track = stream ? stream.getAudioTracks()[0] || null : null;
    for (const [peerHex, state] of this.peers.entries()) {
      try {
        if (track) {
          if (state.audioSender) {
            state.audioSender.replaceTrack(track).catch(() => {});
          } else {
            state.audioSender = state.pc.addTrack(track, stream);
          }
          this.wasm.rtcSend(peerHex, 4, JSON.stringify({ kind: "audio", active: true }));
        } else if (state.audioSender) {
          state.pc.removeTrack(state.audioSender);
          state.audioSender = null;
          this.wasm.rtcSend(peerHex, 4, JSON.stringify({ kind: "audio", active: false }));
        }
      } catch (_err) {}
    }
    this.flushRelay();
  }

  setLocalScreenStream(stream) {
    this.localScreenStream = stream || null;
    const track = stream ? stream.getVideoTracks()[0] || null : null;
    for (const [peerHex, state] of this.peers.entries()) {
      try {
        if (track) {
          if (state.videoSender) {
            state.videoSender.replaceTrack(track).catch(() => {});
          } else {
            state.videoSender = state.pc.addTrack(track, stream);
          }
          this.wasm.rtcSend(peerHex, 4, JSON.stringify({ kind: "screen", active: true }));
        } else if (state.videoSender) {
          state.pc.removeTrack(state.videoSender);
          state.videoSender = null;
          this.wasm.rtcSend(peerHex, 4, JSON.stringify({ kind: "screen", active: false }));
        }
      } catch (_err) {}
    }
    this.flushRelay();
  }

  updateSpatialAudio(peopleData) {
    if (!peopleData) return;
    if (peopleData.listener) {
      this.audio.updateListenerPose(peopleData.listener);
    }
    const peers = peopleData.peers || [];
    for (const peer of peers) {
      const state = this.peers.get(peer.nodeId);
      if (!state || !state.remoteAudio || !state.remoteAudio.panner) continue;
      const pan = state.remoteAudio.panner;
      if (pan.positionX) {
        pan.positionX.value = peer.x || 0;
        pan.positionY.value = typeof peer.headY === "number" ? peer.headY : ((peer.y || 0) + 1.5);
        pan.positionZ.value = peer.z || 0;
      }
    }
  }

  sampleVoiceLevels() {
    for (const [peerHex, state] of this.peers.entries()) {
      const ra = state.remoteAudio;
      if (!ra || !ra.analyser) continue;
      ra.analyser.getFloatTimeDomainData(ra.rmsBuf);
      let sum = 0;
      for (let i = 0; i < ra.rmsBuf.length; i++) {
        const v = ra.rmsBuf[i];
        sum += v * v;
      }
      const rms = Math.min(1, Math.sqrt(sum / ra.rmsBuf.length) * 3.2);
      this.wasm.peerSetVoiceLevel(peerHex, rms);
    }
  }

  closePeer(peerHex, sendHangup = false) {
    const state = this.peers.get(peerHex);
    if (!state) return;
    this.peers.delete(peerHex);
    if (sendHangup) {
      this.wasm.rtcSend(peerHex, 5, "{}");
      this.flushRelay();
    }
    this._detachRemoteAudio(state);
    if (state.remoteScreenStream && this.onRemoteScreen) {
      this.onRemoteScreen(peerHex, null);
    }
    try { state.pc.close(); } catch (_err) {}
  }

  hangupAll() {
    for (const peerHex of Array.from(this.peers.keys())) {
      this.closePeer(peerHex, true);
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
  const crosshairEl = document.getElementById("crosshair");
  const reticleChargeEl = document.getElementById("reticle-charge");
  const hoverHudEl = document.getElementById("hover-hud");
  const hoverLabelEl = document.getElementById("hover-label");
  const hoverHintEl = document.getElementById("hover-hint");
  const toastEl = document.getElementById("toast");
  const dropOverlay = document.getElementById("drop-overlay");
  const fileInput = document.getElementById("vrm-file-input");

  const audio = new NexusAudio();
  const worldsDb = new NexusWorldsDB();
  let toastTimer = null;
  function showToast(msg) {
    if (!toastEl) return;
    toastEl.textContent = msg;
    toastEl.classList.add("show");
    if (toastTimer) clearTimeout(toastTimer);
    toastTimer = setTimeout(() => toastEl.classList.remove("show"), 2600);
  }

  function isTextInputFocused() {
    const el = document.activeElement;
    if (!el) return false;
    const tag = el.tagName;
    return tag === "INPUT" || tag === "TEXTAREA" || tag === "SELECT" || el.isContentEditable;
  }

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

  // Persistent root identity (localStorage) + fresh per-tab 16-byte nonce BEFORE relay connects
  const { profile, seedBytes } = loadOrCreateProfile();
  const tabNonce = new Uint8Array(16);
  try { crypto.getRandomValues(tabNonce); } catch (_err) {}
  if (typeof wasm.ex.nexus_profile_init === "function") {
    wasm.profileInit(seedBytes, tabNonce, profile.name);
  } else {
    try { wasm.setIdentitySeed(seedBytes); } catch (_err) {}
  }

  // Load persisted friends list into WASM
  try {
    const rawFriends = localStorage.getItem(FRIENDS_STORAGE_KEY);
    if (rawFriends) wasm.friendsLoadJson(rawFriends);
  } catch (_err) {}

  // Restore saved quality setting
  let currentQuality = 1;
  try {
    const savedQ = localStorage.getItem(QUALITY_STORAGE_KEY);
    if (savedQ !== null && savedQ !== "") currentQuality = Math.max(0, Math.min(2, Number(savedQ) | 0));
  } catch (_err) {}
  wasm.setQuality(currentQuality);

  // Parse `?join=<host>&relay=<url>&room=<slug>` or `?room=<slug>` via pure-Glorious parser
  const urlParams = new URLSearchParams(window.location.search);
  const joinParams = wasm.parseJoinUrl(window.location.search || "") || {};
  const initialRoom = joinParams.hasExplicitRoom
    ? joinParams.roomSlug
    : (urlParams.get("room") || "lobby");
  const initialRelayUrl = joinParams.relayUrl || DEFAULT_PUBLIC_IROH_RELAYS[0];
  const pkarrBaseOverride = (urlParams.get("pkarr") || "").trim().replace(/\/+$/, "");
  const pkarrPublishedRooms = [];
  let lastRoomSwitch = "";
  wasm.relaySetUrl(initialRelayUrl);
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

  // 4. Shared Runtime State
  let heldKeys = 0;
  let primaryMouseHeld = false;
  let pendingActions = 0;
  let accumDx = 0;
  let accumDy = 0;
  let accumScroll = 0;
  let dragging = false;
  let lastX = 0;
  let lastY = 0;
  let dragMoved = false;
  let activeToolId = 0;
  let activeGizmoMode = -1;
  let gizmoDragging = false;
  let brushDrawing = false;
  let relayWs = null;
  let relayKeepaliveTimer = null;
  let bgPoseTimer = null;
  let pkarrPollTimer = null;
  let lastPkarrPublishMs = 0;
  let lastSeenPkarrTsUs = 0;
  let lastArchPkarrSyncMs = 0;
  let lastSeenArchPkarrTsUs = 0;
  let lastFrameMs = performance.now();
  let discoveryInFlight = false;
  let discoveryGen = 0;
  let activeExplicitHostHex = "";
  let roomBroadcastChannel = null;
  let roomBroadcastSlug = "";
  const deadPeerUntil = new Map();
  const dialedSince = new Map();
  let isRoomHost = false;
  let relayFallbackIdx = 0;
  let activeRoomSlug = initialRoom;
  let activeRelayUrl = initialRelayUrl;
  let relayStatusText = "Offline / Local P2P";
  let cinemaVideo = null;
  let cinemaStream = null;
  let remoteScreenStreams = new Map();
  let xrController = null;
  const presetCache = new Map();

  // ---- Room Switching Helpers ----
  function resolvePkarrUrl(slug) {
    const raw = wasm.roomPkarrUrl(slug);
    if (!raw) return "";
    if (!pkarrBaseOverride) return raw;
    const idx = raw.indexOf("/pkarr/");
    if (idx >= 0) {
      return `${pkarrBaseOverride}/${raw.slice(idx + 7)}`;
    }
    return raw;
  }

  function switchRoom(slug, explicitHostHex = "") {
    const norm = (slug || "lobby").trim() || "lobby";
    activeRoomSlug = norm;
    wasm.setRoom(norm);
    if (rtc) rtc.hangupAll();
    discoverOrHostRoom(norm, explicitHostHex || "");
    showToast(`Joined room ?room=${norm}`);
  }

  // Seamless Archipelago bridge crossing: update activeRoomSlug & re-publish PKARR for the
  // new room topic while keeping existing relay/peer connections alive & preserving avatar motion!
  function switchRoomSeamless(slug) {
    const norm = (slug || "").trim();
    if (!norm) return;
    activeRoomSlug = norm;
    lastRoomSwitch = norm;
    if (window.__nexusState) {
      window.__nexusState.room = activeRoomSlug;
      window.__nexusState.lastRoomSwitch = lastRoomSwitch;
    }
    setupRoomBroadcastChannel(norm);
    flushRelayTxQueue();
    const hud = wasm.hudJson();
    const gPeerIds = hud && Array.isArray(hud.gossipPeerIds) ? hud.gossipPeerIds.slice(0, 3) : [];
    lastPkarrPublishMs = 0;
    publishRoomPkarr(norm, gPeerIds).catch(() => {});
    showToast(`Crossed bridge -> ${norm}`);
  }

  // Boot-time IndexedDB saved worlds load + 10s autosave poll
  worldsDb.getAll().then((records) => {
    for (const rec of records) {
      if (rec && rec.bytes && rec.bytes.byteLength > 0) {
        wasm.worldsImport(rec.bytes);
      }
    }
  }).catch(() => {});

  setInterval(async () => {
    const dirty = wasm.worldsAutosave();
    if (dirty && dirty.worldId) {
      const bytes = wasm.worldsExport(dirty.worldId);
      if (bytes.byteLength > 0) {
        await worldsDb.put(dirty.worldId, bytes, dirty.title || "");
      }
    }
  }, 10000);

  // ---- Personal Inventory Boot Load (`.nxslot` / `.nxho` base64 persisted in `localStorage`) ----
  function base64ToU8(b64) {
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
  }
  function loadInventoryFromStorage() {
    try {
      const raw = localStorage.getItem(INV_STORAGE_KEY);
      if (!raw) return;
      const packets = JSON.parse(raw);
      if (Array.isArray(packets)) {
        for (const b64 of packets) {
          if (typeof b64 === "string" && b64.length > 0) {
            wasm.inventoryImport(base64ToU8(b64));
          }
        }
      }
    } catch (_err) {}
  }
  loadInventoryFromStorage();

  // ---- 3D Transform Gizmos (`G` Move, `R` Rotate, `X` Scale) ----
  function setGizmoUi(modeId) {
    activeGizmoMode = activeGizmoMode === modeId ? -1 : modeId;
    wasm.gizmoSetMode(activeGizmoMode);
    const names = { "-1": "Off", 0: "Move", 1: "Rotate", 2: "Scale" };
    showToast(`3D Gizmo: ${names[activeGizmoMode] || "Off"}`);
  }

  // ---- Sunken Lounge Cinema + WebRTC Screen Share (`getDisplayMedia`) ----
  function attachCinemaVideoStream(stream) {
    if (!stream) {
      if (cinemaVideo) {
        cinemaVideo.srcObject = null;
      }
      return;
    }
    if (!cinemaVideo) {
      cinemaVideo = document.createElement("video");
      cinemaVideo.muted = true;
      cinemaVideo.playsInline = true;
      cinemaVideo.autoplay = true;
    }
    cinemaVideo.srcObject = stream;
    cinemaVideo.play().catch(() => {});
  }

  function handleRemoteScreenStream(peerHex, stream) {
    if (stream) {
      remoteScreenStreams.set(peerHex, stream);
      if (!cinemaStream) {
        attachCinemaVideoStream(stream);
        wasm.cinemaControl(3, 0);
        showToast("Receiving remote screen share on Lounge Cinema");
      }
    } else {
      remoteScreenStreams.delete(peerHex);
      if (!cinemaStream) {
        const next = remoteScreenStreams.values().next().value || null;
        attachCinemaVideoStream(next);
      }
    }
  }

  function stopLocalScreenShare() {
    if (cinemaStream) {
      for (const tr of cinemaStream.getTracks()) tr.stop();
      cinemaStream = null;
    }
    rtc.setLocalScreenStream(null);
    const nextRemote = remoteScreenStreams.values().next().value || null;
    attachCinemaVideoStream(nextRemote);
  }

  async function startCinemaScreenShare() {
    if (urlParams.get("offline") === "1") {
      showToast("Offline mode — screen share disabled");
      return;
    }
    if (cinemaStream) {
      stopLocalScreenShare();
      showToast("Stopped screen share");
      return;
    }
    if (!navigator.mediaDevices || !navigator.mediaDevices.getDisplayMedia) {
      showToast("Screen share unavailable in this browser");
      return;
    }
    try {
      const stream = await navigator.mediaDevices.getDisplayMedia({ video: true, audio: false });
      cinemaStream = stream;
      attachCinemaVideoStream(stream);
      wasm.cinemaControl(3, 0);
      rtc.setLocalScreenStream(stream);
      const vTrack = stream.getVideoTracks()[0];
      if (vTrack) vTrack.onended = () => stopLocalScreenShare();
      showToast("Streaming screen to Lounge Cinema & peers!");
    } catch (_err) {
      showToast("Screen share cancelled");
    }
  }
  const toggleScreenShare = startCinemaScreenShare;

  function selectToolUi(id) {
    activeToolId = id;
    wasm.setTool(id);
    const colors = ["#ffffff", "#38bdf8", "#4ade80", "#c084fc", "#f59e0b", "#22d3ee"];
    const names = ["Grab", "Inspect", "Toolgun", "Glue", "3D Draw", "Wire"];
    if (crosshairEl) crosshairEl.style.background = colors[id] || "#ffffff";
    if (names[id]) showToast(`Tool: ${names[id]}`);
  }

  // Public n0 Iroh Relay (iroh-relay-v3/v2/v1) + Race-Free `dns.iroh.link/pkarr` Discovery
  function flushRelayTxQueue() {
    if (!relayWs || relayWs.readyState !== WebSocket.OPEN) return;
    const frames = wasm.drainRelayWsTx();
    for (const f of frames) {
      if (f.byteLength > 0) {
        try { relayWs.send(f); } catch (_err) { break; }
      }
    }
  }

  const rtc = new NexusRtcManager(wasm, audio, flushRelayTxQueue, handleRemoteScreenStream);

  function markPeerDead(hex, durationMs = 20000) {
    if (!hex) return;
    const now = Date.now();
    if (deadPeerUntil.size >= 64) {
      for (const [k, exp] of deadPeerUntil.entries()) {
        if (exp <= now) deadPeerUntil.delete(k);
      }
      if (deadPeerUntil.size >= 64) {
        const firstKey = deadPeerUntil.keys().next().value;
        if (firstKey) deadPeerUntil.delete(firstKey);
      }
    }
    deadPeerUntil.set(hex, now + durationMs);
    dialedSince.delete(hex);
  }

  function isPeerDead(hex) {
    if (!hex) return true;
    const exp = deadPeerUntil.get(hex);
    if (!exp) return false;
    if (exp <= Date.now()) {
      deadPeerUntil.delete(hex);
      return false;
    }
    return true;
  }

  function clearDiscoveryTimers() {
    if (pkarrPollTimer) { clearTimeout(pkarrPollTimer); pkarrPollTimer = null; }
  }

  function closeRoomBroadcastChannel() {
    if (roomBroadcastChannel) {
      try { roomBroadcastChannel.close(); } catch (_err) {}
      roomBroadcastChannel = null;
      roomBroadcastSlug = "";
    }
  }

  function sendRoomHint(type) {
    if (!roomBroadcastChannel || !relayWs || relayWs.readyState !== WebSocket.OPEN) return;
    const hud = wasm.hudJson();
    const myNodeHex = hud && hud.myNodeId ? hud.myNodeId : "";
    if (!myNodeHex) return;
    try {
      roomBroadcastChannel.postMessage({ type, nodeId: myNodeHex, relayUrl: activeRelayUrl });
    } catch (_err) {}
  }

  // Optional same-origin hint channel: exchanges ONLY NodeId+relayUrl hints so same-browser
  // tabs discover each other faster while 100% of game/avatar/physics traffic STILL flows
  // over the real public n0 Iroh relay WebSocket. Pure internet discovery works without it.
  function setupRoomBroadcastChannel(slug) {
    if (typeof BroadcastChannel === "undefined") return;
    const norm = slug || "lobby";
    if (roomBroadcastChannel && roomBroadcastSlug === norm) return;
    closeRoomBroadcastChannel();
    try {
      const ch = new BroadcastChannel(`nexus-room-${norm}`);
      roomBroadcastChannel = ch;
      roomBroadcastSlug = norm;
      ch.onmessage = (ev) => {
        const msg = ev && ev.data;
        if (!msg || typeof msg.nodeId !== "string" || msg.nodeId.length !== 64) return;
        if (!relayWs || relayWs.readyState !== WebSocket.OPEN) return;
        const hud = wasm.hudJson();
        const myNodeHex = hud && hud.myNodeId ? hud.myNodeId : "";
        if (!myNodeHex || msg.nodeId === myNodeHex || isPeerDead(msg.nodeId)) return;
        if (msg.type === "hello-hint") {
          sendRoomHint("peer-hint");
        }
        if (!msg.relayUrl || msg.relayUrl === activeRelayUrl) {
          if (!dialedSince.has(msg.nodeId)) dialedSince.set(msg.nodeId, Date.now());
          wasm.relayDialHost(msg.nodeId);
          flushRelayTxQueue();
        }
      };
    } catch (_err) {
      roomBroadcastChannel = null;
      roomBroadcastSlug = "";
    }
  }

  async function publishRoomPkarr(slug, extraPeers = []) {
    if (typeof navigator !== "undefined" && navigator.onLine === false) return false;
    const pkarrUrl = resolvePkarrUrl(slug);
    if (!pkarrUrl) return false;
    // Strictly monotonic microsecond timestamp (BEP 44 / dns.iroh.link rejects ts <= prev)
    const tsUs = Math.max(Date.now() * 1000, lastSeenPkarrTsUs + 1000);
    lastSeenPkarrTsUs = tsUs;
    const payload = wasm.encodePkarrPayload(tsUs, 60, extraPeers);
    if (payload.byteLength === 0) return false;
    try {
      const resp = await fetch(pkarrUrl, { method: "PUT", body: payload, cache: "no-store" });
      if (resp.ok) {
        lastPkarrPublishMs = Date.now();
        pkarrPublishedRooms.push(String(slug || activeRoomSlug));
        if (pkarrPublishedRooms.length > 32) pkarrPublishedRooms.shift();
        return true;
      }
    } catch (_err) {
      // Offline / sandboxed browser — gracefully ignore
    }
    return false;
  }

  // Global Public Archipelago PKARR directory (`nexus-archipelago-v1`): allows strangers
  // hosting different public rooms to automatically discover and mount each other's islands
  // across the sky-bridge with zero `--join` / `?join=` link required!
  async function syncGlobalArchipelagoPkarr(myNodeHex) {
    if (typeof navigator !== "undefined" && navigator.onLine === false) return;
    if (!relayWs || relayWs.readyState !== WebSocket.OPEN) return;
    const now = Date.now();
    if (lastArchPkarrSyncMs > 0 && now - lastArchPkarrSyncMs < 8000) return;
    const archUrl = resolvePkarrUrl("nexus-archipelago-v1");
    if (!archUrl) return;
    lastArchPkarrSyncMs = now;
    const discovered = [];
    try {
      const resp = await fetch(archUrl, { cache: "no-store" });
      if (resp.ok) {
        const bytes = new Uint8Array(await resp.arrayBuffer());
        const rec = wasm.verifyArchipelagoPkarr(bytes);
        if (rec && rec.ok) {
          if (rec.timestampUs > lastSeenArchPkarrTsUs) lastSeenArchPkarrTsUs = rec.timestampUs;
          const recAgeMs = Math.abs(now - (rec.timestampUs / 1000));
          if (recAgeMs < 120000) {
            const cands = [];
            if (rec.hostNodeId && rec.hostNodeId.length === 64) cands.push(rec.hostNodeId);
            if (Array.isArray(rec.peers)) {
              for (const p of rec.peers) {
                if (typeof p === "string" && p.length === 64 && !cands.includes(p)) cands.push(p);
              }
            }
            for (const cid of cands) {
              if (cid === myNodeHex || isPeerDead(cid)) continue;
              discovered.push(cid);
              if (!rec.relayUrl || rec.relayUrl === activeRelayUrl) {
                wasm.relayDialHost(cid);
              }
            }
            if (discovered.length > 0) flushRelayTxQueue();
          }
        }
      }
    } catch (_err) {
      // Offline / sandboxed — gracefully ignore
    }
    try {
      const tsUs = Math.max(Date.now() * 1000, lastSeenArchPkarrTsUs + 1000);
      lastSeenArchPkarrTsUs = tsUs;
      const payload = wasm.encodeArchipelagoPkarr(tsUs, 60, discovered.slice(0, 3));
      if (payload.byteLength > 0) {
        await fetch(archUrl, { method: "PUT", body: payload, cache: "no-store" });
      }
    } catch (_err) {
      // Gracefully ignore
    }
  }

  function scheduleDiscoveryStep(gen, slug, explicitHostHex, delayMs) {
    if (gen !== discoveryGen) return;
    clearDiscoveryTimers();
    pkarrPollTimer = setTimeout(() => {
      pkarrPollTimer = null;
      runDiscoveryStep(gen, slug, explicitHostHex);
    }, delayMs);
  }

  function drainEndpointGoneEvents() {
    const gones = wasm.relayPollGone();
    if (gones.length === 0) return;
    for (const hex of gones) {
      markPeerDead(hex, 25000);
    }
    // Immediately re-check discovery/host-election when a dialed peer or host goes offline!
    if (relayWs && relayWs.readyState === WebSocket.OPEN) {
      lastPkarrPublishMs = 0;
      scheduleDiscoveryStep(discoveryGen, activeRoomSlug, activeExplicitHostHex, 200);
    }
  }

  async function runDiscoveryStep(gen, slug, explicitHostHex) {
    if (gen !== discoveryGen) return;
    if (!relayWs || relayWs.readyState !== WebSocket.OPEN) return;
    if (discoveryInFlight) {
      scheduleDiscoveryStep(gen, slug, explicitHostHex, 1200);
      return;
    }
    discoveryInFlight = true;
    let nextDelayMs = 2500 + Math.floor(Math.random() * 900);
    try {
      const hud = wasm.hudJson();
      const myNodeHex = hud && hud.myNodeId ? hud.myNodeId : "";
      const gossipPeers = (hud && hud.gossipPeers) | 0;
      const gossipPeerIds = hud && Array.isArray(hud.gossipPeerIds) ? hud.gossipPeerIds : [];

      for (const pid of gossipPeerIds) {
        deadPeerUntil.delete(pid);
        dialedSince.delete(pid);
      }

      // Sync global public Archipelago directory (`nexus-archipelago-v1`) so different public
      // rooms automatically discover and mount each other's islands!
      await syncGlobalArchipelagoPkarr(myNodeHex);

      if (explicitHostHex) {
        if (gossipPeers === 0) {
          wasm.relayDialHost(explicitHostHex);
          flushRelayTxQueue();
          nextDelayMs = 3000;
        } else {
          nextDelayMs = 25000;
        }
        return;
      }

      // Connected to >= 1 live peer: deterministic lowest-NodeId host republishes pkarr every ~25s
      if (gossipPeers > 0) {
        const allIds = [myNodeHex, ...gossipPeerIds].filter(Boolean).sort();
        const shouldHost = allIds.length > 0 && allIds[0] === myNodeHex;
        isRoomHost = shouldHost;
        if (shouldHost && Date.now() - lastPkarrPublishMs >= 25000) {
          await publishRoomPkarr(slug, gossipPeerIds.slice(0, 3));
        }
        nextDelayMs = 25000;
        return;
      }

      // Still at 0 live peers: send same-origin hint + query dns.iroh.link with `cache: "no-store"`
      sendRoomHint("hello-hint");
      if (typeof navigator !== "undefined" && navigator.onLine === false) {
        nextDelayMs = 5000;
        return;
      }
      const pkarrUrl = resolvePkarrUrl(slug);
      if (!pkarrUrl) return;

      let rec = null;
      try {
        const resp = await fetch(pkarrUrl, { cache: "no-store" });
        if (gen !== discoveryGen) return;
        if (resp.ok) {
          const ab = await resp.arrayBuffer();
          if (gen !== discoveryGen) return;
          const parsed = wasm.verifyPkarrPayload(new Uint8Array(ab));
          if (parsed && parsed.ok) {
            rec = parsed;
            if (rec.timestampUs && rec.timestampUs > lastSeenPkarrTsUs) {
              lastSeenPkarrTsUs = rec.timestampUs;
            }
          }
        }
      } catch (_err) {
        nextDelayMs = 4000;
        return;
      }

      const now = Date.now();
      const ageMs = rec && rec.timestampUs ? Math.abs(now - rec.timestampUs / 1000) : 999999;
      const rawCandidates = [];
      if (rec && ageMs < 120000) {
        if (rec.hostNodeId) rawCandidates.push(rec.hostNodeId);
        if (Array.isArray(rec.peers)) {
          for (const p of rec.peers) {
            if (p && !rawCandidates.includes(p)) rawCandidates.push(p);
          }
        }
      }

      // Expire candidates we dialed >2.2s ago that never answered (stale/offline tab)
      const liveCandidates = [];
      for (const cid of rawCandidates) {
        if (!cid || cid === myNodeHex || isPeerDead(cid)) continue;
        const firstDial = dialedSince.get(cid);
        if (firstDial && now - firstDial >= 2200) {
          markPeerDead(cid, 15000);
          continue;
        }
        liveCandidates.push(cid);
      }

      if (liveCandidates.length > 0) {
        if (rec.relayUrl && rec.relayUrl !== activeRelayUrl) {
          connectPublicRelay(rec.relayUrl, liveCandidates[0], slug);
          return;
        }
        for (const cid of liveCandidates) {
          if (!dialedSince.has(cid)) {
            if (dialedSince.size >= 64) dialedSince.clear();
            dialedSince.set(cid, now);
          }
          wasm.relayDialHost(cid);
        }
        flushRelayTxQueue();
        // Fast re-check in 2.4-3.1s: if dialed host is alive we'll already have gossipPeers >= 1;
        // if dead/stale, we'll immediately take over and publish ourselves!
        nextDelayMs = 2400 + Math.floor(Math.random() * 700);
        return;
      }

      // No live responsive peer in PKARR -> publish ourselves as room host, and KEEP polling
      // every 2.5-3.4s while gossipPeers === 0 so simultaneous opens/reloads ALWAYS converge!
      isRoomHost = true;
      await publishRoomPkarr(slug, []);
    } finally {
      discoveryInFlight = false;
      if (gen === discoveryGen && relayWs && relayWs.readyState === WebSocket.OPEN) {
        scheduleDiscoveryStep(gen, slug, explicitHostHex, nextDelayMs);
      }
    }
  }

  function discoverOrHostRoom(slug, explicitHostHex) {
    discoveryGen++;
    const gen = discoveryGen;
    clearDiscoveryTimers();
    deadPeerUntil.clear();
    dialedSince.clear();
    lastPkarrPublishMs = 0;
    isRoomHost = false;
    activeExplicitHostHex = explicitHostHex || "";
    setupRoomBroadcastChannel(slug || activeRoomSlug);
    if (explicitHostHex) {
      wasm.relayDialHost(explicitHostHex);
      flushRelayTxQueue();
    }
    runDiscoveryStep(gen, slug || activeRoomSlug, activeExplicitHostHex);
  }

  function closePublicRelay() {
    discoveryGen++;
    clearDiscoveryTimers();
    if (relayKeepaliveTimer) { clearInterval(relayKeepaliveTimer); relayKeepaliveTimer = null; }
    if (bgPoseTimer) { clearInterval(bgPoseTimer); bgPoseTimer = null; }
    if (relayWs) {
      const prev = relayWs;
      relayWs = null;
      prev.onopen = prev.onmessage = prev.onerror = prev.onclose = null;
      try { prev.close(); } catch (_err) {}
    }
  }

  function connectPublicRelay(targetUrl, hostNodeIdHex, roomSlug) {
    closePublicRelay();
    if (typeof navigator !== "undefined" && navigator.onLine === false) {
      relayStatusText = "Offline / Local P2P";
      return;
    }
    const url = targetUrl || DEFAULT_PUBLIC_IROH_RELAYS[0];
    activeRelayUrl = url;
    wasm.relaySetUrl(url);
    try {
      relayStatusText = "Connecting…";
      const ws = new WebSocket(url, IROH_SUBPROTOCOLS);
      ws.binaryType = "arraybuffer";
      relayWs = ws;
      let opened = false;
      ws.onopen = () => {
        if (relayWs !== ws) return;
        opened = true;
        wasm.relaySetProtocol(ws.protocol || "iroh-relay-v3");
        flushRelayTxQueue();
        relayStatusText = `Live (${ws.protocol || "v3"})`;
        relayKeepaliveTimer = setInterval(() => {
          if (relayWs === ws && ws.readyState === WebSocket.OPEN) {
            wasm.relayKeepalive();
            flushRelayTxQueue();
          }
        }, 15000);
        // Background-tab safe 1 Hz pose heartbeat so a backgrounded tab's avatar NEVER times out!
        bgPoseTimer = setInterval(() => {
          if (relayWs === ws && ws.readyState === WebSocket.OPEN) {
            if ((typeof document !== "undefined" && document.hidden) || performance.now() - lastFrameMs > 400) {
              wasm.relaySendPose();
              flushRelayTxQueue();
            }
          }
        }, 1000);
        discoverOrHostRoom(roomSlug || activeRoomSlug, hostNodeIdHex || "");
      };
      ws.onmessage = (ev) => {
        if (relayWs !== ws) return;
        if (ev.data instanceof ArrayBuffer) {
          wasm.relayOnWsFrame(new Uint8Array(ev.data));
          flushRelayTxQueue();
          drainEndpointGoneEvents();
        }
      };
      ws.onerror = () => {
        if (relayWs !== ws) return;
        relayStatusText = "Offline / Local P2P";
      };
      ws.onclose = () => {
        if (relayWs !== ws) return;
        closePublicRelay();
        if (!opened && relayFallbackIdx + 1 < DEFAULT_PUBLIC_IROH_RELAYS.length) {
          relayFallbackIdx++;
          connectPublicRelay(DEFAULT_PUBLIC_IROH_RELAYS[relayFallbackIdx], hostNodeIdHex, roomSlug);
          return;
        }
        relayStatusText = "Offline / Local P2P";
      };
    } catch (_err) {
      relayStatusText = "Offline / Local P2P";
    }
  }

  // WebXR Stereoscopic Dual-Eye + 6DoF Hand-Laser Session (`xr_stereo.js`)
  async function startXrSession() {
    if (xrController) return;
    if (typeof navigator === "undefined" || !navigator.xr) {
      showToast("WebXR headset not available in this browser");
      return;
    }
    try {
      xrController = await startXrStereoSession({
        gl: renderer.gl || null,
        wasm,
        renderer,
        stepFrame: (dt) => {
          wsUi.step(dt);
          currentEpoch = wasm.step(dt, heldKeys, 0, 0, 0, 0);
          return currentEpoch;
        },
        onStart: () => {
          showToast("WebXR stereo session active");
        },
        onEnd: () => {
          xrController = null;
          showToast("Exited WebXR session");
        }
      });
    } catch (_err) {
      xrController = null;
      showToast("WebXR session cancelled");
    }
  }

  async function toggleMicrophone() {
    if (urlParams.get("offline") === "1") {
      showToast("Offline mode — microphone disabled");
      return;
    }
    try {
      const on = await audio.toggleMic();
      rtc.setLocalAudioStream(on ? audio.micStream : null);
      showToast(on ? "Voice & lip-sync active" : "Microphone muted");
    } catch (err) {
      showToast(`Mic error: ${err.message}`);
    }
  }

  async function applyPreset(key) {
    profile.avatar = key;
    saveProfileToStorage(profile);
    if (typeof wsUi !== "undefined") wsUi.setActiveAvatarKey(key);
    if (key === "builtin") {
      const ep = wasm.loadLocalVrm(null);
      if (ep > 0) {
        currentEpoch = ep;
        showToast("Equipped Built-in VRM 1.0");
        if (typeof wsUi !== "undefined") wsUi.setActiveAvatarKey("builtin");
      }
      return;
    }
    let bytes = presetCache.get(key);
    if (!bytes) {
      bytes = await fetchPresetBytes(key);
      if (bytes) presetCache.set(key, bytes);
    }
    if (bytes) {
      const ep = wasm.loadLocalVrm(bytes);
      if (ep > 0) {
        currentEpoch = ep;
        const pid = key === "vita.vrm" ? 0 : (key === "shino.vrm" ? 1 : 2);
        wasm.setAvatarPresetId(pid);
        showToast(`Equipped ${key.replace(/\.vrm$/i, "")}`);
        if (typeof wsUi !== "undefined") wsUi.setActiveAvatarKey(key);
      } else {
        showToast(`Failed to parse ${key}`);
      }
    } else {
      showToast(`Using fallback VRM (${key} offline)`);
    }
  }

  async function handleAssetFile(file) {
    if (!file) return;
    const ab = await file.arrayBuffer();
    const bytes = new Uint8Array(ab);
    const lower = file.name.toLowerCase();
    if (lower.endsWith(".nxworld")) {
      const res = wasm.worldsImport(bytes);
      if (res && res.worldId) {
        await worldsDb.put(res.worldId, bytes, res.title || file.name);
        showToast(`Imported world "${res.title || res.worldId}"`);
      } else {
        showToast(`Invalid .nxworld: ${file.name}`);
      }
      return;
    }
    if (lower.endsWith(".png")) {
      try {
        const { w, h, rgba } = await decodePngToRgba(bytes);
        const ep = wasm.spawnPosterRgba(w, h, rgba);
        if (ep > 0) currentEpoch = ep;
        wasm.assetAdvertise(3, bytes, file.name);
        flushRelayTxQueue();
        showToast(`Spawned PNG poster: ${file.name}`);
      } catch (err) {
        showToast(`Failed to decode PNG: ${err.message}`);
      }
      return;
    }
    if (lower.endsWith(".glb")) {
      const ep = wasm.loadGlbProp(bytes, file.name.replace(/\.glb$/i, ""));
      if (ep > 0) {
        currentEpoch = ep;
        wasm.assetAdvertise(2, bytes, file.name);
        flushRelayTxQueue();
        showToast(`Spawned .glb prop: ${file.name}`);
      } else {
        showToast(`Failed to parse .glb: ${file.name}`);
      }
      return;
    }
    const ep = wasm.loadLocalVrm(bytes);
    if (ep > 0) {
      currentEpoch = ep;
      wasm.assetAdvertise(1, bytes, file.name);
      flushRelayTxQueue();
      showToast(`Equipped ${file.name}`);
    } else {
      showToast(`Invalid VRM: ${file.name}`);
    }
  }

  function pollIncomingAssets() {
    if (typeof wasm.ex.nexus_asset_poll_completed !== "function") return;
    for (let i = 0; i < 4; i++) {
      const meta = wasm.assetPollCompleted();
      if (!meta) break;
      const bytes = wasm.assetTakeBytes();
      if (!bytes || bytes.byteLength === 0) continue;
      const kind = meta.kind | 0;
      if (kind === 1) {
        const ep = wasm.loadBotVrm(bytes);
        if (ep > 0) currentEpoch = ep;
        showToast(`Loaded peer avatar: ${meta.name || "avatar.vrm"}`);
      } else if (kind === 2) {
        const ep = wasm.loadGlbProp(bytes, (meta.name || "RemoteProp").replace(/\.glb$/i, ""));
        if (ep > 0) currentEpoch = ep;
        showToast(`Received .glb prop: ${meta.name || "prop"}`);
      } else if (kind === 3) {
        decodePngToRgba(bytes).then(({ w, h, rgba }) => {
          const ep = wasm.spawnPosterRgba(w, h, rgba);
          if (ep > 0) currentEpoch = ep;
          showToast(`Received poster: ${meta.name || "poster.png"}`);
        }).catch(() => {});
      }
    }
  }

  const keyMap = {
    KeyW: KEY_W, ArrowUp: KEY_W,
    KeyS: KEY_S, ArrowDown: KEY_S,
    KeyA: KEY_A, ArrowLeft: KEY_A,
    KeyD: KEY_D, ArrowRight: KEY_D,
    Space: KEY_JUMP,
    ShiftLeft: KEY_SPRINT, ShiftRight: KEY_SPRINT,
    KeyC: KEY_CROUCH,
    KeyQ: KEY_ROT_LEFT,
    KeyE: KEY_ROT_RIGHT
  };

  // =========================================================================
  // IndexedDB Auto-Persistence for `NexusDb` Sanctuary & ScriptTiles State
  // =========================================================================
  let lastSavedMerkle = "";
  let lastAutoSaveMs = 0;

  function openNexusIdb() {
    return new Promise((resolve) => {
      if (typeof indexedDB === "undefined") { resolve(null); return; }
      try {
        const req = indexedDB.open("nexus_sanctuary_db_v1", 1);
        req.onupgradeneeded = () => {
          const db = req.result;
          if (!db.objectStoreNames.contains("worlds")) db.createObjectStore("worlds");
        };
        req.onsuccess = () => resolve(req.result);
        req.onerror = () => resolve(null);
      } catch (_e) { resolve(null); }
    });
  }

  async function saveNexusDbSnapshot(quiet = false) {
    const blob = wasm.dbExportSnapshot();
    if (!blob || blob.byteLength < 8) return false;
    const idb = await openNexusIdb();
    if (!idb) return false;
    return new Promise((resolve) => {
      try {
        const tx = idb.transaction("worlds", "readwrite");
        tx.objectStore("worlds").put(blob, `room:${activeRoomSlug}`);
        tx.oncomplete = () => {
          const st = wasm.dbStats();
          if (st && st.merkle) lastSavedMerkle = String(st.merkle);
          if (!quiet) showToast(`Saved NexusDb (${blob.byteLength}B) to IndexedDB`);
          resolve(true);
        };
        tx.onerror = () => resolve(false);
      } catch (_e) { resolve(false); }
    });
  }

  async function restoreNexusDbSnapshot() {
    const idb = await openNexusIdb();
    if (!idb) return 0;
    return new Promise((resolve) => {
      try {
        const tx = idb.transaction("worlds", "readonly");
        const req = tx.objectStore("worlds").get(`room:${activeRoomSlug}`);
        req.onsuccess = () => {
          const val = req.result;
          if (val && val.byteLength >= 8) {
            const applied = wasm.dbImportSnapshot(val);
            resolve(applied);
          } else { resolve(0); }
        };
        req.onerror = () => resolve(0);
      } catch (_e) { resolve(0); }
    });
  }
  restoreNexusDbSnapshot().then((n) => {
    if (n > 0) showToast(`Restored ${n} NexusDb cells from IndexedDB`);
  });

  // =========================================================================
  // Thin Web I/O Shim -> Unified Pure-Glorious All-Worldspace 3D UX Engine
  // (100% shared with native Desktop `nexus-desktop` in `worldspace_ui.glorious`!)
  // =========================================================================
  wasm.wsUiSetOffline(urlParams.get("offline") === "1");
  wasm.wsUiSetAvatarKey(profile.avatar || "vita.vrm");

  const DOM_CODE_TO_EVDEV = {
    Escape: 1, Backspace: 14, Tab: 15, Enter: 28, Backquote: 41,
    KeyI: 23, KeyK: 37, KeyM: 50, KeyA: 30, KeyC: 46,
    Home: 102, ArrowUp: 103, ArrowLeft: 105, ArrowRight: 106, End: 107, ArrowDown: 108, Delete: 111,
  };

  function normPtr(clientX, clientY) {
    const r = canvas.getBoundingClientRect();
    return [
      (clientX - r.left) / Math.max(1, r.width),
      (clientY - r.top) / Math.max(1, r.height),
    ];
  }

  function drainWsUiHostActions() {
    for (let k = 0; k < 8; k++) {
      const act = wasm.wsUiTakeHostAction();
      if (!act) break;
      if (act.startsWith("toast:")) {
        showToast(act.slice(6));
      } else if (act.startsWith("avatar:")) {
        applyPreset(act.slice(7));
      } else if (act.startsWith("shader:")) {
        const name = act.slice(7);
        const src = wasm.shaderPresetSource(name);
        if (src) {
          const r = wasm.compileLiveShader(src);
          if (r && r.ok && typeof renderer.setLiveMaterialShader === "function") {
            renderer.setLiveMaterialShader(r.materialId, r.wgsl, r.glsl, !!r.hasAlpha).catch(() => {});
            showToast(`Applied #[gpu] shader: ${name}`);
          }
        }
      } else if (act === "copy_invite") {
        const u = new URL(window.location.href);
        u.searchParams.set("room", activeRoomSlug);
        navigator.clipboard?.writeText(u.toString()).catch(() => {});
        showToast(`Copied invite: ?room=${activeRoomSlug}`);
      } else if (act.startsWith("copy_text:")) {
        const txt = act.slice(10);
        navigator.clipboard?.writeText(txt).catch(() => {});
        showToast("Copied to clipboard");
      } else if (act === "upload_asset") {
        if (fileInput) fileInput.click();
      } else if (act === "toggle_mic") {
        if (typeof toggleMicrophone === "function") toggleMicrophone();
        else showToast("Use browser mic permission to talk");
      } else if (act === "toggle_screen") {
        if (typeof toggleScreenShare === "function") toggleScreenShare();
        else showToast("Screen share toggled");
      } else if (act === "reconnect_relay") {
        if (urlParams.get("offline") === "1") {
          showToast("Offline mode — local P2P only");
        } else {
          connectPublicRelay(activeRelayUrl, activeExplicitHostHex, activeRoomSlug);
          showToast("Reconnecting to Public n0 Iroh Relay…");
        }
      } else if (act === "save_snapshot") {
        saveNexusDbSnapshot(false);
      } else if (act === "enter_vr") {
        startXrSession();
      } else if (act.startsWith("room_switch:")) {
        switchRoomSeamless(act.slice(12));
      }
      if (act.startsWith("toast:Tool:") || act === "toast:Updated 3D brush color") {
        const stHud = wasm.hudJson();
        if (stHud && typeof stHud.activeToolId === "number") activeToolId = stHud.activeToolId;
      }
      currentEpoch = wasm.ex.nexus_asset_epoch();
    }
  }

  window.addEventListener("paste", (e) => {
    if (!wasm.wsUiIsTextFocused()) return;
    const txt = (e.clipboardData || window.clipboardData)?.getData("text") || "";
    if (txt) {
      e.preventDefault();
      wasm.wsUiInsertText(txt);
    }
  });

  const wsUi = {
    get radialOpen() { const s = wasm.wsUiSummaryJson(); return !!(s && s.radialOpen); },
    get focusedInput() { return wasm.wsUiIsTextFocused(); },
    hasAnyOpen: () => wasm.wsUiHasAnyOpen(),
    setActiveAvatarKey: (key) => wasm.wsUiSetAvatarKey(key),
    setRadialOpen: (v, m) => { wasm.wsUiSetOpen(1, !!v, m || ""); drainWsUiHostActions(); },
    setDashOpen: (v, t) => { wasm.wsUiSetOpen(0, !!v, t || ""); drainWsUiHostActions(); },
    setChatOpen: (v) => { wasm.wsUiSetOpen(2, !!v, ""); drainWsUiHostActions(); },
    setGraphOpen: (v) => { wasm.wsUiSetOpen(3, !!v, ""); drainWsUiHostActions(); },
    handleMouseMove: (cx, cy) => {
      const [nx, ny] = normPtr(cx, cy);
      return wasm.wsUiPointerMove(nx, ny);
    },
    handleMouseDown: (cx, cy, btn) => {
      const [nx, ny] = normPtr(cx, cy);
      const hit = wasm.wsUiPointerDown(nx, ny, btn | 0);
      if (hit) drainWsUiHostActions();
      return hit;
    },
    handleMouseUp: () => wasm.wsUiPointerUp(),
    handleWheel: (dy) => wasm.wsUiWheel(dy),
    handleKeyDown: (e) => {
      const evCode = DOM_CODE_TO_EVDEV[e.code] || 0;
      const isChar = !e.ctrlKey && !e.metaKey && !e.altKey && e.key && e.key.length === 1;
      const cp = isChar ? e.key.charCodeAt(0) : 0;
      if (isChar && cp >= 127 && wasm.wsUiIsTextFocused()) {
        wasm.wsUiInsertText(e.key);
        e.preventDefault();
        drainWsUiHostActions();
        return true;
      }
      const ch = (isChar && cp < 127) ? cp : 0;
      if (e.repeat && !wasm.wsUiIsTextFocused()) return false;
      if (evCode === 0 && ch === 0 && !wasm.wsUiIsTextFocused()) return false;
      const handled = wasm.wsUiKeyDown(evCode, ch, !!(e.ctrlKey || e.metaKey));
      if (handled) {
        e.preventDefault();
        drainWsUiHostActions();
      }
      return handled;
    },
    step: () => { drainWsUiHostActions(); },
    getDebugSummary: () => wasm.wsUiSummaryJson() || {},
    applyGraphPreset: (name) => { wasm.applyScriptPreset(name); wasm.wsUiSetOpen(3, true, ""); },
    addNewGraphFnTile: () => {},
    reloadGraphFromTiles: () => {},
    focusGraphTile: () => {},
  };

  function syncWsUiBodyClass() {
    const open = wsUi.hasAnyOpen();
    document.body.classList.toggle("ws-ui-open", open);
    if (open && document.pointerLockElement === canvas) {
      try { document.exitPointerLock(); } catch {}
    }
  }

  let rmbDownTime = 0;
  let rmbDownX = 0;
  let rmbDownY = 0;
  let rmbDragging = false;
  canvas.addEventListener("contextmenu", (e) => e.preventDefault());

  window.addEventListener("keydown", (e) => {
    // Route all keys through All-Worldspace 3D UX first!
    if (wsUi.handleKeyDown(e)) {
      syncWsUiBodyClass();
      if (wsUi.focusedInput) heldKeys = 0;
      return;
    }

    // Prevent browser focus navigation on Tab repeat
    if (e.code === "Tab") {
      e.preventDefault();
      return;
    }

    const inputFocused = isTextInputFocused();

    // Global Builder Undo/Redo (`Ctrl+Z` / `Ctrl+Y` / `Ctrl+Shift+Z`) when not typing in a text field
    if ((e.ctrlKey || e.metaKey) && !inputFocused) {
      if (e.code === "KeyZ" && !e.shiftKey) {
        e.preventDefault();
        if (wasm.builderUndo()) {
          currentEpoch = wasm.ex.nexus_asset_epoch();
          showToast("Undo");
        }
        return;
      }
      if (e.code === "KeyY" || (e.code === "KeyZ" && e.shiftKey)) {
        e.preventDefault();
        if (wasm.builderRedo()) {
          currentEpoch = wasm.ex.nexus_asset_epoch();
          showToast("Redo");
        }
        return;
      }
    }

    if (inputFocused || wsUi.hasAnyOpen()) return;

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
      else if (e.code === "Digit5" || e.code === "KeyB") selectToolUi(4);
      else if (e.code === "Digit6") selectToolUi(5);
      else if (e.code === "Digit7") wasm.setEmote(1);
      else if (e.code === "Digit8") wasm.setEmote(2);
      else if (e.code === "Digit9") wasm.setEmote(3);
      else if (e.code === "Digit0") wasm.setEmote(0);
      else if (e.code === "KeyG") setGizmoUi(0);
      else if (e.code === "KeyR") setGizmoUi(1);
      else if (e.code === "KeyX") setGizmoUi(2);
      else if (e.code === "KeyZ") { if (wasm.brushEvent(3)) showToast("Undid ribbon stroke"); }
      else if (e.code === "KeyE") pendingActions |= ACT_INTERACT;
      else if (e.code === "KeyF") wasm.toggleSit();
      else if (e.code === "KeyL") wasm.toggleMirror();
      else if (e.code === "KeyP") pendingActions |= ACT_SPAWN_PROP;
      else if (e.code === "KeyV") pendingActions |= ACT_CYCLE_DEBUG;
      else if (e.code === "KeyT") pendingActions |= ACT_TOGGLE_BOT;
      else if (e.code === "BracketLeft" || e.code === "BracketRight") {
        const opts = ["vita.vrm", "shino.vrm", "kai.vrm", "builtin"];
        const curIdx = opts.indexOf(profile.avatar || "vita.vrm");
        const cur = curIdx >= 0 ? curIdx : 0;
        const next = (cur + (e.code === "BracketRight" ? 1 : opts.length - 1)) % opts.length;
        applyPreset(opts[next]);
      }
    }
  });

  window.addEventListener("keyup", (e) => {
    const bit = keyMap[e.code];
    if (bit) heldKeys &= ~bit;
  });
  window.addEventListener("blur", () => {
    heldKeys = 0;
    primaryMouseHeld = false;
    dragging = false;
    wsUi.handleMouseUp();
    if (gizmoDragging) { wasm.gizmoPointer(2, false); gizmoDragging = false; }
    if (brushDrawing) { wasm.brushEvent(2); brushDrawing = false; }
  });

  canvas.addEventListener("mousedown", (e) => {
    audio.ensureContext();
    if (e.button === 2) {
      rmbDownTime = performance.now();
      rmbDownX = e.clientX;
      rmbDownY = e.clientY;
      rmbDragging = true;
      lastX = e.clientX;
      lastY = e.clientY;
      return;
    }
    if (wsUi.hasAnyOpen()) {
      if (wsUi.handleMouseDown(e.clientX, e.clientY, e.button)) {
        syncWsUiBodyClass();
        return;
      }
      // Clicking empty 3D background while panels are open lets you orbit around them!
      if (e.button === 0) {
        dragging = true;
        dragMoved = false;
        lastX = e.clientX;
        lastY = e.clientY;
      }
      return;
    }
    canvas.focus();
    if (e.button === 0 && activeGizmoMode >= 0 && wasm.gizmoPointer(0, e.shiftKey)) {
      gizmoDragging = true;
      return;
    }
    if (e.button === 0 && activeToolId === 4) {
      brushDrawing = true;
      wasm.brushEvent(0);
      return;
    }
    if (e.button === 0) primaryMouseHeld = true;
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
    if (e.button === 2 && rmbDragging) {
      rmbDragging = false;
      const dtMs = performance.now() - rmbDownTime;
      const moved = Math.hypot(e.clientX - rmbDownX, e.clientY - rmbDownY);
      // Right-click tap (any non-drag click) summons/toggles the 3D Circular Radial Context Menu!
      if (moved < 8 && dtMs < 1500) {
        wsUi.setRadialOpen(!wsUi.radialOpen);
        syncWsUiBodyClass();
      }
      return;
    }
    if (wsUi.handleMouseUp()) return;
    if (e.button === 0) primaryMouseHeld = false;
    if (gizmoDragging) {
      wasm.gizmoPointer(2, e.shiftKey);
      gizmoDragging = false;
      return;
    }
    if (brushDrawing) {
      wasm.brushEvent(2);
      brushDrawing = false;
      return;
    }
    if (!wsUi.hasAnyOpen() && dragging && !dragMoved && e.target === canvas && document.pointerLockElement !== canvas) {
      pendingActions |= ACT_THROW;
      if (canvas.requestPointerLock) {
        try { canvas.requestPointerLock(); } catch (_err) {}
      }
    }
    dragging = false;
  });

  window.addEventListener("mousemove", (e) => {
    if (rmbDragging) {
      const dx = e.clientX - lastX;
      const dy = e.clientY - lastY;
      accumDx += dx * 1.35;
      accumDy += dy * 1.35;
      lastX = e.clientX;
      lastY = e.clientY;
      return;
    }
    if (wsUi.hasAnyOpen() && !dragging) {
      wsUi.handleMouseMove(e.clientX, e.clientY);
      return;
    }
    if (gizmoDragging) {
      accumDx += (e.movementX || 0) * 0.4;
      accumDy += (e.movementY || 0) * 0.4;
      wasm.gizmoPointer(1, e.shiftKey);
      return;
    }
    if (brushDrawing) {
      accumDx += e.movementX || 0;
      accumDy += e.movementY || 0;
      wasm.brushEvent(1);
      return;
    }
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
    if (wsUi.handleWheel(e.deltaY)) {
      e.preventDefault();
      return;
    }
    e.preventDefault();
    accumScroll += e.deltaY > 0 ? -1 : 1;
  }, { passive: false });

  if (fileInput) {
    fileInput.addEventListener("change", () => {
      if (fileInput.files && fileInput.files[0]) handleAssetFile(fileInput.files[0]);
      fileInput.value = "";
    });
  }

  // Full-window `.vrm`, `.glb`, `.png`, `.nxworld` drag-and-drop
  let dragDepth = 0;
  window.addEventListener("dragenter", (e) => {
    e.preventDefault();
    dragDepth++;
    if (dropOverlay) dropOverlay.classList.add("active");
  });
  window.addEventListener("dragover", (e) => { e.preventDefault(); });
  window.addEventListener("dragleave", () => {
    dragDepth = Math.max(0, dragDepth - 1);
    if (dragDepth === 0 && dropOverlay) dropOverlay.classList.remove("active");
  });
  window.addEventListener("drop", (e) => {
    e.preventDefault();
    dragDepth = 0;
    if (dropOverlay) dropOverlay.classList.remove("active");
    if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0]) {
      handleAssetFile(e.dataTransfer.files[0]);
    }
  });

  // Auto-connect to live public n0 Iroh Relay unless `?offline=1`
  const isOfflineMode = urlParams.get("offline") === "1";
  audio.muted = isOfflineMode;
  if (!isOfflineMode) {
    connectPublicRelay(initialRelayUrl, joinParams.hostNodeId || "", activeRoomSlug);
  } else {
    relayStatusText = "Offline / Local P2P";
  }

  // Optional deep-link `?pos=x,y,z,camYaw,camPitch[,avatarYaw]` for sharing viewpoints
  const posParam = urlParams.get("pos");
  if (posParam) {
    const parts = posParam.split(",").map((s) => Number(s.trim()));
    if (parts.length >= 5 && parts.slice(0, 5).every((v) => Number.isFinite(v))) {
      const avYaw = parts.length >= 6 && Number.isFinite(parts[5]) ? parts[5] : parts[3];
      wasm.teleport(parts[0], parts[1], parts[2], parts[3], parts[4], avYaw);
    }
  }

  // Load default CC0 humanoid avatars asynchronously in background
  const initialAvatar = profile.avatar || "vita.vrm";
  Promise.all([
    applyPreset(initialAvatar),
    fetchPresetBytes("shino.vrm").then((bytes) => {
      if (bytes) {
        presetCache.set("shino.vrm", bytes);
        const ep = wasm.loadBotVrm(bytes);
        if (ep > 0) currentEpoch = ep;
      }
    })
  ]);

  // 6. Locked 60 FPS `requestAnimationFrame` Render Loop (Zero per-frame allocations)
  let lastTs = performance.now();
  let hudTick = 0;
  let lastStatusSeen = "";
  let lastVoiceSampleMs = 0;
  let lastPeoplePollMs = 0;
  let voiceRxFrames = 0;
  let voiceRxLastRms = 0;

  function frame(now) {
    if (xrController) {
      requestAnimationFrame(frame);
      return;
    }
    lastFrameMs = now;
    const dt = Math.min(0.05, Math.max(0.001, (now - lastTs) / 1000));
    lastTs = now;

    audio.sampleIntoWasm(wasm);
    if (!isOfflineMode && audio.micActive) {
      if (audio.drainMicVoiceFrames(wasm) > 0) flushRelayTxQueue();
    }

    const wsOpen = wsUi.hasAnyOpen();
    const inputBlocked = isTextInputFocused();
    const moveBlocked = inputBlocked || wsOpen;
    const dx = inputBlocked ? 0 : accumDx;
    const dy = inputBlocked ? 0 : accumDy;
    const wheel = moveBlocked ? 0 : accumScroll;
    const acts = inputBlocked ? 0 : pendingActions;
    const effectiveKeys = moveBlocked ? 0 : (heldKeys | (primaryMouseHeld ? KEY_PRIMARY_HELD : 0));
    accumDx = 0;
    accumDy = 0;
    accumScroll = 0;
    pendingActions = 0;

    wsUi.step(dt);

    currentEpoch = wasm.step(dt, effectiveKeys, dx, dy, wheel, acts);

    if (cinemaVideo && cinemaVideo.readyState >= 2 && typeof renderer.uploadVideoToTexture === "function") {
      renderer.uploadVideoToTexture(wasm.cinemaTexId(), cinemaVideo);
    }

    renderer.render(wasm, currentEpoch);

    // Cheap per-frame drains (WebRTC signaling + completed P2P assets + relay TX + spatial voice RX)
    rtc.pollSignals();
    pollIncomingAssets();
    flushRelayTxQueue();
    if (!isOfflineMode) {
      for (let vi = 0; vi < 4; vi++) {
        const vf = wasm.pollRemoteVoice();
        if (!vf) break;
        voiceRxFrames++;
        voiceRxLastRms = Number(vf.rms || 0);
        if (!audio.muted) {
          audio.playRemoteVoiceFrame(vf);
        }
      }
    }

    const remShader = wasm.pollRemoteLiveShader();
    if (remShader && remShader.ok && typeof renderer.setLiveMaterialShader === "function") {
      renderer.setLiveMaterialShader(
        remShader.materialId,
        remShader.wgsl,
        remShader.glsl,
        !!remShader.hasAlpha
      ).catch(() => {});
    }

    // ~25 Hz remote voice RMS -> WASM lip-sync & speaking halo
    if (now - lastVoiceSampleMs >= 40 && rtc.hasRemoteAudio()) {
      lastVoiceSampleMs = now;
      rtc.sampleVoiceLevels();
    }

    // ~10 Hz RTC peer sync + spatial audio listener/panner update (only when needed)
    if (now - lastPeoplePollMs >= 100) {
      if (rtc.hasActiveMediaOrPeers() || (relayWs && relayWs.readyState === WebSocket.OPEN && (hudTick & 15) === 0)) {
        lastPeoplePollMs = now;
        const rtcPeers = wasm.rtcPeersJson();
        if (rtcPeers.length > 0 || rtc.peers.size > 0) {
          rtc.syncPeers(rtcPeers);
        }
        if (rtc.hasRemoteAudio()) {
          const people = wasm.peopleJson();
          if (people) rtc.updateSpatialAudio(people);
        }
      }
    }

    hudTick++;
    const seamlessRoom = wasm.takeRoomSwitch();
    if (seamlessRoom) {
      switchRoomSeamless(seamlessRoom);
    }
    const needEventCheck = acts !== 0 || Boolean(seamlessRoom) || (hudTick & 7) === 0;
    if (needEventCheck) {
      const hud = wasm.hudJson();
      if (hud) {
        activeRoomSlug = hud.room || activeRoomSlug;
        window.__nexusState = {
          backend: renderer.kind,
          relayStatus: relayStatusText,
          relayConnected: !!hud.relayConnected,
          gossipPeers: Number(hud.gossipPeers || 0),
          livePeers: Number(hud.livePeers || 0),
          peers: Number(hud.peers || 0),
          fps: Number(hud.fps || 0),
          frame: Number(hud.frame || 0),
          room: activeRoomSlug,
          lastRoomSwitch,
          pkarrPublishedRooms: pkarrPublishedRooms.slice(),
          nodeId: String(hud.nodeId || ""),
          hoverLabel: String(hud.hoverLabel || ""),
          wasmMemMB: Number(((wasm.mem ? wasm.mem.buffer.byteLength : 0) / 1048576).toFixed(2)),
          instancedDraws: Number(renderer.lastInstancedDraws || 0),
          instancedInstances: Number(renderer.lastInstancedInstances || 0),
          voiceRxFrames,
          voiceRxLastRms: Number(voiceRxLastRms.toFixed(3)),
          sendTestVoice: () => {
            const pcm = new Int16Array(320);
            for (let si = 0; si < 320; si++) {
              pcm[si] = Math.round(Math.sin(2 * Math.PI * 523.25 * (si / 16000)) * 14000);
            }
            const n = wasm.pushVoicePcm(pcm);
            flushRelayTxQueue();
            return n;
          },
          dbStats: () => (typeof wasm.dbStats === "function" ? wasm.dbStats() : null),
          mountedWorlds: () => (typeof wasm.mountedWorldsJson === "function" ? wasm.mountedWorldsJson() : null),
          archipelago: () => (typeof wasm.archipelagoJson === "function" ? wasm.archipelagoJson() : null),
          worldsDirectory: () => (typeof wasm.worldsDirectoryJson === "function" ? wasm.worldsDirectoryJson() : []),
          saveSnapshot: () => saveNexusDbSnapshot(true),
          restoreSnapshot: () => restoreNexusDbSnapshot(),
          scriptGraph: () => (typeof wasm.scriptGraphJson === "function" ? wasm.scriptGraphJson() : null),
          wsUi: () => wsUi.getDebugSummary(),
          e2eState: () => wasm.e2eStateJson(),
          setRadialOpen: (v, m) => { wsUi.setRadialOpen(v, m); syncWsUiBodyClass(); },
          setDashOpen: (v, t) => { wsUi.setDashOpen(v, t); syncWsUiBodyClass(); },
          setScriptGraphOpen: (v) => { wsUi.setGraphOpen(v); syncWsUiBodyClass(); },
          setChatOpen: (v) => { wsUi.setChatOpen(v); syncWsUiBodyClass(); },
          applyGraphPreset: (name) => wsUi.applyGraphPreset(name),
          addGraphFnTile: () => wsUi.addNewGraphFnTile(),
          reloadScriptGraph: () => wsUi.reloadGraphFromTiles(),
          focusGraphTile: (id) => wsUi.focusGraphTile(id),
          sendChat: (txt) => (typeof wasm.chatSend === "function" ? wasm.chatSend(txt) : false),
          enterVr: () => startXrSession(),
        };
        // Auto-persist NexusDb CRDT snapshot to IndexedDB every ~15s when Merkle changes
        if (now - lastAutoSaveMs >= 15000) {
          lastAutoSaveMs = now;
          const curDb = wasm.dbStats();
          if (curDb && curDb.merkle && String(curDb.merkle) !== lastSavedMerkle) {
            saveNexusDbSnapshot(true);
          }
        }

        // Minimal Hover HUD & Throw Charge Ring (hidden whenever any 3D Worldspace UI is open)
        if (!wsUi.hasAnyOpen()) {
          let hLabel = hud.hoverLabel || "";
          let hHint = hud.hoverHint || "";
          if (!hLabel && typeof wasm.ex.nexus_hover_json === "function") {
            const hv = wasm.hoverJson();
            if (hv) {
              hLabel = hv.label || "";
              hHint = hv.hint || "";
            }
          }
          if (hoverHudEl) {
            if (hLabel) {
              if (hoverLabelEl) hoverLabelEl.textContent = hLabel;
              if (hoverHintEl) hoverHintEl.textContent = hHint;
              hoverHudEl.classList.add("show");
            } else {
              hoverHudEl.classList.remove("show");
            }
          }
          if (reticleChargeEl) {
            const charge = typeof hud.throwCharge === "number" ? hud.throwCharge : 0;
            if (charge > 0.02) {
              reticleChargeEl.style.opacity = String(Math.min(1, 0.3 + charge * 0.7));
              reticleChargeEl.style.transform = `scale(${0.6 + charge * 0.85})`;
            } else {
              reticleChargeEl.style.opacity = "0";
            }
          }
        } else {
          if (hoverHudEl) hoverHudEl.classList.remove("show");
          if (reticleChargeEl) reticleChargeEl.style.opacity = "0";
        }

        if (hud.avatarRequest) {
          applyPreset(hud.avatarRequest);
        }
        if (hud.portalRoom) {
          switchRoom(hud.portalRoom, "");
        }
        if (hud.cinemaAction === 3) {
          startCinemaScreenShare();
        }
        if (hud.ambient) {
          audio.updateAmbient(hud.ambient);
        }
        if (hud.pos && audio.ctx && audio.ctx.state === "running") {
          audio.updateListener(hud.pos);
        }
        if (hud.tones && hud.tones.length > 0) {
          audio.updateListener(hud.pos);
          for (const tn of hud.tones) audio.playSpatialTone(tn);
        }
        if (hud.status && hud.status !== lastStatusSeen && acts !== 0) {
          lastStatusSeen = hud.status;
          showToast(hud.status);
        }
      }
    }

    requestAnimationFrame(frame);
  }

  requestAnimationFrame(frame);
}

bootBrowserApp();
