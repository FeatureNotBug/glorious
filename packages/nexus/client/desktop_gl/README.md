# Nexus Native Desktop Client (`desktop_gl`)

GPU-accelerated native Linux 3D Metaverse client built from the unified Glorious codebase (`nexus_client`) with a thin SDL2 + OpenGL 3.3 Core host (`main.c`), bundled CC0 VRM avatars, disk-backed CRDT world snapshots, optional OpenXR stereoscopic VR, and an always-on local MCP server.

---

## Prerequisites

Install system development libraries:

```bash
# Ubuntu / Debian
sudo apt-get install -y build-essential pkg-config \
  libsdl2-dev libgl-dev libssl-dev libcurl4-openssl-dev

# Optional OpenXR VR support
sudo apt-get install -y libopenxr-dev libx11-dev
```

```bash
# Arch Linux
sudo pacman -S --needed base-devel sdl2 libglvnd openssl curl
# Optional OpenXR VR support:
sudo pacman -S --needed openxr libx11
```

You also need `glorious2` and `glorious-build` either in `build/bootstrap/` or on `PATH` (overridable via `GLORIOUS2` and `GLORIOUS_BUILD`).

---

## Building (`build.sh`)

```bash
bash packages/nexus/client/desktop_gl/build.sh
```

Outputs `nexus-desktop-gl` (`-O2`) and `assets/{vita,shino,kai}.vrm` into `${OUT_DIR:-/tmp/nexus-desktop-gl}`.

---

## Packaging & Installing (`package.sh`)

`package.sh` builds a clean, self-contained bundle with `nexus-desktop-gl`, a symlink-safe `nexus-desktop` launcher script, bundled CC0 1.0 avatars (`assets/{vita,shino,kai}.vrm`), `nexus.desktop`, and `README.txt`.

```bash
# 1. Default standalone bundle -> dist/nexus-desktop-linux-x86_64/
bash packages/nexus/client/desktop_gl/package.sh

# 2. Relocatable tarball -> dist/nexus-desktop-linux-x86_64.tar.gz
bash packages/nexus/client/desktop_gl/package.sh --tarball

# 3. Install to ~/.local (bundle + PATH symlink + FreeDesktop entry)
bash packages/nexus/client/desktop_gl/package.sh --install
# Installs:
#   ~/.local/share/nexus-desktop/
#   ~/.local/bin/nexus-desktop -> ~/.local/share/nexus-desktop/nexus-desktop
#   ~/.local/share/applications/nexus.desktop

# 4. Combine with OpenXR support or a custom output directory
OUT_DIR=/tmp/nexus-bundle bash packages/nexus/client/desktop_gl/package.sh --openxr --tarball
```

Because the binary resolves `assets/` relative to `/proc/self/exe`, both `nexus-desktop` and `nexus-desktop-gl` can be launched from any working directory.

---

## CLI Flags & Environment Variables

| CLI Flag | Environment Variable | Default | Description |
| --- | --- | --- | --- |
| `--room <slug>` / `--room=<slug>` | `NEXUS_ROOM` | `sanctuary-01` | Room/world slug to join or host |
| `--relay <url>` / `--relay=<url>` | `NEXUS_RELAY_URL` | Default Iroh relay | Explicit Iroh relay WebSocket URL |
| `--host <hex>` / `--host=<hex>` | — | — | Dial a specific host EndpointId (hex) |
| `--vrm <path.vrm>` / `--vrm=<path.vrm>` | `NEXUS_VRM` | `assets/vita.vrm` | Load a custom local VRM 0.x / 1.0 avatar |
| `--offline` | `NEXUS_OFFLINE=1` | Off (`1` when hidden without `--relay`) | Run strictly offline without relay networking |
| `--mute` | `NEXUS_MUTE=1` | Off | Mute audio playback and disable microphone capture |

Additional automation / runtime environment variables:

- `NEXUS_HIDDEN=1`: Create a hidden OpenGL window (`SDL_WINDOW_HIDDEN`), automatically sets `SDL_AUDIODRIVER=dummy`.
- `SDL_AUDIODRIVER=dummy`: Force SDL2 dummy audio backend (no sound output).
- `NEXUS_WIDTH` / `NEXUS_HEIGHT`: Initial window dimensions (default `1440` x `900`).
- `NEXUS_DATA_DIR`: Override persistence root directory.
- `NEXUS_DRIVE_STDIN=1`: Enable line-based stdin automation driver (`STATE`, `STEP`, `KEY`, `CLICK`, `QUIT`, etc.).
- `NEXUS_PKARR_ENABLE=1`: Enable Pkarr DHT discovery.

---

## OpenXR Stereoscopic VR (`NEXUS_ENABLE_OPENXR=1`)

Standard builds compile `openxr_bridge.h` as zero-overhead no-op stubs with no OpenXR runtime dependency. To enable stereoscopic desktop VR and 6DoF controller tracking:

```bash
NEXUS_ENABLE_OPENXR=1 bash packages/nexus/client/desktop_gl/build.sh
# or via package.sh:
bash packages/nexus/client/desktop_gl/package.sh --openxr --install
```

Links against `libopenxr_loader` and `libX11` (`-DNEXUS_ENABLE_OPENXR`).

---

## Disk Persistence (`$XDG_DATA_HOME/nexus/worlds/`)

The desktop host automatically persists per-room `NexusDb` CRDT snapshots and node identity atomically (`write` + `rename`):

- **Data directory resolution order:**
  1. `$NEXUS_DATA_DIR`
  2. `$XDG_DATA_HOME/nexus`
  3. `~/.local/share/nexus`
- **World snapshots:** `<data_dir>/worlds/<sanitized-room-slug>.nxdb`
- **Node identity seed (32-byte Ed25519):** `<data_dir>/identity.seed`

---

## Always-On MCP Server (`http://127.0.0.1:7331/mcp`)

Every running `nexus-desktop-gl` instance starts an embedded JSON-RPC 2.0 MCP HTTP server bound to `127.0.0.1:7331/mcp` (automatically picking an available port if `7331` is occupied).

Quick probe:

```bash
curl -s http://127.0.0.1:7331/mcp \
  -H 'Content-Type: application/json' \
  -d '{"jsonrpc":"2.0","id":1,"method":"tools/list","params":{}}'
```

### Exposed MCP Tools (17)

| # | Tool | Description |
| --- | --- | --- |
| 1 | `nexus_db_stats` | Inspect live `NexusDb` tables, row counts, MoveTree nodes, 64-bucket BLAKE3 Merkle root, and physics reconciliation metrics |
| 2 | `nexus_list_slots` | List all live world slots with id, name, parent, and propagated world position |
| 3 | `nexus_spawn_prop` | Spawn a live physics prop into the world and `NexusDb` (`shape`: `0`=cube, `1`=sphere, `2`=crate, `3`=light, `4`=hovercraft) |
| 4 | `nexus_reparent_slot` | Apply a cycle-free Kleppmann MoveTree reparent replicated to peers |
| 5 | `nexus_set_time_of_day` | Switch live world lighting/sky (`dawn`, `noon`, `sunset`, `night`) |
| 6 | `nexus_set_script` | Hot-reload a live script onto a slot |
| 7 | `nexus_run_gbc` | Execute a hex-encoded ABI-3 GBC1 Glorious bytecode module against live `NexusDb` with fuel metering |
| 8 | `nexus_load_gbc_slot` | Load a hex-encoded ABI-3 GBC1 bytecode module onto a live world slot |
| 9 | `nexus_get_component` | Read all columns (or a specific column) of any `NexusDb` table/row with Lamport stamp and sync policy |
| 10 | `nexus_set_component_field` | Mutate a `NexusDb` cell (`f32`/`i64`/`bool`/`string`/`vec3`/`quat`/`color`/`ref_id`), enforcing `WorldAuthDag` and mirroring to the scene |
| 11 | `nexus_compile_shader` | Compile live Glorious `#[gpu]` shader source or preset via `nexus_creative`, returning diagnostics on error |
| 12 | `nexus_list_worlds` | Return the live Archipelago world directory and nearby mounted islands (LOD, distance, room slug, active status) |
| 13 | `nexus_create_world` | Create a new world from a template via `app.archipelago` and return its `world_id` and `room_slug` |
| 14 | `nexus_switch_world` | Switch the active Nexus room/world slug cleanly |
| 15 | `nexus_get_scene_summary` | Structured snapshot of local avatar pose & VRM name, camera, active tool, open 3D panels, slot/script counts, Merkle root, and nearby avatars |
| 16 | `nexus_eval_script_fn` | Invoke a named function on a slot's live `GbcVm` script and return typed output, fuel used, and console lines |
| 17 | `nexus_script_console` | List active loaded slot scripts, functions, fuel usage, errors, and recent console log lines |

---

## Running the Silent E2E Test Suites

All automated test suites run strictly silent and hidden (`NEXUS_HIDDEN=1`, `SDL_AUDIODRIVER=dummy`, `NEXUS_MUTE=1`, and Chromium `--mute-audio`) with zero external pip dependencies (Python 3 stdlib only).

```bash
# Quick standalone smoke test from any cwd
printf 'STATE\nQUIT\n' | \
  NEXUS_HIDDEN=1 SDL_AUDIODRIVER=dummy NEXUS_MUTE=1 NEXUS_DRIVE_STDIN=1 \
  /tmp/nexus-desktop-gl/nexus-desktop-gl

# Unified interaction suite (Desktop GL + Desktop MCP + Web WebGL2)
NEXUS_DESKTOP_BIN=/tmp/nexus-desktop-gl/nexus-desktop-gl \
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_interactions.py

# WebGL2-only interaction suite
PYTHONPATH=packages/nexus/client/tests \
  python3 -m unittest -v test_e2e_interactions.TestWebGl2Interactions

# Deep Always-On MCP Server suite (all 17 tools)
NEXUS_DESKTOP_BIN=/tmp/nexus-desktop-gl/nexus-desktop-gl \
  python3 -m unittest -v packages/nexus/client/tests/test_mcp_deep.py

# 2-client WebGL2 networked multiplayer suite (local loopback Iroh relay)
python3 -m unittest -v packages/nexus/client/tests/test_e2e_multiplayer.py

# Desktop GL <-> Web WebGL2 real cross-play suite
NEXUS_DESKTOP_BIN=/tmp/nexus-desktop-gl/nexus-desktop-gl \
  python3 -m unittest -v packages/nexus/client/tests/test_e2e_crossplay.py
```
