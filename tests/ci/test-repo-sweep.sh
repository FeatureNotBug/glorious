#!/usr/bin/env bash
# Repo-wide compile/typecheck sweep (`tests/ci/test-repo-sweep.sh`).
#
# Verifies that EVERY demo, example, book program, website micro-demo,
# first-party package, Covey suite, app, tool, compiler entrypoint, and runtime
# compiles/typechecks cleanly against the current compiler & standard library.
#
# STRICTLY CPU-ONLY: never executes GPU binaries.
# Runs `glorious2 check` in parallel with a shared warm front-end cache so it is
# fast enough for both CI and the git `pre-push` hook.
set -euo pipefail

ulimit -c 0 2>/dev/null || true

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

find_glorious() {
    if [ -n "${GLORIOUS_BIN:-}" ] && [ -x "$GLORIOUS_BIN" ]; then
        printf '%s\n' "$GLORIOUS_BIN"
    elif [ -n "${GLORIOUS:-}" ] && [ -x "$GLORIOUS" ]; then
        printf '%s\n' "$GLORIOUS"
    elif [ -x "$root/build/bootstrap/glorious2" ]; then
        printf '%s\n' "$root/build/bootstrap/glorious2"
    elif [ -x "$root/build/glorious2" ]; then
        printf '%s\n' "$root/build/glorious2"
    elif command -v glorious2 >/dev/null 2>&1; then
        command -v glorious2
    else
        printf '%s\n' "$root/build/bootstrap/glorious2"
    fi
}

G=$(find_glorious)
if [ ! -x "$G" ]; then
    echo "test-repo-sweep: compiler not found at $G (run bootstrap or set GLORIOUS=...)" >&2
    exit 1
fi
LIB=${GLORIOUS_LIBRARY:-$root/library}
RT=${GLORIOUS_RT:-$root/compiler/runtime/libglorious_rt.a}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 8)}

# Warm the shared front-end cache once before fanning out in parallel so workers
# never race writing the initial prelude/std cache.
cache_dir=${GLORIOUS_SWEEP_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/glorious-sweep}
mkdir -p "$cache_dir"
export XDG_CACHE_HOME="$cache_dir"
export GLORIOUS_CACHE_DIR="$cache_dir"
export GLORIOUS="$G"
export GLORIOUS_LIBRARY="$LIB"
export GLORIOUS_RT="$RT"

work=$(mktemp -d "${TMPDIR:-/tmp}/glorious-repo-sweep.XXXXXX")
trap 'rm -rf "$work"' EXIT

cat > "$work/warm.glorious" <<'EOF'
fn main() { () }
EOF
"$G" check "$work/warm.glorious" --library "$LIB" >/dev/null 2>&1 || true

# Build/reuse cached glorious-build for Glorious.toml packages.
ensure_glorious_build() {
    if [ -n "${GLORIOUS_BUILD:-}" ] && [ -x "$GLORIOUS_BUILD" ]; then
        printf '%s\n' "$GLORIOUS_BUILD"
        return 0
    fi
    local tool_cache="${XDG_CACHE_HOME:-$HOME/.cache}/glorious-tools"
    mkdir -p "$tool_cache"
    local stage1
    stage1=$(stat -L -c '%s-%Y' "$G" 2>/dev/null || stat -L -f '%z-%m' "$G" 2>/dev/null || true)
    [ -n "$stage1" ] || stage1=none
    local key
    local f
    key=$( {
        printf '%s %s\n' "$G" "$stage1"
        while IFS= read -r f; do
            cat "$f"
        done < <(find "$root/packages/tools/build" -name '*.glorious' -not -path '*/test/*' | LC_ALL=C sort)
    } | sha256sum | cut -c 1-16 )
    local gb="$tool_cache/glorious-build-$key"
    if [ ! -x "$gb" ]; then
        rm -f "$tool_cache"/glorious-build-*
        if ! "$G" native "$root/packages/tools/build/build.glorious" -o "$gb.part" --library "$LIB" >"$work/gb.log" 2>&1; then
            echo "FAIL: could not build glorious-build:" >&2
            cat "$work/gb.log" >&2
            rm -f "$gb.part"
            return 1
        fi
        mv "$gb.part" "$gb"
    fi
    printf '%s\n' "$gb"
}

GB=$(ensure_glorious_build)
export GB

# Build a worker script invoked by xargs -P.
# Each task line has TAB-separated fields:
#   KIND \t PATH \t EXTRA
# Kinds:
#   check        - `glorious2 check PATH` must exit 0
#   core         - `glorious2 core PATH -o /dev/null` must exit 0 (front-end + direct lowering)
#   check_lib    - `glorious2 check PATH --lib` must exit 0
#   check_fail   - `glorious2 check PATH` must exit non-zero (optional EXTRA substring)
#   pkg          - `glorious-build --manifest-path DIR check` + `core` lowering on laid-out bins
#   patch_tool   - core-lower packages/tools/patch via driver symlink workspace
cat > "$work/worker.sh" <<'WORKER'
#!/usr/bin/env bash
set -u
line=$1
kind=$(printf '%s' "$line" | cut -f1)
target=$(printf '%s' "$line" | cut -f2)
extra=$(printf '%s' "$line" | cut -f3-)
out_dir="$WORK_DIR/results"
id=$(printf '%s|%s' "$kind" "$target" | sha256sum | cut -c 1-16)
log="$out_dir/$id.log"

case "$kind" in
    check)
        if "$GLORIOUS" check "$ROOT_DIR/$target" --library "$GLORIOUS_LIBRARY" >"$log" 2>&1; then
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        ;;
    core)
        if "$GLORIOUS" core "$ROOT_DIR/$target" --library "$GLORIOUS_LIBRARY" -o /dev/null >"$log" 2>&1; then
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        ;;
    check_lib)
        if "$GLORIOUS" check "$ROOT_DIR/$target" --lib --library "$GLORIOUS_LIBRARY" >"$log" 2>&1; then
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        ;;
    check_fail)
        if "$GLORIOUS" check "$ROOT_DIR/$target" --library "$GLORIOUS_LIBRARY" >"$log" 2>&1; then
            printf 'expected failure, but check succeeded\n' > "$log"
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            if [ -n "$extra" ] && ! grep -Fq -- "$extra" "$log"; then
                printf '\n--- expected error containing: %s ---\n' "$extra" >> "$log"
                printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
            else
                printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
            fi
        fi
        ;;
    check_fail_core)
        if "$GLORIOUS" core "$ROOT_DIR/$target" --library "$GLORIOUS_LIBRARY" -o /dev/null >"$log" 2>&1; then
            printf 'expected failure, but core lowering succeeded\n' > "$log"
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        ;;
    pkg)
        tdir="$WORK_DIR/pkg-target/$id"
        mkdir -p "$tdir"
        had_lock=0
        if [ -f "$ROOT_DIR/$target/Glorious.lock" ]; then
            had_lock=1
        fi
        pkg_ok=1
        if ! "$GB" --manifest-path "$ROOT_DIR/$target" --target-dir "$tdir" check >"$log" 2>&1; then
            pkg_ok=0
        else
            for m in "$tdir"/src/*/main.glorious; do
                [ -f "$m" ] || continue
                if grep -qE '^(pub )?fn main\(' "$m"; then
                    if ! "$GLORIOUS" core "$m" --library "$GLORIOUS_LIBRARY" -o /dev/null >>"$log" 2>&1; then
                        pkg_ok=0
                        break
                    fi
                fi
            done
        fi
        if [ "$pkg_ok" -eq 1 ]; then
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        if [ "$had_lock" -eq 0 ]; then
            rm -f "$ROOT_DIR/$target/Glorious.lock"
        fi
        ;;
    patch_tool)
        pdir="$WORK_DIR/patch-check"
        mkdir -p "$pdir"
        ln -sf "$ROOT_DIR/compiler/front" "$pdir/front"
        ln -sf "$ROOT_DIR/compiler/stage2" "$pdir/stage2"
        ln -sf "$ROOT_DIR/packages/tools/patch" "$pdir/patch"
        cat > "$pdir/driver.glorious" <<'EOF'
pub mod front;
pub mod stage2;
pub mod patch;
fn main() { patch::run_cli() }
EOF
        if "$GLORIOUS" core "$pdir/driver.glorious" --library "$GLORIOUS_LIBRARY" -o /dev/null >"$log" 2>&1; then
            printf 'PASS\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        else
            printf 'FAIL\t%s\t%s\n' "$kind" "$target" > "$out_dir/$id.status"
        fi
        ;;
esac
WORKER
chmod +x "$work/worker.sh"
mkdir -p "$work/results" "$work/pkg-target"

tasks="$work/tasks.tsv"
: > "$tasks"

add_task() {
    printf '%s\t%s\t%s\n' "$1" "$2" "${3:-}" >> "$tasks"
}

# 1. Compiler & Runtime
add_task check "compiler/glorious2.glorious"
add_task check "compiler/gloriousc.glorious"
add_task check_lib "compiler/runtime/rt.glorious"

# 2. All Glorious.toml packages (tools, std ecosystem packages, Covey crates)
while IFS= read -r manifest; do
    dir=$(dirname "$manifest")
    case "$dir" in
        */test|*/test/*|*/tests|*/tests/*|packages/tools/patch|packages/tools/gpu_inspect)
            continue
            ;;
    esac
    add_task pkg "$dir"
done < <(find packages -maxdepth 3 -name "Glorious.toml" | sort)

# Patch tool uses compiler/{front,stage2} driver wiring; gpu_inspect builds standalone
add_task patch_tool "packages/tools/patch"
add_task core "packages/tools/gpu_inspect/main.glorious"

# 3. Standalone tools, apps, and package test entrypoints (core-lowered to catch direct/E0503 bugs)
add_task core "packages/tools/bindgen/main.glorious"
add_task core "packages/apps/glorious_grep/main.glorious"
add_task core "packages/apps/glorious_kv/main.glorious"
add_task core "packages/apps/glorious_render/main.glorious"
add_task check_lib "packages/apps/glorious_render/gpu_kernel.glorious"
for f in \
    packages/cli/tests.glorious \
    packages/db/tests.glorious \
    packages/http/tests.glorious \
    packages/http/https_tests.glorious \
    packages/http/ws_h2_tests.glorious \
    packages/iroh/test_all.glorious \
    packages/regex/tests.glorious \
    packages/serde/tests.glorious \
    packages/covey/window/tests.glorious \
    packages/covey/ui/tests.glorious; do
    [ -f "$root/$f" ] && add_task core "$f"
done
[ -f "$root/packages/covey/ui/android_demo.glorious" ] && add_task check_lib "packages/covey/ui/android_demo.glorious"

# 4. All packages/examples/ (both top-level and nested directory examples)
for f in packages/examples/*.glorious; do
    [ -f "$root/$f" ] && add_task check "$f"
done
[ -f "$root/packages/examples/account/account.glorious" ] && add_task check_lib "packages/examples/account/account.glorious"

# 5. All packages/covey/*.glorious (positive & negative compile-time safety examples)
# Note: `refused_self`, `refused_cycle`, `refused_cycle2`, `refused_requirement` are
# runtime-abort tests (must compile cleanly); `refused_task_remote`, `refused_uninstalled`,
# and `ui_*.glorious` with `// error containing:` are compile-time rejections.
for f in packages/covey/*.glorious; do
    [ -f "$root/$f" ] || continue
    case "$(basename "$f")" in
        refused_self.glorious|refused_cycle.glorious|refused_cycle2.glorious|refused_requirement.glorious)
            add_task check "$f"
            continue
            ;;
    esac
    err_want=$(awk '!/^\/\// { exit }
        /^\/\/ expect:/ { found = 1; next }
        found && /^\/\/ error containing: / { sub(/^\/\/ error containing: /, ""); print; exit }' "$root/$f")
    if [ -n "$err_want" ]; then
        add_task check_fail "$f" "$err_want"
    else
        add_task check "$f"
    fi
done

# 6. All website micro-demos (docs/site/micro/*.glorious)
# Use `core` lowering for `*_broken.glorious` so both front-end and `comptime_assert` errors are caught.
for f in docs/site/micro/*.glorious; do
    [ -f "$root/$f" ] || continue
    case "$f" in
        *_broken.glorious)
            add_task check_fail_core "$f" ""
            ;;
        *)
            add_task check "$f"
            ;;
    esac
done

# 7. All Glorious Book example programs (docs/book/examples/*.glorious)
for f in docs/book/examples/*.glorious; do
    [ -f "$root/$f" ] || continue
    if grep -qE '^(pub )?fn main\(' "$root/$f"; then
        add_task check "$f"
    else
        add_task check_lib "$f"
    fi
done

# 8. All website interactive playground demos & browser compiler (`docs/site/`)
for f in docs/site/examples/*/*/main.glorious docs/site/compiler/glorious_web.glorious; do
    [ -f "$root/$f" ] || continue
    if grep -qE '^(pub )?fn main\(' "$root/$f"; then
        add_task check "$f"
    else
        add_task check_lib "$f"
    fi
done

# 9. Standalone test suites, benchmarks, formal, GPU (CPU-only check), x86, C ABI, Android APK
for f in \
    tests/ci/examples/*.glorious \
    tests/bench/*.glorious \
    tests/bench/workloads/*.glorious \
    tests/formal/*.glorious \
    tests/gpu/*.glorious \
    tests/x86/*.glorious \
    tests/c/*.glorious \
    tests/android/*/*.glorious; do
    [ -f "$root/$f" ] || continue
    if grep -qE '^(pub )?fn main\(' "$root/$f"; then
        add_task check "$f"
    else
        add_task check_lib "$f"
    fi
done

total=$(wc -l < "$tasks")
echo "=== Repo-wide compile sweep: checking $total target(s) with $JOBS worker(s) ==="
t0=$(date +%s)

export WORK_DIR="$work"
export ROOT_DIR="$root"
xargs -P "$JOBS" -d '\n' -n 1 "$work/worker.sh" < "$tasks"

passed=0
failed=0
for sf in "$work"/results/*.status; do
    [ -f "$sf" ] || continue
    status=$(cut -f1 "$sf")
    kind=$(cut -f2 "$sf")
    target=$(cut -f3 "$sf")
    if [ "$status" = "PASS" ]; then
        passed=$((passed + 1))
    else
        failed=$((failed + 1))
        id=$(basename "$sf" .status)
        echo "FAIL [$kind] $target" >&2
        sed 's/^/  | /' "$work/results/$id.log" >&2
    fi
done

t1=$(date +%s)
elapsed=$((t1 - t0))
echo "=== Repo-wide compile sweep: $passed/$total passed, $failed failed (${elapsed}s) ==="
[ "$failed" -eq 0 ]
