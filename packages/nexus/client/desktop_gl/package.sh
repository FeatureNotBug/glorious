#!/usr/bin/env bash
set -euo pipefail

# Package, archive, or install the standalone Linux GPU Desktop Nexus client.
#
# Usage:
#   packages/nexus/client/desktop_gl/package.sh [OPTIONS]
#
# Options:
#   --tarball          Produce a relocatable nexus-desktop-linux-x86_64.tar.gz archive
#   --install          Install to ~/.local/share/nexus-desktop/, symlink ~/.local/bin/nexus-desktop,
#                      and register ~/.local/share/applications/nexus.desktop
#   --openxr           Enable optional OpenXR stereoscopic VR (forwards NEXUS_ENABLE_OPENXR=1)
#   --out-dir DIR      Override output bundle directory (same as OUT_DIR env var)
#   -h, --help         Show this help text
#
# Environment:
#   OUT_DIR            Output bundle directory (default: dist/nexus-desktop-linux-x86_64)
#   TARBALL_PATH       Override output tarball path when --tarball is passed
#   NEXUS_ENABLE_OPENXR Set to 1 to enable OpenXR (same as --openxr)
#   GLORIOUS2          Override path to glorious2 compiler
#   GLORIOUS_BUILD     Override path to glorious-build tool

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"

DO_TARBALL=0
DO_INSTALL=0
ENABLE_OPENXR="${NEXUS_ENABLE_OPENXR:-0}"
BUNDLE_DIR="${OUT_DIR:-$REPO_ROOT/dist/nexus-desktop-linux-x86_64}"
ARCHIVE_NAME="nexus-desktop-linux-x86_64"

usage() {
    cat <<'EOF'
Usage: package.sh [--tarball] [--install] [--openxr] [--out-dir DIR] [-h|--help]

Builds a standalone Linux x86_64 bundle for Nexus Desktop containing:
  - nexus-desktop-gl     Native LLVM -O2 executable (SDL2 + OpenGL 3.3 Core)
  - nexus-desktop        Relocatable launcher wrapper script
  - assets/*.vrm         Bundled CC0 1.0 VRM humanoid avatars (vita, shino, kai)
  - nexus.desktop        FreeDesktop application entry
  - README.txt           Quick-start usage and runtime notes

Options:
  --tarball        Create a relocatable nexus-desktop-linux-x86_64.tar.gz archive
  --install        Install into ~/.local/share/nexus-desktop/, symlink
                   ~/.local/bin/nexus-desktop, and install ~/.local/share/applications/nexus.desktop
  --openxr         Build with OpenXR VR support (forwards NEXUS_ENABLE_OPENXR=1 to build.sh)
  --out-dir DIR    Output bundle directory (default: ${OUT_DIR:-dist/nexus-desktop-linux-x86_64})
  -h, --help       Display this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tarball)
            DO_TARBALL=1
            shift
            ;;
        --install)
            DO_INSTALL=1
            shift
            ;;
        --openxr)
            ENABLE_OPENXR=1
            shift
            ;;
        --out-dir)
            if [[ $# -lt 2 ]]; then
                echo "package.sh: --out-dir requires a directory path" >&2
                exit 2
            fi
            BUNDLE_DIR="$2"
            shift 2
            ;;
        --out-dir=*)
            BUNDLE_DIR="${1#--out-dir=}"
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "package.sh: unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

# Normalize relative BUNDLE_DIR against current working directory before changing dirs.
if [[ "$BUNDLE_DIR" != /* ]]; then
    BUNDLE_DIR="$PWD/$BUNDLE_DIR"
fi

BUILD_TMP="$(mktemp -d "${TMPDIR:-/tmp}/nexus-desktop-pkg.XXXXXX")"
cleanup() {
    rm -rf "$BUILD_TMP"
}
trap cleanup EXIT

echo "=== [1/3] Building nexus-desktop-gl (OpenXR=${ENABLE_OPENXR}) ==="
NEXUS_ENABLE_OPENXR="$ENABLE_OPENXR" \
OUT_DIR="$BUILD_TMP/build" \
    bash "$SCRIPT_DIR/build.sh"

echo "=== [2/3] Assembling standalone bundle at $BUNDLE_DIR ==="
rm -rf "$BUNDLE_DIR"
mkdir -p "$BUNDLE_DIR/assets"

install -m 0755 "$BUILD_TMP/build/nexus-desktop-gl" "$BUNDLE_DIR/nexus-desktop-gl"

for vrm in vita.vrm shino.vrm kai.vrm; do
    if [[ ! -f "$BUILD_TMP/build/assets/$vrm" ]]; then
        echo "package.sh: missing bundled VRM asset: $vrm" >&2
        exit 1
    fi
    install -m 0644 "$BUILD_TMP/build/assets/$vrm" "$BUNDLE_DIR/assets/$vrm"
done

if [[ -f "$REPO_ROOT/packages/nexus/client/assets/CC0-ASSETS.md" ]]; then
    install -m 0644 "$REPO_ROOT/packages/nexus/client/assets/CC0-ASSETS.md" "$BUNDLE_DIR/assets/CC0-ASSETS.md"
fi

cat > "$BUNDLE_DIR/nexus-desktop" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

# Resolve the real bundle directory even when invoked through a symlink
# (e.g. ~/.local/bin/nexus-desktop -> ~/.local/share/nexus-desktop/nexus-desktop).
SOURCE="${BASH_SOURCE[0]}"
while [[ -L "$SOURCE" ]]; do
    DIR="$(cd -P "$(dirname "$SOURCE")" && pwd)"
    TARGET="$(readlink "$SOURCE")"
    if [[ "$TARGET" == /* ]]; then
        SOURCE="$TARGET"
    else
        SOURCE="$DIR/$TARGET"
    fi
done
BUNDLE_DIR="$(cd -P "$(dirname "$SOURCE")" && pwd)"

exec "$BUNDLE_DIR/nexus-desktop-gl" "$@"
EOF
chmod 0755 "$BUNDLE_DIR/nexus-desktop"

cat > "$BUNDLE_DIR/nexus.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Version=1.0
Name=Nexus Desktop
GenericName=3D Metaverse Client
Comment=GPU-accelerated Native Desktop 3D Metaverse client (OpenGL 3.3 / OpenXR / VRM / Always-On MCP)
Exec=nexus-desktop
Terminal=false
Categories=Game;Network;Graphics;3DGraphics;
Keywords=nexus;metaverse;3d;vrm;vr;openxr;glorious;
StartupNotify=true
EOF
chmod 0644 "$BUNDLE_DIR/nexus.desktop"

cat > "$BUNDLE_DIR/README.txt" <<'EOF'
Nexus Desktop (Linux x86_64 Standalone Bundle)
==============================================

Quick Start
-----------
Run from any directory:
  ./nexus-desktop

Bundled Contents
----------------
  nexus-desktop        Relocatable launcher script (safe to symlink into PATH)
  nexus-desktop-gl     Native GPU executable (SDL2 + OpenGL 3.3 Core)
  assets/vita.vrm      Default CC0 1.0 VRM avatar (Vita)
  assets/shino.vrm     CC0 1.0 VRM avatar (Sendagaya Shino)
  assets/kai.vrm       CC0 1.0 VRM avatar (Kai)
  nexus.desktop        FreeDesktop launcher entry

Common CLI Flags
----------------
  --room <slug>        Join or host a room slug (default: sanctuary-01)
  --relay <url>        Connect via a specific Iroh relay URL
  --host <hex>         Dial a specific peer host endpoint ID
  --vrm <path.vrm>     Load a custom local VRM 0.x / 1.0 avatar
  --offline            Run strictly offline (no relay connections)
  --mute               Disable audio output and microphone capture

Persistence & MCP
-----------------
  World snapshots:     $XDG_DATA_HOME/nexus/worlds/<room>.nxdb
                       (fallback: ~/.local/share/nexus/worlds/<room>.nxdb)
  Identity seed:       $XDG_DATA_HOME/nexus/identity.seed
  Always-on MCP API:   http://127.0.0.1:7331/mcp (JSON-RPC 2.0 over HTTP)

Runtime Dependencies
--------------------
  libSDL2, OpenGL (libGL), OpenSSL (libssl/libcrypto), libcurl
  (plus libopenxr_loader and libX11 if built with --openxr)
EOF
chmod 0644 "$BUNDLE_DIR/README.txt"

echo "=== [3/3] Bundle ready: $BUNDLE_DIR ==="

if [[ "$DO_TARBALL" -eq 1 ]]; then
    TARBALL_OUT="${TARBALL_PATH:-$(dirname "$BUNDLE_DIR")/${ARCHIVE_NAME}.tar.gz}"
    mkdir -p "$(dirname "$TARBALL_OUT")"
    mkdir -p "$BUILD_TMP/stage"
    cp -a "$BUNDLE_DIR" "$BUILD_TMP/stage/$ARCHIVE_NAME"
    tar -C "$BUILD_TMP/stage" -czf "$TARBALL_OUT" "$ARCHIVE_NAME"
    echo "Created relocatable tarball: $TARBALL_OUT ($(du -h "$TARBALL_OUT" | cut -f1))"
fi

if [[ "$DO_INSTALL" -eq 1 ]]; then
    INSTALL_SHARE="${HOME}/.local/share/nexus-desktop"
    INSTALL_BIN="${HOME}/.local/bin"
    INSTALL_APPS="${HOME}/.local/share/applications"

    mkdir -p "$INSTALL_SHARE" "$INSTALL_BIN" "$INSTALL_APPS"
    rm -rf "$INSTALL_SHARE/assets"
    cp -a "$BUNDLE_DIR/." "$INSTALL_SHARE/"
    ln -sfn "$INSTALL_SHARE/nexus-desktop" "$INSTALL_BIN/nexus-desktop"

    sed "s|^Exec=.*|Exec=${INSTALL_BIN}/nexus-desktop|" \
        "$BUNDLE_DIR/nexus.desktop" > "$INSTALL_APPS/nexus.desktop"
    chmod 0644 "$INSTALL_APPS/nexus.desktop"

    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$INSTALL_APPS" >/dev/null 2>&1 || true
    fi

    echo "Installed Nexus Desktop:"
    echo "  Bundle:  $INSTALL_SHARE"
    echo "  Symlink: $INSTALL_BIN/nexus-desktop -> $INSTALL_SHARE/nexus-desktop"
    echo "  Desktop: $INSTALL_APPS/nexus.desktop"
fi
