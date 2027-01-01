/* rePOP: the direct renderer's title side (graphics calls without the pushbuffer), for Sands of Time.
 *
 * It began in FulGerNet's reSOT (GPL-3.0) as part of this game's target_hooks.c and went through reWW and reT2T, which made it
 * faster; this is reT2T's version, its addresses translated back (devdata/tools/sot/d3dmap.py, t2s.py: the Direct3D library is
 * the same machine code in both games). sub_0036DE50, sub_0036DEE0 and sub_0036CF40's address are this game's own.
 * RESOT_DIRECT_DRAW=0 turns the path off. */
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#endif
#include "target.h"
#if defined(_MSC_VER)
#define RESOT_TLS __declspec(thread)
#else
#define RESOT_TLS __thread
#endif
#ifndef RESOT_REGS_PINNED
extern RESOT_TLS uint32_t g_eax, g_ecx, g_edx, g_esp, g_esi;
#endif
extern RESOT_TLS uint32_t g_ebp;
extern ptrdiff_t g_xbox_mem_offset;
#ifdef RESOT_REGS_PINNED   /* reWW: the same value, kept in x26 (switch_prelude.h) */
#define g_xbox_mem_offset ((ptrdiff_t)g_pin_membase)
#endif
#define GMEM32(va) (*(volatile uint32_t *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(va)))
#define GMEMF(va)  (*(volatile float *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(va)))
#define D3D_DEVICE_GLOBAL  0x0037B648u   /* = RESOT_D3D_DEVICE_GLOBAL */

/* -- Graphics calls without the pushbuffer (docs/DIRECT-RENDERER.md) --
 *
 * The demo's direct path (source/xbox-demo/target_hooks.c), carried over routine by
 * routine. Each retail routine was aligned with the demo's instruction by instruction
 * (research/xbox-retail/direct-align.json: same instruction shapes in all 76, operands
 * differing only by address); every address, device offset, global and table below is
 * the aligned operand of this XBE. Retail differences: device +4 in 0x770..0x96C, +0x10
 * from 0x970; globals 0x002A8000.. at 0x0037B1B0.. Exceptions checked by hand: 0x0036DFF0
 * (the demo's 0x0029C2B0), Clear's jump tables at 0x0036BBB0, 0x0036BBBC and 0x0036BBD8
 * (entries map onto the aligned code), DrawVertices (absent here). RESOT_DIRECT_DRAW=1.
 *
 * sub_00375B50 is D3D's DrawIndexedVertices(prim, count, indices), ret 0xC. It
 * flushes state with the device's base vertex index (0x00375B5E..0x00375B68), sets
 * device +8 bit 0x800, copies the list into the ring as ARRAY_ELEMENT packets, then
 * clears bits 0x1800 and, if 0x1000 was set, issues a fence (0x00375D7F..0x00375D9C).
 * What replaces the copy keeps all of that. Not taken: while recording (device +8
 * bit 2), where the words must land in the recorded buffer. */
#include "../../port/third_party/xboxrecomp/src/kernel/nv2a_direct.h"
extern void sub_00375B50_gen(void);
extern void sub_00375110(void);
extern void sub_00370400(void);
extern void sub_00370080(void);
static void census(int kind, uint32_t units);
void sub_00375B50(void)
{
    uint32_t prim = GMEM32(g_esp + 4), count = GMEM32(g_esp + 8), indices = GMEM32(g_esp + 12);
    uint32_t dev = GMEM32(D3D_DEVICE_GLOBAL), token, flags, put;

    census(0, count);
    if (!nv2a_direct_mode_fast() || (GMEM32(dev + 8) & 4) ||
        !(token = nv2a_direct_prepare(prim, count, indices))) {
        sub_00375B50_gen();
        return;
    }
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = GMEM32(dev + 0x1C);
    g_esp -= 4; GMEM32(g_esp) = 0x00375B6Du;
    sub_00375110();
    GMEM32(dev + 8) |= 0x800u;
    g_esp -= 4; GMEM32(g_esp) = 2;
    g_esp -= 4; GMEM32(g_esp) = 0x00375B83u;
    sub_00370400();
    put = g_eax;
    GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_RUN;
    GMEM32(put + 4) = token;
    GMEM32(dev) = put + 8;
    flags = GMEM32(dev + 8);
    GMEM32(dev + 8) = flags & 0xFFFFE7FFu;
    if (flags & 0x1000u) {
        g_esp -= 4; GMEM32(g_esp) = 1;
        g_esp -= 4; GMEM32(g_esp) = 0x00375DA1u;
        sub_00370080();
    }
    g_esp += 16;                         /* ret 0xC */
}

/* RESOT_DRAW_CENSUS=1: who calls D3D's draw entries, every 5 s: sub_00375B50
 * DrawIndexedVertices(prim, count, indices), sub_003759E0 DrawVerticesUP(prim, count,
 * data, stride). This XBE has no DrawVertices: kind 1 stays empty. Diagnostic only. */
#define CENSUS_CALLERS 64
static struct { uint32_t ret; uint64_t calls, units, recording; } s_census[3][CENSUS_CALLERS];
static void census(int kind, uint32_t units)
{
    static int on = -1;
    static uint64_t last;
    uint32_t ret;
    if (on < 0) on = getenv("RESOT_DRAW_CENSUS") != NULL;
    if (!on) return;
    ret = GMEM32(g_esp);
    for (int i = 0; i < CENSUS_CALLERS; i++) {
        if (s_census[kind][i].ret == ret || !s_census[kind][i].ret) {
            s_census[kind][i].ret = ret;
            s_census[kind][i].calls++; s_census[kind][i].units += units;
            if (GMEM32(GMEM32(D3D_DEVICE_GLOBAL) + 8) & 4) s_census[kind][i].recording++;
            break;
        }
    }
    {
        uint64_t now = GetTickCount64();
        if (now - last < 5000) return;
        last = now;
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < CENSUS_CALLERS && s_census[k][i].ret; i++)
                if (s_census[k][i].calls > 16)
                    fprintf(stderr, "[CENSUS] %s ret %08X: %llu calls, %llu units, %llu recording\n",
                        k == 0 ? "indexed" : k == 1 ? "arrays" : "up", s_census[k][i].ret,
                        (unsigned long long)s_census[k][i].calls, (unsigned long long)s_census[k][i].units,
                        (unsigned long long)s_census[k][i].recording);
    }
}

/* sub_003759E0 is DrawVerticesUP(prim, count, data, stride), ret 0x10. 0x003752B0
 * computes the walk: words per vertex at device +0xBC8, skip to the first at +0xBCC,
 * skip added to the stride at +0xBD0, count of (words, skip) pairs at +0xC54, pairs
 * from +0xBD4, whose last skip takes the stride sum (0x00375A51). Words are copied
 * here as the original copied them into INLINE_ARRAY packets (0x00375AE6..0x00375AF4);
 * flags and fence as 0x00375A22 and 0x00375B22..0x00375B3A. A refusal after the flush
 * runs the flush again in the original: it recomputes the same values. */
extern void sub_003759E0_gen(void);
extern void sub_003752B0(void);
void sub_003759E0(void)
{
    uint32_t prim = GMEM32(g_esp + 4), count = GMEM32(g_esp + 8), data = GMEM32(g_esp + 12);
    uint32_t stride = GMEM32(g_esp + 16), dev = GMEM32(D3D_DEVICE_GLOBAL);
    uint32_t pairs, skip, token, flags, put, from, *to;

    census(2, count);
    if (!nv2a_direct_mode_fast() || (GMEM32(dev + 8) & 4)) {
        sub_003759E0_gen();
        return;
    }
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0x003759F9u;
    sub_003752B0();
    if (!(to = nv2a_direct_up_begin(prim, count * GMEM32(dev + 0xBC8), &token))) {
        sub_003759E0_gen();
        return;
    }
    pairs = GMEM32(dev + 0xC54);
    from = GMEM32(dev + 0xBCC) + data;
    skip = GMEM32(dev + 0xBD0) + stride;
    GMEM32(dev + 0xBD4 + pairs * 8 - 4) = skip;
    {   /* reT2T: ~23000 words a frame, one by one until now. The pairs are read once (they cannot change under us), vertices that
         * use every word of theirs go over in one piece, the others 16 bytes at a time. */
        const uint8_t *src = (const uint8_t *)(uintptr_t)g_xbox_mem_offset + from;
        uint32_t w0 = GMEM32(dev + 0xBD4), s0 = GMEM32(dev + 0xBD8);
        if (pairs == 1 && !s0) memcpy(to, src, (size_t)count * w0 * 4);
        else if (pairs <= 16) {
            uint32_t pw[16], ps[16];
            for (uint32_t p = 0; p < pairs; p++) { pw[p] = GMEM32(dev + 0xBD4 + p * 8); ps[p] = GMEM32(dev + 0xBD8 + p * 8); }
            for (uint32_t v = 0; v < count; v++)
                for (uint32_t p = 0; p < pairs; p++) {
                    uint32_t n = pw[p], w = 0;
                    for (; w + 4 <= n; w += 4) memcpy(to + w, src + w * 4, 16);
                    for (; w < n; w++) memcpy(to + w, src + w * 4, 4);
                    to += n; src += (int32_t)(n * 4 + ps[p]);
                }
        } else
        for (uint32_t v = 0; v < count; v++) {
            for (uint32_t p = 0; p < pairs; p++) {
                uint32_t words = GMEM32(dev + 0xBD4 + p * 8);
                for (uint32_t w = 0; w < words; w++, from += 4) *to++ = GMEM32(from);
                from += GMEM32(dev + 0xBD8 + p * 8);
            }
        }
    }
    GMEM32(dev + 8) |= 0x800u;
    g_esp -= 4; GMEM32(g_esp) = 2;
    g_esp -= 4; GMEM32(g_esp) = 0x00375A94u;
    sub_00370400();
    put = g_eax;
    GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_UP;
    GMEM32(put + 4) = token;
    GMEM32(dev) = put + 8;
    flags = GMEM32(dev + 8);
    GMEM32(dev + 8) = flags & 0xFFFFE7FFu;
    if (flags & 0x1000u) {
        g_esp -= 4; GMEM32(g_esp) = 1;
        g_esp -= 4; GMEM32(g_esp) = 0x00375B3Fu;
        sub_00370080();
    }
    g_esp += 20;                         /* ret 0x10 */
}

/* sub_00376AD0 is RunPushBuffer(buffer, fixup), ret 8. Where it thinks the buffer idle
 * (0x00376B61, from the GPU time) it writes a JUMP into the ring and patches the
 * buffer's closing JUMP to return after it (0x00376A30). Fences are published ahead
 * of the walk here (resot_ordered_fences), so a second run can repatch the same
 * buffer before the executor has read the first: the first run then returned past
 * its PUT into the ring's previous lap, consumed tokens and all, and floats were read
 * as commands (demo logs: JUMP at 0x8002B5B8, closing JUMP to 0x8002B7A0, PUT
 * 0x8002B698, then a black scene). Tokens make that likely by leaving the title far
 * less to write between runs. So with them on, what was written is consumed first.
 * Here KickOff (0x0036FF60) is asynchronous by default (RESOT_KICK_AHEAD=1):
 * xbox_Nv2aCaughtUp also waits for every issued kick to be scanned and for the
 * fences recorded with it to be published.
 *
 * That wait held the title for a quarter to a third of its samples (RESOT_PROFILE_MS,
 * 2026-11-02): it drained the executor at every call. So the buffer is no longer run
 * where it lies. Its fix-ups are applied as 0x00376A30 applies them, then its words
 * are copied behind one token, as D3D itself copies buffers flagged so (0x00376D40):
 * nothing in the ring points into the buffer, and it may be patched again at once.
 * The bookkeeping is the idle branch's: run stamp +0x14 from device +0x54
 * (0x00376BA8), device +0x3C and the fence past 0x0037DDE0 (0x00376CA9..0x00376CCE),
 * time stamps +8 (0x00376D22..0x00376D36). A buffer whose words are not plain method
 * packets (a JUMP, CALL or RETURN in it), or too long for a slot, takes the old way. */
extern void sub_00376AD0_gen(void);
extern int xbox_Nv2aCaughtUp(void);
static uint32_t ring_room(uint32_t dev, uint32_t ret);
static int pushbuffer_is_methods(uint32_t from, uint32_t n)
{
    for (uint32_t at = 0; at < n; ) {
        uint32_t w = GMEM32(from + at * 4), count = (w >> 18) & 0x7FFu;
        if ((w & 0x00030003u) || ((w & 0xE0000000u) && (w & 0xE0000000u) != 0x40000000u) || at + 1 + count > n)
            return 0;
        at += 1 + count;
    }
    return 1;
}
void sub_00376AD0(void)
{
    uint32_t dev = GMEM32(D3D_DEVICE_GLOBAL), buffer = GMEM32(g_esp + 4), fixup = GMEM32(g_esp + 8);
    uint32_t data, bytes, n, token = 0, put, *to = NULL;
    static unsigned copied, refused;
    static int in_place;                 /* a run in place may still be read from the buffer */

    if (!nv2a_direct_mode_fast() || (GMEM32(dev + 8) & 4)) {
        sub_00376AD0_gen();
        return;
    }
    /* A buffer flagged in its first word D3D copies into the ring whole (0x00376D40):
     * ([buffer+0xC]-4)/4 words from [buffer+4], room reserved with 0x00370400, after the
     * state flush at 0x00376AE2; no fix-up, stamp or fence. Retail Vulkan, heavy scene
     * (2026-11-02, [DRAWS]): about two thirds of all draws, as index packets. One token
     * instead, for a record the title compares word for word (nv2a_direct_pushbuffer):
     * its draws become direct draws with resident geometry. The lookup reads the buffer
     * only, so a refusal still takes the original from its start. */
    if ((int32_t)GMEM32(buffer) < 0) {
        n = (GMEM32(buffer + 0xC) - 4) >> 2;
        if (!(token = nv2a_direct_pushbuffer(GMEM32(buffer + 4), n))) {
            sub_00376AD0_gen();
            return;
        }
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0;
        g_esp -= 4; GMEM32(g_esp) = 0x00376AE7u;
        sub_00375110();
        put = ring_room(dev, 0x00376D4Fu);
        GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_PUSHBUFFER;
        GMEM32(put + 4) = token;
        GMEM32(dev) = put + 8;
        g_esp += 12;                     /* ret 8 */
        return;
    }
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0;
    g_esp -= 4; GMEM32(g_esp) = 0x00376AE7u;
    sub_00375110();
    if (in_place) {                      /* before any fix-up: as the old way */
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x00376AD0u;
        sub_0036FF60();
        while (!xbox_Nv2aCaughtUp()) Sleep(0);
        in_place = 0;
    }
    data = GMEM32(buffer + 4);
    bytes = GMEM32(buffer + 0xC) - 4;
    n = bytes / 4;
    if (fixup) {
        uint32_t rec = GMEM32(fixup + 4) + GMEM32(fixup + 0xC), size;
        while ((size = GMEM32(rec)) != 0xFFFFFFFFu) {
            memcpy((uint8_t *)(uintptr_t)g_xbox_mem_offset + data + GMEM32(rec + 4),
                   (const uint8_t *)(uintptr_t)g_xbox_mem_offset + rec + 8, size);
            rec += 8 + size;
        }
    }
    if (!n || !pushbuffer_is_methods(data, n) || !(to = nv2a_direct_up_begin(0, n, &token))) {
        if (refused++ < 4)
            fprintf(stderr, "[DIRECT] RunPushBuffer %08X (%u words) run in place\n", buffer, n);
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x00376AD0u;
        sub_0036FF60();
        while (!xbox_Nv2aCaughtUp()) Sleep(0);
        sub_00376AD0_gen();
        in_place = 1;
        return;
    }
    if (!copied++)
        fprintf(stderr, "[DIRECT] RunPushBuffer: buffers copied behind a token\n");
    memcpy(to, (const uint8_t *)(uintptr_t)g_xbox_mem_offset + data, (size_t)n * 4);
    put = ring_room(dev, 0x00376B48u);
    GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_PACKETS;
    GMEM32(put + 4) = token;
    GMEM32(dev) = put + 8;
    GMEM32(buffer + 0x14) = GMEM32(dev + 0x54);
    GMEM32(dev + 0x3C) += bytes;
    if (GMEM32(dev + 0x3C) > GMEM32(0x0037DDE0u)) {
        g_esp -= 4; GMEM32(g_esp) = 0;
        g_esp -= 4; GMEM32(g_esp) = 0x00376CCEu;
        sub_00370080();
    }
    GMEM32(buffer + 8) = GMEM32(dev + 0x2C);
    if (fixup) GMEM32(fixup + 8) = GMEM32(dev + 0x2C);
    g_esp += 12;                         /* ret 8 */
}

/* sub_003741B0 is the state flush's fog step (device), ret 4, called only from
 * 0x003750D3, so a token here sits exactly where its packets sat. It calls 0x0036EF10,
 * then derives the fog from 0x0037B520 enable, 0x0037B524 mode, 0x0037B528 start,
 * 0x0037B52C end, 0x0037B530 density (0x003741CC..0x0037428A). Methods 0x02A0 and 0x09C8
 * have no consumer in the runtime and are not carried. The final combiner it may
 * write (0x003742F2..0x00374312, 0x0037435E..0x0037437C) is its own token. Recording
 * stays in the original. */
extern void sub_003741B0_gen(void);
extern void sub_0036EF10(void);
extern void sub_00370400(void);
static double fog_float(uint32_t va) { uint32_t v = GMEM32(va); float f; memcpy(&f, &v, 4); return f; }
void sub_003741B0(void)
{
    uint32_t dev = GMEM32(g_esp + 4), enable, mode = 0x2601, token, put, *to, p0, p1;
    float f0 = 1.0f, f1 = 1.0f;

    if (!nv2a_direct_mode_fast() || (GMEM32(dev + 8) & 4)) {
        sub_003741B0_gen();
        return;
    }
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0x003741BFu;
    sub_0036EF10();
    enable = GMEM32(0x0037B520u);
    if (enable) {
        uint32_t table = GMEM32(0x0037B524u);
        double start = fog_float(0x0037B528u), end = fog_float(0x0037B52Cu), density = fog_float(0x0037B530u);
        if (table == 3) {
            double one = fog_float(0x00429344u);
            double k = start == end ? fog_float(0x0037A338u) : one / (end - start);
            f0 = (float)(end * k + one);
            f1 = (float)-k;
        } else if (table) {
            f0 = 1.5f;                       /* 0x00374268 */
            f1 = (float)(density * fog_float(table == 1 ? 0x00418A88u : 0x00418A84u));
            mode = table == 1 ? 0x800u : 0x801u;
        }
    }
    if (!(to = nv2a_direct_up_begin(0, 4, &token))) {
        sub_003741B0_gen();
        return;
    }
    memcpy(&p0, &f0, 4); memcpy(&p1, &f1, 4);
    to[0] = enable ? 1u : 0u; to[1] = mode; to[2] = p0; to[3] = p1;
    g_esp -= 4; GMEM32(g_esp) = 5;
    g_esp -= 4; GMEM32(g_esp) = 0x0037429Au;
    sub_00370400();
    put = g_eax;
    GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_FOG;
    GMEM32(put + 4) = token;
    put += 8;
    if (!GMEM32(dev + 0x784) || !GMEM32(dev + 0x788)) {
        uint32_t two_sided = GMEM32(0x0037B54Cu) != 0;
        GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_FINAL;
        GMEM32(put + 4) = enable ? 0x130C0300u + (two_sided ? 0x20000u : 0u) : 0xCu + (two_sided ? 2u : 0u);
        put += 8;
    }
    GMEM32(dev) = put;
    g_esp += 8;                          /* ret 4 */
}

/* sub_0036A390 is SetRenderTarget(colour, zeta), ret 8; a null colour keeps the current
 * one. Everything but its surface packets is called as the original calls it, in order
 * (0x0036A3B4..0x0036A42B, 0x0036A555, 0x0036A5D7..0x0036A5F5). The packets at
 * 0x0036A470..0x0036A545 write pitch and both offsets twice with NOPs and waits, which
 * nothing in the runtime reads; so does 0x032C. The pitch's derivation is 0x0036A479..
 * 0x0036A4EB. FLIP_STALL (0x0036A5A5..0x0036A5C8) and 0x0290 stay in the ring. */
extern void sub_0036A390_gen(void);
extern void sub_0036BD30(void);
extern void sub_0036BEC0(void);
extern void sub_00371930(void);
extern void sub_0036A1D0(void);
extern void sub_0036D930(void);
extern void sub_00371810(void);
extern void sub_0036DA60(void);
extern void sub_0036D100(void);
extern void sub_003703F0(void);
static void surface_release(uint32_t dev, uint32_t surface, uint32_t ret)
{
    uint32_t owner = GMEM32(surface + 0x14) ? GMEM32(surface + 0x14) : surface;
    GMEM32(owner + 8) = GMEM32(dev + 0x2C);
    g_esp -= 4; GMEM32(g_esp) = surface;
    g_esp -= 4; GMEM32(g_esp) = ret;
    sub_0036BEC0();
}
void sub_0036A390(void)
{
    uint32_t colour = GMEM32(g_esp + 4), zeta = GMEM32(g_esp + 8), dev = GMEM32(D3D_DEVICE_GLOBAL);
    uint32_t token, put, pitch, flags, *to;

    if (!nv2a_direct_mode_fast() || (GMEM32(dev + 8) & 4) || !(to = nv2a_direct_up_begin(0, 4, &token))) {
        sub_0036A390_gen();
        return;
    }
    if (!colour) colour = GMEM32(dev + 0x1A04);
    g_esp -= 4; GMEM32(g_esp) = colour;
    g_esp -= 4; GMEM32(g_esp) = 0x0036A3B9u;
    sub_0036BD30();
    if (GMEM32(dev + 0x1A04)) surface_release(dev, GMEM32(dev + 0x1A04), 0x0036A3DEu);
    {
        uint32_t old_zeta = GMEM32(dev + 0x1A08);
        GMEM32(dev + 0x1A04) = colour;
        if (old_zeta) surface_release(dev, old_zeta, 0x0036A409u);
    }
    GMEM32(dev + 0x1A08) = zeta;
    if (zeta) {
        g_esp -= 4; GMEM32(g_esp) = zeta;
        g_esp -= 4; GMEM32(g_esp) = 0x0036A41Du;
        sub_0036BD30();
        g_esp -= 4; GMEM32(g_esp) = dev + 0x948;
        g_esp -= 4; GMEM32(g_esp) = zeta;
        g_esp -= 4; GMEM32(g_esp) = 0x0036A42Au;
        sub_00371930();
        g_esp -= 4; GMEM32(g_esp) = zeta;
        g_esp -= 4; GMEM32(g_esp) = 0x0036A430u;
        sub_0036A1D0();
        GMEM32(dev + 0x94C) = g_eax;
    }
    if (GMEM32(colour + 0x10)) {
        pitch = ((GMEM32(colour + 0x10) >> 24) + 1) << 6;
    } else {
        uint32_t width = 1u << ((GMEM32(colour + 0xC) >> 20) & 0xF);
        uint32_t format = (GMEM32(colour + 0xC) >> 8) & 0xFF;
        if (format == 0xC) pitch = width * 2;
        else if (format == 0xE || format == 0xF) pitch = width * 4;
        else pitch = (((GMEM32(0x003791F0u + (format & ~3u)) >> ((format & 3) * 8)) & 0x3C) * width) >> 3;
    }
    to[0] = (GMEM32(dev + 0x94C) << 16) | (pitch & 0xFFFFu);
    to[1] = GMEM32(colour + 4);
    to[2] = zeta ? GMEM32(zeta + 4) : 0;
    to[3] = GMEM32(0x0037B5ECu) && GMEM32(dev + 0x1A08);
    put = GMEM32(dev);
    if (put >= GMEM32(dev + 4)) {
        g_esp -= 4; GMEM32(g_esp) = 0x0036A442u;
        sub_003703F0();
        put = g_eax;
    }
    GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_SURFACE;
    GMEM32(put + 4) = token;
    put += 8;
    flags = GMEM32(dev + 8);
    if ((flags & 0x100u) && colour == GMEM32(dev + 0x1A14)) {
        GMEM32(dev + 8) = flags & 0xFFFFFEFFu;
        GMEM32(put) = 0x00040130u;
        GMEM32(put + 4) = 0;
        put += 8;
    }
    GMEM32(dev) = put;
    g_esp -= 4; GMEM32(g_esp) = zeta;
    g_esp -= 4; GMEM32(g_esp) = colour;
    g_esp -= 4; GMEM32(g_esp) = 0x0036A5DCu;
    sub_00371810();
    GMEM32(dev + 0x1A0C) = g_eax;
    g_ecx = dev; g_edx = 0x00379158u;
    g_esp -= 4; GMEM32(g_esp) = 0x0036A5EEu;
    sub_0036DA60();
    g_esp -= 4; GMEM32(g_esp) = GMEM32(0x0037B62Cu);
    g_esp -= 4; GMEM32(g_esp) = 0x0036A5FAu;
    sub_0036D100();
    g_esp += 12;                         /* ret 8 */
}

/* sub_00371550(resource, flags), ret 8: 0x1710 at 0x0037156D has no consumer in the
 * runtime, so with the direct path it is not written. The rest is 0x0037157F..0x00371598. */
extern void sub_00371550_gen(void);
extern void sub_003704F0(void);
void sub_00371550(void)
{
    uint32_t resource = GMEM32(g_esp + 4), flags = GMEM32(g_esp + 8);

    if (!nv2a_direct_mode_fast() || (GMEM32(GMEM32(D3D_DEVICE_GLOBAL) + 8) & 4)) {
        sub_00371550_gen();
        return;
    }
    if (!(flags & 0xA0u)) {
        g_esp -= 4; GMEM32(g_esp) = resource;
        g_esp -= 4; GMEM32(g_esp) = 0x0037158Eu;
        sub_003704F0();
    }
    g_eax = GMEM32(resource + 4) | 0x80000000u;
    g_esp += 12;                         /* ret 8 */
}

/* -- Render state setters (0x0036CE70..0x0036E1F0) --
 *
 * Each keeps its stores and calls. A method the runtime reads becomes a token in the
 * same place in the ring; one it does not read (no case in nv2a_pb_exec.c or
 * nv2a_hw_d3d11.inc, and listed unhandled in the logs) is no longer written. Recording
 * stays in the original: those words must land in the recorded buffer. */
#define DIRECT_OFF(dev) (!nv2a_direct_mode_fast() || (GMEM32((dev) + 8) & 4))
#define D3D_DEV GMEM32(D3D_DEVICE_GLOBAL)
/* reWW (console run 18: the constant and program uploads below 2.3% of the title thread): guest
 * words into a slot 16 bytes at a time. GMEM32 is volatile, so the loops copied word by word. */
static inline void slot_copy(uint32_t *to, uint32_t from, uint32_t n)
{
    const uint8_t *p = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + from);
    uint32_t i = 0;
    for (; i + 4 <= n; i += 4) memcpy(to + i, p + i * 4, 16);
    for (; i < n; i++) memcpy(to + i, p + i * 4, 4);
}
static uint32_t ring_room(uint32_t dev, uint32_t ret)
{
    uint32_t put = GMEM32(dev);
    if (put >= GMEM32(dev + 4)) {
        g_esp -= 4; GMEM32(g_esp) = ret;
        sub_003703F0();
        put = g_eax;
    }
    return put;
}
/* reT2T: the vertices between Begin and End, collected here and sent as one slot (list_send) */
extern int resot_is_title_thread(void);
#define LIST_WORDS 160
static struct { uint32_t open, first, prim, n, words[LIST_WORDS]; } s_list;
static void list_send(uint32_t dev, uint32_t ret, uint32_t last);
static void direct_token(uint32_t dev, uint32_t ret, uint32_t method, uint32_t param)
{
    uint32_t put;
    if (__builtin_expect(s_list.open, 0)) list_send(dev, ret, 0); /* anything else between Begin and End keeps its place */
    put = ring_room(dev, ret);
    GMEM32(put) = 0x00040000u | method;
    GMEM32(put + 4) = param;
    GMEM32(dev) = put + 8;
}
/* Keeps a routine's ring words out of the ring: they go to a slot behind one token.
 * Room first, so that the routine does not kick what it is writing; a kick all the
 * same (seen from the count) means the words stay where they are, which is the old
 * path. Not for routines that can reach a fence: D3D patches those words in the ring
 * (0x004E9874). Nested captures belong to the outermost. */
extern long xbox_Nv2aKickTotal(void);
static int s_capture_depth;
static uint32_t s_capture_put;
static long s_capture_kicks;
static void capture_begin(uint32_t dev, uint32_t ret)
{
    uint32_t ecx = g_ecx, edx = g_edx;   /* some of these routines take them as arguments */
    if (s_capture_depth++) return;
    g_esp -= 4; GMEM32(g_esp) = 0x400;
    g_esp -= 4; GMEM32(g_esp) = ret;
    sub_00370400();
    s_capture_put = ring_room(dev, ret);
    GMEM32(dev) = s_capture_put;
    s_capture_kicks = xbox_Nv2aKickTotal();
    g_ecx = ecx; g_edx = edx;
}
static void capture_end(uint32_t dev, uint32_t ret)
{
    uint32_t end = GMEM32(dev), saved = g_eax, n, token, *to;
    if (--s_capture_depth) return;
    if (end <= s_capture_put || xbox_Nv2aKickTotal() != s_capture_kicks) return;
    n = (end - s_capture_put) / 4;
    if (n > 65536u) return;
    while (!(to = nv2a_direct_up_begin(0, n, &token))) Sleep(1);
    memcpy(to, (const void *)((uintptr_t)g_xbox_mem_offset + s_capture_put), (size_t)n * 4); /* reWW: was word by word (volatile) */
    GMEM32(s_capture_put) = 0x00040000u | NV097_RESOT_DIRECT_PACKETS;
    GMEM32(s_capture_put + 4) = token;
    GMEM32(dev) = s_capture_put + 8;
    g_eax = saved;
    (void)ret;
}
static uint32_t guest_byte(uint32_t va) { return (GMEM32(va & ~3u) >> ((va & 3) * 8)) & 0xFFu; }
extern void sub_0036CE70_gen(void);
void sub_0036CE70(void)                  /* 0x0320, 0x0324 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036CE70_gen(); return; }
    GMEM32(0x0037B60Cu) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036CEB0_gen(void);
void sub_0036CEB0(void)                  /* 0x1E6C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036CEB0_gen(); return; }
    GMEM32(0x0037B620u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036CEF0_gen(void);
void sub_0036CEF0(void)                  /* FOG_COLOR, R and B swapped as 0x0036CF08..0x0036CF28 */
{
    uint32_t dev = D3D_DEV, v = GMEM32(g_esp + 4);
    if (DIRECT_OFF(dev)) { sub_0036CEF0_gen(); return; }
    direct_token(dev, 0x0036CF04u, NV097_RESOT_DIRECT_FOG_COLOR,
        ((v >> 16) & 0xFFu) | ((v & 0xFFu) << 16) | (v & 0xFF00FF00u));
    GMEM32(0x0037B5D8u) = v;
    g_esp += 8;
}
static void cull_state(uint32_t dev, uint32_t v, uint32_t ret)
{
    direct_token(dev, ret, NV097_RESOT_DIRECT_CULL,
        v ? ((0x404u + (v != GMEM32(0x0037B5F8u))) << 16) | 1u : 0u);
    GMEM32(0x0037B5FCu) = v;
}
extern void sub_0036CF40_gen(void);
void sub_0036CF40(void)                  /* CULL_FACE_ENABLE, CULL_FACE */
{
    uint32_t dev = D3D_DEV;
    if (DIRECT_OFF(dev)) { sub_0036CF40_gen(); return; }
    cull_state(dev, GMEM32(g_esp + 4), 0x0036CF53u);
    g_esp += 8;
}
extern void sub_0036CFB0_gen(void);
void sub_0036CFB0(void)                  /* FRONT_FACE, then 0x0036CF40 with the current cull */
{
    uint32_t dev = D3D_DEV, v = GMEM32(g_esp + 4);
    if (DIRECT_OFF(dev)) { sub_0036CFB0_gen(); return; }
    direct_token(dev, 0x0036CFC3u, NV097_RESOT_DIRECT_FRONT, v);
    GMEM32(0x0037B5F8u) = v;
    cull_state(dev, GMEM32(0x0037B5FCu), 0x0036CF53u);
    g_esp += 8;
}
extern void sub_0036CFF0_gen(void);
void sub_0036CFF0(void)                  /* 0x03A4 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036CFF0_gen(); return; }
    GMEM32(0x0037B1A8u) |= 0x200u;
    GMEM32(0x0037B5E8u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036D090_gen(void);
void sub_0036D090(void)                  /* 0x0380; its value is derived only for the method */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D090_gen(); return; }
    GMEM32(0x0037B624u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036D100_gen(void);
void sub_0036D100(void)                  /* 0x0110 and NOP 8 or 0x28, which only the logs read */
{
    uint32_t dev = D3D_DEV, v = GMEM32(g_esp + 4), want = 0;
    if (DIRECT_OFF(dev)) { sub_0036D100_gen(); return; }
    if ((guest_byte(0x003791F0u + guest_byte(GMEM32(dev + 0x1A04) + 0xD)) & 0x3Cu) == 0x20u) want = v;
    if (want != (GMEM32(dev + 8) & 1u)) GMEM32(dev + 8) ^= 1u;
    GMEM32(0x0037B62Cu) = v;
    g_esp += 8;
}
extern void sub_0036D200_gen(void);
void sub_0036D200(void)                  /* 0x17BC */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D200_gen(); return; }
    GMEM32(0x0037B608u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036D260_gen(void);
void sub_0036D260(void)                  /* 0x038C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D260_gen(); return; }
    GMEM32(0x0037B5DCu) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036D2B0_gen(void);
void sub_0036D2B0(void)                  /* 0x038C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D2B0_gen(); return; }
    GMEM32(0x0037B5E0u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036D310_gen(void);
void sub_0036D310(void)                  /* 0x17C4, 0x038C */
{
    uint32_t v = GMEM32(g_esp + 4);
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D310_gen(); return; }
    if (v) GMEM32(0x0037B1A8u) |= 0x9000u;
    GMEM32(0x0037B5E4u) = v;
    g_esp += 8;
}
extern void sub_0036D390_gen(void);
void sub_0036D390(void)                  /* 0x0328 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036D390_gen(); return; }
    GMEM32(0x0037B1A8u) |= 0x200u;
    GMEM32(0x0037B5D4u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036DDC0_gen(void);
extern void sub_0036CD30(void);
extern void sub_0036D740(void);
void sub_0036DDC0(void)                  /* DEPTH_TEST_ENABLE; 0x1D78 unread. Tail as 0x0036DE0C.. */
{
    uint32_t dev = D3D_DEV, v = GMEM32(g_esp + 4), old;
    if (DIRECT_OFF(dev)) { sub_0036DDC0_gen(); return; }
    direct_token(dev, 0x0036DDD3u, NV097_RESOT_DIRECT_DEPTH_TEST, v && GMEM32(dev + 0x1A08));
    old = GMEM32(0x0037B5ECu);
    GMEM32(0x0037B5ECu) = v;
    if (old == 2 || v == 2) {
        g_esp -= 4; GMEM32(g_esp) = 0x0036DE26u;
        sub_0036CD30();
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x0036DE2Du;
        sub_0036EF10();
        capture_begin(dev, 0x0036DE39u);
        g_edx = GMEM32(dev); g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x0036DE49u;
        sub_0036D740();
        GMEM32(dev) = g_eax;
        capture_end(dev, 0x0036DE49u);
    }
    g_esp += 8;
}
extern void sub_0036DE50_gen(void);
void sub_0036DE50(void)                  /* 0x1D84, 0x032C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036DE50_gen(); return; }
    GMEM32(0x0037B5F0u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036DEE0_gen(void);
void sub_0036DEE0(void)                  /* 0x1D84, 0x0370 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036DEE0_gen(); return; }
    GMEM32(0x0037B5F4u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036DF80_gen(void);
void sub_0036DF80(void)                  /* 0x1D84 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036DF80_gen(); return; }
    GMEM32(0x0037B634u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036DFF0_gen(void);
void sub_0036DFF0(void)                  /* 0x1D84 */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036DFF0_gen(); return; }
    GMEM32(0x0037B638u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036E120_gen(void);
void sub_0036E120(void)                  /* 0x1D7C unread; the calls as 0x0036E133, 0x0036E186 */
{
    uint32_t dev = D3D_DEV;
    if (DIRECT_OFF(dev)) { sub_0036E120_gen(); return; }
    GMEM32(0x0037B610u) = GMEM32(g_esp + 4);
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0x0036E138u;
    sub_0036EF10();
    capture_begin(dev, 0x0036E182u);
    g_edx = GMEM32(dev); g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0x0036E18Bu;
    sub_0036D740();
    GMEM32(dev) = g_eax;
    capture_end(dev, 0x0036E18Bu);
    g_esp += 8;
}
extern void sub_0036E1A0_gen(void);
void sub_0036E1A0(void)                  /* 0x1D7C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036E1A0_gen(); return; }
    GMEM32(0x0037B614u) = GMEM32(g_esp + 4);
    g_esp += 8;
}
extern void sub_0036E1F0_gen(void);
void sub_0036E1F0(void)                  /* 0x1D7C */
{
    if (DIRECT_OFF(D3D_DEV)) { sub_0036E1F0_gen(); return; }
    GMEM32(0x0037B628u) = GMEM32(g_esp + 4);
    g_esp += 8;
}

/* -- State flush steps whose methods nothing reads (called from 0x00375090) --
 *
 * Fixed-function state: the runtime has no case for these methods, and each routine
 * only writes the ring. Fog is 0x003741B0 above; the texture, combiner and vertex
 * array steps have consumers and are separate. */
extern void sub_00373AD0_gen(void);
void sub_00373AD0(void)                  /* 0x0318, 0x043C, 0x0A30 */
{
    if (DIRECT_OFF(GMEM32(g_esp + 4))) { sub_00373AD0_gen(); return; }
    g_esp += 8;
}
extern void sub_00374390_gen(void);
void sub_00374390(void)                  /* 0x0420 and the texture matrices */
{
    if (DIRECT_OFF(GMEM32(g_esp + 4))) { sub_00374390_gen(); return; }
    g_esp += 8;
}
extern void sub_00374E90_gen(void);
void sub_00374E90(void)                  /* 0x0480, 0x0580, 0x0680 */
{
    if (DIRECT_OFF(GMEM32(g_esp + 4))) { sub_00374E90_gen(); return; }
    g_esp += 12;
}
/* sub_00374B40(device, flags), lighting: 0x0294, 0x0298, 0x0314, 0x03B8, 0x03BC and the
 * lights through 0x00374A00, 0x00374840, 0x00374750. Its one store is the result of
 * 0x00373A30 at device +0x7D0 (0x00374BED), under the tests 0x00374B5C..0x00374BA3. */
extern void sub_00374B40_gen(void);
extern void sub_00373A30(void);
void sub_00374B40(void)
{
    uint32_t dev = GMEM32(g_esp + 4), flags = GMEM32(g_esp + 8);
    if (DIRECT_OFF(dev)) { sub_00374B40_gen(); return; }
    if ((flags & 0x1000u) && !(GMEM32(GMEM32(dev + 0x794) + 4) & 0x12u) && GMEM32(0x0037B548u) &&
        (GMEM32(dev + 0x1928) & 0xFFFFFFEFu) != 1u) {
        g_esp -= 4; GMEM32(g_esp) = 0x00374BEDu;
        sub_00373A30();
        GMEM32(dev + 0x7D0) = g_eax;
    }
    g_esp += 12;
}

/* -- Vertex arrays and texture stages --
 *
 * A slot request cannot fail for want of slots (nv2a_direct.inc); these routines have
 * already changed device state by the time they need one, so they wait instead. */
static uint32_t *direct_slot(uint32_t words, uint32_t *token)
{
    uint32_t *to;
    while (!(to = nv2a_direct_up_begin(0, words, token))) Sleep(1);
    return to;
}
extern void sub_00375090(void);
/* sub_00375110(base index), ecx device, ret 4: 0x00375144..0x00375295. Formats come from the
 * vertex shader's attribute table, offsets from each attribute's stream at the table
 * 0x0037DAF0 (stride, offset, buffer). A base index of 0 only skips the multiply. */
extern void sub_00375110_gen(void);
void sub_00375110(void)
{
    uint32_t dev = g_ecx, base = GMEM32(g_esp + 4), dirty, shader, map, *to, token;

    if (DIRECT_OFF(dev)) { sub_00375110_gen(); return; }
    dirty = GMEM32(0x0037B1A8u);
    GMEM32(0x0037B1A8u) = dirty & 0xFFFFFFAFu;
    if (dirty & 0x3FFFFF8Fu) {
        g_esp -= 4; GMEM32(g_esp) = 0x00375138u;
        sub_00375090();
    }
    if ((dirty & 0x40000000u) || (!(dirty & 0x40u) && GMEM32(dev + 0x20) == base)) {
        g_esp += 8;
        return;
    }
    GMEM32(dev + 0x20) = base;
    shader = GMEM32(dev + 0x794);
    map = 0x0042C8A0u + (GMEM32(shader + 4) & 0x10u);
    to = direct_slot(34, &token);
    to[0] = (dirty & 0x10u) != 0;
    to[17] = 0;
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t attr = shader + guest_byte(map + i) * 16, stream = 0x0037DAF0u + GMEM32(attr + 0x14) * 12;
        uint32_t format = GMEM32(attr + 0x1C), buffer = GMEM32(stream + 8);
        to[1 + i] = (GMEM32(stream) << 8) + format;
        if (format != 2 && buffer) {
            to[17] |= 1u << i;
            to[18 + i] = GMEM32(stream) * base + GMEM32(buffer + 4) + GMEM32(attr + 0x18) + GMEM32(stream + 4);
        }
    }
    direct_token(dev, 0x0037517Fu, NV097_RESOT_DIRECT_VERTEX_STATE, token);
    g_esp += 8;                          /* ret 4 */
}
/* sub_003752B0, ecx device, ret: the formats for inline vertices, and the walk through
 * them that DrawVerticesUP copies by (0x003752D4..0x003753E2). */
extern void sub_003752B0_gen(void);
void sub_003752B0(void)
{
    uint32_t dev = g_ecx, dirty = GMEM32(0x0037B1A8u), shader, map, *to, token;
    uint32_t pairs = 0, words = 0, end = 0, first = 0;

    if (DIRECT_OFF(dev)) { sub_003752B0_gen(); return; }
    if (dirty & 0x3FFFFF8Fu) {
        g_esp -= 4; GMEM32(g_esp) = 0x003752C7u;
        sub_00375090();
        dirty = GMEM32(0x0037B1A8u);
    }
    if (!(dirty & 0x20u)) {
        g_esp += 4;
        return;
    }
    GMEM32(0x0037B1A8u) = (dirty & 0xFFFFFFDFu) | 0x50u;
    shader = GMEM32(dev + 0x794);
    map = 0x0042C8A0u + (GMEM32(shader + 4) & 0x10u);
    to = direct_slot(34, &token);
    to[0] = 1;
    to[17] = 0;
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t attr = shader + guest_byte(map + i) * 16, format = GMEM32(attr + 0x1C);
        to[1 + i] = format;
        if (format != 2) {
            uint32_t at = GMEM32(attr + 0x18);
            uint32_t n = (guest_byte(0x00379434u + ((format >> 4) & 0xF)) * guest_byte(0x0037942Cu + (format & 0xF)) + 3) >> 2;
            if (!pairs) {
                first = at;
                GMEM32(dev + 0xBD4) = n;
                pairs = 1;
            } else if (at == end) {
                GMEM32(dev + 0xBCC + pairs * 8) += n;
            } else {
                GMEM32(dev + 0xBD0 + pairs * 8) = at - end;
                GMEM32(dev + 0xBD4 + pairs * 8) = n;
                pairs++;
            }
            words += n;
            end = at + n * 4;
        }
    }
    GMEM32(dev + 0xBC8) = words;
    GMEM32(dev + 0xC54) = pairs;
    GMEM32(dev + 0xBCC) = first;
    GMEM32(dev + 0xBD0) = first - end;
    direct_token(dev, 0x00375310u, NV097_RESOT_DIRECT_VERTEX_STATE, token);
    g_esp += 4;                          /* ret */
}
/* sub_0036F170(declaration, streams, table), ret 0xC: a null declaration has no ring
 * words and stays as it is. Otherwise 0x0036F1EC..0x0036F314. */
extern void sub_0036F170_gen(void);
extern void sub_0036BC50(void);
void sub_0036F170(void)
{
    uint32_t decl = GMEM32(g_esp + 4), count = GMEM32(g_esp + 8), table = GMEM32(g_esp + 12);
    uint32_t dev = D3D_DEV, held, *to, token;

    if (!decl || DIRECT_OFF(dev)) { sub_0036F170_gen(); return; }
    for (uint32_t i = 0; i < 5; i++)     /* the 16 attributes read below (console run 18: cold) */
        __builtin_prefetch((const uint8_t *)((uintptr_t)g_xbox_mem_offset + decl + 0x13 + i * 64));
    for (uint32_t i = 0; i < count; i++) GMEM32(GMEM32(table + i * 12)) += 0x80000u;
    held = 0;
    while (held < GMEM32(dev + 0xB04)) {
        uint32_t buffer = GMEM32(dev + 0xB08 + held * 12), refs;
        GMEM32(buffer + 8) = GMEM32(dev + 0x2C);
        refs = GMEM32(buffer) + 0xFFF80000u;
        GMEM32(buffer) = refs;
        if (!(refs & 0x0078FFFFu)) {
            g_esp -= 4; GMEM32(g_esp) = buffer;
            g_esp -= 4; GMEM32(g_esp) = 0x0036F246u;
            sub_0036BC50();
        }
        held++;
    }
    GMEM32(0x0037B1A8u) = (GMEM32(0x0037B1A8u) & 0xFFFFFF8Fu) | 0x40000000u;
    GMEM32(dev + 0xB00) = decl;
    GMEM32(dev + 0xB04) = count;
    for (uint32_t i = 0; i < count * 3; i++) GMEM32(dev + 0xB08 + i * 4) = GMEM32(table + i * 4);
    to = direct_slot(34, &token);
    to[0] = 1;
    to[17] = 0xFFFFu;
    {   /* reWW: each stream's data address and stride once, not once per attribute */
        uint32_t data[16], stride[16], known = 0;
        for (uint32_t i = 0; i < 16; i++) {
            const uint8_t *at = (const uint8_t *)((uintptr_t)g_xbox_mem_offset + decl + 0x13 + i * 16);
            uint32_t a[3], n, k;
            memcpy(a, at, 12);
            n = a[0];
            k = n & 15u;
            if (!(known >> k & 1u) || n > 15u) {
                uint32_t stream = table + n * 12;
                uint32_t d = GMEM32(GMEM32(stream) + 4) + GMEM32(stream + 8), w = GMEM32(stream + 4) << 8;
                to[18 + i] = a[1] + d;
                to[1 + i] = w + a[2];
                if (n > 15u) continue;
                data[k] = d; stride[k] = w; known |= 1u << k;
                continue;
            }
            to[18 + i] = a[1] + data[k];
            to[1 + i] = stride[k] + a[2];
        }
    }
    direct_token(dev, 0x0036F2A9u, NV097_RESOT_DIRECT_VERTEX_STATE, token);
    g_esp += 16;                         /* ret 0xC */
}
/* sub_00373FC0(device, stages), ret 8: for each set bit, a stage's address, control0 and
 * filter from its render-state block at 0x0037B1B4 + 0x80 per stage, and the copy at
 * device +0x774 (0x00373FFB..0x00374168). */
extern void sub_00373FC0_gen(void);
extern void sub_00371630(void);
void sub_00373FC0(void)
{
    uint32_t dev = GMEM32(g_esp + 4), stages = GMEM32(g_esp + 8);

    if (DIRECT_OFF(dev)) { sub_00373FC0_gen(); return; }
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t s = 0x0037B1B4u + i * 0x80, copy = dev + 0x774 + i * 4;
        uint32_t address, control, filter, mag, min, extra = 0x2000, bias, token, *to;
        float lod;
        if (!(stages >> i & 1)) continue;
        address = (((GMEM32(s + 4) << 8) | GMEM32(s)) << 8) |
            GMEM32(0x0037B538u + (GMEM32(s + 0x6C) & 0xFFFFu) * 4) | GMEM32(s - 4);
        control = (GMEM32(s + 0x18) << 26) | GMEM32(s + 0x28) | GMEM32(s + 0x20) | 0x3FFC0u;
        if (GMEM32(copy + 0x814)) control |= 0x40000000u;
        mag = GMEM32(s + 0xC);
        min = GMEM32(s + 8);
        if (mag >= 3 || min >= 3) {
            if (mag <= 3 && min <= 3) {
                uint32_t aniso = GMEM32(s + 0x1C);
                if (!aniso) mag = min = 1;
                else { control |= (aniso - 1) << 4; mag = min = 2; }
            } else {
                if (mag == 5 || min == 5) extra = 0x4000;
                extra |= 0x70000u;
                mag = 2; min = 4;
            }
        }
        GMEM32(copy) = control | 0x40000000u;
        lod = (float)(((double)fog_float(s + 0x14) + fog_float(dev + 0x968)) * fog_float(0x00429368u) + fog_float(0x00429354u));
        memcpy(&bias, &lod, 4);
        g_esp -= 4; GMEM32(g_esp) = bias;
        g_esp -= 4; GMEM32(g_esp) = 0x003740E6u;
        sub_00371630();
        bias = g_eax;
        if ((int32_t)bias < -4096) bias = 0xFFFFF000u;
        else if ((int32_t)bias > 0xFFF) bias = 0xFFFu;
        filter = (bias & 0x1FFFu) | GMEM32(0x00379408u + (GMEM32(s + 0x10) + mag * 3) * 4) | (min << 24) |
            (GMEM32(s + 0x2C) >= 0x19 ? 0xC0000000u : GMEM32(s + 0x24)) | extra;
        to = direct_slot(4, &token);
        to[0] = i; to[1] = address; to[2] = control; to[3] = filter;
        direct_token(dev, 0x00374145u, NV097_RESOT_DIRECT_TEXTURE, token);
    }
    g_esp += 12;                         /* ret 8 */
}

/* -- Routines captured, not rewritten (capture_begin) --
 *
 * Checked: none of these reaches a fence, a kick or an indirect call through direct
 * calls. They still build NV2A methods; the executor decodes them from the slot. */

/* -- Combiner programs, immediate mode, scissor, clear -- */
static uint32_t round_guest(double v)
{
    float f = (float)v;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    g_esp -= 4; GMEM32(g_esp) = bits;
    g_esp -= 4; GMEM32(g_esp) = 0x00371630u;
    sub_00371630();
    return g_eax;
}
/* 0x0036D6D0, bump-environment words: from the texture stage blocks, or the program's
 * shadow blocks when a combiner program is set. */
static void bump_state(uint32_t dev, uint32_t ret)
{
    uint32_t token, *to = direct_slot(18, &token), from = 0x0037B208u + (GMEM32(dev + 0x784) ? 0x80u : 0u);
    for (uint32_t s = 0; s < 3; s++, from += 0x80)
        for (uint32_t i = 0; i < 6; i++)
            to[s * 6 + i] = GMEM32(from + i * 4);
    direct_token(dev, ret, NV097_RESOT_DIRECT_BUMP, token);
}
/* sub_0036D030(factor), ret 4: both factors of all stages, when no program is set. */
extern void sub_0036D030_gen(void);
void sub_0036D030(void)
{
    uint32_t dev = D3D_DEV, v = GMEM32(g_esp + 4);
    if (DIRECT_OFF(dev)) { sub_0036D030_gen(); return; }
    if (!GMEM32(dev + 0x784))
        direct_token(dev, 0x0036D04Du, NV097_RESOT_DIRECT_FACTOR, v);
    GMEM32(0x0037B600u) = v;
    g_esp += 8;
}
/* sub_00375480(program), ret 4, SetPixelShader: stores as the original; 0x1E74 and 0x1E78
 * have no consumer. */
extern void sub_00375480_gen(void);
void sub_00375480(void)
{
    uint32_t dev = D3D_DEV, program = GMEM32(g_esp + 4), old, object, combined, token, *to;

    if (DIRECT_OFF(dev)) { sub_00375480_gen(); return; }
    old = GMEM32(dev + 0x784);
    GMEM32(dev + 0x784) = program;
    if (!program) {
        GMEM32(0x0037B1A8u) |= 0x4800u;
        if (GMEM32(dev + 0x788)) GMEM32(0x0037B1A8u) |= 0x2000u;
        g_esp -= 4; GMEM32(g_esp) = GMEM32(0x0037B600u);
        g_esp -= 4; GMEM32(g_esp) = 0x003754D4u;
        sub_0036D030();
        bump_state(dev, 0x003754E0u);
        g_esp += 8;
        return;
    }
    object = GMEM32(program + 8);
    combined = GMEM32(object + 0x24) | GMEM32(object + 0x20);
    if (!combined && GMEM32(dev + 0x788)) GMEM32(0x0037B1A8u) |= 0x2000u;
    GMEM32(dev + 0x788) = combined;
    GMEM32(dev + 0x78C) = GMEM32(object + 0xEC) & 0x100u;
    GMEM32(dev + 0x790) = GMEM32(object + 0xD8);
    GMEM32(0x0037B1A8u) |= 0x4000u;
    if (!(GMEM32(dev + 8) & 0x10u)) {
        slot_copy((uint32_t *)((uintptr_t)g_xbox_mem_offset + 0x0037B3B0u), object, 0x39);
        GMEM32(0x0037B5D0u) = GMEM32(object + 0xD8);
    }
    if (!old) bump_state(dev, 0x00375561u);
    to = direct_slot(0x3A, &token);
    to[0] = combined != 0;
    slot_copy(to + 1, object, 0x39);
    direct_token(dev, 0x00375561u, NV097_RESOT_DIRECT_COMBINER, token);
    g_esp += 8;                          /* ret 4 */
}
/* reT2T: the game draws its 2D pictures and every letter with Begin, 9 to 28 SetVertexData calls and End, ~150 times a
 * frame in play and ~400 in the menu; each call was a slot and a token of its own on both threads. */
static void list_send(uint32_t dev, uint32_t ret, uint32_t last)
{
    uint32_t token, *to, n = s_list.n;
    s_list.open = 0;
    to = direct_slot(n + 1, &token);
    to[0] = (s_list.prim & 0xFFu) | s_list.first << 8 | last << 9;
    memcpy(to + 1, s_list.words, n * 4);
    direct_token(dev, ret, NV097_RESOT_DIRECT_LIST, token);
    s_list.first = 0; s_list.n = 0; s_list.open = !last;
}
static int list_allowed(void)            /* RESOT_VERTEX_LIST=0: a token per call, as before */
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RESOT_VERTEX_LIST"); on = !(e && *e == '0'); }
    return on && resot_is_title_thread();
}
static void immediate(uint32_t dev, uint32_t ret, uint32_t method, const uint32_t *v, uint32_t n)
{
    uint32_t token, *to;
    if (s_list.open) {
        uint32_t at = s_list.n;
        if (at + 1 + n > LIST_WORDS) { list_send(dev, ret, 0); at = 0; }
        s_list.words[at] = method | n << 16;
        for (uint32_t i = 0; i < n; i++) s_list.words[at + 1 + i] = v[i];
        s_list.n = at + 1 + n;
        return;
    }
    to = direct_slot(n + 1, &token);
    to[0] = method;
    for (uint32_t i = 0; i < n; i++) to[1 + i] = v[i];
    direct_token(dev, ret, NV097_RESOT_DIRECT_IMMEDIATE, token);
}
extern void sub_00375DB0_gen(void);
void sub_00375DB0(void)                  /* SetVertexData2f(register, x, y), ret 0xC */
{
    uint32_t dev = D3D_DEV, v[2];
    if (DIRECT_OFF(dev)) { sub_00375DB0_gen(); return; }
    v[0] = GMEM32(g_esp + 8); v[1] = GMEM32(g_esp + 12);
    immediate(dev, 0x00375DC3u, 0x1880 + GMEM32(g_esp + 4) * 8, v, 2);
    g_esp += 16;
}
extern void sub_00375DF0_gen(void);
void sub_00375DF0(void)                  /* SetVertexData4f(register or -1, x, y, z, w), ret 0x14 */
{
    uint32_t dev = D3D_DEV, reg = GMEM32(g_esp + 4), v[4];
    if (DIRECT_OFF(dev)) { sub_00375DF0_gen(); return; }
    for (uint32_t i = 0; i < 4; i++) v[i] = GMEM32(g_esp + 8 + i * 4);
    immediate(dev, 0x00375E03u, reg == 0xFFFFFFFFu ? 0x1518u : (reg + 0x1A0u) << 4, v, 4);
    g_esp += 24;
}
extern void sub_00375E50_gen(void);
void sub_00375E50(void)                  /* SetVertexDataColor(register, colour), ret 8; R and B swap */
{
    uint32_t dev = D3D_DEV, c = GMEM32(g_esp + 8), v;
    if (DIRECT_OFF(dev)) { sub_00375E50_gen(); return; }
    v = ((c >> 16) & 0xFFu) | ((c & 0xFFu) << 16) | (c & 0xFF00FF00u);
    immediate(dev, 0x00375E64u, 0x1940 + GMEM32(g_esp + 4) * 4, &v, 1);
    g_esp += 12;
}
extern void sub_00375EA0_gen(void);
void sub_00375EA0(void)                  /* Begin(prim), ret 4 */
{
    uint32_t dev = D3D_DEV;
    if (DIRECT_OFF(dev)) { sub_00375EA0_gen(); return; }
    g_esp -= 4; GMEM32(g_esp) = 0x00375EACu;
    sub_00375090();
    if (list_allowed()) { s_list.first = 1; s_list.prim = GMEM32(g_esp + 4); s_list.n = 0; s_list.open = 1; }
    else direct_token(dev, 0x00375EB8u, NV097_RESOT_DIRECT_BEGIN, GMEM32(g_esp + 4));
    GMEM32(dev + 8) |= 0x800u;
    g_esp += 8;
}
/* sub_0036B0C0(count, flags, rects), ret 0xC, SetScissors: only the surface clip has a
 * consumer (0x0036B0F0..0x0036B22F, 0x0036B285..0x0036B2A6). Rectangles and count are
 * kept at device +0x1B80 and +0x1C00, as 0x0036B382..0x0036B3B2. */
extern void sub_0036B0C0_gen(void);
void sub_0036B0C0(void)
{
    uint32_t dev = D3D_DEV, count = GMEM32(g_esp + 4), flags = GMEM32(g_esp + 8), rects = GMEM32(g_esp + 12);
    uint32_t horizontal, vertical, token, *to;
    double sx = fog_float(dev + 0x95C), sy = fog_float(dev + 0x960), half = fog_float(0x00429354u);

    if (DIRECT_OFF(dev)) { sub_0036B0C0_gen(); return; }
    if (!count) {
        uint32_t x = round_guest((double)GMEM32(dev + 0xEE0) * sx + half);
        uint32_t y = round_guest((double)GMEM32(dev + 0xEE4) * sy + half);
        uint32_t w = round_guest((double)GMEM32(dev + 0xEE8) * sx + half);
        uint32_t h = round_guest((double)GMEM32(dev + 0xEEC) * sy + half);
        horizontal = (w << 16) | x; vertical = (h << 16) | y;
    } else if (count == 1 && !flags) {
        uint32_t x = round_guest((double)(int32_t)GMEM32(rects) * sx + half);
        uint32_t y = round_guest((double)(int32_t)GMEM32(rects + 4) * sy + half);
        uint32_t w = round_guest((double)(int32_t)GMEM32(rects + 8) * sx + half) - x;
        uint32_t h = round_guest((double)(int32_t)GMEM32(rects + 12) * sy + half) - y;
        horizontal = (w << 16) | x; vertical = (h << 16) | y;
    } else {
        horizontal = GMEM32(dev + 0x954) << 16; vertical = GMEM32(dev + 0x958) << 16;
    }
    to = direct_slot(2, &token);
    to[0] = horizontal; to[1] = vertical;
    direct_token(dev, 0x0036B0F0u, NV097_RESOT_DIRECT_CLIP, token);
    for (uint32_t i = 0; i < count * 4; i++) GMEM32(dev + 0x1B80 + i * 4) = GMEM32(rects + i * 4);
    GMEM32(dev + 0x1C00) = count;
    GMEM32(dev + 0x1C04) = flags;
    g_esp += 16;
}
/* sub_0036D990, ret: 0x0036DA03..0x0036DA57 pokes the GPU's microcode constants through
 * the clear registers; nothing models them, and the next clear rewrites those fields. */
extern void sub_0036D990_gen(void);
void sub_0036D990(void)
{
    uint32_t dev = D3D_DEV;
    if (DIRECT_OFF(dev)) { sub_0036D990_gen(); return; }
    GMEM32(dev + 0x2428) = (GMEM32(dev + 0x2428) & 0xFFFFFFF7u) | (GMEM32(0x0037B644u) ? 8u : 0u);
    GMEM32(dev + 0x242C) = (GMEM32(dev + 0x242C) & 0xE7EFFFFFu) | (GMEM32(0x0037B63Cu) ? 0x100000u : 0u) |
        (GMEM32(0x0037B640u) ? 0x8000000u : 0u);
    g_esp += 4;
}
/* sub_0036B810(count, rects, flags, colour, z, stencil), ret 0x18, Clear. The two jump
 * tables (0x0036BBB0, 0x0036BBD8) are read where the original reads them. */
extern void sub_0036B810_gen(void);
extern void sub_00371810(void);
void sub_0036B810(void)
{
    uint32_t dev = D3D_DEV, count = GMEM32(g_esp + 4), rects = GMEM32(g_esp + 8), flags = GMEM32(g_esp + 12);
    uint32_t colour = GMEM32(g_esp + 16), zbits = GMEM32(g_esp + 20), stencil = GMEM32(g_esp + 24);
    uint32_t target, zeta, format, restore = 0, depth = 0;
    int32_t left, top, right, bottom;
    uint32_t whole[4];

    if (DIRECT_OFF(dev)) { sub_0036B810_gen(); return; }
    zeta = GMEM32(dev + 0x1A08);
    target = GMEM32(dev + 0x1A04);
    format = guest_byte(target + 0xD);
    if (guest_byte(0x003791F0u + format) & 1u) {
        g_esp -= 4; GMEM32(g_esp) = zeta;
        g_esp -= 4; GMEM32(g_esp) = target;
        g_esp -= 4; GMEM32(g_esp) = 0x0036B849u;
        sub_00371810();
        restore = g_eax;
        direct_token(dev, 0x0036B86Au, NV097_RESOT_DIRECT_FORMAT, (restore & 0xFFFFFDFFu) | 0x100u);
    }
    if ((flags & 0xF0u) && format >= 3 && format - 3 <= 0x19) {
        uint32_t to = GMEM32(0x0036BBB0u + guest_byte(0x0036BBBCu + format - 3) * 4);
        if (to == 0x0036B89Eu)
            colour = ((((colour >> 3) & 0x1F0000u) | (colour & 0xFC00u)) >> 2 | (colour & 0xF8u)) >> 3;
        else if (to == 0x0036B8BBu)
            colour = ((((colour >> 3) & 0x1F0000u) | (colour & 0xF800u)) >> 3 | (colour & 0xF8u)) >> 3;
    }
    if (!zeta) {
        flags &= 0xFFFFFFFCu;
        if (!flags) { g_esp += 28; return; }
    }
    if (flags & 1u) {
        uint32_t to = GMEM32(0x0036BBD8u + (guest_byte(zeta + 0xD) - 0x2A) * 4);
        float z;
        memcpy(&z, &zbits, 4);
        if (to == 0x0036B90Du) {
            int32_t v = (int32_t)round_guest((double)z * fog_float(0x00429508u));
            depth = v < 0 ? 0 : v > 0xFFFF ? 0xFFFFu : (uint32_t)v;
        } else if (to == 0x0036B93Fu) {
            int32_t v = (int32_t)round_guest((double)z * fog_float(0x00418A78u));
            depth = (v < 0 ? 0 : v > 0xFFFFFF ? 0xFFFFFFu : (uint32_t)v) << 8;
        } else if ((to == 0x0036B971u || to == 0x0036B9A9u) && zbits != GMEM32(0x00429350u)) {
            uint32_t words[2];
            double wide;
            memcpy(words, (const void *)((uintptr_t)g_xbox_mem_offset + (to == 0x0036B971u ? 0x00418A70u : 0x00418A68u)), 8);
            memcpy(&wide, words, 8);
            wide *= (double)z;
            memcpy(words, &wide, 8);
            depth = to == 0x0036B971u ? ((words[1] >> 8) - 0x8000u) & 0xFFFFu
                                      : ((words[1] + 0xF8000000u) & 0xFFFFFFF0u) << 4;
        }
    }
    left = (int32_t)GMEM32(dev + 0xEE0); top = (int32_t)GMEM32(dev + 0xEE4);
    right = left + (int32_t)GMEM32(dev + 0xEE8); bottom = top + (int32_t)GMEM32(dev + 0xEEC);
    whole[0] = (uint32_t)left; whole[1] = (uint32_t)top; whole[2] = (uint32_t)right; whole[3] = (uint32_t)bottom;
    for (uint32_t i = 0; i < (count ? count : 1u); i++) {
        int32_t x0 = (int32_t)(count ? GMEM32(rects + i * 16) : whole[0]);
        int32_t y0 = (int32_t)(count ? GMEM32(rects + i * 16 + 4) : whole[1]);
        int32_t x1 = (int32_t)(count ? GMEM32(rects + i * 16 + 8) : whole[2]);
        int32_t y1 = (int32_t)(count ? GMEM32(rects + i * 16 + 12) : whole[3]);
        double sx = fog_float(dev + 0x95C), sy = fog_float(dev + 0x960), half = fog_float(0x00429354u);
        uint32_t token, *to;
        if (x0 < left) x0 = left;
        if (y0 < top) y0 = top;
        if (x1 > right) x1 = right;
        if (y1 > bottom) y1 = bottom;
        if (x0 >= x1 || y0 >= y1) continue;
        {
            uint32_t ax = round_guest(x0 * sx + half), bx = round_guest(x1 * sx + half);
            uint32_t ay = round_guest(y0 * sy + half), by = round_guest(y1 * sy + half);
            to = direct_slot(5, &token);
            to[0] = ((bx << 16) - 0x10000u) | ax;
            to[1] = ((by << 16) - 0x10000u) | ay;
            to[2] = depth | stencil;
            to[3] = colour;
            to[4] = flags;
            direct_token(dev, 0x0036BB0Du, NV097_RESOT_DIRECT_CLEAR, token);
        }
    }
    if (restore) direct_token(dev, 0x0036BB96u, NV097_RESOT_DIRECT_FORMAT, restore);
    g_esp += 28;                         /* ret 0x18 */
}

/* sub_0036EB00(ecx first register, edx source, count words), ret 4: 0x0036EB1A..0x0036EB47,
 * and 0x0036EB4A.. for whole packets of 16. */
extern void sub_0036EB00_gen(void);
void sub_0036EB00(void)
{
    uint32_t dev = D3D_DEV, first = g_ecx, from = g_edx, count = GMEM32(g_esp + 4), token, *to;
    if (DIRECT_OFF(dev) || !count) { sub_0036EB00_gen(); return; }
    to = direct_slot(count + 1, &token);
    to[0] = first;
    slot_copy(to + 1, from, count);
    direct_token(dev, 0x0036EB1Au, NV097_RESOT_DIRECT_CONSTANTS, token);
    g_esp += 8;
}

/* -- Vertex programs --
 *
 * RESOT_DIRECT_PROGRAMS=0 returns these to the captured form, for comparison. */
static int programs_typed(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RESOT_DIRECT_PROGRAMS"); on = !(e && *e == '0'); }
    return on;
}
extern void sub_0036E460(void);
extern void sub_0036E320(void);
/* 0x0036D740 takes the ring in edx and returns it: its callers each hold it open. */
static void viewport_captured(uint32_t dev, uint32_t ret)
{
    g_edx = ring_room(dev, ret); g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = ret;
    sub_0036D740();
    GMEM32(dev) = g_eax;
}
static void program_words_token(uint32_t dev, uint32_t ret, uint32_t slot, uint32_t from, uint32_t count)
{
    uint32_t token, *to = direct_slot(count + 1, &token);
    to[0] = slot;
    slot_copy(to + 1, from, count);
    direct_token(dev, ret, NV097_RESOT_DIRECT_PROGRAM, token);
}
/* A shader object's body at +0x114 is ring words already: packets of up to 32 slots of
 * 0x0B00 (log: 00800B00 first, 205 words for 200 of program). Only their payload is
 * program; loaded whole, the headers shifted it and left a program with no inputs. */
static int program_is_packets(uint32_t from, uint32_t count)
{
    for (uint32_t at = 0; at < count; ) {
        uint32_t w = GMEM32(from + at * 4), n = (w >> 18) & 0x7FFu;
        if ((w & 0xFFFC0003u & ~(0x7FFu << 18)) || (w & 0x1FFCu) != 0x0B00u || !n || at + 1 + n > count) return 0;
        at += 1 + n;
    }
    return 1;
}
static void program_packets_token(uint32_t dev, uint32_t ret, uint32_t slot, uint32_t from, uint32_t count)
{
    uint32_t token, *to = direct_slot(count + 1, &token), out = 1;
    to[0] = slot;
    for (uint32_t at = 0; at < count; ) {
        uint32_t n = (GMEM32(from + at * 4) >> 18) & 0x7FFu;
        at++;
        slot_copy(to + out, from + at * 4, n); out += n; at += n;
    }
    /* The slot is freed by its own size: only what was copied is program. */
    nv2a_direct_up_trim(token, out);
    direct_token(dev, ret, NV097_RESOT_DIRECT_PROGRAM, token);
}
/* sub_0036EC90(handle, slot), ret 8, LoadVertexShader. */
extern void sub_0036EC90_gen(void);
void sub_0036EC90(void)
{
    uint32_t dev = D3D_DEV, handle = GMEM32(g_esp + 4), slot = GMEM32(g_esp + 8), object = handle - 1;
    if (DIRECT_OFF(dev)) { sub_0036EC90_gen(); return; }
    /* reWW (perf): the program is read twice below and is rarely in the cache (console run 18: 0.7% of the title
     * thread, most of it waiting for the packet headers): ask for its first 1 KB at once. No loop: a loop would
     * change this function's shape and lose its recorded profile. */
#define PROG_PF(k) __builtin_prefetch((const uint8_t *)((uintptr_t)g_xbox_mem_offset + object + 0x114u + (k) * 64u))
    PROG_PF(0); PROG_PF(1); PROG_PF(2); PROG_PF(3); PROG_PF(4); PROG_PF(5); PROG_PF(6); PROG_PF(7);
    PROG_PF(8); PROG_PF(9); PROG_PF(10); PROG_PF(11); PROG_PF(12); PROG_PF(13); PROG_PF(14); PROG_PF(15);
#undef PROG_PF
    if (!programs_typed() || !program_is_packets(object + 0x114, GMEM32(object + 0xC))) {
        capture_begin(dev, 0x0036EC90u); sub_0036EC90_gen(); capture_end(dev, 0x0036EC90u); return;
    }
    if (!(GMEM32(dev + 8) & 0x10u)) {
        g_esp -= 4; GMEM32(g_esp) = slot;
        g_esp -= 4; GMEM32(g_esp) = object;
        g_esp -= 4; GMEM32(g_esp) = 0x0036ECB1u;
        sub_0036E460();
    }
    program_packets_token(dev, 0x0036ECBDu, slot, object + 0x114, GMEM32(object + 0xC));
    g_esp += 12;
}
/* sub_0036EEB0(words, count), ret 8. */
extern void sub_0036EEB0_gen(void);
void sub_0036EEB0(void)
{
    uint32_t dev = D3D_DEV;
    if (DIRECT_OFF(dev) || !GMEM32(g_esp + 8)) { sub_0036EEB0_gen(); return; }
    if (!programs_typed()) { capture_begin(dev, 0x0036EEB0u); sub_0036EEB0_gen(); capture_end(dev, 0x0036EEB0u); return; }
    program_words_token(dev, 0x0036EEC3u, 0, GMEM32(g_esp + 4), GMEM32(g_esp + 8));
    g_esp += 12;
}
/* sub_0036ECF0(handle, slot), ret 8, SelectVertexShader. */
extern void sub_0036ECF0_gen(void);
void sub_0036ECF0(void)
{
    uint32_t dev = D3D_DEV, handle = GMEM32(g_esp + 4), slot = GMEM32(g_esp + 8);
    if (DIRECT_OFF(dev)) { sub_0036ECF0_gen(); return; }
    if (!programs_typed()) { capture_begin(dev, 0x0036ECF0u); sub_0036ECF0_gen(); capture_end(dev, 0x0036ECF0u); return; }
    if (handle) {
        uint32_t was = GMEM32(GMEM32(dev + 0x794) + 4), object = handle - 1;
        GMEM32(dev + 0x794) = object;
        GMEM32(dev + 0x798) = handle;
        GMEM32(0x0037B1A8u) |= 0x70u;
        if ((GMEM32(object + 4) ^ was) & 0x13u) {
            GMEM32(0x0037B1A8u) |= 0x1000u;
            viewport_captured(dev, 0x0036ED48u);
            direct_token(dev, 0x0036ED3Fu, NV097_RESOT_DIRECT_MODE,
                0x80000000u | (6u << 8) | (GMEM32(object + 4) & 1u));
        }
    }
    direct_token(dev, 0x0036ED70u, NV097_RESOT_DIRECT_START, slot);
    GMEM32(dev + 0x79C) = slot;
    g_esp += 12;
}
/* sub_0036F000(handle), ret 4, SetVertexShader. 0x194C..0x1960 have no consumer. */
extern void sub_0036F000_gen(void);
void sub_0036F000(void)
{
    uint32_t dev = D3D_DEV, handle = GMEM32(g_esp + 4), shader, was, program, object, flags;

    if (DIRECT_OFF(dev)) { sub_0036F000_gen(); return; }
    if (!programs_typed()) { capture_begin(dev, 0x0036F000u); sub_0036F000_gen(); capture_end(dev, 0x0036F000u); return; }
    shader = GMEM32(dev + 0x794);
    was = GMEM32(shader + 4);
    program = GMEM32(shader + 0x10);
    if (handle & 1u) {
        object = handle - 1;
        if (guest_byte(handle + 3) & 0x10u) {
            g_esp -= 4; GMEM32(g_esp) = 0;
            g_esp -= 4; GMEM32(g_esp) = handle;
            g_esp -= 4; GMEM32(g_esp) = 0x0036F037u;
            sub_0036EC90();
            g_esp -= 4; GMEM32(g_esp) = 0;
            g_esp -= 4; GMEM32(g_esp) = handle;
            g_esp -= 4; GMEM32(g_esp) = 0x0036F03Eu;
            sub_0036ECF0();
            g_esp += 8;
            return;
        }
    } else {
        object = 0x0037DCC8u;
        g_esp -= 4; GMEM32(g_esp) = handle;
        g_esp -= 4; GMEM32(g_esp) = object;
        g_esp -= 4; GMEM32(g_esp) = 0x0036F052u;
        sub_0036E320();
    }
    GMEM32(0x0037B1A8u) |= 0x70u;
    if (program != GMEM32(object + 0x10)) GMEM32(0x0037B1A8u) |= 0x400u;
    if (was != GMEM32(object + 4)) GMEM32(0x0037B1A8u) |= 0x1600u;
    GMEM32(dev + 0x794) = object;
    GMEM32(dev + 0x798) = handle;
    GMEM32(dev + 0x79C) = 0;
    flags = GMEM32(object + 4);
    if (flags & 2u) {
        viewport_captured(dev, 0x0036F10Bu);
        direct_token(dev, 0x0036F0A7u, NV097_RESOT_DIRECT_START, 0);
        direct_token(dev, 0x0036F0A7u, NV097_RESOT_DIRECT_MODE, 0x80000000u | (6u << 8));
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x0036F131u;
        sub_0036EF10();
    } else if ((flags ^ was) & 0x12u) {
        direct_token(dev, 0x0036F0A7u, NV097_RESOT_DIRECT_MODE, 4u << 8);
        viewport_captured(dev, 0x0036F159u);
    }
    g_esp += 8;
}

/* -- Viewport -- */
static uint32_t float_bits(double v) { float f = (float)v; uint32_t b; memcpy(&b, &f, 4); return b; }
/* sub_0036D740, ecx device, edx ring, returns the ring. 0x0394 has no consumer; its depth
 * values are kept at device +0x1C08.. and +0x1C10.. as the original keeps them. */
extern void sub_0036D740_gen(void);
extern void sub_0036CC00(void);
void sub_0036D740(void)
{
    uint32_t dev = g_ecx, ring = g_edx, mask = guest_byte(dev + 0x1C18), token, *to, have = 0;
    uint32_t offset[4] = {0, 0, 0, 0}, scale[4] = {0, 0, 0, 0}, sent = 1;
    double range = fog_float(dev + 0x944) * fog_float(dev + 0x93C) * fog_float(dev + 0x948);

    if (DIRECT_OFF(dev)) { sub_0036D740_gen(); return; }
    if (GMEM32(GMEM32(dev + 0x794) + 4) & 0x12u) {
        uint32_t buffers = g_esp - 0x20;
        g_esp = buffers;
        g_esp -= 4; GMEM32(g_esp) = buffers + 0x10;
        g_esp -= 4; GMEM32(g_esp) = buffers;
        g_esp -= 4; GMEM32(g_esp) = 0x0036D768u;
        sub_0036CC00();
        for (uint32_t i = 0; i < 4; i++) { offset[i] = GMEM32(buffers + i * 4); scale[i] = GMEM32(buffers + 0x10 + i * 4); }
        g_esp = buffers + 0x20;
        sent = !(GMEM32(dev + 8) & 0x200u);
        have = 1;
        if (!(mask & 2u)) {
            if (GMEM32(0x0037B5ECu) == 2) {
                GMEM32(dev + 0x1C14) = GMEM32(dev + 0x948);
                GMEM32(dev + 0x1C10) = float_bits(range);
            } else {
                GMEM32(dev + 0x1C10) = 0;
                GMEM32(dev + 0x1C14) = GMEM32(dev + 0x948);
            }
        }
    } else {
        double x = (double)GMEM32(dev + 0xEE0) * fog_float(dev + 0x95C) + fog_float(dev + 0xEF8);
        double y = (double)GMEM32(dev + 0xEE4) * fog_float(dev + 0x960) + fog_float(dev + 0xEFC);
        if ((GMEM32(dev + 8) & 0x8000u) && GMEM32(0x0037B610u)) {
            x -= fog_float(0x00429354u);
            y -= fog_float(0x00429354u);
        }
        offset[0] = float_bits(x); offset[1] = float_bits(y);
        if (!(mask & 1u)) {
            if (GMEM32(0x0037B5ECu) == 2) {
                GMEM32(dev + 0x1C0C) = GMEM32(dev + 0x948);
                GMEM32(dev + 0x1C08) = float_bits(range);
            } else {
                GMEM32(dev + 0x1C08) = float_bits(fog_float(dev + 0xEF0) * fog_float(dev + 0x948));
                GMEM32(dev + 0x1C0C) = float_bits(fog_float(dev + 0xEF4) * fog_float(dev + 0x948));
            }
        }
    }
    if (sent) {
        to = direct_slot(9, &token);
        to[0] = have;
        for (uint32_t i = 0; i < 4; i++) { to[1 + i] = offset[i]; to[5 + i] = scale[i]; }
        GMEM32(ring) = 0x00040000u | NV097_RESOT_DIRECT_VIEWPORT;
        GMEM32(ring + 4) = token;
        ring += 8;
    }
    g_eax = ring;
    g_esp += 4;                          /* ret */
}
/* sub_0036EF10, ecx device, ret: the fixed-function vertex program's constants and body,
 * for shaders flagged so (0x0036EF19). Table by fog mode, 0x0036EF31..0x0036EF4F. */
extern void sub_0036EF10_gen(void);
void sub_0036EF10(void)
{
    uint32_t dev = g_ecx, table, words, token, *to;
    double z, k;

    if (DIRECT_OFF(dev)) { sub_0036EF10_gen(); return; }
    if (!programs_typed()) { capture_begin(dev, 0x0036EF10u); sub_0036EF10_gen(); capture_end(dev, 0x0036EF10u); return; }
    if (!(GMEM32(GMEM32(dev + 0x794) + 4) & 2u)) { g_esp += 4; return; }
    if (!GMEM32(0x0037B524u)) { table = 0x00379620u; words = 0x30; }
    else if (GMEM32(dev + 8) & 2u) { table = 0x00379570u; words = 0x2C; }
    else { table = 0x003794B0u; words = 0x30; }
    z = GMEM32(0x0037B5ECu) == 2 ? fog_float(dev + 0x948) * fog_float(dev + 0x944) : fog_float(0x00429344u);
    k = (GMEM32(dev + 8) & 0x8000u) && GMEM32(0x0037B610u) ? fog_float(0x00429354u) : fog_float(0x00429350u);
    to = direct_slot(9, &token);
    to[0] = 0;
    to[1] = GMEM32(dev + 0x95C);
    to[2] = GMEM32(dev + 0x960);
    to[3] = GMEM32(dev + 0x948);
    to[4] = float_bits(z);
    to[5] = float_bits(fog_float(dev + 0xEF8) - k);
    to[6] = float_bits(fog_float(dev + 0xEFC) - k);
    to[7] = 0;
    to[8] = 0;
    direct_token(dev, 0x0036EF5Du, NV097_RESOT_DIRECT_CONSTANTS, token);
    program_words_token(dev, 0x0036EF5Du, 0, table, words);
    g_esp += 4;                          /* ret */
}

/* -- Shader stages and fixed-function combiners -- */
/* 0x00373C54..0x00373CEF, a stage with no program: its texture's kind. */
static uint32_t stage_kind(uint32_t mode, uint32_t address, int checks_address)
{
    if ((int32_t)mode < 0) return 0;
    if (checks_address && address == 0x19) return 6;
    if (checks_address && address == 0x1A) return 7;
    if (mode & 4u) return 3;
    if ((mode & 0x40000000u) || (mode & 0xF0u) == 0x30u) return 2;
    return 1;
}
/* 0x00373DBA..0x00373E2E, a stage in a program that adapts to its texture. */
static uint32_t program_kind(uint32_t kind, uint32_t mode)
{
    if ((int32_t)mode < 0 && kind != 4 && kind != 5 && kind != 0xA && kind != 0x11) return 0;
    if (kind >= 1 && kind <= 3) {
        if (mode & 4u) return 3;
        return (mode & 0x40000000u) || (mode & 0xF0u) == 0x30u ? 2 : 1;
    }
    if (kind == 0xD || kind == 0xE) return mode & 4u ? 0xEu : 0xDu;
    return kind;
}
/* sub_00373C40(device), ret 4: SHADER_STAGE_PROGRAM. */
extern void sub_00373C40_gen(void);
void sub_00373C40(void)
{
    uint32_t dev = GMEM32(g_esp + 4), program;

    if (DIRECT_OFF(dev)) { sub_00373C40_gen(); return; }
    if (!GMEM32(dev + 0x784)) {
        program = stage_kind(GMEM32(dev + 0x18), GMEM32(0x0037B2E0u), 1) << 15 |
            stage_kind(GMEM32(dev + 0x14), GMEM32(0x0037B260u), 1) << 10 |
            stage_kind(GMEM32(dev + 0x10), GMEM32(0x0037B1E0u), 1) << 5 |
            stage_kind(GMEM32(dev + 0xC), 0, 0);
    } else {
        program = GMEM32(dev + 0x790);
        if (GMEM32(dev + 0x78C)) {
            program = program_kind((program >> 15) & 0x1Fu, GMEM32(dev + 0x18)) << 15 |
                program_kind((program >> 10) & 0x1Fu, GMEM32(dev + 0x14)) << 10 |
                program_kind((program >> 5) & 0x1Fu, GMEM32(dev + 0x10)) << 5 |
                program_kind(program & 0x1Fu, GMEM32(dev + 0xC));
        }
    }
    direct_token(dev, 0x00373FA9u, NV097_RESOT_DIRECT_STAGES, program);
    g_esp += 8;
}
/* sub_00378720(device, flags), ret 8, returns flags: compiles the stage states into
 * combiners, 1.3 KB of table-driven code kept as it is. Only its result moves: what it
 * wrote at 0x00378BFA.. is read back here, here on the title's thread, and leaves as
 * fields. The executor sees no method. 0x03B8 after them has no consumer. */
extern void sub_00378720_gen(void);
/* reWW (perf, console run 8: 1.2% of the title): the same stage states compile to the
 * same combiners, so the last results are kept by their inputs. Everything the routine
 * (and sub_00378680 under it) reads: its flags argument, device +8 (+0x784 is 0 here),
 * 0x0037B588 (first stage 0 or 3), 0x0037B54C, the four words at 0x0037C5D8, and
 * +0x30..+0x4C of the four stage blocks at 0x0037B1B0 (stride 0x80; the loop stops at
 * stage 4); 0x0037B658 bit 0x40 as well, which sub_00378680 may set. Everything it
 * leaves: device +8 (clears 0x10040, may set 0x10000), 0x0037B658 (bit 0x40), the 33 combiner words
 * (the token, as above), eax. Its stack temporaries are below esp when it returns.
 * A hit writes the same token at the ring's put, after the same room check as the
 * other tokens. RESOT_COMBINER_MEMO=0: always compiled. */
#define CMB_MEMO 256                     /* reT2T: was 64: 17 % of the calls found their place taken by another */
#define CMB_KEY 41
typedef struct { uint32_t key[CMB_KEY], used, dev8, f68, result, words[33]; } CmbMemo;
static CmbMemo s_cmb_memo[CMB_MEMO];
static uint64_t s_cmb_calls, s_cmb_hits;
static int cmb_memo_on(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("RESOT_COMBINER_MEMO"); on = !(e && *e == '0'); }
    return on;
}
static uint32_t cmb_key(uint32_t dev, uint32_t flags, uint32_t *k)
{
    uint32_t n = 0, h = 2166136261u;
    k[n++] = flags;
    k[n++] = GMEM32(dev + 8);
    k[n++] = GMEM32(0x0037B588u);
    k[n++] = GMEM32(0x0037B54Cu);
    k[n++] = GMEM32(0x0037B658u) & 0x40u;
    for (uint32_t i = 0; i < 4; i++) k[n++] = GMEM32(0x0037C5D8u + i * 4);
    for (uint32_t st = 0; st < 4; st++)
        for (uint32_t o = 0x30; o < 0x50; o += 4) k[n++] = GMEM32(0x0037B1B0u + st * 0x80 + o);
#if defined(__ARM_FEATURE_CRC32)
    {   /* reT2T: was a multiply a word, one after the other */
        uint32_t a = 0x9E3779B9u, b = 0x85EBCA6Bu;
        uint64_t x, y;
        for (uint32_t i = 0; i + 4 <= CMB_KEY; i += 4) { memcpy(&x, k + i, 8); memcpy(&y, k + i + 2, 8); a = __crc32cd(a, x); b = __crc32cd(b, y); }
        return __crc32cw(a, k[CMB_KEY - 1]) ^ b * 0x9E3779B1u;
    }
#endif
    for (uint32_t i = 0; i < CMB_KEY; i++) h = (h ^ k[i]) * 16777619u;
    return h ^ (h >> 15);
}
void sub_00378720(void)
{
    uint32_t dev = GMEM32(g_esp + 4), at, token, *to, result;
    uint32_t key[CMB_KEY], h = 0;
    CmbMemo *m = NULL;

    if (DIRECT_OFF(dev) || GMEM32(dev + 0x784) || s_capture_depth) { sub_00378720_gen(); return; }
    if (cmb_memo_on()) {
        s_cmb_calls++;
        h = cmb_key(dev, GMEM32(g_esp + 8), key);
        m = &s_cmb_memo[h % CMB_MEMO];
        if (m->used && !memcmp(m->key, key, sizeof key)) {
            uint32_t put = ring_room(dev, 0x00378BFAu);
            s_cmb_hits++;
            to = direct_slot(33, &token);
            memcpy(to, m->words, sizeof m->words);
            GMEM32(dev + 8) = (GMEM32(dev + 8) & ~0x00010040u) | m->dev8;
            GMEM32(0x0037B658u) |= m->f68;
            GMEM32(put) = 0x00040000u | NV097_RESOT_DIRECT_FIXED_COMBINER;
            GMEM32(put + 4) = token;
            GMEM32(dev) = put + 8;
            g_eax = m->result;
            g_esp += 12;                 /* ret 8 */
            return;
        }
    }
    capture_begin(dev, 0x00378720u);
    sub_00378720_gen();
    result = g_eax;
    at = s_capture_put;
    if (GMEM32(at) == 0x00041E60u && GMEM32(at + 8) == 0x00200AC0u && GMEM32(at + 0x2C) == 0x00201E40u &&
        GMEM32(at + 0x50) == 0x00200260u && GMEM32(at + 0x74) == 0x00200AA0u &&
        xbox_Nv2aKickTotal() == s_capture_kicks) {
        s_capture_depth--;
        to = direct_slot(33, &token);
        to[0] = GMEM32(at + 4);
        for (uint32_t i = 0; i < 8; i++) {
            to[1 + i] = GMEM32(at + 0xC + i * 4);
            to[9 + i] = GMEM32(at + 0x30 + i * 4);
            to[17 + i] = GMEM32(at + 0x54 + i * 4);
            to[25 + i] = GMEM32(at + 0x78 + i * 4);
        }
        if (m) {                         /* keep it */
            memcpy(m->key, key, sizeof key);
            memcpy(m->words, to, sizeof m->words);
            m->dev8 = GMEM32(dev + 8) & 0x00010040u;   /* it clears both, may set 0x10000 */
            m->f68 = GMEM32(0x0037B658u) & 0x40u & ~key[4];
            m->result = result;
            m->used = 1;
        }
        GMEM32(at) = 0x00040000u | NV097_RESOT_DIRECT_FIXED_COMBINER;
        GMEM32(at + 4) = token;
        GMEM32(dev) = at + 8;
    } else {
        capture_end(dev, 0x00378720u);
    }
    g_eax = result;
    static uint64_t s_cmb_last;
    if (s_cmb_calls && GetTickCount64() - s_cmb_last >= 5000 && (s_cmb_last = GetTickCount64()))
        fprintf(stderr, "[DIRECT] combiner memo: %llu of %llu compiles reused\n",
            (unsigned long long)s_cmb_hits, (unsigned long long)s_cmb_calls);
}

/* sub_0036DA60, ecx device, edx passed on, ret: the surface scale from the render target.
 * Stores as 0x0036DC1E..0x0036DD1E; 0x0380 and 0x1D7C have no consumer. */
extern void sub_0036DA60_gen(void);
extern void sub_0036A9D0(void);
static uint32_t surface_width(uint32_t s)
{
    uint32_t size = GMEM32(s + 0x10);
    return size ? (size & 0xFFFu) + 1 : 1u << ((GMEM32(s + 0xC) >> 20) & 0xF);
}
static uint32_t surface_height(uint32_t s)
{
    uint32_t size = GMEM32(s + 0x10);
    return size ? ((size >> 12) & 0xFFFu) + 1 : 1u << (guest_byte(s + 0xF) & 0xF);
}
void sub_0036DA60(void)
{
    uint32_t dev = g_ecx, arg = g_edx, target, antialias, width, height, format;
    double sx, sy, smallest, half = fog_float(0x00429354u);

    if (DIRECT_OFF(dev)) { sub_0036DA60_gen(); return; }
    target = GMEM32(dev + 0x1A04);
    if (target == GMEM32(dev + 0x1A14)) {
        uint32_t from = GMEM32(dev + 0x1A18), limit;
        antialias = GMEM32(0x0037B618u);
        sx = fog_float(dev + 0x96C);
        sy = fog_float(dev + 0x970);
        width = round_guest((double)surface_width(from) * sx + half);
        height = round_guest((double)surface_height(from) * sy + half);
        limit = surface_width(target);
        if (width >= limit) width = limit;
        limit = surface_height(target);
        if (height >= limit) height = limit;
    } else {
        antialias = GMEM32(0x0037B61Cu);
        sx = sy = fog_float(0x00429344u);
        sx = 1.0;
        width = surface_width(target);
        height = surface_height(target);
    }
    format = GMEM32(dev + 0x1A0C);
    GMEM32(dev + 8) &= 0xFFFF7FFFu;
    if (antialias && !(format & 0x200u)) {
        sx *= half;
        GMEM32(dev + 8) |= 0x8000u;
        width = (width + 1) >> 1;
        if (antialias == 2) {
            sy *= half;
            height = (height + 1) >> 1;
            format |= 0x2000u;
        } else {
            format |= 0x1000u;
        }
    }
    GMEM32(dev + 0x960) = float_bits(sy);
    GMEM32(dev + 0x95C) = float_bits(sx);
    GMEM32(dev + 0x954) = width;
    GMEM32(dev + 0x958) = height;
    smallest = sx < sy ? sx : sy;
    direct_token(dev, 0x0036DCB4u, NV097_RESOT_DIRECT_FORMAT, format);
    if (float_bits(smallest) != GMEM32(dev + 0x964)) {
        GMEM32(dev + 0x964) = float_bits(smallest);
        GMEM32(dev + 0x968) = GMEM32(0x00379378u + round_guest(smallest + smallest + half) * 4);
        GMEM32(0x0037B1A8u) |= 0x10Fu;
    }
    if (GMEM32(GMEM32(dev + 0x794) + 4) & 2u) {
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x0036DDA3u;
        sub_0036EF10();
    }
    g_esp -= 4; GMEM32(g_esp) = arg;
    g_esp -= 4; GMEM32(g_esp) = 0x0036DDADu;
    sub_0036A9D0();
    g_esp += 4;                          /* ret */
}

/* sub_0036ED90(mode), ret 4: the lighting set-up. Only the constants at register 0x3C
 * (0x00379480, 12 words) have a consumer: the matrices 0x0840.. through 0x0036FBA0 and
 * 0x09D0, 0x0A50 do not. */
extern void sub_0036ED90_gen(void);
void sub_0036ED90(void)
{
    uint32_t dev = D3D_DEV, mode = GMEM32(g_esp + 4), token, *to;

    if (DIRECT_OFF(dev)) { sub_0036ED90_gen(); return; }
    if (mode & 0x10u) GMEM32(dev + 8) |= 0x200u;
    else GMEM32(dev + 8) &= 0xFFFFFDFFu;
    mode &= 0xFFFFFFEFu;
    GMEM32(dev + 0x1928) = mode;
    if (!mode) {
        GMEM32(0x0037B1A8u) |= 0x1600u;
        to = direct_slot(13, &token);
        to[0] = 0x3C;
        for (uint32_t i = 0; i < 12; i++) to[1 + i] = GMEM32(0x00379480u + i * 4);
        direct_token(dev, 0x0036EDD8u, NV097_RESOT_DIRECT_CONSTANTS, token);
    }
    g_esp += 8;
}
/* sub_00375EE0, ret: immediate mode's end, flags and fence as 0x00375F05..0x00375F1B. */
extern void sub_00375EE0_gen(void);
void sub_00375EE0(void)
{
    uint32_t dev = D3D_DEV, flags;

    if (DIRECT_OFF(dev)) { sub_00375EE0_gen(); return; }
    if (s_list.open) list_send(dev, 0x00375EF3u, 1);
    else direct_token(dev, 0x00375EF3u, NV097_RESOT_DIRECT_END, 0);
    flags = GMEM32(dev + 8);
    GMEM32(dev + 8) = flags & 0xFFFFE7FFu;
    if (flags & 0x1000u) {
        g_esp -= 4; GMEM32(g_esp) = 1;
        g_esp -= 4; GMEM32(g_esp) = 0x00375F20u;
        sub_00370080();
    }
    g_esp += 4;
}
/* sub_0036C840, esi device, ret: rotates the swap chain's surfaces and flips. NOP and 0x0110
 * go; the NOP's parameter is never 5, which is all the runtime reads there. */
extern void sub_0036C840_gen(void);
void sub_0036C840(void)
{
    uint32_t dev = g_esi, last, prev, first_addr, first_size;

    if (DIRECT_OFF(dev)) { sub_0036C840_gen(); return; }
    last = GMEM32(dev + 0x1A10);
    prev = GMEM32(dev + 0x1A10 + last * 4);
    first_addr = GMEM32(prev + 4);
    first_size = GMEM32(prev + 8);
    for (uint32_t i = last - 1; i; i--) {
        uint32_t next = GMEM32(dev + 0x1A10 + i * 4);
        GMEM32(prev + 4) = GMEM32(next + 4);
        GMEM32(prev + 8) = GMEM32(next + 8);
        prev = next;
    }
    GMEM32(prev + 4) = first_addr;
    GMEM32(prev + 8) = first_size;
    if (nv2a_direct_flip_behind()) {     /* submit up to the previous flip first */
        g_ecx = dev;
        g_esp -= 4; GMEM32(g_esp) = 0x0036C893u;
        sub_0036FF60();
    }
    nv2a_direct_flip_wait();             /* at most RESOT_FLIP_AHEAD flips ahead */
    if (GMEM32(dev + 0x1A04) == GMEM32(dev + 0x1A14) || GMEM32(0x0037B5ACu) == 0x80000000u) {
        direct_token(dev, 0x0036C893u, NV097_RESOT_DIRECT_FLIP, 1);
    } else {
        GMEM32(dev + 8) |= 0x100u;
        direct_token(dev, 0x0036C893u, NV097_RESOT_DIRECT_FLIP, 0);
    }
    direct_token(dev, 0x0036C893u, NV097_RESOT_DIRECT_COLOR, GMEM32(GMEM32(dev + 0x1A14) + 4));
    /* The frame's last commands go to the executor now: D3D kicked them only at its
     * next KickOff, so at the next flip the executor had only just received this one,
     * and title and executor ran frame by frame in series (a view of 84 draws: about
     * 780 fps at first, 300 once the flip limit waited every frame, 2026-11-02). */
    g_ecx = dev;
    g_esp -= 4; GMEM32(g_esp) = 0x0036C893u;
    sub_0036FF60();
    g_esp += 4;
}
