// =========================================================================
// Nexus All-Worldspace 3D UX Engine (Flatscreen + VR Unified)
//
// Zero 2D HTML modals or screenspace overlays: EVERY UI surface is a real
// 3D worldspace quad (`SceneDrawList` panel pool 0..15) rendered with
// depth-testing, planar mirror reflections, and real 3D volumetric glowing
// Bézier ribbon wires (`nexus_ws_wires_*`) physically curving through the
// 3D Sanctuary and plugging directly into scripted 3D objects!
//
// Surfaces:
//   - Panel 0: 3D Worldspace Curved Dash (Worlds / Inventory / Inspector /
//              Avatar / People / Settings — every feature clickable & typable!)
//   - Panel 1: 3D Glowing Circular Radial Context Menu + Circular Submenus
//              (Right-click tap or `F` key — 8 luminous 3D petals!)
//   - Panel 2: 3D Floating Quick-Chat / Status Pill (`Enter` key)
//   - Panel 3: 3D Script-Graph Floating Action Bar
//   - Panels 4..15: 3D Niri-Tiled Script-Graph Code Tiles + Live 3D Anchor
//                   connected by REAL 3D Glowing Bézier Ribbon Wires!
// =========================================================================

// ---- Compact 3D Vector / Matrix / Quaternion Math ----
function v3(x, y, z) { return [x, y, z]; }
function vAdd(a, b) { return [a[0] + b[0], a[1] + b[1], a[2] + b[2]]; }
function vSub(a, b) { return [a[0] - b[0], a[1] - b[1], a[2] - b[2]]; }
function vScale(a, s) { return [a[0] * s, a[1] * s, a[2] * s]; }
function vDot(a, b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
function vCross(a, b) {
  return [
    a[1] * b[2] - a[2] * b[1],
    a[2] * b[0] - a[0] * b[2],
    a[0] * b[1] - a[1] * b[0],
  ];
}
function vLen(a) { return Math.hypot(a[0], a[1], a[2]); }
function vNorm(a, fb = [0, 0, 1]) {
  const l = vLen(a);
  return l > 1e-6 ? [a[0] / l, a[1] / l, a[2] / l] : fb;
}

// Build quaternion whose local +X = right, +Y = up, +Z = normal (facing viewer)
function quatFromBasis(right, up, normal) {
  const m00 = right[0], m01 = up[0], m02 = normal[0];
  const m10 = right[1], m11 = up[1], m12 = normal[1];
  const m20 = right[2], m21 = up[2], m22 = normal[2];
  const tr = m00 + m11 + m22;
  let x, y, z, w;
  if (tr > 0) {
    const s = Math.sqrt(tr + 1.0) * 2;
    w = 0.25 * s;
    x = (m21 - m12) / s;
    y = (m02 - m20) / s;
    z = (m10 - m01) / s;
  } else if (m00 > m11 && m00 > m22) {
    const s = Math.sqrt(1.0 + m00 - m11 - m22) * 2;
    w = (m21 - m12) / s;
    x = 0.25 * s;
    y = (m01 + m10) / s;
    z = (m02 + m20) / s;
  } else if (m11 > m22) {
    const s = Math.sqrt(1.0 + m11 - m00 - m22) * 2;
    w = (m02 - m20) / s;
    x = (m01 + m10) / s;
    y = 0.25 * s;
    z = (m12 + m21) / s;
  } else {
    const s = Math.sqrt(1.0 + m22 - m00 - m11) * 2;
    w = (m10 - m01) / s;
    x = (m02 + m20) / s;
    y = (m12 + m21) / s;
    z = 0.25 * s;
  }
  const l = Math.hypot(x, y, z, w) || 1;
  return [x / l, y / l, z / l, w / l];
}

function quatRotateVec(q, v) {
  const qx = q[0], qy = q[1], qz = q[2], qw = q[3];
  const vx = v[0], vy = v[1], vz = v[2];
  const tx = 2 * (qy * vz - qz * vy);
  const ty = 2 * (qz * vx - qx * vz);
  const tz = 2 * (qx * vy - qy * vx);
  return [
    vx + qw * tx + (qy * tz - qz * ty),
    vy + qw * ty + (qz * tx - qx * tz),
    vz + qw * tz + (qx * ty - qy * tx),
  ];
}

function invertMat4(m) {
  const out = new Float32Array(16);
  const a00 = m[0], a01 = m[1], a02 = m[2], a03 = m[3];
  const a10 = m[4], a11 = m[5], a12 = m[6], a13 = m[7];
  const a20 = m[8], a21 = m[9], a22 = m[10], a23 = m[11];
  const a30 = m[12], a31 = m[13], a32 = m[14], a33 = m[15];
  const b00 = a00 * a11 - a01 * a10, b01 = a00 * a12 - a02 * a10;
  const b02 = a00 * a13 - a03 * a10, b03 = a01 * a12 - a02 * a11;
  const b04 = a01 * a13 - a03 * a11, b05 = a02 * a13 - a03 * a12;
  const b06 = a20 * a31 - a21 * a30, b07 = a20 * a32 - a22 * a30;
  const b08 = a20 * a33 - a23 * a30, b09 = a21 * a32 - a22 * a31;
  const b10 = a21 * a33 - a23 * a31, b11 = a22 * a33 - a23 * a32;
  let det = b00 * b11 - b01 * b10 + b02 * b09 + b03 * b08 - b04 * b07 + b05 * b06;
  if (Math.abs(det) < 1e-10) return null;
  det = 1.0 / det;
  out[0] = (a11 * b11 - a12 * b10 + a13 * b09) * det;
  out[1] = (a02 * b10 - a01 * b11 - a03 * b09) * det;
  out[2] = (a31 * b05 - a32 * b04 + a33 * b03) * det;
  out[3] = (a22 * b04 - a21 * b05 - a23 * b03) * det;
  out[4] = (a12 * b08 - a10 * b11 - a13 * b07) * det;
  out[5] = (a00 * b11 - a02 * b08 + a03 * b07) * det;
  out[6] = (a32 * b02 - a30 * b05 - a33 * b01) * det;
  out[7] = (a20 * b05 - a22 * b02 + a23 * b01) * det;
  out[8] = (a10 * b10 - a11 * b08 + a13 * b06) * det;
  out[9] = (a01 * b08 - a00 * b10 - a03 * b06) * det;
  out[10] = (a30 * b04 - a31 * b02 + a33 * b00) * det;
  out[11] = (a21 * b02 - a20 * b04 - a23 * b00) * det;
  out[12] = (a11 * b07 - a10 * b09 - a12 * b06) * det;
  out[13] = (a00 * b09 - a01 * b07 + a02 * b06) * det;
  out[14] = (a31 * b01 - a30 * b03 - a32 * b00) * det;
  out[15] = (a20 * b03 - a21 * b01 + a22 * b00) * det;
  return out;
}

function mulMat4Vec4(m, x, y, z, w) {
  return [
    m[0] * x + m[4] * y + m[8] * z + m[12] * w,
    m[1] * x + m[5] * y + m[9] * z + m[13] * w,
    m[2] * x + m[6] * y + m[10] * z + m[14] * w,
    m[3] * x + m[7] * y + m[11] * z + m[15] * w,
  ];
}

// ---- Canvas 2D Drawing Primitives ----
function roundRectPath(ctx, x, y, w, h, r) {
  const rr = Math.min(r, w * 0.5, h * 0.5);
  ctx.beginPath();
  ctx.moveTo(x + rr, y);
  ctx.arcTo(x + w, y, x + w, y + h, rr);
  ctx.arcTo(x + w, y + h, x, y + h, rr);
  ctx.arcTo(x, y + h, x, y, rr);
  ctx.arcTo(x, y, x + w, y, rr);
  ctx.closePath();
}

function drawGlassPanelBg(ctx, w, h, borderColor = "rgba(125,211,252,0.45)", bgTop = "rgba(10,16,28,0.92)", bgBot = "rgba(6,10,19,0.94)") {
  ctx.clearRect(0, 0, w, h);
  const g = ctx.createLinearGradient(0, 0, 0, h);
  g.addColorStop(0, bgTop);
  g.addColorStop(1, bgBot);
  roundRectPath(ctx, 4, 4, w - 8, h - 8, 22);
  ctx.fillStyle = g;
  ctx.fill();
  ctx.lineWidth = 3;
  ctx.strokeStyle = borderColor;
  ctx.stroke();
}

function drawClipText(ctx, text, x, y, maxW, font, color, align = "left") {
  ctx.save();
  ctx.font = font;
  ctx.fillStyle = color;
  ctx.textAlign = align;
  ctx.textBaseline = "middle";
  let s = String(text ?? "");
  if (maxW > 12 && ctx.measureText(s).width > maxW) {
    while (s.length > 1 && ctx.measureText(s + "…").width > maxW) s = s.slice(0, -1);
    s += "…";
  }
  ctx.fillText(s, x, y);
  ctx.restore();
}

const SCRIPT_PRESETS = [
  "MusicalSynthPad",
  "AutoElevator",
  "BasketballScoreboard",
  "InteractiveLamp",
  "RainbowBeacon",
  "BouncePad",
  "Spinner",
  "HoverBob",
];

const SHADER_PRESETS = [
  "PortalVortex",
  "HologramGrid",
  "LavaCrystal",
  "AuroraGlow",
  "IridescentGlass",
];

const AVATAR_PRESETS = [
  { id: 0, key: "vita.vrm", name: "Vita", sub: "CC0 Humanoid VRM" },
  { id: 1, key: "shino.vrm", name: "Shino", sub: "CC0 Humanoid VRM" },
  { id: 2, key: "kai.vrm", name: "Kai", sub: "CC0 Humanoid VRM" },
  { id: 3, key: "builtin", name: "Built-in", sub: "Procedural Avatar" },
];

const BRUSH_COLORS = [
  { name: "Cyan", hex: "#47e0ff", rgb: [0.28, 0.88, 1.0] },
  { name: "Gold", hex: "#fcd34d", rgb: [1.0, 0.83, 0.3] },
  { name: "Rose", hex: "#fb7185", rgb: [0.98, 0.44, 0.52] },
  { name: "Mint", hex: "#34d399", rgb: [0.2, 0.83, 0.6] },
  { name: "Violet", hex: "#a78bfa", rgb: [0.65, 0.55, 0.98] },
  { name: "Snow", hex: "#f8fafc", rgb: [0.97, 0.98, 0.99] },
];

export class WorldspaceUiEngine {
  constructor(opts) {
    this.wasm = opts.wasm;
    this.renderer = opts.renderer;
    this.canvas = opts.canvas;
    this.isOffline = !!opts.isOffline;
    this.activeAvatarKey = opts.initialAvatarKey || "vita.vrm";
    this.callbacks = opts.callbacks || {};

    // 16 reusable 3D worldspace panels backed by WASM SceneDrawList slots 0..15
    this.panels = [];
    for (let i = 0; i < 16; i++) {
      const c = document.createElement("canvas");
      c.width = i === 0 ? 1240 : i === 1 ? 680 : i === 2 ? 760 : i === 3 ? 1240 : 820;
      c.height = i === 0 ? 720 : i === 1 ? 680 : i === 2 ? 140 : i === 3 ? 124 : 620;
      this.panels.push({
        idx: i,
        texId: this.wasm.wsPanelTexId(i),
        canvas: c,
        ctx: c.getContext("2d"),
        active: false,
        dirty: false,
        pos: [0, 1.6, 0],
        rot: [0, 0, 0, 1],
        right: [1, 0, 0],
        up: [0, 1, 0],
        normal: [0, 0, 1],
        width: 1.0,
        height: 1.0,
        hitRegions: [],
        hoverRegion: null,
        cursorUV: null,
        meta: null,
      });
    }

    // Active states
    this.radialOpen = false;
    this.radialMenuId = "root";
    this.radialHoverIdx = -1;
    this.radialHubHover = false;
    this.radialContextLabel = "";

    this.dashOpen = false;
    this.dashTab = "worlds"; // worlds | inventory | inspector | avatar | people | settings
    this.dashWorldTitle = "Sunset Observatory";
    this.dashWorldTemplate = 0;
    this.dashWorldVis = 0;
    this.dashChatDraft = "";
    this.dashUserMoved = false;

    this.chatOpen = false;
    this.chatDraft = "";

    this.graphOpen = false;
    this.graphData = null;
    this.graphOrigin = null; // { center, right, up, normal }
    this.graphRailOffset = 0;
    this.graphRailTarget = 0;
    this.graphTiles = []; // [{ panelIdx, id, name, kind, col, source, cursor, scrollLine, floating, pos, rot, pulseUntil }]
    this.graphWires = [];
    this.graphPresetIdx = 0;
    this.graphStatus = "Ready • Click any 3D tile to edit, Ctrl+Enter to hot-reload";
    this.graphStatusErr = false;
    this.graphHelperSeq = 1;
    this.graphHighlightWire = null;
    this.graphWiresDirty = false;

    // Text editing focus (any 3D panel text area or text field!)
    this.focusedInput = null; // { kind: 'tile'|'chat'|'dashChat'|'worldTitle', tileId?, panelIdx }

    // Dragging a 3D panel in world space!
    this.dragState = null; // { panelIdx, tileObj?, planeNormal, planePoint, grabOffset }

    // Last raycast hover
    this.hoveredPanel = null;
    this.lastMouseX = 0;
    this.lastMouseY = 0;
    this.frameTick = 0;

    // Hidden IME / paste bridge so keyboard input & clipboard work cleanly on 3D panels
    this.imeEl = document.getElementById("ws-ime");
    if (this.imeEl) {
      this.imeEl.addEventListener("paste", (e) => {
        if (!this.focusedInput) return;
        const txt = (e.clipboardData || window.clipboardData)?.getData("text") || "";
        if (txt) {
          e.preventDefault();
          this.insertTextAtFocus(txt);
        }
      });
    }

    this.radialMenus = this.buildRadialMenus();
  }

  hasAnyOpen() {
    return this.radialOpen || this.dashOpen || this.graphOpen || this.chatOpen;
  }

  setActiveAvatarKey(key) {
    this.activeAvatarKey = key || "vita.vrm";
    if (this.dashOpen && this.dashTab === "avatar") this.redrawDash();
  }

  // ---- Camera Pose + Exact Screen-to-World Ray ----
  getCameraBasis() {
    const p = this.wasm.cameraPoseJson();
    if (!p) {
      return {
        eye: [0, 1.7, 4],
        fwd: [0, 0, -1],
        right: [1, 0, 0],
        up: [0, 1, 0],
        charPos: [0, 0, 4],
      };
    }
    return {
      eye: p.eye || [0, 1.7, 4],
      fwd: vNorm(p.fwd || [0, 0, -1], [0, 0, -1]),
      right: vNorm(p.right || [1, 0, 0], [1, 0, 0]),
      up: vNorm(p.up || [0, 1, 0], [0, 1, 0]),
      charPos: p.charPos || [0, 0, 4],
    };
  }

  screenToWorldRay(clientX, clientY) {
    const rect = this.canvas.getBoundingClientRect();
    const nx = ((clientX - rect.left) / Math.max(1, rect.width)) * 2 - 1;
    const ny = 1 - ((clientY - rect.top) / Math.max(1, rect.height)) * 2;
    const ex = this.wasm.ex;
    const camBytes = this.wasm.viewU8(ex.nexus_camera_ptr(), Math.min(144, ex.nexus_camera_len()));
    const f32 = new Float32Array(camBytes.buffer, camBytes.byteOffset, 36);
    const vp = f32.subarray(0, 16);
    const inv = invertMat4(vp);
    if (!inv) {
      const b = this.getCameraBasis();
      return { origin: b.eye, dir: b.fwd };
    }
    const near4 = mulMat4Vec4(inv, nx, ny, 0.0, 1.0);
    const far4 = mulMat4Vec4(inv, nx, ny, 1.0, 1.0);
    const nw = Math.abs(near4[3]) > 1e-6 ? 1 / near4[3] : 1;
    const fw = Math.abs(far4[3]) > 1e-6 ? 1 / far4[3] : 1;
    const pNear = [near4[0] * nw, near4[1] * nw, near4[2] * nw];
    const pFar = [far4[0] * fw, far4[1] * fw, far4[2] * fw];
    const eye = [f32[32], f32[33], f32[34]];
    return { origin: eye, dir: vNorm(vSub(pFar, pNear), [0, 0, -1]) };
  }

  setPanelTransform(panel, active, pos, right, up, width, height) {
    const r = vNorm(right, [1, 0, 0]);
    const u = vNorm(up, [0, 1, 0]);
    const n = vNorm(vCross(r, u), [0, 0, 1]);
    const uOrtho = vNorm(vCross(n, r), [0, 1, 0]);
    const q = quatFromBasis(r, uOrtho, n);
    panel.active = !!active;
    panel.pos = pos;
    panel.right = r;
    panel.up = uOrtho;
    panel.normal = n;
    panel.rot = q;
    panel.width = width;
    panel.height = height;
    this.wasm.wsPanelSet(
      panel.idx,
      panel.active ? 1 : 0,
      pos[0], pos[1], pos[2],
      q[0], q[1], q[2], q[3],
      width, height
    );
  }

  hidePanel(panel) {
    if (!panel.active) return;
    panel.active = false;
    panel.cursorUV = null;
    panel.hoverRegion = null;
    this.wasm.wsPanelSet(panel.idx, 0, 0, 0, 0, 0, 0, 0, 1, panel.width, panel.height);
    if (!this.hasAnyOpen()) {
      this.hoveredPanel = null;
      this.wasm.setLocalLaser?.(0, 0, 0, 0, 0, 0, 0);
    }
  }

  // Spawn a flat upright panel facing the camera at `dist` meters along camera forward
  spawnFacingPose(dist, yOff = 0.0, pitchTilt = 0.08) {
    const cam = this.getCameraBasis();
    const flatFwd = vNorm([cam.fwd[0], 0, cam.fwd[2]], [0, 0, -1]);
    const right = vNorm(vCross(flatFwd, [0, 1, 0]), [1, 0, 0]);
    const normal = vNorm(vAdd(vScale(flatFwd, -1), [0, pitchTilt, 0]), [0, 0, 1]);
    const up = vNorm(vCross(normal, right), [0, 1, 0]);
    const pos = vAdd(
      vAdd(cam.eye, vScale(cam.fwd, dist)),
      [0, yOff, 0]
    );
    // Keep above ground comfortably
    pos[1] = Math.max(pos[1], cam.charPos[1] + 0.85);
    return { pos, right, up, normal };
  }

  raycastAllPanels(clientX, clientY) {
    const ray = this.screenToWorldRay(clientX, clientY);
    let best = null;
    for (const p of this.panels) {
      if (!p.active) continue;
      const denom = vDot(ray.dir, p.normal);
      if (Math.abs(denom) < 1e-5) continue;
      const t = vDot(vSub(p.pos, ray.origin), p.normal) / denom;
      if (t <= 0.05 || t > 18.0) continue;
      if (best && t >= best.t) continue;
      const hit = vAdd(ray.origin, vScale(ray.dir, t));
      const rel = vSub(hit, p.pos);
      const lx = vDot(rel, p.right);
      const ly = vDot(rel, p.up);
      const u = lx / p.width + 0.5;
      const v = 0.5 - ly / p.height;
      if (u >= 0 && u <= 1 && v >= 0 && v <= 1) {
        best = { panel: p, t, hit, u, v, px: u * p.canvas.width, py: v * p.canvas.height };
      }
    }
    return best;
  }

  // =========================================================================
  // 1. 3D CIRCULAR RADIAL CONTEXT MENU (Panel 1)
  // =========================================================================
  buildRadialMenus() {
    const cb = this.callbacks;
    return {
      root: {
        title: "NEXUS",
        sub: "Radial Menu",
        items: [
          { label: "3D Dash", sub: "Tab", color: "#38bdf8", action: () => { this.setRadialOpen(false); this.setDashOpen(true); } },
          { label: "Script Graph", sub: "K", color: "#a78bfa", action: () => { this.setRadialOpen(false); this.setGraphOpen(true); } },
          { label: "Tools ▸", sub: "6 Tools", color: "#34d399", submenu: "tools" },
          { label: "Create ▸", sub: "Gadgets", color: "#fbbf24", submenu: "create" },
          { label: "Gizmos ▸", sub: "Transform", color: "#fb7185", submenu: "gizmos" },
          { label: "Avatar ▸", sub: "Emotes", color: "#f472b6", submenu: "avatar" },
          { label: "World ▸", sub: "Sky/Save", color: "#60a5fa", submenu: "world" },
          { label: "Social ▸", sub: "Chat/Mic", color: "#2dd4bf", submenu: "social" },
        ],
      },
      context: {
        title: "OBJECT",
        sub: "Quick Actions",
        items: [
          { label: "Script Graph", sub: "Edit 3D", color: "#a78bfa", action: () => { this.setRadialOpen(false); this.setGraphOpen(true); } },
          { label: "Inspect", sub: "3D Dash", color: "#38bdf8", action: () => { this.setRadialOpen(false); this.setDashOpen(true, "inspector"); } },
          { label: "Move", sub: "Gizmo G", color: "#34d399", action: () => { cb.setGizmo?.(0); this.setRadialOpen(false); } },
          { label: "Rotate", sub: "Gizmo R", color: "#fbbf24", action: () => { cb.setGizmo?.(1); this.setRadialOpen(false); } },
          { label: "Duplicate", sub: "Clone", color: "#60a5fa", action: () => { cb.duplicateSlot?.(); this.setRadialOpen(false); } },
          { label: "Delete", sub: "Remove", color: "#fb7185", action: () => { cb.deleteSlot?.(); this.setRadialOpen(false); } },
          { label: "Save DB", sub: "Persist", color: "#2dd4bf", action: () => { cb.saveWorldSnapshot?.(); this.setRadialOpen(false); } },
          { label: "All Menus ▸", sub: "Root", color: "#cbd5e1", submenu: "root" },
        ],
      },
      tools: {
        title: "TOOLS",
        sub: "Active Tool",
        items: [
          { label: "Grab", sub: "1", color: "#38bdf8", action: () => { cb.selectTool?.(0); this.setRadialOpen(false); } },
          { label: "Inspect", sub: "2", color: "#a78bfa", action: () => { cb.selectTool?.(1); this.setRadialOpen(false); } },
          { label: "Toolgun", sub: "3", color: "#fbbf24", action: () => { cb.selectTool?.(2); this.setRadialOpen(false); } },
          { label: "Glue", sub: "4", color: "#34d399", action: () => { cb.selectTool?.(3); this.setRadialOpen(false); } },
          { label: "3D Draw", sub: "B", color: "#f472b6", action: () => { cb.selectTool?.(4); this.setRadialOpen(false); } },
          { label: "Wire", sub: "6", color: "#fb7185", action: () => { cb.selectTool?.(5); this.setRadialOpen(false); } },
        ],
      },
      create: {
        title: "CREATE",
        sub: "Spawn in 3D",
        items: [
          { label: "Button", sub: "Gadget", color: "#38bdf8", action: () => { cb.spawnGadget?.(0); this.setRadialOpen(false); } },
          { label: "Slider", sub: "Gadget", color: "#60a5fa", action: () => { cb.spawnGadget?.(1); this.setRadialOpen(false); } },
          { label: "Door", sub: "Gadget", color: "#34d399", action: () => { cb.spawnGadget?.(2); this.setRadialOpen(false); } },
          { label: "JumpPad", sub: "Bounce", color: "#fbbf24", action: () => { cb.spawnGadget?.(3); this.setRadialOpen(false); } },
          { label: "NeonSign", sub: "Glow", color: "#f472b6", action: () => { cb.spawnGadget?.(4); this.setRadialOpen(false); } },
          { label: "SynthPad", sub: "Musical", color: "#a78bfa", action: () => { cb.spawnGadget?.(5); this.setRadialOpen(false); } },
          { label: "Phys Prop", sub: "P", color: "#fb7185", action: () => { cb.spawnProp?.(); this.setRadialOpen(false); } },
        ],
      },
      gizmos: {
        title: "GIZMOS",
        sub: "Edit Slot",
        items: [
          { label: "Move", sub: "G", color: "#38bdf8", action: () => { cb.setGizmo?.(0); this.setRadialOpen(false); } },
          { label: "Rotate", sub: "R", color: "#34d399", action: () => { cb.setGizmo?.(1); this.setRadialOpen(false); } },
          { label: "Scale", sub: "X", color: "#fbbf24", action: () => { cb.setGizmo?.(2); this.setRadialOpen(false); } },
          { label: "Gizmo Off", sub: "Clear", color: "#94a3b8", action: () => { cb.setGizmo?.(-1); this.setRadialOpen(false); } },
          { label: "Undo", sub: "Ctrl+Z", color: "#a78bfa", action: () => { cb.undo?.(); this.setRadialOpen(false); } },
          { label: "Redo", sub: "Ctrl+Y", color: "#f472b6", action: () => { cb.redo?.(); this.setRadialOpen(false); } },
        ],
      },
      avatar: {
        title: "AVATAR",
        sub: "Emotes & Cam",
        items: [
          { label: "Wave", sub: "7", color: "#38bdf8", action: () => { this.wasm.setEmote(1); this.setRadialOpen(false); } },
          { label: "Dance", sub: "8", color: "#f472b6", action: () => { this.wasm.setEmote(2); this.setRadialOpen(false); } },
          { label: "Sit", sub: "9", color: "#fbbf24", action: () => { this.wasm.setEmote(3); this.setRadialOpen(false); } },
          { label: "Stop", sub: "0", color: "#94a3b8", action: () => { this.wasm.setEmote(0); this.setRadialOpen(false); } },
          { label: "1P / 3P", sub: "Camera", color: "#34d399", action: () => { cb.toggleCamera?.(); this.setRadialOpen(false); } },
          { label: "Mirror", sub: "Toggle", color: "#a78bfa", action: () => { cb.toggleMirror?.(); this.setRadialOpen(false); } },
        ],
      },
      world: {
        title: "WORLD",
        sub: "Atmosphere",
        items: [
          { label: "Golden Hr", sub: "Sunset", color: "#fbbf24", action: () => { this.wasm.setTimeOfDay(0); this.setRadialOpen(false); } },
          { label: "Daylight", sub: "Clear", color: "#38bdf8", action: () => { this.wasm.setTimeOfDay(1); this.setRadialOpen(false); } },
          { label: "Twilight", sub: "Stars", color: "#a78bfa", action: () => { this.wasm.setTimeOfDay(2); this.setRadialOpen(false); } },
          { label: "Copy Link", sub: "Invite", color: "#34d399", action: () => { cb.copyInvite?.(); this.setRadialOpen(false); } },
          { label: "Worlds", sub: "Dash", color: "#60a5fa", action: () => { this.setRadialOpen(false); this.setDashOpen(true, "worlds"); } },
          { label: "Settings", sub: "Dash", color: "#94a3b8", action: () => { this.setRadialOpen(false); this.setDashOpen(true, "settings"); } },
        ],
      },
      social: {
        title: "SOCIAL",
        sub: "Room & Voice",
        items: [
          { label: "3D Chat", sub: "Enter", color: "#38bdf8", action: () => { this.setRadialOpen(false); this.setChatOpen(true); } },
          { label: "Mic", sub: "Voice", color: "#34d399", action: () => { cb.toggleMic?.(); this.setRadialOpen(false); } },
          { label: "Screen", sub: "Cinema", color: "#fbbf24", action: () => { cb.toggleScreenShare?.(); this.setRadialOpen(false); } },
          { label: "Bot", sub: "Toggle", color: "#a78bfa", action: () => { cb.toggleBot?.(); this.setRadialOpen(false); } },
          { label: "People", sub: "Dash", color: "#f472b6", action: () => { this.setRadialOpen(false); this.setDashOpen(true, "people"); } },
          { label: "Inspector", sub: "Dash", color: "#2dd4bf", action: () => { this.setRadialOpen(false); this.setDashOpen(true, "inspector"); } },
        ],
      },
    };
  }

  setRadialOpen(open, menuId) {
    this.radialOpen = !!open;
    const p = this.panels[1];
    if (!this.radialOpen) {
      this.hidePanel(p);
      this.radialHoverIdx = -1;
      this.radialHubHover = false;
      this.wasm.setLocalLaser?.(0, 0, 0, 0, 0, 0, 0);
      return;
    }
    let chosen = menuId;
    if (!chosen) {
      const hv = this.wasm.hoverJson?.();
      if (hv && hv.label) {
        this.radialContextLabel = String(hv.label);
        this.radialMenus.context.title = this.radialContextLabel.slice(0, 12).toUpperCase();
        chosen = "context";
      } else {
        this.radialContextLabel = "";
        chosen = "root";
      }
    }
    this.radialMenuId = this.radialMenus[chosen] ? chosen : "root";
    this.radialHoverIdx = -1;
    this.radialHubHover = false;
    const pose = this.spawnFacingPose(1.12, 0.04, 0.04);
    this.setPanelTransform(p, true, pose.pos, pose.right, pose.up, 0.88, 0.88);
    this.wasm.playUiTone(540, 0.05);
    this.redrawRadial();
  }

  redrawRadial() {
    const p = this.panels[1];
    if (!p.active) return;
    const ctx = p.ctx;
    const w = p.canvas.width;
    const h = p.canvas.height;
    const cx = w * 0.5;
    const cy = h * 0.5;
    ctx.clearRect(0, 0, w, h);

    const menu = this.radialMenus[this.radialMenuId] || this.radialMenus.root;
    const items = menu.items;
    const n = items.length;
    const rInner = 118;
    const rOuter = 304;
    const gap = 0.055;
    const step = (Math.PI * 2) / n;

    // Subtle outer holographic aura ring
    ctx.save();
    ctx.beginPath();
    ctx.arc(cx, cy, rOuter + 14, 0, Math.PI * 2);
    ctx.strokeStyle = "rgba(56, 189, 248, 0.22)";
    ctx.lineWidth = 4;
    ctx.stroke();
    ctx.restore();

    for (let i = 0; i < n; i++) {
      const it = items[i];
      const aMid = -Math.PI * 0.5 + i * step;
      const a0 = aMid - step * 0.5 + gap;
      const a1 = aMid + step * 0.5 - gap;
      const isHov = i === this.radialHoverIdx;
      const pop = isHov ? 14 : 0;
      const ri = rInner + (isHov ? 4 : 0);
      const ro = rOuter + pop;

      ctx.save();
      ctx.beginPath();
      ctx.arc(cx, cy, ro, a0, a1, false);
      ctx.arc(cx, cy, ri, a1, a0, true);
      ctx.closePath();
      ctx.fillStyle = isHov ? "rgba(18, 34, 58, 0.95)" : "rgba(10, 17, 30, 0.86)";
      ctx.fill();
      ctx.lineWidth = isHov ? 4.5 : 2.5;
      ctx.strokeStyle = isHov ? it.color : "rgba(148, 163, 184, 0.35)";
      ctx.stroke();

      // Colored accent arc along outer rim
      ctx.beginPath();
      ctx.arc(cx, cy, ro - 6, a0 + 0.04, a1 - 0.04, false);
      ctx.strokeStyle = it.color;
      ctx.lineWidth = isHov ? 7 : 4;
      ctx.globalAlpha = isHov ? 1.0 : 0.65;
      ctx.stroke();
      ctx.globalAlpha = 1.0;

      // Petal label
      const rm = (ri + ro) * 0.5;
      const lx = cx + Math.cos(aMid) * rm;
      const ly = cy + Math.sin(aMid) * rm;
      drawClipText(ctx, it.label, lx, ly - 9, 130, isHov ? "700 22px system-ui,sans-serif" : "600 20px system-ui,sans-serif", isHov ? "#ffffff" : "#e2e8f0", "center");
      drawClipText(ctx, it.sub || "", lx, ly + 16, 110, "600 14px ui-monospace,monospace", it.color, "center");
      ctx.restore();
    }

    // Central Hub
    ctx.save();
    ctx.beginPath();
    ctx.arc(cx, cy, rInner - 14, 0, Math.PI * 2);
    ctx.fillStyle = this.radialHubHover ? "rgba(30, 48, 74, 0.96)" : "rgba(8, 14, 26, 0.94)";
    ctx.fill();
    ctx.lineWidth = this.radialHubHover ? 4 : 3;
    ctx.strokeStyle = this.radialHubHover ? "#38bdf8" : "rgba(125, 211, 252, 0.5)";
    ctx.stroke();

    const activeItem = this.radialHoverIdx >= 0 ? items[this.radialHoverIdx] : null;
    if (this.radialHubHover) {
      const backLabel = this.radialMenuId === "root" ? "CLOSE" : "← BACK";
      drawClipText(ctx, backLabel, cx, cy - 6, 170, "800 24px system-ui,sans-serif", "#7dd3fc", "center");
      drawClipText(ctx, "Esc / Click", cx, cy + 20, 160, "600 14px ui-monospace,monospace", "#94a3b8", "center");
    } else if (activeItem) {
      drawClipText(ctx, activeItem.label, cx, cy - 10, 180, "800 24px system-ui,sans-serif", "#ffffff", "center");
      drawClipText(ctx, activeItem.sub || "", cx, cy + 18, 160, "700 15px ui-monospace,monospace", activeItem.color, "center");
    } else {
      drawClipText(ctx, menu.title, cx, cy - 12, 175, "800 24px system-ui,sans-serif", "#7dd3fc", "center");
      drawClipText(ctx, this.radialMenuId === "root" ? menu.sub : "Click center: Back", cx, cy + 16, 175, "600 14px system-ui,sans-serif", "#94a3b8", "center");
    }
    ctx.restore();

    // Laser cursor dot
    if (p.cursorUV) {
      const mx = p.cursorUV[0] * w;
      const my = p.cursorUV[1] * h;
      ctx.beginPath();
      ctx.arc(mx, my, 8, 0, Math.PI * 2);
      ctx.fillStyle = "rgba(56, 189, 248, 0.92)";
      ctx.fill();
      ctx.lineWidth = 2;
      ctx.strokeStyle = "#ffffff";
      ctx.stroke();
    }

    p.dirty = true;
  }

  handleRadialPointer(hit, clicked) {
    const p = this.panels[1];
    const w = p.canvas.width;
    const h = p.canvas.height;
    const dx = hit.px - w * 0.5;
    const dy = hit.py - h * 0.5;
    const dist = Math.hypot(dx, dy);
    const menu = this.radialMenus[this.radialMenuId] || this.radialMenus.root;
    const n = menu.items.length;

    let newHover = -1;
    let newHub = false;
    if (dist <= 108) {
      newHub = true;
    } else if (dist >= 112 && dist <= 325) {
      let ang = Math.atan2(dy, dx) + Math.PI * 0.5;
      if (ang < 0) ang += Math.PI * 2;
      const step = (Math.PI * 2) / n;
      newHover = Math.floor(((ang + step * 0.5) % (Math.PI * 2)) / step) % n;
    }

    if (newHover !== this.radialHoverIdx || newHub !== this.radialHubHover) {
      this.radialHoverIdx = newHover;
      this.radialHubHover = newHub;
      if (newHover >= 0) this.wasm.playUiTone(460 + newHover * 45, 0.03);
      else if (newHub) this.wasm.playUiTone(380, 0.03);
    }
    this.redrawRadial();

    if (clicked) {
      if (newHub) {
        this.wasm.playUiTone(340, 0.05);
        if (this.radialMenuId === "root") this.setRadialOpen(false);
        else {
          this.radialMenuId = "root";
          this.radialHoverIdx = -1;
          this.redrawRadial();
        }
        return true;
      }
      if (newHover >= 0) {
        const it = menu.items[newHover];
        this.wasm.playUiTone(720, 0.06);
        if (it.submenu) {
          this.radialMenuId = it.submenu;
          this.radialHoverIdx = -1;
          this.redrawRadial();
        } else if (it.action) {
          it.action();
        }
        return true;
      }
    }
    return dist <= 330;
  }

  // =========================================================================
  // 2. 3D WORLDSPACE CURVED DASH (Panel 0)
  // =========================================================================
  setDashOpen(open, tabName) {
    this.dashOpen = !!open;
    const p = this.panels[0];
    if (!this.dashOpen) {
      this.hidePanel(p);
      if (this.focusedInput && this.focusedInput.panelIdx === 0) this.setFocus(null);
      return;
    }
    if (tabName) this.dashTab = tabName;
    if (this.radialOpen) this.setRadialOpen(false);
    if (this.graphOpen) this.setGraphOpen(false);
    if (this.chatOpen) this.setChatOpen(false);
    const pose = this.spawnFacingPose(1.52, 0.08, 0.06);
    this.setPanelTransform(p, true, pose.pos, pose.right, pose.up, 1.88, 1.12);
    this.wasm.playUiTone(520, 0.05);
    this.redrawDash();
  }

  addBtn(panel, x, y, w, h, label, opts = {}) {
    const ctx = panel.ctx;
    const id = opts.id || `${label}_${x}_${y}`;
    const isHov = panel.hoverRegion && panel.hoverRegion.id === id;
    const active = !!opts.active;
    const accent = !!opts.accent;
    const danger = !!opts.danger;
    roundRectPath(ctx, x, y, w, h, opts.radius || 10);
    if (accent) {
      ctx.fillStyle = isHov ? "rgba(56, 189, 248, 0.42)" : "rgba(56, 189, 248, 0.24)";
      ctx.strokeStyle = isHov ? "#7dd3fc" : "rgba(56, 189, 248, 0.65)";
    } else if (danger) {
      ctx.fillStyle = isHov ? "rgba(239, 68, 68, 0.36)" : "rgba(239, 68, 68, 0.18)";
      ctx.strokeStyle = isHov ? "#fca5a5" : "rgba(248, 113, 113, 0.5)";
    } else if (active) {
      ctx.fillStyle = isHov ? "rgba(52, 211, 153, 0.34)" : "rgba(52, 211, 153, 0.22)";
      ctx.strokeStyle = "#34d399";
    } else {
      ctx.fillStyle = isHov ? "rgba(51, 65, 85, 0.82)" : "rgba(15, 23, 42, 0.72)";
      ctx.strokeStyle = isHov ? "rgba(148, 163, 184, 0.7)" : "rgba(148, 163, 184, 0.26)";
    }
    ctx.fill();
    ctx.lineWidth = isHov ? 2.2 : 1.5;
    ctx.stroke();
    drawClipText(
      ctx,
      label,
      x + w * 0.5,
      y + h * 0.5,
      w - 14,
      opts.font || "600 15px system-ui,sans-serif",
      opts.color || (accent || active ? "#f8fafc" : "#e2e8f0"),
      "center"
    );
    panel.hitRegions.push({ id, x, y, w, h, onClick: opts.onClick, onDragStart: opts.onDragStart });
  }

  redrawDash() {
    const p = this.panels[0];
    if (!p.active) return;
    const ctx = p.ctx;
    const w = p.canvas.width;
    const h = p.canvas.height;
    p.hitRegions = [];
    drawGlassPanelBg(ctx, w, h, "rgba(56, 189, 248, 0.55)");

    // Top draggable header bar
    roundRectPath(ctx, 14, 14, w - 28, 62, 14);
    ctx.fillStyle = "rgba(15, 23, 42, 0.85)";
    ctx.fill();
    ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
    ctx.lineWidth = 1.5;
    ctx.stroke();
    // Drag grip on left title
    drawClipText(ctx, "⬡ NEXUS 3D DASH", 32, 45, 220, "800 20px system-ui,sans-serif", "#7dd3fc");
    p.hitRegions.push({
      id: "dash_drag",
      x: 16,
      y: 14,
      w: 225,
      h: 62,
      onDragStart: (hit) => this.beginPanelDrag(p, hit, null),
    });

    const tabs = [
      { id: "worlds", label: "Worlds" },
      { id: "inventory", label: "Inventory" },
      { id: "inspector", label: "Inspector" },
      { id: "avatar", label: "Avatar" },
      { id: "people", label: "People" },
      { id: "settings", label: "Settings" },
    ];
    let tx = 246;
    for (const tb of tabs) {
      this.addBtn(p, tx, 23, 106, 44, tb.label, {
        id: `tab_${tb.id}`,
        accent: this.dashTab === tb.id,
        onClick: () => { this.dashTab = tb.id; this.redrawDash(); },
      });
      tx += 112;
    }

    // Quick Script Graph & Close buttons (well clear of the 6 tabs)
    this.addBtn(p, w - 224, 23, 150, 44, "Script Graph", {
      id: "dash_open_sg",
      active: true,
      onClick: () => { this.setDashOpen(false); this.setGraphOpen(true); },
    });
    this.addBtn(p, w - 64, 23, 44, 44, "✕", {
      id: "dash_close",
      danger: true,
      onClick: () => this.setDashOpen(false),
    });

    const hud = this.wasm.hudJson() || {};
    const db = this.wasm.dbStats() || {};
    const cb = this.callbacks;

    // Body container (y: 90 .. h - 68)
    const bx = 22;
    const by = 92;
    const bw = w - 44;

    if (this.dashTab === "worlds") {
      // Create World Card
      roundRectPath(ctx, bx, by, bw, 146, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.62)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.22)";
      ctx.stroke();
      drawClipText(ctx, "CREATE WORLDSPACE INSTANCE", bx + 18, by + 24, 340, "700 13px ui-monospace,monospace", "#94a3b8");
      drawClipText(ctx, `Active Room: ?room=${hud.room || "lobby"}`, bx + bw - 18, by + 24, 340, "700 14px ui-monospace,monospace", "#fcd34d", "right");

      // Title input box
      const isTitleFoc = this.focusedInput && this.focusedInput.kind === "worldTitle";
      roundRectPath(ctx, bx + 18, by + 46, 420, 44, 10);
      ctx.fillStyle = "rgba(6, 10, 18, 0.85)";
      ctx.fill();
      ctx.strokeStyle = isTitleFoc ? "#38bdf8" : "rgba(148, 163, 184, 0.35)";
      ctx.lineWidth = isTitleFoc ? 2.5 : 1.5;
      ctx.stroke();
      const caret = isTitleFoc && (Math.floor(performance.now() / 500) % 2 === 0) ? "▎" : "";
      drawClipText(ctx, this.dashWorldTitle + caret, bx + 30, by + 68, 396, "600 16px ui-monospace,monospace", "#f8fafc");
      p.hitRegions.push({
        id: "world_title_input",
        x: bx + 18, y: by + 46, w: 420, h: 44,
        onClick: () => { this.setFocus({ kind: "worldTitle", panelIdx: 0 }); this.redrawDash(); },
      });

      const tmplNames = ["Meadow Sanctuary", "Sky Archipelago", "Neon Studio", "Zen Courtyard", "Sandbox Grid"];
      const visNames = ["Public", "Unlisted", "Private"];
      this.addBtn(p, bx + 450, by + 46, 210, 44, `Template: ${tmplNames[this.dashWorldTemplate]}`, {
        id: "w_tmpl",
        onClick: () => { this.dashWorldTemplate = (this.dashWorldTemplate + 1) % tmplNames.length; this.redrawDash(); },
      });
      this.addBtn(p, bx + 670, by + 46, 150, 44, `Vis: ${visNames[this.dashWorldVis]}`, {
        id: "w_vis",
        onClick: () => { this.dashWorldVis = (this.dashWorldVis + 1) % visNames.length; this.redrawDash(); },
      });
      this.addBtn(p, bx + 830, by + 46, bw - 848, 44, "+ Create World", {
        id: "w_create",
        accent: true,
        onClick: () => { cb.createWorld?.(this.dashWorldTitle, this.dashWorldTemplate, this.dashWorldVis); this.redrawDash(); },
      });

      // Atmosphere + Invite row
      drawClipText(ctx, "Atmosphere:", bx + 18, by + 116, 120, "600 14px system-ui,sans-serif", "#cbd5e1");
      const tods = ["Golden Hour", "Daylight", "Twilight"];
      for (let i = 0; i < 3; i++) {
        this.addBtn(p, bx + 124 + i * 144, by + 98, 134, 36, tods[i], {
          id: `tod_${i}`,
          active: Number(hud.todId) === i,
          onClick: () => { this.wasm.setTimeOfDay(i); this.redrawDash(); },
        });
      }
      this.addBtn(p, bx + bw - 230, by + 98, 212, 36, "Copy Invite Link", {
        id: "w_copy_inv",
        accent: true,
        onClick: () => cb.copyInvite?.(),
      });

      // Public Worlds & Saved Worlds columns
      const cy = by + 162;
      const ch = h - cy - 76;
      const colW = (bw - 18) * 0.5;
      // Left: Public Worlds
      roundRectPath(ctx, bx, cy, colW, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, "MOUNTED MULTI-WORLD ARCHIPELAGO (NEXUSDB)", bx + 18, cy + 26, colW - 36, "700 13px ui-monospace,monospace", "#7dd3fc");
      const mWorlds = this.wasm.mountedWorldsJson?.() || { activeWorld: hud.room || "lobby", islands: [] };
      const islands = (mWorlds.islands || []).slice(0, 5);
      if (islands.length === 0) {
        drawClipText(ctx, "Walk or fly across the archipelago — create a world above!", bx + 18, cy + 74, colW - 36, "500 14px system-ui,sans-serif", "#94a3b8");
      } else {
        islands.forEach((wl, idx) => {
          const ry = cy + 48 + idx * 54;
          roundRectPath(ctx, bx + 14, ry, colW - 28, 46, 10);
          ctx.fillStyle = mWorlds.activeWorld === wl.id ? "rgba(16, 185, 129, 0.25)" : "rgba(30, 41, 59, 0.52)";
          ctx.fill();
          drawClipText(ctx, wl.title || wl.id, bx + 26, ry + 16, colW - 140, "600 15px system-ui,sans-serif", "#f1f5f9");
          drawClipText(ctx, `LOD ${wl.lod} • ${wl.rows} DB rows • [${wl.merkle}]`, bx + 26, ry + 34, colW - 140, "500 12px ui-monospace,monospace", "#6ee7b7");
          this.addBtn(p, bx + colW - 102, ry + 6, 78, 34, "Fly To", {
            id: `fly_w_${idx}`,
            accent: true,
            onClick: () => {
              const sx = Number.isFinite(Number(wl.spawnX)) ? Number(wl.spawnX) : Number(wl.x || 0);
              const sz = Number.isFinite(Number(wl.spawnZ)) ? Number(wl.spawnZ) : Number(wl.z || 0) + 9.5;
              const syaw = Number.isFinite(Number(wl.spawnYaw)) ? Number(wl.spawnYaw) : 0;
              this.wasm.teleport(sx, -999.0, sz, syaw, -0.08, syaw);
              this.setDashOpen(false);
            },
          });
        });
      }

      // Right: Saved Worlds & NexusDb
      const rx = bx + colW + 18;
      roundRectPath(ctx, rx, cy, colW, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, "NEXUSDB & PERSISTENT WORLD STATE", rx + 18, cy + 26, 360, "700 13px ui-monospace,monospace", "#6ee7b7");
      const relayLabel = hud.relayConnected
        ? "Connected (n0 Public Iroh)"
        : this.isOffline
          ? "Offline / Local P2P"
          : "Connecting…";
      const stats = [
        ["Tables / Rows", `${db.tables || 0} tables • ${db.rows || 0} rows`],
        ["MoveTree Nodes", `${db.move_nodes || 0} hierarchy slots`],
        ["BLAKE3 Merkle", String(db.merkle || "00000000").slice(0, 16)],
        ["WorldAuthDag", `${db.auth_events || 0} signed • ${db.auth_rejected || 0} blocked`],
        ["Relay Status", relayLabel],
      ];
      stats.forEach(([k, val], idx) => {
        const ry = cy + 56 + idx * 44;
        drawClipText(ctx, k, rx + 18, ry, 180, "600 14px system-ui,sans-serif", "#94a3b8");
        drawClipText(ctx, val, rx + colW - 18, ry, colW - 210, "700 14px ui-monospace,monospace", "#6ee7b7", "right");
      });
    } else if (this.dashTab === "inventory") {
      // Tools
      drawClipText(ctx, "ACTIVE TOOLS (1–6)", bx, by + 16, 300, "700 13px ui-monospace,monospace", "#7dd3fc");
      const tNames = ["1 · Grab", "2 · Inspect", "3 · Toolgun", "4 · Glue", "5 · 3D Draw (B)", "6 · Wire"];
      for (let i = 0; i < 6; i++) {
        this.addBtn(p, bx + i * 178, by + 34, 168, 48, tNames[i], {
          id: `inv_tool_${i}`,
          active: Number(hud.toolId) === i,
          onClick: () => { cb.selectTool?.(i); this.redrawDash(); },
        });
      }
      // Spawn Gadgets
      drawClipText(ctx, "SPAWN INTERACTIVE GADGETS IN 3D", bx, by + 110, 420, "700 13px ui-monospace,monospace", "#fcd34d");
      const gNames = ["Button", "Slider", "Door", "JumpPad", "NeonSign", "SynthPad"];
      for (let i = 0; i < 6; i++) {
        this.addBtn(p, bx + i * 178, by + 130, 168, 52, `+ ${gNames[i]}`, {
          id: `inv_gad_${i}`,
          accent: true,
          onClick: () => { cb.spawnGadget?.(i); this.redrawDash(); },
        });
      }
      // Physics Prop + Ribbon Brush Colors
      drawClipText(ctx, "3D RIBBON BRUSH PALETTE & PROPS", bx, by + 214, 420, "700 13px ui-monospace,monospace", "#f9a8d4");
      BRUSH_COLORS.forEach((c, idx) => {
        this.addBtn(p, bx + idx * 124, by + 234, 114, 46, c.name, {
          id: `inv_col_${idx}`,
          color: c.hex,
          onClick: () => { cb.setBrushColor?.(c.rgb); this.redrawDash(); },
        });
      });
      this.addBtn(p, bx + 760, by + 234, bw - 760, 46, "+ Spawn Physics Prop (P)", {
        id: "inv_phys_prop",
        accent: true,
        onClick: () => { cb.spawnProp?.(); this.redrawDash(); },
      });

      // Import Assets card
      roundRectPath(ctx, bx, by + 306, bw, 110, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.6)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.25)";
      ctx.stroke();
      drawClipText(ctx, "IMPORT .VRM AVATAR, .GLB 3D PROP, OR .PNG POSTER", bx + 20, by + 334, 620, "700 14px ui-monospace,monospace", "#e2e8f0");
      drawClipText(ctx, "Drag & drop files straight into the 3D world window, or click Import:", bx + 20, by + 362, 620, "500 14px system-ui,sans-serif", "#94a3b8");
      this.addBtn(p, bx + bw - 240, by + 332, 218, 54, "Import Local Asset…", {
        id: "inv_import",
        accent: true,
        onClick: () => cb.triggerAssetUpload?.(),
      });
    } else if (this.dashTab === "inspector") {
      const insp = this.wasm.inspectorJson() || { slots: [], selectedId: 0, name: "Slot", fuel: 0, error: "" };
      const bcomp = this.wasm.builderComponentsJson() || { components: [], role: "Builder" };
      const slots = insp.slots || [];
      const curIdx = Math.max(0, slots.findIndex((s) => s.id === insp.selectedId));

      // Slot Selector Bar
      this.addBtn(p, bx, by, 54, 46, "◀", {
        id: "insp_prev",
        onClick: () => {
          if (slots.length > 0) {
            const ni = (curIdx - 1 + slots.length) % slots.length;
            this.wasm.selectSlot(slots[ni].id);
            this.redrawDash();
          }
        },
      });
      roundRectPath(ctx, bx + 64, by, 420, 46, 10);
      ctx.fillStyle = "rgba(6, 10, 18, 0.85)";
      ctx.fill();
      ctx.strokeStyle = "rgba(56, 189, 248, 0.45)";
      ctx.stroke();
      drawClipText(ctx, `${insp.name || "Slot"}  (#${insp.selectedId})  •  Fuel ${insp.fuel || 0}`, bx + 78, by + 23, 392, "700 15px ui-monospace,monospace", "#7dd3fc");
      this.addBtn(p, bx + 494, by, 54, 46, "▶", {
        id: "insp_next",
        onClick: () => {
          if (slots.length > 0) {
            const ni = (curIdx + 1) % slots.length;
            this.wasm.selectSlot(slots[ni].id);
            this.redrawDash();
          }
        },
      });
      this.addBtn(p, bx + 564, by, 104, 46, "Undo", { id: "insp_undo", onClick: () => { cb.undo?.(); this.redrawDash(); } });
      this.addBtn(p, bx + 676, by, 104, 46, "Redo", { id: "insp_redo", onClick: () => { cb.redo?.(); this.redrawDash(); } });
      this.addBtn(p, bx + 788, by, 134, 46, "Duplicate", { id: "insp_dup", onClick: () => { cb.duplicateSlot?.(); this.redrawDash(); } });
      this.addBtn(p, bx + 930, by, bw - 930, 46, "Delete", { id: "insp_del", danger: true, onClick: () => { cb.deleteSlot?.(); this.redrawDash(); } });

      // Gizmo + Script Graph CTA row
      const gLabels = ["Gizmo Off", "Move (G)", "Rotate (R)", "Scale (X)"];
      for (let i = 0; i < 4; i++) {
        this.addBtn(p, bx + i * 144, by + 62, 134, 42, gLabels[i], {
          id: `insp_giz_${i}`,
          onClick: () => { cb.setGizmo?.(i - 1); this.redrawDash(); },
        });
      }
      this.addBtn(p, bx + 594, by + 62, bw - 594, 42, "⬡ Open 3D Spatial Script Graph (K)", {
        id: "insp_open_sg_big",
        accent: true,
        onClick: () => { this.setDashOpen(false); this.setGraphOpen(true); },
      });

      // Left: Components list
      const cy = by + 120;
      const ch = h - cy - 76;
      const colW = (bw - 18) * 0.48;
      roundRectPath(ctx, bx, cy, colW, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, `COMPONENTS (${bcomp.role || "Builder"})`, bx + 16, cy + 24, 300, "700 13px ui-monospace,monospace", "#7dd3fc");
      const comps = (bcomp.components || []).slice(0, 6);
      if (comps.length === 0) {
        drawClipText(ctx, "No extra components on selected slot.", bx + 16, cy + 68, colW - 32, "500 14px system-ui,sans-serif", "#94a3b8");
      } else {
        comps.forEach((c, idx) => {
          const ry = cy + 48 + idx * 46;
          drawClipText(ctx, `${c.kind || "Component"}`, bx + 18, ry + 12, colW - 110, "700 14px ui-monospace,monospace", "#f1f5f9");
          drawClipText(ctx, c.summary || "", bx + 18, ry + 30, colW - 110, "500 12px ui-monospace,monospace", "#94a3b8");
          this.addBtn(p, bx + colW - 76, ry + 4, 62, 32, "Rem", {
            id: `rem_c_${idx}`,
            danger: true,
            font: "600 12px system-ui,sans-serif",
            onClick: () => { this.wasm.builderRemoveComponent(idx); this.redrawDash(); },
          });
        });
      }

      // Right: Live @gpu Shaders & Script Presets
      const rx = bx + colW + 18;
      const rw = bw - colW - 18;
      roundRectPath(ctx, rx, cy, rw, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, "LIVE @GPU SHADER PRESETS", rx + 16, cy + 24, 320, "700 13px ui-monospace,monospace", "#c4b5fd");
      SHADER_PRESETS.forEach((sp, idx) => {
        const col = idx % 2;
        const row = Math.floor(idx / 2);
        this.addBtn(p, rx + 16 + col * ((rw - 44) * 0.5 + 12), cy + 44 + row * 48, (rw - 44) * 0.5, 40, sp, {
          id: `sh_p_${sp}`,
          onClick: () => { cb.applyShaderPreset?.(sp); this.redrawDash(); },
        });
      });
      drawClipText(ctx, "QUICK SCRIPT PRESETS", rx + 16, cy + 206, 320, "700 13px ui-monospace,monospace", "#6ee7b7");
      ["MusicalSynthPad", "AutoElevator", "InteractiveLamp", "RainbowBeacon"].forEach((sp, idx) => {
        const col = idx % 2;
        const row = Math.floor(idx / 2);
        this.addBtn(p, rx + 16 + col * ((rw - 44) * 0.5 + 12), cy + 224 + row * 48, (rw - 44) * 0.5, 40, sp, {
          id: `sc_p_${sp}`,
          active: idx === 0,
          onClick: () => {
            this.wasm.applyScriptExample(sp) || this.wasm.applyScriptPreset(sp);
            this.setDashOpen(false);
            this.setGraphOpen(true);
          },
        });
      });
    } else if (this.dashTab === "avatar") {
      drawClipText(ctx, "CC0 VRM AVATAR WARDROBE", bx, by + 16, 400, "700 13px ui-monospace,monospace", "#f9a8d4");
      const cardW = (bw - 20) * 0.5;
      AVATAR_PRESETS.forEach((av, idx) => {
        const col = idx % 2;
        const row = Math.floor(idx / 2);
        const ax = bx + col * (cardW + 20);
        const ay = by + 38 + row * 94;
        const isCur = this.activeAvatarKey === av.key;
        this.addBtn(p, ax, ay, cardW, 80, `${av.name}  —  ${av.sub}`, {
          id: `av_p_${av.id}`,
          accent: isCur,
          font: "700 18px system-ui,sans-serif",
          onClick: () => {
            this.activeAvatarKey = av.key;
            cb.selectAvatar?.(av.id);
            this.redrawDash();
          },
        });
      });

      drawClipText(ctx, "EMOTES & CAMERA", bx, by + 248, 400, "700 13px ui-monospace,monospace", "#7dd3fc");
      const ems = [
        ["Wave (7)", () => this.wasm.setEmote(1)],
        ["Dance (8)", () => this.wasm.setEmote(2)],
        ["Sit (9)", () => this.wasm.setEmote(3)],
        ["Stop (0)", () => this.wasm.setEmote(0)],
        [hud.firstPerson ? "Camera: 1P" : "Camera: 3P", () => cb.toggleCamera?.()],
        [hud.mirror ? "Mirror: ON" : "Mirror: OFF", () => cb.toggleMirror?.()],
      ];
      ems.forEach(([lbl, fn], idx) => {
        this.addBtn(p, bx + idx * 178, by + 270, 168, 52, lbl, {
          id: `av_em_${idx}`,
          active: idx === 5 && !!hud.mirror,
          onClick: () => { fn(); this.redrawDash(); },
        });
      });
    } else if (this.dashTab === "people") {
      const ppl = this.wasm.peopleJson?.() || { peers: [], role: "Builder" };
      const chatMsgs = this.wasm.chatJson?.() || [];
      const colW = (bw - 18) * 0.4;
      const ch = h - by - 76;
      // Left: Online Peers
      roundRectPath(ctx, bx, by, colW, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, `ONLINE IN ROOM (${hud.peers || 1})`, bx + 16, by + 26, 300, "700 13px ui-monospace,monospace", "#7dd3fc");
      const peers = (ppl.peers || []).slice(0, 7);
      if (peers.length === 0) {
        drawClipText(ctx, `You (${ppl.role || "Builder"}) + Local Bot`, bx + 16, by + 68, colW - 32, "600 15px system-ui,sans-serif", "#e2e8f0");
      } else {
        peers.forEach((pr, idx) => {
          drawClipText(ctx, `● ${pr.name || pr.id || "Peer"}  [${pr.role || "Visitor"}]`, bx + 16, by + 64 + idx * 42, colW - 32, "600 15px system-ui,sans-serif", "#e2e8f0");
        });
      }

      // Right: Live Room Chat + 3D Input
      const rx = bx + colW + 18;
      const rw = bw - colW - 18;
      roundRectPath(ctx, rx, by, rw, ch, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, "ROOM CHAT (CLICK INPUT BELOW TO TYPE IN 3D)", rx + 16, by + 26, rw - 32, "700 13px ui-monospace,monospace", "#6ee7b7");
      const msgs = (Array.isArray(chatMsgs) ? chatMsgs : []).slice(-8);
      msgs.forEach((m, idx) => {
        drawClipText(ctx, `${m.sender || "Peer"}: ${m.text || ""}`, rx + 16, by + 60 + idx * 36, rw - 32, "500 15px system-ui,sans-serif", "#e2e8f0");
      });

      const iy = by + ch - 58;
      const isFoc = this.focusedInput && this.focusedInput.kind === "dashChat";
      roundRectPath(ctx, rx + 14, iy, rw - 134, 44, 10);
      ctx.fillStyle = "rgba(6, 10, 18, 0.88)";
      ctx.fill();
      ctx.strokeStyle = isFoc ? "#38bdf8" : "rgba(148, 163, 184, 0.35)";
      ctx.lineWidth = isFoc ? 2.5 : 1.5;
      ctx.stroke();
      const caret = isFoc && (Math.floor(performance.now() / 500) % 2 === 0) ? "▎" : "";
      drawClipText(ctx, (this.dashChatDraft || (isFoc ? "" : "Say something to the room…")) + caret, rx + 26, iy + 22, rw - 158, "500 15px system-ui,sans-serif", this.dashChatDraft ? "#f8fafc" : "#64748b");
      p.hitRegions.push({
        id: "dash_chat_in",
        x: rx + 14, y: iy, w: rw - 134, h: 44,
        onClick: () => { this.setFocus({ kind: "dashChat", panelIdx: 0 }); this.redrawDash(); },
      });
      this.addBtn(p, rx + rw - 110, iy, 96, 44, "Send", {
        id: "dash_chat_send",
        accent: true,
        onClick: () => {
          if (this.dashChatDraft.trim()) {
            this.wasm.chatSend(this.dashChatDraft.trim());
            this.dashChatDraft = "";
            this.redrawDash();
          }
        },
      });
    } else if (this.dashTab === "settings") {
      drawClipText(ctx, "GRAPHICS QUALITY", bx, by + 16, 300, "700 13px ui-monospace,monospace", "#7dd3fc");
      ["Low", "Medium", "High"].forEach((q, idx) => {
        this.addBtn(p, bx + idx * 170, by + 36, 158, 46, q, {
          id: `set_q_${idx}`,
          onClick: () => { this.wasm.setQuality(idx); this.redrawDash(); },
        });
      });
      this.addBtn(p, bx + 530, by + 36, 175, 46, "Toggle Mic", { id: "set_mic", onClick: () => cb.toggleMic?.() });
      this.addBtn(p, bx + 716, by + 36, 175, 46, "Share Screen", { id: "set_scr", onClick: () => cb.toggleScreenShare?.() });
      this.addBtn(p, bx + 902, by + 36, bw - 902, 46, "Reconnect Relay", { id: "set_rel", accent: true, onClick: () => cb.reconnectRelay?.() });

      // Controls + Live Telemetry card
      roundRectPath(ctx, bx, by + 106, bw, 280, 14);
      ctx.fillStyle = "rgba(15, 23, 42, 0.56)";
      ctx.fill();
      ctx.strokeStyle = "rgba(148, 163, 184, 0.2)";
      ctx.stroke();
      drawClipText(ctx, "WORLDSPACE FLATSCREEN & VR CONTROLS", bx + 20, by + 136, 520, "700 14px ui-monospace,monospace", "#fcd34d");
      const lines = [
        "Right-Click Tap / ~  →  3D Circular Radial Context Menu (Tools, Create, Gizmos, Emotes, World, Social)",
        "Tab                  →  Summon / Dismiss 3D Worldspace Curved Dash (drag top bar to reposition in 3D!)",
        "K                    →  3D Niri-Tiled Script-Graph Workspace + Live 3D Bézier Ribbon Wires",
        "Enter                →  3D Floating Worldspace Quick Chat",
        "WASD / Space / C / F →  Walk / Jump / Crouch / Sit  •  Right-Drag: Look  •  1-6: Tools  •  G/R/X: Gizmos",
      ];
      lines.forEach((ln, idx) => {
        drawClipText(ctx, ln, bx + 20, by + 174 + idx * 34, bw - 40, "500 15px ui-monospace,monospace", "#cbd5e1");
      });
      drawClipText(
        ctx,
        `LIVE: ${Math.round(hud.fps || 0)} FPS  •  Bodies ${hud.bodies || 0}  •  Scripts ${hud.scripts || 0}  •  Peers ${hud.peers || 1}  •  NexusDb ${db.tables || 0}t/${db.rows || 0}r [${String(db.merkle || "").slice(0, 10)}]`,
        bx + 20,
        by + 356,
        bw - 40,
        "700 14px ui-monospace,monospace",
        "#6ee7b7"
      );
    }

    // Footer status strip
    const footerRelay = hud.relayConnected
      ? "Relay Live"
      : this.isOffline
        ? "Offline / Local P2P"
        : "Relay Connecting";
    drawClipText(
      ctx,
      `?room=${hud.room || "lobby"}  •  ${Math.round(hud.fps || 0)} FPS  •  ${footerRelay}  •  Drag top-left title to move Dash in 3D`,
      26,
      h - 32,
      w - 52,
      "600 13px ui-monospace,monospace",
      "#94a3b8"
    );

    // 3D laser cursor dot
    if (p.cursorUV) {
      const mx = p.cursorUV[0] * w;
      const my = p.cursorUV[1] * h;
      ctx.beginPath();
      ctx.arc(mx, my, 7, 0, Math.PI * 2);
      ctx.fillStyle = "rgba(56, 189, 248, 0.95)";
      ctx.fill();
      ctx.strokeStyle = "#ffffff";
      ctx.lineWidth = 2;
      ctx.stroke();
    }
    p.dirty = true;
  }

  // =========================================================================
  // 3. 3D WORLDSPACE QUICK-CHAT PILL (Panel 2)
  // =========================================================================
  setChatOpen(open) {
    this.chatOpen = !!open;
    const p = this.panels[2];
    if (!this.chatOpen) {
      this.hidePanel(p);
      if (this.focusedInput && this.focusedInput.kind === "chat") this.setFocus(null);
      return;
    }
    if (this.radialOpen) this.setRadialOpen(false);
    const pose = this.spawnFacingPose(1.38, -0.26, 0.14);
    this.setPanelTransform(p, true, pose.pos, pose.right, pose.up, 1.18, 0.22);
    this.setFocus({ kind: "chat", panelIdx: 2 });
    this.wasm.playUiTone(620, 0.04);
    this.redrawChat();
  }

  redrawChat() {
    const p = this.panels[2];
    if (!p.active) return;
    const ctx = p.ctx;
    const w = p.canvas.width;
    const h = p.canvas.height;
    p.hitRegions = [];
    drawGlassPanelBg(ctx, w, h, "rgba(52, 211, 153, 0.65)");
    drawClipText(ctx, "3D ROOM CHAT", 24, 34, 220, "800 14px ui-monospace,monospace", "#6ee7b7");
    drawClipText(ctx, "Enter to send  •  Esc to close", w - 24, 34, 280, "600 13px ui-monospace,monospace", "#94a3b8", "right");

    roundRectPath(ctx, 20, 56, w - 140, 62, 12);
    ctx.fillStyle = "rgba(6, 10, 18, 0.9)";
    ctx.fill();
    ctx.strokeStyle = "#38bdf8";
    ctx.lineWidth = 2.5;
    ctx.stroke();
    const caret = Math.floor(performance.now() / 500) % 2 === 0 ? "▎" : "";
    const txt = this.chatDraft || "";
    drawClipText(ctx, (txt || "Say something in worldspace…") + (txt ? caret : ""), 34, 87, w - 168, "600 21px system-ui,sans-serif", txt ? "#ffffff" : "#64748b");
    this.addBtn(p, w - 110, 56, 90, 62, "Send", {
      id: "ws_chat_send",
      accent: true,
      font: "700 18px system-ui,sans-serif",
      onClick: () => {
        if (this.chatDraft.trim()) this.wasm.chatSend(this.chatDraft.trim());
        this.chatDraft = "";
        this.setChatOpen(false);
      },
    });
    p.dirty = true;
  }

  // =========================================================================
  // 4. 3D WORLDSPACE NIRI-TILED SCRIPT-GRAPH + 3D BÉZIER RIBBON WIRES!
  //    (Panel 3 = 3D Top Bar, Panels 4..15 = 3D Code & Anchor Tiles)
  // =========================================================================
  setGraphOpen(open) {
    this.graphOpen = !!open;
    if (!this.graphOpen) {
      this.hidePanel(this.panels[3]);
      for (let i = 4; i < 16; i++) this.hidePanel(this.panels[i]);
      this.wasm.wsWiresClear();
      this.wasm.wsWiresCommit();
      if (this.focusedInput && this.focusedInput.kind === "tile") this.setFocus(null);
      return;
    }
    if (this.radialOpen) this.setRadialOpen(false);
    if (this.dashOpen) this.setDashOpen(false);
    if (this.chatOpen) this.setChatOpen(false);

    const pose = this.spawnFacingPose(1.74, 0.08, 0.05);
    this.graphOrigin = { center: pose.pos, right: pose.right, up: pose.up, normal: pose.normal };
    this.graphRailOffset = 0;
    this.graphRailTarget = 0;
    this.wasm.playUiTone(587, 0.06);
    this.rebuildGraphFromWasm(true);
  }

  rebuildGraphFromWasm(resetFloat = false) {
    const data = this.wasm.scriptGraphJson();
    if (!data) return;
    this.graphData = data;
    const prevFloat = new Map();
    if (!resetFloat) {
      for (const t of this.graphTiles) {
        if (t.floating) prevFloat.set(t.id, { pos: t.pos, right: t.right, up: t.up });
      }
    }

    const rawTiles = (data.graph && data.graph.tiles) || [];
    this.graphWires = (data.graph && data.graph.wires) || [];
    this.graphTiles = [];

    // Slot 4 = Live 3D Object / NexusDb Anchor Tile (Column 0)
    const worldFloat = prevFloat.get("tile_world");
    this.graphTiles.push({
      panelIdx: 4,
      id: "tile_world",
      name: data.slotName || `Slot #${data.slotId}`,
      kind: "world",
      col: 0,
      source: "",
      cursor: 0,
      floating: !!worldFloat,
      pos: worldFloat ? worldFloat.pos : null,
      right: worldFloat ? worldFloat.right : null,
      up: worldFloat ? worldFloat.up : null,
      pulseUntil: 0,
    });

    // Slots 5..15 = Code Tiles (up to 11 code tiles in 3D!)
    let nextPanel = 5;
    for (const rt of rawTiles) {
      if (nextPanel >= 16) break;
      const pf = prevFloat.get(rt.id);
      this.graphTiles.push({
        panelIdx: nextPanel++,
        id: rt.id,
        name: rt.name,
        kind: rt.kind || "fn",
        col: Number(rt.column || 0),
        source: rt.source || "",
        cursor: (rt.source || "").length,
        floating: !!pf,
        pos: pf ? pf.pos : null,
        right: pf ? pf.right : null,
        up: pf ? pf.up : null,
        pulseUntil: 0,
      });
    }
    // Hide unused tile slots
    for (let i = nextPanel; i < 16; i++) this.hidePanel(this.panels[i]);

    if (this.focusedInput && this.focusedInput.kind === "tile") {
      const stillExists = this.graphTiles.some((t) => t.id === this.focusedInput.tileId);
      if (!stillExists) this.setFocus(null);
    }

    if (data.error) {
      this.graphStatus = data.error;
      this.graphStatusErr = true;
    } else {
      this.graphStatus = `${rawTiles.length} 3D tiles · ${this.graphWires.length} 3D wires · Fuel ${data.fuel || 0}`;
      this.graphStatusErr = false;
    }

    this.layoutGraph3D(true);
    this.redrawGraphTopBar();
    for (const t of this.graphTiles) this.redrawGraphTile(t);
  }

  layoutGraph3D(rebuildWires = true) {
    if (!this.graphOpen || !this.graphOrigin) return;
    const { center, right, up, normal } = this.graphOrigin;

    // Panel 3: Floating 3D Top Bar cleanly above the Niri rail (never overlapped by curved tiles!)
    const topPos = vAdd(vAdd(center, vScale(up, 0.96)), vScale(normal, 0.08));
    this.setPanelTransform(this.panels[3], true, topPos, right, up, 2.18, 0.22);

    // Group tiles into Niri columns, auto-splitting any column with >2 tiles into adjacent
    // side-by-side rail columns so tiles NEVER overlap the Top Bar or clip off the bottom!
    const rawCols = new Map();
    for (const t of this.graphTiles) {
      if (!rawCols.has(t.col)) rawCols.set(t.col, []);
      rawCols.get(t.col).push(t);
    }
    const sortedKeys = Array.from(rawCols.keys()).sort((a, b) => a - b);
    const visualCols = [];
    for (const k of sortedKeys) {
      const list = rawCols.get(k);
      for (let i = 0; i < list.length; i += 2) {
        const chunk = list.slice(i, i + 2);
        const vIdx = visualCols.length;
        for (const t of chunk) t.visualCol = vIdx;
        visualCols.push(chunk);
      }
    }

    const colStep = 0.96;
    const tileW = 0.84;
    const tileH = 0.62;
    const arcR = 2.65; // True cylinder radius > camera dist (1.74m) => ZERO overlap at any column count!
    const midCol = Math.max(0, visualCols.length - 1) * 0.5;

    visualCols.forEach((list, cIdx) => {
      const arcS = (cIdx - midCol) * colStep - this.graphRailOffset;
      const theta = Math.max(-1.25, Math.min(1.25, arcS / arcR));
      const cCos = Math.cos(theta);
      const cSin = Math.sin(theta);
      const colX = arcR * cSin;
      const curveZ = arcR * (1 - cCos);
      const tRight = vNorm(vAdd(vScale(right, cCos), vScale(normal, cSin)), right);
      const tNorm = vNorm(vSub(vScale(normal, cCos), vScale(right, cSin)), normal);
      const tUp = vNorm(vCross(tNorm, tRight), up);

      list.forEach((t, rIdx) => {
        const p = this.panels[t.panelIdx];
        if (t.floating && t.pos && t.right && t.up) {
          this.setPanelTransform(p, true, t.pos, t.right, t.up, tileW, tileH);
          return;
        }
        // Max 2 tiles vertically: top edge <= +0.65 (0.20m clear gap below Top Bar bottom +0.85)
        const yOff = list.length === 1 ? 0.0 : (rIdx === 0 ? 0.34 : -0.34);
        const pos = vAdd(
          vAdd(vAdd(center, vScale(right, colX)), vScale(up, yOff)),
          vScale(normal, curveZ)
        );
        t.pos = pos;
        t.right = tRight;
        t.up = tUp;
        this.setPanelTransform(p, true, pos, tRight, tUp, tileW, tileH);
      });
    });

    if (rebuildWires) this.rebuild3DWires();
  }

  rebuild3DWires() {
    if (!this.graphOpen) return;
    this.wasm.wsWiresClear();
    const byId = new Map();
    for (const t of this.graphTiles) byId.set(t.id, this.panels[t.panelIdx]);

    // 1. Live 3D Object Tether Ribbon: physically plugs `tile_world` into the 3D object's actual world pos!
    const worldPanel = byId.get("tile_world");
    const anc = this.graphData && this.graphData.anchor;
    if (worldPanel && worldPanel.active && anc) {
      const objPos = [(anc.wx || 0) / 100, (anc.wy || 0) / 100, (anc.wz || 0) / 100];
      const p0 = vSub(worldPanel.pos, vScale(worldPanel.up, worldPanel.height * 0.5));
      const c1 = vAdd(vSub(p0, vScale(worldPanel.up, 0.45)), vScale(worldPanel.normal, -0.25));
      const c2 = vAdd(objPos, [0, 0.55, 0]);
      this.wasm.wsWiresAdd(
        p0[0], p0[1], p0[2],
        c1[0], c1[1], c1[2],
        c2[0], c2[1], c2[2],
        objPos[0], objPos[1], objPos[2],
        0.20, 0.94, 0.66, 0.88, 0.010
      );
    }

    // 2. Semantic 3D Bézier Ribbon Wires weaving cleanly BEHIND the curved 3D Code Panels!
    const focusedTileId = this.focusedInput && this.focusedInput.kind === "tile" ? this.focusedInput.tileId : null;
    const hoveredTileObj = this.hoveredPanel && this.hoveredPanel.idx >= 4
      ? this.graphTiles.find((x) => x.panelIdx === this.hoveredPanel.idx)
      : null;
    const activeTileId = focusedTileId || (hoveredTileObj ? hoveredTileObj.id : null);
    const pairIdx = new Map();
    for (const w of this.graphWires) {
      const sp = byId.get(w.srcTile);
      const dp = byId.get(w.dstTile);
      if (!sp || !dp || !sp.active || !dp.active) continue;
      const pk = `${w.srcTile}->${w.dstTile}`;
      const idx = pairIdx.get(pk) || 0;
      pairIdx.set(pk, idx + 1);

      const relX = vDot(vSub(dp.pos, sp.pos), sp.right);
      const goRight = relX >= 0;
      const yPortSrc = sp.height * 0.24 - idx * 0.072;
      const yPortDst = dp.height * 0.26 - idx * 0.062;
      // Anchor slightly behind the panel edge (-0.015 along normal) so wires plug into the rear bus
      const p0 = vAdd(
        vAdd(
          vAdd(sp.pos, vScale(sp.right, (goRight ? 0.5 : -0.5) * sp.width)),
          vScale(sp.up, yPortSrc)
        ),
        vScale(sp.normal, -0.015)
      );
      const p1 = vAdd(
        vAdd(
          vAdd(dp.pos, vScale(dp.right, (goRight ? -0.5 : 0.5) * dp.width)),
          vScale(dp.up, yPortDst)
        ),
        vScale(dp.normal, -0.015)
      );
      const dist = Math.max(0.25, vLen(vSub(p1, p0)));
      const bow = Math.min(0.42, dist * 0.38);
      // Sweep cleanly BEHIND intermediate columns (-normal) so ribbons never obstruct code!
      const zLift = -0.14 - Math.min(0.42, dist * 0.14) - idx * 0.022;
      const c1 = vAdd(
        vAdd(p0, vScale(sp.right, goRight ? bow : -bow)),
        vScale(sp.normal, zLift)
      );
      const c2 = vAdd(
        vAdd(p1, vScale(dp.right, goRight ? -bow : bow)),
        vScale(dp.normal, zLift)
      );

      const isHi = this.graphHighlightWire &&
        this.graphHighlightWire.srcTile === w.srcTile &&
        this.graphHighlightWire.dstTile === w.dstTile &&
        this.graphHighlightWire.symbol === w.symbol;
      const isActive = activeTileId && (w.srcTile === activeTileId || w.dstTile === activeTileId);
      const hw = isHi ? 0.014 : isActive ? 0.0095 : 0.0052;
      const alpha = isHi ? 1.0 : isActive ? 0.92 : 0.52;
      const col = w.kind === "call"
        ? [0.22, 0.84, 1.0, alpha]
        : w.kind === "state"
          ? [1.0, 0.78, 0.24, alpha]
          : [0.20, 0.94, 0.66, alpha];

      this.wasm.wsWiresAdd(
        p0[0], p0[1], p0[2],
        c1[0], c1[1], c1[2],
        c2[0], c2[1], c2[2],
        p1[0], p1[1], p1[2],
        col[0], col[1], col[2], col[3], hw
      );
    }
    this.wasm.wsWiresCommit();
  }

  redrawGraphTopBar() {
    const p = this.panels[3];
    if (!p.active) return;
    const ctx = p.ctx;
    const w = p.canvas.width;
    const h = p.canvas.height;
    p.hitRegions = [];
    drawGlassPanelBg(ctx, w, h, "rgba(56, 189, 248, 0.62)");

    const insp = this.wasm.inspectorJson() || { slots: [], selectedId: 0 };
    const slots = insp.slots || [];
    const curIdx = Math.max(0, slots.findIndex((s) => s.id === (this.graphData?.slotId || insp.selectedId)));

    drawClipText(ctx, "⬡ 3D SCRIPT GRAPH", 24, 34, 210, "800 17px ui-monospace,monospace", "#7dd3fc");
    drawClipText(ctx, this.graphStatus, 236, 34, 620, "600 14px ui-monospace,monospace", this.graphStatusErr ? "#fca5a5" : "#6ee7b7");
    drawClipText(ctx, "Cyan=Call  •  Amber=State  •  Emerald=3D Object", w - 24, 34, 360, "600 12px ui-monospace,monospace", "#94a3b8", "right");

    // Bottom action row
    let x = 20;
    const y = 58;
    this.addBtn(p, x, y, 42, 42, "◀", {
      id: "sg_prev_slot",
      onClick: () => {
        if (slots.length > 0) {
          const ni = (curIdx - 1 + slots.length) % slots.length;
          this.wasm.selectSlot(slots[ni].id);
          this.rebuildGraphFromWasm(true);
        }
      },
    });
    x += 48;
    this.addBtn(p, x, y, 168, 42, this.graphData?.slotName || "Slot", {
      id: "sg_slot_lbl",
      onClick: () => {
        if (slots.length > 0) {
          const ni = (curIdx + 1) % slots.length;
          this.wasm.selectSlot(slots[ni].id);
          this.rebuildGraphFromWasm(true);
        }
      },
    });
    x += 174;
    this.addBtn(p, x, y, 42, 42, "▶", {
      id: "sg_next_slot",
      onClick: () => {
        if (slots.length > 0) {
          const ni = (curIdx + 1) % slots.length;
          this.wasm.selectSlot(slots[ni].id);
          this.rebuildGraphFromWasm(true);
        }
      },
    });
    x += 52;

    const pName = SCRIPT_PRESETS[this.graphPresetIdx % SCRIPT_PRESETS.length];
    this.addBtn(p, x, y, 212, 42, `Preset: ${pName}`, {
      id: "sg_preset_cycle",
      onClick: () => {
        this.applyGraphPreset(pName);
        this.graphPresetIdx = (this.graphPresetIdx + 1) % SCRIPT_PRESETS.length;
      },
    });
    x += 220;

    this.addBtn(p, x, y, 134, 42, "+ New fn Tile", {
      id: "sg_new_fn",
      onClick: () => this.addNewGraphFnTile(),
    });
    x += 142;

    this.addBtn(p, x, y, 108, 42, "Retile All", {
      id: "sg_retile",
      onClick: () => {
        for (const t of this.graphTiles) t.floating = false;
        this.graphRailTarget = 0;
        this.layoutGraph3D(true);
        for (const t of this.graphTiles) this.redrawGraphTile(t);
      },
    });
    x += 116;

    this.addBtn(p, x, y, 186, 42, "Hot-Reload (Ctrl+↵)", {
      id: "sg_reload",
      accent: true,
      onClick: () => this.reloadGraphFromTiles(),
    });
    x += 194;

    this.addBtn(p, w - 62, y, 42, 42, "✕", {
      id: "sg_close",
      danger: true,
      onClick: () => this.setGraphOpen(false),
    });

    if (p.cursorUV) {
      ctx.beginPath();
      ctx.arc(p.cursorUV[0] * w, p.cursorUV[1] * h, 7, 0, Math.PI * 2);
      ctx.fillStyle = "rgba(56, 189, 248, 0.95)";
      ctx.fill();
    }
    p.dirty = true;
  }

  applyGraphPreset(name) {
    if (!name) return false;
    const ok = this.wasm.applyScriptExample(name) || this.wasm.applyScriptPreset(name);
    if (ok) {
      this.wasm.playUiTone(660, 0.06);
      this.rebuildGraphFromWasm(true);
    }
    return ok;
  }

  addNewGraphFnTile() {
    if (this.graphTiles.length >= 12) return false;
    const used = new Set(this.graphTiles.map((t) => t.panelIdx));
    let freeIdx = -1;
    for (let i = 5; i < 16; i++) {
      if (!used.has(i)) { freeIdx = i; break; }
    }
    if (freeIdx < 0) return false;
    const fnName = `helper_${this.graphHelperSeq++}`;
    const src = `fn ${fnName}(t: f32) -> f32 {\n    return sin(t * 2.0) * 0.5 + 0.5;\n}`;
    const tile = {
      panelIdx: freeIdx,
      id: `tile_${fnName}`,
      name: fnName,
      kind: "fn",
      col: 2,
      source: src,
      cursor: src.length,
      floating: false,
      pos: null,
      right: null,
      up: null,
      pulseUntil: performance.now() + 900,
    };
    this.graphTiles.push(tile);
    this.graphStatus = `Added 3D tile ${fnName}() — press Ctrl+Enter to wire & hot-reload`;
    this.graphStatusErr = false;
    this.setFocus({ kind: "tile", tileId: tile.id, panelIdx: freeIdx });
    this.layoutGraph3D(true);
    this.redrawGraphTopBar();
    this.redrawGraphTile(tile);
    return true;
  }

  reloadGraphFromTiles() {
    const rank = (k) => (k === "state" ? 0 : k === "type" ? 1 : k === "entry" ? 2 : 3);
    const codeTiles = this.graphTiles.filter((t) => t.kind !== "world");
    codeTiles.sort((a, b) => rank(a.kind) - rank(b.kind) || a.col - b.col);
    const combined = codeTiles.map((t) => t.source.trimEnd()).filter(Boolean).join("\n\n") + "\n";
    const res = this.wasm.reloadScript(combined);
    if (res && res.ok) {
      this.wasm.playUiTone(784, 0.08);
      this.rebuildGraphFromWasm(false);
      this.graphStatus = `Hot-reloaded! (${res.preserved || 0} state vars preserved)`;
      this.graphStatusErr = false;
      this.redrawGraphTopBar();
      this.callbacks.saveWorldSnapshot?.();
      return true;
    } else {
      this.wasm.playUiTone(220, 0.12);
      this.graphStatus = (res && res.error) || "Compile error";
      this.graphStatusErr = true;
      this.redrawGraphTopBar();
      return false;
    }
  }

  focusGraphTile(tileId) {
    const tile = this.graphTiles.find((t) => t.id === tileId);
    if (!tile) return;
    tile.pulseUntil = performance.now() + 950;
    const maxVCol = this.graphTiles.reduce((m, t) => Math.max(m, t.visualCol || 0), 0);
    const midCol = maxVCol * 0.5;
    this.graphRailTarget = ((tile.visualCol || 0) - midCol) * 0.96;
    if (tile.kind !== "world") {
      this.setFocus({ kind: "tile", tileId: tile.id, panelIdx: tile.panelIdx });
    }
    this.wasm.playUiTone(698, 0.05);
    this.redrawGraphTile(tile);
  }

  redrawGraphTile(tile) {
    const p = this.panels[tile.panelIdx];
    if (!p || !p.active) return;
    const ctx = p.ctx;
    const w = p.canvas.width;
    const h = p.canvas.height;
    p.hitRegions = [];

    const isFocused = this.focusedInput && this.focusedInput.kind === "tile" && this.focusedInput.tileId === tile.id;
    const isPulsing = tile.pulseUntil > performance.now();
    const borderCol = isPulsing || isFocused
      ? "#38bdf8"
      : tile.kind === "world"
        ? "rgba(52, 211, 153, 0.72)"
        : tile.kind === "state"
          ? "rgba(251, 191, 36, 0.68)"
          : tile.kind === "entry"
            ? "rgba(56, 189, 248, 0.68)"
            : "rgba(167, 139, 250, 0.68)";
    drawGlassPanelBg(ctx, w, h, borderCol);

    // Header (draggable in 3D to Float / detach tile!)
    roundRectPath(ctx, 12, 12, w - 24, 52, 12);
    ctx.fillStyle = "rgba(255, 255, 255, 0.06)";
    ctx.fill();
    const badgeColor = tile.kind === "world" ? "#34d399" : tile.kind === "state" ? "#fbbf24" : tile.kind === "entry" ? "#38bdf8" : "#a78bfa";
    const badgeTxt = tile.kind === "world" ? "3D OBJ" : tile.kind === "state" ? "STATE" : tile.kind === "entry" ? "ENTRY" : "FN";
    roundRectPath(ctx, 22, 24, 80, 28, 7);
    ctx.fillStyle = "rgba(15, 23, 42, 0.88)";
    ctx.fill();
    ctx.strokeStyle = badgeColor;
    ctx.lineWidth = 1.6;
    ctx.stroke();
    drawClipText(ctx, badgeTxt, 62, 38, 74, "800 14px ui-monospace,monospace", badgeColor, "center");
    drawClipText(ctx, tile.name, 114, 38, w - (isFocused ? 330 : 230), "700 20px ui-monospace,monospace", "#f8fafc");
    if (isFocused) {
      roundRectPath(ctx, w - 206, 23, 92, 30, 8);
      ctx.fillStyle = "rgba(56, 189, 248, 0.25)";
      ctx.fill();
      ctx.strokeStyle = "#38bdf8";
      ctx.lineWidth = 1.8;
      ctx.stroke();
      drawClipText(ctx, "EDITING", w - 160, 38, 84, "800 13px ui-monospace,monospace", "#7dd3fc", "center");
    }

    // Drag header region to float in 3D space!
    p.hitRegions.push({
      id: `drag_${tile.id}`,
      x: 12, y: 12, w: w - 126, h: 52,
      onDragStart: (hit) => {
        tile.floating = true;
        this.beginPanelDrag(p, hit, tile);
        this.redrawGraphTile(tile);
      },
    });

    this.addBtn(p, w - 104, 20, 84, 36, tile.floating ? "Tile" : "Float", {
      id: `flt_${tile.id}`,
      active: tile.floating,
      font: "700 13px system-ui,sans-serif",
      onClick: () => {
        tile.floating = !tile.floating;
        if (tile.floating && p.pos) {
          tile.pos = vAdd(p.pos, vScale(p.normal, 0.22));
          tile.right = p.right;
          tile.up = p.up;
        }
        this.layoutGraph3D(true);
        this.redrawGraphTile(tile);
      },
    });

    if (tile.kind === "world") {
      const db = (this.graphData && this.graphData.db) || {};
      const anc = (this.graphData && this.graphData.anchor) || {};
      const rows = [
        ["Selected Slot", `#${this.graphData?.slotId || 0}`],
        ["World Pos", `(${((anc.wx || 0) / 100).toFixed(2)}, ${((anc.wy || 0) / 100).toFixed(2)}, ${((anc.wz || 0) / 100).toFixed(2)})`],
        ["NexusDb", `${db.tables || 0} tables • ${db.rows || 0} rows`],
        ["MoveTree", `${db.move_nodes || 0} hierarchy slots`],
        ["BLAKE3 Merkle", String(db.merkle || "00000000").slice(0, 14)],
        ["VM Fuel", `${this.graphData?.fuel || 0} ops / tick`],
      ];
      rows.forEach(([k, val], idx) => {
        const ry = 104 + idx * 54;
        ctx.fillStyle = "rgba(15, 23, 42, 0.5)";
        roundRectPath(ctx, 20, ry - 18, w - 40, 42, 9);
        ctx.fill();
        drawClipText(ctx, k, 34, ry + 3, 200, "600 16px ui-monospace,monospace", "#94a3b8");
        drawClipText(ctx, val, w - 34, ry + 3, 320, "700 16px ui-monospace,monospace", "#6ee7b7", "right");
      });
      drawClipText(ctx, "⚡ Live emerald 3D ribbon tethered to object in scene", 24, h - 32, w - 48, "600 14px system-ui,sans-serif", "#34d399");
    } else {
      // Code Editor area (y: 74 .. h - 68)
      const codeX = 16;
      const codeY = 74;
      const codeW = w - 32;
      const codeH = h - 144;
      roundRectPath(ctx, codeX, codeY, codeW, codeH, 10);
      ctx.fillStyle = "rgba(4, 8, 16, 0.88)";
      ctx.fill();
      ctx.strokeStyle = isFocused ? "#38bdf8" : "rgba(148, 163, 184, 0.18)";
      ctx.lineWidth = isFocused ? 2.2 : 1.2;
      ctx.stroke();

      const lines = tile.source.split("\n");
      const lh = 28;
      const maxVis = Math.floor((codeH - 18) / lh);
      // Compute caret line/col
      let caretLine = 0, caretCol = 0;
      if (isFocused) {
        const before = tile.source.slice(0, Math.max(0, Math.min(tile.cursor, tile.source.length)));
        const bl = before.split("\n");
        caretLine = bl.length - 1;
        caretCol = bl[bl.length - 1].length;
      }
      const startLine = Math.max(0, Math.min(lines.length - maxVis, caretLine - maxVis + 2));
      ctx.save();
      ctx.beginPath();
      ctx.rect(codeX + 6, codeY + 6, codeW - 12, codeH - 12);
      ctx.clip();
      ctx.font = "500 20px ui-monospace,SFMono-Regular,Menlo,monospace";
      ctx.textBaseline = "middle";
      const charW = ctx.measureText("M").width;
      const textStartX = codeX + 54;
      const visCols = Math.max(20, Math.floor((codeW - 68) / Math.max(8, charW)));
      const hScrollCols = isFocused && caretCol > visCols - 3 ? caretCol - visCols + 3 : 0;
      for (let i = 0; i < maxVis && startLine + i < lines.length; i++) {
        const li = startLine + i;
        const ly = codeY + 22 + i * lh;
        // Subtle active line highlight
        if (isFocused && li === caretLine) {
          ctx.fillStyle = "rgba(56, 189, 248, 0.12)";
          ctx.fillRect(codeX + 6, ly - lh * 0.5, codeW - 12, lh);
        }
        // Line number
        ctx.fillStyle = "rgba(100, 116, 139, 0.8)";
        ctx.fillText(String(li + 1).padStart(2, " "), codeX + 12, ly);
        const ln = lines[li];
        const visLn = hScrollCols > 0 ? ln.slice(hScrollCols) : ln;
        // Crisp syntax coloring
        const trimmed = ln.trimStart();
        ctx.fillStyle = trimmed.startsWith("//")
          ? "#64748b"
          : trimmed.startsWith("fn ") || trimmed.startsWith("pub fn ")
            ? "#7dd3fc"
            : trimmed.startsWith("let ")
              ? "#fcd34d"
              : "#f1f5f9";
        ctx.fillText(visLn, textStartX, ly);

        if (isFocused && li === caretLine && Math.floor(performance.now() / 500) % 2 === 0) {
          const cx = textStartX + (caretCol - hScrollCols) * charW;
          ctx.fillStyle = "#38bdf8";
          ctx.fillRect(cx, ly - 12, 3, 24);
        }
      }
      ctx.restore();

      p.hitRegions.push({
        id: `code_${tile.id}`,
        x: codeX, y: codeY, w: codeW, h: codeH,
        onClick: (hit) => {
          this.setFocus({ kind: "tile", tileId: tile.id, panelIdx: tile.panelIdx });
          // Place cursor at clicked line/col!
          const relY = Math.max(0, hit.py - (codeY + 10));
          const clickLine = Math.max(0, Math.min(lines.length - 1, startLine + Math.floor(relY / lh)));
          const relX = Math.max(0, hit.px - textStartX);
          const clickCol = Math.max(0, Math.min(lines[clickLine].length, hScrollCols + Math.round(relX / Math.max(8, charW))));
          let off = 0;
          for (let k = 0; k < clickLine; k++) off += lines[k].length + 1;
          tile.cursor = off + clickCol;
          this.redrawGraphTile(tile);
        },
      });

      // Clickable Go-To-Definition Wire Chips along bottom footer!
      const outWires = this.graphWires.filter((x) => x.srcTile === tile.id).slice(0, 6);
      let cx = 16;
      const cy = h - 56;
      if (outWires.length === 0) {
        drawClipText(ctx, isFocused ? "Editing 3D tile — Ctrl+Enter to hot-reload • Esc to exit" : "Click code to edit in 3D • Drag header to Float", 20, cy + 19, w - 40, "600 15px ui-monospace,monospace", "#94a3b8");
      } else {
        for (const wire of outWires) {
          const icon = wire.kind === "call" ? "→" : wire.kind === "state" ? "◆" : "⚡";
          const lbl = `${icon} ${wire.symbol}`;
          const cw = Math.min(200, Math.max(96, lbl.length * 10.5 + 26));
          if (cx + cw > w - 14) break;
          const chipCol = wire.kind === "call" ? "#7dd3fc" : wire.kind === "state" ? "#fcd34d" : "#6ee7b7";
          this.addBtn(p, cx, cy, cw, 38, lbl, {
            id: `chip_${wire.srcTile}_${wire.dstTile}_${wire.symbol}`,
            color: chipCol,
            font: "700 15px ui-monospace,monospace",
            radius: 19,
            onClick: () => {
              this.graphHighlightWire = wire;
              this.rebuild3DWires();
              this.focusGraphTile(wire.dstTile);
            },
          });
          cx += cw + 10;
        }
      }
    }

    if (p.cursorUV) {
      ctx.beginPath();
      ctx.arc(p.cursorUV[0] * w, p.cursorUV[1] * h, 7, 0, Math.PI * 2);
      ctx.fillStyle = "rgba(56, 189, 248, 0.95)";
      ctx.fill();
      ctx.strokeStyle = "#ffffff";
      ctx.lineWidth = 2;
      ctx.stroke();
    }
    p.dirty = true;
  }

  // =========================================================================
  // 5. 3D DRAGGING, FOCUS, KEYBOARD & POINTER INPUT
  // =========================================================================
  beginPanelDrag(panel, hit, tileObj) {
    this.dragState = {
      panelIdx: panel.idx,
      tileObj,
      planeNormal: panel.normal,
      planePoint: panel.pos,
      grabOffset: vSub(panel.pos, hit.hit),
    };
  }

  setFocus(f) {
    const prev = this.focusedInput;
    this.focusedInput = f;
    if (prev && prev.kind === "tile" && (!f || f.kind !== "tile" || f.tileId !== prev.tileId)) {
      const pt = this.graphTiles.find((x) => x.id === prev.tileId);
      if (pt) this.redrawGraphTile(pt);
    }
    if (this.graphOpen && ((prev && prev.kind === "tile") || (f && f.kind === "tile"))) {
      this.rebuild3DWires();
    }
    if (this.imeEl) {
      if (f) {
        this.imeEl.value = "";
        try { this.imeEl.focus({ preventScroll: true }); } catch {}
      } else {
        try { this.imeEl.blur(); } catch {}
        try { this.canvas?.focus?.({ preventScroll: true }); } catch {}
      }
    }
  }

  insertTextAtFocus(txt) {
    if (!this.focusedInput || !txt) return;
    const f = this.focusedInput;
    if (f.kind === "chat") {
      this.chatDraft += txt.replace(/\r?\n/g, " ");
      this.redrawChat();
    } else if (f.kind === "dashChat") {
      this.dashChatDraft += txt.replace(/\r?\n/g, " ");
      this.redrawDash();
    } else if (f.kind === "worldTitle") {
      this.dashWorldTitle += txt.replace(/\r?\n/g, "");
      this.redrawDash();
    } else if (f.kind === "tile") {
      const t = this.graphTiles.find((x) => x.id === f.tileId);
      if (!t) return;
      const c = Math.max(0, Math.min(t.cursor, t.source.length));
      t.source = t.source.slice(0, c) + txt + t.source.slice(c);
      t.cursor = c + txt.length;
      this.redrawGraphTile(t);
    }
  }

  handleKeyDown(e) {
    // 1. Escape closes Radial -> Chat -> Focused Input -> Graph -> Dash
    if (e.code === "Escape") {
      if (this.radialOpen) { e.preventDefault(); this.setRadialOpen(false); return true; }
      if (this.chatOpen) { e.preventDefault(); this.setChatOpen(false); return true; }
      if (this.focusedInput) { e.preventDefault(); this.setFocus(null); this.redrawAllActive(); return true; }
      if (this.graphOpen) { e.preventDefault(); this.setGraphOpen(false); return true; }
      if (this.dashOpen) { e.preventDefault(); this.setDashOpen(false); return true; }
      return false;
    }

    // 2. Ctrl+Enter in Script Graph hot-reloads all 3D tiles!
    if ((e.ctrlKey || e.metaKey) && e.key === "Enter" && this.graphOpen) {
      e.preventDefault();
      this.reloadGraphFromTiles();
      return true;
    }

    // 3. Direct keyboard editing when a 3D text surface is focused!
    if (this.focusedInput) {
      const f = this.focusedInput;
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "v") return true; // let paste event fire
      if (e.key === "Enter") {
        e.preventDefault();
        if (f.kind === "chat") {
          if (this.chatDraft.trim()) this.wasm.chatSend(this.chatDraft.trim());
          this.chatDraft = "";
          this.setChatOpen(false);
        } else if (f.kind === "dashChat") {
          if (this.dashChatDraft.trim()) this.wasm.chatSend(this.dashChatDraft.trim());
          this.dashChatDraft = "";
          this.redrawDash();
        } else if (f.kind === "worldTitle") {
          this.setFocus(null);
          this.redrawDash();
        } else if (f.kind === "tile") {
          this.insertTextAtFocus("\n");
        }
        return true;
      }
      if (e.key === "Backspace") {
        e.preventDefault();
        if (f.kind === "chat") { this.chatDraft = this.chatDraft.slice(0, -1); this.redrawChat(); }
        else if (f.kind === "dashChat") { this.dashChatDraft = this.dashChatDraft.slice(0, -1); this.redrawDash(); }
        else if (f.kind === "worldTitle") { this.dashWorldTitle = this.dashWorldTitle.slice(0, -1); this.redrawDash(); }
        else if (f.kind === "tile") {
          const t = this.graphTiles.find((x) => x.id === f.tileId);
          if (t && t.cursor > 0) {
            t.source = t.source.slice(0, t.cursor - 1) + t.source.slice(t.cursor);
            t.cursor -= 1;
            this.redrawGraphTile(t);
          }
        }
        return true;
      }
      if (e.key === "Delete" && f.kind === "tile") {
        e.preventDefault();
        const t = this.graphTiles.find((x) => x.id === f.tileId);
        if (t && t.cursor < t.source.length) {
          t.source = t.source.slice(0, t.cursor) + t.source.slice(t.cursor + 1);
          this.redrawGraphTile(t);
        }
        return true;
      }
      if (e.key === "Tab" && f.kind === "tile") {
        e.preventDefault();
        this.insertTextAtFocus("    ");
        return true;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "c" && f.kind === "tile") {
        const t = this.graphTiles.find((x) => x.id === f.tileId);
        if (t) navigator.clipboard?.writeText(t.source).catch(() => {});
        return true;
      }
      if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === "a" && f.kind === "tile") {
        e.preventDefault();
        const t = this.graphTiles.find((x) => x.id === f.tileId);
        if (t) { t.cursor = t.source.length; this.redrawGraphTile(t); }
        return true;
      }
      if ((e.key === "ArrowLeft" || e.key === "ArrowRight") && f.kind === "tile") {
        e.preventDefault();
        const t = this.graphTiles.find((x) => x.id === f.tileId);
        if (t) {
          t.cursor = Math.max(0, Math.min(t.source.length, t.cursor + (e.key === "ArrowRight" ? 1 : -1)));
          this.redrawGraphTile(t);
        }
        return true;
      }
      if ((e.key === "ArrowUp" || e.key === "ArrowDown" || e.key === "Home" || e.key === "End") && f.kind === "tile") {
        e.preventDefault();
        const t = this.graphTiles.find((x) => x.id === f.tileId);
        if (t) {
          const lines = t.source.split("\n");
          const before = t.source.slice(0, Math.max(0, Math.min(t.cursor, t.source.length)));
          const bl = before.split("\n");
          const curLine = bl.length - 1;
          const curCol = bl[bl.length - 1].length;
          let targetLine = curLine;
          let targetCol = curCol;
          if (e.key === "Home") { targetCol = 0; }
          else if (e.key === "End") { targetCol = lines[curLine].length; }
          else if (e.key === "ArrowUp" && curLine > 0) {
            targetLine = curLine - 1;
            targetCol = Math.min(curCol, lines[targetLine].length);
          } else if (e.key === "ArrowDown" && curLine + 1 < lines.length) {
            targetLine = curLine + 1;
            targetCol = Math.min(curCol, lines[targetLine].length);
          }
          let off = 0;
          for (let k = 0; k < targetLine; k++) off += lines[k].length + 1;
          t.cursor = off + targetCol;
          this.redrawGraphTile(t);
        }
        return true;
      }
      if (e.key.length === 1 && !e.ctrlKey && !e.metaKey && !e.altKey) {
        e.preventDefault();
        this.insertTextAtFocus(e.key);
        return true;
      }
      return true;
    }

    // 4. Global Worldspace UX hotkeys (when not typing into a 3D surface)
    if (e.code === "Tab" && !e.repeat) {
      e.preventDefault();
      this.setDashOpen(!this.dashOpen);
      return true;
    }
    if (e.code === "Backquote" && !e.repeat) {
      e.preventDefault();
      this.setRadialOpen(!this.radialOpen);
      return true;
    }
    if (e.code === "KeyK" && !e.repeat) {
      e.preventDefault();
      this.setGraphOpen(!this.graphOpen);
      return true;
    }
    if (e.code === "Enter" && !e.repeat) {
      e.preventDefault();
      this.setChatOpen(!this.chatOpen);
      return true;
    }
    if (e.code === "KeyI" && !e.repeat) {
      e.preventDefault();
      this.setDashOpen(true, "inspector");
      return true;
    }
    if (e.code === "KeyM" && !e.repeat) {
      e.preventDefault();
      this.setDashOpen(true, "worlds");
      return true;
    }
    return false;
  }

  handleMouseMove(clientX, clientY) {
    this.lastMouseX = clientX;
    this.lastMouseY = clientY;

    // Active 3D panel drag
    if (this.dragState) {
      const ray = this.screenToWorldRay(clientX, clientY);
      const ds = this.dragState;
      const denom = vDot(ray.dir, ds.planeNormal);
      if (Math.abs(denom) > 1e-5) {
        const t = vDot(vSub(ds.planePoint, ray.origin), ds.planeNormal) / denom;
        if (t > 0.25 && t < 12.0) {
          const pt = vAdd(vAdd(ray.origin, vScale(ray.dir, t)), ds.grabOffset);
          const p = this.panels[ds.panelIdx];
          this.setPanelTransform(p, true, pt, p.right, p.up, p.width, p.height);
          if (ds.tileObj) {
            ds.tileObj.pos = pt;
            ds.tileObj.right = p.right;
            ds.tileObj.up = p.up;
            this.rebuild3DWires();
          }
        }
      }
      return true;
    }

    if (!this.hasAnyOpen()) {
      this.wasm.setLocalLaser?.(0, 0, 0, 0, 0, 0, 0);
      return false;
    }
    const hit = this.raycastAllPanels(clientX, clientY);
    const prev = this.hoveredPanel;
    if (prev && (!hit || hit.panel !== prev)) {
      prev.cursorUV = null;
      prev.hoverRegion = null;
      this.redrawPanelByIdx(prev.idx);
    }
    this.hoveredPanel = hit ? hit.panel : null;
    if (!hit) {
      this.wasm.setLocalLaser?.(0, 0, 0, 0, 0, 0, 0);
      return false;
    }
    const p = hit.panel;
    // Shoot live 3D Hand->Panel Laser Pointer Beam in worldspace (and replicate to peers!)
    const lc = p.idx >= 3 ? [0.22, 0.92, 0.70] : [0.22, 0.78, 1.0];
    this.wasm.setLocalLaser?.(1, hit.hit[0], hit.hit[1], hit.hit[2], lc[0], lc[1], lc[2]);
    p.cursorUV = [hit.u, hit.v];
    if (p.idx === 1) {
      return this.handleRadialPointer(hit, false);
    }
    let reg = null;
    for (let i = p.hitRegions.length - 1; i >= 0; i--) {
      const r = p.hitRegions[i];
      if (hit.px >= r.x && hit.px <= r.x + r.w && hit.py >= r.y && hit.py <= r.y + r.h) {
        reg = r;
        break;
      }
    }
    p.hoverRegion = reg;
    this.redrawPanelByIdx(p.idx);
    return true;
  }

  handleMouseDown(clientX, clientY, button) {
    if (button !== 0 || !this.hasAnyOpen()) return false;
    const hit = this.raycastAllPanels(clientX, clientY);
    if (!hit) {
      if (this.radialOpen) { this.setRadialOpen(false); return true; }
      if (this.focusedInput) { this.setFocus(null); this.redrawAllActive(); }
      return false;
    }
    const p = hit.panel;
    p.cursorUV = [hit.u, hit.v];
    if (p.idx === 1) {
      return this.handleRadialPointer(hit, true);
    }
    for (let i = p.hitRegions.length - 1; i >= 0; i--) {
      const r = p.hitRegions[i];
      if (hit.px >= r.x && hit.px <= r.x + r.w && hit.py >= r.y && hit.py <= r.y + r.h) {
        if (r.onDragStart) {
          r.onDragStart(hit);
          return true;
        }
        if (r.onClick) {
          this.wasm.playUiTone(620, 0.03);
          r.onClick(hit);
          return true;
        }
      }
    }
    return true;
  }

  handleMouseUp() {
    if (this.dragState) {
      this.dragState = null;
      return true;
    }
    return false;
  }

  handleWheel(deltaY) {
    if (!this.graphOpen) return false;
    // Scroll smoothly slides the 3D Niri column rail left/right!
    this.graphRailTarget = Math.max(-2.6, Math.min(2.6, this.graphRailTarget + Math.sign(deltaY) * 0.44));
    return true;
  }

  redrawPanelByIdx(idx) {
    if (idx === 0) this.redrawDash();
    else if (idx === 1) this.redrawRadial();
    else if (idx === 2) this.redrawChat();
    else if (idx === 3) this.redrawGraphTopBar();
    else {
      const t = this.graphTiles.find((x) => x.panelIdx === idx);
      if (t) this.redrawGraphTile(t);
    }
  }

  redrawAllActive() {
    if (this.dashOpen) this.redrawDash();
    if (this.radialOpen) this.redrawRadial();
    if (this.chatOpen) this.redrawChat();
    if (this.graphOpen) {
      this.redrawGraphTopBar();
      for (const t of this.graphTiles) this.redrawGraphTile(t);
    }
  }

  // Called once per frame right before `renderer.render(...)`
  step(dt) {
    this.frameTick++;

    // Smooth Niri 3D rail glide
    if (this.graphOpen && Math.abs(this.graphRailTarget - this.graphRailOffset) > 0.002) {
      this.graphRailOffset += (this.graphRailTarget - this.graphRailOffset) * Math.min(1, dt * 11);
      this.layoutGraph3D(true);
    }

    // Periodic live refresh (~2.5 Hz for telemetry / blinking caret / live 3D object tether)
    if (this.frameTick % 24 === 0) {
      if (this.dashOpen) this.redrawDash();
      if (this.chatOpen) this.redrawChat();
      if (this.graphOpen) {
        const live = this.wasm.scriptGraphJson();
        if (live) {
          this.graphData = live;
          const wt = this.graphTiles.find((t) => t.kind === "world");
          if (wt) this.redrawGraphTile(wt);
          this.rebuild3DWires();
        }
        if (this.focusedInput && this.focusedInput.kind === "tile") {
          const ft = this.graphTiles.find((t) => t.id === this.focusedInput.tileId);
          if (ft) this.redrawGraphTile(ft);
        }
      }
    }

    // Upload only dirty 3D UI canvases to GPU textures (sub-millisecond!)
    if (typeof this.renderer.uploadCanvasToTexture === "function") {
      for (const p of this.panels) {
        if (p.active && p.dirty && p.texId >= 0) {
          if (this.renderer.uploadCanvasToTexture(p.texId, p.canvas)) {
            p.dirty = false;
          }
        }
      }
    }
  }

  getDebugSummary() {
    return {
      allWorldspace: true,
      radialOpen: this.radialOpen,
      radialMenuId: this.radialMenuId,
      dashOpen: this.dashOpen,
      dashTab: this.dashTab,
      graphOpen: this.graphOpen,
      chatOpen: this.chatOpen,
      activePanels: this.panels.filter((p) => p.active).length,
      graphTiles: this.graphTiles.length,
      graphWires: this.graphWires.length,
      graphStatus: this.graphStatus,
      floatingTiles: this.graphTiles.filter((t) => t.floating).length,
    };
  }
}
