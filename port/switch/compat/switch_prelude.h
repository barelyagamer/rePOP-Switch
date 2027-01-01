/* reSOT (Switch): included before every C source of the runtime, the host
 * and the lifted code (CMakeLists.txt). What newlib on libnx lacks that the
 * POSIX paths of the shared sources take for granted, declared here and
 * implemented in src/newlib_switch.c. Keep it small: the lifted translation
 * units include it too. */
#ifndef RESOT_SWITCH_PRELUDE_H
#define RESOT_SWITCH_PRELUDE_H

#ifndef __SWITCH__
#error "port/switch is built with devkitPro's Switch toolchain"
#endif

#include <sys/types.h>

#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif
/* One log stream for every thread. newlib on libnx gives each thread its own
 * reent, and with it a stderr FILE of its own on the same descriptor: their
 * writes raced on the file offset, overwrote each other and left stale
 * sectors in the log. resot_log (main_switch.c) is one FILE, whose lock
 * serialises every fprintf. Until main opens it, it is the C library's. */
extern FILE *resot_log;
#undef stderr
#define stderr (resot_log ? resot_log : _REENT->_stderr)
ssize_t pread(int fd, void *buf, size_t count, off_t offset);
ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset);
#ifdef __cplusplus
}
#endif

/* reWW (CMake RESOT_PIN_REGS): the guest's general registers are global register
 * variables, one host register each, in every C file of the runtime, the host and
 * the lifted code that touches them (RESOT_PIN_TU, compiled with -ffixed-x19..x26).
 * A thread's own registers are its guest registers: no thread-locals, no copies
 * around calls. Not addressable: code that took &g_esp reads the thread context
 * instead (main_switch.c) or does without (the watchdog). */
#if defined(RESOT_PIN_TU) && RESOT_PIN_TU && !defined(__cplusplus)
#include <stdint.h>
register uint32_t g_eax __asm__("x19");
register uint32_t g_ecx __asm__("x20");
register uint32_t g_edx __asm__("x21");
register uint32_t g_ebx __asm__("x22");
register uint32_t g_esi __asm__("x23");
register uint32_t g_edi __asm__("x24");
register uint32_t g_esp __asm__("x25");
/* reWW (pgopin26): the guest memory's base address in x26 for good. Every lifted
 * function fetched it through the GOT on entry (two dependent loads) and kept it in a
 * saved register of its own: 6.5% of the game code's samples in the deck fight (console
 * run 18), plus the save and restore. Set by resot_guest_thread wrappers (each thread
 * that runs guest code) and by game_main once the memory exists; gen-headers' XBOX_PTR
 * reads it (g_xbox_mem_base_ro is a macro for it there).
 * Only the lifted code and the RESOT_PIN_TU files reserve x19..x26. The rest of the
 * runtime (LTO) uses them as ordinary callee-saved registers: it never runs guest code
 * except through the thread entries below, which save and restore all of them. */
register uintptr_t g_pin_membase __asm__("x26");
#define RESOT_GUEST_THREAD(name, body) \
    __asm__(".pushsection .text." #name ",\"ax\",%progbits\n" \
            ".align 4\n.hidden " #name "\n.global " #name "\n.type " #name ", %function\n" #name ":\n" \
            "stp x29, x30, [sp, #-96]!\nmov x29, sp\n" \
            "stp x19, x20, [sp, #16]\nstp x21, x22, [sp, #32]\nstp x23, x24, [sp, #48]\nstp x25, x26, [sp, #64]\n" \
            "adrp x26, g_xbox_mem_base_ro\nldr x26, [x26, #:lo12:g_xbox_mem_base_ro]\n" \
            "bl " #body "\n" \
            "ldp x19, x20, [sp, #16]\nldp x21, x22, [sp, #32]\nldp x23, x24, [sp, #48]\nldp x25, x26, [sp, #64]\n" \
            "ldp x29, x30, [sp], #96\nret\n.size " #name ", .-" #name "\n.popsection\n")
#define RESOT_REGS_PINNED 1
#define RESOT_PIN_ESP_X 25   /* thread-context index of the guest esp */
#endif

#endif
