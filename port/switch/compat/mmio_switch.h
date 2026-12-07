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

static inline uint32_t MMIO_R32(uint32_t a)
{ return RESOT_IS_MMIO(a) ? resot_mmio_read(a, 4) : MEM32(a); }
static inline uint16_t MMIO_R16(uint32_t a)
{ return RESOT_IS_MMIO(a) ? (uint16_t)resot_mmio_read(a, 2) : MEM16(a); }
static inline uint8_t MMIO_R8(uint32_t a)
{ return RESOT_IS_MMIO(a) ? (uint8_t)resot_mmio_read(a, 1) : MEM8(a); }

static inline void MMIO_W32(uint32_t a, uint32_t v)
{ if (RESOT_IS_MMIO(a)) resot_mmio_write(a, v, 4); else MEM32(a) = v; }
static inline void MMIO_W16(uint32_t a, uint32_t v)
{ if (RESOT_IS_MMIO(a)) resot_mmio_write(a, v & 0xFFFFu, 2); else MEM16(a) = (uint16_t)v; }
static inline void MMIO_W8(uint32_t a, uint32_t v)
{ if (RESOT_IS_MMIO(a)) resot_mmio_write(a, v & 0xFFu, 1); else MEM8(a) = (uint8_t)v; }

#endif
