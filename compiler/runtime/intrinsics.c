/*
 * Glorious native intrinsics runtime (`runtime/intrinsics.c`).
 *
 * Provides portable, hardware-native implementations for:
 *   - std::atomic  (__atomic_* loads, stores, swaps, CAS, RMW, fences)
 *   - std::ptr     (volatile loads/stores, UB-free unaligned loads/stores, bulk memcpy/memmove/memset/memcmp)
 *   - std::hint    (CPU pause/yield, black_box barrier, branch prediction, assume, prefetch)
 *   - std::bits    (ctz/clz/popcnt/bswap/rotate/bitreverse, 128-bit widening mul, carrying add, borrowing sub)
 *
 * Designed to work identically across LLVM, direct x86-64, and C99 backends,
 * and inline down to single hardware instructions under LTO.
 */

#if !defined(_WIN32)
#  if defined(__linux__) && !defined(_GNU_SOURCE)
#    define _GNU_SOURCE
#  endif
#  if !defined(_POSIX_C_SOURCE)
#    define _POSIX_C_SOURCE 200809L
#  endif
#endif

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#if defined(__APPLE__)
/* Avoid <malloc/malloc.h> which requires Darwin-only malloc_type_id_t under Zig 0.14 + _POSIX_C_SOURCE */
extern size_t malloc_size(const void *ptr);
#elif defined(_WIN32)
#  include <malloc.h>
#else
#  include <malloc.h>
#endif

/* ============================================================================
 * Memory ordering helpers (0=Relaxed, 1=Acquire, 2=Release, 3=AcqRel, 4=SeqCst)
 * ============================================================================ */

static inline int glo_load_order(int32_t ord) {
    switch (ord) {
        case 0: return __ATOMIC_RELAXED;
        case 1: return __ATOMIC_ACQUIRE;
        case 2: return __ATOMIC_ACQUIRE;
        case 3: return __ATOMIC_ACQUIRE;
        default: return __ATOMIC_SEQ_CST;
    }
}

static inline int glo_rmw_order(int32_t ord) {
    switch (ord) {
        case 0: return __ATOMIC_RELAXED;
        case 1: return __ATOMIC_ACQUIRE;
        case 2: return __ATOMIC_RELEASE;
        case 3: return __ATOMIC_ACQ_REL;
        default: return __ATOMIC_SEQ_CST;
    }
}

static inline int glo_cas_fail_order(int32_t fail, int32_t succ_mo) {
    int f = glo_load_order(fail);
    if (succ_mo == __ATOMIC_RELAXED || succ_mo == __ATOMIC_RELEASE) {
        return __ATOMIC_RELAXED;
    }
    if ((succ_mo == __ATOMIC_ACQUIRE || succ_mo == __ATOMIC_ACQ_REL) && f == __ATOMIC_SEQ_CST) {
        return __ATOMIC_ACQUIRE;
    }
    return f;
}

/* ============================================================================
 * Hardware Atomics & Fences (std::atomic)
 * ============================================================================ */

#define GLO_DEFINE_ATOMIC_BASE(SUFFIX, T)                                                   \
    T glo_intr_atomic_load_##SUFFIX(uintptr_t addr, int32_t ord) {                          \
        const T *p = (const T *)addr;                                                       \
        switch (ord) {                                                                      \
            case 0: return __atomic_load_n(p, __ATOMIC_RELAXED);                            \
            case 1:                                                                         \
            case 2:                                                                         \
            case 3: return __atomic_load_n(p, __ATOMIC_ACQUIRE);                            \
            default: return __atomic_load_n(p, __ATOMIC_SEQ_CST);                           \
        }                                                                                   \
    }                                                                                       \
    void glo_intr_atomic_store_##SUFFIX(uintptr_t addr, T val, int32_t ord) {               \
        T *p = (T *)addr;                                                                   \
        switch (ord) {                                                                      \
            case 0: __atomic_store_n(p, val, __ATOMIC_RELAXED); break;                      \
            case 1:                                                                         \
            case 2:                                                                         \
            case 3: __atomic_store_n(p, val, __ATOMIC_RELEASE); break;                      \
            default: __atomic_store_n(p, val, __ATOMIC_SEQ_CST); break;                     \
        }                                                                                   \
    }                                                                                       \
    T glo_intr_atomic_swap_##SUFFIX(uintptr_t addr, T val, int32_t ord) {                   \
        T *p = (T *)addr;                                                                   \
        switch (ord) {                                                                      \
            case 0: return __atomic_exchange_n(p, val, __ATOMIC_RELAXED);                   \
            case 1: return __atomic_exchange_n(p, val, __ATOMIC_ACQUIRE);                   \
            case 2: return __atomic_exchange_n(p, val, __ATOMIC_RELEASE);                   \
            case 3: return __atomic_exchange_n(p, val, __ATOMIC_ACQ_REL);                   \
            default: return __atomic_exchange_n(p, val, __ATOMIC_SEQ_CST);                  \
        }                                                                                   \
    }                                                                                       \
    int32_t glo_intr_atomic_cas_##SUFFIX(                                                   \
        uintptr_t addr, uintptr_t expected_ptr, T desired,                                  \
        int32_t weak, int32_t succ, int32_t fail                                            \
    ) {                                                                                     \
        T *p = (T *)addr;                                                                   \
        T *exp = (T *)expected_ptr;                                                         \
        int smo = glo_rmw_order(succ);                                                      \
        int fmo = glo_cas_fail_order(fail, smo);                                            \
        return __atomic_compare_exchange_n(p, exp, desired, weak != 0, smo, fmo) ? 1 : 0;   \
    }                                                                                       \
    T glo_intr_atomic_fetch_and_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        return __atomic_fetch_and((T *)addr, val, glo_rmw_order(ord));                      \
    }                                                                                       \
    T glo_intr_atomic_fetch_or_##SUFFIX(uintptr_t addr, T val, int32_t ord) {               \
        return __atomic_fetch_or((T *)addr, val, glo_rmw_order(ord));                       \
    }                                                                                       \
    T glo_intr_atomic_fetch_xor_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        return __atomic_fetch_xor((T *)addr, val, glo_rmw_order(ord));                      \
    }

#define GLO_DEFINE_ATOMIC_INT(SUFFIX, T)                                                    \
    GLO_DEFINE_ATOMIC_BASE(SUFFIX, T)                                                       \
    T glo_intr_atomic_fetch_add_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        return __atomic_fetch_add((T *)addr, val, glo_rmw_order(ord));                      \
    }                                                                                       \
    T glo_intr_atomic_fetch_sub_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        return __atomic_fetch_sub((T *)addr, val, glo_rmw_order(ord));                      \
    }                                                                                       \
    T glo_intr_atomic_fetch_max_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        T *p = (T *)addr;                                                                   \
        int mo = glo_rmw_order(ord);                                                        \
        int fmo = glo_cas_fail_order(0, mo);                                                \
        T cur = __atomic_load_n(p, __ATOMIC_RELAXED);                                       \
        for (;;) {                                                                          \
            T next = (cur > val) ? cur : val;                                               \
            if (__atomic_compare_exchange_n(p, &cur, next, 1, mo, fmo)) {                   \
                return cur;                                                                 \
            }                                                                               \
        }                                                                                   \
    }                                                                                       \
    T glo_intr_atomic_fetch_min_##SUFFIX(uintptr_t addr, T val, int32_t ord) {              \
        T *p = (T *)addr;                                                                   \
        int mo = glo_rmw_order(ord);                                                        \
        int fmo = glo_cas_fail_order(0, mo);                                                \
        T cur = __atomic_load_n(p, __ATOMIC_RELAXED);                                       \
        for (;;) {                                                                          \
            T next = (cur < val) ? cur : val;                                               \
            if (__atomic_compare_exchange_n(p, &cur, next, 1, mo, fmo)) {                   \
                return cur;                                                                 \
            }                                                                               \
        }                                                                                   \
    }

GLO_DEFINE_ATOMIC_BASE(u8, uint8_t)
GLO_DEFINE_ATOMIC_INT(i32, int32_t)
GLO_DEFINE_ATOMIC_INT(i64, int64_t)
GLO_DEFINE_ATOMIC_INT(u32, uint32_t)
GLO_DEFINE_ATOMIC_INT(u64, uint64_t)
GLO_DEFINE_ATOMIC_INT(usize, size_t)

void glo_intr_atomic_fence(int32_t ord) {
    switch (ord) {
        case 0: break;
        case 1: __atomic_thread_fence(__ATOMIC_ACQUIRE); break;
        case 2: __atomic_thread_fence(__ATOMIC_RELEASE); break;
        case 3: __atomic_thread_fence(__ATOMIC_ACQ_REL); break;
        default: __atomic_thread_fence(__ATOMIC_SEQ_CST); break;
    }
}

void glo_intr_compiler_fence(int32_t ord) {
    switch (ord) {
        case 0: break;
        case 1: __atomic_signal_fence(__ATOMIC_ACQUIRE); break;
        case 2: __atomic_signal_fence(__ATOMIC_RELEASE); break;
        case 3: __atomic_signal_fence(__ATOMIC_ACQ_REL); break;
        default: __atomic_signal_fence(__ATOMIC_SEQ_CST); break;
    }
}

/* ============================================================================
 * Volatile, Unaligned & Bulk Memory Ops (std::ptr / std::mem)
 * ============================================================================ */

#define GLO_DEFINE_VOLATILE(SUFFIX, T)                                     \
    T glo_intr_volatile_read_##SUFFIX(uintptr_t addr) {                    \
        return *(const volatile T *)addr;                                  \
    }                                                                      \
    void glo_intr_volatile_write_##SUFFIX(uintptr_t addr, T val) {         \
        *(volatile T *)addr = val;                                         \
    }

GLO_DEFINE_VOLATILE(u8, uint8_t)
GLO_DEFINE_VOLATILE(u16, uint16_t)
GLO_DEFINE_VOLATILE(u32, uint32_t)
GLO_DEFINE_VOLATILE(u64, uint64_t)
GLO_DEFINE_VOLATILE(i32, int32_t)
GLO_DEFINE_VOLATILE(i64, int64_t)
GLO_DEFINE_VOLATILE(usize, size_t)
GLO_DEFINE_VOLATILE(f32, float)
GLO_DEFINE_VOLATILE(f64, double)

void glo_intr_volatile_copy_in(uintptr_t dst_normal, uintptr_t src_volatile, size_t n) {
    if (n == 0) return;
    if (n == 8 && (src_volatile & 7u) == 0) {
        uint64_t v = *(const volatile uint64_t *)src_volatile;
        memcpy((void *)dst_normal, &v, 8);
        return;
    }
    if (n == 4 && (src_volatile & 3u) == 0) {
        uint32_t v = *(const volatile uint32_t *)src_volatile;
        memcpy((void *)dst_normal, &v, 4);
        return;
    }
    if (n == 2 && (src_volatile & 1u) == 0) {
        uint16_t v = *(const volatile uint16_t *)src_volatile;
        memcpy((void *)dst_normal, &v, 2);
        return;
    }
    uint8_t *dst = (uint8_t *)dst_normal;
    const volatile uint8_t *src = (const volatile uint8_t *)src_volatile;
    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
}

void glo_intr_volatile_copy_out(uintptr_t dst_volatile, uintptr_t src_normal, size_t n) {
    if (n == 0) return;
    if (n == 8 && (dst_volatile & 7u) == 0) {
        uint64_t v;
        memcpy(&v, (const void *)src_normal, 8);
        *(volatile uint64_t *)dst_volatile = v;
        return;
    }
    if (n == 4 && (dst_volatile & 3u) == 0) {
        uint32_t v;
        memcpy(&v, (const void *)src_normal, 4);
        *(volatile uint32_t *)dst_volatile = v;
        return;
    }
    if (n == 2 && (dst_volatile & 1u) == 0) {
        uint16_t v;
        memcpy(&v, (const void *)src_normal, 2);
        *(volatile uint16_t *)dst_volatile = v;
        return;
    }
    volatile uint8_t *dst = (volatile uint8_t *)dst_volatile;
    const uint8_t *src = (const uint8_t *)src_normal;
    for (size_t i = 0; i < n; ++i) {
        dst[i] = src[i];
    }
}

#define GLO_DEFINE_UNALIGNED(SUFFIX, T)                                    \
    T glo_intr_read_unaligned_##SUFFIX(uintptr_t addr) {                   \
        T val;                                                             \
        memcpy(&val, (const void *)addr, sizeof(T));                       \
        return val;                                                        \
    }                                                                      \
    void glo_intr_write_unaligned_##SUFFIX(uintptr_t addr, T val) {        \
        memcpy((void *)addr, &val, sizeof(T));                             \
    }

GLO_DEFINE_UNALIGNED(u16, uint16_t)
GLO_DEFINE_UNALIGNED(u32, uint32_t)
GLO_DEFINE_UNALIGNED(u64, uint64_t)
GLO_DEFINE_UNALIGNED(i32, int32_t)
GLO_DEFINE_UNALIGNED(i64, int64_t)
GLO_DEFINE_UNALIGNED(f32, float)
GLO_DEFINE_UNALIGNED(f64, double)

void glo_intr_memcpy(uintptr_t dst, uintptr_t src, size_t bytes) {
    if (bytes > 0) {
        memcpy((void *)dst, (const void *)src, bytes);
    }
}

void glo_intr_memmove(uintptr_t dst, uintptr_t src, size_t bytes) {
    if (bytes > 0) {
        memmove((void *)dst, (const void *)src, bytes);
    }
}

void glo_intr_memset(uintptr_t dst, uint8_t val, size_t bytes) {
    if (bytes > 0) {
        memset((void *)dst, (int)val, bytes);
    }
}

int32_t glo_intr_memcmp(uintptr_t a, uintptr_t b, size_t bytes) {
    if (bytes == 0) return 0;
    int r = memcmp((const void *)a, (const void *)b, bytes);
    return (r < 0) ? -1 : ((r > 0) ? 1 : 0);
}

/* ============================================================================
 * Optimizer, Branch & Cache Prefetch Hints (std::hint)
 * ============================================================================ */

void glo_intr_spin_loop(void) {
#if defined(__x86_64__) || defined(__i386__)
    __asm__ __volatile__("pause" ::: "memory");
#elif defined(__aarch64__)
    __asm__ __volatile__("yield" ::: "memory");
#else
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
#endif
}

void glo_intr_black_box_bytes(uintptr_t ptr, size_t len) {
    __asm__ __volatile__("" : "+r"(ptr) : "r"(len) : "memory");
}

int32_t glo_intr_likely(int32_t cond) {
    return __builtin_expect(cond != 0, 1) ? 1 : 0;
}

int32_t glo_intr_unlikely(int32_t cond) {
    return __builtin_expect(cond != 0, 0) ? 1 : 0;
}

void glo_intr_assume(int32_t cond) {
    if (!cond) {
        __builtin_unreachable();
    }
}

void glo_intr_unreachable(void) {
    __builtin_unreachable();
}

void glo_intr_prefetch_read(uintptr_t addr) {
    __builtin_prefetch((const void *)addr, 0, 3);
}

void glo_intr_prefetch_write(uintptr_t addr) {
    __builtin_prefetch((const void *)addr, 1, 3);
}

/* ============================================================================
 * Hardware Bit Manipulation & Wide Arithmetic (std::bits)
 * ============================================================================ */

uint32_t glo_intr_ctz_u32(uint32_t x) {
    return (x == 0u) ? 32u : (uint32_t)__builtin_ctz(x);
}

uint32_t glo_intr_ctz_u64(uint64_t x) {
    return (x == 0ULL) ? 64u : (uint32_t)__builtin_ctzll(x);
}

uint32_t glo_intr_clz_u32(uint32_t x) {
    return (x == 0u) ? 32u : (uint32_t)__builtin_clz(x);
}

uint32_t glo_intr_clz_u64(uint64_t x) {
    return (x == 0ULL) ? 64u : (uint32_t)__builtin_clzll(x);
}

uint32_t glo_intr_popcnt_u32(uint32_t x) {
    return (uint32_t)__builtin_popcount(x);
}

uint32_t glo_intr_popcnt_u64(uint64_t x) {
    return (uint32_t)__builtin_popcountll(x);
}

uint16_t glo_intr_bswap_u16(uint16_t x) {
    return __builtin_bswap16(x);
}

uint32_t glo_intr_bswap_u32(uint32_t x) {
    return __builtin_bswap32(x);
}

uint64_t glo_intr_bswap_u64(uint64_t x) {
    return __builtin_bswap64(x);
}

int32_t glo_intr_is_big_endian(void) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    return 1;
#else
    return 0;
#endif
}

uint32_t glo_intr_rotl_u32(uint32_t x, uint32_t r) {
    uint32_t s = r & 31u;
    return (s == 0u) ? x : ((x << s) | (x >> (32u - s)));
}

uint32_t glo_intr_rotr_u32(uint32_t x, uint32_t r) {
    uint32_t s = r & 31u;
    return (s == 0u) ? x : ((x >> s) | (x << (32u - s)));
}

uint64_t glo_intr_rotl_u64(uint64_t x, uint32_t r) {
    uint32_t s = r & 63u;
    return (s == 0u) ? x : ((x << s) | (x >> (64u - s)));
}

uint64_t glo_intr_rotr_u64(uint64_t x, uint32_t r) {
    uint32_t s = r & 63u;
    return (s == 0u) ? x : ((x >> s) | (x << (64u - s)));
}

uint32_t glo_intr_bit_reverse_u32(uint32_t x) {
#if defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse32)
    return __builtin_bitreverse32(x);
#endif
#endif
    x = ((x & 0x55555555u) << 1) | ((x >> 1) & 0x55555555u);
    x = ((x & 0x33333333u) << 2) | ((x >> 2) & 0x33333333u);
    x = ((x & 0x0F0F0F0Fu) << 4) | ((x >> 4) & 0x0F0F0F0Fu);
    x = ((x & 0x00FF00FFu) << 8) | ((x >> 8) & 0x00FF00FFu);
    return (x << 16) | (x >> 16);
}

uint64_t glo_intr_bit_reverse_u64(uint64_t x) {
#if defined(__has_builtin)
#if __has_builtin(__builtin_bitreverse64)
    return __builtin_bitreverse64(x);
#endif
#endif
    x = ((x & 0x5555555555555555ULL) << 1) | ((x >> 1) & 0x5555555555555555ULL);
    x = ((x & 0x3333333333333333ULL) << 2) | ((x >> 2) & 0x3333333333333333ULL);
    x = ((x & 0x0F0F0F0F0F0F0F0FULL) << 4) | ((x >> 4) & 0x0F0F0F0F0F0F0F0FULL);
    x = ((x & 0x00FF00FF00FF00FFULL) << 8) | ((x >> 8) & 0x00FF00FF00FF00FFULL);
    x = ((x & 0x0000FFFF0000FFFFULL) << 16) | ((x >> 16) & 0x0000FFFF0000FFFFULL);
    return (x << 32) | (x >> 32);
}

uint64_t glo_intr_widening_mul_u64(uint64_t a, uint64_t b, uintptr_t hi_out_ptr) {
    __uint128_t prod = (__uint128_t)a * (__uint128_t)b;
    *(uint64_t *)hi_out_ptr = (uint64_t)(prod >> 64);
    return (uint64_t)prod;
}

uint64_t glo_intr_carrying_add_u64(uint64_t a, uint64_t b, int32_t carry_in, uintptr_t carry_out_ptr) {
    __uint128_t sum = (__uint128_t)a + (__uint128_t)b + (uint64_t)(carry_in != 0 ? 1u : 0u);
    *(int32_t *)carry_out_ptr = (int32_t)(sum >> 64);
    return (uint64_t)sum;
}

uint64_t glo_intr_borrowing_sub_u64(uint64_t a, uint64_t b, int32_t borrow_in, uintptr_t borrow_out_ptr) {
    __uint128_t rhs = (__uint128_t)b + (uint64_t)(borrow_in != 0 ? 1u : 0u);
    *(int32_t *)borrow_out_ptr = ((__uint128_t)a < rhs) ? 1 : 0;
    return (uint64_t)((__uint128_t)a - rhs);
}

uint64_t glo_intr_saturating_add_u64(uint64_t a, uint64_t b) {
    uint64_t r;
    return __builtin_add_overflow(a, b, &r) ? UINT64_MAX : r;
}

uint64_t glo_intr_saturating_sub_u64(uint64_t a, uint64_t b) {
    return (a > b) ? (a - b) : 0ULL;
}

uint64_t glo_intr_next_power_of_two_u64(uint64_t x) {
    if (x <= 1ULL) return 1ULL;
    if (x > (1ULL << 63)) return 0ULL;
    return 1ULL << (64u - (uint32_t)__builtin_clzll(x - 1ULL));
}

/* Portable symbol address getter for per-thread TLS destructor (Linux, macOS, Android, Windows).
 * Resolves the definition exported by `compiler/runtime/mem/mem.glorious`. */
extern void glo3_tls_dtor(void *p);
void *glo3_addr_tls_dtor(void) {
    return (void *)&glo3_tls_dtor;
}

/* ============================================================================
 * Effect-Scoped Custom Allocators (std::alloc)
 *
 * Thread-local allocator hook stack with zero overhead when inactive
 * (single predicted-not-taken branch on `g_glo_alloc_hook == NULL`).
 * Supports:
 *   - System bypass (`with_system_alloc`)
 *   - Growing bump arena with chunk chain (`with_arena` / `Arena`)
 *   - Fixed stack-buffer bump allocator (`with_bump` / `Bump`)
 *   - Exact delegating stats & leak tracker (`with_tracking_alloc` / `assert_no_leaks`)
 *   - Custom C-ABI callbacks (`glo_alloc_push_hook` / `glo_alloc_pop_hook`)
 *   - Cross-scope drop & realloc safety + unwind payload detachment
 * ============================================================================ */

#if defined(_MSC_VER)
#  define GLO_ALLOC_TLS __declspec(thread)
#elif defined(__GNUC__) || defined(__clang__)
#  define GLO_ALLOC_TLS __thread
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#  define GLO_ALLOC_TLS _Thread_local
#else
#  define GLO_ALLOC_TLS
#endif

#if defined(__GNUC__) || defined(__clang__)
#  define GLO_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define GLO_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#  define GLO_LIKELY(x)   (x)
#  define GLO_UNLIKELY(x) (x)
#endif

extern void glo3_wrong_msg(const uint8_t *msg, size_t len);

static void glo_alloc_panic_msg(const char *msg, size_t len) {
    glo3_wrong_msg((const uint8_t *)msg, len);
    fprintf(stderr, "panic: %.*s\n", (int)len, msg);
    fflush(stderr);
    exit(2);
}

void glo_alloc_panic_leak(size_t live_allocs, size_t live_bytes) {
    char buf[192];
    int n = snprintf(
        buf, sizeof(buf),
        "memory leak detected: %zu allocations (%zu bytes) still live",
        live_allocs, live_bytes
    );
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1);
    glo_alloc_panic_msg(buf, (size_t)n);
}

static void glo_alloc_panic_bump_oom(size_t requested, size_t remaining) {
    char buf[192];
    int n = snprintf(
        buf, sizeof(buf),
        "bump allocator buffer exhausted: requested %zu bytes with %zu bytes remaining",
        requested, remaining
    );
    if (n < 0) n = 0;
    if ((size_t)n >= sizeof(buf)) n = (int)(sizeof(buf) - 1);
    glo_alloc_panic_msg(buf, (size_t)n);
}

static inline size_t glo_norm_align(size_t align) {
    if (align <= 1) return 1;
    if ((align & (align - 1)) != 0) {
        size_t a = 1;
        size_t max_a = (size_t)1 << (sizeof(size_t) * 8 - 1);
        while (a < align && a < max_a) a <<= 1;
        align = a;
    }
    return align;
}

static inline size_t glo_sys_usable_size(void *ptr) {
    if (!ptr) return 0;
#if defined(__APPLE__)
    return malloc_size(ptr);
#elif defined(_WIN32)
    return _msize(ptr);
#else
    return malloc_usable_size(ptr);
#endif
}

static void *glo_sys_alloc_impl(size_t size, size_t align, int zeroed) {
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    void *p = NULL;
    if (al <= 16) {
        p = zeroed ? calloc(1, sz) : malloc(sz);
    } else {
#if defined(_WIN32)
        p = _aligned_malloc(sz, al);
        if (p && zeroed) memset(p, 0, sz);
#else
        if (al < sizeof(void *)) al = sizeof(void *);
        if (posix_memalign(&p, al, sz) != 0) p = NULL;
        if (p && zeroed) memset(p, 0, sz);
#endif
    }
    if (!p) abort();
    return p;
}

static void glo_sys_free_impl(void *ptr) {
    if (!ptr) return;
    free(ptr);
}

static void *glo_sys_realloc_impl(void *ptr, size_t size, size_t align, int zeroed) {
    if (!ptr) return glo_sys_alloc_impl(size, align, zeroed);
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    size_t old = glo_sys_usable_size(ptr);
    void *p = NULL;
    if (al <= 16) {
        p = realloc(ptr, sz);
        if (!p) abort();
    } else {
        p = glo_sys_alloc_impl(sz, al, 0);
        size_t n = old < sz ? old : sz;
        if (n > 0) memcpy(p, ptr, n);
        free(ptr);
    }
    if (zeroed) {
        size_t kept = old < sz ? old : sz;
        size_t room = glo_sys_usable_size(p);
        if (room > kept) memset((uint8_t *)p + kept, 0, room - kept);
    }
    return p;
}

typedef enum GloAllocKind {
    GLO_ALLOC_SYSTEM   = 0,
    GLO_ALLOC_ARENA    = 1,
    GLO_ALLOC_BUMP     = 2,
    GLO_ALLOC_TRACKING = 3,
    GLO_ALLOC_CUSTOM   = 4
} GloAllocKind;

typedef void *(*GloAllocFn)(void *ctx, size_t size, size_t align, int32_t zeroed);
typedef void *(*GloReallocFn)(void *ctx, void *ptr, size_t size, size_t align, int32_t zeroed);
typedef void  (*GloFreeFn)(void *ctx, void *ptr);

typedef struct GloAllocFrame {
    struct GloAllocFrame *prev;
    uint32_t              kind;
    uint32_t              flags;
    GloAllocFn            alloc_fn;
    GloReallocFn          realloc_fn;
    GloFreeFn             free_fn;
    void                 *ctx;
} GloAllocFrame;

typedef struct GloArenaChunk {
    struct GloArenaChunk *next;
    uint8_t              *base;
    uint8_t              *cur;
    uint8_t              *end;
} GloArenaChunk;

typedef struct GloArenaState {
    GloAllocFrame  frame;
    GloArenaChunk *head;
    size_t         default_cap;
    size_t         bytes_used;
    size_t         chunk_count;
} GloArenaState;

typedef struct GloBumpState {
    GloAllocFrame frame;
    uint8_t      *base;
    uint8_t      *cur;
    uint8_t      *end;
} GloBumpState;

typedef struct GloAllocStatsC {
    size_t alloc_count;
    size_t realloc_count;
    size_t free_count;
    size_t bytes_allocated;
    size_t bytes_freed;
    size_t live_bytes;
    size_t peak_bytes;
    size_t live_allocs;
} GloAllocStatsC;

typedef struct GloTrackSlot {
    void  *ptr;
    size_t size;
} GloTrackSlot;

typedef struct GloTrackingState {
    GloAllocFrame  frame;
    GloAllocStatsC stats;
    GloTrackSlot  *table;
    size_t         cap;
    size_t         count;
    size_t         tombstones;
} GloTrackingState;

/* Compile-time layout assertions: Glorious stack buffers are `[u64; 24]` (192 bytes). */
typedef char glo_assert_arena_sz[sizeof(GloArenaState) <= 192 ? 1 : -1];
typedef char glo_assert_bump_sz[sizeof(GloBumpState) <= 192 ? 1 : -1];
typedef char glo_assert_track_sz[sizeof(GloTrackingState) <= 192 ? 1 : -1];
typedef char glo_assert_frame_sz[sizeof(GloAllocFrame) <= 192 ? 1 : -1];

#define GLO_ARENA_FLAG_SYS_CHUNKS 1u
#define GLO_TRACK_TOMB ((void *)(uintptr_t)1)

static GLO_ALLOC_TLS GloAllocFrame *g_glo_alloc_hook = NULL;

static void *glo_dispatch_alloc(GloAllocFrame *f, size_t size, size_t align, int zeroed);
static void *glo_dispatch_realloc(GloAllocFrame *f, void *ptr, size_t size, size_t align, int zeroed);
static void  glo_dispatch_free(GloAllocFrame *f, void *ptr);

/* ---------------- Arena helpers ---------------- */

static inline GloArenaChunk *glo_arena_owns(const GloArenaState *st, const void *ptr) {
    uintptr_t addr = (uintptr_t)ptr;
    for (GloArenaChunk *c = st->head; c != NULL; c = c->next) {
        if (addr >= (uintptr_t)c->base && addr < (uintptr_t)c->end) {
            return c;
        }
    }
    return NULL;
}

static GloArenaChunk *glo_arena_add_chunk(GloArenaState *st, size_t min_bytes) {
    size_t cap = st->default_cap;
    if (cap < 64) cap = 64;
    if (cap < min_bytes) cap = min_bytes;
    size_t hdr = (sizeof(GloArenaChunk) + 15u) & ~(size_t)15u;
    if (cap > SIZE_MAX - hdr) {
        abort();
    }
    size_t total = hdr + cap;
    uint8_t *mem = NULL;
    if ((st->frame.flags & GLO_ARENA_FLAG_SYS_CHUNKS) != 0) {
        mem = (uint8_t *)glo_sys_alloc_impl(total, 16, 0);
    } else {
        mem = (uint8_t *)glo_dispatch_alloc(st->frame.prev, total, 16, 0);
    }
    GloArenaChunk *c = (GloArenaChunk *)mem;
    c->next = st->head;
    c->base = mem + hdr;
    c->cur = c->base;
    c->end = c->base + cap;
    st->head = c;
    st->chunk_count += 1;
    if (st->default_cap < (16u * 1024u * 1024u)) {
        size_t doubled = st->default_cap * 2u;
        if (doubled > st->default_cap) st->default_cap = doubled;
    }
    return c;
}

static void *glo_arena_alloc_impl(GloArenaState *st, size_t size, size_t align, int zeroed) {
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    if (al < sizeof(size_t)) al = sizeof(size_t);
    GloArenaChunk *c = st->head;
    if (c != NULL) {
        uintptr_t raw = (uintptr_t)c->cur + sizeof(size_t);
        uintptr_t aligned = (raw + (al - 1)) & ~(al - 1);
        uintptr_t next_cur = aligned + sz;
        if (aligned >= raw && next_cur >= aligned && next_cur <= (uintptr_t)c->end) {
            ((size_t *)aligned)[-1] = sz;
            st->bytes_used += (size_t)(next_cur - (uintptr_t)c->cur);
            c->cur = (uint8_t *)next_cur;
            if (zeroed) memset((void *)aligned, 0, sz);
            return (void *)aligned;
        }
    }
    if (al > SIZE_MAX - sizeof(size_t) || sz > SIZE_MAX - (al + sizeof(size_t))) {
        abort();
    }
    size_t need = sz + al + sizeof(size_t);
    c = glo_arena_add_chunk(st, need);
    uintptr_t raw = (uintptr_t)c->cur + sizeof(size_t);
    uintptr_t aligned = (raw + (al - 1)) & ~(al - 1);
    uintptr_t next_cur = aligned + sz;
    ((size_t *)aligned)[-1] = sz;
    st->bytes_used += (size_t)(next_cur - (uintptr_t)c->cur);
    c->cur = (uint8_t *)next_cur;
    if (zeroed) memset((void *)aligned, 0, sz);
    return (void *)aligned;
}

static void *glo_arena_realloc_impl(GloArenaState *st, void *ptr, size_t size, size_t align, int zeroed) {
    if (!ptr) return glo_arena_alloc_impl(st, size, align, zeroed);
    GloArenaChunk *c = glo_arena_owns(st, ptr);
    if (c == NULL) {
        /* Cross-scope pointer allocated before entering arena: keep in parent allocator! */
        return glo_dispatch_realloc(st->frame.prev, ptr, size, align, zeroed);
    }
    size_t old_sz = ((size_t *)ptr)[-1];
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    if (al < sizeof(size_t)) al = sizeof(size_t);
    int aligned_ok = (((uintptr_t)ptr & (al - 1)) == 0);
    if (aligned_ok && sz <= old_sz) {
        ((size_t *)ptr)[-1] = sz;
        if ((uint8_t *)ptr + old_sz == c->cur) {
            size_t diff = old_sz - sz;
            c->cur = (uint8_t *)ptr + sz;
            if (st->bytes_used >= diff) st->bytes_used -= diff;
        }
        return ptr;
    }
    if (aligned_ok && c == st->head && (uint8_t *)ptr + old_sz == c->cur) {
        uintptr_t end_p = (uintptr_t)ptr + sz;
        if (end_p >= (uintptr_t)ptr && end_p <= (uintptr_t)c->end) {
            ((size_t *)ptr)[-1] = sz;
            st->bytes_used += (sz - old_sz);
            c->cur = (uint8_t *)end_p;
            if (zeroed && sz > old_sz) memset((uint8_t *)ptr + old_sz, 0, sz - old_sz);
            return ptr;
        }
    }
    void *np = glo_arena_alloc_impl(st, sz, al, 0);
    size_t copy_n = old_sz < sz ? old_sz : sz;
    if (copy_n > 0) memcpy(np, ptr, copy_n);
    if (zeroed && sz > copy_n) memset((uint8_t *)np + copy_n, 0, sz - copy_n);
    return np;
}

static void glo_arena_free_impl(GloArenaState *st, void *ptr) {
    if (!ptr) return;
    if (glo_arena_owns(st, ptr) != NULL) {
        return; /* Arena frees all chunks in bulk on teardown */
    }
    /* Cross-scope drop: delegate to parent allocator */
    glo_dispatch_free(st->frame.prev, ptr);
}

static void glo_arena_release_chunks(GloArenaState *st, GloAllocFrame *parent, int keep_one) {
    GloArenaChunk *c = st->head;
    if (keep_one && c != NULL) {
        c->cur = c->base;
        GloArenaChunk *rest = c->next;
        c->next = NULL;
        st->head = c;
        st->bytes_used = 0;
        st->chunk_count = 1;
        c = rest;
    } else {
        st->head = NULL;
        st->bytes_used = 0;
        st->chunk_count = 0;
    }
    while (c != NULL) {
        GloArenaChunk *next = c->next;
        if ((st->frame.flags & GLO_ARENA_FLAG_SYS_CHUNKS) != 0) {
            glo_sys_free_impl(c);
        } else {
            glo_dispatch_free(parent, c);
        }
        c = next;
    }
}

/* ---------------- Bump helpers ---------------- */

static inline int glo_bump_owns(const GloBumpState *st, const void *ptr) {
    uintptr_t addr = (uintptr_t)ptr;
    return addr >= (uintptr_t)st->base && addr < (uintptr_t)st->end;
}

static void *glo_bump_alloc_impl(GloBumpState *st, size_t size, size_t align, int zeroed) {
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    if (al < sizeof(size_t)) al = sizeof(size_t);
    uintptr_t raw = (uintptr_t)st->cur + sizeof(size_t);
    uintptr_t aligned = (raw + (al - 1)) & ~(al - 1);
    uintptr_t next_cur = aligned + sz;
    if (aligned < raw || next_cur < aligned || next_cur > (uintptr_t)st->end) {
        size_t rem = (st->end >= st->cur) ? (size_t)(st->end - st->cur) : 0;
        glo_alloc_panic_bump_oom(sz, rem);
    }
    ((size_t *)aligned)[-1] = sz;
    st->cur = (uint8_t *)next_cur;
    if (zeroed) memset((void *)aligned, 0, sz);
    return (void *)aligned;
}

static void *glo_bump_realloc_impl(GloBumpState *st, void *ptr, size_t size, size_t align, int zeroed) {
    if (!ptr) return glo_bump_alloc_impl(st, size, align, zeroed);
    if (!glo_bump_owns(st, ptr)) {
        return glo_dispatch_realloc(st->frame.prev, ptr, size, align, zeroed);
    }
    size_t old_sz = ((size_t *)ptr)[-1];
    size_t sz = size < 1 ? 1 : size;
    size_t al = glo_norm_align(align);
    if (al < sizeof(size_t)) al = sizeof(size_t);
    int aligned_ok = (((uintptr_t)ptr & (al - 1)) == 0);
    if (aligned_ok && sz <= old_sz) {
        ((size_t *)ptr)[-1] = sz;
        if ((uint8_t *)ptr + old_sz == st->cur) {
            st->cur = (uint8_t *)ptr + sz;
        }
        return ptr;
    }
    if (aligned_ok && (uint8_t *)ptr + old_sz == st->cur) {
        uintptr_t end_p = (uintptr_t)ptr + sz;
        if (end_p >= (uintptr_t)ptr && end_p <= (uintptr_t)st->end) {
            ((size_t *)ptr)[-1] = sz;
            st->cur = (uint8_t *)end_p;
            if (zeroed && sz > old_sz) memset((uint8_t *)ptr + old_sz, 0, sz - old_sz);
            return ptr;
        }
    }
    void *np = glo_bump_alloc_impl(st, sz, al, 0);
    size_t copy_n = old_sz < sz ? old_sz : sz;
    if (copy_n > 0) memcpy(np, ptr, copy_n);
    if (zeroed && sz > copy_n) memset((uint8_t *)np + copy_n, 0, sz - copy_n);
    return np;
}

static void glo_bump_free_impl(GloBumpState *st, void *ptr) {
    if (!ptr) return;
    if (glo_bump_owns(st, ptr)) {
        size_t old_sz = ((size_t *)ptr)[-1];
        if ((uint8_t *)ptr + old_sz == st->cur) {
            st->cur = (uint8_t *)ptr - sizeof(size_t);
        }
        return;
    }
    glo_dispatch_free(st->frame.prev, ptr);
}

/* ---------------- Tracking helpers ---------------- */

static inline size_t glo_ptr_hash(void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 33;
    x *= (uintptr_t)0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= (uintptr_t)0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return (size_t)x;
}

static void glo_track_rehash(GloTrackingState *st, size_t new_cap) {
    GloTrackSlot *nt = (GloTrackSlot *)calloc(new_cap, sizeof(GloTrackSlot));
    if (!nt) abort();
    size_t mask = new_cap - 1;
    if (st->table != NULL) {
        for (size_t i = 0; i < st->cap; i++) {
            void *p = st->table[i].ptr;
            if (p != NULL && p != GLO_TRACK_TOMB) {
                size_t idx = glo_ptr_hash(p) & mask;
                while (nt[idx].ptr != NULL) {
                    idx = (idx + 1) & mask;
                }
                nt[idx].ptr = p;
                nt[idx].size = st->table[i].size;
            }
        }
        free(st->table);
    }
    st->table = nt;
    st->cap = new_cap;
    st->tombstones = 0;
}

static void glo_track_insert(GloTrackingState *st, void *p, size_t sz) {
    if (st->cap == 0 || (st->count + st->tombstones + 1) * 10 >= st->cap * 7) {
        size_t ncap = (st->cap == 0) ? 64 : ((st->count * 2 >= st->cap) ? (st->cap * 2) : st->cap);
        glo_track_rehash(st, ncap);
    }
    size_t mask = st->cap - 1;
    size_t idx = glo_ptr_hash(p) & mask;
    size_t first_tomb = (size_t)-1;
    for (size_t step = 0; step < st->cap; step++) {
        void *cur = st->table[idx].ptr;
        if (cur == p) {
            st->table[idx].size = sz;
            return;
        }
        if (cur == GLO_TRACK_TOMB) {
            if (first_tomb == (size_t)-1) first_tomb = idx;
        } else if (cur == NULL) {
            size_t dst = (first_tomb != (size_t)-1) ? first_tomb : idx;
            if (first_tomb != (size_t)-1) st->tombstones -= 1;
            st->table[dst].ptr = p;
            st->table[dst].size = sz;
            st->count += 1;
            return;
        }
        idx = (idx + 1) & mask;
    }
    /* Fallback: force double if somehow full */
    glo_track_rehash(st, st->cap * 2);
    glo_track_insert(st, p, sz);
}

static int glo_track_remove(GloTrackingState *st, void *p, size_t *out_sz) {
    if (st->cap == 0) return 0;
    size_t mask = st->cap - 1;
    size_t idx = glo_ptr_hash(p) & mask;
    for (size_t step = 0; step < st->cap; step++) {
        void *cur = st->table[idx].ptr;
        if (cur == NULL) return 0;
        if (cur == p) {
            *out_sz = st->table[idx].size;
            st->table[idx].ptr = GLO_TRACK_TOMB;
            st->table[idx].size = 0;
            st->count -= 1;
            st->tombstones += 1;
            return 1;
        }
        idx = (idx + 1) & mask;
    }
    return 0;
}

static void *glo_tracking_alloc_impl(GloTrackingState *st, size_t size, size_t align, int zeroed) {
    size_t sz = size < 1 ? 1 : size;
    void *p = glo_dispatch_alloc(st->frame.prev, sz, align, zeroed);
    glo_track_insert(st, p, sz);
    st->stats.alloc_count += 1;
    st->stats.bytes_allocated += sz;
    st->stats.live_bytes += sz;
    st->stats.live_allocs += 1;
    if (st->stats.live_bytes > st->stats.peak_bytes) {
        st->stats.peak_bytes = st->stats.live_bytes;
    }
    return p;
}

static void *glo_tracking_realloc_impl(GloTrackingState *st, void *ptr, size_t size, size_t align, int zeroed) {
    if (!ptr) return glo_tracking_alloc_impl(st, size, align, zeroed);
    size_t sz = size < 1 ? 1 : size;
    size_t old_sz = 0;
    int found = glo_track_remove(st, ptr, &old_sz);
    void *np = glo_dispatch_realloc(st->frame.prev, ptr, sz, align, zeroed);
    st->stats.realloc_count += 1;
    if (found) {
        glo_track_insert(st, np, sz);
        st->stats.bytes_freed += old_sz;
        st->stats.bytes_allocated += sz;
        st->stats.live_bytes = st->stats.live_bytes - old_sz + sz;
        if (st->stats.live_bytes > st->stats.peak_bytes) {
            st->stats.peak_bytes = st->stats.live_bytes;
        }
    }
    return np;
}

static void glo_tracking_free_impl(GloTrackingState *st, void *ptr) {
    if (!ptr) return;
    size_t old_sz = 0;
    int found = glo_track_remove(st, ptr, &old_sz);
    glo_dispatch_free(st->frame.prev, ptr);
    if (found) {
        st->stats.free_count += 1;
        st->stats.bytes_freed += old_sz;
        if (st->stats.live_bytes >= old_sz) {
            st->stats.live_bytes -= old_sz;
        } else {
            st->stats.live_bytes = 0;
        }
        if (st->stats.live_allocs > 0) {
            st->stats.live_allocs -= 1;
        }
    }
}

/* ---------------- Core dispatch ---------------- */

static int glo_owned_by_outer_scoped(GloAllocFrame *f, const void *ptr, size_t *out_sz) {
    for (GloAllocFrame *cur = f; cur != NULL; cur = cur->prev) {
        if (cur->kind == GLO_ALLOC_ARENA && glo_arena_owns((const GloArenaState *)cur, ptr) != NULL) {
            if (out_sz) *out_sz = ((const size_t *)ptr)[-1];
            return 1;
        }
        if (cur->kind == GLO_ALLOC_BUMP && glo_bump_owns((const GloBumpState *)cur, ptr)) {
            if (out_sz) *out_sz = ((const size_t *)ptr)[-1];
            return 1;
        }
    }
    return 0;
}

static void *glo_dispatch_alloc(GloAllocFrame *f, size_t size, size_t align, int zeroed) {
    if (f == NULL) return glo_sys_alloc_impl(size, align, zeroed);
    switch (f->kind) {
        case GLO_ALLOC_SYSTEM:
            return glo_sys_alloc_impl(size, align, zeroed);
        case GLO_ALLOC_ARENA:
            return glo_arena_alloc_impl((GloArenaState *)f, size, align, zeroed);
        case GLO_ALLOC_BUMP:
            return glo_bump_alloc_impl((GloBumpState *)f, size, align, zeroed);
        case GLO_ALLOC_TRACKING:
            return glo_tracking_alloc_impl((GloTrackingState *)f, size, align, zeroed);
        case GLO_ALLOC_CUSTOM: {
            GloAllocFrame *saved = g_glo_alloc_hook;
            g_glo_alloc_hook = f->prev;
            void *p = f->alloc_fn ? f->alloc_fn(f->ctx, size < 1 ? 1 : size, glo_norm_align(align), zeroed ? 1 : 0)
                                  : glo_dispatch_alloc(f->prev, size, align, zeroed);
            g_glo_alloc_hook = saved;
            if (!p) abort();
            return p;
        }
        default:
            return glo_sys_alloc_impl(size, align, zeroed);
    }
}

static void *glo_dispatch_realloc(GloAllocFrame *f, void *ptr, size_t size, size_t align, int zeroed) {
    if (f == NULL) return glo_sys_realloc_impl(ptr, size, align, zeroed);
    switch (f->kind) {
        case GLO_ALLOC_SYSTEM: {
            size_t old_sz = 0;
            if (ptr && glo_owned_by_outer_scoped(f->prev, ptr, &old_sz)) {
                size_t sz = size < 1 ? 1 : size;
                void *np = glo_sys_alloc_impl(sz, align, 0);
                size_t cn = old_sz < sz ? old_sz : sz;
                if (cn > 0) memcpy(np, ptr, cn);
                if (zeroed && sz > cn) memset((uint8_t *)np + cn, 0, sz - cn);
                return np;
            }
            return glo_sys_realloc_impl(ptr, size, align, zeroed);
        }
        case GLO_ALLOC_ARENA:
            return glo_arena_realloc_impl((GloArenaState *)f, ptr, size, align, zeroed);
        case GLO_ALLOC_BUMP:
            return glo_bump_realloc_impl((GloBumpState *)f, ptr, size, align, zeroed);
        case GLO_ALLOC_TRACKING:
            return glo_tracking_realloc_impl((GloTrackingState *)f, ptr, size, align, zeroed);
        case GLO_ALLOC_CUSTOM: {
            GloAllocFrame *saved = g_glo_alloc_hook;
            g_glo_alloc_hook = f->prev;
            void *p = f->realloc_fn ? f->realloc_fn(f->ctx, ptr, size < 1 ? 1 : size, glo_norm_align(align), zeroed ? 1 : 0)
                                    : glo_dispatch_realloc(f->prev, ptr, size, align, zeroed);
            g_glo_alloc_hook = saved;
            if (!p) abort();
            return p;
        }
        default:
            return glo_sys_realloc_impl(ptr, size, align, zeroed);
    }
}

static void glo_dispatch_free(GloAllocFrame *f, void *ptr) {
    if (!ptr) return;
    if (f == NULL) {
        glo_sys_free_impl(ptr);
        return;
    }
    switch (f->kind) {
        case GLO_ALLOC_SYSTEM:
            if (glo_owned_by_outer_scoped(f->prev, ptr, NULL)) return;
            glo_sys_free_impl(ptr);
            return;
        case GLO_ALLOC_ARENA:
            glo_arena_free_impl((GloArenaState *)f, ptr);
            return;
        case GLO_ALLOC_BUMP:
            glo_bump_free_impl((GloBumpState *)f, ptr);
            return;
        case GLO_ALLOC_TRACKING:
            glo_tracking_free_impl((GloTrackingState *)f, ptr);
            return;
        case GLO_ALLOC_CUSTOM: {
            GloAllocFrame *saved = g_glo_alloc_hook;
            g_glo_alloc_hook = f->prev;
            if (f->free_fn) f->free_fn(f->ctx, ptr);
            else glo_dispatch_free(f->prev, ptr);
            g_glo_alloc_hook = saved;
            return;
        }
        default:
            glo_sys_free_impl(ptr);
            return;
    }
}

/* ---------------- Runtime fast-path hooks (called by glo3_alloc* / glo3_free) ---------------- */

void *glo_scoped_alloc(int64_t size, int64_t align) {
    size_t sz = size < 1 ? 1 : (size_t)size;
    size_t al = align < 1 ? 1 : (size_t)align;
    GloAllocFrame *f = g_glo_alloc_hook;
    if (GLO_LIKELY(f == NULL)) {
        return glo_sys_alloc_impl(sz, al, 0);
    }
    return glo_dispatch_alloc(f, sz, al, 0);
}

void *glo_scoped_alloc_zeroed(int64_t size, int64_t align) {
    size_t sz = size < 1 ? 1 : (size_t)size;
    size_t al = align < 1 ? 1 : (size_t)align;
    GloAllocFrame *f = g_glo_alloc_hook;
    if (GLO_LIKELY(f == NULL)) {
        return glo_sys_alloc_impl(sz, al, 1);
    }
    return glo_dispatch_alloc(f, sz, al, 1);
}

void *glo_scoped_realloc(void *at, int64_t size, int64_t align) {
    size_t sz = size < 1 ? 1 : (size_t)size;
    size_t al = align < 1 ? 1 : (size_t)align;
    GloAllocFrame *f = g_glo_alloc_hook;
    if (GLO_LIKELY(f == NULL)) {
        return glo_sys_realloc_impl(at, sz, al, 1);
    }
    return glo_dispatch_realloc(f, at, sz, al, 1);
}

void *glo_scoped_realloc_unset(void *at, int64_t size, int64_t align) {
    size_t sz = size < 1 ? 1 : (size_t)size;
    size_t al = align < 1 ? 1 : (size_t)align;
    GloAllocFrame *f = g_glo_alloc_hook;
    if (GLO_LIKELY(f == NULL)) {
        return glo_sys_realloc_impl(at, sz, al, 0);
    }
    return glo_dispatch_realloc(f, at, sz, al, 0);
}

void glo_scoped_free(void *at) {
    if (!at) return;
    GloAllocFrame *f = g_glo_alloc_hook;
    if (GLO_LIKELY(f == NULL)) {
        glo_sys_free_impl(at);
        return;
    }
    glo_dispatch_free(f, at);
}

/* Relocate an unwind payload out of an active arena/bump before defer tears it down. */
void *glo_alloc_detach_scoped(void *ptr) {
    if (!ptr || GLO_LIKELY(g_glo_alloc_hook == NULL)) return ptr;
    GloAllocFrame *owner = NULL;
    for (GloAllocFrame *f = g_glo_alloc_hook; f != NULL; f = f->prev) {
        if (f->kind == GLO_ALLOC_ARENA && glo_arena_owns((const GloArenaState *)f, ptr) != NULL) {
            owner = f;
            break;
        }
        if (f->kind == GLO_ALLOC_BUMP && glo_bump_owns((const GloBumpState *)f, ptr)) {
            owner = f;
            break;
        }
    }
    if (!owner) return ptr;
    GloAllocFrame *target = owner->prev;
    while (target != NULL && (target->kind == GLO_ALLOC_ARENA || target->kind == GLO_ALLOC_BUMP)) {
        target = target->prev;
    }
    size_t sz = ((const size_t *)ptr)[-1];
    void *copy = glo_dispatch_alloc(target, sz, 16, 0);
    memcpy(copy, ptr, sz);
    return copy;
}

/* ---------------- Public C ABI for std::alloc ---------------- */

uintptr_t glo_alloc_sys_alloc(size_t size, size_t align, int32_t zeroed) {
    return (uintptr_t)glo_sys_alloc_impl(size, align, zeroed != 0);
}

uintptr_t glo_alloc_sys_realloc(uintptr_t ptr, size_t size, size_t align, int32_t zeroed) {
    return (uintptr_t)glo_sys_realloc_impl((void *)ptr, size, align, zeroed != 0);
}

void glo_alloc_sys_free(uintptr_t ptr) {
    glo_sys_free_impl((void *)ptr);
}

static void glo_alloc_unlink(GloAllocFrame *target) {
    GloAllocFrame **pp = &g_glo_alloc_hook;
    while (*pp != NULL) {
        if (*pp == target) {
            *pp = target->prev;
            target->prev = NULL;
            return;
        }
        pp = &(*pp)->prev;
    }
}

void glo_alloc_arena_push(uintptr_t state_buf, size_t capacity) {
    GloArenaState *st = (GloArenaState *)state_buf;
    memset(st, 0, sizeof(*st));
    st->frame.prev = g_glo_alloc_hook;
    st->frame.kind = GLO_ALLOC_ARENA;
    st->frame.flags = 0;
    st->default_cap = capacity < 64 ? 64 : capacity;
    (void)glo_arena_add_chunk(st, st->default_cap);
    g_glo_alloc_hook = &st->frame;
}

void glo_alloc_arena_pop(uintptr_t state_buf) {
    GloArenaState *st = (GloArenaState *)state_buf;
    glo_alloc_unlink(&st->frame);
    glo_arena_release_chunks(st, g_glo_alloc_hook, 0);
}

void glo_alloc_bump_push(uintptr_t state_buf, uintptr_t buf_ptr, size_t buf_len) {
    GloBumpState *st = (GloBumpState *)state_buf;
    memset(st, 0, sizeof(*st));
    st->frame.prev = g_glo_alloc_hook;
    st->frame.kind = GLO_ALLOC_BUMP;
    st->base = (uint8_t *)buf_ptr;
    st->cur = (uint8_t *)buf_ptr;
    st->end = (uint8_t *)buf_ptr + buf_len;
    g_glo_alloc_hook = &st->frame;
}

size_t glo_alloc_bump_pop(uintptr_t state_buf) {
    GloBumpState *st = (GloBumpState *)state_buf;
    glo_alloc_unlink(&st->frame);
    return (st->cur >= st->base) ? (size_t)(st->cur - st->base) : 0;
}

void glo_alloc_tracking_push(uintptr_t state_buf) {
    GloTrackingState *st = (GloTrackingState *)state_buf;
    memset(st, 0, sizeof(*st));
    st->frame.prev = g_glo_alloc_hook;
    st->frame.kind = GLO_ALLOC_TRACKING;
    g_glo_alloc_hook = &st->frame;
}

void glo_alloc_tracking_pop(uintptr_t state_buf, uintptr_t stats_out_ptr) {
    GloTrackingState *st = (GloTrackingState *)state_buf;
    glo_alloc_unlink(&st->frame);
    if (stats_out_ptr != 0) {
        size_t *out = (size_t *)stats_out_ptr;
        out[0] = st->stats.alloc_count;
        out[1] = st->stats.realloc_count;
        out[2] = st->stats.free_count;
        out[3] = st->stats.bytes_allocated;
        out[4] = st->stats.bytes_freed;
        out[5] = st->stats.live_bytes;
        out[6] = st->stats.peak_bytes;
        out[7] = st->stats.live_allocs;
    }
    if (st->table != NULL) {
        free(st->table);
        st->table = NULL;
    }
    st->cap = 0;
    st->count = 0;
    st->tombstones = 0;
}

void glo_alloc_system_push(uintptr_t state_buf) {
    GloAllocFrame *f = (GloAllocFrame *)state_buf;
    memset(f, 0, sizeof(*f));
    f->prev = g_glo_alloc_hook;
    f->kind = GLO_ALLOC_SYSTEM;
    g_glo_alloc_hook = f;
}

void glo_alloc_system_pop(uintptr_t state_buf) {
    GloAllocFrame *f = (GloAllocFrame *)state_buf;
    glo_alloc_unlink(f);
}

void *glo_alloc_push_hook(void *alloc_fn, void *realloc_fn, void *free_fn, void *ctx) {
    GloAllocFrame *f = (GloAllocFrame *)calloc(1, sizeof(GloAllocFrame));
    if (!f) abort();
    f->prev = g_glo_alloc_hook;
    f->kind = GLO_ALLOC_CUSTOM;
    f->alloc_fn = (GloAllocFn)alloc_fn;
    f->realloc_fn = (GloReallocFn)realloc_fn;
    f->free_fn = (GloFreeFn)free_fn;
    f->ctx = ctx;
    g_glo_alloc_hook = f;
    return (void *)f;
}

void glo_alloc_pop_hook(void *frame_handle) {
    if (!frame_handle) return;
    GloAllocFrame *f = (GloAllocFrame *)frame_handle;
    glo_alloc_unlink(f);
    free(f);
}

/* ---------------- Standalone reusable Arena C ABI ---------------- */

uintptr_t glo_alloc_arena_new(size_t capacity) {
    GloArenaState *st = (GloArenaState *)calloc(1, sizeof(GloArenaState));
    if (!st) abort();
    st->frame.kind = GLO_ALLOC_ARENA;
    st->frame.flags = GLO_ARENA_FLAG_SYS_CHUNKS;
    st->default_cap = capacity < 64 ? 64 : capacity;
    (void)glo_arena_add_chunk(st, st->default_cap);
    return (uintptr_t)st;
}

void glo_alloc_arena_destroy(uintptr_t handle) {
    if (handle == 0) return;
    GloArenaState *st = (GloArenaState *)handle;
    glo_arena_release_chunks(st, NULL, 0);
    free(st);
}

void glo_alloc_arena_reset(uintptr_t handle) {
    if (handle == 0) return;
    GloArenaState *st = (GloArenaState *)handle;
    glo_arena_release_chunks(st, NULL, 1);
}

size_t glo_alloc_arena_bytes_used(uintptr_t handle) {
    if (handle == 0) return 0;
    return ((const GloArenaState *)handle)->bytes_used;
}

size_t glo_alloc_arena_chunk_count(uintptr_t handle) {
    if (handle == 0) return 0;
    return ((const GloArenaState *)handle)->chunk_count;
}

uintptr_t glo_alloc_arena_alloc_raw(uintptr_t handle, size_t size, size_t align, int32_t zeroed) {
    if (handle == 0) return 0;
    return (uintptr_t)glo_arena_alloc_impl((GloArenaState *)handle, size, align, zeroed != 0);
}

uintptr_t glo_alloc_arena_realloc_raw(uintptr_t handle, uintptr_t ptr, size_t size, size_t align, int32_t zeroed) {
    if (handle == 0) return 0;
    return (uintptr_t)glo_arena_realloc_impl((GloArenaState *)handle, (void *)ptr, size, align, zeroed != 0);
}

void glo_alloc_arena_free_raw(uintptr_t handle, uintptr_t ptr) {
    if (handle == 0 || ptr == 0) return;
    glo_arena_free_impl((GloArenaState *)handle, (void *)ptr);
}

void glo_alloc_arena_enter(uintptr_t handle) {
    if (handle == 0) return;
    GloArenaState *st = (GloArenaState *)handle;
    st->frame.prev = g_glo_alloc_hook;
    g_glo_alloc_hook = &st->frame;
}

void glo_alloc_arena_leave(uintptr_t handle) {
    if (handle == 0) return;
    GloArenaState *st = (GloArenaState *)handle;
    glo_alloc_unlink(&st->frame);
}
