/*
 * Minimal x86_64 System V AMD64 ABI stackful fiber context switch.
 *
 * struct causim_ctx layout:
 *   0x00: rsp
 *   0x08: rbx
 *   0x10: rbp
 *   0x18: r12
 *   0x20: r13
 *   0x28: r14
 *   0x30: r15
 */

.text

.globl causim_ctx_swap
.type causim_ctx_swap, @function
causim_ctx_swap:
    /* Save callee-saved registers into *from (%rdi) */
    movq %rsp, 0x00(%rdi)
    movq %rbx, 0x08(%rdi)
    movq %rbp, 0x10(%rdi)
    movq %r12, 0x18(%rdi)
    movq %r13, 0x20(%rdi)
    movq %r14, 0x28(%rdi)
    movq %r15, 0x30(%rdi)

    /* Restore callee-saved registers from *to (%rsi) */
    movq 0x00(%rsi), %rsp
    movq 0x08(%rsi), %rbx
    movq 0x10(%rsi), %rbp
    movq 0x18(%rsi), %r12
    movq 0x20(%rsi), %r13
    movq 0x28(%rsi), %r14
    movq 0x30(%rsi), %r15

    ret
.size causim_ctx_swap, .-causim_ctx_swap

.globl causim_ctx_trampoline
.type causim_ctx_trampoline, @function
causim_ctx_trampoline:
    /* On entry after ret from causim_ctx_swap, %rsp is 16-byte aligned.
     * Calling *%r14 pushes an 8-byte return address, so C entry sees %rsp % 16 == 8. */
    movq %r12, %rdi
    movq %r13, %rsi
    call *%r14
    /* Fiber entry must never return; trap if it does. */
    ud2
.size causim_ctx_trampoline, .-causim_ctx_trampoline

.section .note.GNU-stack,"",@progbits
