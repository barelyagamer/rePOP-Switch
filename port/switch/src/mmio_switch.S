/* reSOT (Switch): the process's user exception entry, in place of libnx's
 * weak __libnx_exception_entry.
 *
 * The kernel enters here, on the faulting thread, with w0 the exception
 * description and x1 its saved context:
 *     0x00 x0..x8   0x48 lr   0x50 sp   0x58 pc   0x60 pstate (32 bits)
 *     0x64 afsr0    0x68 afsr1  0x6C esr (32 bits)  0x70 far
 * x9..x29 and the SIMD registers still hold the thread's values. libnx's
 * entry moves the thread to one exception stack shared by all threads and
 * never returns to the fault. This one builds a ucontext_t (compat/ucontext.h)
 * below the thread's own stack, lets resot_nx_exception (main_switch.c) handle
 * it there -- the APU, OHCI and AC'97 register models, through the decoder of
 * platform/mmio_decode.h, which steps pc past the access -- and resumes the
 * thread from that context with svcReturnFromException(0). Threads that
 * fault at the same time each use their own stack, so no lock is needed.
 * A fault nobody handles returns 0xF801: the kernel ends the process (and
 * Atmosphere writes its crash report) after resot_nx_exception logged it. */

    .section .text.__libnx_exception_entry, "ax", %progbits
    .global __libnx_exception_entry
    .type __libnx_exception_entry, %function
    .balign 16
__libnx_exception_entry:
    cbz     x1, 2f
    /* Below the faulting thread's own stack pointer, from the kernel's
     * context. Not the lower of sp and x1: the context sits on a page of its
     * own (the process's user exception area), below the thread stacks, and
     * the page beneath it is unmapped -- the first hardware run faulted here,
     * before anything was logged. */
    ldr     x2, [x1, #0x50]
    sub     x2, x2, #512
    and     x2, x2, #0xFFFFFFFFFFFFFFF0
    sub     x2, x2, #1312
    mov     sp, x2

    /* x9..x29 as the thread left them */
    stp     x9,  x10, [sp, #80]
    stp     x11, x12, [sp, #96]
    stp     x13, x14, [sp, #112]
    stp     x15, x16, [sp, #128]
    stp     x17, x18, [sp, #144]
    stp     x19, x20, [sp, #160]
    stp     x21, x22, [sp, #176]
    stp     x23, x24, [sp, #192]
    stp     x25, x26, [sp, #208]
    stp     x27, x28, [sp, #224]
    str     x29,      [sp, #240]

    /* x0..x8, lr, sp, pc, pstate, esr and the fault address from the kernel */
    ldp     x2, x3, [x1, #0x00]
    stp     x2, x3, [sp, #8]
    ldp     x2, x3, [x1, #0x10]
    stp     x2, x3, [sp, #24]
    ldp     x2, x3, [x1, #0x20]
    stp     x2, x3, [sp, #40]
    ldp     x2, x3, [x1, #0x30]
    stp     x2, x3, [sp, #56]
    ldr     x2, [x1, #0x40]
    str     x2, [sp, #72]
    ldr     x2, [x1, #0x48]
    str     x2, [sp, #248]
    ldr     x2, [x1, #0x50]
    str     x2, [sp, #256]
    ldr     x2, [x1, #0x58]
    str     x2, [sp, #264]
    ldr     w2, [x1, #0x60]
    str     x2, [sp, #272]
    ldr     w2, [x1, #0x6C]
    str     x2, [sp, #280]
    ldr     x2, [x1, #0x70]
    str     x2, [sp, #0]

    /* one FPSIMD record: magic, size, fpsr, fpcr, v0..v31; then the end */
    movz    w2, #0x8001
    movk    w2, #0x4650, lsl #16
    mov     w3, #528
    add     x4, sp, #288
    stp     w2, w3, [x4]
    mrs     x2, fpsr
    mrs     x3, fpcr
    stp     w2, w3, [x4, #8]
    stp     q0,  q1,  [sp, #304]
    stp     q2,  q3,  [sp, #336]
    stp     q4,  q5,  [sp, #368]
    stp     q6,  q7,  [sp, #400]
    stp     q8,  q9,  [sp, #432]
    stp     q10, q11, [sp, #464]
    stp     q12, q13, [sp, #496]
    stp     q14, q15, [sp, #528]
    stp     q16, q17, [sp, #560]
    stp     q18, q19, [sp, #592]
    stp     q20, q21, [sp, #624]
    stp     q22, q23, [sp, #656]
    stp     q24, q25, [sp, #688]
    stp     q26, q27, [sp, #720]
    stp     q28, q29, [sp, #752]
    stp     q30, q31, [sp, #784]
    str     xzr, [sp, #816]

    mov     x19, x1                 /* the kernel's context, across the call */
    mov     x1, sp
    bl      resot_nx_exception      /* w0 = description, x1 = ucontext_t */
    cbz     w0, 2f

    /* the handled context back to the kernel, which restores x0..x8, lr, sp,
     * pc and pstate from it */
    ldp     x2, x3, [sp, #8]
    stp     x2, x3, [x19, #0x00]
    ldp     x2, x3, [sp, #24]
    stp     x2, x3, [x19, #0x10]
    ldp     x2, x3, [sp, #40]
    stp     x2, x3, [x19, #0x20]
    ldp     x2, x3, [sp, #56]
    stp     x2, x3, [x19, #0x30]
    ldr     x2, [sp, #72]
    str     x2, [x19, #0x40]
    ldr     x2, [sp, #248]
    str     x2, [x19, #0x48]
    ldr     x2, [sp, #256]
    str     x2, [x19, #0x50]
    ldr     x2, [sp, #264]
    str     x2, [x19, #0x58]

    /* SIMD state and x9..x29 directly */
    add     x4, sp, #288
    ldp     w2, w3, [x4, #8]
    msr     fpsr, x2
    msr     fpcr, x3
    ldp     q0,  q1,  [sp, #304]
    ldp     q2,  q3,  [sp, #336]
    ldp     q4,  q5,  [sp, #368]
    ldp     q6,  q7,  [sp, #400]
    ldp     q8,  q9,  [sp, #432]
    ldp     q10, q11, [sp, #464]
    ldp     q12, q13, [sp, #496]
    ldp     q14, q15, [sp, #528]
    ldp     q16, q17, [sp, #560]
    ldp     q18, q19, [sp, #592]
    ldp     q20, q21, [sp, #624]
    ldp     q22, q23, [sp, #656]
    ldp     q24, q25, [sp, #688]
    ldp     q26, q27, [sp, #720]
    ldp     q28, q29, [sp, #752]
    ldp     q30, q31, [sp, #784]
    ldp     x9,  x10, [sp, #80]
    ldp     x11, x12, [sp, #96]
    ldp     x13, x14, [sp, #112]
    ldp     x15, x16, [sp, #128]
    ldp     x17, x18, [sp, #144]
    ldp     x21, x22, [sp, #176]
    ldp     x23, x24, [sp, #192]
    ldp     x25, x26, [sp, #208]
    ldp     x27, x28, [sp, #224]
    ldr     x29,      [sp, #240]
    ldp     x19, x20, [sp, #160]
    mov     w0, wzr
    svc     0x28                    /* svcReturnFromException(0) */
1:  b       1b

2:  mov     w0, #0xF801
    svc     0x28
3:  b       3b
    .size __libnx_exception_entry, . - __libnx_exception_entry

    .section .note.GNU-stack, "", %progbits
