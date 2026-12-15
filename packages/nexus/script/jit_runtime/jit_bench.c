/*
 * jit_bench.c — Native x86_64 JIT Execution, Host-Call Trampoline & Benchmark Harness
 * for `nexus_script::gbc_jit`.
 *
 * Linked with `jit_exec.o` and the Glorious `gbc_jit` test driver via `run_jit_tests.sh`,
 * or compiled standalone with `-DJIT_BENCH_STANDALONE` to self-test the W^X executor
 * and host-call trampoline directly.
 */

#define _POSIX_C_SOURCE 200809L

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct GbcJitHandle GbcJitHandle;

typedef int64_t (*gbc_jit_host_call_fn_t)(
    void *host_ctx,
    uint32_t ext_id,
    const uint64_t *args,
    uint32_t argc,
    uint64_t *ret_out,
    int64_t *fuel_ptr
);

extern GbcJitHandle *gbc_jit_alloc_wx(const uint8_t *code, size_t code_len);
extern int64_t gbc_jit_call(const GbcJitHandle *h, uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots);
extern int64_t gbc_jit_call_host(const GbcJitHandle *h, uint64_t *regs, int64_t *fuel_ptr,
                                 uint64_t *slots, gbc_jit_host_call_fn_t host_fn, void *host_ctx);
extern void gbc_jit_free(GbcJitHandle *h);
extern int64_t gbc_jit_exec_once(const uint8_t *code, size_t code_len,
                                 uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots);
extern int64_t gbc_jit_exec_once_host(const uint8_t *code, size_t code_len,
                                      uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots,
                                      gbc_jit_host_call_fn_t host_fn, void *host_ctx);
extern void *nexus_jit_alloc_exec(const uint8_t *code, size_t len);
extern int64_t nexus_jit_call_handle(void *handle, uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots);
extern int64_t nexus_jit_call_handle_host(void *handle, uint64_t *regs, int64_t *fuel_ptr,
                                          uint64_t *slots, gbc_jit_host_call_fn_t host_fn,
                                          void *host_ctx);
extern void nexus_jit_free_exec(void *handle, size_t len);

static uint64_t now_monotonic_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* =========================================================================
 * Deterministic Math Matching `covey_math::scalar` Bit-for-Bit (Zero libm)
 * ========================================================================= */

static float u64_to_f32_bits(uint64_t u) {
    uint32_t w = (uint32_t)(u & 0xFFFFFFFFull);
    float f = 0.0f;
    memcpy(&f, &w, sizeof(f));
    return f;
}

static uint64_t f32_to_u64_bits(float f) {
    uint32_t w = 0u;
    memcpy(&w, &f, sizeof(w));
    return (uint64_t)w;
}

static double jit_floor_f64(double x) {
    int64_t i = (int64_t)x;
    return ((double)i > x) ? (double)(i - 1) : (double)i;
}

static float jit_floor_f32(float x) {
    int64_t i = (int64_t)x;
    return ((float)i > x) ? (float)(i - 1) : (float)i;
}

static float jit_ceil_f32(float x) {
    int64_t i = (int64_t)x;
    return ((float)i < x) ? (float)(i + 1) : (float)i;
}

static float jit_abs_f32(float x) {
    uint32_t w = 0u;
    memcpy(&w, &x, sizeof(w));
    w &= 0x7FFFFFFFu;
    float r = 0.0f;
    memcpy(&r, &w, sizeof(r));
    return r;
}

static float jit_sqrt_f32(float x) {
    if (x < 0.0f) {
        uint32_t nan_bits = 0x7FC00000u;
        float r = 0.0f;
        memcpy(&r, &nan_bits, sizeof(r));
        return r;
    }
    if (x == 0.0f) {
        return x;
    }
    double d = (double)x;
    uint64_t bits = 0ull;
    memcpy(&bits, &d, sizeof(bits));
    bits = (bits >> 1) + 0x1ff8000000000000ull;
    double y = 0.0;
    memcpy(&y, &bits, sizeof(y));
    for (int k = 0; k < 5; ++k) {
        y = 0.5 * (y + d / y);
    }
    return (float)y;
}

static double jit_sin_poly_64(double x) {
    double x2 = x * x;
    double p = 1.0 / 39916800.0;
    p = -1.0 / 362880.0 + x2 * p;
    p = 1.0 / 5040.0 + x2 * p;
    p = -1.0 / 120.0 + x2 * p;
    p = 1.0 / 6.0 + x2 * p;
    return x - x * x2 * p;
}

static double jit_cos_poly_64(double x) {
    double x2 = x * x;
    double p = -1.0 / 3628800.0;
    p = 1.0 / 40320.0 + x2 * p;
    p = -1.0 / 720.0 + x2 * p;
    p = 1.0 / 24.0 + x2 * p;
    p = -0.5 + x2 * p;
    return 1.0 + x2 * p;
}

static void jit_sin_cos_f32(float rad, float *out_s, float *out_c) {
    const double half_pi = 1.57079632679489661923;
    double x = (double)rad;
    double q_f = jit_floor_f64(x / half_pi + 0.5);
    double r = x - q_f * half_pi;
    double s = jit_sin_poly_64(r);
    double c = jit_cos_poly_64(r);
    int64_t q_mod = (int64_t)(q_f - 4.0 * jit_floor_f64(q_f * 0.25));
    if (q_mod == 0) {
        *out_s = (float)s;
        *out_c = (float)c;
    } else if (q_mod == 1) {
        *out_s = (float)c;
        *out_c = (float)(0.0 - s);
    } else if (q_mod == 2) {
        *out_s = (float)(0.0 - s);
        *out_c = (float)(0.0 - c);
    } else {
        *out_s = (float)(0.0 - c);
        *out_c = (float)s;
    }
}

/* =========================================================================
 * Pure-Compute W^X Verify & Benchmark Entrypoints (100% Backward Compatible)
 * ========================================================================= */

int64_t gbc_jit_verify_and_run_host(
    const uint8_t *code,
    size_t code_len,
    size_t reg_count,
    size_t ret_out_reg,
    size_t slot_count,
    const uint32_t *param_regs,
    const uint64_t *param_vals,
    size_t param_count,
    int64_t fuel_limit,
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx,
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
    void *h = nexus_jit_alloc_exec(code, code_len);
    if (h == NULL) {
        free(regs);
        free(slots);
        return -1;
    }
    int64_t status = nexus_jit_call_handle_host(h, regs, &fuel, slots, host_fn, host_ctx);
    nexus_jit_free_exec(h, code_len);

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
    return gbc_jit_verify_and_run_host(
        code, code_len, reg_count, ret_out_reg, slot_count,
        param_regs, param_vals, param_count, fuel_limit,
        NULL, NULL, out_value, out_fuel_used
    );
}

int64_t gbc_jit_bench_loop_host(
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
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx,
    uint64_t *out_value,
    uint64_t *out_elapsed_ns
) {
    void *h = nexus_jit_alloc_exec(code, code_len);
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
        nexus_jit_free_exec(h, code_len);
        return -1;
    }

    /* Warmup call */
    for (size_t i = 0u; i < param_count; ++i) {
        if ((size_t)param_regs[i] < alloc_regs) {
            regs[param_regs[i]] = param_vals[i];
        }
    }
    int64_t fuel = fuel_limit;
    int64_t status = nexus_jit_call_handle_host(h, regs, &fuel, slots, host_fn, host_ctx);
    if (status != 0) {
        free(regs);
        free(slots);
        nexus_jit_free_exec(h, code_len);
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
        status = nexus_jit_call_handle_host(h, regs, &fuel, slots, host_fn, host_ctx);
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
    nexus_jit_free_exec(h, code_len);
    return status;
}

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
    return gbc_jit_bench_loop_host(
        code, code_len, reg_count, ret_out_reg, slot_count,
        param_regs, param_vals, param_count, fuel_limit, runs,
        NULL, NULL, out_value, out_elapsed_ns
    );
}

/* =========================================================================
 * World Script Host-Call Trampoline (for Live `on_update` Parity & Bench)
 * ========================================================================= */

enum {
    EXT_KIND_UNKNOWN       = 0u,
    EXT_KIND_SINF          = 1u,
    EXT_KIND_COSF          = 2u,
    EXT_KIND_FABSF         = 3u,
    EXT_KIND_SQRTF         = 4u,
    EXT_KIND_FMINF         = 5u,
    EXT_KIND_FMAXF         = 6u,
    EXT_KIND_CLAMP         = 7u,
    EXT_KIND_LERP          = 8u,
    EXT_KIND_TIME          = 9u,
    EXT_KIND_DT            = 10u,
    EXT_KIND_POS_X         = 11u,
    EXT_KIND_POS_Y         = 12u,
    EXT_KIND_POS_Z         = 13u,
    EXT_KIND_SET_POSITION  = 14u,
    EXT_KIND_SET_ROTATION  = 15u,
    EXT_KIND_ROTATE_BY     = 16u,
    EXT_KIND_SET_COLOR     = 17u,
    EXT_KIND_SET_EMISSIVE  = 18u,
    EXT_KIND_SET_LIGHT     = 19u,
    EXT_KIND_FLOOR         = 20u,
    EXT_KIND_CEIL          = 21u,
    EXT_KIND_PLAYER_DIST   = 22u
};

/* Flat 8-word log stride per recorded world command: [ext_id, argc, fuel_at_call, a0..a4] */
#define JIT_WORLD_LOG_STRIDE 8u

typedef struct GbcJitWorldCtx {
    const uint32_t *ext_kinds;
    size_t ext_count;
    float time_sec;
    float dt_sec;
    float pos_x;
    float pos_y;
    float pos_z;
    float player_dist;
    int64_t extra_host_fuel_cost;
    uint64_t *cmd_log;
    size_t cmd_log_cap;
    size_t cmd_count;
    uint64_t total_host_calls;
} GbcJitWorldCtx;

static int64_t gbc_jit_world_host_trampoline(
    void *raw_ctx,
    uint32_t ext_id,
    const uint64_t *args,
    uint32_t argc,
    uint64_t *ret_out,
    int64_t *fuel_ptr
) {
    GbcJitWorldCtx *ctx = (GbcJitWorldCtx *)raw_ctx;
    if (ctx == NULL || fuel_ptr == NULL || ret_out == NULL) {
        return 4; /* JIT_STATUS_TRAP_HOST */
    }
    if ((size_t)ext_id >= ctx->ext_count) {
        return 4;
    }
    if (ctx->extra_host_fuel_cost > 0) {
        *fuel_ptr -= ctx->extra_host_fuel_cost;
        if (*fuel_ptr < 0) {
            *fuel_ptr = 0;
            return 1; /* JIT_STATUS_FUEL_EXHAUSTED */
        }
    }
    ctx->total_host_calls += 1ull;

    uint32_t kind = ctx->ext_kinds[ext_id];
    switch (kind) {
        case EXT_KIND_SINF: {
            float s = 0.0f, c = 0.0f;
            jit_sin_cos_f32((argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f, &s, &c);
            *ret_out = f32_to_u64_bits(s);
            return 0;
        }
        case EXT_KIND_COSF: {
            float s = 0.0f, c = 0.0f;
            jit_sin_cos_f32((argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f, &s, &c);
            *ret_out = f32_to_u64_bits(c);
            return 0;
        }
        case EXT_KIND_FABSF: {
            float v = (argc >= 1u) ? jit_abs_f32(u64_to_f32_bits(args[0])) : 0.0f;
            *ret_out = f32_to_u64_bits(v);
            return 0;
        }
        case EXT_KIND_SQRTF: {
            float v = (argc >= 1u) ? jit_sqrt_f32(u64_to_f32_bits(args[0])) : 0.0f;
            *ret_out = f32_to_u64_bits(v);
            return 0;
        }
        case EXT_KIND_FMINF: {
            float a = (argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f;
            float b = (argc >= 2u) ? u64_to_f32_bits(args[1]) : 0.0f;
            *ret_out = f32_to_u64_bits((a < b) ? a : b);
            return 0;
        }
        case EXT_KIND_FMAXF: {
            float a = (argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f;
            float b = (argc >= 2u) ? u64_to_f32_bits(args[1]) : 0.0f;
            *ret_out = f32_to_u64_bits((a > b) ? a : b);
            return 0;
        }
        case EXT_KIND_CLAMP: {
            float x = (argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f;
            float lo = (argc >= 2u) ? u64_to_f32_bits(args[1]) : 0.0f;
            float hi = (argc >= 3u) ? u64_to_f32_bits(args[2]) : 0.0f;
            float m = (hi < x) ? hi : x;
            float r = (lo > m) ? lo : m;
            *ret_out = f32_to_u64_bits(r);
            return 0;
        }
        case EXT_KIND_LERP: {
            float a = (argc >= 1u) ? u64_to_f32_bits(args[0]) : 0.0f;
            float b = (argc >= 2u) ? u64_to_f32_bits(args[1]) : 0.0f;
            float t = (argc >= 3u) ? u64_to_f32_bits(args[2]) : 0.0f;
            *ret_out = f32_to_u64_bits(a + (b - a) * t);
            return 0;
        }
        case EXT_KIND_FLOOR: {
            float v = (argc >= 1u) ? jit_floor_f32(u64_to_f32_bits(args[0])) : 0.0f;
            *ret_out = f32_to_u64_bits(v);
            return 0;
        }
        case EXT_KIND_CEIL: {
            float v = (argc >= 1u) ? jit_ceil_f32(u64_to_f32_bits(args[0])) : 0.0f;
            *ret_out = f32_to_u64_bits(v);
            return 0;
        }
        case EXT_KIND_TIME:
            *ret_out = f32_to_u64_bits(ctx->time_sec);
            return 0;
        case EXT_KIND_DT:
            *ret_out = f32_to_u64_bits(ctx->dt_sec);
            return 0;
        case EXT_KIND_POS_X:
            *ret_out = f32_to_u64_bits(ctx->pos_x);
            return 0;
        case EXT_KIND_POS_Y:
            *ret_out = f32_to_u64_bits(ctx->pos_y);
            return 0;
        case EXT_KIND_POS_Z:
            *ret_out = f32_to_u64_bits(ctx->pos_z);
            return 0;
        case EXT_KIND_PLAYER_DIST:
            *ret_out = f32_to_u64_bits(ctx->player_dist);
            return 0;
        case EXT_KIND_SET_POSITION:
        case EXT_KIND_SET_ROTATION:
        case EXT_KIND_ROTATE_BY:
        case EXT_KIND_SET_COLOR:
        case EXT_KIND_SET_EMISSIVE:
        case EXT_KIND_SET_LIGHT: {
            if (ctx->cmd_log != NULL && ctx->cmd_count < ctx->cmd_log_cap) {
                uint64_t *row = ctx->cmd_log + (ctx->cmd_count * JIT_WORLD_LOG_STRIDE);
                row[0] = (uint64_t)ext_id;
                row[1] = (uint64_t)argc;
                row[2] = (uint64_t)(*fuel_ptr);
                for (uint32_t k = 0u; k < 5u; ++k) {
                    row[3u + k] = (k < argc) ? args[k] : 0ull;
                }
            }
            ctx->cmd_count += 1u;
            *ret_out = 0ull;
            return 0;
        }
        default:
            return 4;
    }
}

int64_t gbc_jit_verify_and_run_world(
    const uint8_t *code,
    size_t code_len,
    size_t reg_count,
    size_t ret_out_reg,
    size_t slot_count,
    const uint32_t *param_regs,
    const uint64_t *param_vals,
    size_t param_count,
    int64_t fuel_limit,
    const uint32_t *ext_kinds,
    size_t ext_count,
    const uint32_t *world_f32_bits, /* [time, dt, pos_x, pos_y, pos_z, player_dist] */
    int64_t extra_host_fuel_cost,
    uint64_t *cmd_log,
    size_t cmd_log_cap,
    uint64_t *out_cmd_count,
    uint64_t *out_total_host_calls,
    uint64_t *out_value,
    int64_t *out_fuel_used
) {
    GbcJitWorldCtx wctx;
    memset(&wctx, 0, sizeof(wctx));
    wctx.ext_kinds = ext_kinds;
    wctx.ext_count = ext_count;
    if (world_f32_bits != NULL) {
        wctx.time_sec = u64_to_f32_bits((uint64_t)world_f32_bits[0]);
        wctx.dt_sec = u64_to_f32_bits((uint64_t)world_f32_bits[1]);
        wctx.pos_x = u64_to_f32_bits((uint64_t)world_f32_bits[2]);
        wctx.pos_y = u64_to_f32_bits((uint64_t)world_f32_bits[3]);
        wctx.pos_z = u64_to_f32_bits((uint64_t)world_f32_bits[4]);
        wctx.player_dist = u64_to_f32_bits((uint64_t)world_f32_bits[5]);
    }
    wctx.extra_host_fuel_cost = extra_host_fuel_cost;
    wctx.cmd_log = cmd_log;
    wctx.cmd_log_cap = cmd_log_cap;

    int64_t st = gbc_jit_verify_and_run_host(
        code, code_len, reg_count, ret_out_reg, slot_count,
        param_regs, param_vals, param_count, fuel_limit,
        gbc_jit_world_host_trampoline, &wctx, out_value, out_fuel_used
    );
    if (out_cmd_count != NULL) {
        *out_cmd_count = (uint64_t)wctx.cmd_count;
    }
    if (out_total_host_calls != NULL) {
        *out_total_host_calls = wctx.total_host_calls;
    }
    return st;
}

int64_t gbc_jit_bench_world_loop(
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
    const uint32_t *ext_kinds,
    size_t ext_count,
    const uint32_t *world_f32_bits,
    uint64_t *out_value,
    uint64_t *out_total_host_calls,
    uint64_t *out_elapsed_ns
) {
    GbcJitWorldCtx wctx;
    memset(&wctx, 0, sizeof(wctx));
    wctx.ext_kinds = ext_kinds;
    wctx.ext_count = ext_count;
    if (world_f32_bits != NULL) {
        wctx.time_sec = u64_to_f32_bits((uint64_t)world_f32_bits[0]);
        wctx.dt_sec = u64_to_f32_bits((uint64_t)world_f32_bits[1]);
        wctx.pos_x = u64_to_f32_bits((uint64_t)world_f32_bits[2]);
        wctx.pos_y = u64_to_f32_bits((uint64_t)world_f32_bits[3]);
        wctx.pos_z = u64_to_f32_bits((uint64_t)world_f32_bits[4]);
        wctx.player_dist = u64_to_f32_bits((uint64_t)world_f32_bits[5]);
    }

    int64_t st = gbc_jit_bench_loop_host(
        code, code_len, reg_count, ret_out_reg, slot_count,
        param_regs, param_vals, param_count, fuel_limit, runs,
        gbc_jit_world_host_trampoline, &wctx, out_value, out_elapsed_ns
    );
    if (out_total_host_calls != NULL) {
        *out_total_host_calls = wctx.total_host_calls;
    }
    return st;
}

#ifdef JIT_BENCH_STANDALONE
typedef struct StandaloneHostCtx {
    uint64_t magic;
    uint32_t last_ext_id;
    uint32_t last_argc;
    uint64_t last_a0;
    uint64_t last_a1;
    int64_t fail_status;
} StandaloneHostCtx;

static int64_t standalone_host_cb(
    void *raw_ctx,
    uint32_t ext_id,
    const uint64_t *args,
    uint32_t argc,
    uint64_t *ret_out,
    int64_t *fuel_ptr
) {
    StandaloneHostCtx *c = (StandaloneHostCtx *)raw_ctx;
    if (c == NULL || c->magic != 0xCAFEBABE12345678ull) {
        return 99;
    }
    c->last_ext_id = ext_id;
    c->last_argc = argc;
    c->last_a0 = (argc >= 1u) ? args[0] : 0ull;
    c->last_a1 = (argc >= 2u) ? args[1] : 0ull;
    *fuel_ptr -= 5;
    if (c->fail_status != 0) {
        return c->fail_status;
    }
    *ret_out = c->last_a0 * 3ull + c->last_a1;
    return 0;
}

int main(void) {
    /*
     * 1. Hand-assembled SysV AMD64 W^X pure-compute smoke test:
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

    /*
     * 2. Hand-assembled SysV AMD64 W^X host-call trampoline test:
     *   push r12                 ; 41 54
     *   push r13                 ; 41 55
     *   sub rsp, 40              ; 48 83 ec 28   (ret_addr 8 + 16 + 40 = 64 => 16B aligned!)
     *   mov r12, rdi             ; 49 89 fc      (regs)
     *   mov r13, rsi             ; 49 89 f5      (fuel_ptr)
     *   test rcx, rcx            ; 48 85 c9      (host_fn == NULL?)
     *   je +64                   ; 74 40         -> trap_null
     *   mov rax, [r12]           ; 49 8b 04 24
     *   mov [rsp], rax           ; 48 89 04 24   (args[0] = regs[0])
     *   mov rax, [r12 + 8]       ; 49 8b 44 24 08
     *   mov [rsp + 8], rax       ; 48 89 44 24 08 (args[1] = regs[1])
     *   mov rax, rcx             ; 48 89 c8      (rax = host_fn)
     *   mov rdi, r8              ; 4c 89 c7      (host_ctx)
     *   mov esi, 7               ; be 07 00 00 00 (ext_id = 7)
     *   mov rdx, rsp             ; 48 89 e2      (args_ptr)
     *   mov ecx, 2               ; b9 02 00 00 00 (argc = 2)
     *   lea r8, [rsp + 16]       ; 4c 8d 44 24 10 (ret_out_ptr)
     *   mov r9, r13              ; 4d 89 e9      (fuel_ptr)
     *   call rax                 ; ff d0
     *   test rax, rax            ; 48 85 c0
     *   jne +17                  ; 75 11         -> done
     *   mov rdx, [rsp + 16]      ; 48 8b 54 24 10
     *   mov [r12 + 16], rdx      ; 49 89 54 24 10 (regs[2] = *ret_out)
     *   jmp +5                   ; eb 05         -> done
     * trap_null:
     *   mov eax, 4               ; b8 04 00 00 00
     * done:
     *   add rsp, 40              ; 48 83 c4 28
     *   pop r13                  ; 41 5d
     *   pop r12                  ; 41 5c
     *   ret                      ; c3
     */
    const uint8_t host_stub[] = {
        0x41, 0x54,
        0x41, 0x55,
        0x48, 0x83, 0xec, 0x28,
        0x49, 0x89, 0xfc,
        0x49, 0x89, 0xf5,
        0x48, 0x85, 0xc9,
        0x74, 0x40,
        0x49, 0x8b, 0x04, 0x24,
        0x48, 0x89, 0x04, 0x24,
        0x49, 0x8b, 0x44, 0x24, 0x08,
        0x48, 0x89, 0x44, 0x24, 0x08,
        0x48, 0x89, 0xc8,
        0x4c, 0x89, 0xc7,
        0xbe, 0x07, 0x00, 0x00, 0x00,
        0x48, 0x89, 0xe2,
        0xb9, 0x02, 0x00, 0x00, 0x00,
        0x4c, 0x8d, 0x44, 0x24, 0x10,
        0x4d, 0x89, 0xe9,
        0xff, 0xd0,
        0x48, 0x85, 0xc0,
        0x75, 0x11,
        0x48, 0x8b, 0x54, 0x24, 0x10,
        0x49, 0x89, 0x54, 0x24, 0x10,
        0xeb, 0x05,
        0xb8, 0x04, 0x00, 0x00, 0x00,
        0x48, 0x83, 0xc4, 0x28,
        0x41, 0x5d,
        0x41, 0x5c,
        0xc3
    };
    uint32_t hpregs[2] = {0u, 1u};
    uint64_t hpvals[2] = {10ull, 7ull};
    StandaloneHostCtx hctx = {0xCAFEBABE12345678ull, 0u, 0u, 0ull, 0ull, 0};
    uint64_t hout = 0ull;
    int64_t hfuel = 0;
    int64_t hst = gbc_jit_verify_and_run_host(
        host_stub, sizeof(host_stub), 3u, 2u, 1u, hpregs, hpvals, 2u, 100,
        standalone_host_cb, &hctx, &hout, &hfuel
    );
    if (hst != 0 || hout != 37ull || hfuel != 5 || hctx.last_ext_id != 7u || hctx.last_argc != 2u) {
        fprintf(stderr, "FAIL standalone host trampoline: st=%ld out=%lu fuel=%ld ext=%u argc=%u\n",
                (long)hst, (unsigned long)hout, (long)hfuel, hctx.last_ext_id, hctx.last_argc);
        return 1;
    }
    uint64_t hout_ok = hout;
    /* Verify non-zero host status propagation */
    hctx.fail_status = 1;
    uint64_t hout_tmp = 0ull;
    int64_t hst_fail = gbc_jit_verify_and_run_host(
        host_stub, sizeof(host_stub), 3u, 2u, 1u, hpregs, hpvals, 2u, 100,
        standalone_host_cb, &hctx, &hout_tmp, &hfuel
    );
    /* Verify NULL host_fn safely returns JIT_STATUS_TRAP_HOST (4) */
    int64_t hst_null = gbc_jit_verify_and_run(
        host_stub, sizeof(host_stub), 3u, 2u, 1u, hpregs, hpvals, 2u, 100, &hout_tmp, &hfuel
    );
    if (hst_fail != 1 || hst_null != 4) {
        fprintf(stderr, "FAIL standalone host status/null check: fail=%ld null=%ld\n",
                (long)hst_fail, (long)hst_null);
        return 1;
    }

    printf("jit_bench standalone W^X + host-call trampoline smoke test: OK (100+42=%lu, 10*3+7=%lu, fuel=%ld)\n",
           (unsigned long)out_val, (unsigned long)hout_ok, (long)fuel_used);
    return 0;
}
#endif
