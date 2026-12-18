#ifndef CAUSIM_CTX_H
#define CAUSIM_CTX_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct causim_ctx {
    uint64_t rsp;
    uint64_t rbx;
    uint64_t rbp;
    uint64_t r12;
    uint64_t r13;
    uint64_t r14;
    uint64_t r15;
} causim_ctx_t;

typedef void (*causim_ctx_entry_fn)(void *arg1, void *arg2);

/* Implemented in src/kernel/ctx_x86_64.S */
extern void causim_ctx_swap(causim_ctx_t *from, const causim_ctx_t *to);
extern void causim_ctx_trampoline(void);

static inline void causim_ctx_init(causim_ctx_t *ctx, void *stack_base,
                                  size_t stack_size, causim_ctx_entry_fn entry,
                                  void *arg1, void *arg2) {
    uintptr_t top = ((uintptr_t)stack_base + stack_size) & ~(uintptr_t)0xFULL;
    uint64_t *ret_slot = (uint64_t *)(top - sizeof(uint64_t));
    uint64_t tramp_addr = 0;
    uint64_t entry_addr = 0;
    void (*tramp_fn)(void) = causim_ctx_trampoline;

    memset(ctx, 0, sizeof(*ctx));
    memcpy(&tramp_addr, &tramp_fn, sizeof(tramp_addr));
    memcpy(&entry_addr, &entry, sizeof(entry_addr));

    *ret_slot = tramp_addr;
    ctx->rsp = (uint64_t)(uintptr_t)ret_slot;
    ctx->rbp = 0;
    ctx->r12 = (uint64_t)(uintptr_t)arg1;
    ctx->r13 = (uint64_t)(uintptr_t)arg2;
    ctx->r14 = entry_addr;
}

#if defined(__SANITIZE_ADDRESS__)
#define CAUSIM_HAS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define CAUSIM_HAS_ASAN 1
#endif
#endif

#if defined(CAUSIM_HAS_ASAN)
void __sanitizer_start_switch_fiber(void **fake_stack_save,
                                    const void *bottom, size_t size);
void __sanitizer_finish_switch_fiber(void *fake_stack_save,
                                     const void **bottom_old, size_t *size_old);
#define CAUSIM_ASAN_START_SWITCH(save, bottom, size) \
    __sanitizer_start_switch_fiber((save), (bottom), (size))
#define CAUSIM_ASAN_FINISH_SWITCH(save, old_bottom, old_size) \
    __sanitizer_finish_switch_fiber((save), (old_bottom), (old_size))
#else
#define CAUSIM_ASAN_START_SWITCH(save, bottom, size)          ((void)0)
#define CAUSIM_ASAN_FINISH_SWITCH(save, old_bottom, old_size) ((void)0)
#endif

#endif /* CAUSIM_CTX_H */
