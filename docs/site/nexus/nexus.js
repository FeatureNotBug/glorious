// Nexus 3D Web Host (`docs/site/nexus/nexus.js`):
// Zero-dependency Browser Host runtime implementing Glorious `std::browser`
// (`FD_BROWSER_RPC = 100` + `wasi_snapshot_preview1`) for `nexus_web.wasm`,
// wired to Canvas 2D ImageData blitting, Pointer Lock look, WASD/Space/Shift/C/Wheel,
// CC0 VRM presets, drag-and-drop `.vrm` upload, WebGPU WGSL validation, and Iroh Relay WebSocket!

const FD_BROWSER_RPC = 100;
const textDecoder = new TextDecoder("utf-8");
const textEncoder = new TextEncoder();

// Input bitmask constants (must match `packages/nexus/client/web.glorious`)
const KEY_W = 1;
const KEY_S = 2;
const KEY_A = 4;
const KEY_D = 8;
const KEY_JUMP = 16;
const KEY_SPRINT = 32;
const KEY_CROUCH = 64;
const ACT_THROW = 128;
const ACT_SPAWN_PROP = 256;
const ACT_CYCLE_DEBUG = 512;
const ACT_TOGGLE_BOT = 1024;
const ACT_RESET = 2048;

const CC0_PRESETS = {
  "polydancer.vrm": {
    localUrl: "./assets/polydancer.vrm",
    fallbackUrl: "https://arweave.net/jPOg-G0MPH55ZQmamFhT9f8cHn-hjeAQ0mRO5gWeKMQ",
    label: "Polydancer (CC0)"
  },
  "polybot.vrm": {
    localUrl: "./assets/polybot.vrm",
    fallbackUrl: "https://arweave.net/DUR8v-IugXppdMBxPdE1rDO2dZCJJ7ZgBTXSRgPJFNo",
    label: "Polybot (CC0)"
  },
  "astrodisco.vrm": {
    localUrl: "./assets/astrodisco.vrm",
    fallbackUrl: "https://arweave.net/uS4wvZn6sURMWJuwWzWnCqGaqDtZSiQQdTwci0f6hmM",
    label: "Astrodisco (CC0)"
  }
};

function toUint8(v) {
  if (v instanceof Uint8Array) return v;
  if (v instanceof ArrayBuffer) return new Uint8Array(v);
  if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
  if (typeof v === "string") return textEncoder.encode(v);
  return new Uint8Array(0);
}

function encodeRpcResp(status, val0, val1, bodyBytes) {
  const body = toUint8(bodyBytes);
  const out = new Uint8Array(16 + body.length);
  const dv = new DataView(out.buffer);
  dv.setInt32(0, status | 0, true);
  dv.setUint32(4, val0 >>> 0, true);
  dv.setUint32(8, val1 >>> 0, true);
  dv.setUint32(12, body.length >>> 0, true);
  if (body.length > 0) out.set(body, 16);
  return out;
}

export function createNexusBrowserHost(options = {}) {
  let mem = null;
  const fsMap = new Map();
  const fsDirs = new Set(["/"]);
  const storageMap = new Map();
  let rpcResp = new Uint8Array(0);
  let rpcOff = 0;
  let stdoutBuf = "";
  let stderrBuf = "";

  function handleRpc(req) {
    if (req.length < 28) return encodeRpcResp(22, 0, 0, "truncated rpc header");
    const dv = new DataView(req.buffer, req.byteOffset, req.byteLength);
    const op = dv.getUint32(0, true);
    const arg0 = dv.getUint32(4, true);
    const arg1 = dv.getUint32(8, true);
    const len0 = dv.getUint32(16, true);
    const len1 = dv.getUint32(20, true);
    const len2 = dv.getUint32(24, true);
    const p0 = req.subarray(28, 28 + len0);
    const p1 = req.subarray(28 + len0, 28 + len0 + len1);
    const p2 = req.subarray(28 + len0 + len1, 28 + len0 + len1 + len2);

    if (op === 1) {
      const path = textDecoder.decode(p0);
      if (!fsMap.has(path)) return encodeRpcResp(2, 0, 0, "");
      return encodeRpcResp(0, 0, 0, fsMap.get(path));
    } else if (op === 2) {
      const path = textDecoder.decode(p0);
      fsMap.set(path, p1.slice());
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 3) {
      const path = textDecoder.decode(p0);
      const prev = fsMap.get(path) || new Uint8Array(0);
      const merged = new Uint8Array(prev.length + p1.length);
      merged.set(prev, 0);
      merged.set(p1, prev.length);
      fsMap.set(path, merged);
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 4) {
      const path = textDecoder.decode(p0);
      return fsMap.delete(path) ? encodeRpcResp(0, 0, 0, "") : encodeRpcResp(2, 0, 0, "");
    } else if (op === 5) {
      let dir = textDecoder.decode(p0);
      if (dir.length > 0 && !dir.endsWith("/")) dir += "/";
      const names = [];
      for (const k of fsMap.keys()) {
        if (k.startsWith(dir)) {
          const rest = k.slice(dir.length);
          if (rest.length > 0 && !rest.includes("/")) names.push(rest);
        }
      }
      return encodeRpcResp(0, names.length, 0, names.join("\n"));
    } else if (op === 6) {
      const path = textDecoder.decode(p0);
      if (fsDirs.has(path)) return encodeRpcResp(0, 1, 0, "");
      if (fsMap.has(path)) return encodeRpcResp(0, 0, 0, "");
      return encodeRpcResp(2, 0, 0, "");
    } else if (op === 7) {
      fsDirs.add(textDecoder.decode(p0));
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 8) {
      return fsDirs.delete(textDecoder.decode(p0)) ? encodeRpcResp(0, 0, 0, "") : encodeRpcResp(2, 0, 0, "");
    } else if (op === 9) {
      const from = textDecoder.decode(p0);
      const to = textDecoder.decode(p1);
      if (!fsMap.has(from)) return encodeRpcResp(2, 0, 0, "");
      fsMap.set(to, fsMap.get(from));
      fsMap.delete(from);
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 20) {
      const k = textDecoder.decode(p0);
      return storageMap.has(k) ? encodeRpcResp(0, 1, 0, storageMap.get(k)) : encodeRpcResp(0, 0, 0, "");
    } else if (op === 21) {
      storageMap.set(textDecoder.decode(p0), textDecoder.decode(p1));
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 22) {
      storageMap.delete(textDecoder.decode(p0));
      return encodeRpcResp(0, 0, 0, "");
    } else if (op === 50) {
      const outLen = arg1 >>> 0;
      const out = new Uint8Array(outLen);
      out.set(p2.subarray(0, Math.min(p2.length, outLen)));
      return encodeRpcResp(0, out.length, 0, out);
    } else if (op === 60) {
      return encodeRpcResp(0, 0, 0, "");
    }
    return encodeRpcResp(38, 0, 0, `unsupported rpc op ${op} (${arg0})`);
  }

  const imports = {
    wasi_snapshot_preview1: {
      fd_write(fd, iovs, iovsLen, nwrittenPtr) {
        const dv = new DataView(mem.buffer);
        const u8 = new Uint8Array(mem.buffer);
        if (fd === FD_BROWSER_RPC) {
          let total = 0;
          for (let i = 0; i < iovsLen; i++) total += dv.getUint32(iovs + i * 8 + 4, true);
          const req = new Uint8Array(total);
          let off = 0;
          for (let i = 0; i < iovsLen; i++) {
            const ptr = dv.getUint32(iovs + i * 8, true);
            const len = dv.getUint32(iovs + i * 8 + 4, true);
            req.set(u8.subarray(ptr, ptr + len), off);
            off += len;
          }
          rpcResp = handleRpc(req);
          rpcOff = 0;
          dv.setUint32(nwrittenPtr, total, true);
          return 0;
        }
        let total = 0;
        let text = "";
        for (let i = 0; i < iovsLen; i++) {
          const ptr = dv.getUint32(iovs + i * 8, true);
          const len = dv.getUint32(iovs + i * 8 + 4, true);
          text += textDecoder.decode(u8.subarray(ptr, ptr + len));
          total += len;
        }
        if (fd === 1) {
          stdoutBuf += text;
          if (typeof options.onPrint === "function") options.onPrint(text);
        } else if (fd === 2) {
          stderrBuf += text;
          if (typeof options.onError === "function") options.onError(text);
        }
        dv.setUint32(nwrittenPtr, total, true);
        return 0;
      },
      fd_read(fd, iovs, iovsLen, nreadPtr) {
        const dv = new DataView(mem.buffer);
        const u8 = new Uint8Array(mem.buffer);
        if (fd === FD_BROWSER_RPC) {
          let total = 0;
          for (let i = 0; i < iovsLen && rpcOff < rpcResp.length; i++) {
            const ptr = dv.getUint32(iovs + i * 8, true);
            const cap = dv.getUint32(iovs + i * 8 + 4, true);
            const n = Math.min(cap, rpcResp.length - rpcOff);
            u8.set(rpcResp.subarray(rpcOff, rpcOff + n), ptr);
            rpcOff += n;
            total += n;
          }
          dv.setUint32(nreadPtr, total, true);
          return 0;
        }
        dv.setUint32(nreadPtr, 0, true);
        return 0;
      },
      proc_exit(code) {
        if (code !== 0) {
          const e = new Error(`WASI exit ${code}`);
          e.exitCode = code;
          throw e;
        }
      },
      clock_time_get(clk, _prec, outPtr) {
        const ms = clk === 0 ? Date.now() : performance.now();
        new DataView(mem.buffer).setBigUint64(outPtr, BigInt(Math.round(ms * 1e6)), true);
        return 0;
      },
      random_get(buf, len) {
        globalThis.crypto.getRandomValues(new Uint8Array(mem.buffer, buf >>> 0, len >>> 0));
        return 0;
      },
      args_sizes_get(argcPtr, bufSzPtr) {
        const dv = new DataView(mem.buffer);
        dv.setUint32(argcPtr, 0, true);
        dv.setUint32(bufSzPtr, 0, true);
        return 0;
      },
      args_get() { return 0; }
    }
  };

  return {
    fs: fsMap,
    imports,
    bindMemory(m) { mem = m; },
    get stdout() { return stdoutBuf; },
    get stderr() { return stderrBuf; }
  };
}

function encodeInputPacket(width, height, keyBits, dt, dx, dy, scroll) {
  const buf = new ArrayBuffer(28);
  const dv = new DataView(buf);
  dv.setUint32(0, width >>> 0, true);
  dv.setUint32(4, height >>> 0, true);
  dv.setUint32(8, keyBits >>> 0, true);
  dv.setFloat32(12, dt, true);
  dv.setFloat32(16, dx, true);
  dv.setFloat32(20, dy, true);
  dv.setFloat32(24, scroll, true);
  return new Uint8Array(buf);
}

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
      // Try next URL
    }
  }
  return null;
}

async function bootBrowserApp() {
  if (typeof document === "undefined") return;

  const canvas = document.getElementById("nexus-canvas");
  const ctx = canvas.getContext("2d");
  const stage = document.getElementById("viewport-stage");
  const statusDot = document.getElementById("status-dot");
  const statusText = document.getElementById("status-text");
  const overlayLeft = document.getElementById("overlay-left");
  const overlayRight = document.getElementById("overlay-right");
  const resSelect = document.getElementById("res-select");
  const presetSelect = document.getElementById("vrm-preset");
  const dropzone = document.getElementById("vrm-dropzone");
  const fileInput = document.getElementById("vrm-file-input");
  const btnLock = document.getElementById("btn-lock");
  const btnPause = document.getElementById("btn-pause");
  const btnThrow = document.getElementById("btn-throw");
  const btnProp = document.getElementById("btn-prop");
  const btnDebug = document.getElementById("btn-debug");
  const btnBot = document.getElementById("btn-bot");
  const btnReset = document.getElementById("btn-reset");
  const btnRelay = document.getElementById("btn-relay");
  const relayUrlInput = document.getElementById("relay-url");
  const relayStatus = document.getElementById("relay-status");
  const btnWgslToggle = document.getElementById("btn-wgsl-toggle");
  const btnWgslValidate = document.getElementById("btn-wgsl-validate");
  const wgslPreview = document.getElementById("wgsl-preview");
  const webgpuResult = document.getElementById("webgpu-result");

  const hudFps = document.getElementById("hud-fps");
  const hudCell = document.getElementById("hud-cell");
  const hudCam = document.getElementById("hud-cam");
  const hudBodies = document.getElementById("hud-bodies");
  const hudPeers = document.getElementById("hud-peers");
  const hudT1 = document.getElementById("hud-t1");
  const hudVrm = document.getElementById("hud-vrm");
  const hudWgsl = document.getElementById("hud-wgsl");

  let viewW = 320;
  let viewH = 200;
  let paused = false;
  let heldKeys = 0;
  let pendingActions = 0;
  let accumDx = 0;
  let accumDy = 0;
  let accumScroll = 0;
  let dragging = false;
  let lastX = 0;
  let lastY = 0;
  let relayWs = null;
  let presetCache = new Map();
  let wasmModule = null;

  const host = createNexusBrowserHost({
    onPrint: (s) => console.log("[nexus-web]", s.trim()),
    onError: (s) => console.error("[nexus-web]", s.trim())
  });

  function setStatus(state, msg) {
    statusDot.className = "status-dot" + (state === "ok" ? " ok" : state === "err" ? " err" : "");
    statusText.textContent = msg;
  }

  async function applyPreset(key) {
    if (key === "builtin") {
      host.fs.delete("/nexus/active.vrm");
      host.fs.delete("/nexus/upload.vrm");
      overlayRight.textContent = "VRM: NexusPilot (Built-in VRM 1.0)";
      return;
    }
    overlayRight.textContent = `Loading ${key}…`;
    let bytes = presetCache.get(key);
    if (!bytes) {
      bytes = await fetchPresetBytes(key);
      if (bytes) presetCache.set(key, bytes);
    }
    if (bytes) {
      host.fs.set("/nexus/upload.vrm", bytes);
      overlayRight.textContent = `Loaded CC0: ${key} (${Math.round(bytes.byteLength / 1024)} KB)`;
    } else {
      overlayRight.textContent = `Fallback VRM 1.0 (could not fetch ${key})`;
    }
  }

  async function handleVrmFile(file) {
    if (!file) return;
    const ab = await file.arrayBuffer();
    const bytes = new Uint8Array(ab);
    host.fs.set("/nexus/upload.vrm", bytes);
    overlayRight.textContent = `Loaded custom VRM: ${file.name} (${Math.round(bytes.byteLength / 1024)} KB)`;
  }

  // Controls wiring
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
    if (document.activeElement && (document.activeElement.tagName === "INPUT" || document.activeElement.tagName === "SELECT")) {
      return;
    }
    const bit = keyMap[e.code];
    if (bit) {
      heldKeys |= bit;
      if (e.code === "Space" || e.code.startsWith("Arrow")) e.preventDefault();
    }
    if (!e.repeat) {
      if (e.code === "KeyP") pendingActions |= ACT_SPAWN_PROP;
      else if (e.code === "KeyV") pendingActions |= ACT_CYCLE_DEBUG;
      else if (e.code === "KeyB") pendingActions |= ACT_TOGGLE_BOT;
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

  stage.addEventListener("mousedown", (e) => {
    stage.focus();
    if (document.pointerLockElement === stage) {
      if (e.button === 0) pendingActions |= ACT_THROW;
      return;
    }
    if (e.button === 0) {
      dragging = true;
      lastX = e.clientX;
      lastY = e.clientY;
    }
  });

  window.addEventListener("mouseup", () => { dragging = false; });

  window.addEventListener("mousemove", (e) => {
    if (document.pointerLockElement === stage) {
      accumDx += e.movementX;
      accumDy += e.movementY;
    } else if (dragging) {
      accumDx += (e.clientX - lastX) * 1.35;
      accumDy += (e.clientY - lastY) * 1.35;
      lastX = e.clientX;
      lastY = e.clientY;
    }
  });

  stage.addEventListener("wheel", (e) => {
    e.preventDefault();
    accumScroll += e.deltaY < 0 ? 1.0 : -1.0;
  }, { passive: false });

  btnLock.addEventListener("click", () => {
    if (stage.requestPointerLock) stage.requestPointerLock();
  });

  document.addEventListener("pointerlockchange", () => {
    const locked = document.pointerLockElement === stage;
    overlayLeft.textContent = locked
      ? "Pointer Locked (ESC to unlock) · WASD Move · LMB Throw · Wheel 1P/3P"
      : "Click canvas for Pointer Lock · Drag to orbit · Drop any .vrm file here";
  });

  btnPause.addEventListener("click", () => {
    paused = !paused;
    btnPause.textContent = paused ? "Resume" : "Pause";
  });

  resSelect.addEventListener("change", () => {
    const [w, h] = resSelect.value.split("x").map(Number);
    viewW = w;
    viewH = h;
    canvas.width = w;
    canvas.height = h;
  });

  presetSelect.addEventListener("change", () => applyPreset(presetSelect.value));
  btnThrow.addEventListener("click", () => { pendingActions |= ACT_THROW; });
  btnProp.addEventListener("click", () => { pendingActions |= ACT_SPAWN_PROP; });
  btnDebug.addEventListener("click", () => { pendingActions |= ACT_CYCLE_DEBUG; });
  btnBot.addEventListener("click", () => { pendingActions |= ACT_TOGGLE_BOT; });
  btnReset.addEventListener("click", () => { pendingActions |= ACT_RESET; });

  // Drag-and-drop VRM support on both dropzone and 3D stage
  dropzone.addEventListener("click", () => fileInput.click());
  fileInput.addEventListener("change", (e) => {
    if (e.target.files && e.target.files[0]) handleVrmFile(e.target.files[0]);
  });

  for (const target of [dropzone, stage]) {
    target.addEventListener("dragover", (e) => {
      e.preventDefault();
      target.classList.add(target === stage ? "drop-active" : "drag");
    });
    target.addEventListener("dragleave", () => {
      target.classList.remove("drop-active", "drag");
    });
    target.addEventListener("drop", (e) => {
      e.preventDefault();
      target.classList.remove("drop-active", "drag");
      const file = e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files[0];
      if (file) handleVrmFile(file);
    });
  }

  // Iroh Relay WebSocket hook
  btnRelay.addEventListener("click", () => {
    if (relayWs) {
      relayWs.close();
      relayWs = null;
      btnRelay.textContent = "Connect Relay";
      relayStatus.textContent = "Local QUIC Peer Active";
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
        relayStatus.textContent = "Relay Connected";
      };
      ws.onmessage = (ev) => {
        if (ev.data instanceof ArrayBuffer) {
          host.fs.set("/nexus/net_rx.bin", new Uint8Array(ev.data));
        }
      };
      ws.onerror = () => {
        relayStatus.textContent = "Relay unreachable (local QUIC active)";
      };
      ws.onclose = () => {
        relayWs = null;
        btnRelay.textContent = "Connect Relay";
      };
    } catch (_e) {
      relayStatus.textContent = "Invalid WS URL";
    }
  });

  // WebGPU WGSL viewer + live `navigator.gpu` validation
  btnWgslToggle.addEventListener("click", () => {
    const show = wgslPreview.hidden;
    wgslPreview.hidden = !show;
    btnWgslToggle.textContent = show ? "Hide WGSL" : "Show WGSL";
    if (show && host.fs.has("/nexus/scene.wgsl")) {
      wgslPreview.textContent = textDecoder.decode(host.fs.get("/nexus/scene.wgsl"));
    }
  });

  btnWgslValidate.addEventListener("click", async () => {
    if (!host.fs.has("/nexus/scene.wgsl")) {
      webgpuResult.textContent = "Wait for first WASM frame to emit WGSL.";
      return;
    }
    const wgsl = textDecoder.decode(host.fs.get("/nexus/scene.wgsl"));
    const skin = host.fs.has("/nexus/skinning.wgsl")
      ? textDecoder.decode(host.fs.get("/nexus/skinning.wgsl"))
      : "";
    if (!navigator.gpu) {
      webgpuResult.textContent = `WebGPU API unavailable in this browser (WGSL ready: ${wgsl.length + skin.length} B).`;
      return;
    }
    try {
      const adapter = await navigator.gpu.requestAdapter();
      if (!adapter) {
        webgpuResult.textContent = "No WebGPU adapter available.";
        return;
      }
      const device = await adapter.requestDevice();
      const m1 = device.createShaderModule({ code: wgsl });
      const info1 = await m1.getCompilationInfo();
      const errs = info1.messages
        .filter((m) => m.type === "error")
        .map((e) => `scene.wgsl:${e.lineNum}: ${e.message}`);
      if (skin.length > 0) {
        const m2 = device.createShaderModule({ code: skin });
        const info2 = await m2.getCompilationInfo();
        for (const e of info2.messages.filter((m) => m.type === "error")) {
          errs.push(`skinning.wgsl:${e.lineNum}: ${e.message}`);
        }
      }
      if (errs.length === 0) {
        webgpuResult.textContent = `WebGPU validated scene.wgsl (${wgsl.length} B) + skinning.wgsl (${skin.length} B) with 0 errors!`;
      } else {
        webgpuResult.textContent = `WGSL errors: ${errs.join("; ")}`;
      }
    } catch (err) {
      webgpuResult.textContent = `WebGPU check: ${err.message}`;
    }
  });

  // Fetch & compile `nexus_web.wasm`
  try {
    setStatus("loading", "Fetching nexus_web.wasm…");
    const resp = await fetch("./nexus_web.wasm");
    if (!resp.ok) throw new Error(`HTTP ${resp.status} loading ./nexus_web.wasm`);
    const bytes = await resp.arrayBuffer();
    wasmModule = await WebAssembly.compile(bytes);
    setStatus("ok", `Running Nexus WASM (${Math.round(bytes.byteLength / 1024)} KB)`);
  } catch (err) {
    setStatus("err", `WASM load failed: ${err.message}`);
    return;
  }

  // Kick off default CC0 VRM preset loads asynchronously (Polydancer for local, Polybot for bot)
  applyPreset(presetSelect.value);
  fetchPresetBytes("polybot.vrm").then((b) => {
    if (b) {
      presetCache.set("polybot.vrm", b);
      host.fs.set("/nexus/bot.vrm", b);
    }
  });

  let lastTs = performance.now();
  let frameBusy = false;

  async function stepFrame(now) {
    requestAnimationFrame(stepFrame);
    if (paused || frameBusy || !wasmModule) return;
    frameBusy = true;
    const dt = Math.min(0.05, Math.max(0.008, (now - lastTs) / 1000));
    lastTs = now;

    const bits = heldKeys | pendingActions;
    pendingActions = 0;
    const dx = accumDx;
    const dy = accumDy;
    const sc = accumScroll;
    accumDx = 0;
    accumDy = 0;
    accumScroll = 0;

    host.fs.set("/nexus/input.bin", encodeInputPacket(viewW, viewH, bits, dt, dx, dy, sc));

    try {
      const instance = await WebAssembly.instantiate(wasmModule, host.imports);
      host.bindMemory(instance.exports.memory);
      instance.exports._start();

      const rgba = host.fs.get("/nexus/frame.rgba");
      if (rgba && rgba.byteLength === viewW * viewH * 4) {
        if (canvas.width !== viewW || canvas.height !== viewH) {
          canvas.width = viewW;
          canvas.height = viewH;
        }
        const img = new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), viewW, viewH);
        ctx.putImageData(img, 0, 0);
      }

      // Forward outgoing length-prefixed Iroh relay frames over active WebSocket when open
      const netTx = host.fs.get("/nexus/net_tx.bin");
      if (relayWs && relayWs.readyState === WebSocket.OPEN && netTx && netTx.byteLength >= 4) {
        const tdv = new DataView(netTx.buffer, netTx.byteOffset, netTx.byteLength);
        let off = 0;
        let sentCount = 0;
        while (off + 4 <= netTx.byteLength) {
          const flen = tdv.getUint32(off, true);
          off += 4;
          if (flen === 0 || off + flen > netTx.byteLength) break;
          relayWs.send(netTx.subarray(off, off + flen));
          off += flen;
          sentCount++;
        }
        if (sentCount > 0) {
          relayStatus.textContent = `Relay Connected (tx ${sentCount} frames)`;
        }
      }

      const hudRaw = host.fs.get("/nexus/hud.json");
      if (hudRaw) {
        const h = JSON.parse(textDecoder.decode(hudRaw));
        hudFps.textContent = `${Math.round(h.fps)}`;
        hudCell.textContent = `(${h.cellX}, ${h.cellZ})`;
        hudCam.textContent = h.firstPerson ? "1st Person" : "3rd Person";
        hudBodies.textContent = String(h.bodies);
        hudPeers.textContent = String(h.peers);
        hudT1.textContent = String(h.tier1Props);
        hudVrm.textContent = `${h.vrmName} (${h.vrmTris}t)`;
        hudWgsl.textContent = `${Math.round(h.wgslBytes / 1024)} KB · ${h.gpuDraws} draws`;
        overlayRight.textContent = `VRM: ${h.vrmName} · ${h.status}`;
      }
    } catch (err) {
      setStatus("err", `Runtime error: ${err.message}`);
      paused = true;
    } finally {
      frameBusy = false;
    }
  }

  requestAnimationFrame(stepFrame);
}

bootBrowserApp();
