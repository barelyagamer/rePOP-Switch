/* reSOT (Switch): the accessors of the rewritten lifted DirectSound sources
 * (port/switch/tools/mmio_rewrite.py). An access inside the MCPX device range
 * (0xFE800000-0xFEFFFFFF: APU, AC'97, USB, NIC) goes to src/mmio_direct.c,
 * which hands the APU and AC'97 registers to the runtime's models; anything
 * else is the same memory access as MEMn(). No page is unmapped and nothing
 * faults: the other hosts' traps cannot be delivered under Ryujinx, and each
 * one is a kernel exception round trip on the console. */
#ifndef RESOT_SWITCH_MMIO_H
#define RESOT_SWITCH_MMIO_H

#include <stdint.h>

uint32_t resot_mmio_read(uint32_t va, int size);
void resot_mmio_write(uint32_t va, uint32_t value, int size);

/* NV2A 0xFD000000-0xFDFFFFFF (the rewritten Direct3D code) and the MCPX
 * devices 0xFE800000-0xFEFFFFFF (DirectSound); one compare covers both. */
#define RESOT_IS_MMIO(a) ((uint32_t)((uint32_t)(a) - 0xFD000000u) < 0x02000000u)
/* reWW (perf, console run 4 profile): GCC left MMIO_R32/W32 out of line in the
 * long lifted functions (2.8% + 1.5% of the title thread as calls): every
 * memory access of the rewritten Direct3D code paid a call. Always inline, and
 * the device path is the unlikely branch. */

/* reWW (console run 8 profile): every other access of the rewritten files paid
 * two range tests: the device check here, then the tiled-aperture fold inside
 * MEMn (XBOX_PTR). Both ranges lie at 0xF0000000 and above (aperture
 * 0xF0000000-0xF3FFFFFF, devices 0xFD000000-0xFEFFFFFF), where nothing else
 * the title touches lives: one unlikely test, a plain access below it, and the
 * exact old path (device, else folded memory) above it. */
#define RESOT_HIGH(a) ((uint32_t)(a) >= 0xF0000000u)
#define RESOT_LOW_P(a) ((uintptr_t)(uint32_t)(a) + g_xbox_mem_base_ro)
__attribute__((noinline, cold)) static uint32_t resot_high_read(uint32_t a, int size)
{
    if (RESOT_IS_MMIO(a)) return resot_mmio_read(a, size);
    return size == 4 ? MEM32(a) : size == 2 ? MEM16(a) : MEM8(a);
}
__attribute__((noinline, cold)) static void resot_high_write(uint32_t a, uint32_t v, int size)
{
    if (RESOT_IS_MMIO(a)) { resot_mmio_write(a, v, size); return; }
    if (size == 4) MEM32(a) = v; else if (size == 2) MEM16(a) = (uint16_t)v; else MEM8(a) = (uint8_t)v;
}
static inline __attribute__((always_inline)) uint32_t MMIO_R32(uint32_t a)
{ return __builtin_expect(RESOT_HIGH(a), 0) ? resot_high_read(a, 4) : *(uint32_t *)RESOT_LOW_P(a); }
static inline __attribute__((always_inline)) uint16_t MMIO_R16(uint32_t a)
{ return __builtin_expect(RESOT_HIGH(a), 0) ? (uint16_t)resot_high_read(a, 2) : *(uint16_t *)RESOT_LOW_P(a); }
static inline __attribute__((always_inline)) uint8_t MMIO_R8(uint32_t a)
{ return __builtin_expect(RESOT_HIGH(a), 0) ? (uint8_t)resot_high_read(a, 1) : *(uint8_t *)RESOT_LOW_P(a); }
static inline __attribute__((always_inline)) void MMIO_W32(uint32_t a, uint32_t v)
{ if (__builtin_expect(RESOT_HIGH(a), 0)) resot_high_write(a, v, 4); else *(uint32_t *)RESOT_LOW_P(a) = v; }
static inline __attribute__((always_inline)) void MMIO_W16(uint32_t a, uint32_t v)
{ if (__builtin_expect(RESOT_HIGH(a), 0)) resot_high_write(a, v & 0xFFFFu, 2); else *(uint16_t *)RESOT_LOW_P(a) = (uint16_t)v; }
static inline __attribute__((always_inline)) void MMIO_W8(uint32_t a, uint32_t v)
{ if (__builtin_expect(RESOT_HIGH(a), 0)) resot_high_write(a, v & 0xFFu, 1); else *(uint8_t *)RESOT_LOW_P(a) = (uint8_t)v; }

/* reWW (console run 8 profile): guest stack accesses of the rewritten files
 * (tools/mmio_rewrite.py: esp, esp +/- k) and their pushes and pops: the stack is
 * ordinary guest RAM, never a device register or the tiled aperture, so no
 * device check and no aperture fold. */
#define RESOT_STK_P(a) ((uintptr_t)(uint32_t)(a) + g_xbox_mem_base_ro)
#define MEM8_S(a)  (*(uint8_t  *)RESOT_STK_P(a))
#define MEM16_S(a) (*(uint16_t *)RESOT_STK_P(a))
#define MEM32_S(a) (*(uint32_t *)RESOT_STK_P(a))
#undef PUSH32
#define PUSH32(sp, val) do { uint32_t _pv = (uint32_t)(val); (sp) -= 4; MEM32_S(sp) = _pv; } while (0)
#undef POP32
#define POP32(sp, dst) do { (dst) = MEM32_S(sp); (sp) += 4; } while (0)

#endif
