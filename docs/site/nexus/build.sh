#!/usr/bin/env bash
# Build the Nexus 3D WebAssembly client (`docs/site/nexus/nexus_web.wasm`)
# and link bundled CC0 `.vrm` presets into `docs/site/nexus/assets/`.
set -euo pipefail
ulimit -c 0 2>/dev/null || true

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"

GLORIOUS="${GLORIOUS:-$REPO_ROOT/build/bootstrap/glorious2}"
GLORIOUS_BUILD="${GLORIOUS_BUILD:-$REPO_ROOT/build/bootstrap/glorious-build}"
export GLORIOUS
export GLORIOUS_LIBRARY="${GLORIOUS_LIBRARY:-$REPO_ROOT/library}"
export GLORIOUS_RT="${GLORIOUS_RT:-$REPO_ROOT/compiler/runtime/libglorious_rt.a}"

WASM_OPT="${WASM_OPT:-$(command -v wasm-opt 2>/dev/null || true)}"

TMP_TARGET="$(mktemp -d "${TMPDIR:-/tmp}/nexus-web-build.XXXXXX")"
trap 'rm -rf "$TMP_TARGET"' EXIT

echo "=== Building Nexus 3D WebAssembly Client (nexus-web) ==="
nice -n 19 ionice -c 3 "$GLORIOUS_BUILD" \
  --manifest-path "$REPO_ROOT/packages/nexus/client" \
  --target-dir "$TMP_TARGET" \
  build --bin nexus-web --target wasm

RAW_WASM="$TMP_TARGET/wasm32-wasi/debug/nexus-web.wasm"
if [ ! -f "$RAW_WASM" ]; then
  RAW_WASM="$(find "$TMP_TARGET" -name '*.wasm' | head -n 1)"
fi
if [ ! -f "$RAW_WASM" ]; then
  echo "ERROR: nexus-web.wasm not found in $TMP_TARGET" >&2
  exit 1
fi

OUT_WASM="$SCRIPT_DIR/nexus_web.wasm"
WASM_OPT_LEVEL="${WASM_OPT_LEVEL:--O1}"
if [ -n "$WASM_OPT" ] && [ -x "$WASM_OPT" ]; then
  nice -n 19 ionice -c 3 "$WASM_OPT" "$WASM_OPT_LEVEL" "$RAW_WASM" -o "$OUT_WASM"
else
  cp "$RAW_WASM" "$OUT_WASM"
fi

# Copy CC0 `.vrm` assets cleanly into `docs/site/nexus/assets/` (real files for GitHub Pages artifact upload)
mkdir -p "$SCRIPT_DIR/assets"
rm -f "$SCRIPT_DIR/assets/polydancer.vrm" "$SCRIPT_DIR/assets/polybot.vrm" "$SCRIPT_DIR/assets/astrodisco.vrm"
for f in vita.vrm shino.vrm kai.vrm CC0-ASSETS.md; do
  rm -f "$SCRIPT_DIR/assets/$f"
  cp "$REPO_ROOT/packages/nexus/client/assets/$f" "$SCRIPT_DIR/assets/$f"
done

# Clean up any temporary Glorious.lock created by build
rm -f "$REPO_ROOT/packages/nexus/client/Glorious.lock"

echo "Built $OUT_WASM ($(du -h "$OUT_WASM" | cut -f1))"
