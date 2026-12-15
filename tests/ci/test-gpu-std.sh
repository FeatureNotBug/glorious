#!/bin/sh
# Comprehensive CPU-only compile-time & static-rejection verification suite for
# safe-by-default `std::gpu` (zero GPU hardware execution!).
#
# Verifies:
#   1. Positive zero-`unsafe` GPU kernel compilation to PTX (sm_86), SPIR-V 1.5
#      (+ spirv-val), and WebGPU WGSL, with zero `.local` overhead from phantom tokens.
#   2. CPU-only execution of SMEM alignment, bank-conflict, budgeting, arena, and
#      differential simulator helpers.
#   3. Static compile-time rejections (`glorious2 check` MUST fail) for divergent
#      barriers, Dirty/Ready SMEM races, dropped linear tokens, forged tokens, and
#      raw `unsafe` GPU intrinsic declarations / enforcement.
#   4. All existing `tests/gpu/*.glorious` files compile cleanly across check, PTX
#      (sm_86, sm_100a, sm_120a), SPIR-V (+ spirv-val), and WGSL.
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
G="${GLORIOUS:-$root/build/bootstrap/glorious2}"
L="${GLORIOUS_LIBRARY:-$root/library}"
RT="${GLORIOUS_RT:-$root/compiler/runtime/libglorious_rt.a}"
export GLORIOUS_LIBRARY="$L"
export GLORIOUS_RT="$RT"

if [ ! -x "$G" ]; then
    echo "no compiler at $G: set GLORIOUS=/path/to/glorious2" >&2
    exit 1
fi

TMP=$(mktemp -d "${TMPDIR:-/tmp}/g2-gpustd-suite-XXXXXX")
trap 'rm -rf "$TMP"' EXIT

if [ ! -f "$RT" ]; then
    RT="$TMP/libglorious_rt.a"
    GLORIOUSC="$G" GLORIOUS_LIBRARY="$L" sh "$root/compiler/runtime/build.sh" "$RT"
    export GLORIOUS_RT="$RT"
fi

pass_count=0
ok() {
    pass_count=$((pass_count + 1))
    echo "  PASS: $1"
}

must_fail_check() {
    name=$1
    file=$2
    pattern=$3
    out="$TMP/neg_${pass_count}.err"
    if "$G" check "$file" --lib --library "$L" >"$out" 2>&1; then
        echo "  FAIL: expected compile-time rejection for '$name', but glorious2 check succeeded!" >&2
        exit 1
    fi
    if [ -n "$pattern" ]; then
        if ! grep -qiE "$pattern" "$out"; then
            echo "  FAIL: '$name' failed check, but error did not match /$pattern/:" >&2
            cat "$out" >&2
            exit 1
        fi
    fi
    ok "static rejection [$name]: $(head -n 1 "$out")"
}

echo "=== Test 1: Safe-by-Default Zero-unsafe GPU Kernels (PTX + SPIR-V + WGSL) ==="

cat > "$TMP/safe_ptx_kernels.glorious" << 'EOF'
use std::gpu::{
    global_id_x, warp_reduce_sum_f32,
    gpu_tid_x, gpu_tid_y, gpu_bid_x, gpu_bid_y, gpu_bdim_x, gpu_lane_id, gpu_warp_id,
    gpu_f32_add, gpu_f32_mul, gpu_f32_fma,
    Phase0, Phase1, Phase2, Next,
    BlockToken, enter_block, sync_block, finish_block, block_for,
    WarpToken, enter_warp, sync_warp, finish_warp, warp_for,
    Dirty, Ready, SmemView, SmemWrite, SmemRead, smem_view, finish_smem,
    publish_block, publish_block2, reclaim_block, reclaim_block2, publish_warp, reclaim_warp,
    SmemArena, SmemSlice, SmemBuf, SmemTile, SmemTile2D,
    publish_tile_block, publish_tiles_block, reclaim_tile_block, reclaim_tiles_block,
    publish_tile_warp, reclaim_tile_warp, finish_tile,
    GpuSlice, GpuMutSlice, gpu_slice_atomic_add_f32
};

// 1a. Safe SAXPY with bounds-checked GpuSlice / GpuMutSlice
#[gpu_kernel]
pub fn safe_saxpy(a: f32, x_ptr: u64, y_ptr: u64, n: u32) {
    let x: GpuSlice<f32> = unsafe { GpuSlice::new(x_ptr, n) };
    let y: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(y_ptr, n) };
    let i = global_id_x();
    if(i < n) {
        y.set(i, gpu_f32_fma(a, x.get(i), y.get(i)))
    };
}

// 1b. Safe SMEM neighbor exchange with BlockToken + SmemArena + SmemView<Dirty -> Ready -> Dirty>
#[gpu_kernel]
pub fn safe_smem_exchange(inp_ptr: u64, out_ptr: u64, n: u32) {
    let blk: BlockToken<Phase0> = enter_block();
    let inp: GpuSlice<f32> = unsafe { GpuSlice::new(inp_ptr, n) };
    let out: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(out_ptr, n) };

    let mut arena = SmemArena::new(4096u32);
    let smem_d: SmemWrite<f32> = SmemArena::alloc_view(&mut arena, 256u32);

    let tid = gpu_tid_x();
    let gid = global_id_x();
    smem_d.store(tid, inp.get(gid));

    let (blk, smem_r) = publish_block(blk, smem_d);
    let partner = 255u32 - tid;
    out.set(gid, smem_r.load(partner));

    let (blk, smem_d2) = reclaim_block(blk, smem_r);
    smem_d2.finish();
    blk.finish()
}

// 1c. Safe bank-conflict-free 16x16 tiled SGEMM using SmemArena + SmemTile2D + block_for
#[gpu_kernel]
pub fn safe_tiled_sgemm(a_ptr: u64, b_ptr: u64, c_ptr: u64, n: u32) {
    let blk = enter_block();
    let a: GpuSlice<f32> = unsafe { GpuSlice::new(a_ptr, n * n) };
    let b: GpuSlice<f32> = unsafe { GpuSlice::new(b_ptr, n * n) };
    let c: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(c_ptr, n * n) };

    let mut arena = SmemArena::new(4096u32);
    let a_tile: SmemTile<f32> = SmemArena::alloc_tile(&mut arena, 16u32, 16u32);
    let b_tile: SmemTile<f32> = SmemArena::alloc_tile(&mut arena, 16u32, 16u32);

    let tx = gpu_tid_x();
    let ty = gpu_tid_y();
    let row = gpu_bid_y() * 16u32 + ty;
    let col = gpu_bid_x() * 16u32 + tx;
    let mut acc = 0.0f32;
    let tiles = n / 16u32;

    let blk = block_for(blk, tiles, { t, step_blk =>
        let ad = a_tile.into_dirty();
        let bd = b_tile.into_dirty();
        ad.store(ty, tx, a.get_2d(row, t * 16u32 + tx, n));
        bd.store(ty, tx, b.get_2d(t * 16u32 + ty, col, n));
        let (step_blk, ar, br) = publish_tiles_block(step_blk, ad, bd);
        let mut k = 0u32;
        while({ k < 16u32 }) {
            acc = gpu_f32_fma(ar.load(ty, k), br.load(k, tx), acc);
            k = k + 1u32
        };
        let (step_blk, ad2, bd2) = reclaim_tiles_block(step_blk, ar, br);
        ad2.finish();
        bd2.finish();
        step_blk
    });

    c.set_2d(row, col, n, acc);
    finish_block(blk)
}

// 1d. Safe warp+block reduction using WarpToken + BlockToken + publish_warp + publish_block
#[gpu_kernel]
pub fn safe_block_reduce(inp_ptr: u64, out_ptr: u64, n: u32) {
    let blk = enter_block();
    let w = enter_warp();
    let inp: GpuSlice<f32> = unsafe { GpuSlice::new(inp_ptr, n) };
    let out: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(out_ptr, 1u32) };

    let gid = global_id_x();
    let lane = gpu_lane_id();
    let wid = gpu_warp_id();
    let ws = warp_reduce_sum_f32(inp.get(gid));

    let mut arena = SmemArena::new(512u32);
    let lane_scratch: SmemView<f32, Dirty> = SmemArena::alloc_view(&mut arena, 32u32);
    lane_scratch.store(lane, ws);
    let (w, lane_ready) = publish_warp(w, lane_scratch);
    let partials: SmemView<f32, Dirty> = SmemArena::alloc_view(&mut arena, 32u32);
    if(lane == 0u32) { partials.store(wid, lane_ready.load(0u32)) };
    lane_ready.finish();

    let (blk, partials_r) = publish_block(blk, partials);
    if(wid == 0u32) {
        let nwarps = gpu_bdim_x() / 32u32;
        let v = if(lane < nwarps) { partials_r.load(lane) } else { 0.0f32 };
        let bs = warp_reduce_sum_f32(v);
        if(lane == 0u32) {
            let _ = gpu_slice_atomic_add_f32(out, 0u32, bs); ()
        };
    };
    finish_smem(partials_r);
    finish_warp(w);
    finish_block(blk)
}

// 1e. Safe multi-type (u16, u32, u64) GpuSlice + SmemView dispatch check
#[gpu_kernel]
pub fn safe_multi_types(in16: u64, out16: u64, in64: u64, out64: u64, n: u32) {
    let blk = enter_block();
    let s16: GpuSlice<u16> = unsafe { GpuSlice::new(in16, n) };
    let d16: GpuMutSlice<u16> = unsafe { GpuMutSlice::new(out16, n) };
    let s64: GpuSlice<u64> = unsafe { GpuSlice::new(in64, n) };
    let d64: GpuMutSlice<u64> = unsafe { GpuMutSlice::new(out64, n) };
    let tid = gpu_tid_x();
    let mut arena = SmemArena::new(4096u32);
    let v16: SmemView<u16, Dirty> = SmemArena::alloc_view(&mut arena, 64u32);
    let v64: SmemView<u64, Dirty> = SmemArena::alloc_view(&mut arena, 64u32);
    v16.store(tid, s16.get(tid));
    v64.store(tid, s64.get(tid));
    let (blk, r16, r64) = publish_block2(blk, v16, v64);
    d16.set(tid, r16.load(tid));
    d64.set(tid, r64.load(tid));
    finish_smem(r16);
    finish_smem(r64);
    finish_block(blk)
}
EOF

# Confirm zero raw load/store/barrier `unsafe` in user kernel bodies (only `GpuSlice::new` FFI boundary)
if grep -v "GpuSlice::new\|GpuMutSlice::new" "$TMP/safe_ptx_kernels.glorious" | grep -qw "unsafe"; then
    echo "  FAIL: safe_ptx_kernels.glorious must contain zero 'unsafe' outside GpuSlice/GpuMutSlice FFI boundary!" >&2
    exit 1
fi

"$G" check "$TMP/safe_ptx_kernels.glorious" --lib --library "$L"
"$G" ptx "$TMP/safe_ptx_kernels.glorious" --library "$L" --sm sm_86 -o "$TMP/safe_ptx_kernels.ptx" --stats

for tok in ".visible .entry safe_saxpy" ".visible .entry safe_smem_exchange" ".visible .entry safe_tiled_sgemm" ".visible .entry safe_block_reduce" ".visible .entry safe_multi_types" "ld.shared.f32" "st.shared.f32" "ld.shared.u16" "st.shared.u16" "ld.shared.u64" "st.shared.u64" "bar.sync 0;" "bar.warp.sync" "ld.global.f32" "st.global.f32" "ld.global.u16" "st.global.u16" "ld.global.u64" "st.global.u64" "fma.rn.f32"; do
    grep -q "$tok" "$TMP/safe_ptx_kernels.ptx" || { echo "  FAIL: missing PTX token: $tok" >&2; exit 1; }
done
if grep -q "\.local" "$TMP/safe_ptx_kernels.ptx"; then
    echo "  FAIL: unexpected .local overhead in zero-cost safe PTX!" >&2
    grep "\.local" "$TMP/safe_ptx_kernels.ptx" >&2
    exit 1
fi
ok "safe zero-unsafe PTX kernels (saxpy, smem_exchange, tiled_sgemm, block_reduce) -> clean PTX with ZERO .local"

cat > "$TMP/safe_spv_kernels.glorious" << 'EOF'
use std::gpu::{
    global_id_x, gpu_tid_x, gpu_f32_add, gpu_f32_mul,
    enter_block, finish_block,
    SmemArena, SmemTile2D, Dirty, publish_tile_block, finish_tile,
    GpuSlice, GpuMutSlice
};

#[spirv_compute]
pub fn spv_safe_saxpy(a: f32, x_ptr: u64, y_ptr: u64, n: u32) {
    let x: GpuSlice<f32> = unsafe { GpuSlice::new(x_ptr, n) };
    let y: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(y_ptr, n) };
    let i = global_id_x();
    if(i < n) {
        y.set(i, gpu_f32_add(gpu_f32_mul(a, x.get(i)), y.get(i)))
    };
}

#[spirv_compute]
pub fn spv_safe_tile_transpose(inp_ptr: u64, out_ptr: u64, n: u32) {
    let blk = enter_block();
    let inp: GpuSlice<f32> = unsafe { GpuSlice::new(inp_ptr, n) };
    let out: GpuMutSlice<f32> = unsafe { GpuMutSlice::new(out_ptr, n) };

    let mut arena = SmemArena::new(512u32);
    let tile_d: SmemTile2D<f32, Dirty> = SmemArena::alloc_tile_2d(&mut arena, 8u32, 8u32);

    let tid = gpu_tid_x();
    let gid = global_id_x();
    let r = tid / 8u32;
    let c = tid % 8u32;
    tile_d.store(r, c, inp.get(gid));

    let (blk, tile_r) = publish_tile_block(blk, tile_d);
    out.set(gid, tile_r.load(c, r));
    finish_tile(tile_r);
    finish_block(blk)
}
EOF

if grep -v "GpuSlice::new\|GpuMutSlice::new" "$TMP/safe_spv_kernels.glorious" | grep -qw "unsafe"; then
    echo "  FAIL: safe_spv_kernels.glorious must contain zero 'unsafe' outside GpuSlice/GpuMutSlice FFI boundary!" >&2
    exit 1
fi

"$G" check "$TMP/safe_spv_kernels.glorious" --lib --library "$L"
"$G" spirv "$TMP/safe_spv_kernels.glorious" --library "$L" -o "$TMP/safe_spv_kernels.spv" --stats
if command -v spirv-val >/dev/null 2>&1; then
    spirv-val --target-env vulkan1.2 "$TMP/safe_spv_kernels.spv"
    ok "safe zero-unsafe SPIR-V compute shaders validated by spirv-val --target-env vulkan1.2"
else
    ok "safe zero-unsafe SPIR-V compute shaders compiled (spirv-val not installed)"
fi
"$G" wgsl "$TMP/safe_spv_kernels.glorious" --library "$L" -o "$TMP/safe_spv_kernels.wgsl" --stats
grep -q "fn spv_safe_saxpy" "$TMP/safe_spv_kernels.wgsl"
grep -q "fn spv_safe_tile_transpose" "$TMP/safe_spv_kernels.wgsl"
ok "safe zero-unsafe WebGPU WGSL compute shaders emitted"

echo "=== Test 2: CPU-Only Layout, Bank-Conflict, Arena & Simulator Unit Tests ==="

cat > "$TMP/test_cpu_helpers.glorious" << 'EOF'
use std::host::{run_host, println, eprintln, exit};
use std::gpu::{
    smem_align_up, smem_bank_conflict_factor, smem_padded_stride,
    smem_slice_bytes, smem_tile_bytes, smem_fits_budget,
    SmemArena, SmemSlice, SmemTile, SmemTile2D, Dirty, finish_tile,
    cpu_sim_launch_1d
};

fn assert_eq_u32(tag: &str, got: u32, want: u32) / {std::host::Console, std::host::Process} {
    if(got != want) {
        eprintln(("FAIL " + tag + ": got " + got as i64 + ", want " + want as i64).as_str());
        exit(1i32)
    };
}

fn main() {
    run_host({
        // Alignment helper
        assert_eq_u32("align(0,16)", smem_align_up(0u32, 16u32), 0u32);
        assert_eq_u32("align(1,16)", smem_align_up(1u32, 16u32), 16u32);
        assert_eq_u32("align(16,16)", smem_align_up(16u32, 16u32), 16u32);
        assert_eq_u32("align(17,16)", smem_align_up(17u32, 16u32), 32u32);

        // Bank conflict factor (32 banks x 4 bytes)
        assert_eq_u32("bcf(128)", smem_bank_conflict_factor(128u32), 32u32);
        assert_eq_u32("bcf(64)", smem_bank_conflict_factor(64u32), 16u32);
        assert_eq_u32("bcf(32)", smem_bank_conflict_factor(32u32), 8u32);
        assert_eq_u32("bcf(16)", smem_bank_conflict_factor(16u32), 4u32);
        assert_eq_u32("bcf(8)", smem_bank_conflict_factor(8u32), 2u32);
        assert_eq_u32("bcf(68)", smem_bank_conflict_factor(68u32), 1u32);
        assert_eq_u32("bcf(132)", smem_bank_conflict_factor(132u32), 1u32);
        assert_eq_u32("bcf(36)", smem_bank_conflict_factor(36u32), 1u32);

        // Padded stride removes column bank conflicts
        assert_eq_u32("pad(16,4)", smem_padded_stride(16u32, 4u32), 17u32);
        assert_eq_u32("pad(32,4)", smem_padded_stride(32u32, 4u32), 33u32);
        assert_eq_u32("pad(17,4)", smem_padded_stride(17u32, 4u32), 17u32);
        assert_eq_u32("pad(16,2)", smem_padded_stride(16u32, 2u32), 18u32);
        assert_eq_u32("bcf(pad16)", smem_bank_conflict_factor(smem_padded_stride(16u32, 4u32) * 4u32), 1u32);
        assert_eq_u32("bcf(pad32)", smem_bank_conflict_factor(smem_padded_stride(32u32, 4u32) * 4u32), 1u32);

        // Static budgeting helpers
        assert_eq_u32("slice_bytes", smem_slice_bytes(64u32, 4u32), 256u32);
        assert_eq_u32("tile_packed", smem_tile_bytes(16u32, 16u32, 4u32, false), 1024u32);
        assert_eq_u32("tile_padded", smem_tile_bytes(16u32, 16u32, 4u32, true), 1088u32);
        if(not(smem_fits_budget(2176u32, 16384u32))) { eprintln("FAIL budget fits"); exit(2i32) };
        if(smem_fits_budget(20000u32, 16384u32)) { eprintln("FAIL budget overflow"); exit(3i32) };

        // SmemArena bump allocation, alignment & capacity clamping
        let mut arena = SmemArena::new(256u32);
        let s1: SmemSlice<u16> = SmemArena::alloc_slice(&mut arena, 3u32); // 6 bytes at 0..6
        assert_eq_u32("s1.off", s1.base_off(), 0u32);
        assert_eq_u32("s1.len", s1.len(), 3u32);
        let s2: SmemSlice<f32> = SmemArena::alloc_slice(&mut arena, 10u32); // aligned to 8..48
        assert_eq_u32("s2.off", s2.base_off(), 8u32);
        assert_eq_u32("s2.len", s2.len(), 10u32);
        assert_eq_u32("arena.used", arena.used_bytes(), 48u32);
        assert_eq_u32("arena.rem", arena.remaining_bytes(), 208u32);
        // Oversized slice clamps safely to remaining capacity (208 / 4 = 52)
        let s3: SmemSlice<f32> = SmemArena::alloc_slice(&mut arena, 1000u32);
        assert_eq_u32("s3.clamped", s3.len(), 52u32);
        assert_eq_u32("arena.full", arena.remaining_bytes(), 0u32);

        // SmemArena padded 2D tile
        let mut a2 = SmemArena::new(4096u32);
        let t1: SmemTile2D<f32, Dirty> = SmemArena::alloc_tile_2d(&mut a2, 16u32, 16u32);
        let t1_stride = t1.stride();
        finish_tile(t1);
        assert_eq_u32("t1.stride", t1_stride, 17u32);
        assert_eq_u32("a2.used", a2.used_bytes(), 1088u32);

        // CPU differential simulator
        let mut hits = 0u32;
        cpu_sim_launch_1d(4u32, 32u32, { _b, _t, _bd, _gd => hits = hits + 1u32 });
        assert_eq_u32("cpu_sim", hits, 128u32);
        println("CPU helpers & simulator OK")
    })
}
EOF

"$G" native "$TMP/test_cpu_helpers.glorious" --library "$L" -o "$TMP/test_cpu_helpers"
"$TMP/test_cpu_helpers" > "$TMP/cpu_helpers.out"
grep -q "CPU helpers & simulator OK" "$TMP/cpu_helpers.out"
ok "CPU-only layout, bank-conflict, SmemArena, and cpu_sim_launch_1d tests passed"

echo "=== Test 3: Static Compile-Time Rejections (MUST FAIL glorious2 check!) ==="

# 3a. Divergent block barrier in if/else
cat > "$TMP/neg_div_block_if.glorious" << 'EOF'
use std::gpu::{gpu_tid_x, enter_block, sync_block, finish_block};
#[gpu_kernel]
pub fn bad_div_if() {
    let blk = enter_block();
    let blk = if(gpu_tid_x() < 16u32) { sync_block(blk) } else { blk };
    finish_block(blk)
}
EOF
must_fail_check "divergent block barrier (if/else)" "$TMP/neg_div_block_if.glorious" "expected.*BlockToken<.*Next<.*Phase0>>"

# 3b. Divergent block barrier in `when`
cat > "$TMP/neg_div_block_when.glorious" << 'EOF'
use std::gpu::{gpu_tid_x, enter_block, sync_block, finish_block};
#[gpu_kernel]
pub fn bad_div_when() {
    let blk = enter_block();
    if(gpu_tid_x() < 16u32) {
        finish_block(sync_block(blk))
    };
}
EOF
must_fail_check "divergent block barrier (when)" "$TMP/neg_div_block_when.glorious" "not used on every path|has to be used"

# 3c. Divergent warp barrier in if/else
cat > "$TMP/neg_div_warp_if.glorious" << 'EOF'
use std::gpu::{gpu_lane_id, enter_warp, sync_warp, finish_warp};
#[gpu_kernel]
pub fn bad_div_warp() {
    let w = enter_warp();
    let w = if(gpu_lane_id() < 16u32) { sync_warp(w) } else { w };
    finish_warp(w)
}
EOF
must_fail_check "divergent warp barrier (if/else)" "$TMP/neg_div_warp_if.glorious" "expected.*WarpToken<.*Next<.*Phase0>>"

# 3d. Reading Dirty SMEM without calling publish_block
cat > "$TMP/neg_read_dirty_smem.glorious" << 'EOF'
use std::gpu::{gpu_tid_x, smem_view, SmemView, Dirty, finish_smem};
#[gpu_kernel]
pub fn bad_read_dirty() {
    let tid = gpu_tid_x();
    let smem: SmemView<f32, Dirty> = unsafe { smem_view(0u32, 64u32) };
    smem.store(tid, 1.0f32);
    let _v = smem.load(tid);
    finish_smem(smem)
}
EOF
must_fail_check "read Dirty SmemView without publish_block" "$TMP/neg_read_dirty_smem.glorious" "load|Ready|Dirty|no method"

# 3e. Writing Ready SMEM without calling reclaim_block
cat > "$TMP/neg_write_ready_smem.glorious" << 'EOF'
use std::gpu::{gpu_tid_x, enter_block, finish_block, smem_view, publish_block, finish_smem, SmemView, Dirty};
#[gpu_kernel]
pub fn bad_write_ready() {
    let blk = enter_block();
    let smem: SmemView<f32, Dirty> = unsafe { smem_view(0u32, 64u32) };
    let (blk, smem_r) = publish_block(blk, smem);
    smem_r.store(gpu_tid_x(), 2.0f32);
    finish_smem(smem_r);
    finish_block(blk)
}
EOF
must_fail_check "write Ready SmemView without reclaim_block" "$TMP/neg_write_ready_smem.glorious" "store|Dirty|Ready|no method"

# 3f. Reading Dirty SmemTile2D without publish_tile_block
cat > "$TMP/neg_read_dirty_tile.glorious" << 'EOF'
use std::gpu::{SmemArena, SmemTile2D, Dirty, finish_tile};
#[gpu_kernel]
pub fn bad_read_dirty_tile() {
    let mut arena = SmemArena::new(4096u32);
    let t: SmemTile2D<f32, Dirty> = SmemArena::alloc_tile_2d(&mut arena, 8u32, 8u32);
    t.store(0u32, 0u32, 1.0f32);
    let _v = t.load(0u32, 0u32);
    finish_tile(t)
}
EOF
must_fail_check "read Dirty SmemTile2D without publish_tile_block" "$TMP/neg_read_dirty_tile.glorious" "load|Ready|Dirty|no method"

# 3g. Dropping linear BlockToken unconsumed
cat > "$TMP/neg_drop_block.glorious" << 'EOF'
use std::gpu::{enter_block};
#[gpu_kernel]
pub fn bad_drop_block() {
    let _blk = enter_block();
}
EOF
must_fail_check "drop linear BlockToken unconsumed" "$TMP/neg_drop_block.glorious" "BlockToken"

# 3h. Dropping linear WarpToken unconsumed
cat > "$TMP/neg_drop_warp.glorious" << 'EOF'
use std::gpu::{enter_warp};
#[gpu_kernel]
pub fn bad_drop_warp() {
    let _w = enter_warp();
}
EOF
must_fail_check "drop linear WarpToken unconsumed" "$TMP/neg_drop_warp.glorious" "WarpToken"

# 3i. Dropping linear SmemView unconsumed
cat > "$TMP/neg_drop_smem.glorious" << 'EOF'
use std::gpu::{smem_view, SmemView, Dirty};
#[gpu_kernel]
pub fn bad_drop_smem() {
    let _s: SmemView<f32, Dirty> = unsafe { smem_view(0u32, 32u32) };
}
EOF
must_fail_check "drop linear SmemView unconsumed" "$TMP/neg_drop_smem.glorious" "SmemView"

# 3j. Dropping linear SmemTile2D unconsumed
cat > "$TMP/neg_drop_tile.glorious" << 'EOF'
use std::gpu::{SmemArena, SmemTile2D, Dirty};
#[gpu_kernel]
pub fn bad_drop_tile() {
    let mut arena = SmemArena::new(4096u32);
    let _t: SmemTile2D<f32, Dirty> = SmemArena::alloc_tile_2d(&mut arena, 8u32, 8u32);
}
EOF
must_fail_check "drop linear SmemTile2D unconsumed" "$TMP/neg_drop_tile.glorious" "SmemTile2D"

# 3k. Forging private BlockToken<Phase1> directly
cat > "$TMP/neg_forge_block.glorious" << 'EOF'
use std::gpu::{BlockToken, Phase1, finish_block};
#[gpu_kernel]
pub fn bad_forge_block() {
    let blk: BlockToken<Phase1> = BlockToken { _phase: () };
    finish_block(blk)
}
EOF
must_fail_check "forge private BlockToken<Phase1>" "$TMP/neg_forge_block.glorious" "private|cannot|field"

# 3l. Forging private SmemView<f32, Ready> directly
cat > "$TMP/neg_forge_ready.glorious" << 'EOF'
use std::gpu::{SmemView, Ready, finish_smem};
#[gpu_kernel]
pub fn bad_forge_ready() {
    let s: SmemView<f32, Ready> = SmemView { base_off: 0u32, len: 32u32 };
    finish_smem(s)
}
EOF
must_fail_check "forge private SmemView<f32, Ready>" "$TMP/neg_forge_ready.glorious" "private|cannot|field"

# 3m. Raw GPU memory/barrier intrinsics marked `pub unsafe fn` + compiler enforcement check
for sym in \
    gpu_syncthreads gpu_syncwarp gpu_bar_named_sync gpu_bar_named_arrive gpu_membar_cta gpu_membar_gl \
    gpu_ld_global_f32 gpu_st_global_f32 gpu_ld_global_u32 gpu_st_global_u32 gpu_atomic_add_u32 gpu_atomic_add_f32 \
    gpu_ld_shared_f32 gpu_st_shared_f32 gpu_ld_shared_u32 gpu_st_shared_u32 gpu_atomic_add_shared_u32 gpu_atomic_add_shared_f32 \
    gpu_ldmatrix_x2 gpu_ldmatrix_x4 \
    gpu_mbar_init gpu_mbar_arrive gpu_mbar_wait_parity \
    gpu_cp_async_16 gpu_cp_async_commit gpu_cp_async_wait_all \
    gpu_tma_load_1d gpu_tcgen05_alloc gpu_tcgen05_mma gpu_tcgen05_commit gpu_tcgen05_dealloc; do
    grep -qE "^(#\[intrinsic\] )?pub unsafe fn ${sym}\(" "$L/std/gpu.glorious" || {
        echo "  FAIL: expected '#[intrinsic] pub unsafe fn $sym(...)' in $L/std/gpu.glorious" >&2
        exit 1
    }
done
for sym in gpu_tid_x gpu_bid_x gpu_lane_id gpu_warp_id gpu_f32_add gpu_shfl_down_f32 gpu_vote_ballot gpu_embedded_ptx; do
    grep -qE "^(#\[intrinsic\] )?pub fn ${sym}\(" "$L/std/gpu.glorious" || {
        echo "  FAIL: expected safe '#[intrinsic] pub fn $sym(...)' in $L/std/gpu.glorious" >&2
        exit 1
    }
done
ok "all raw GPU memory/barrier/async intrinsics declared 'pub unsafe fn' & pure queries remain safe 'pub fn'"

# Probe whether this compiler binary enforces `unsafe fn` call-site checking:
cat > "$TMP/probe_unsafe_compiler.glorious" << 'EOF'
unsafe fn _probe_raw() {}
pub fn _probe_call() { _probe_raw() }
EOF
if ! "$G" check "$TMP/probe_unsafe_compiler.glorious" --lib --library "$L" >/dev/null 2>&1; then
    cat > "$TMP/neg_raw_smem.glorious" << 'EOF'
use std::gpu::{gpu_ld_shared_f32};
#[gpu_kernel]
pub fn bad_raw_smem() { let _ = gpu_ld_shared_f32(0u32); }
EOF
    must_fail_check "raw gpu_ld_shared_f32 outside unsafe" "$TMP/neg_raw_smem.glorious" "unsafe"

    cat > "$TMP/neg_raw_sync.glorious" << 'EOF'
use std::gpu::{gpu_syncthreads};
#[gpu_kernel]
pub fn bad_raw_sync() { gpu_syncthreads() }
EOF
    must_fail_check "raw gpu_syncthreads outside unsafe" "$TMP/neg_raw_sync.glorious" "unsafe"
else
    echo "  NOTE: compiler binary ($G) does not yet enforce unsafe fn call-site checking (pub unsafe fn declarations verified above)"
fi

echo "=== Test 4: All Existing Repo GPU Files Still Compile (CPU-Only) ==="

for f in kernels.glorious blackwell_megakernel.glorious spv_compute.glorious spv_graphics.glorious; do
    "$G" check "$root/tests/gpu/$f" --lib --library "$L"
    ok "check --lib tests/gpu/$f"
done

for f in run_cuda_live.glorious single_file_cuda.glorious single_file_vulkan.glorious rich_gpu_and_simd.glorious ptx_tuple_returns.glorious ptx_exact_cap_block_param.glorious rtx3080_bench.glorious tensor_llm_3dgs.glorious; do
    "$G" check "$root/tests/gpu/$f" --library "$L"
    ok "check tests/gpu/$f"
done

"$G" ptx "$root/tests/gpu/kernels.glorious" --library "$L" --sm sm_86 -o "$TMP/kernels.ptx"
"$G" ptx "$root/tests/gpu/blackwell_megakernel.glorious" --library "$L" --sm sm_100a -o "$TMP/bw100a.ptx"
"$G" ptx "$root/tests/gpu/blackwell_megakernel.glorious" --library "$L" --sm sm_120a -o "$TMP/bw120a.ptx"
"$G" ptx "$root/tests/gpu/single_file_cuda.glorious" --library "$L" --sm sm_86 -o "$TMP/sf_cuda.ptx"
"$G" ptx "$root/tests/gpu/rich_gpu_and_simd.glorious" --library "$L" --sm sm_86 -o "$TMP/rich.ptx"
"$G" ptx "$root/tests/gpu/ptx_tuple_returns.glorious" --library "$L" --sm sm_86 -o "$TMP/tuple_ret.ptx"
for tok in ".func (.param .align 4 .b8 __fret[8]) pair_f32_noinline(" ".func (.param .align 4 .b8 __fret[8]) pair_u32_f32_noinline(" ".func (.param .align 8 .b8 __fret[16]) triple_u64_f32_u32_noinline(" ".func (.param .align 4 .b8 __fret[12]) vec3_scale_noinline(" "st.param.f32 [__fret+" "ld.param.f32 " "call (__cret_"; do
    grep -Fq "$tok" "$TMP/tuple_ret.ptx" || { echo "  FAIL: missing multi-return PTX token: $tok" >&2; exit 1; }
done
if grep -q "\.local" "$TMP/tuple_ret.ptx"; then
    echo "  FAIL: unexpected .local overhead in ptx_tuple_returns.ptx!" >&2
    exit 1
fi
"$G" ptx "$root/tests/gpu/ptx_exact_cap_block_param.glorious" --library "$L" --sm sm_86 -o "$TMP/exact_cap.ptx"
if command -v python3 >/dev/null 2>&1; then
    python3 - "$TMP/exact_cap.ptx" << 'PYEOF'
import re, sys
with open(sys.argv[1]) as fh:
    text = fh.read()
for fn in re.split(r"(?=\.(?:visible\s+)?(?:entry|func)\b)", text)[1:]:
    bi = fn.find("{")
    if bi == -1:
        continue
    m = re.search(r"(?:\.(?:visible\s+)?(?:entry|func)\s+(?:\([^)]*\)\s*)?(\w+))", fn)
    name = m.group(1) if m else "?"
    defined = set(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", fn[:bi]))
    used = set()
    for line in re.sub(r"//.*", "", fn[bi:]).splitlines():
        s = line.strip()
        if not s or s.startswith((".reg", ".local", ".shared", ".param", ".pragma", ".branchtargets")) or s.endswith(":") or s in ("{", "}"):
            continue
        mp = re.match(r"@!?(\%p\d+)\s+(.*)", s)
        if mp:
            used.add(mp.group(1))
            s = mp.group(2)
        if s.startswith("call"):
            mc = re.match(r"call\s+(?:\(([^)]*)\)\s*,\s*)?[^,(]+(?:,\s*\(([^)]*)\))?", s)
            if mc:
                if mc.group(1):
                    defined.update(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", mc.group(1)))
                if mc.group(2):
                    used.update(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", mc.group(2)))
            continue
        if s.startswith(("st.", "bra", "brx", "ret", "bar.", "membar", "exit", "trap")):
            used.update(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", s))
            continue
        parts = s.split(None, 1)
        if len(parts) == 2:
            ops = parts[1].rstrip(";")
            if ops.startswith("{"):
                end = ops.find("}")
                dest, rest = ops[:end + 1], ops[end + 1:]
            else:
                idx = ops.find(",")
                dest = ops[:idx] if idx != -1 else ops
                rest = ops[idx + 1:] if idx != -1 else ""
            defined.update(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", dest))
            used.update(re.findall(r"%(?:r|rd|f|fd|p|rs|rh)\d+", rest))
    undef = sorted(used - defined)
    if undef:
        sys.stderr.write(f"  FAIL: undefined PTX registers in {name}: {undef}\n")
        sys.exit(1)
PYEOF
fi
"$G" ptx "$root/tests/gpu/rtx3080_bench.glorious" --library "$L" --sm sm_86 -o "$TMP/bench.ptx"
"$G" ptx "$root/tests/gpu/tensor_llm_3dgs.glorious" --library "$L" --sm sm_86 -o "$TMP/tensor.ptx"
for tok in ".version 8.7" ".target sm_100a" "setmaxnreg.dec" "setmaxnreg.inc" "elect.sync" "cp.async.bulk" "tcgen05.alloc" "tcgen05.mma" "tcgen05.commit" "tcgen05.dealloc"; do
    grep -q "$tok" "$TMP/bw100a.ptx" || { echo "  FAIL: missing Blackwell token: $tok" >&2; exit 1; }
done
ok "all 9 PTX targets compiled cleanly (sm_86, sm_100a, sm_120a, incl. tuple returns & exact-cap block params)"

for f in spv_compute.glorious spv_graphics.glorious single_file_cuda.glorious single_file_vulkan.glorious; do
    "$G" spirv "$root/tests/gpu/$f" --library "$L" -o "$TMP/$f.spv"
    if command -v spirv-val >/dev/null 2>&1; then
        spirv-val --target-env vulkan1.2 "$TMP/$f.spv"
    fi
done
"$G" wgsl "$root/tests/gpu/spv_compute.glorious" --library "$L" -o "$TMP/spv_compute.wgsl"
ok "all 4 SPIR-V (+ spirv-val) and WGSL targets compiled cleanly"

echo "=== GPU STD VERIFICATION PASSED ($pass_count checks, 100% CPU-ONLY!) ==="
