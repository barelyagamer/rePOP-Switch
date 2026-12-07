/* reSOT (Switch): the AArch64 Linux signal context, as far as the runtime's
 * MMIO decoder (platform/mmio_decode.h) and its device hooks read it. On the
 * Switch there are no signals: src/mmio_switch.S builds one of these on the
 * faulting thread's stack from the kernel's exception context, the decoder
 * performs the access in it, and the thread resumes from it.
 *
 * The layout is fixed: mmio_switch.S writes it by offset. */
#ifndef RESOT_SWITCH_UCONTEXT_H
#define RESOT_SWITCH_UCONTEXT_H

#include <stdint.h>

typedef struct {
    uint64_t fault_address;   /* 0   */
    uint64_t regs[31];        /* 8   x0..x30 */
    uint64_t sp;              /* 256 */
    uint64_t pc;              /* 264 */
    uint64_t pstate;          /* 272 */
    uint64_t esr;             /* 280 (Linux keeps it in an ESR record) */
    /* 288: one FPSIMD record, the form mmio_a64_vreg looks for:
     * magic 0x46508001, size, fpsr, fpcr, then v0..v31. A zero magic after it
     * ends the list. */
    unsigned char __reserved[1024] __attribute__((aligned(16)));
} mcontext_t;

typedef struct ucontext {
    mcontext_t uc_mcontext;
} ucontext_t;

_Static_assert(__builtin_offsetof(mcontext_t, sp) == 256, "mmio_switch.S layout");
_Static_assert(__builtin_offsetof(mcontext_t, __reserved) == 288, "mmio_switch.S layout");
_Static_assert(sizeof(ucontext_t) == 1312, "mmio_switch.S frame size");

#endif
