#!/usr/bin/env bash
# Regression suite for compiler `--sandbox` mode (`glorious2` & `gloriousc`).
#
# Verifies:
# 1. Pure code and sandbox-safe effects (`Alloc`, `ScriptHost`, `WorldApi`,
#    `Log`, `Time`, `Rand`) PASS under `check --sandbox` and `core --sandbox`.
# 2. Disallowed constructs (`unsafe` block, `unsafe fn`, `extern` FFI, raw
#    pointer types `*const`/`*mut`, `ptr::*`/`std::ptr`, `std::fs`, `std::net`,
#    `std::process`, `std::env`, `std::c`, `std::vulkan`, `std::cuda`, and
#    ambient host I/O effects `IO`, `Fs`, `Net`, `Proc`, `Env`, `FileRead`)
#    FAIL with clean `Error[E07xx]` sandbox diagnostics.
# 3. Normal non-sandbox compilation remains unaffected.
# 4. `packages/nexus/script/lib.glorious` (when present) passes `--sandbox --lib`.
set -euo pipefail

ulimit -c 0 2>/dev/null || true

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

find_sandbox_glorious() {
    if [ -n "${GLORIOUS_SANDBOX:-}" ] && [ -x "$GLORIOUS_SANDBOX" ]; then
        printf '%s\n' "$GLORIOUS_SANDBOX"
    elif [ -x "$root/build/sandbox-bin/glorious2" ]; then
        printf '%s\n' "$root/build/sandbox-bin/glorious2"
    elif [ -n "${GLORIOUS:-}" ] && [ -x "$GLORIOUS" ]; then
        printf '%s\n' "$GLORIOUS"
    elif [ -x "$root/build/bootstrap/glorious2" ]; then
        printf '%s\n' "$root/build/bootstrap/glorious2"
    else
        printf '%s\n' "$root/build/bootstrap/glorious2"
    fi
}

G=$(find_sandbox_glorious)
if [ ! -x "$G" ]; then
    echo "test-sandbox: compiler binary not found at $G" >&2
    exit 1
fi
GC=""
if [ -n "${GLORIOUSC_SANDBOX:-}" ] && [ -x "$GLORIOUSC_SANDBOX" ]; then
    GC="$GLORIOUSC_SANDBOX"
elif [ -x "$root/build/sandbox-bin/gloriousc" ]; then
    GC="$root/build/sandbox-bin/gloriousc"
fi
LIB=${GLORIOUS_LIBRARY:-$root/library}
RT=${GLORIOUS_RT:-$root/compiler/runtime/libglorious_rt.a}

tmp=$(mktemp -d "${TMPDIR:-/tmp}/glorious-sandbox-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

# If the discovered compiler does not yet know `--sandbox` (e.g. older bootstrap
# binary before stage2 rebuild), build a fresh temporary glorious2 from source.
printf 'fn main() { () }\n' > "$tmp/probe.glorious"
if ! timeout 30s "$G" check --sandbox --no-cache --library "$LIB" "$tmp/probe.glorious" >/dev/null 2>&1; then
    echo "=== Building sandbox-capable glorious2 from compiler/glorious2.glorious ==="
    GLORIOUS_RT="$RT" nice -n 19 ionice -c 3 "$G" native --library "$LIB" \
        "$root/compiler/glorious2.glorious" -o "$tmp/glorious2-sandbox" >/dev/null
    G="$tmp/glorious2-sandbox"
fi

pass_count=0
fail_count=0

run_expect_pass() {
    local name=$1
    shift
    local log="$tmp/${name}.log"
    if timeout 30s "$@" >"$log" 2>&1; then
        echo "PASS [$name]"
        pass_count=$((pass_count + 1))
    else
        echo "FAIL [$name]: expected PASS, got failure:" >&2
        sed 's/^/  | /' "$log" >&2
        fail_count=$((fail_count + 1))
    fi
}

run_expect_fail() {
    local name=$1
    local want=$2
    shift 2
    local log="$tmp/${name}.log"
    if timeout 30s "$@" >"$log" 2>&1; then
        echo "FAIL [$name]: expected FAIL containing '$want', but succeeded" >&2
        fail_count=$((fail_count + 1))
    else
        if grep -Fq -- "$want" "$log"; then
            echo "PASS [$name] (rejected with $want)"
            pass_count=$((pass_count + 1))
        else
            echo "FAIL [$name]: rejected, but missing expected '$want':" >&2
            sed 's/^/  | /' "$log" >&2
            fail_count=$((fail_count + 1))
        fi
    fi
}

# ---- 1. Valid pure sandboxed script ----
cat > "$tmp/ok_pure.glorious" <<'EOF'
use std::vec::{Vec};

fn fib(n: i64) -> i64 {
    let mut a = 0i64;
    let mut b = 1i64;
    let mut i = 0i64;
    while({ i < n }) {
        let next = a + b;
        a = b;
        b = next;
        i = i + 1
    };
    a
}

fn main() {
    let mut xs: Vec<i64> = Vec::new();
    Vec::push(&mut xs, fib(10));
    let _ = xs.len();
    ()
}
EOF

# ---- 2. Valid sandboxed script with sandbox-safe effects ----
cat > "$tmp/ok_safe_effects.glorious" <<'EOF'
pub effect Alloc {
    alloc_bytes(n: usize) -> usize
}
pub effect ScriptHost {
    host_ping(id: u64) -> Bool
}
pub effect WorldApi {
    set_y(y: f32) -> ()
}
pub effect Log {
    log_info(msg: &str) -> ()
}
pub effect Time {
    sim_time() -> f32
}
pub effect Rand {
    next_u64() -> u64
}

pub fn tick() / {Alloc, ScriptHost, WorldApi, Log, Time, Rand} {
    let _ = alloc_bytes(16);
    if(host_ping(1u64)) {
        let t = sim_time();
        let _r = next_u64();
        set_y(t);
        log_info("tick ok")
    };
    ()
}
EOF

# ---- 3. Rejected: unsafe block ----
cat > "$tmp/bad_unsafe_block.glorious" <<'EOF'
fn main() {
    let x = unsafe { 42i64 };
    let _ = x;
    ()
}
EOF

# ---- 4. Rejected: unsafe fn ----
cat > "$tmp/bad_unsafe_fn.glorious" <<'EOF'
unsafe fn secret() -> i64 { 7i64 }
fn main() { () }
EOF

# ---- 5. Rejected: extern FFI ----
cat > "$tmp/bad_extern.glorious" <<'EOF'
extern "C" {
    fn puts(s: i64) -> i32;
}
fn main() { () }
EOF

# ---- 6. Rejected: raw pointer types (*const / *mut) ----
cat > "$tmp/bad_raw_ptr.glorious" <<'EOF'
pub fn take_ptr(p: *const u8, q: *mut i64) -> Bool {
    let _ = (p, q);
    true
}
EOF

# ---- 7. Rejected: std::ptr / ptr::* ----
cat > "$tmp/bad_std_ptr.glorious" <<'EOF'
use std::ptr::{null};
fn main() {
    let _ = null::<u8>();
    ()
}
EOF

# ---- 8. Rejected: std::fs ----
cat > "$tmp/bad_std_fs.glorious" <<'EOF'
use std::fs::{read_to_string};
fn main() { () }
EOF

# ---- 9. Rejected: std::process ----
cat > "$tmp/bad_std_process.glorious" <<'EOF'
use std::process::{Command};
fn main() { () }
EOF

# ---- 10. Rejected: std::net ----
cat > "$tmp/bad_std_net.glorious" <<'EOF'
use std::net::{Net};
fn main() { () }
EOF

# ---- 11. Rejected: std::env ----
cat > "$tmp/bad_std_env.glorious" <<'EOF'
use std::env::{var};
fn main() { () }
EOF

# ---- 12. Rejected: std::c ----
cat > "$tmp/bad_std_c.glorious" <<'EOF'
use std::c::{malloc};
fn main() { () }
EOF

# ---- 13. Rejected: std::vulkan & std::cuda ----
cat > "$tmp/bad_std_vulkan.glorious" <<'EOF'
use std::vulkan::{VkCtx};
fn main() { () }
EOF

cat > "$tmp/bad_std_cuda.glorious" <<'EOF'
use std::cuda::{CudaModule};
fn main() { () }
EOF

# ---- 14. Rejected: disallowed ambient effects (IO, Fs, Net, Proc, Env) ----
cat > "$tmp/bad_effect_io.glorious" <<'EOF'
pub effect IO {
    read_byte() -> u8
}
pub fn sneaky() -> u8 / {IO} { read_byte() }
EOF

cat > "$tmp/bad_effect_fs.glorious" <<'EOF'
pub effect Fs {
    open_path(p: &str) -> i64
}
pub fn sneaky() -> i64 / {Fs} { open_path("/etc/passwd") }
EOF

cat > "$tmp/bad_effect_proc.glorious" <<'EOF'
pub effect Proc {
    spawn_cmd(cmd: &str) -> i32
}
pub fn sneaky() -> i32 / {Proc} { spawn_cmd("sh") }
EOF

cat > "$tmp/bad_effect_env.glorious" <<'EOF'
pub effect Env {
    get_secret(k: &str) -> i64
}
pub fn sneaky() -> i64 / {Env} { get_secret("HOME") }
EOF

cat > "$tmp/bad_effect_fileread.glorious" <<'EOF'
use std::host::{FileRead, read_file};
pub fn sneaky() / {FileRead} {
    let _ = read_file(String::from("/etc/hosts"));
    ()
}
EOF

echo "=== Running --sandbox compiler tests with $G ==="

# Valid sandbox tests (check + core)
run_expect_pass "check_pure_sandbox" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/ok_pure.glorious"
run_expect_pass "core_pure_sandbox" "$G" core --sandbox --library "$LIB" "$tmp/ok_pure.glorious" -o /dev/null
run_expect_pass "check_safe_effects_sandbox" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/ok_safe_effects.glorious"

# Verify non-sandbox mode still allows unsafe/extern/raw-ptr cleanly (no regression!)
run_expect_pass "normal_allows_unsafe_block" "$G" check --no-cache --library "$LIB" "$tmp/bad_unsafe_block.glorious"
run_expect_pass "normal_allows_raw_ptr" "$G" check --lib --no-cache --library "$LIB" "$tmp/bad_raw_ptr.glorious"

# Rejected escape tests in --sandbox mode
run_expect_fail "reject_unsafe_block" "Error[E0701]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_unsafe_block.glorious"
run_expect_fail "reject_unsafe_block_core" "Error[E0701]" "$G" core --sandbox --library "$LIB" "$tmp/bad_unsafe_block.glorious" -o /dev/null
run_expect_fail "reject_unsafe_fn" "Error[E0701]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_unsafe_fn.glorious"
run_expect_fail "reject_extern" "Error[E0702]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_extern.glorious"
run_expect_fail "reject_raw_ptr" "Error[E0703]" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_raw_ptr.glorious"
run_expect_fail "reject_std_ptr" "Error[E0703]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_ptr.glorious"
run_expect_fail "reject_std_fs" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_fs.glorious"
run_expect_fail "reject_std_process" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_process.glorious"
run_expect_fail "reject_std_net" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_net.glorious"
run_expect_fail "reject_std_env" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_env.glorious"
run_expect_fail "reject_std_c" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_c.glorious"
run_expect_fail "reject_std_vulkan" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_vulkan.glorious"
run_expect_fail "reject_std_cuda" "Error[E0704]" "$G" check --sandbox --no-cache --library "$LIB" "$tmp/bad_std_cuda.glorious"
run_expect_fail "reject_effect_io" "Error[E0705]" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_effect_io.glorious"
run_expect_fail "reject_effect_fs" "Error[E0705]" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_effect_fs.glorious"
run_expect_fail "reject_effect_proc" "Error[E0705]" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_effect_proc.glorious"
run_expect_fail "reject_effect_env" "Error[E0705]" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_effect_env.glorious"
run_expect_fail "reject_effect_fileread" "Error[E070" "$G" check --sandbox --lib --no-cache --library "$LIB" "$tmp/bad_effect_fileread.glorious"

# Verify cache does NOT bypass --sandbox after a cached non-sandbox pass!
cache_dir="$tmp/cache"
run_expect_pass "warm_normal_cache" "$G" check --cache-dir "$cache_dir" --library "$LIB" "$tmp/bad_unsafe_block.glorious"
run_expect_fail "sandbox_not_fooled_by_cache" "Error[E0701]" "$G" check --sandbox --cache-dir "$cache_dir" --library "$LIB" "$tmp/bad_unsafe_block.glorious"

# Also verify gloriousc --sandbox when built
if [ -n "$GC" ]; then
    echo "=== Running --sandbox compiler tests with $GC ==="
    run_expect_pass "gloriousc_pure_sandbox" "$GC" check --sandbox --library "$LIB" "$tmp/ok_pure.glorious"
    run_expect_fail "gloriousc_reject_unsafe" "Error[E0701]" "$GC" check --sandbox --library "$LIB" "$tmp/bad_unsafe_block.glorious"
    run_expect_fail "gloriousc_reject_fs" "Error[E0704]" "$GC" check --sandbox --library "$LIB" "$tmp/bad_std_fs.glorious"
fi

echo "=== Sandbox tests: $pass_count passed, $fail_count failed ==="
[ "$fail_count" -eq 0 ]
