#!/bin/sh
# End-to-end verification of the ABI-3 Compatible Glorious Bytecode Backend
# (`glorious2 bytecode --sandbox`) + Fuel-Metered Register VM (`gbc-run`).
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
g2="$root/build/bootstrap/glorious2"
gb="$root/build/bootstrap/glorious-build"
tmp=$(mktemp -d /tmp/glorious-gbc-test.XXXXXX)
trap 'rm -rf "$tmp"' EXIT

echo "=== [1/5] Building gbc-run VM binary ==="
"$gb" --manifest-path "$root/packages/nexus/script" build --bin gbc-run
runner=$(find "$root/packages/nexus/script/target" -type f -name gbc-run | head -n 1)
if [ -z "$runner" ]; then
    echo "FAIL: gbc-run binary not found"
    exit 1
fi

echo "=== [2/5] Compiling & running real Glorious (structs + enums + match + recursion + floats) ==="
cat > "$tmp/full_glorious.glorious" <<'EOF'
struct Vec3Like {
    x: f32,
    y: f32,
    z: f32
}

enum Op {
    Add(i64),
    Mul(i64)
}

fn fib(n: i64) -> i64 {
    if(n <= 1i64) { n } else { fib(n - 1i64) + fib(n - 2i64) }
}

fn apply_op(acc: i64, op: Op) -> i64 {
    match(op) {
        Op::Add(k) => acc + k,
        Op::Mul(k) => acc * k
    }
}

#[export_name = "run_test"]
pub extern "C" fn run_test() -> i64 {
    let v = Vec3Like { x: 3.0f32, y: 4.0f32, z: 5.0f32 };
    let dot = (v.x * v.x + v.y * v.y + v.z * v.z) as i64; // 50
    let f10 = fib(10i64); // 55
    let mut sum = 0i64;
    for(1i64..6i64) { i => sum = sum + i; }; // 15
    let r = apply_op(dot + f10 + sum, Op::Mul(2i64)); // (50 + 55 + 15) * 2 = 240
    apply_op(r, Op::Add(7i64)) // 247
}

fn main() {}
EOF
"$g2" bytecode "$tmp/full_glorious.glorious" --sandbox -o "$tmp/full_glorious.gbc"
out1=$("$runner" "$tmp/full_glorious.gbc" run_test)
echo "  -> $out1"
case "$out1" in
    *"STATUS=OK VALUE=247 "*) ;;
    *) echo "FAIL: expected STATUS=OK VALUE=247, got: $out1"; exit 1 ;;
esac

echo "=== [3/5] Compiling & running zero-marshaling ABI-3 NexusDb interop ==="
cat > "$tmp/db_interop.glorious" <<'EOF'
struct RawVec3 {
    x: f32,
    y: f32,
    z: f32
}

extern "C" {
    fn nexus_db_spawn_row(tptr: *mut u8, tlen: usize) -> u64;
    fn nexus_db_set_f32(tptr: *mut u8, tlen: usize, r: u64, cptr: *mut u8, clen: usize, v: f32) -> u64;
    fn nexus_db_get_f32(tptr: *mut u8, tlen: usize, r: u64, cptr: *mut u8, clen: usize) -> f32;
    fn nexus_db_set_vec3(tptr: *mut u8, tlen: usize, r: u64, cptr: *mut u8, clen: usize, vptr: *mut f32) -> u64;
    fn nexus_db_get_vec3(tptr: *mut u8, tlen: usize, r: u64, cptr: *mut u8, clen: usize, out: *mut f32) -> u64;
    fn nexus_db_reparent(child: u64, parent: u64) -> u64;
}

#[export_name = "run_db"]
pub extern "C" fn run_db() -> i64 {
    let bt = String::into_bytes(String::from("DynamicBody"));
    let pc = String::into_bytes(String::from("pos"));
    let lt = String::into_bytes(String::from("PointLight"));
    let ic = String::into_bytes(String::from("intensity"));
    let b_ref = unsafe { nexus_db_spawn_row(Vec::as_mut_ptr(&bt), bt.len()) };
    let l_ref = unsafe { nexus_db_spawn_row(Vec::as_mut_ptr(&lt), lt.len()) };
    let in_v = Vec::from_array([12.5f32, 3.0f32, -4.0f32]);
    let _ = unsafe { nexus_db_set_vec3(Vec::as_mut_ptr(&bt), bt.len(), b_ref, Vec::as_mut_ptr(&pc), pc.len(), Vec::as_mut_ptr(&in_v)) };
    let out_v = Vec::from_array([0.0f32, 0.0f32, 0.0f32]);
    let _ = unsafe { nexus_db_get_vec3(Vec::as_mut_ptr(&bt), bt.len(), b_ref, Vec::as_mut_ptr(&pc), pc.len(), Vec::as_mut_ptr(&out_v)) };
    let _ = unsafe { nexus_db_set_f32(Vec::as_mut_ptr(&lt), lt.len(), l_ref, Vec::as_mut_ptr(&ic), ic.len(), 7.25f32) };
    let read_i = unsafe { nexus_db_get_f32(Vec::as_mut_ptr(&lt), lt.len(), l_ref, Vec::as_mut_ptr(&ic), ic.len()) };
    let _ = unsafe { nexus_db_reparent(l_ref, b_ref) };
    ((out_v[0] + out_v[1] + read_i) * 100.0f32) as i64 // (12.5 + 3.0 + 7.25) * 100 = 2275
}

fn main() {}
EOF
"$g2" bytecode "$tmp/db_interop.glorious" -o "$tmp/db_interop.gbc"
out2=$("$runner" "$tmp/db_interop.gbc" run_db)
echo "  -> $out2"
case "$out2" in
    *"STATUS=OK VALUE=2275 "*"BODIES=1 LIGHTS=1 BODY_X100=1250 LIGHT_I100=725 MOVE_NODES=2"*) ;;
    *) echo "FAIL: expected zero-marshaling NexusDb interop match, got: $out2"; exit 1 ;;
esac

echo "=== [4/5] Verifying fuel exhaustion trap on infinite loop ==="
cat > "$tmp/inf_loop.glorious" <<'EOF'
#[export_name = "spin"]
pub extern "C" fn spin() -> i64 {
    let mut x = 0i64;
    while({ true }) {
        x = x + 1i64;
    };
    x
}
fn main() {}
EOF
"$g2" bytecode "$tmp/inf_loop.glorious" --sandbox -o "$tmp/inf_loop.gbc"
out3=$("$runner" "$tmp/inf_loop.gbc" spin 2000)
echo "  -> $out3"
case "$out3" in
    *"STATUS=FUEL_EXHAUSTED "*"FUEL=2000 "*) ;;
    *) echo "FAIL: expected STATUS=FUEL_EXHAUSTED FUEL=2000, got: $out3"; exit 1 ;;
esac

echo "=== [5/5] Verifying --sandbox compile-time rejection of unsafe/host escape ==="
cat > "$tmp/escape.glorious" <<'EOF'
use std::host::{FileRead, read_file};
fn bad() / {FileRead} { let _ = read_file(String::from("/etc/passwd")); }
fn main() {}
EOF
if "$g2" bytecode "$tmp/escape.glorious" --sandbox -o "$tmp/escape.gbc" 2>"$tmp/escape.err"; then
    echo "FAIL: --sandbox allowed FileRead!"
    exit 1
fi
echo "  -> --sandbox rejected FileRead cleanly: $(head -n 1 "$tmp/escape.err")"

rm -rf "$root/packages/nexus/script/target" "$root/packages/nexus/script/Glorious.lock"
echo "ALL 5/5 ABI-3 GLORIOUS BYTECODE VM END-TO-END TESTS PASSED!"
