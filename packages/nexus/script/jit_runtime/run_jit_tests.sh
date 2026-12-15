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
use covey_math::{Vec3};
use nexus_db::{NexusDb, register_builtin_schemas};
use nexus_script::{GbcModule, GbcVm, GbcStatus, ScriptContext, ScriptCommand, ScriptConsole,
    PendingSignal, compile_script, compile_fn_x86_64, is_jit_eligible, JIT_STATUS_OK,
    JIT_STATUS_FUEL_EXHAUSTED, JIT_STATUS_TRAP_DIV_ZERO, JitCode};
use nexus_script::gbc_jit::{JIT_STATUS_TRAP_HOST};
use nexus_script::gbc_vm::{GbcFn, GbcBlock, GbcInst, GbcTerm, GBC_NONE_U32, TY_I64, TY_I1, TY_F32,
    u64_of_i64, i64_of_u64, u64_from_f32, f32_from_u64};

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

    fn gbc_jit_verify_and_run_world(
        code: usize,
        code_len: usize,
        reg_count: usize,
        ret_out_reg: usize,
        slot_count: usize,
        param_regs: usize,
        param_vals: usize,
        param_count: usize,
        fuel_limit: i64,
        ext_kinds: usize,
        ext_count: usize,
        world_f32_bits: usize,
        extra_host_fuel_cost: i64,
        cmd_log: usize,
        cmd_log_cap: usize,
        out_cmd_count: usize,
        out_total_host_calls: usize,
        out_value: usize,
        out_fuel_used: usize
    ) -> i64;

    fn gbc_jit_bench_world_loop(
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
        ext_kinds: usize,
        ext_count: usize,
        world_f32_bits: usize,
        out_value: usize,
        out_total_host_calls: usize,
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

fn map_ext_kinds(module: &GbcModule) -> Vec<u32> {
    let mut kinds: Vec<u32> = Vec::with_capacity(module.ext_names.len());
    for(0usize..module.ext_names.len()) {
        i => {
            let n = String::as_str(&module.ext_names[i]);
            let k = if(n == "sinf") { 1u32 }
            else if(n == "cosf") { 2u32 }
            else if(n == "fabsf") { 3u32 }
            else if(n == "sqrtf") { 4u32 }
            else if(n == "fminf") { 5u32 }
            else if(n == "fmaxf") { 6u32 }
            else if(n == "sc_clamp") { 7u32 }
            else if(n == "sc_lerp") { 8u32 }
            else if(n == "sc_time") { 9u32 }
            else if(n == "sc_dt") { 10u32 }
            else if(n == "sc_pos_x") { 11u32 }
            else if(n == "sc_pos_y") { 12u32 }
            else if(n == "sc_pos_z") { 13u32 }
            else if(n == "sc_set_position") { 14u32 }
            else if(n == "sc_set_rotation") { 15u32 }
            else if(n == "sc_rotate_by") { 16u32 }
            else if(n == "sc_set_color") { 17u32 }
            else if(n == "sc_set_emissive") { 18u32 }
            else if(n == "sc_set_light") { 19u32 }
            else if(n == "sc_floor") { 20u32 }
            else if(n == "sc_ceil") { 21u32 }
            else if(n == "sc_player_dist") { 22u32 }
            else { 0u32 };
            Vec::push(&mut kinds, k);
        }
    };
    kinds
}

fn pack_world_f32_bits(ctx: &ScriptContext) -> Vec<u32> {
    let mut w: Vec<u32> = Vec::with_capacity(6usize);
    Vec::push(&mut w, u64_from_f32(ctx.time) as u32);
    Vec::push(&mut w, u64_from_f32(ctx.dt) as u32);
    Vec::push(&mut w, u64_from_f32(ctx.position.x) as u32);
    Vec::push(&mut w, u64_from_f32(ctx.position.y) as u32);
    Vec::push(&mut w, u64_from_f32(ctx.position.z) as u32);
    Vec::push(&mut w, u64_from_f32(ctx.player_dist) as u32);
    w
}

fn run_jit_world_once(
    jc: &JitCode,
    args: &Vec<u64>,
    fuel_limit: i64,
    ext_kinds: &Vec<u32>,
    world_bits: &Vec<u32>,
    extra_host_fuel_cost: i64,
    cmd_log: &mut Vec<u64>,
    cmd_log_cap: usize
) -> (i64, u64, i64, u64, u64) {
    let mut out_val: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_val, 0u64);
    let mut out_fuel: Vec<i64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_fuel, 0i64);
    let mut out_cmds: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_cmds, 0u64);
    let mut out_total: Vec<u64> = Vec::with_capacity(1usize);
    Vec::push(&mut out_total, 0u64);
    let pcnt = if(jc.param_regs.len() < args.len()) { jc.param_regs.len() } else { args.len() };
    let st = unsafe {
        gbc_jit_verify_and_run_world(
            vec_u8_addr(&jc.code),
            jc.code.len(),
            jc.reg_count,
            jc.ret_out_reg,
            jc.slot_count,
            vec_u32_addr(&jc.param_regs),
            vec_u64_addr(args),
            pcnt,
            fuel_limit,
            vec_u32_addr(ext_kinds),
            ext_kinds.len(),
            vec_u32_addr(world_bits),
            extra_host_fuel_cost,
            vec_u64_addr(cmd_log),
            cmd_log_cap,
            vec_u64_addr(&out_cmds),
            vec_u64_addr(&out_total),
            vec_u64_addr(&out_val),
            vec_i64_addr(&out_fuel)
        )
    };
    (st, out_val[0], out_fuel[0], out_cmds[0], out_total[0])
}

fn check_world_cmd_parity(
    module: &GbcModule,
    cmd: &ScriptCommand,
    cmd_log: &Vec<u64>,
    idx: usize
) / Console + Process {
    let base = idx * 8usize;
    let ext_id = cmd_log[base] as usize;
    let argc = cmd_log[base + 1usize];
    let a0 = cmd_log[base + 3usize];
    let a1 = cmd_log[base + 4usize];
    let a2 = cmd_log[base + 5usize];
    let a3 = cmd_log[base + 6usize];
    let a4 = cmd_log[base + 7usize];
    check(ext_id < module.ext_names.len(), "host cmd ext_id in bounds");
    let ename = String::as_str(&module.ext_names[ext_id]);
    match(cmd) {
        ScriptCommand::SetPosition(v) => {
            check(ename == "sc_set_position" and { argc == 3u64 }, "SetPosition ext_id/argc");
            check(a0 == u64_from_f32(v.x), "SetPosition.x bit-exact");
            check(a1 == u64_from_f32(v.y), "SetPosition.y bit-exact");
            check(a2 == u64_from_f32(v.z), "SetPosition.z bit-exact");
        },
        ScriptCommand::SetRotation(v) => {
            check(ename == "sc_set_rotation" and { argc == 3u64 }, "SetRotation ext_id/argc");
            check(a0 == u64_from_f32(v.x), "SetRotation.x bit-exact");
            check(a1 == u64_from_f32(v.y), "SetRotation.y bit-exact");
            check(a2 == u64_from_f32(v.z), "SetRotation.z bit-exact");
        },
        ScriptCommand::RotateBy(v) => {
            check(ename == "sc_rotate_by" and { argc == 3u64 }, "RotateBy ext_id/argc");
            check(a0 == u64_from_f32(v.x), "RotateBy.x bit-exact");
            check(a1 == u64_from_f32(v.y), "RotateBy.y bit-exact");
            check(a2 == u64_from_f32(v.z), "RotateBy.z bit-exact");
        },
        ScriptCommand::SetColor(r, g, b, a) => {
            check(ename == "sc_set_color" and { argc == 4u64 }, "SetColor ext_id/argc");
            check(a0 == u64_from_f32(*r), "SetColor.r bit-exact");
            check(a1 == u64_from_f32(*g), "SetColor.g bit-exact");
            check(a2 == u64_from_f32(*b), "SetColor.b bit-exact");
            check(a3 == u64_from_f32(*a), "SetColor.a bit-exact");
        },
        ScriptCommand::SetEmissive(r, g, b, a) => {
            check(ename == "sc_set_emissive" and { argc == 4u64 }, "SetEmissive ext_id/argc");
            check(a0 == u64_from_f32(*r), "SetEmissive.r bit-exact");
            check(a1 == u64_from_f32(*g), "SetEmissive.g bit-exact");
            check(a2 == u64_from_f32(*b), "SetEmissive.b bit-exact");
            check(a3 == u64_from_f32(*a), "SetEmissive.a bit-exact");
        },
        ScriptCommand::SetLight(r, g, b, intensity, range) => {
            check(ename == "sc_set_light" and { argc == 5u64 }, "SetLight ext_id/argc");
            check(a0 == u64_from_f32(*r), "SetLight.r bit-exact");
            check(a1 == u64_from_f32(*g), "SetLight.g bit-exact");
            check(a2 == u64_from_f32(*b), "SetLight.b bit-exact");
            check(a3 == u64_from_f32(*intensity), "SetLight.intensity bit-exact");
            check(a4 == u64_from_f32(*range), "SetLight.range bit-exact");
        },
        _ => check(false, "unexpected ScriptCommand variant in world parity check")
    };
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

        // 9. Graceful bailout on sandbox heap struct opcodes -> seamless fallback to GbcVm
        let struct_src = "struct Point { x: f32, y: f32 }\nfn with_struct(a: f32) -> f32 {\n    let p = Point { x: a, y: 2.0 };\n    return p.x + p.y;\n}\n";
        let mut h_c = compile_script(struct_src) else {
            _ => {
                eprintln("compile with_struct failed");
                exit(1i32)
            }
        };
        let _ = h_c.module.optimize();
        let h_fid = h_c.module.find_export("with_struct") else {
            eprintln("with_struct missing");
            exit(1i32)
        };
        check(not(is_jit_eligible(&h_c.module.fns[h_fid])), "sandbox struct function bails out of JIT");
        check(compile_fn_x86_64(&h_c.module.fns[h_fid]).is_err(), "compile_fn_x86_64 returns Err on sandbox struct");
        println("  [PASS] graceful_bailout -> sandbox heap struct cleanly falls back to GbcVm");

        // 10. Real World `on_update` HoverBob + Spinner Script via x86_64 Host-Call Trampoline!
        let world_src = "fn on_update(dt: f32) {\n    let t = time();\n    let phase = t * 1.8 + dt;\n    let y = 1.25 + sin(t * 2.2) * 0.35;\n    let sway = cos(t * 1.1) * 0.15;\n    let rad = sqrt(abs(sway * sway + 0.25));\n    let glow = clamp(0.4 + 0.35 * sin(phase * 2.0) + rad * 0.1, 0.1, 1.0);\n    set_position(pos_x() + sway, y, pos_z());\n    set_rotation(sway, t * 0.4, 0.0);\n    rotate_by(0.0, 1.8 * dt, 0.0);\n    set_color(0.25, glow, 0.95, 1.0);\n    set_emissive(0.15, glow, 0.95, 1.0);\n    set_light(0.25, glow, 0.95, 2.5 + glow, 10.0);\n}\n";
        let mut wc = compile_script(world_src) else {
            _ => {
                eprintln("compile world on_update failed");
                exit(1i32)
            }
        };
        let _ = wc.module.optimize();
        let wfid = wc.module.find_export("on_update") else {
            eprintln("world on_update export missing");
            exit(1i32)
        };
        check(is_jit_eligible(&wc.module.fns[wfid]), "world on_update is JIT-eligible");
        let wjc = compile_fn_x86_64(&wc.module.fns[wfid]) else {
            e => {
                eprintln(("world on_update jit compile failed: " + e.as_str()).as_str());
                exit(1i32)
            }
        };
        check(wjc.allows_host_calls, "world on_update JitCode.allows_host_calls == true");
        check(wjc.host_call_count >= 14usize, "world on_update host_call_count >= 14");

        let wctx = ScriptContext::new(1.73f32, 0.016f32, Vec3::new(2.5f32, 1.25f32, -3.5f32), 4.2f32, false, 7u64);
        let wbits = pack_world_f32_bits(&wctx);
        let wkinds = map_ext_kinds(&wc.module);
        let mut wargs: Vec<u64> = Vec::new();
        Vec::push(&mut wargs, u64_from_f32(0.016f32));

        let mut wvm = GbcVm::instantiate(&wc.module) else {
            _ => {
                eprintln("world vm instantiate failed");
                exit(1i32)
            }
        };
        let mut wsignals: Vec<PendingSignal> = Vec::new();
        let mut wconsole = ScriptConsole::new();
        let wvm_res = wvm.call_script_fn(&wc.module, wfid, &wargs, 1u64, &wctx, &mut wsignals, &mut wconsole, &mut bw_db, 10000u64);
        let wvm_ok = match(wvm_res.status) { GbcStatus::Success => true, _ => false };
        check(wvm_ok, "world on_update GbcVm success");
        check(wvm.commands.len() == 6usize, "world on_update emits 6 commands");

        let mut cmd_log: Vec<u64> = Vec::filled(64usize * 8usize, 0u64);
        let (wst, _, wfuel, wcmd_cnt, wtotal_calls) = run_jit_world_once(
            &wjc, &wargs, 10000i64, &wkinds, &wbits, 0i64, &mut cmd_log, 64usize
        );
        check(wst == JIT_STATUS_OK, "world on_update GbcJit status OK");
        check(wfuel == (wvm_res.fuel_used as i64), "world on_update EXACT fuel parity");
        check((wcmd_cnt as usize) == wvm.commands.len(), "world on_update exact command count");
        check((wtotal_calls as usize) == wjc.host_call_count, "world on_update exact total host call count");
        for(0usize..wvm.commands.len()) {
            ci => check_world_cmd_parity(&wc.module, &wvm.commands[ci], &cmd_log, ci);
        };
        let wmsg = String::from("  [PASS] world_on_update_host_trampoline -> 6/6 cmds bit-exact (")
            + (wtotal_calls as i64).to_string().as_str() + " host calls, fuel="
            + wfuel.to_string().as_str() + ", x64_bytes=" + (wjc.code.len() as i64).to_string().as_str() + ")";
        println(wmsg.as_str());

        // 11. Mid-Block Fuel-Exhaustion Trap Parity Across Host Calls + Host Fuel Deduction + NULL Guard
        let mut trap_budgets: Vec<i64> = Vec::new();
        Vec::push(&mut trap_budgets, 1i64);
        Vec::push(&mut trap_budgets, 12i64);
        Vec::push(&mut trap_budgets, 25i64);
        Vec::push(&mut trap_budgets, wfuel - 1i64);
        for(0usize..trap_budgets.len()) {
            bi => {
                let lim = trap_budgets[bi];
                let mut tsignals: Vec<PendingSignal> = Vec::new();
                let mut tconsole = ScriptConsole::new();
                let tvm_res = wvm.call_script_fn(
                    &wc.module, wfid, &wargs, 1u64, &wctx, &mut tsignals, &mut tconsole, &mut bw_db, lim as u64
                );
                let tvm_trapped = match(tvm_res.status) { GbcStatus::FuelExhausted => true, _ => false };
                let mut tlog: Vec<u64> = Vec::filled(64usize * 8usize, 0u64);
                let (tst, _, tfuel, tcmds, _) = run_jit_world_once(
                    &wjc, &wargs, lim, &wkinds, &wbits, 0i64, &mut tlog, 64usize
                );
                check(tvm_trapped, "GbcVm mid-block host fuel trap");
                check(tst == JIT_STATUS_FUEL_EXHAUSTED, "GbcJit mid-block host fuel trap");
                check(tfuel == lim, "GbcJit zeroes remaining fuel on host-block fuel exhaustion");
                check((tcmds as usize) == wvm.commands.len(), "EXACT same host commands executed before trap");
                for(0usize..wvm.commands.len()) {
                    ci => check_world_cmd_parity(&wc.module, &wvm.commands[ci], &tlog, ci);
                };
            }
        };
        // Host-initiated fuel exhaustion (host callback itself deducts 25 fuel/call on 120 budget)
        let mut hlog: Vec<u64> = Vec::filled(64usize * 8usize, 0u64);
        let (hf_st, _, hf_used, _, hf_calls) = run_jit_world_once(
            &wjc, &wargs, 120i64, &wkinds, &wbits, 25i64, &mut hlog, 64usize
        );
        check(hf_st == JIT_STATUS_FUEL_EXHAUSTED, "host-initiated fuel exhaustion propagates immediately");
        check(hf_used == 120i64, "host-initiated fuel exhaustion zeroes fuel_ptr");
        check(hf_calls < wtotal_calls, "host-initiated fuel trap aborts before completing all host calls");
        // NULL trampoline safety via legacy `nexus_jit_call_handle`
        let (null_st, _, _) = run_jit_once(&wjc, &wargs, 10000i64);
        check(null_st == JIT_STATUS_TRAP_HOST, "NULL host_fn safely returns JIT_STATUS_TRAP_HOST (no crash)");
        println("  [PASS] host_trampoline_fuel_traps -> exact mid-block trap parity + host-fuel-abort + NULL guard");

        println("=== Wall-Clock Benchmark: GbcVm Interpreter vs Native x86_64 GbcJit ===");
        benchmark_kernel("sum(1..10000)", sum_src, "sum_to", &a1, 500usize, 10000000u64);
        benchmark_kernel("f32_physics(5000)", phys_src, "phys_sim", &a5, 300usize, 10000000u64);
        benchmark_kernel("cond_mix(2000)", cond_src, "cond_mix", &a3, 400usize, 10000000u64);

        // Benchmark 4: Mixed Native Arithmetic + Host Calls (`on_update` Wave Loop)
        let mixed_src = "fn wave_update(steps: i64, dt: f32) -> f32 {\n    let mut phase: f32 = 0.0;\n    let mut acc: f32 = 0.0;\n    let base_t = time();\n    for(0..steps) {\n        i => {\n            phase = phase + dt * 1.75;\n            let t = base_t + phase;\n            let s = sin(t);\n            let c = cos(t * 0.5);\n            let w = clamp(0.5 + 0.4 * s + 0.1 * c, 0.0, 1.0);\n            let r = sqrt(abs(s * s + c * c));\n            acc = acc + w * r * 0.25 + (f32(i) * 0.0001);\n        }\n    }\n    set_position(pos_x(), acc, pos_z());\n    set_color(clamp(acc * 0.01, 0.0, 1.0), 0.75, 0.95, 1.0);\n    return acc;\n}\n";
        let mut mc = compile_script(mixed_src) else {
            _ => {
                eprintln("compile wave_update failed");
                exit(1i32)
            }
        };
        let _ = mc.module.optimize();
        let mfid = mc.module.find_export("wave_update") else {
            eprintln("wave_update export missing");
            exit(1i32)
        };
        let mjc = compile_fn_x86_64(&mc.module.fns[mfid]) else {
            e => {
                eprintln(("wave_update jit compile failed: " + e.as_str()).as_str());
                exit(1i32)
            }
        };
        let mkinds = map_ext_kinds(&mc.module);
        let mut margs: Vec<u64> = Vec::new();
        Vec::push(&mut margs, 200u64);
        Vec::push(&mut margs, u64_from_f32(0.016f32));
        let mut mvm = GbcVm::instantiate(&mc.module) else {
            _ => {
                eprintln("wave_update vm instantiate failed");
                exit(1i32)
            }
        };
        let mut msignals: Vec<PendingSignal> = Vec::new();
        let mut mconsole = ScriptConsole::new();
        let mw = mvm.call_script_fn(&mc.module, mfid, &margs, 1u64, &wctx, &mut msignals, &mut mconsole, &mut bw_db, 1000000u64);
        let m_ops = mw.fuel_used;
        let m_runs = 200usize;

        let mt0 = monotonic();
        let mut mvm_last = 0u64;
        for(0usize..m_runs) {
            _ => {
                let mut rs: Vec<PendingSignal> = Vec::new();
                let mut rc = ScriptConsole::new();
                let r = mvm.call_script_fn(&mc.module, mfid, &margs, 1u64, &wctx, &mut rs, &mut rc, &mut bw_db, 1000000u64);
                mvm_last = r.value;
            }
        };
        let mt1 = monotonic();
        let mvm_ns = if(mt1 > mt0) { (mt1 - mt0) as u64 } else { 1u64 };

        let mut mjit_val: Vec<u64> = Vec::filled(1usize, 0u64);
        let mut mjit_calls: Vec<u64> = Vec::filled(1usize, 0u64);
        let mut mjit_ns_box: Vec<u64> = Vec::filled(1usize, 0u64);
        let mpcnt = if(mjc.param_regs.len() < margs.len()) { mjc.param_regs.len() } else { margs.len() };
        let mst = unsafe {
            gbc_jit_bench_world_loop(
                vec_u8_addr(&mjc.code),
                mjc.code.len(),
                mjc.reg_count,
                mjc.ret_out_reg,
                mjc.slot_count,
                vec_u32_addr(&mjc.param_regs),
                vec_u64_addr(&margs),
                mpcnt,
                1000000i64,
                m_runs,
                vec_u32_addr(&mkinds),
                mkinds.len(),
                vec_u32_addr(&wbits),
                vec_u64_addr(&mjit_val),
                vec_u64_addr(&mjit_calls),
                vec_u64_addr(&mjit_ns_box)
            )
        };
        check(mst == JIT_STATUS_OK, "wave_update bench JIT status OK");
        check(mjit_val[0] == mvm_last, "wave_update mixed arithmetic+host bit-exact parity");
        let mjit_ns = mjit_ns_box[0];
        let mtotal_ops = m_ops * (m_runs as u64);
        let mvm_mops = (mtotal_ops * 1000u64) / mvm_ns;
        let mjit_mops = (mtotal_ops * 1000u64) / mjit_ns;
        let msp = format_speedup(mvm_ns, mjit_ns);
        let mline = String::from("  [BENCH] mixed_arith+host_calls(200x200) (")
            + (m_runs as i64).to_string().as_str() + " runs, "
            + (mtotal_ops as i64).to_string().as_str() + " ops, "
            + (mjit_calls[0] as i64).to_string().as_str() + " host calls): GbcVm="
            + ((mvm_ns / 1000u64) as i64).to_string().as_str() + "us ("
            + (mvm_mops as i64).to_string().as_str() + " Mops/s) vs GbcJit="
            + ((mjit_ns / 1000u64) as i64).to_string().as_str() + "us ("
            + (mjit_mops as i64).to_string().as_str() + " Mops/s) -> speedup=" + msp.as_str()
            + " [x64=" + (mjc.code.len() as i64).to_string().as_str() + "B]";
        println(mline.as_str());
        check(mjit_ns < mvm_ns, "GbcJit+host-trampoline strictly faster than GbcVm interpreter");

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
