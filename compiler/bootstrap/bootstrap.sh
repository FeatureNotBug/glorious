#!/bin/sh
# Zero-Lean C99 bootstrap for the self-hosted Glorious compiler (`gloriousc` + `glorious2`).
#
# Chain:
#   1. Fetch & SHA-256 verify the frozen C99 seeds (`gloriousc.c.gz`, `glorious_rt.c.gz`)
#      from the orphan `bootstrap` branch (or `$GLORIOUS_SEED_DIR`), shard `gloriousc.c`
#      with `c99-shard.awk`, and compile Stage 0 in parallel with any C99 compiler
#      (`CC`, default `cc`).
#   2. Build native `compiler/runtime/libglorious_rt.a` from `runtime/rt.glorious` via Stage 0.
#   3. Build Stage 1 `glorious2` directly from `compiler/glorious2.glorious` via Stage 0
#      (parallel `llvm-split` + `clang -O1` when `llvm-split` is available, or `clang -O0`).
#   4. Build optimized Stage 2 `glorious2` across parallel LLVM shards via Stage 1 `glorious2`.
#   5. Build optimized Stage 2 `gloriousc` across parallel LLVM shards via Stage 2 `glorious2`
#      and verify Stage 1 == Stage 2 Core IR bit-for-bit identity (independent of the frozen
#      Stage 0 seed version!).
set -eu

root=$(cd "$(dirname "$0")/../.." && pwd)
out_dir=${1:-$root/build/bootstrap}
cc_bin=${CC:-cc}
clang_bin=${CLANG:-clang}
llvm_split_bin=${LLVM_SPLIT:-llvm-split}
lib_dir=${GLORIOUS_LIBRARY:-$root/library}
rt_out=${GLORIOUS_RT_OUT:-$root/compiler/runtime/libglorious_rt.a}

now_s() {
    date +%s
}

fmt_dur() {
    _d=$1
    if [ "$_d" -ge 60 ]; then
        printf '%dm%02ds' "$((_d / 60))" "$((_d % 60))"
    else
        printf '%ds' "$_d"
    fi
}

detect_jobs() {
    _j=${GLORIOUS_JOBS:-}
    if [ -z "$_j" ]; then
        if command -v nproc >/dev/null 2>&1; then
            _j=$(nproc 2>/dev/null || true)
        elif command -v getconf >/dev/null 2>&1; then
            _j=$(getconf _NPROCESSORS_ONLN 2>/dev/null || true)
        elif command -v sysctl >/dev/null 2>&1; then
            _j=$(sysctl -n hw.ncpu 2>/dev/null || true)
        fi
    fi
    case "$_j" in
        ''|*[!0-9]*|0) printf '4\n' ;;
        *) printf '%s\n' "$_j" ;;
    esac
}

wait_all() {
    _rc=0
    for _pid in "$@"; do
        wait "$_pid" || _rc=1
    done
    return "$_rc"
}

read_seed() {
    awk -F= -v k="$1" '$1 == k { print $2; exit }' "$root/compiler/bootstrap/seed.env"
}

SEED_BRANCH=$(read_seed SEED_BRANCH)
SEED_COMMIT=$(read_seed SEED_COMMIT)
GLORIOUSC_SHA256=$(read_seed GLORIOUSC_SHA256)
GLORIOUS_RT_SHA256=$(read_seed GLORIOUS_RT_SHA256)

jobs=$(detect_jobs)
stage0_shards=${GLORIOUS_STAGE0_SHARDS:-}
case "$stage0_shards" in
    ''|*[!0-9]*|0)
        stage0_shards=$((jobs * 3))
        if [ "$stage0_shards" -lt 16 ]; then
            stage0_shards=16
        elif [ "$stage0_shards" -gt 96 ]; then
            stage0_shards=96
        fi
        ;;
esac

mkdir -p "$out_dir" "$(dirname "$rt_out")"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/glorious-boot-XXXXXX")
trap 'rm -rf "$tmp"' EXIT

fetch_seed() {
    if [ -n "${GLORIOUS_SEED_DIR:-}" ] \
        && [ -f "$GLORIOUS_SEED_DIR/gloriousc.c.gz" ] \
        && [ -f "$GLORIOUS_SEED_DIR/glorious_rt.c.gz" ]; then
        cp "$GLORIOUS_SEED_DIR/gloriousc.c.gz" "$tmp/gloriousc.c.gz"
        cp "$GLORIOUS_SEED_DIR/glorious_rt.c.gz" "$tmp/glorious_rt.c.gz"
        return 0
    fi
    if [ -f "$root/compiler/bootstrap/gloriousc.c.gz" ] \
        && [ -f "$root/compiler/bootstrap/glorious_rt.c.gz" ]; then
        cp "$root/compiler/bootstrap/gloriousc.c.gz" "$tmp/gloriousc.c.gz"
        cp "$root/compiler/bootstrap/glorious_rt.c.gz" "$tmp/glorious_rt.c.gz"
        return 0
    fi
    if ! git -C "$root" cat-file -e "$SEED_COMMIT:gloriousc.c.gz" 2>/dev/null; then
        echo "[bootstrap 1/5] fetching C99 seed ($SEED_COMMIT) from origin/$SEED_BRANCH..."
        git -C "$root" fetch --no-tags --depth 1 origin "$SEED_COMMIT" 2>/dev/null \
            || git -C "$root" fetch --no-tags --depth 1 origin "$SEED_BRANCH"
    fi
    git -C "$root" show "$SEED_COMMIT:gloriousc.c.gz" > "$tmp/gloriousc.c.gz"
    git -C "$root" show "$SEED_COMMIT:glorious_rt.c.gz" > "$tmp/glorious_rt.c.gz"
}

verify_sha256() {
    _file=$1
    _want=$2
    if command -v sha256sum >/dev/null 2>&1; then
        _got=$(sha256sum "$_file" | awk '{ print $1 }')
    else
        _got=$(shasum -a 256 "$_file" | awk '{ print $1 }')
    fi
    if [ "$_got" != "$_want" ]; then
        echo "bootstrap: SHA-256 mismatch for $_file" >&2
        echo "  expected: $_want" >&2
        echo "  got:      $_got" >&2
        exit 1
    fi
}

t_boot=$(now_s)

# ---- Step 1: Stage 0 (sharded parallel C99 compile) ----
t_step=$(now_s)
echo "[bootstrap 1/5] obtaining and verifying C99 seeds, compiling Stage 0 with $cc_bin -std=c99 -O1 ($stage0_shards shards, $jobs jobs)..."
fetch_seed
verify_sha256 "$tmp/gloriousc.c.gz" "$GLORIOUSC_SHA256"
verify_sha256 "$tmp/glorious_rt.c.gz" "$GLORIOUS_RT_SHA256"
gzip -dc "$tmp/gloriousc.c.gz" > "$tmp/gloriousc.c"
gzip -dc "$tmp/glorious_rt.c.gz" > "$tmp/glorious_rt.c"

# Compile the 4 small Stage 0 runtime units while awk shards `gloriousc.c`.
"$cc_bin" -std=c99 -O1 -w -c "$tmp/glorious_rt.c" -o "$tmp/s0-rt.o" &
pid_rt=$!
"$cc_bin" -O1 -c "$root/compiler/runtime/switch.S" -o "$tmp/s0-switch.o" &
pid_sw=$!
"$cc_bin" -std=c99 -O1 -w -c "$root/compiler/runtime/intrinsics.c" -o "$tmp/s0-intrinsics.o" &
pid_in=$!
"$cc_bin" -std=c99 -O1 -w -c "$root/compiler/runtime/abi_shims.c" -o "$tmp/s0-abi_shims.o" &
pid_ab=$!

mkdir -p "$tmp/s0"
gc_bytes=$(wc -c < "$tmp/gloriousc.c" | awk '{ print $1 }')
awk -v dir="$tmp/s0" -v shards="$stage0_shards" -v total="$gc_bytes" \
    -f "$root/compiler/bootstrap/c99-shard.awk" "$tmp/gloriousc.c"
wait_all "$pid_rt" "$pid_sw" "$pid_in" "$pid_ab"

(
    cd "$tmp/s0" || exit 1
    # shellcheck disable=SC2016
    xargs -P "$jobs" -n 1 sh -c '
        set -eu
        cc=$1
        src=$2
        "$cc" -std=c99 -O1 -w -c "$src" -o "${src%.c}.o"
    ' sh "$cc_bin" < "$tmp/s0/list"
)
"$cc_bin" \
    "$tmp/s0"/*.o \
    "$tmp/s0-rt.o" "$tmp/s0-switch.o" "$tmp/s0-intrinsics.o" "$tmp/s0-abi_shims.o" \
    -lm -lpthread -o "$tmp/gloriousc-stage0"
rm -rf "$tmp/s0" "$tmp/gloriousc.c" "$tmp/glorious_rt.c"
echo "[bootstrap 1/5] done in $(fmt_dur "$(($(now_s) - t_step))")"

# ---- Step 2: Native runtime archive ----
t_step=$(now_s)
echo "[bootstrap 2/5] building native compiler/runtime/libglorious_rt.a via Stage 0..."
"$tmp/gloriousc-stage0" ir "$root/compiler/runtime/rt.glorious" --raw-rt \
    -o "$tmp/rt.bc" --library "$lib_dir" --stats
"$clang_bin" -O2 -ffunction-sections -fdata-sections -c -Wno-override-module \
    "$tmp/rt.bc" -o "$tmp/rt.o" &
pid_rt=$!
"$clang_bin" -O2 -c "$root/compiler/runtime/switch.S" -o "$tmp/switch.o" &
pid_sw=$!
"$clang_bin" -O2 -ffunction-sections -fdata-sections -c \
    "$root/compiler/runtime/intrinsics.c" -o "$tmp/intrinsics.o" &
pid_in=$!
"$clang_bin" -O2 -ffunction-sections -fdata-sections -c \
    "$root/compiler/runtime/abi_shims.c" -o "$tmp/abi_shims.o" &
pid_ab=$!
wait_all "$pid_rt" "$pid_sw" "$pid_in" "$pid_ab"
ar rcs "$tmp/libglorious_rt.a" "$tmp/rt.o" "$tmp/switch.o" "$tmp/intrinsics.o" "$tmp/abi_shims.o"
mv -f "$tmp/libglorious_rt.a" "$rt_out"
echo "[bootstrap 2/5] done in $(fmt_dur "$(($(now_s) - t_step))")"

# ---- Step 3: Stage 1 native glorious2 via Stage 0 ----
t_step=$(now_s)
echo "[bootstrap 3/5] building Stage 1 native glorious2 via Stage 0..."
"$tmp/gloriousc-stage0" ir "$root/compiler/glorious2.glorious" \
    -o "$tmp/glorious2-stage1.bc" --library "$lib_dir" --stats
if [ "$jobs" -gt 1 ] && command -v "$llvm_split_bin" >/dev/null 2>&1; then
    s1_shards=$jobs
    if [ "$s1_shards" -gt 48 ]; then
        s1_shards=48
    fi
    mkdir -p "$tmp/s1-bc"
    "$llvm_split_bin" -j "$s1_shards" -o "$tmp/s1-bc/p" "$tmp/glorious2-stage1.bc"
    (
        cd "$tmp/s1-bc" || exit 1
        for _p in p*; do
            printf '%s\n' "$_p"
        done > list
        # shellcheck disable=SC2016
        xargs -P "$jobs" -n 1 sh -c '
            set -eu
            cc=$1
            bc=$2
            "$cc" -x ir -O1 -Wno-override-module -c "$bc" -o "${bc}.o"
        ' sh "$clang_bin" < list
    )
    "$clang_bin" -O1 "$tmp/s1-bc"/*.o "$rt_out" -lm -lpthread -o "$tmp/glorious2-stage1"
    rm -rf "$tmp/s1-bc"
else
    "$clang_bin" -O0 -Wno-override-module \
        "$tmp/glorious2-stage1.bc" "$rt_out" -lm -lpthread -o "$tmp/glorious2-stage1"
fi
rm -f "$tmp/glorious2-stage1.bc"
echo "[bootstrap 3/5] done in $(fmt_dur "$(($(now_s) - t_step))")"

# ---- Step 4: Stage 2 optimized glorious2 (parallel LLVM shards + ThinLTO when lld is present) ----
t_step=$(now_s)
s2_lto=""
if command -v ld.lld >/dev/null 2>&1 || command -v lld >/dev/null 2>&1; then
    s2_lto="thin"
fi
echo "[bootstrap 4/5] building Stage 2 optimized glorious2 via Stage 1 glorious2..."
GLORIOUS_LIBRARY="$lib_dir" GLORIOUS_RT="$rt_out" GLORIOUS_JOBS="$jobs" GLORIOUS_LTO="$s2_lto" \
    "$tmp/glorious2-stage1" native "$root/compiler/glorious2.glorious" \
    -o "$tmp/glorious2-stage2" --library "$lib_dir" --no-cache --stats
mv -f "$tmp/glorious2-stage2" "$out_dir/glorious2"
echo "[bootstrap 4/5] done in $(fmt_dur "$(($(now_s) - t_step))")"

# ---- Step 5: Stage 2 optimized gloriousc + Stage 1 == Stage 2 Core IR fixed point ----
t_step=$(now_s)
echo "[bootstrap 5/5] building Stage 2 optimized gloriousc and verifying Stage 1 == Stage 2 Core IR fixed point..."
GLORIOUS_LIBRARY="$lib_dir" GLORIOUS_RT="$rt_out" GLORIOUS_JOBS="$jobs" GLORIOUS_LTO="$s2_lto" \
    "$out_dir/glorious2" native "$root/compiler/gloriousc.glorious" \
    -o "$tmp/gloriousc-stage2" --library "$lib_dir" --no-cache --stats
"$tmp/glorious2-stage1" core "$root/compiler/gloriousc.glorious" \
    -o "$tmp/stage1.core" --library "$lib_dir" --stats &
pid_s1=$!
"$tmp/gloriousc-stage2" core "$root/compiler/gloriousc.glorious" \
    -o "$tmp/stage2.core" --library "$lib_dir" --stats &
pid_s2=$!
wait_all "$pid_s1" "$pid_s2"
cmp "$tmp/stage1.core" "$tmp/stage2.core"
mv -f "$tmp/gloriousc-stage2" "$out_dir/gloriousc"
echo "[bootstrap 5/5] Stage 1 == Stage 2 Core IR bit-for-bit identical! ($(fmt_dur "$(($(now_s) - t_step))"))"

echo "[bootstrap] done in $(fmt_dur "$(($(now_s) - t_boot))"):"
echo "  $rt_out"
echo "  $out_dir/gloriousc"
echo "  $out_dir/glorious2"
