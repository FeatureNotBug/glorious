#!/usr/bin/env bash
# Reproducible CPU-only compile-speed and runtime performance benchmark suite for Glorious.
# Usage: sh tests/ci/bench-perf.sh
# Environment overrides:
#   GLORIOUS        path to glorious2 binary (default: build/bootstrap/glorious2)
#   GLORIOUS_BUILD  path to glorious-build binary (default: build/bootstrap/glorious-build)
#   GLORIOUS_LIBRARY path to library dir (default: ./library)
#   GLORIOUS_RT     path to libglorious_rt.a (default: compiler/runtime/libglorious_rt.a)
#   BENCH_QUICK=1   skip the slower -O3 cold self-compile for a fast ~20s pass
set -euo pipefail

ulimit -c 0 2>/dev/null || true
export SKIP_GPU=1

root=$(cd "$(dirname "$0")/../.." && pwd)
cd "$root"

if [ -n "${GLORIOUS:-}" ] && [ -x "$GLORIOUS" ]; then
    g2="$GLORIOUS"
elif [ -x "$root/build/bootstrap/glorious2" ]; then
    g2="$root/build/bootstrap/glorious2"
elif command -v glorious2 >/dev/null 2>&1; then
    g2=$(command -v glorious2)
else
    echo "bench-perf: glorious2 compiler not found" >&2
    exit 1
fi

lib="${GLORIOUS_LIBRARY:-$root/library}"
export GLORIOUS="$g2"
export GLORIOUS_LIBRARY="$lib"

tmp=$(mktemp -d "${TMPDIR:-/tmp}/glo-bench-perf.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

if [ -n "${GLORIOUS_RT:-}" ] && [ -f "$GLORIOUS_RT" ]; then
    rt="$GLORIOUS_RT"
elif [ -f "$root/compiler/runtime/libglorious_rt.a" ]; then
    rt="$root/compiler/runtime/libglorious_rt.a"
else
    rt="$tmp/libglorious_rt.a"
    nice -n 19 ionice -c 3 sh "$root/compiler/runtime/build.sh" "$rt" >/dev/null 2>&1
fi
export GLORIOUS_RT="$rt"

if [ -n "${GLORIOUS_BUILD:-}" ] && [ -x "$GLORIOUS_BUILD" ]; then
    gb="$GLORIOUS_BUILD"
elif [ -x "$root/build/bootstrap/glorious-build" ]; then
    gb="$root/build/bootstrap/glorious-build"
else
    gb="$tmp/glorious-build"
    nice -n 19 ionice -c 3 "$g2" native "$root/packages/tools/build/build.glorious" -o "$gb" --library "$lib" >/dev/null 2>&1
fi

best_ms() {
    local b=999999 s e t rc
    for _ in 1 2 3; do
        s=$(date +%s%N)
        "$@" > "$tmp/run.out" 2>&1
        rc=$?
        e=$(date +%s%N)
        if [ "$rc" -ne 0 ]; then
            echo "ERR($rc)"
            return 0
        fi
        t=$(( (e - s) / 1000000 ))
        [ "$t" -lt "$b" ] && b=$t
    done
    echo "$b"
}

run_comp() {
    local label="$1"; shift
    local s e ms rc
    s=$(date +%s%N)
    set +e
    "$@" > "$tmp/comp.log" 2>&1
    rc=$?
    set -e
    e=$(date +%s%N)
    ms=$(( (e - s) / 1000000 ))
    printf '%-44s %6d ms  ' "$label" "$ms"
    if [ "$rc" -ne 0 ]; then
        printf 'ERR(%d)\n' "$rc"
        head -n 5 "$tmp/comp.log" >&2
    else
        (grep -E '^glorious2:' "$tmp/comp.log" || true) | tr '\n' ' ' | sed 's/ $//'
        printf '\n'
    fi
}

echo "================================================================================"
echo " Glorious Performance Suite (CPU-only, SKIP_GPU=1)"
echo " Compiler: $g2"
echo "================================================================================"

echo ""
echo "=== [1] Front-end Check Breakdown (cold, warm no-edit, comment-only edit) ==="
cp -r "$root/compiler" "$tmp/compiler"
mkdir -p "$tmp/chk_g2" "$tmp/chk_fleet"

run_comp "check COLD compiler/glorious2" \
    env XDG_CACHE_HOME="$tmp/chk_g2/xdg" "$g2" check "$tmp/compiler/glorious2.glorious" --library "$lib" --cache-dir "$tmp/chk_g2/cache" --stats
run_comp "check WARM (no-edit) compiler/glorious2" \
    env XDG_CACHE_HOME="$tmp/chk_g2/xdg" "$g2" check "$tmp/compiler/glorious2.glorious" --library "$lib" --cache-dir "$tmp/chk_g2/cache" --stats
printf '\n// bench-perf comment probe\n' >> "$tmp/compiler/front/lex/lex.glorious"
run_comp "check WARM (comment edit in lex.glorious)" \
    env XDG_CACHE_HOME="$tmp/chk_g2/xdg" "$g2" check "$tmp/compiler/glorious2.glorious" --library "$lib" --cache-dir "$tmp/chk_g2/cache" --stats

(cd "$root/packages/covey" && run_comp "check COLD packages/covey/fleet" \
    env XDG_CACHE_HOME="$tmp/chk_fleet/xdg" "$g2" check fleet.glorious --library "$lib" --cache-dir "$tmp/chk_fleet/cache" --stats)
(cd "$root/packages/covey" && run_comp "check WARM packages/covey/fleet" \
    env XDG_CACHE_HOME="$tmp/chk_fleet/xdg" "$g2" check fleet.glorious --library "$lib" --cache-dir "$tmp/chk_fleet/cache" --stats)

cp -r "$root/packages/tools/lsp" "$tmp/lsp"
python3 - "$tmp/lsp/Glorious.toml" "$root" <<'PY'
import sys
p, r = sys.argv[1], sys.argv[2]
s = open(p).read()
s = s.replace("../../../", r + "/").replace("../fmt", r + "/packages/tools/fmt")
open(p, "w").write(s)
PY
(cd "$tmp/lsp" && run_comp "glorious-build check COLD lsp" \
    env GLORIOUS="$g2" GLORIOUS_LIBRARY="$lib" XDG_CACHE_HOME="$tmp/lsp_xdg" "$gb" check)
(cd "$tmp/lsp" && run_comp "glorious-build check WARM lsp" \
    env GLORIOUS="$g2" GLORIOUS_LIBRARY="$lib" XDG_CACHE_HOME="$tmp/lsp_xdg" "$gb" check)

echo ""
echo "=== [2] Self-Compile (compiler/glorious2.glorious) Cold & Incremental ==="
cp "$root/compiler/glorious2.glorious" "$tmp/compiler/glorious2.glorious"
mkdir -p "$tmp/sc0" "$tmp/sc3"
run_comp "self-compile native -O0 COLD" \
    env XDG_CACHE_HOME="$tmp/sc0/xdg" "$g2" native -O0 "$tmp/compiler/glorious2.glorious" -o "$tmp/g2_o0" --library "$lib" --cache-dir "$tmp/sc0/cache" --stats
printf '\nfn _bench_probe_inc() -> i64 { 42 }\n' >> "$tmp/compiler/glorious2.glorious"
run_comp "self-compile native -O0 WARM (1-fn edit)" \
    env XDG_CACHE_HOME="$tmp/sc0/xdg" "$g2" native -O0 "$tmp/compiler/glorious2.glorious" -o "$tmp/g2_o0" --library "$lib" --cache-dir "$tmp/sc0/cache" --stats

if [ "${BENCH_QUICK:-0}" != "1" ]; then
    run_comp "self-compile native -O3 COLD" \
        env XDG_CACHE_HOME="$tmp/sc3/xdg" "$g2" native -O3 "$root/compiler/glorious2.glorious" -o "$tmp/g2_o3" --library "$lib" --cache-dir "$tmp/sc3/cache" --stats
fi

echo ""
echo "=== [3] Dev Edit-Compile Loop: x86 vs native -O0 vs native -O3 ==="
for src in packages/apps/glorious_grep/main.glorious packages/apps/glorious_kv/main.glorious tests/bench/nbody.glorious tests/bench/ecs_sim.glorious; do
    tag=$(basename "$(dirname "$src")")_$(basename "$src" .glorious)
    mkdir -p "$tmp/d_$tag"
    run_comp "x86        $src" env XDG_CACHE_HOME="$tmp/d_$tag/x" "$g2" x86 "$root/$src" -o "$tmp/${tag}.x86.o" --library "$lib" --stats
    run_comp "native -O0 $src" env XDG_CACHE_HOME="$tmp/d_$tag/0" "$g2" native -O0 "$root/$src" -o "$tmp/${tag}.o0" --library "$lib" --cache-dir "$tmp/d_$tag/c0" --stats
    run_comp "native -O3 $src" env XDG_CACHE_HOME="$tmp/d_$tag/3" "$g2" native -O3 "$root/$src" -o "$tmp/${tag}.o3" --library "$lib" --cache-dir "$tmp/d_$tag/c3" --stats
done

echo ""
echo "=== [4] Runtime Benchmarks: LLVM -O3 vs x86 vs C99(-O2) vs rustc -O (best of 3) ==="
has_rustc=0
command -v rustc >/dev/null 2>&1 && has_rustc=1
printf '%-14s %9s %9s %9s %9s\n' "benchmark" "llvm-O3" "x86-nat" "c99-O2" "rustc-O"
for b in fib loop vec_sum nbody matrix ecs_sim hashmap binary_trees json wordfreq; do
    src="$root/tests/bench/${b}.glorious"
    "$g2" native -O3 "$src" -o "$tmp/${b}.llvm" --library "$lib" >/dev/null 2>&1
    t_llvm=$(best_ms "$tmp/${b}.llvm")
    if "$g2" native --backend x86 "$src" -o "$tmp/${b}.x86" --library "$lib" >/dev/null 2>&1; then
        t_x86=$(best_ms "$tmp/${b}.x86")
    else
        t_x86="ERR"
    fi
    if "$g2" c "$src" -o "$tmp/${b}.c" --library "$lib" >/dev/null 2>&1 \
        && clang -std=c99 -O2 -w "$tmp/${b}.c" "$rt" -lm -lpthread -o "$tmp/${b}.cbin" 2>/dev/null; then
        t_c=$(best_ms "$tmp/${b}.cbin")
    else
        t_c="ERR"
    fi
    if [ "$has_rustc" -eq 1 ] && [ -f "$root/tests/bench/${b}.rs" ]; then
        rustc --edition 2021 -O -o "$tmp/${b}.rs" "$root/tests/bench/${b}.rs" 2>/dev/null
        t_rs=$(best_ms "$tmp/${b}.rs")
    else
        t_rs="-"
    fi
    printf '%-14s %7sms %7sms %7sms %7sms\n' "$b" "$t_llvm" "$t_x86" "$t_c" "$t_rs"
done

echo ""
echo "=== [5] Flagship Apps Throughput (glorious_grep 11MB corpus & glorious_kv ACID) ==="
"$g2" native -O3 "$root/packages/apps/glorious_grep/main.glorious" -o "$tmp/glorious_grep" --library "$lib" >/dev/null
"$g2" native -O3 "$root/packages/apps/glorious_kv/main.glorious" -o "$tmp/glorious_kv" --library "$lib" >/dev/null
cat "$root/compiler/stage2/native/ssa_bc/ssa_bc.glorious" "$root/compiler/stage2/ssa/full/full.glorious" > "$tmp/chunk.txt"
for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16; do cat "$tmp/chunk.txt"; done > "$tmp/corpus.txt"
t_gg_lit=$(best_ms "$tmp/glorious_grep" -c "pub fn" "$tmp/corpus.txt")
cnt_gg_lit=$(cat "$tmp/run.out")
t_gnu_lit=$(best_ms env LC_ALL=C.UTF-8 grep -c "pub fn" "$tmp/corpus.txt")
cnt_gnu_lit=$(cat "$tmp/run.out")
t_gg_re=$(best_ms "$tmp/glorious_grep" -c "fn [a-z_]+\(" "$tmp/corpus.txt")
cnt_gg_re=$(cat "$tmp/run.out")
t_gnu_re=$(best_ms env LC_ALL=C.UTF-8 grep -Ec "fn [a-z_]+\(" "$tmp/corpus.txt")
cnt_gnu_re=$(cat "$tmp/run.out")
t_kv_st=$(best_ms "$tmp/glorious_kv" --selftest)
printf 'glorious_grep literal -c (11MB): %4d ms (count=%s vs GNU %s, GNU %d ms)\n' "$t_gg_lit" "$cnt_gg_lit" "$cnt_gnu_lit" "$t_gnu_lit"
printf 'glorious_grep regex   -c (11MB): %4d ms (count=%s vs GNU %s, GNU %d ms)\n' "$t_gg_re" "$cnt_gg_re" "$cnt_gnu_re" "$t_gnu_re"
printf 'glorious_kv --selftest (802 ACID): %4d ms\n' "$t_kv_st"
