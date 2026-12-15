# Nexus Architecture Invariants

## 1. Unified Desktop + Web Codebase (Single Source of Truth)
- **All Nexus features, systems, and 3D Worldspace UX MUST live in the unified pure-Glorious codebase under `packages/nexus/`.**
- Every feature must work identically across the two unified GPU hosts — **Desktop** (`nexus-desktop-gl`: `packages/nexus/client/desktop_gl/`, native SDL2 + OpenGL 3.3 Core + optional OpenXR driving `native_gl_api.glorious`) and **Web** (`nexus-web`: WASM + WebGPU/WebGL2 + WebXR driving `web.glorious`) — from the same Glorious implementation.
- Shared zero-allocation GPU buffer packing lives in `packages/nexus/client/gpu_pack.glorious` (ZERO `unsafe`), eliminating per-host uniform/draw/mesh/line/particle packer duplication between `native_gl_api.glorious` and `web.glorious`.
- Platform hosts (`docs/site/nexus/nexus.js` for Web; `packages/nexus/client/desktop_gl/main.c` for Desktop) are strictly thin I/O shims for:
  - GPU submission (WebGPU/WebGL2 on Web, OpenGL 3.3 Core on Desktop),
  - OS window/pointer/keyboard/clipboard/file-drop events and optional XR session management (WebXR / OpenXR),
  - Transport sockets (WebSocket/WebRTC on Web, native TLS WebSocket/Iroh/MCP on Desktop), and
  - Audio output & mic capture (driving unified 3D VRM avatar lip-sync).
- **No UI state machines, layout engines, or gameplay features should live exclusively in JS or C.** Dynamic 3D Worldspace UI panels (`ws_panels[0..15]`), 3D Bézier ribbon wires, circular radial menus, curved dash, and Niri-tiled script graph belong in shared Glorious (`packages/nexus/client/worldspace_ui.glorious`) so desktop and web stay 100% in sync.

## 2. 100% All-Worldspace 3D UX (Even on Flatscreen)
- Zero 2D HTML modals or screenspace overlay windows. All menus, dashboards, script editors, and chat float in 3D worldspace as depth-tested, interactive quads with hand-to-panel 3D lasers and 3D Bézier wires.

## 3. Core Systems
- **State & Sync:** `NexusDb` CRDT ECS (`packages/nexus/db/`) with BLAKE3 Merkle roots, `MoveTree`, `WorldAuthDag` Ed25519 role enforcement, binary `NXDB` persistence snapshots, and multi-world Archipelago LOD mounting (`packages/nexus/worlds/`).
- **Scripting:** Unified ABI-3 `GbcVm` register SSA VM (`packages/nexus/script/`) with live spatial Niri-tiled Script-Graph and zero legacy stack VM.
- **Safety:** Zero `unsafe` in pure `packages/nexus/{db,script,client,physics,terrain,worlds,social,tools,creative,homeworld,datamodel,vrm,net,portals}` library modules (`gpu_pack.glorious`, `world.glorious`, `worldspace_ui.glorious`, etc.).
