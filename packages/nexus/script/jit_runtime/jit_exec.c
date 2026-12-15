/*
 * jit_exec.c — Minimal W^X Native x86_64 JIT Executor for `nexus_script::gbc_jit`.
 *
 * Security invariant (strict W^X, zero RWX pages ever):
 *   1. mmap(NULL, map_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0)
 *   2. memcpy(mem, code, code_len)
 *   3. mprotect(mem, map_size, PROT_READ | PROT_EXEC)
 *   4. Call SysV AMD64 entrypoint:
 *        int64_t jit_fn(uint64_t *regs [rdi], int64_t *fuel_ptr [rsi], uint64_t *slots [rdx],
 *                       gbc_jit_host_call_fn_t host_fn [rcx], void *host_ctx [r8])
 *   5. munmap(mem, map_size)
 */

#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GBC_JIT_MAX_CODE_BYTES (16u * 1024u * 1024u)

typedef int64_t (*gbc_jit_host_call_fn_t)(
    void *host_ctx,
    uint32_t ext_id,
    const uint64_t *args,
    uint32_t argc,
    uint64_t *ret_out,
    int64_t *fuel_ptr
);

typedef int64_t (*gbc_jit_entry_t)(
    uint64_t *regs,
    int64_t *fuel_ptr,
    uint64_t *slots,
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx
);

typedef struct GbcJitHandle {
    void *mem;
    size_t map_size;
    size_t code_len;
} GbcJitHandle;

static size_t gbc_jit_page_align(size_t n) {
    long pg = sysconf(_SC_PAGESIZE);
    size_t page_size = (pg > 0) ? (size_t)pg : 4096u;
    return (n + page_size - 1u) & ~(page_size - 1u);
}

GbcJitHandle *gbc_jit_alloc_wx(const uint8_t *code, size_t code_len) {
    if (code == NULL || code_len == 0u || code_len > GBC_JIT_MAX_CODE_BYTES) {
        return NULL;
    }
    size_t map_size = gbc_jit_page_align(code_len);
    void *mem = mmap(NULL, map_size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        return NULL;
    }
    memcpy(mem, code, code_len);
    if (mprotect(mem, map_size, PROT_READ | PROT_EXEC) != 0) {
        munmap(mem, map_size);
        return NULL;
    }
    __builtin___clear_cache((char *)mem, (char *)mem + code_len);

    GbcJitHandle *h = (GbcJitHandle *)malloc(sizeof(GbcJitHandle));
    if (h == NULL) {
        munmap(mem, map_size);
        return NULL;
    }
    h->mem = mem;
    h->map_size = map_size;
    h->code_len = code_len;
    return h;
}

int64_t gbc_jit_call_host(
    const GbcJitHandle *h,
    uint64_t *regs,
    int64_t *fuel_ptr,
    uint64_t *slots,
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx
) {
    if (h == NULL || h->mem == NULL || regs == NULL || fuel_ptr == NULL) {
        return -1;
    }
    uint64_t dummy_slots[4] = {0, 0, 0, 0};
    uint64_t *use_slots = (slots != NULL) ? slots : dummy_slots;
    union {
        void *ptr;
        gbc_jit_entry_t fn;
    } u;
    u.ptr = h->mem;
    return u.fn(regs, fuel_ptr, use_slots, host_fn, host_ctx);
}

int64_t gbc_jit_call(const GbcJitHandle *h, uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots) {
    return gbc_jit_call_host(h, regs, fuel_ptr, slots, NULL, NULL);
}

void gbc_jit_free(GbcJitHandle *h) {
    if (h == NULL) {
        return;
    }
    if (h->mem != NULL && h->map_size > 0u) {
        munmap(h->mem, h->map_size);
    }
    free(h);
}

int64_t gbc_jit_exec_once_host(
    const uint8_t *code,
    size_t code_len,
    uint64_t *regs,
    int64_t *fuel_ptr,
    uint64_t *slots,
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx
) {
    GbcJitHandle *h = gbc_jit_alloc_wx(code, code_len);
    if (h == NULL) {
        return -1;
    }
    int64_t status = gbc_jit_call_host(h, regs, fuel_ptr, slots, host_fn, host_ctx);
    gbc_jit_free(h);
    return status;
}

int64_t gbc_jit_exec_once(const uint8_t *code, size_t code_len,
                          uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots) {
    return gbc_jit_exec_once_host(code, code_len, regs, fuel_ptr, slots, NULL, NULL);
}

/*
 * Persistent W^X cache ABI used by `nexus-desktop-gl` (`native_gl_api.glorious`):
 * allocates and mprotect(PROT_READ | PROT_EXEC)'s each compiled function ONCE,
 * allowing zero-mmap reuse across frames until `nexus_jit_free_exec` on reload/destroy.
 */
void *nexus_jit_alloc_exec(const uint8_t *code, size_t len) {
    return (void *)gbc_jit_alloc_wx(code, len);
}

int64_t nexus_jit_call_handle(void *handle, uint64_t *regs, int64_t *fuel_ptr, uint64_t *slots) {
    return gbc_jit_call_host((const GbcJitHandle *)handle, regs, fuel_ptr, slots, NULL, NULL);
}

int64_t nexus_jit_call_handle_host(
    void *handle,
    uint64_t *regs,
    int64_t *fuel_ptr,
    uint64_t *slots,
    gbc_jit_host_call_fn_t host_fn,
    void *host_ctx
) {
    return gbc_jit_call_host(
        (const GbcJitHandle *)handle, regs, fuel_ptr, slots, host_fn, host_ctx
    );
}

static gbc_jit_host_call_fn_t g_default_host_fn = NULL;

void nexus_jit_register_host_trampoline(gbc_jit_host_call_fn_t fn) {
    g_default_host_fn = fn;
}

int64_t nexus_jit_call_handle_default_host(
    void *handle,
    uint64_t *regs,
    int64_t *fuel_ptr,
    uint64_t *slots,
    void *host_ctx
) {
    return gbc_jit_call_host(
        (const GbcJitHandle *)handle, regs, fuel_ptr, slots, g_default_host_fn, host_ctx
    );
}

void nexus_jit_free_exec(void *handle, size_t len) {
    (void)len;
    gbc_jit_free((GbcJitHandle *)handle);
}
