#!/usr/bin/env bash
set -euo pipefail

# Build the real GPU-accelerated Native Desktop Nexus client (`nexus-desktop-gl`):
#   1. Uses `glorious-build` to stage all Glorious packages (`nexus_client`, `covey_ui`, etc.).
#   2. Compiles the thin SDL2 + OpenGL 3.3 Core host (`desktop_gl/main.c`) to an object file
#      (pass `NEXUS_ENABLE_OPENXR=1` to compile & link optional OpenXR stereo VR support).
#   3. Compiles and links the unified pure-Glorious core (`native_gl_api.glorious`) + `main.o`
#      into a single native LLVM-optimized executable (`nexus-desktop-gl`) linked with SDL2 + GL
#      + OpenSSL + libcurl, and bundles CC0 `.vrm` avatars into `$OUT_DIR/assets/` for standalone run.

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
OUT_DIR="${OUT_DIR:-/tmp/nexus-desktop-gl}"
PKG_DIR="$OUT_DIR/pkg"
STAGE_DIR="$PKG_DIR/src/nexus-desktop"
CACHE_DIR="$OUT_DIR/.glorious-cache"

if [[ -z "${GLORIOUS2:-}" ]]; then
    if [[ -x "$REPO_ROOT/build/bootstrap/glorious2" ]]; then
        GLORIOUS2="$REPO_ROOT/build/bootstrap/glorious2"
    else
        GLORIOUS2="$(command -v glorious2)"
    fi
fi
if [[ -z "${GLORIOUS_BUILD:-}" ]]; then
    if [[ -x "$REPO_ROOT/build/bootstrap/glorious-build" ]]; then
        GLORIOUS_BUILD="$REPO_ROOT/build/bootstrap/glorious-build"
    else
        GLORIOUS_BUILD="$(command -v glorious-build)"
    fi
fi

mkdir -p "$OUT_DIR" "$CACHE_DIR" "$OUT_DIR/assets"

echo "[1/4] Staging Glorious package graph..."
GLORIOUS="$GLORIOUS2" "$GLORIOUS_BUILD" check \
    --manifest-path "$REPO_ROOT/packages/nexus/client/Glorious.toml" \
    --target-dir "$PKG_DIR" \
    --bin nexus-desktop >/dev/null
rm -f "$REPO_ROOT/packages/nexus/client/Glorious.lock"

cp "$REPO_ROOT/packages/nexus/client/native_gl_api.glorious" "$STAGE_DIR/native_gl_api.glorious"
sed -n '/^\/\/ (The packages it needs/,$p' "$STAGE_DIR/main.glorious" >> "$STAGE_DIR/native_gl_api.glorious"

CC_EXTRA=()
LD_EXTRA=()
if [[ "${NEXUS_ENABLE_OPENXR:-0}" == "1" ]]; then
    CC_EXTRA+=(-DNEXUS_ENABLE_OPENXR)
    LD_EXTRA+=(-l openxr_loader -l X11)
fi

echo "[2/4] Compiling thin SDL2 + OpenGL 3.3 Core host & W^X JIT runtime objects..."
cc -O2 -Wall -Wextra -Wno-unused-parameter \
    "${CC_EXTRA[@]}" \
    -I "$REPO_ROOT/packages/nexus/client/desktop_gl" \
    -c "$REPO_ROOT/packages/nexus/client/desktop_gl/main.c" \
    -o "$OUT_DIR/main.o"
cc -O2 -Wall -Wextra -Werror \
    -c "$REPO_ROOT/packages/nexus/script/jit_runtime/jit_exec.c" \
    -o "$OUT_DIR/jit_exec.o"

echo "[3/4] Compiling & linking single native GPU executable (nexus-desktop-gl, -O2 + ThinLTO)..."
"$GLORIOUS2" native "$STAGE_DIR/native_gl_api.glorious" \
    --opt 2 --lto thin --library "$REPO_ROOT/library" --cache-dir "$CACHE_DIR" \
    --link-arg "$OUT_DIR/main.o" \
    --link-arg "$OUT_DIR/jit_exec.o" \
    -l SDL2 -l GL -l ssl -l crypto -l curl -l pthread -l m \
    "${LD_EXTRA[@]}" \
    -o "$OUT_DIR/nexus-desktop-gl"

echo "[4/4] Packaging standalone bundled CC0 VRM assets into $OUT_DIR/assets/..."
cp -f "$REPO_ROOT/packages/nexus/client/assets/"*.vrm "$OUT_DIR/assets/"

echo "Built standalone GPU desktop app: $OUT_DIR/nexus-desktop-gl"
