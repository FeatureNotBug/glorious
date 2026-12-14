#!/usr/bin/env bash
set -euo pipefail

# Build the real GPU-accelerated Native Desktop Nexus client (`nexus-desktop-gl`):
#   1. Uses `glorious-build` to stage all Glorious packages (`nexus_client`, `covey_ui`, etc.).
#   2. Compiles the thin SDL2 + OpenGL 3.3 Core host (`desktop_gl/main.c`) to an object file.
#   3. Compiles and links the unified pure-Glorious core (`native_gl_api.glorious`) + `main.o`
#      into a single native LLVM-optimized executable (`nexus-desktop-gl`) linked with SDL2 + GL.

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../../.." && pwd)"
OUT_DIR="${OUT_DIR:-/tmp/nexus-desktop-gl}"
PKG_DIR="$OUT_DIR/pkg"
STAGE_DIR="$PKG_DIR/src/nexus-desktop"
GLORIOUS2="$REPO_ROOT/build/bootstrap/glorious2"
GLORIOUS_BUILD="$REPO_ROOT/build/bootstrap/glorious-build"
CACHE_DIR="$OUT_DIR/.glorious-cache"

mkdir -p "$OUT_DIR" "$CACHE_DIR"

echo "[1/3] Staging Glorious package graph..."
GLORIOUS="$GLORIOUS2" "$GLORIOUS_BUILD" check \
    --manifest-path "$REPO_ROOT/packages/nexus/client/Glorious.toml" \
    --target-dir "$PKG_DIR" \
    --bin nexus-desktop >/dev/null
rm -f "$REPO_ROOT/packages/nexus/client/Glorious.lock"

cp "$REPO_ROOT/packages/nexus/client/native_gl_api.glorious" "$STAGE_DIR/native_gl_api.glorious"
sed -n '/^\/\/ (The packages it needs/,$p' "$STAGE_DIR/main.glorious" >> "$STAGE_DIR/native_gl_api.glorious"

echo "[2/3] Compiling thin SDL2 + OpenGL 3.3 Core host object..."
cc -O2 -Wall -Wextra -Wno-unused-parameter -c \
    "$REPO_ROOT/packages/nexus/client/desktop_gl/main.c" \
    -o "$OUT_DIR/main.o"

echo "[3/3] Compiling & linking single native GPU executable (nexus-desktop-gl, -O2)..."
"$GLORIOUS2" native "$STAGE_DIR/native_gl_api.glorious" \
    --opt 2 --library "$REPO_ROOT/library" --cache-dir "$CACHE_DIR" \
    --link-arg "$OUT_DIR/main.o" -l SDL2 -l GL -l m \
    -o "$OUT_DIR/nexus-desktop-gl"

echo "Built real GPU desktop app: $OUT_DIR/nexus-desktop-gl"
