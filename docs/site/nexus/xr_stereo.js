// Nexus WebXR Stereoscopic Dual-Eye & 6DoF Hand-Laser Helper (`xr_stereo.js`)
//
// Self-contained ES module (also registered on `window.NexusXrStereo`) that wires
// WebXR `XRWebGLLayer` dual-eye rendering + 6DoF controller pose/gamepad polling
// into the shared Glorious WASM C-ABI (`nexus_xr_set_pose`,
// `nexus_xr_set_eye_view_proj`, `nexus_xr_pack_eye_cam`, `nexus_xr_step_hand_lasers`)
// without modifying `nexus.js` directly.
//
// Minimal 20-line integration hook inside `nexus.js`:
//   import { startXrStereoSession } from "./xr_stereo.js";
//   const controller = await startXrStereoSession({
//     gl: renderer.gl,
//     wasm,
//     renderer,
//     stepFrame: (dt) => wasm.step(dt, heldKeys, 0, 0, 0, 0),
//     onEnd: () => { if (btnVr) btnVr.textContent = "Enter VR"; }
//   });

const MAT4_BYTES = 64;

/**
 * Reusable zero-leak scratch allocator for pushing 16-float column-major
 * `view` + `proj` matrices into WASM linear memory per XR eye.
 */
export class XrWasmMatrixScratch {
  constructor(wasm) {
    this.wasm = wasm;
    this.viewPtr = 0;
    this.projPtr = 0;
  }

  ensure() {
    const ex = this.wasm && this.wasm.ex;
    if (!ex || typeof ex.nexus_alloc !== "function") return false;
    if (!this.viewPtr) this.viewPtr = ex.nexus_alloc(MAT4_BYTES);
    if (!this.projPtr) this.projPtr = ex.nexus_alloc(MAT4_BYTES);
    return this.viewPtr > 0 && this.projPtr > 0;
  }

  setEyeViewProj(eyeIdx, viewMat16, projMat16) {
    const ex = this.wasm && this.wasm.ex;
    if (!ex || typeof ex.nexus_xr_set_eye_view_proj !== "function") return false;
    if (!this.ensure()) return false;
    const mem = this.wasm.memory.buffer;
    new Float32Array(mem, this.viewPtr >>> 0, 16).set(viewMat16);
    new Float32Array(mem, this.projPtr >>> 0, 16).set(projMat16);
    return ex.nexus_xr_set_eye_view_proj(eyeIdx | 0, this.viewPtr, this.projPtr) !== 0;
  }

  dispose() {
    const ex = this.wasm && this.wasm.ex;
    if (ex && typeof ex.nexus_free === "function") {
      if (this.viewPtr) ex.nexus_free(this.viewPtr, MAT4_BYTES);
      if (this.projPtr) ex.nexus_free(this.projPtr, MAT4_BYTES);
    }
    this.viewPtr = 0;
    this.projPtr = 0;
  }
}

export function xrPackEyeCam(wasm, eyeIdx) {
  const ex = wasm && wasm.ex;
  if (!ex || typeof ex.nexus_xr_pack_eye_cam !== "function") return 0;
  return ex.nexus_xr_pack_eye_cam(eyeIdx | 0) | 0;
}

export function xrStepHandLasers(wasm) {
  const ex = wasm && wasm.ex;
  if (!ex || typeof ex.nexus_xr_step_hand_lasers !== "function") return false;
  return ex.nexus_xr_step_hand_lasers() !== 0;
}

/**
 * Poll 6DoF WebXR `XRInputSource` aim (`targetRaySpace`, fallback `gripSpace`)
 * poses and standard `xr-standard` gamepad buttons/thumbsticks.
 */
export function pollXrInputSources(session, xrFrame, xrRefSpace, headPos) {
  const left = {
    pos: [headPos[0] - 0.25, headPos[1] - 0.35, headPos[2] - 0.3],
    rot: [0, 0, 0, 1],
    trigger: 0,
    grip: 0,
    thumbX: 0,
    thumbY: 0,
    primaryBtn: false
  };
  const right = {
    pos: [headPos[0] + 0.25, headPos[1] - 0.35, headPos[2] - 0.3],
    rot: [0, 0, 0, 1],
    trigger: 0,
    grip: 0,
    thumbX: 0,
    thumbY: 0,
    primaryBtn: false
  };

  for (const src of session.inputSources) {
    // Prefer targetRaySpace for accurate 6DoF laser aiming onto 3D Worldspace UI panels.
    const aimSpace = src.targetRaySpace || src.gripSpace;
    const pose = aimSpace && xrRefSpace ? xrFrame.getPose(aimSpace, xrRefSpace) : null;
    const gp = src.gamepad;
    const dst = src.handedness === "left" ? left : src.handedness === "right" ? right : null;
    if (!dst) continue;
    if (pose) {
      const p = pose.transform.position;
      const q = pose.transform.orientation;
      dst.pos[0] = p.x; dst.pos[1] = p.y; dst.pos[2] = p.z;
      dst.rot[0] = q.x; dst.rot[1] = q.y; dst.rot[2] = q.z; dst.rot[3] = q.w;
    }
    if (gp) {
      dst.trigger = gp.buttons[0] ? gp.buttons[0].value : 0;
      dst.grip = gp.buttons[1] ? gp.buttons[1].value : 0;
      dst.thumbX = gp.axes[2] || gp.axes[0] || 0;
      // Invert WebXR gamepad Y so pushing forward is +1 (matching xr.glorious).
      dst.thumbY = -(gp.axes[3] || gp.axes[1] || 0);
      dst.primaryBtn = !!(gp.buttons[4] && gp.buttons[4].pressed);
    }
  }
  return { left, right };
}

/**
 * Start a full stereoscopic `XRWebGLLayer` immersive-vr session that renders
 * left & right `XRView`s through the shared Nexus PBR/MToon/Sky/3D-UI pipeline.
 */
export async function startXrStereoSession({
  gl,
  wasm,
  renderer,
  stepFrame,
  onStart,
  onEnd
}) {
  if (typeof navigator === "undefined" || !navigator.xr) {
    throw new Error("WebXR not supported in this browser");
  }
  if (gl && typeof gl.makeXRCompatible === "function") {
    await gl.makeXRCompatible();
  }
  const session = await navigator.xr.requestSession("immersive-vr", {
    optionalFeatures: ["local-floor", "bounded-floor", "hand-tracking"]
  });
  const baseLayer = gl ? new XRWebGLLayer(session, gl) : null;
  if (baseLayer) {
    session.updateRenderState({ baseLayer, depthNear: 0.05, depthFar: 320.0 });
  }
  const refSpace = await session.requestReferenceSpace("local-floor").catch(
    () => session.requestReferenceSpace("local")
  );

  const scratch = new XrWasmMatrixScratch(wasm);
  let active = true;
  let lastTimeMs = 0;

  if (typeof wasm.xrSetActive === "function") wasm.xrSetActive(true);
  if (typeof onStart === "function") onStart(session);

  session.addEventListener("end", () => {
    active = false;
    scratch.dispose();
    if (gl) gl.bindFramebuffer(gl.FRAMEBUFFER, null);
    if (typeof wasm.xrSetActive === "function") wasm.xrSetActive(false);
    if (typeof onEnd === "function") onEnd();
  });

  const onXrFrame = (timeMs, xrFrame) => {
    if (!active) return;
    session.requestAnimationFrame(onXrFrame);

    const dt = lastTimeMs > 0 ? Math.min(0.05, Math.max(1 / 240, (timeMs - lastTimeMs) / 1000)) : 1 / 72;
    lastTimeMs = timeMs;

    const viewerPose = xrFrame.getViewerPose(refSpace);
    if (viewerPose) {
      const hp = viewerPose.transform.position;
      const hq = viewerPose.transform.orientation;
      const headPos = [hp.x, hp.y, hp.z];
      const headRot = [hq.x, hq.y, hq.z, hq.w];
      const { left, right } = pollXrInputSources(session, xrFrame, refSpace, headPos);

      if (typeof wasm.xrSetPose === "function") {
        wasm.xrSetPose(
          headPos, headRot,
          left.pos, left.rot, left.trigger, left.grip, left.thumbX, left.thumbY,
          right.pos, right.rot, right.trigger, right.grip, right.thumbX, right.thumbY, right.primaryBtn
        );
      }
      for (let i = 0; i < viewerPose.views.length && i < 2; i++) {
        const v = viewerPose.views[i];
        scratch.setEyeViewProj(i, v.transform.inverse.matrix, v.projectionMatrix);
      }
      xrStepHandLasers(wasm);
    }

    const epoch = typeof stepFrame === "function" ? stepFrame(dt) : 0;

    if (viewerPose && baseLayer && gl && renderer) {
      gl.bindFramebuffer(gl.FRAMEBUFFER, baseLayer.framebuffer);
      for (let i = 0; i < viewerPose.views.length && i < 2; i++) {
        const view = viewerPose.views[i];
        const vp = baseLayer.getViewport(view);
        xrPackEyeCam(wasm, i);
        if (typeof renderer.renderEye === "function") {
          renderer.renderEye(wasm, epoch, baseLayer.framebuffer, vp, i);
        } else {
          gl.bindFramebuffer(gl.FRAMEBUFFER, baseLayer.framebuffer);
          gl.viewport(vp.x, vp.y, vp.width, vp.height);
          renderer.render(wasm, epoch);
        }
      }
    } else if (renderer) {
      renderer.render(wasm, epoch);
    }
  };

  session.requestAnimationFrame(onXrFrame);
  return {
    session,
    end: () => session.end()
  };
}

if (typeof globalThis !== "undefined") {
  globalThis.NexusXrStereo = {
    XrWasmMatrixScratch,
    xrPackEyeCam,
    xrStepHandLasers,
    pollXrInputSources,
    startXrStereoSession
  };
}
