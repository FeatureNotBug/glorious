#!/bin/sh
# End-to-end verification suite for Glorious's 3 direct backends:
#   1. CUDA/PTX (sm_86 live on NVIDIA GPU + Blackwell sm_100a/sm_120a PTX 8.7/8.8)
#   2. Direct binary SPIR-V 1.5 (spirv-val + live Vulkan 1.2 Compute)
#   3. Direct x86-64 ELF64 .o (zero LLVM, zero assembler, native execution)
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
if [ -n "${GLORIOUS:-}" ]; then
    :
elif [ -x "$root/build/bootstrap/glorious2" ]; then
    GLORIOUS="$root/build/bootstrap/glorious2"
elif command -v glorious2-base >/dev/null 2>&1; then
    GLORIOUS=$(command -v glorious2-base)
elif command -v glorious2 >/dev/null 2>&1; then
    GLORIOUS=$(command -v glorious2)
else
    GLORIOUS="$root/build/bootstrap/glorious2"
fi
TMP="${TMPDIR:-/tmp}/glo-multi-$$"
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

echo "=== 1. Direct CUDA/PTX Backend (sm_86 + Blackwell sm_100a / sm_120a) ==="
"$GLORIOUS" ptx tests/gpu/kernels.glorious --sm sm_86 -o "$TMP/kernels.ptx" --stats
"$GLORIOUS" ptx tests/gpu/blackwell_megakernel.glorious --sm sm_100a -o "$TMP/bw100a.ptx" --stats
"$GLORIOUS" ptx tests/gpu/blackwell_megakernel.glorious --sm sm_120a -o "$TMP/bw120a.ptx" --stats

for tok in ".version 8.7" ".target sm_100a" "setmaxnreg.dec" "setmaxnreg.inc" "elect.sync" "cp.async.bulk" "mbarrier.arrive.expect_tx" "tcgen05.alloc" "tcgen05.mma" "tcgen05.commit" "tcgen05.dealloc"; do
    grep -q "$tok" "$TMP/bw100a.ptx" || { echo "MISSING Blackwell token in sm_100a: $tok"; exit 1; }
done
grep -q "\.version 8.8" "$TMP/bw120a.ptx" && grep -q "\.target sm_120a" "$TMP/bw120a.ptx"
echo "PASS: Blackwell sm_100a (PTX 8.7) & sm_120a (PTX 8.8) independent-warp megakernel verified!"

if [ -e /usr/lib/libcuda.so.1 ] || [ -e /usr/lib64/libcuda.so.1 ]; then
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/run_cuda_live.glorious -o "$TMP/run_cuda_live"
    timeout 15 "$TMP/run_cuda_live" "$TMP/kernels.ptx"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/single_file_cuda.glorious -o "$TMP/single_file_cuda"
    timeout 15 "$TMP/single_file_cuda"
    GLORIOUS_BACKEND=x86 "$GLORIOUS" native tests/gpu/single_file_cuda.glorious -o "$TMP/single_file_cuda_x86"
    timeout 15 "$TMP/single_file_cuda_x86"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/rtx3080_bench.glorious -o "$TMP/rtx3080_bench"
    timeout 30 "$TMP/rtx3080_bench"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/rich_gpu_and_simd.glorious -o "$TMP/rich_gpu_simd"
    timeout 15 "$TMP/rich_gpu_simd"
    GLORIOUS_BACKEND=x86 "$GLORIOUS" native tests/gpu/rich_gpu_and_simd.glorious -o "$TMP/rich_gpu_simd_x86"
    timeout 15 "$TMP/rich_gpu_simd_x86"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/ptx_tuple_returns.glorious -o "$TMP/ptx_tuple_returns"
    timeout 15 "$TMP/ptx_tuple_returns"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/ptx_exact_cap_block_param.glorious -o "$TMP/ptx_exact_cap_block_param"
    timeout 15 "$TMP/ptx_exact_cap_block_param"
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/tensor_llm_3dgs.glorious -o "$TMP/tensor_llm_3dgs"
    timeout 15 "$TMP/tensor_llm_3dgs"
    GLORIOUS_BACKEND=x86 "$GLORIOUS" native tests/gpu/tensor_llm_3dgs.glorious -o "$TMP/tensor_llm_3dgs_x86"
    timeout 15 "$TMP/tensor_llm_3dgs_x86"
fi

echo "=== 2. Direct Binary SPIR-V 1.5 Backend (Compute + Graphics) ==="
"$GLORIOUS" spirv tests/gpu/spv_compute.glorious -o "$TMP/compute.spv" --stats
"$GLORIOUS" spirv tests/gpu/spv_graphics.glorious -o "$TMP/graphics.spv" --stats
if command -v spirv-val >/dev/null 2>&1; then
    spirv-val --target-env vulkan1.2 "$TMP/compute.spv"
    spirv-val --target-env vulkan1.2 "$TMP/graphics.spv"
    echo "PASS: spirv-val validated compute.spv (SAXPY + Subgroup + Workgroup + strict f16) and graphics.spv (Vertex + Fragment)!"
fi
if [ -e /usr/lib/libvulkan.so ] || [ -e /usr/lib64/libvulkan.so ] || [ -e /usr/lib/libvulkan.so.1 ] || [ -e /usr/lib64/libvulkan.so.1 ]; then
    XDG_CACHE_HOME="$TMP/cache" "$GLORIOUS" native tests/gpu/single_file_vulkan.glorious -o "$TMP/single_file_vulkan"
    timeout 15 "$TMP/single_file_vulkan"
    GLORIOUS_BACKEND=x86 "$GLORIOUS" native tests/gpu/single_file_vulkan.glorious -o "$TMP/single_file_vulkan_x86"
    timeout 15 "$TMP/single_file_vulkan_x86"
fi
if [ -e /usr/include/vulkan/vulkan.h ] && { [ -e /usr/lib/libvulkan.so ] || [ -e /usr/lib64/libvulkan.so ]; }; then
    cc -O2 tests/gpu/run_vulkan_live.c -o "$TMP/run_vulkan_live" -lvulkan -lm
    "$TMP/run_vulkan_live" "$TMP/compute.spv"
fi

echo "=== 3. Direct x86-64 ELF64 .o Backend (zero LLVM, zero as) ==="
"$GLORIOUS" x86 tests/x86/x86_suite.glorious --lib -o "$TMP/x86_lib.o" --stats
"$GLORIOUS" x86 tests/x86/x86_suite.glorious -o "$TMP/x86_exe.o" --stats
cc "$TMP/x86_lib.o" tests/x86/driver.c -o "$TMP/x86_driver" -lm
"$TMP/x86_driver"
cc "$TMP/x86_exe.o" -o "$TMP/x86_exe"
"$TMP/x86_exe"
echo "PASS: standalone x86-64 ELF64 executable exited 0!"

echo "=== 4. Shared SSA IR -> Strict C99 Backend (-std=c99 -Wall -Wextra -Werror) ==="
"$GLORIOUS" c tests/x86/x86_suite.glorious --lib -o "$TMP/ssa_lib.c" --stats
"$GLORIOUS" c tests/x86/x86_suite.glorious -o "$TMP/ssa_exe.c" --stats
grep -q "SSA -> C99 backend" "$TMP/ssa_lib.c"
cc -std=c99 -O2 -Wall -Wextra -Werror "$TMP/ssa_lib.c" tests/x86/driver.c -o "$TMP/ssa_c_driver" -lm
"$TMP/ssa_c_driver"
cc -std=c99 -O2 -Wall -Wextra -Werror "$TMP/ssa_exe.c" -o "$TMP/ssa_c_exe" -lm
"$TMP/ssa_c_exe"
echo "PASS: Shared SSA IR -> strict C99 (-Wall -Wextra -Werror) library & standalone executable!"

echo "=== 5. Direct Binary WebAssembly 1.0 (.wasm) & WebGPU WGSL Compute Backends ==="
"$GLORIOUS" wasm tests/x86/x86_suite.glorious --lib -o "$TMP/suite.wasm" --stats
if command -v node >/dev/null 2>&1; then
    node -e '
const fs = require("fs");
const e = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(process.argv[1]))).exports;
const ck = (n, g, x) => { if (g !== x) { console.error("FAIL " + n + ": " + g + " != " + x); process.exit(1); } };
const ckf = (n, g, x) => { if (Math.abs(g - x) > 1e-12) { console.error("FAIL " + n); process.exit(1); } };
ck("add_mul", e.add_mul(6n, 7n, 1n), 43n);
ck("sum_to", e.sum_to(100n), 5050n);
ck("fib20", e.fib(20n), 6765n);
ck("gcd", e.gcd(1071n, 462n), 21n);
ck("dot_struct", e.dot_struct(3n, 4n, 5n, 6n), 39n);
ckf("f64_fma_like", e.f64_fma_like(2.5, 4.0, 1.25), 11.25);
ck("licm_loop", e.licm_loop(4n, 5n, 10n), 1155n);
ck("cycle_swap", e.cycle_swap(1n, 2n, 3n, 7n), 231n);
ck("high_pressure_calls", e.high_pressure_calls(8n), 155n);
ckf("f64_hypot", e.f64_hypot(3.0, 4.0), 5.0);
ckf("fp_across_call", e.fp_across_call(2.5, 4.0, 10n), 71.5);
console.log("PASS: Direct Binary WebAssembly 1.0 (11 tests executed live in V8, zero LLVM!)");
' "$TMP/suite.wasm"
fi
"$GLORIOUS" wgsl tests/gpu/spv_compute.glorious -o "$TMP/compute.wgsl" --stats
grep -q "@compute @workgroup_size(64, 1, 1)" "$TMP/compute.wgsl"
grep -q "fn spv_saxpy" "$TMP/compute.wgsl"
echo "PASS: Direct WebGPU WGSL Compute shader emitted!"

echo "=== ALL MULTI-BACKEND VERIFICATION SUITES PASSED! ==="
