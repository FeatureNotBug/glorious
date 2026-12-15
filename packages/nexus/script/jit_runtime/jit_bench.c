/*
 * jit_bench.c — Native x86_64 JIT Execution & Benchmark Harness for `nexus_script::gbc_jit`.
 *
 * Linked with `jit_exec.o` and the Glorious `gbc_jit` test driver via `run_jit_tests.sh`,
 * or compiled standalone with `-DJIT_BENCH_STANDALONE` to self-test the W^X executor directly.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct GbcJitHandle GbcJitHandle;

extern GbcJitHandle *gbc_jit_alloc_wx(const uint8_t *code, size_t code_len);
extern int64_t gbc_jit_call(const GbcJitHandle *h, uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots);
extern void gbc_jit_free(GbcJitHandle *h);
extern int64_t gbc_jit_exec_once(const uint8_t *code, size_t code_len,
                                 uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots);

static uint64_t now_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/*
 * Execute a JIT-compiled `GbcFn` once under strict W^X (`mmap(RW) -> mprotect(RX) -> call -> munmap`).
 * Returns JIT status code (`0=OK, 1=FUEL_EXHAUSTED, 2=TRAP_DIV_ZERO, 3=TRAP_UNREACHABLE, -1=EXEC_ERR`).
 */
int64_t gbc_jit_verify_and_run(
    const uint8_t *code,
    size_t code_len,
    size_t reg_count,
    size_t ret_out_reg,
    size_t slot_count,
    const uint32_t *param_regs,
    const uint64_t *param_vals,
    size_t param_count,
    int64_t fuel_limit,
    uint64_t *out_value,
    int64_t *out_fuel_used
) {
    size_t alloc_regs = (reg_count > 0u) ? reg_count : 1u;
    size_t alloc_slots = (slot_count > 0u) ? slot_count : 1u;
    uint64_t *regs = (uint64_t *)calloc(alloc_regs, sizeof(uint64_t));
    uint64_t *slots = (uint64_t *)calloc(alloc_slots, sizeof(uint64_t));
    if (regs == NULL || slots == NULL) {
        free(regs);
        free(slots);
        return -1;
    }
    for (size_t i = 0u; i < param_count; ++i) {
        uint32_t pr = param_regs[i];
        if ((size_t)pr < alloc_regs) {
            regs[pr] = param_vals[i];
        }
    }
    int64_t fuel = fuel_limit;
    int64_t status = gbc_jit_exec_once(code, code_len, regs, &fuel, slots);
    if (out_value != NULL) {
        *out_value = (ret_out_reg < alloc_regs) ? regs[ret_out_reg] : 0ull;
    }
    if (out_fuel_used != NULL) {
        *out_fuel_used = fuel_limit - fuel;
    }
    free(regs);
    free(slots);
    return status;
}

/*
 * Map JIT code W^X once (simulating a warm JIT code cache), execute `runs` timed iterations
 * resetting `regs`/`slots`/`fuel` before every call, and return elapsed nanoseconds.
 */
int64_t gbc_jit_bench_loop(
    const uint8_t *code,
    size_t code_len,
    size_t reg_count,
    size_t ret_out_reg,
    size_t slot_count,
    const uint32_t *param_regs,
    const uint64_t *param_vals,
    size_t param_count,
    int64_t fuel_limit,
    size_t runs,
    uint64_t *out_value,
    uint64_t *out_elapsed_ns
) {
    GbcJitHandle *h = gbc_jit_alloc_wx(code, code_len);
    if (h == NULL) {
        return -1;
    }
    size_t alloc_regs = (reg_count > 0u) ? reg_count : 1u;
    size_t alloc_slots = (slot_count > 0u) ? slot_count : 1u;
    uint64_t *regs = (uint64_t *)calloc(alloc_regs, sizeof(uint64_t));
    uint64_t *slots = (uint64_t *)calloc(alloc_slots, sizeof(uint64_t));
    if (regs == NULL || slots == NULL) {
        free(regs);
        free(slots);
        gbc_jit_free(h);
        return -1;
    }

    /* Warmup call */
    for (size_t i = 0u; i < param_count; ++i) {
        if ((size_t)param_regs[i] < alloc_regs) {
            regs[param_regs[i]] = param_vals[i];
        }
    }
    int64_t fuel = fuel_limit;
    int64_t status = gbc_jit_call(h, regs, &fuel, slots);
    if (status != 0) {
        free(regs);
        free(slots);
        gbc_jit_free(h);
        return status;
    }

    uint64_t t0 = now_monotonic_ns();
    uint64_t last_val = 0ull;
    for (size_t r = 0u; r < runs; ++r) {
        memset(regs, 0, alloc_regs * sizeof(uint64_t));
        memset(slots, 0, alloc_slots * sizeof(uint64_t));
        for (size_t i = 0u; i < param_count; ++i) {
            if ((size_t)param_regs[i] < alloc_regs) {
                regs[param_regs[i]] = param_vals[i];
            }
        }
        fuel = fuel_limit;
        status = gbc_jit_call(h, regs, &fuel, slots);
        if (status != 0) {
            break;
        }
        last_val = (ret_out_reg < alloc_regs) ? regs[ret_out_reg] : 0ull;
    }
    uint64_t t1 = now_monotonic_ns();

    if (out_value != NULL) {
        *out_value = last_val;
    }
    if (out_elapsed_ns != NULL) {
        *out_elapsed_ns = (t1 > t0) ? (t1 - t0) : 1ull;
    }
    free(regs);
    free(slots);
    gbc_jit_free(h);
    return status;
}

#ifdef JIT_BENCH_STANDALONE
int main(void) {
    /*
     * Hand-assembled SysV AMD64 W^X smoke test:
     *   mov rax, [rdi]       ; 48 8b 07
     *   add rax, 42          ; 48 83 c0 2a
     *   mov [rdi + 8], rax   ; 48 89 47 08
     *   sub qword [rsi], 3   ; 48 83 2e 03
     *   xor eax, eax         ; 31 c0
     *   ret                  ; c3
     */
    const uint8_t stub[] = {
        0x48, 0x8b, 0x07,
        0x48, 0x83, 0xc0, 0x2a,
        0x48, 0x89, 0x47, 0x08,
        0x48, 0x83, 0x2e, 0x03,
        0x31, 0xc0,
        0xc3
    };
    uint32_t pregs[1] = {0u};
    uint64_t pvals[1] = {100ull};
    uint64_t out_val = 0ull;
    int64_t fuel_used = 0;
    int64_t st = gbc_jit_verify_and_run(
        stub, sizeof(stub), 2u, 1u, 1u, pregs, pvals, 1u, 1000, &out_val, &fuel_used
    );
    if (st != 0 || out_val != 142ull || fuel_used != 3) {
        fprintf(stderr, "FAIL standalone W^X test: st=%ld val=%lu fuel=%ld\n",
                (long)st, (unsigned long)out_val, (long)fuel_used);
        return 1;
    }
    printf("jit_bench standalone W^X smoke test: OK (100 + 42 = %lu, fuel_used=%ld)\n",
           (unsigned long)out_val, (long)fuel_used);
    return 0;
}
#endif
