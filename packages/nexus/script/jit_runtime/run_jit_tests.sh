#!/usr/bin/env bash
# Build & run real Native x86_64 JIT tests + GbcVm vs GbcJit benchmark suite.
#   1. Compiles `jit_exec.c` (W^X mmap->mprotect(RX)->call->munmap) & `jit_bench.c` to `.o`.
#   2. Runs standalone C W^X smoke test (`-DJIT_BENCH_STANDALONE`).
#   3. Stages `nexus_script` cleanly (without modifying `Glorious.toml` or adding any `unsafe`
#      to `packages/nexus/script/*.glorious`) and links `jit_runner.glorious` + `jit_exec.o`
#      + `jit_bench.o` via `glorious2 native --link-arg`.
#   4. Executes real x86_64 JIT machine code on hardware and verifies bit-exact parity,
#      fuel-exhaustion trap parity, div-by-zero trap safety, graceful bailout, and speedup!
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../../../.." && pwd)"
OUT_DIR="${OUT_DIR:-/tmp/nexus-jit-test}"
PKG_DIR="$OUT_DIR/pkg"
STAGE_DIR="$PKG_DIR/src/gbc-run"
CACHE_DIR="$OUT_DIR/.glorious-cache"

if [[ "$(uname -m)" != "x86_64" ]]; then
    echo "run_jit_tests.sh: requires x86_64 host (detected $(uname -m))" >&2
    exit 1
fi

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

mkdir -p "$OUT_DIR" "$CACHE_DIR"

echo "[1/5] Compiling strict W^X C runtime (jit_exec.c + jit_bench.c)..."
cc -O2 -Wall -Wextra -Wpedantic -Werror -c "$SCRIPT_DIR/jit_exec.c" -o "$OUT_DIR/jit_exec.o"
cc -O2 -Wall -Wextra -Wpedantic -Werror -c "$SCRIPT_DIR/jit_bench.c" -o "$OUT_DIR/jit_bench.o"

echo "[2/5] Running standalone C W^X executor smoke test..."
cc -O2 -Wall -Wextra -Wpedantic -Werror -DJIT_BENCH_STANDALONE \
    "$SCRIPT_DIR/jit_exec.c" "$SCRIPT_DIR/jit_bench.c" -o "$OUT_DIR/jit_standalone"
"$OUT_DIR/jit_standalone"

echo "[3/5] Staging pure-Glorious nexus_script package graph..."
GLORIOUS="$GLORIOUS2" "$GLORIOUS_BUILD" check \
    --manifest-path "$REPO_ROOT/packages/nexus/script/Glorious.toml" \
    --target-dir "$PKG_DIR" \
    --bin gbc-run >/dev/null
rm -f "$REPO_ROOT/packages/nexus/script/Glorious.lock"

cat > "$STAGE_DIR/jit_runner.glorious" << 'EOF'
// Native x86_64 JIT Live Execution & Benchmark Runner (generated in /tmp by run_jit_tests.sh)

use std::vec::{Vec};
use std::intrinsics::{ptr_mut_address};
use std::host::{run_host, println, eprintln, exit, monotonic, Console, Process, Clock};
use nexus_db::{NexusDb, register_builtin_schemas};
use nexus_script::{GbcModule, GbcVm, GbcStatus, compile_script, compile_fn_x86_64,
    is_jit_eligible, JIT_STATUS_OK, JIT_STATUS_FUEL_EXHAUSTED, JIT_STATUS_TRAP_DIV_ZERO, JitCode};
use nexus_script::gbc_vm::{GbcFn, GbcBlock, GbcInst, GbcTerm, GBC_NONE_U32, TY_I64, TY_I1, TY_F32,
    u64_of_i64, i64_of_u64, f32_from_u64};

extern "C" {
    fn gbc_jit_verify_and_run(
        code: usize,
        code_len: usize,
        reg_count: usize,
        ret_out_reg: usize,
        slot_count: usize,
        param_regs: usize,
        param_vals: usize,
        param_count: usize,
        fuel_limit: i64,
        out_value: usize,
        out_fuel_used: usize
    ) -> i64;

    fn gbc_jit_bench_loop(
        code: usize,
        code_len: usize,
        reg_count: usize,
        ret_out_reg: usize,
        slot_count: usize,
        param_regs: usize,
        param_vals: usize,
        param_count: usize,
        fuel_limit: i64,
        runs: usize,
        out_value: usize,
        out_elapsed_ns: usize
    ) -> i64;
}

fn check(cond: Bool, label: &str) / Console + Process {
    if(not(cond)) {
        eprintln("JIT TEST FAIL: " + label);
        exit(1i32)
    };
}

fn vec_u8_addr(v: &Vec<u8>) -> usize {
    if(v.len() == 0usize) { 0usize } else { ptr_mut_address(Vec::as_mut_ptr(v)) }
}

fn vec_u32_addr(v: &Vec<u32>) -> usize {
    if(v.len() == 0usize) { 0usize } else { ptr_mut_address(Vec::as_mut_ptr(v)) }
}

fn vec_u64_addr(v: &Vec<u64>) -> usize {
    if(v.len() == 0usize) { 0usize } else { ptr_mut_address(Vec::as_mut_ptr(v)) }
}

fn vec_i64_addr(v: &Vec<i64>) -> usize {
    if(v.len() == 0usize) { 0usize } else { ptr_mut_address(Vec::as_mut_ptr(v)) }
}

fn run_jit_once(jc: &JitCode, args: &Vec<u64>, fuel_limit: i64) -> (i64, u64, i64) {
    let mut out_val: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_val, 0u64);
    let mut out_fuel: Vec<i64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_fuel, 0i64);
    let pcnt = if(jc.param_regs.len() < args.len()) { jc.param_regs.len() } else { args.len() };
    let st = unsafe {
        gbc_jit_verify_and_run(
            vec_u8_addr(&jc.code),
            jc.code.len(),
            jc.reg_count,
            jc.ret_out_reg,
            jc.slot_count,
            vec_u32_addr(&jc.param_regs),
            vec_u64_addr(args),
            pcnt,
            fuel_limit,
            vec_u64_addr(&out_val),
            vec_i64_addr(&out_fuel)
        )
    };
    (st, out_val[0], out_fuel[0])
}

fn run_jit_bench(jc: &JitCode, args: &Vec<u64>, fuel_limit: i64, runs: usize) -> (i64, u64, u64) {
    let mut out_val: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_val, 0u64);
    let mut out_ns: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_ns, 0u64);
    let pcnt = if(jc.param_regs.len() < args.len()) { jc.param_regs.len() } else { args.len() };
    let st = unsafe {
        gbc_jit_bench_loop(
            vec_u8_addr(&jc.code),
            jc.code.len(),
            jc.reg_count,
            jc.ret_out_reg,
            jc.slot_count,
            vec_u32_addr(&jc.param_regs),
            vec_u64_addr(args),
            pcnt,
            fuel_limit,
            runs,
            vec_u64_addr(&out_val),
            vec_u64_addr(&out_ns)
        )
    };
    (st, out_val[0], out_ns[0])
}

fn verify_script_parity(
    label: &str,
    src: &str,
    fn_name: &str,
    args: &Vec<u64>,
    fuel_limit: u64,
    check_exact_fuel: Bool
) / Console + Process {
    let mut compiled = compile_script(src) else {
        _ => {
            eprintln("compile_script failed for " + label);
            exit(1i32)
        }
    };
    let _ = compiled.module.optimize();
    let fid = compiled.module.find_export(fn_name) else {
        eprintln("export not found: " + fn_name);
        exit(1i32)
    };
    let f = &compiled.module.fns[fid];
    check(is_jit_eligible(f), label);
    let jc = compile_fn_x86_64(f) else {
        e => {
            eprintln(("compile_fn_x86_64 failed for " + label + ": " + e.as_str()).as_str());
            exit(1i32)
        }
    };
    let mut vm = GbcVm::instantiate(&compiled.module) else {
        _ => {
            eprintln("GbcVm::instantiate failed");
            exit(1i32)
        }
    };
    let mut db = NexusDb::new(1u32, [0u8; 32]);
    register_builtin_schemas(&mut db);
    let vm_res = vm.call_fn_id(&compiled.module, fid, args, &mut db, fuel_limit);
    let (jst, jval, jfuel) = run_jit_once(&jc, args, fuel_limit as i64);

    let vm_ok = match(vm_res.status) { GbcStatus::Success => true, _ => false };
    check(vm_ok, label);
    check(jst == JIT_STATUS_OK, label);
    check(jval == vm_res.value, label);
    if(check_exact_fuel) {
        check(jfuel == (vm_res.fuel_used as i64), label);
    };
    let msg = String::from("  [PASS] ") + label + " -> val="
        + i64_of_u64(jval).to_string().as_str() + " (vm="
        + i64_of_u64(vm_res.value).to_string().as_str() + ", fuel="
        + jfuel.to_string().as_str() + ", x64_bytes=" + (jc.code.len() as i64).to_string().as_str()
        + ", pinned_slots=" + (jc.pinned_slots as i64).to_string().as_str() + ", pinned_regs="
        + (jc.pinned_regs as i64).to_string().as_str() + ")";
    println(msg.as_str());
}

fn build_bitwise_gbc_module() -> GbcModule {
    // Pure SSA + slot loop exercising AND(7), OR(8), XOR(9), SHL(10), LSHR(11), ASHR(12),
    // Select(9), Popcnt(23), and TERM_CMP_BR_LT_I64.
    // fn mix_bits(seed: i64 [r0], n: i64 [r1]) -> i64
    let mut insts: Vec<GbcInst> = Vec::new();
    // 0: slot[0] = r0 (x = seed)
    Vec::push(&mut insts, GbcInst { res: GBC_NONE_U32, ty: 0u8, dead: false, op: 12u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 0u64 });
    // 1: r2 = const 0 (i = 0)
    Vec::push(&mut insts, GbcInst { res: 2u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 0u64 });
    // 2: slot[1] = r2 (i = 0)
    Vec::push(&mut insts, GbcInst { res: GBC_NONE_U32, ty: 0u8, dead: false, op: 12u8, sub: 0u32, a: 1u32, b: 2u32, c: 0u32, imm: 0u64 });
    // 3: r3 = const 13
    Vec::push(&mut insts, GbcInst { res: 3u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 13u64 });
    // 4: r4 = const 7
    Vec::push(&mut insts, GbcInst { res: 4u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 7u64 });
    // 5: r5 = const 3
    Vec::push(&mut insts, GbcInst { res: 5u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 3u64 });
    // 6: r6 = const 0x7FFF_FFFF
    Vec::push(&mut insts, GbcInst { res: 6u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 2147483647u64 });
    // 7: r7 = const 1
    Vec::push(&mut insts, GbcInst { res: 7u32, ty: TY_I64, dead: false, op: 2u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 1u64 });

    // Loop body instructions (8..20):
    // 8: r8 = slot[0] (x)
    Vec::push(&mut insts, GbcInst { res: 8u32, ty: TY_I64, dead: false, op: 11u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 0u64 });
    // 9: r9 = r8 << 13 (shl, sub=10)
    Vec::push(&mut insts, GbcInst { res: 9u32, ty: TY_I64, dead: false, op: 5u8, sub: 10u32, a: 8u32, b: 3u32, c: 0u32, imm: 0u64 });
    // 10: r10 = r8 ^ r9 (xor, sub=9)
    Vec::push(&mut insts, GbcInst { res: 10u32, ty: TY_I64, dead: false, op: 5u8, sub: 9u32, a: 8u32, b: 9u32, c: 0u32, imm: 0u64 });
    // 11: r11 = r10 >> 7 (lshr, sub=11)
    Vec::push(&mut insts, GbcInst { res: 11u32, ty: TY_I64, dead: false, op: 5u8, sub: 11u32, a: 10u32, b: 4u32, c: 0u32, imm: 0u64 });
    // 12: r12 = r10 ^ r11 (xor, sub=9)
    Vec::push(&mut insts, GbcInst { res: 12u32, ty: TY_I64, dead: false, op: 5u8, sub: 9u32, a: 10u32, b: 11u32, c: 0u32, imm: 0u64 });
    // 13: r13 = r12 ashr 3 (ashr, sub=12)
    Vec::push(&mut insts, GbcInst { res: 13u32, ty: TY_I64, dead: false, op: 5u8, sub: 12u32, a: 12u32, b: 5u32, c: 0u32, imm: 0u64 });
    // 14: r14 = (r12 & 0x7FFF_FFFF) | (r13 & 1)
    Vec::push(&mut insts, GbcInst { res: 14u32, ty: TY_I64, dead: false, op: 5u8, sub: 7u32, a: 12u32, b: 6u32, c: 0u32, imm: 0u64 });
    // 15: r15 = popcnt(r14)
    Vec::push(&mut insts, GbcInst { res: 15u32, ty: TY_I64, dead: false, op: 23u8, sub: 0u32, a: 14u32, b: 0u32, c: 0u32, imm: 0u64 });
    // 16: r16 = r14 | r15 (or, sub=8)
    Vec::push(&mut insts, GbcInst { res: 16u32, ty: TY_I64, dead: false, op: 5u8, sub: 8u32, a: 14u32, b: 15u32, c: 0u32, imm: 0u64 });
    // 17: r17 = select(r15 & 1, r16, r14)
    Vec::push(&mut insts, GbcInst { res: 17u32, ty: TY_I64, dead: false, op: 9u8, sub: 0u32, a: 15u32, b: 16u32, c: 14u32, imm: 0u64 });
    // 18: slot[0] = r17
    Vec::push(&mut insts, GbcInst { res: GBC_NONE_U32, ty: 0u8, dead: false, op: 12u8, sub: 0u32, a: 0u32, b: 17u32, c: 0u32, imm: 0u64 });
    // 19: r18 = slot[1] (i)
    Vec::push(&mut insts, GbcInst { res: 18u32, ty: TY_I64, dead: false, op: 11u8, sub: 0u32, a: 1u32, b: 0u32, c: 0u32, imm: 0u64 });
    // 20: r19 = r18 + 1
    Vec::push(&mut insts, GbcInst { res: 19u32, ty: TY_I64, dead: false, op: 5u8, sub: 0u32, a: 18u32, b: 7u32, c: 0u32, imm: 0u64 });
    // 21: slot[1] = r19
    Vec::push(&mut insts, GbcInst { res: GBC_NONE_U32, ty: 0u8, dead: false, op: 12u8, sub: 0u32, a: 1u32, b: 19u32, c: 0u32, imm: 0u64 });
    // 22: r20 = r19 < r1 (slt, sub=2)
    Vec::push(&mut insts, GbcInst { res: 20u32, ty: TY_I1, dead: false, op: 7u8, sub: 2u32, a: 19u32, b: 1u32, c: 0u32, imm: 0u64 });

    // Exit block:
    // 23: r21 = slot[0]
    Vec::push(&mut insts, GbcInst { res: 21u32, ty: TY_I64, dead: false, op: 11u8, sub: 0u32, a: 0u32, b: 0u32, c: 0u32, imm: 0u64 });

    let mut b0_insts: Vec<u32> = Vec::new();
    for(0u32..8u32) { i => Vec::push(&mut b0_insts, i); };
    let mut b1_insts: Vec<u32> = Vec::new();
    for(8u32..23u32) { i => Vec::push(&mut b1_insts, i); };
    let mut b2_insts: Vec<u32> = Vec::new();
    Vec::push(&mut b2_insts, 23u32);

    let mut blocks: Vec<GbcBlock> = Vec::new();
    Vec::push(&mut blocks, GbcBlock {
        params: Vec::new(),
        insts: b0_insts,
        term: GbcTerm { tag: 2u8, a: 1u32, b: 0u32, c: 0u32, d: 0u32, e: 0u32, f: 0u32, g: 0u32 }
    });
    Vec::push(&mut blocks, GbcBlock {
        params: Vec::new(),
        insts: b1_insts,
        term: GbcTerm { tag: 3u8, a: 20u32, b: 1u32, c: 0u32, d: 0u32, e: 2u32, f: 0u32, g: 0u32 }
    });
    Vec::push(&mut blocks, GbcBlock {
        params: Vec::new(),
        insts: b2_insts,
        term: GbcTerm { tag: 1u8, a: 21u32, b: 0u32, c: 0u32, d: 0u32, e: 0u32, f: 0u32, g: 0u32 }
    });

    let mut val_tys: Vec<u8> = Vec::new();
    for(0usize..22usize) {
        i => Vec::push(&mut val_tys, if(i == 20usize) { TY_I1 } else { TY_I64 });
    };
    let mut params: Vec<u32> = Vec::new();
    Vec::push(&mut params, 0u32);
    Vec::push(&mut params, 1u32);
    let mut slot_tys: Vec<u8> = Vec::new();
    Vec::push(&mut slot_tys, TY_I64);
    Vec::push(&mut slot_tys, TY_I64);
    let mut slot_iz: Vec<Bool> = Vec::new();
    Vec::push(&mut slot_iz, true);
    Vec::push(&mut slot_iz, true);

    let f = GbcFn {
        name: String::from("mix_bits"),
        export_sym: String::from("mix_bits"),
        ret_ty: TY_I64,
        params: params,
        val_tys: val_tys,
        slot_tys: slot_tys,
        slot_init_zero: slot_iz,
        frame_sizes: Vec::new(),
        args: Vec::new(),
        sw_vals: Vec::new(),
        sw_blks: Vec::new(),
        insts: insts,
        blocks: blocks
    };
    let mut fns: Vec<GbcFn> = Vec::new();
    Vec::push(&mut fns, f);
    GbcModule {
        has_main: false,
        main_fn: 0u32,
        statics: Vec::new(),
        ext_names: Vec::new(),
        global_sizes: Vec::new(),
        fns: fns,
        struct_layouts: Vec::new(),
        optimized: false
    }
}

fn format_speedup(vm_ns: u64, jit_ns: u64) -> String {
    let x100 = (vm_ns * 100u64) / jit_ns;
    let whole = x100 / 100u64;
    let frac = x100 % 100u64;
    let pad = if(frac < 10u64) { "0" } else { "" };
    (whole as i64).to_string() + "." + pad + (frac as i64).to_string().as_str() + "x"
}

fn benchmark_kernel(
    label: &str,
    src: &str,
    fn_name: &str,
    args: &Vec<u64>,
    runs: usize,
    fuel_limit: u64
) / Console + Process + Clock {
    let mut compiled = compile_script(src) else {
        _ => {
            eprintln("bench compile failed: " + label);
            exit(1i32)
        }
    };
    let _ = compiled.module.optimize();
    let fid = compiled.module.find_export(fn_name) else {
        eprintln("bench export missing: " + fn_name);
        exit(1i32)
    };
    let jc = compile_fn_x86_64(&compiled.module.fns[fid]) else {
        e => {
            eprintln(("bench jit compile failed: " + e.as_str()).as_str());
            exit(1i32)
        }
    };
    let mut vm = GbcVm::instantiate(&compiled.module) else {
        _ => {
            eprintln("bench vm instantiate failed");
            exit(1i32)
        }
    };
    let mut db = NexusDb::new(1u32, [0u8; 32]);
    register_builtin_schemas(&mut db);

    // Warmup & single-run reference
    let w = vm.call_fn_id(&compiled.module, fid, args, &mut db, fuel_limit);
    let ops_per_run = w.fuel_used;

    // Timed GbcVm interpreter loop
    let t0 = monotonic();
    let mut vm_last = 0u64;
    for(0usize..runs) {
        _ => {
            let r = vm.call_fn_id(&compiled.module, fid, args, &mut db, fuel_limit);
            vm_last = r.value;
        }
    };
    let t1 = monotonic();
    let vm_ns = if(t1 > t0) { (t1 - t0) as u64 } else { 1u64 };

    // Timed native x86_64 GbcJit loop
    let (jst, jit_last, jit_ns) = run_jit_bench(&jc, args, fuel_limit as i64, runs);
    check(jst == JIT_STATUS_OK, label);
    check(jit_last == vm_last, label);

    let total_ops = ops_per_run * (runs as u64);
    let vm_mops = (total_ops * 1000u64) / vm_ns;
    let jit_mops = (total_ops * 1000u64) / jit_ns;
    let sp = format_speedup(vm_ns, jit_ns);

    let line = String::from("  [BENCH] ") + label + " (" + (runs as i64).to_string().as_str()
        + " runs, " + (total_ops as i64).to_string().as_str() + " ops): GbcVm="
        + ((vm_ns / 1000u64) as i64).to_string().as_str() + "us ("
        + (vm_mops as i64).to_string().as_str() + " Mops/s) vs GbcJit="
        + ((jit_ns / 1000u64) as i64).to_string().as_str() + "us ("
        + (jit_mops as i64).to_string().as_str() + " Mops/s) -> speedup=" + sp.as_str()
        + " [x64=" + (jc.code.len() as i64).to_string().as_str() + "B]";
    println(line.as_str());
    check(jit_ns < vm_ns, "GbcJit strictly faster than GbcVm interpreter");
}

fn main() {
    run_host({
        println("=== Native x86_64 GbcJit Live Hardware Parity & Trap Suite ===");

        // 1. Integer sum(1..10000) == 50005000
        let sum_src = "fn sum_to(n: i64) -> i64 {\n    let mut acc: i64 = 0;\n    for(1..n) {\n        i => { acc = acc + i; }\n    }\n    return acc;\n}\n";
        let mut a1: Vec<u64> = Vec::new();
        Vec::push(&mut a1, 10001u64);
        verify_script_parity("sum(1..10000)", sum_src, "sum_to", &a1, 10000000u64, true);

        // 2. Iterative Fibonacci fib(35) == 9227465
        let fib_src = "fn fib(n: i64) -> i64 {\n    let mut a: i64 = 0;\n    let mut b: i64 = 1;\n    for(0..n) {\n        _ => {\n            let next = a + b;\n            a = b;\n            b = next;\n        }\n    }\n    return a;\n}\n";
        let mut a2: Vec<u64> = Vec::new();
        Vec::push(&mut a2, 35u64);
        verify_script_parity("fib(35)", fib_src, "fib", &a2, 1000000u64, true);

        // 3. Multi-branch conditionals, modulo, division, multiplication
        let cond_src = "fn cond_mix(n: i64) -> i64 {\n    let mut acc: i64 = 0;\n    for(1..n) {\n        i => {\n            if (i % 15 == 0) {\n                acc = acc + i * 3;\n            } else if (i % 3 == 0) {\n                acc = acc + i;\n            } else if (i % 5 == 0) {\n                acc = acc - i;\n            } else {\n                acc = acc + (i / 2);\n            }\n        }\n    }\n    return acc;\n}\n";
        let mut a3: Vec<u64> = Vec::new();
        Vec::push(&mut a3, 2001u64);
        verify_script_parity("conditionals+div+rem(2000)", cond_src, "cond_mix", &a3, 10000000u64, true);

        // 4. Bitwise math (AND, OR, XOR, SHL, LSHR, ASHR, Select, Popcnt)
        let mut bw_mod = build_bitwise_gbc_module();
        let _ = bw_mod.optimize();
        let bw_jc = compile_fn_x86_64(&bw_mod.fns[0]) else {
            e => {
                eprintln(("bitwise jit compile failed: " + e.as_str()).as_str());
                exit(1i32)
            }
        };
        let mut bw_vm = GbcVm::instantiate(&bw_mod) else {
            _ => {
                eprintln("bw vm init failed");
                exit(1i32)
            }
        };
        let mut bw_db = NexusDb::new(1u32, [0u8; 32]);
        register_builtin_schemas(&mut bw_db);
        let mut a4: Vec<u64> = Vec::new();
        Vec::push(&mut a4, 123456789u64);
        Vec::push(&mut a4, 5000u64);
        let bw_vm_res = bw_vm.call_fn_id(&bw_mod, 0usize, &a4, &mut bw_db, 10000000u64);
        let (bw_st, bw_val, bw_fuel) = run_jit_once(&bw_jc, &a4, 10000000i64);
        check(bw_st == JIT_STATUS_OK, "bitwise status ok");
        check(bw_val == bw_vm_res.value, "bitwise bit-exact parity");
        check(bw_fuel == (bw_vm_res.fuel_used as i64), "bitwise exact fuel parity");
        let bw_msg = String::from("  [PASS] bitwise_xorshift+select+popcnt(5000) -> val=")
            + i64_of_u64(bw_val).to_string().as_str() + " (fuel=" + bw_fuel.to_string().as_str()
            + ", x64_bytes=" + (bw_jc.code.len() as i64).to_string().as_str() + ")";
        println(bw_msg.as_str());

        // 5. Float `f32` physics integration loop (addss/subss/mulss/divss/ucomiss/casts)
        let phys_src = "fn phys_sim(steps: i64) -> f32 {\n    let mut y: f32 = 10.0;\n    let mut vy: f32 = 0.0;\n    let dt: f32 = 0.016;\n    let g: f32 = 9.81;\n    for(0..steps) {\n        _ => {\n            vy = vy - g * dt;\n            y = y + vy * dt;\n            if (y < 0.0) {\n                y = 0.0;\n                vy = (0.0 - vy) * 0.85;\n            }\n        }\n    }\n    return y + vy * 0.5;\n}\n";
        let mut a5: Vec<u64> = Vec::new();
        Vec::push(&mut a5, 5000u64);
        verify_script_parity("f32_physics_bounce(5000)", phys_src, "phys_sim", &a5, 10000000u64, true);

        // 6. Heavy stack slots (8 mutable slots > 4 pinned GPRs -> exercises BOTH pinned & mem slots)
        let slots_src = "fn eight_slots(n: i64) -> i64 {\n    let mut s0: i64 = 1;\n    let mut s1: i64 = 2;\n    let mut s2: i64 = 3;\n    let mut s3: i64 = 4;\n    let mut s4: i64 = 5;\n    let mut s5: i64 = 6;\n    let mut s6: i64 = 7;\n    let mut s7: i64 = 8;\n    for(0..n) {\n        i => {\n            s0 = s0 + i;\n            s1 = s1 + s0 - s7;\n            s2 = s2 + s1;\n            s3 = s3 + s2;\n            s4 = s4 + s3;\n            s5 = s5 + s4;\n            s6 = s6 + s5;\n            s7 = (s7 + s6) % 10007;\n        }\n    }\n    return s0 + s1 + s2 + s3 + s4 + s5 + s6 + s7;\n}\n";
        let mut a6: Vec<u64> = Vec::new();
        Vec::push(&mut a6, 500u64);
        verify_script_parity("eight_slots_spill(500)", slots_src, "eight_slots", &a6, 10000000u64, true);

        // 7. Fuel-exhaustion trap parity on infinite loop `while(true)`
        let inf_src = "fn spin_forever() -> i64 {\n    let mut x: i64 = 0;\n    while (true) {\n        x = x + 1;\n    }\n    return x;\n}\n";
        let mut inf_c = compile_script(inf_src) else {
            _ => {
                eprintln("compile spin_forever failed");
                exit(1i32)
            }
        };
        let _ = inf_c.module.optimize();
        let inf_fid = inf_c.module.find_export("spin_forever") else {
            eprintln("spin_forever export missing");
            exit(1i32)
        };
        let inf_jc = compile_fn_x86_64(&inf_c.module.fns[inf_fid]) else {
            _ => {
                eprintln("spin_forever jit compile failed");
                exit(1i32)
            }
        };
        let mut inf_vm = GbcVm::instantiate(&inf_c.module) else {
            _ => {
                eprintln("spin_forever vm init failed");
                exit(1i32)
            }
        };
        let empty_args: Vec<u64> = Vec::new();
        let inf_vm_res = inf_vm.call_fn_id(&inf_c.module, inf_fid, &empty_args, &mut bw_db, 5000u64);
        let vm_fuel_trapped = match(inf_vm_res.status) { GbcStatus::FuelExhausted => true, _ => false };
        let (inf_st, _, inf_fuel_used) = run_jit_once(&inf_jc, &empty_args, 5000i64);
        check(vm_fuel_trapped, "GbcVm traps infinite loop with FuelExhausted");
        check(inf_st == JIT_STATUS_FUEL_EXHAUSTED, "GbcJit traps infinite loop with JIT_STATUS_FUEL_EXHAUSTED");
        check(inf_fuel_used == 5000i64, "GbcJit zeroes remaining fuel on FuelExhausted");
        println("  [PASS] infinite_loop_fuel_trap -> GbcVm=FuelExhausted, GbcJit=JIT_STATUS_FUEL_EXHAUSTED (fuel_used=5000)");

        // 8. Division-by-zero & remainder-by-zero trap safety (NO SIGFPE!)
        let divz_src = "fn safe_div(a: i64, b: i64) -> i64 {\n    return a / b;\n}\nfn safe_rem(a: i64, b: i64) -> i64 {\n    return a % b;\n}\n";
        let mut dz_c = compile_script(divz_src) else {
            _ => {
                eprintln("compile divz failed");
                exit(1i32)
            }
        };
        let _ = dz_c.module.optimize();
        let dz_fid = dz_c.module.find_export("safe_div") else {
            eprintln("safe_div missing");
            exit(1i32)
        };
        let rz_fid = dz_c.module.find_export("safe_rem") else {
            eprintln("safe_rem missing");
            exit(1i32)
        };
        let dz_jc = compile_fn_x86_64(&dz_c.module.fns[dz_fid]) else {
            _ => {
                eprintln("safe_div jit compile failed");
                exit(1i32)
            }
        };
        let rz_jc = compile_fn_x86_64(&dz_c.module.fns[rz_fid]) else {
            _ => {
                eprintln("safe_rem jit compile failed");
                exit(1i32)
            }
        };
        let mut dz_vm = GbcVm::instantiate(&dz_c.module) else {
            _ => {
                eprintln("dz vm init failed");
                exit(1i32)
            }
        };
        let mut dz_args: Vec<u64> = Vec::new();
        Vec::push(&mut dz_args, 42u64);
        Vec::push(&mut dz_args, 0u64);
        let dz_vm_res = dz_vm.call_fn_id(&dz_c.module, dz_fid, &dz_args, &mut bw_db, 1000u64);
        let rz_vm_res = dz_vm.call_fn_id(&dz_c.module, rz_fid, &dz_args, &mut bw_db, 1000u64);
        let dz_vm_err = match(dz_vm_res.status) { GbcStatus::RuntimeError => true, _ => false };
        let rz_vm_err = match(rz_vm_res.status) { GbcStatus::RuntimeError => true, _ => false };
        let (dz_st, _, _) = run_jit_once(&dz_jc, &dz_args, 1000i64);
        let (rz_st, _, _) = run_jit_once(&rz_jc, &dz_args, 1000i64);
        check(dz_vm_err and { dz_st == JIT_STATUS_TRAP_DIV_ZERO }, "div-by-zero traps cleanly without SIGFPE");
        check(rz_vm_err and { rz_st == JIT_STATUS_TRAP_DIV_ZERO }, "rem-by-zero traps cleanly without SIGFPE");
        println("  [PASS] div_by_zero & rem_by_zero -> GbcVm=RuntimeError, GbcJit=JIT_STATUS_TRAP_DIV_ZERO (no SIGFPE)");

        // 8b. INT64_MIN / -1 and INT64_MIN % -1 safety (NO SIGFPE!)
        let mut min_args: Vec<u64> = Vec::new();
        Vec::push(&mut min_args, 9223372036854775808u64); // INT64_MIN
        Vec::push(&mut min_args, 18446744073709551615u64); // -1
        let (min_div_st, _, _) = run_jit_once(&dz_jc, &min_args, 1000i64);
        let (min_rem_st, min_rem_val, _) = run_jit_once(&rz_jc, &min_args, 1000i64);
        check(min_div_st == JIT_STATUS_TRAP_DIV_ZERO, "INT64_MIN / -1 traps cleanly without SIGFPE");
        check(min_rem_st == JIT_STATUS_OK and { min_rem_val == 0u64 }, "INT64_MIN % -1 == 0 without SIGFPE");
        println("  [PASS] int64_min_div_rem_guards -> INT64_MIN/-1=TRAP, INT64_MIN%-1=0 (no SIGFPE)");

        // 8c. Float<->Int casts + float comparisons (`f32(i)`, `i64(x)`, `<=`, `>=`, `==`, `!=`)
        let cast_src = "fn cast_loop(n: i64) -> i64 {\n    let mut acc: f32 = 0.25;\n    for(1..n) {\n        i => {\n            let fi = f32(i);\n            if (fi >= 10.0) {\n                acc = acc + fi / 4.0;\n            } else {\n                acc = acc + fi * 1.5;\n            }\n        }\n    }\n    return i64(acc);\n}\n";
        let mut a_cast: Vec<u64> = Vec::new();
        Vec::push(&mut a_cast, 500u64);
        verify_script_parity("casts_and_f32_cmp(500)", cast_src, "cast_loop", &a_cast, 1000000u64, true);

        // 9. Graceful bailout on host call (`log(...)`) -> seamless fallback to GbcVm
        let host_src = "fn host_fn(x: i64) -> i64 {\n    log(\"hi\");\n    return x + 1;\n}\n";
        let mut h_c = compile_script(host_src) else {
            _ => {
                eprintln("compile host_fn failed");
                exit(1i32)
            }
        };
        let _ = h_c.module.optimize();
        let h_fid = h_c.module.find_export("host_fn") else {
            eprintln("host_fn missing");
            exit(1i32)
        };
        check(not(is_jit_eligible(&h_c.module.fns[h_fid])), "host call function bails out of JIT");
        check(compile_fn_x86_64(&h_c.module.fns[h_fid]).is_err(), "compile_fn_x86_64 returns Err on host call");
        println("  [PASS] graceful_bailout -> host callback function cleanly falls back to GbcVm");

        println("=== Wall-Clock Benchmark: GbcVm Interpreter vs Native x86_64 GbcJit ===");
        benchmark_kernel("sum(1..10000)", sum_src, "sum_to", &a1, 500usize, 10000000u64);
        benchmark_kernel("f32_physics(5000)", phys_src, "phys_sim", &a5, 300usize, 10000000u64);
        benchmark_kernel("cond_mix(2000)", cond_src, "cond_mix", &a3, 400usize, 10000000u64);

        println("ALL NATIVE x86_64 JIT TESTS & BENCHMARKS PASSED!");
        ()
    })
}
EOF

sed -n '/^\/\/ (The packages it needs/,$p' "$STAGE_DIR/main.glorious" >> "$STAGE_DIR/jit_runner.glorious"

echo "[4/5] Compiling & linking native x86_64 JIT test/benchmark binary via glorious2 native --link-arg..."
"$GLORIOUS2" native "$STAGE_DIR/jit_runner.glorious" \
    --opt 2 \
    --library "$REPO_ROOT/library" \
    --cache-dir "$CACHE_DIR" \
    --link-arg "$OUT_DIR/jit_exec.o" \
    --link-arg "$OUT_DIR/jit_bench.o" \
    -o "$OUT_DIR/gbc_jit_bench"

echo "[5/5] Executing real x86_64 JIT test & benchmark binary..."
"$OUT_DIR/gbc_jit_bench"
