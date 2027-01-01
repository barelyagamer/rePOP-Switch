/* rePOP native guest maths: the calculation routines of the title thread, written for the Switch's processor instead of lifted instruction by instruction.
 * From reT2T's native_math.c (2026-12-29; before that reWW's), addresses translated by devdata/tools/sot/t2s.py: the same machine code in both games
 * (devdata/tools/sot/fuzzy.py -s). Every routine gives the lifted one's guest memory and registers bit for bit: devdata/tools/sot/nmath/run.sh runs old
 * and new on the same random inputs. Whatever is not the common case runs the lifted body. RESOT_NATIVE_MATH=0: always lifted.
 * This file touches guest registers: it must stay in CMake's RESOT_PIN_FILES. */
#include <arm_neon.h>
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#define RESOT_TLS __thread
#ifndef RESOT_REGS_PINNED
extern RESOT_TLS uint32_t g_eax, g_ecx, g_edx, g_ebx, g_esp, g_esi, g_edi;
#endif
extern ptrdiff_t g_xbox_mem_offset;
#ifdef RESOT_REGS_PINNED
#define g_xbox_mem_offset ((ptrdiff_t)g_pin_membase)
#endif
extern RESOT_TLS uint16_t g_fp_control_word;
#define GP(va)  ((uint8_t *)((uintptr_t)g_xbox_mem_offset + (uint32_t)(va)))
#define G32(va) (*(uint32_t *)GP(va))
#define G8(va)  (*GP(va))
#define G16(va) ((uint32_t)*(u16a *)GP(va))
typedef uint32_t __attribute__((may_alias)) u32a;
typedef uint16_t __attribute__((may_alias)) u16a;
#undef G32
#define G32(va) (*(u32a *)GP(va))

extern void sub_0035244B_gen(void);
extern void sub_000E0EF0_gen(void);
extern void sub_00034D80_gen(void);

/* The list look-ahead's place in each list (prefetch_rules.txt, localize_regs.py: resot_walk_*). */
struct { uint32_t node, k, item[16]; } g_resot_walk[4];

volatile int g_resot_native_math = -1;
static __attribute__((noinline, cold)) int native_math_init(void)
{
    const char *e = getenv("RESOT_NATIVE_MATH");
    return g_resot_native_math = !(e && *e == '0');
}
static inline int native_math(void)
{
    int v = g_resot_native_math;
    return __builtin_expect(v < 0, 0) ? native_math_init() : v;
}

typedef struct { float32x4_t r[4]; } Mat;

static inline __attribute__((always_inline)) float32x4_t ld4(uint32_t va) { return vreinterpretq_f32_u8(vld1q_u8(GP(va))); }
static inline __attribute__((always_inline)) void st4(uint32_t va, float32x4_t v) { vst1q_u8(GP(va), vreinterpretq_u8_f32(v)); }
static inline __attribute__((always_inline)) Mat mat_load(uint32_t va)
{
    Mat m;
    m.r[0] = ld4(va); m.r[1] = ld4(va + 0x10u); m.r[2] = ld4(va + 0x20u); m.r[3] = ld4(va + 0x30u);
    return m;
}
static inline __attribute__((always_inline)) void mat_store(uint32_t va, const Mat *m)
{
    st4(va, m->r[0]); st4(va + 0x10u, m->r[1]); st4(va + 0x20u, m->r[2]); st4(va + 0x30u, m->r[3]);
}
/* a.x * b0 + a.y * b1 + a.z * b2 + a.w * b3, added in that order, never fused (-ffp-contract=off) */
static inline __attribute__((always_inline)) float32x4_t mat_row(float32x4_t a, const Mat *b)
{
    float32x4_t v = vaddq_f32(vmulq_laneq_f32(b->r[0], a, 0), vmulq_laneq_f32(b->r[1], a, 1));
    v = vaddq_f32(v, vmulq_laneq_f32(b->r[2], a, 2));
    return vaddq_f32(v, vmulq_laneq_f32(b->r[3], a, 3));
}
static inline __attribute__((always_inline)) Mat mat_mul(const Mat *a, const Mat *b)
{
    Mat m;
    m.r[0] = mat_row(a->r[0], b); m.r[1] = mat_row(a->r[1], b);
    m.r[2] = mat_row(a->r[2], b); m.r[3] = mat_row(a->r[3], b);
    return m;
}

/* The transform's last column must read 0, 0, 0, 1 (0x000E0F1A writes it into both operands). */
static inline __attribute__((always_inline)) void mat_last_column(uint32_t va, Mat *m, uint32_t one)
{
    if (__builtin_expect((G32(va + 0xCu) | G32(va + 0x1Cu) | G32(va + 0x2Cu) | (G32(va + 0x3Cu) ^ one)) != 0, 0)) {
        G32(va + 0xCu) = 0; G32(va + 0x1Cu) = 0; G32(va + 0x2Cu) = 0; G32(va + 0x3Cu) = one;
        m->r[0] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[0]), 3));
        m->r[1] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[1]), 3));
        m->r[2] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[2]), 3));
        m->r[3] = vreinterpretq_f32_u32(vsetq_lane_u32(one, vreinterpretq_u32_f32(m->r[3]), 3));
    }
}
/* 0x000E1037: flag 4 from either operand; flag 2 when the translation is not 0, 0, 0. */
static inline __attribute__((always_inline)) uint32_t mat_flags(uint32_t operands, float32x4_t row3)
{
    uint64x2_t t = vreinterpretq_u64_u32(vshlq_n_u32(vreinterpretq_u32_f32(row3), 1));
    uint32_t moved = (vgetq_lane_u64(t, 0) | (uint32_t)vgetq_lane_u64(t, 1)) != 0;
    return (operands & 4u) | (moved << 1);
}

/* out = a * b for two transforms (4x4 floats, flags at +40h: 8 = scale kept in the last column,
 * 4 = passed on, 2 = has a translation). eax = out, a and b on the stack, plain ret. */
void sub_000E0EF0(void)
{
    uint32_t esp = g_esp, out = g_eax, a, b, fl, one, tx;
    Mat ma, mb, m;
    if (!native_math()) { sub_000E0EF0_gen(); return; }
    a = G32(esp + 4u);
    b = G32(esp + 8u);
    G32(out + 0x40u) = 0;                       /* first: out may be a or b */
    __builtin_prefetch(GP(out + 0x100u), 1);    /* the next ones are often stored right behind */
    fl = (uint32_t)G8(a + 0x40u) | G8(b + 0x40u);
    if (__builtin_expect(fl & 8u, 0)) { sub_000E0EF0_gen(); return; }
    one = G32(0x429344u);
    ma = mat_load(a);
    mat_last_column(a, &ma, one);
    mb = mat_load(b);
    mat_last_column(b, &mb, one);
    m = mat_mul(&ma, &mb);
    mat_store(out, &m);
    fl = mat_flags(fl, m.r[3]);
    G32(out + 0x40u) = fl;
    tx = vgetq_lane_u32(vreinterpretq_u32_f32(m.r[3]), 0);
    g_ecx = tx;
    g_eax = (fl & 2u) ? fl : 0x7FFFFFFFu;
    g_esp = esp + 4u;
}

/* World transform of a node (0x00034D80, cdecl: node, out, with_root): out = identity, then times
 * the local matrix of each ancestor link ([node+14h]+8: +4 parent, +10h matrix) while the node
 * has flag 400000h and a parent, then times the last node's own matrix [node+0Ch]. The lifted
 * loop copies out to its stack before each combine; here the product stays in registers and out
 * is stored after every step (the links are re-read from memory as before). */
static inline __attribute__((always_inline)) int chain_step(uint32_t out, Mat *m, uint32_t *fl, uint32_t b, uint32_t one, uint32_t tmp)
{
    uint32_t f;
    Mat mb, r;
    if (__builtin_expect((uint32_t)(b - out + 0x4Fu) < 0x9Fu, 0))
        return 0;                               /* overlaps out */
    f = *fl | G8(b + 0x40u);
    if (__builtin_expect(f & 8u, 0))
        return 0;
    mb = mat_load(b);
    mat_last_column(b, &mb, one);
    /* the copy's own last column */
    m->r[0] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[0]), 3));
    m->r[1] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[1]), 3));
    m->r[2] = vreinterpretq_f32_u32(vsetq_lane_u32(0, vreinterpretq_u32_f32(m->r[2]), 3));
    m->r[3] = vreinterpretq_f32_u32(vsetq_lane_u32(one, vreinterpretq_u32_f32(m->r[3]), 3));
    r = mat_mul(m, &mb);
    *m = r;
    *fl = mat_flags(f, r.r[3]);
    mat_store(out, &r);
    G32(out + 0x40u) = *fl;
    g_eax = (*fl & 2u) ? *fl : 0x7FFFFFFFu;     /* as 0x000E0EF0 leaves them; edx = the lifted copy */
    g_ecx = vgetq_lane_u32(vreinterpretq_u32_f32(r.r[3]), 0);
    g_edx = tmp;
    return 1;
}
/* One combine by the lifted body, on the stack frame the lifted 0x00034D80 would have. */
static __attribute__((noinline, cold)) void chain_step_lifted(uint32_t out, Mat *m, uint32_t *fl, uint32_t b, uint32_t tmp)
{
    uint32_t sp = tmp - 0x10u, i;
    for (i = 0; i < 0x50u; i += 4u) G32(tmp + i) = G32(out + i);
    G32(sp - 4u) = b;
    G32(sp - 8u) = tmp;
    g_esp = sp - 12u;
    g_eax = out;
    g_edx = tmp;
    sub_000E0EF0_gen();
    *m = mat_load(out);
    *fl = G32(out + 0x40u);
}
void sub_00034D80(void)
{
    uint32_t esp = g_esp, node, out, link, parent, one, fl, tmp, root;
    Mat m;
    if (!native_math()) { sub_00034D80_gen(); return; }
    node = G32(esp + 4u);
    out = G32(esp + 8u);
    if (!(G32(node) & 0x400000u) || !(link = G32(node + 0x14u)) || !(link = G32(link + 8u)) || !G32(link + 4u)) {
        sub_00034D80_gen();                     /* nothing to do: its registers */
        return;
    }
    one = G32(0x429344u);
    /* 0x00021D30: identity, flags 4..32 cleared */
    m.r[0] = vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 0);
    m.r[1] = vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 1);
    m.r[2] = vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 2);
    m.r[3] = vsetq_lane_f32(1.0f, vdupq_n_f32(0.0f), 3);
    fl = G32(out + 0x40u) & 0xFFFFFFC3u;
    tmp = ((esp - 4u) & 0xFFFFFFF0u) - 0x50u;   /* where the lifted frame keeps its copy */
    mat_store(out, &m);
    G32(out + 0x40u) = fl;
    while (G32(node) & 0x400000u) {
        link = G32(G32(node + 0x14u) + 8u);
        parent = G32(link + 4u);
        if (!parent) {
            g_ecx = link;
            break;
        }
        {   /* ask for this matrix and the parent's before the arithmetic (the lifted loop's look-ahead rule) */
            uint32_t up;
            __builtin_prefetch(GP(link + 0x10u));
            __builtin_prefetch(GP(link + 0x50u));
            up = G32(parent + 0x14u);
            up = up - 0x10000u < 0x3FEFFF0u ? G32(up + 8u) : 0u;
            __builtin_prefetch(GP(up + 0x10u));
            __builtin_prefetch(GP(up + 0x50u));
        }
        if (!chain_step(out, &m, &fl, link + 0x10u, one, tmp))
            chain_step_lifted(out, &m, &fl, link + 0x10u, tmp);
        node = parent;
    }
    root = G32(esp + 12u);
    g_eax = root;
    if (root) {
        root = G32(node + 0xCu);
        if (!chain_step(out, &m, &fl, root, one, tmp))
            chain_step_lifted(out, &m, &fl, root, tmp);
    }
    g_esp = esp + 4u;
}

/* The same at more than 24 bits (control word & 0x300): what T2T runs at. The lifted stack is a plain double
 * there and a store rounds it to float, so these are its very operations (devdata/tools/ret2t/nmath/x87d.py
 * wrote them), infinities and tiny numbers included: nothing to test but 1 / det (0x003496CC, _finite). */
static void inverse_wide(uint32_t esp)
{
    uint32_t out = G32(esp + 4u), det = G32(esp + 8u), in = G32(esp + 12u);
    float o[16], m[16];
    memcpy(m, GP(in), 64);
    {
    const double d0 = m[0], d1 = m[1], d2 = m[2], d3 = m[3], d4 = m[4], d5 = m[5], d6 = m[6], d7 = m[7],
                 d8 = m[8], d9 = m[9], d10 = m[10], d11 = m[11], d12 = m[12], d13 = m[13], d14 = m[14], d15 = m[15];
    double t1 = d5 * d0; double t2 = d4 * d1; double t3 = t1 - t2; float f4 = (float)t3; double t5 = d9 * d0;
    double t6 = d8 * d1; double t7 = t5 - t6; float f8 = (float)t7; double t9 = d13 * d0; double t10 = d12 * d1;
    double t11 = t9 - t10; float f12 = (float)t11; double t13 = d9 * d4; double t14 = d8 * d5;
    double t15 = t13 - t14; float f16 = (float)t15; double t17 = d13 * d4; double t18 = d12 * d5;
    double t19 = t17 - t18; float f20 = (float)t19; double t21 = d13 * d8; double t22 = d12 * d9;
    double t23 = t21 - t22; float f24 = (float)t23; double t25 = d2 * (double)f16; double t26 = d6 * (double)f8;
    double t27 = t25 - t26; double t28 = d10 * (double)f4; double t29 = t27 + t28; float f30 = (float)t29;
    double t31 = d6 * (double)f12; double t32 = d14 * (double)f4; double t33 = t31 - t32;
    double t34 = d2 * (double)f20; double t35 = t33 - t34; float f36 = (float)t35; double t37 = d2 * (double)f24;
    double t38 = d10 * (double)f12; double t39 = t37 - t38; double t40 = d14 * (double)f8; double t41 = t39 + t40;
    float f42 = (float)t41; double t43 = d10 * (double)f20; double t44 = d14 * (double)f16; double t45 = t43 - t44;
    double t46 = d6 * (double)f24; double t47 = t45 - t46; float f48 = (float)t47; double t49 = (double)f8 * d7;
    double t50 = (double)f4 * d11; double t51 = t49 - t50; double t52 = (double)f16 * d3; double t53 = t51 - t52;
    float f54 = (float)t53; double t55 = (double)f20 * d3; double t56 = (double)f12 * d7; double t57 = t55 - t56;
    double t58 = (double)f4 * d15; double t59 = t57 + t58; float f60 = (float)t59; double t61 = (double)f12 * d11;
    double t62 = (double)f8 * d15; double t63 = t61 - t62; double t64 = (double)f24 * d3; double t65 = t63 - t64;
    float f66 = (float)t65; double t67 = (double)f24 * d7; double t68 = (double)f20 * d11; double t69 = t67 - t68;
    double t70 = (double)f16 * d15; double t71 = t69 + t70; float f72 = (float)t71; double t73 = d2 * d7;
    double t74 = d6 * d3; double t75 = t73 - t74; float f76 = (float)t75; double t77 = d2 * d11;
    double t78 = d10 * d3; double t79 = t77 - t78; float f80 = (float)t79; double t81 = d2 * d15;
    double t82 = d14 * d3; double t83 = t81 - t82; double t84 = d6 * d11; double t85 = d10 * d7;
    double t86 = t84 - t85; double t87 = d6 * d15; double t88 = d14 * d7; double t89 = t87 - t88;
    double t90 = d10 * d15; double t91 = d14 * d11; double t92 = t90 - t91; double t93 = (double)f80 * d5;
    double t94 = (double)f76 * d9; double t95 = t93 - t94; double t96 = t86 * d1; double t97 = t95 - t96;
    float f98 = (float)t97; double t99 = t89 * d1; double t100 = t83 * d5; double t101 = t99 - t100;
    double t102 = (double)f76 * d13; double t103 = t101 + t102; float f104 = (float)t103; double t105 = t83 * d9;
    double t106 = (double)f80 * d13; double t107 = t105 - t106; double t108 = t92 * d1; double t109 = t107 - t108;
    float f110 = (float)t109; double t111 = t92 * d5; double t112 = t89 * d9; double t113 = t111 - t112;
    double t114 = t86 * d13; double t115 = t113 + t114; float f116 = (float)t115; double t117 = t86 * d0;
    double t118 = (double)f80 * d4; double t119 = t117 - t118; double t120 = (double)f76 * d8;
    double t121 = t119 + t120; float f122 = (float)t121; double t123 = t83 * d4; double t124 = (double)f76 * d12;
    double t125 = t123 - t124; double t126 = t89 * d0; double t127 = t125 - t126; float f128 = (float)t127;
    double t129 = d0 * t92; double t130 = t83 * d8; double t131 = t129 - t130; double t132 = (double)f80 * d12;
    double t133 = t131 + t132; float f134 = (float)t133; double t135 = t89 * d8; double t136 = t86 * d12;
    double t137 = t135 - t136; double t138 = t92 * d4; double t139 = t137 - t138; float f140 = (float)t139;
    double t141 = (double)f98 * d12; double t142 = (double)f104 * d8; double t143 = t141 + t142;
    double t144 = (double)f110 * d4; double t145 = t143 + t144; double t146 = (double)f116 * d0;
    double t147 = t145 + t146; float f148 = (float)t147; double t149 = 1.0 / t147; float f150 = (float)t149;
    double t151 = (double)f116 * (double)f150; float f152 = (float)t151; double t153 = (double)f110 * (double)f150;
    float f154 = (float)t153; double t155 = (double)f104 * (double)f150; float f156 = (float)t155;
    double t157 = (double)f98 * (double)f150; float f158 = (float)t157; double t159 = (double)f140 * (double)f150;
    float f160 = (float)t159; double t161 = (double)f134 * (double)f150; float f162 = (float)t161;
    double t163 = (double)f128 * (double)f150; float f164 = (float)t163; double t165 = (double)f122 * (double)f150;
    float f166 = (float)t165; double t167 = (double)f72 * (double)f150; float f168 = (float)t167;
    double t169 = (double)f66 * (double)f150; float f170 = (float)t169; double t171 = (double)f60 * (double)f150;
    float f172 = (float)t171; double t173 = (double)f54 * (double)f150; float f174 = (float)t173;
    double t175 = (double)f48 * (double)f150; float f176 = (float)t175; double t177 = (double)f42 * (double)f150;
    float f178 = (float)t177; double t179 = (double)f36 * (double)f150; float f180 = (float)t179;
    double t181 = (double)f30 * (double)f150; float f182 = (float)t181;
    o[0] = f152; o[1] = f154; o[2] = f156; o[3] = f158; o[4] = f160; o[5] = f162; o[6] = f164; o[7] = f166;
    o[8] = f168; o[9] = f170; o[10] = f172; o[11] = f174; o[12] = f176; o[13] = f178; o[14] = f180; o[15] = f182;
    if (det) memcpy(GP(det), &f148, 4);
    {
        double d = f150;                        /* 0x003496CC got it as a double: its high word stays in ecx */
        uint64_t bits;
        uint32_t inv;
        memcpy(&bits, &d, 8);
        memcpy(&inv, &f150, 4);
        g_ecx = (uint32_t)(bits >> 32);
        g_esp = esp + 16u;
        if ((inv & 0x7F800000u) == 0x7F800000u) { g_eax = 0; return; }      /* no inverse: out stays as it was */
    }
    memcpy(GP(out), o, 64);
    g_eax = out;
    }
}

/* D3DXMatrixInverse(out, det or 0, in), ret 12. The lifted body is 370 x87 instructions; at the
 * Xbox's 24-bit precision each one is the float operation below (devdata/tools/nmath/x87ssa.py
 * wrote them from the lifted code). x87 keeps a wider exponent than float: when any result
 * underflowed, overflowed, divided by zero or was not a number, FPSR says so and the lifted body
 * runs instead, before anything was written. */
void sub_0035244B(void)
{
    uint32_t esp = g_esp, out, det;
    float m[16], o[16];
    uint64_t fpsr;
    if (!native_math()) { sub_0035244B_gen(); return; }
    if (g_fp_control_word & 0x300u) { inverse_wide(esp); return; }
    out = G32(esp + 4u);
    det = G32(esp + 8u);
    memcpy(m, GP(G32(esp + 12u)), 64);
    {
    float in0 = m[0];
    __asm__ __volatile__("msr fpsr, xzr" : "+w"(in0) : : "memory");
    m[0] = in0;
    }
    __asm__ __volatile__("" : "+m"(m));
    {
    float t1 = m[5] * m[0]; float t2 = m[4] * m[1]; float t3 = t1 - t2; float t4 = m[9] * m[0];
    float t5 = m[8] * m[1]; float t6 = t4 - t5; float t7 = m[13] * m[0]; float t8 = m[12] * m[1];
    float t9 = t7 - t8; float t10 = m[9] * m[4]; float t11 = m[8] * m[5]; float t12 = t10 - t11;
    float t13 = m[13] * m[4]; float t14 = m[12] * m[5]; float t15 = t13 - t14; float t16 = m[13] * m[8];
    float t17 = m[12] * m[9]; float t18 = t16 - t17; float t19 = m[2] * t12; float t20 = m[6] * t6;
    float t21 = t19 - t20; float t22 = m[10] * t3; float t23 = t21 + t22; float t24 = m[6] * t9;
    float t25 = m[14] * t3; float t26 = t24 - t25; float t27 = m[2] * t15; float t28 = t26 - t27;
    float t29 = m[2] * t18; float t30 = m[10] * t9; float t31 = t29 - t30; float t32 = m[14] * t6;
    float t33 = t31 + t32; float t34 = m[10] * t15; float t35 = m[14] * t12; float t36 = t34 - t35;
    float t37 = m[6] * t18; float t38 = t36 - t37; float t39 = t6 * m[7]; float t40 = t3 * m[11];
    float t41 = t39 - t40; float t42 = t12 * m[3]; float t43 = t41 - t42; float t44 = t15 * m[3];
    float t45 = t9 * m[7]; float t46 = t44 - t45; float t47 = t3 * m[15]; float t48 = t46 + t47;
    float t49 = t9 * m[11]; float t50 = t6 * m[15]; float t51 = t49 - t50; float t52 = t18 * m[3];
    float t53 = t51 - t52; float t54 = t18 * m[7]; float t55 = t15 * m[11]; float t56 = t54 - t55;
    float t57 = t12 * m[15]; float t58 = t56 + t57; float t59 = m[2] * m[7]; float t60 = m[6] * m[3];
    float t61 = t59 - t60; float t62 = m[2] * m[11]; float t63 = m[10] * m[3]; float t64 = t62 - t63;
    float t65 = m[2] * m[15]; float t66 = m[14] * m[3]; float t67 = t65 - t66; float t68 = m[6] * m[11];
    float t69 = m[10] * m[7]; float t70 = t68 - t69; float t71 = m[6] * m[15]; float t72 = m[14] * m[7];
    float t73 = t71 - t72; float t74 = m[10] * m[15]; float t75 = m[14] * m[11]; float t76 = t74 - t75;
    float t77 = t64 * m[5]; float t78 = t61 * m[9]; float t79 = t77 - t78; float t80 = t70 * m[1];
    float t81 = t79 - t80; float t82 = t73 * m[1]; float t83 = t67 * m[5]; float t84 = t82 - t83;
    float t85 = t61 * m[13]; float t86 = t84 + t85; float t87 = t67 * m[9]; float t88 = t64 * m[13];
    float t89 = t87 - t88; float t90 = t76 * m[1]; float t91 = t89 - t90; float t92 = t76 * m[5];
    float t93 = t73 * m[9]; float t94 = t92 - t93; float t95 = t70 * m[13]; float t96 = t94 + t95;
    float t97 = t70 * m[0]; float t98 = t64 * m[4]; float t99 = t97 - t98; float t100 = t61 * m[8];
    float t101 = t99 + t100; float t102 = t67 * m[4]; float t103 = t61 * m[12]; float t104 = t102 - t103;
    float t105 = t73 * m[0]; float t106 = t104 - t105; float t107 = m[0] * t76; float t108 = t67 * m[8];
    float t109 = t107 - t108; float t110 = t64 * m[12]; float t111 = t109 + t110; float t112 = t73 * m[8];
    float t113 = t70 * m[12]; float t114 = t112 - t113; float t115 = t76 * m[4]; float t116 = t114 - t115;
    float t117 = t81 * m[12]; float t118 = t86 * m[8]; float t119 = t117 + t118; float t120 = t91 * m[4];
    float t121 = t119 + t120; float t122 = t96 * m[0]; float t123 = t121 + t122; float t124 = 1.0f / t123;
    o[0] = t96 * t124; o[1] = t91 * t124; o[2] = t86 * t124; o[3] = t81 * t124; o[4] = t116 * t124;
    o[5] = t111 * t124; o[6] = t106 * t124; o[7] = t101 * t124; o[8] = t58 * t124; o[9] = t53 * t124;
    o[10] = t48 * t124; o[11] = t43 * t124; o[12] = t38 * t124; o[13] = t33 * t124; o[14] = t28 * t124;
    o[15] = t23 * t124;
    __asm__ __volatile__("mrs %0, fpsr" : "=r"(fpsr) : "m"(o), "w"(t123) : "memory");
    {   /* a NaN operand raises no flag: 1 / det must be finite too (the lifted 0x003496CC test) */
        uint32_t inv;
        memcpy(&inv, &t124, 4);
        if (__builtin_expect((fpsr & 0x0Fu) != 0 || (inv & 0x7F800000u) == 0x7F800000u, 0)) { sub_0035244B_gen(); return; }
    }
    if (det) memcpy(GP(det), &t123, 4);
    memcpy(GP(out), o, 64);
    {
        double d = t124;                        /* 0x003496CC (_finite) got it as a double */
        uint64_t bits;
        memcpy(&bits, &d, 8);
        g_ecx = (uint32_t)(bits >> 32);
    }
    g_eax = out;
    g_esp = esp + 16u;
    }
}

static inline __attribute__((always_inline)) float gf(uint32_t va)
{
    float f;
    memcpy(&f, GP(va), 4);
    return f;
}
static inline __attribute__((always_inline)) uint32_t fbits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

/* ── Small D3DX routines: transpose, normalize a quaternion, normalize a vector ──
 * (0.5% + 0.5% + 0.4% of the title thread). The two normalizers were x87 code: a result that
 * is not a plain float operation (outside the range tested below) runs lifted. */
extern void sub_00352400_gen(void);
extern void sub_0035223B_gen(void);
extern void sub_003521C0_gen(void);

/* D3DXMatrixTranspose(out, in), ret 8 */
void sub_00352400(void)
{
    uint32_t esp = g_esp, out, in;
    float32x4x2_t a, b;
    Mat m;
    if (!native_math()) { sub_00352400_gen(); return; }
    out = G32(esp + 4u);
    in = G32(esp + 8u);
    m = mat_load(in);
    a = vzipq_f32(m.r[0], m.r[1]);
    b = vzipq_f32(m.r[2], m.r[3]);
    st4(out, vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(a.val[0]), vreinterpretq_f64_f32(b.val[0]))));
    st4(out + 0x10u, vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(a.val[0]), vreinterpretq_f64_f32(b.val[0]))));
    st4(out + 0x20u, vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(a.val[1]), vreinterpretq_f64_f32(b.val[1]))));
    st4(out + 0x30u, vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(a.val[1]), vreinterpretq_f64_f32(b.val[1]))));
    g_eax = out;
    g_ecx = in;
    g_esp = esp + 12u;
}

/* v / sqrt(len2): 1 when every lane is what the x87 code stores (no lane underflows). */
static inline __attribute__((always_inline)) int norm_scale(float32x4_t v, float len2, float32x4_t *r)
{
    float32x4_t q = vmulq_n_f32(v, 1.0f / __builtin_sqrtf(len2));
    uint32x4_t ok = vorrq_u32(vcgeq_f32(vabsq_f32(q), vdupq_n_f32(1.17549435e-38f)), vceqzq_f32(v));
    *r = q;
    return vminvq_u32(ok) != 0;
}
/* len2 is 1 within the library's tolerance (0x00352190). NaN: no. */
static inline __attribute__((always_inline)) int norm_unit(float len2)
{
    float d = len2 - gf(0x429344u);
    return gf(0x429550u) <= d && d <= gf(0x429428u);
}

/* At more than 24 bits (T2T): 1 / length stays a double on the lifted stack. The quaternion uses it so for all
 * four parts; the vector rounds it to float for x and y (0x00352061: fst, then loads it back) and not for z. */
static inline __attribute__((always_inline)) float32x4_t norm_scale_wide(float32x4_t v, float len2, int quat)
{
    double k = 1.0 / (double)__builtin_sqrtf(len2);
    if (quat) return vcvt_high_f32_f64(vcvt_f32_f64(vmulq_n_f64(vcvt_f64_f32(vget_low_f32(v)), k)), vmulq_n_f64(vcvt_high_f64_f32(v), k));
    return vsetq_lane_f32((float)(k * (double)vgetq_lane_f32(v, 2)), vmulq_n_f32(v, (float)k), 2);
}

/* D3DXQuaternionNormalize(out, in), ret 8 */
void sub_0035223B(void)
{
    uint32_t esp = g_esp, out = G32(esp + 4u), in = G32(esp + 8u);
    float32x4_t v = ld4(in), p, r;
    float len2;
    uint32_t wide = g_fp_control_word & 0x300u;
    if (!native_math()) { sub_0035223B_gen(); return; }
    p = vmulq_f32(v, v);
    len2 = vgetq_lane_f32(p, 0) + vgetq_lane_f32(p, 3);
    len2 = len2 + vgetq_lane_f32(p, 2);
    len2 = len2 + vgetq_lane_f32(p, 1);
    g_ecx = fbits(len2);
    if (norm_unit(len2)) {
        if (out != in) {
            uint32_t w0 = G32(in), w1, w2, w3;      /* word by word, as the lifted copy */
            G32(out) = w0; w1 = G32(in + 4u); G32(out + 4u) = w1; w2 = G32(in + 8u); G32(out + 8u) = w2; w3 = G32(in + 12u); G32(out + 12u) = w3;
        }
    } else if (len2 > gf(0x41E6A0u) && len2 < 1e30f) {
        if (wide) r = norm_scale_wide(v, len2, 1);
        else if (!norm_scale(v, len2, &r)) { sub_0035223B_gen(); return; }
        st4(out, r);
        g_ecx = in;
    } else { sub_0035223B_gen(); return; }
    g_eax = out;
    g_edx = in;
    g_esp = esp + 12u;
}

/* D3DXVec3Normalize(out, in), ret 8 */
void sub_003521C0(void)
{
    uint32_t esp = g_esp, out = G32(esp + 4u), in = G32(esp + 8u);
    float x, y, z, len2;
    float32x4_t v, r;
    uint32_t wide = g_fp_control_word & 0x300u;
    if (!native_math()) { sub_003521C0_gen(); return; }
    x = gf(in); y = gf(in + 4u); z = gf(in + 8u);
    len2 = x * x + y * y;
    len2 = len2 + z * z;
    g_ecx = fbits(len2);
    if (norm_unit(len2)) {
        if (out != in) {
            uint32_t w0 = G32(in), w1, w2;
            G32(out) = w0; w1 = G32(in + 4u); G32(out + 4u) = w1; w2 = G32(in + 8u); G32(out + 8u) = w2;
        }
    } else if (len2 > gf(0x41E6A0u) && len2 < 1e30f) {
        v = vcombine_f32(vld1_f32((const float *)GP(in)), vset_lane_f32(z, vdup_n_f32(0.0f), 0));
        if (wide) r = norm_scale_wide(v, len2, 0);
        else if (!norm_scale(v, len2, &r)) { sub_003521C0_gen(); return; }
        vst1_u8(GP(out), vreinterpret_u8_f32(vget_low_f32(r)));
        G32(out + 8u) = vgetq_lane_u32(vreinterpretq_u32_f32(r), 2);
        g_ecx = in;
    } else if (!(len2 > gf(0x41E6A0u))) {       /* no length (or not a number): 0 0 0, ~600 times a frame */
        G32(out) = 0; G32(out + 4u) = 0; G32(out + 8u) = 0;
    } else { sub_003521C0_gen(); return; }
    g_eax = out;
    g_edx = in;
    g_esp = esp + 12u;
}

/* ── D3D SetTexture (0x0036AC30) and SetPalette (0x0036ADE0), ret 8 ──
 * About 1600 and 950 calls a frame, 1.4% of the title thread: reference counts, the stage's
 * slot in the device and a few command words. The last reference to an old texture and a full
 * command ring run lifted, decided before anything is written. */
extern void sub_0036AC30_gen(void);
extern void sub_0036ADE0_gen(void);
void sub_0036AC30(void)
{
    uint32_t esp = g_esp, s = G32(esp + 4u), tex = G32(esp + 8u), dev = G32(0x37B648u), at = dev + s * 4u;
    uint32_t old, put, base = (s << 6) + 0x41B0Cu, size, fmt, kind, had;
    if (!native_math()) { sub_0036AC30_gen(); return; }
    old = G32(at + 0xF88u);
    put = G32(dev);
    if (__builtin_expect(put >= G32(dev + 4u) || (old && !((G32(old) + 0xFFF80000u) & 0x78FFFFu)), 0)) { sub_0036AC30_gen(); return; }
    if (old) {
        uint32_t left = G32(old) + 0xFFF80000u;
        G32(old + 8u) = G32(dev + 0x2Cu);
        G32(old) = left;
        g_ecx = left;
    }
    G32(at + 0xF88u) = tex;
    if (!tex) {
        uint32_t dirty = G32(0x37B1A8u) | 0x4800u;
        G32(put) = base;
        G32(put + 4u) = 0;
        G32(dev) = put + 8u;
        G32(at + 0xCu) = 0x80000000u;
        G32(0x37B1A8u) = dirty;
        g_eax = dirty;
        g_edx = base;
        g_esp = esp + 12u;
        return;
    }
    G32(tex) += 0x80000u;
    g_edx = G32(tex + 4u);
    G32(put) = (s + 0x206Cu) << 6;
    G32(put + 4u) = g_edx;
    G32(put + 8u) = G32(tex + 0xCu);
    size = G32(tex + 0x10u);
    put += 0xCu;
    if (size) {
        uint32_t pitch = ((size >> 24) + 1u) << 22;
        G32(put) = base + 4u;
        G32(put + 4u) = pitch;
        G32(put + 8u) = base + 0x10u;
        G32(put + 0xCu) = ((size & 0xFFFu) + 1u) << 16 | ((size >> 12 & 0xFFFu) + 1u);
        put += 0x10u;
        g_edx = pitch;
    }
    fmt = G32(tex + 0xCu);
    had = G32(at + 0xCu);
    kind = fmt & 0x20F4u;
    g_eax = kind;
    g_ecx = had;
    if (kind != had) {
        uint32_t dirty = G32(0x37B1A8u) | 0x4000u;
        if (kind & 0x2000u) {
            kind &= 0xFFFFDFFFu;
            fmt &= 0xFF00u;
            if (fmt >= 0x2A00u && fmt <= 0x3100u) kind |= 0x40000000u;
        }
        G32(at + 0xCu) = kind;
        g_eax = old;
        g_ecx = dirty;
        if (!old) {
            G32(put) = base;
            G32(put + 4u) = G32(at + 0x774u);
            put += 8u;
            dirty |= 0x800u;
            g_eax = dirty;
        }
        G32(0x37B1A8u) = dirty;
    }
    G32(dev) = put;
    g_esp = esp + 12u;
}
void sub_0036ADE0(void)
{
    uint32_t esp = g_esp, s = G32(esp + 4u), pal = G32(esp + 8u), dev = G32(0x37B648u), at = dev + s * 4u;
    uint32_t old, put, left;
    if (!native_math()) { sub_0036ADE0_gen(); return; }
    old = G32(at + 0xF98u);
    put = G32(dev);
    if (__builtin_expect(put >= G32(dev + 4u) || (old && !((G32(old) + 0xFFF80000u) & 0x78FFFFu)), 0)) { sub_0036ADE0_gen(); return; }
    g_eax = old;
    if (old) {
        G32(old + 8u) = G32(dev + 0x2Cu);
        left = G32(old) + 0xFFF80000u;
        G32(old) = left;
        g_ecx = g_edx = left;
    }
    G32(at + 0xF98u) = pal;
    if (pal) {
        left = G32(pal) + 0x80000u;
        G32(pal) = left;
        G32(put) = (s << 6) + 0x41B20u;
        G32(put + 4u) = G32(pal + 4u) | left >> 28;
        put += 8u;
        G32(dev) = put;
        g_ecx = G32(dev + 4u);
        g_eax = put;
    }
    g_esp = esp + 12u;
}

/* ── Colour blend (0x0030A5D0) and point by a transform (0x000E0B30) ──
 * 0x0030A5D0: eax and ecx packed colours, xmm0 how much of eax: >= [0x42933C] eax, <= [0x429338] ecx, else
 * the low byte of xmm0 + [0x429334] (a constant that puts the fraction there) picks for each of its bits 7..1
 * which colour gives 1/2, 1/4 .. 1/128 of its channels. About 1000 calls a frame (particles), seven branches
 * nobody can predict each (0.66% of the title thread on the console). Here the picks are masks. */
extern void sub_0030A5D0_gen(void);
extern void sub_000E0B30_gen(void);
#ifndef RESOT_XMM_DECLARED
extern RESOT_TLS union { float f[4]; uint32_t u[4]; uint64_t q[2]; double d[2]; int32_t i[4]; } g_xmm0;
#endif
void sub_0030A5D0(void)
{
    uint32_t a = g_eax, b = g_ecx, k, d, out;
    float x = g_xmm0.f[0];
    if (!native_math()) { sub_0030A5D0_gen(); return; }
    g_esp += 4u;
    if (x >= gf(0x42933Cu)) return;
    if (gf(0x429338u) >= x) { g_eax = b; return; }
    k = fbits(x + gf(0x429334u));
    g_ecx = k;                      /* it was kept where the lifted code had saved ecx */
    d = a ^ b;                      /* b ^ (d & mask) = a where the mask is set */
    out  = (b ^ (d & (0u - (k >> 7 & 1u)))) >> 1 & 0x7F7F7F7Fu;
    out += (b ^ (d & (0u - (k >> 6 & 1u)))) >> 2 & 0x3F3F3F3Fu;
    out += (b ^ (d & (0u - (k >> 5 & 1u)))) >> 3 & 0x1F1F1F1Fu;
    out += (b ^ (d & (0u - (k >> 4 & 1u)))) >> 4 & 0x0F0F0F0Fu;
    out += (b ^ (d & (0u - (k >> 3 & 1u)))) >> 5 & 0x07070707u;
    g_edx = (b ^ (d & (0u - (k >> 2 & 1u)))) >> 6 & 0x03030303u;
    out += g_edx;
    out += (b ^ (d & (0u - (k >> 1 & 1u)))) >> 7 & 0x01010101u;
    g_eax = out;
}

/* 0x000E0B30: eax transform (+0x40 flags: 0x3C none = identity, 8 = scale in the last column), ecx point,
 * on the stack where the result goes (0.50%, about 1600 calls a frame). Scaled transforms and results that
 * overlap what is still to be read run lifted. */
void sub_000E0B30(void)
{
    uint32_t esp = g_esp, m = g_eax, src = g_ecx, dst = G32(esp + 4u), fl = G8(m + 0x40u);
    float x, y, z, a, b, c, r0, r1, r2;
    if (!native_math() || (fl & 8u) || (dst != src && dst - src + 11u < 23u) || dst - m + 11u < 0x4Fu) { sub_000E0B30_gen(); return; }
    if (!(fl & 0x3Cu)) {
        if (dst != src) {
            uint32_t w0 = G32(src), w1 = G32(src + 4u), w2 = G32(src + 8u);
            G32(dst) = w0; G32(dst + 4u) = w1; G32(dst + 8u) = w2;
            g_eax = w1;
            g_ecx = w2;
        }
        g_edx = dst;
        g_esp = esp + 4u;
        return;
    }
    /* Sands of Time adds the three products of each part in an order of its own (0x000E0C2A in place, 0x000E0D53 to elsewhere). */
    x = gf(src); y = gf(src + 4u); z = gf(src + 8u);
    a = gf(m + 0x20u) * z; b = gf(m + 0x10u) * y; r0 = a + b; r0 = r0 + gf(m) * x;
    a = gf(m + 0x24u) * z; b = gf(m + 4u) * x;    r1 = b + a; r1 = r1 + gf(m + 0x14u) * y;
    a = gf(m + 0x28u) * z; b = gf(m + 8u) * x;    c = gf(m + 0x18u) * y;
    if (dst == src) { r2 = c + b; r2 = r2 + a; } else { r2 = b + a; r2 = r2 + c; }
    G32(dst) = fbits(r0); G32(dst + 4u) = fbits(r1); G32(dst + 8u) = fbits(r2);
    g_edx = dst == src ? fbits(y) : dst;
    g_esp = esp + 4u;
}

/* ── Copy a transform (0x000E16E0: ecx to eax) ── */
extern void sub_000E16E0_gen(void);
void sub_000E16E0(void)
{
    uint32_t to = g_eax, from = g_ecx, one;
    Mat m;
    if (!native_math() || (G8(from + 0x40u) & 8u) || (to != from && to - from + 0x4Fu < 0x9Fu)) { sub_000E16E0_gen(); return; }
    one = G32(0x429344u);
    if (to != from) {
        float32x4_t tail = ld4(from + 0x40u);
        m = mat_load(from);
        m.r[3] = vreinterpretq_f32_u32(vsetq_lane_u32(one, vreinterpretq_u32_f32(m.r[3]), 3));
        mat_store(to, &m);
        st4(to + 0x40u, tail);
        g_ecx = 0;
    } else
        G32(to + 0x3Cu) = one;
    g_esp += 4u;
}

/* ── Helpers for prefetch_rules.txt (the rule jumps over the lifted loop) ── */

/* ── Float to integer (_ftol2) ──
 * T2T calls it about 920 times a frame; lifted it took 100 instructions. Not the common case (a control
 * word that rounds otherwise or to 24 bits, no number, the frame clock's hook, return address 0x000DB7B8): lifted. */
extern RESOT_TLS double g_fp_stack[8];
extern RESOT_TLS int g_fp_top;
extern void sub_00348128_gen(void);
#define FP_COMMON() (((uint32_t)g_fp_control_word & 0xF00u) - 0x100u < 0x300u)

/* st(0) towards zero in edx:eax, popped. ecx as the library leaves it: the rest's float bits + 0x7FFFFFFF, untouched at 0. */
void sub_00348128(void)
{
    uint32_t esp = g_esp, top = (uint32_t)g_fp_top & 7u;
    double x = g_fp_stack[top];
    int64_t near_, cut;
    if (__builtin_expect(!native_math() || !FP_COMMON() || G32(esp) == 0x000DB7B8u || !(__builtin_fabs(x) < 0x1p63), 0)) { sub_00348128_gen(); return; }
    near_ = vcvtnd_s64_f64(x);
    cut = vcvtd_s64_f64(x);
    if (near_) g_ecx = (fbits((float)(x - (double)near_)) ^ (x < 0 ? 0x80000000u : 0u)) + 0x7FFFFFFFu;
    g_eax = (uint32_t)cut;
    g_edx = (uint32_t)((uint64_t)cut >> 32);
    g_fp_top = (int)((top + 1u) & 7u);
    g_esp = esp + 4u;
}

/* ── rand (0x00348AF2) ── 306 call places, most of them particles. _getptd (0x0034A9D1: the IRQL byte at fs:24h below 2, the thread's TLS block
 * when [fs:28h]+28h is set, else 0x76C6CC, an existing per-thread block), then holdrand = holdrand * 214013 + 2531011 at +14h. A thread
 * without its block yet (allocation) or a raised IRQL runs the lifted body. */
extern RESOT_TLS uint32_t g_fs_base;
extern void sub_00348AF2_gen(void);
void sub_00348AF2(void)
{
    uint32_t fs = g_fs_base, slot, ecx = 0, ptd, seed;
    if (!native_math() || G8(fs + 0x24u) >= 2u) { sub_00348AF2_gen(); return; }
    if (G32(G32(fs + 0x28u) + 0x28u)) { ecx = G32(fs + 4u); slot = G32(ecx + G32(0x44575Cu) * 4u) + 0xCu; }
    else slot = 0x76C6CCu;
    ptd = G32(slot);
    if (!ptd) { sub_00348AF2_gen(); return; }
    seed = G32(ptd + 0x14u) * 0x343FDu + 0x269EC3u;
    G32(ptd + 0x14u) = seed;
    g_eax = (seed >> 16) & 0x7FFFu;
    g_ecx = seed;
    g_esp += 4u;
}

/* ── cosine and sine from the game's table (0x000452F0, 0x00045340) ── the angle on the stack times the scale at [0x645160] (1024 steps a turn) plus the
 * constant at [0x645158] that moves the whole steps into the low bits; the cosine 256 steps on. eax = the step, xmm0 = the value. 15 million calls in the
 * hall's recording (waves, light, particles). The two calls from the culling planes (0x002FD810) are widened by target_hooks.c: lifted body. */
extern void sub_000452F0_gen(void);
extern void sub_00045340_gen(void);
static inline __attribute__((always_inline)) int table_turn(uint32_t quarter, uint32_t widened)
{
    uint32_t esp = g_esp, step, k[2], bits[2];
    double turn, move;
    if (!native_math() || !(g_fp_control_word & 0x300u) || G32(esp) == widened) return 0;
    k[0] = G32(0x645158u); k[1] = G32(0x64515Cu);
    memcpy(&move, k, sizeof move);
    turn = (double)gf(0x645160u) * (double)gf(esp + 4u);
    turn = turn + move;
    memcpy(bits, &turn, sizeof bits);
    step = (bits[0] + quarter) & 0x3FFu;
    g_eax = step;
    g_xmm0.u[0] = G32(0x645168u + step * 4u); g_xmm0.u[1] = 0; g_xmm0.q[1] = 0;
    g_esp = esp + 4u;
    return 1;
}
void sub_000452F0(void) { if (!table_turn(0x100u, 0x002FD835u)) sub_000452F0_gen(); }
void sub_00045340(void) { if (!table_turn(0u, 0x002FD85Cu)) sub_00045340_gen(); }

/* ── moving meshes (0x000D1700 with 0x000CF790, 0x000D1530 with 0x000CF850) ── characters, cloth: the game moves the corners itself and writes every
 * triangle's three corners (36 bytes: place, normal, colour, texture place) one after the other, ~65 lifted instructions each, the two biggest entries of the
 * game thread in v1.2's profile. ecx = the piece (+0 triangles, +8 their 16-byte records: three corner numbers, three texture corner numbers), stack:
 * places, texture places, "into memory of its own" (then eax = that memory, malloc(108 per triangle)). Else straight into the push buffer: begin (0x17FC = 5),
 * packets of 75 triangles for the inline array (0x1818), end. 0x000D1530's texture corners use the corner numbers themselves. Same bytes as the
 * lifted code; after resot_mesh_tris of reT2T (0x000C9460 there, the same format). */
extern void sub_000D1700_gen(void);
extern void sub_000D1530_gen(void);
extern void sub_0036FF30(void);
extern void sub_0036FF50(void);
extern void sub_00346DF4(void);

typedef struct { const uint8_t *pos, *nrm, *uv, *col; uint32_t def, set, flip, uvoff; } SoftMesh;

static inline __attribute__((always_inline)) uint8_t *soft_corner(uint8_t *o, const SoftMesh *m, const uint8_t *t, unsigned k, int has_n, int has_c)
{
    const uint32_t v = *(const u16a *)(t + 2u * k), w = *(const u16a *)(t + 2u * k + m->uvoff);
    uint32_t c = m->def;
    const uint8x16_t p = vld1q_u8(m->pos + (size_t)v * 12u);
    if (has_n) { const uint8x16_t q = vld1q_u8(m->nrm + (size_t)v * 12u); vst1q_u8(o, p); vst1q_u8(o + 12, q); }
    else { vst1_u8(o, vget_low_u8(p)); *(u32a *)(o + 8) = vgetq_lane_u32(vreinterpretq_u32_u8(p), 2); }
    if (has_c) { c = __builtin_bswap32((*(const u32a *)(m->col + (size_t)v * 4u) | m->set) ^ m->flip); c = c >> 8 | c << 24; }
    *(u32a *)(o + 24) = c;
    vst1_u8(o + 28, vld1_u8(m->uv + (size_t)w * 8u));
    return o + 36;
}

static uint8_t *soft_tris(uint8_t *o, const SoftMesh *m, const uint8_t *t, uint32_t n)
{
    /* The last corner is as a rule the newest one: its lines are asked for six triangles ahead (only a hint: reading past the records is harmless,
     * they lie in the guest's memory and a prefetch never faults). */
#define TRIS(HAS_N, HAS_C) for (; n; n--, t += 16) { \
        if (n > 6u) { const size_t f = *(const u16a *)(t + 100), g = *(const u16a *)(t + 100 + m->uvoff); \
            __builtin_prefetch(t + 192); __builtin_prefetch(m->pos + f * 12u); __builtin_prefetch(m->uv + g * 8u); if (HAS_N) __builtin_prefetch(m->nrm + f * 12u); } \
        o = soft_corner(o, m, t, 0, HAS_N, HAS_C); o = soft_corner(o, m, t, 1, HAS_N, HAS_C); o = soft_corner(o, m, t, 2, HAS_N, HAS_C); }
    if (m->nrm) { if (m->col) { TRIS(1, 1) } else { TRIS(1, 0) } }
    else { if (m->col) { TRIS(0, 1) } else { TRIS(0, 0) } }
#undef TRIS
    return o;
}

static __attribute__((noinline)) void soft_mesh(uint32_t uvoff)
{
    const uint32_t esp = g_esp, piece = g_ecx, dev = G32(0x758E34u), st = G32(dev + 0x930u), flip = G32(st + 0xB0464u), cols = G32(st + 0xF23Cu);
    const uint32_t nrm = G32(G32(dev + 0x94u) + 0x10u), n = G32(piece), tri = G32(piece + 8u), own = G8(esp + 12u);
    SoftMesh m = { GP(G32(esp + 4u)), nrm ? GP(nrm) : NULL, GP(G32(esp + 8u)), cols ? GP(cols) : NULL, 0xFF808080u, 0, flip, uvoff };
    uint32_t out, left = n, k;
    const uint8_t *t = GP(tri);
    m.set = G32(0x441864u);
    if (!cols) { uint32_t c = __builtin_bswap32((G32(st + 4u) | m.set) ^ flip); m.def = c >> 8 | c << 24; }
    if (own) {
        G32(esp - 4u) = n * 0x6Cu; G32(esp - 8u) = 0x000D17F1u; g_esp = esp - 8u;       /* malloc (cdecl) */
        sub_00346DF4();
        out = g_eax;
        soft_tris(GP(out), &m, t, n);
        g_eax = out;
        g_esp = esp + 4u;
        return;
    }
    G32(esp - 4u) = n / 75u + n * 27u + 5u; G32(esp - 8u) = 0x000D17A6u; g_esp = esp - 8u;     /* D3D's BeginPush (takes its argument along) */
    sub_0036FF30();
    out = g_eax;
    G32(out) = 0x417FCu; G32(out + 4u) = 5u; out += 8u;
    do {
        k = left < 75u ? left : 75u; left -= k;
        G32(out) = k * 0x6C0000u + 0x40001818u;
        soft_tris(GP(out + 4u), &m, t, k);
        out += 4u + k * 0x6Cu; t += k * 16u;
    } while (left);
    G32(out) = 0x417FCu; G32(out + 4u) = 0; out += 8u;
    G32(esp - 4u) = out; G32(esp - 8u) = 0x000D18B5u; g_esp = esp - 8u;       /* EndPush */
    sub_0036FF50();
    g_eax = 0;
    g_esp = esp + 4u;
}
void sub_000D1700(void) { if (native_math()) soft_mesh(6); else sub_000D1700_gen(); }
void sub_000D1530(void) { if (native_math()) soft_mesh(0); else sub_000D1530_gen(); }

/* ── the key tables (0x000DFF90 find, 0x000E0030 add, 0x000E0150 remove) ── sorted lists of {key, value}: [table] = the entries, +4 how many, +8 room for.
 * Find leaves the place it reached in ONE global, 0x00758D14, and add and remove read it back to know where to open or close a gap. The scripts look keys up
 * on the title thread all the time while the loader thread adds and removes. The Xbox has one core, there the two hardly ever met; here they run side by
 * side, and a place that belongs to another table gives a gap of any length: a copy over the game's memory. So: add and remove one at a time, and find
 * leaves the global alone unless it was called by them; it looks again when a table was changed meanwhile.
 * Order of the locks: the loader holds the game's memory lock while it works and add may need memory, so the memory lock always comes first.
 * RESOT_KEY_LOCK=0: as lifted. */
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
extern void sub_000DFF90_gen(void);
extern void sub_000E0030_gen(void);
extern void sub_000E0150_gen(void);
extern void (*recomp_lookup(uint32_t xbox_va))(void);
static _Atomic uint32_t s_key_owner, s_key_version;          /* owner = the thread's own block (fs base); version odd = being changed */
uint32_t g_repop_key_waits, g_repop_key_again;
static int s_key_lock = -1;
static __attribute__((noinline, cold)) int key_lock_init(void)
{
    const char *e = getenv("RESOT_KEY_LOCK");
    return s_key_lock = !(e && *e == '0');
}
static __attribute__((noinline, cold)) void key_nap(void)
{
    struct timespec t = { 0, 20000 };
    g_repop_key_waits++;
    nanosleep(&t, NULL);
}
static void key_take(void)
{
    uint32_t none = 0;
    while (!atomic_compare_exchange_weak_explicit(&s_key_owner, &none, g_fs_base, memory_order_acquire, memory_order_relaxed)) { if (none) key_nap(); none = 0; }
    atomic_store_explicit(&s_key_version, atomic_load_explicit(&s_key_version, memory_order_relaxed) + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_seq_cst);                /* the odd version before any change */
}
static void key_give(void)
{
    atomic_store_explicit(&s_key_version, atomic_load_explicit(&s_key_version, memory_order_relaxed) + 1u, memory_order_release);
    atomic_store_explicit(&s_key_owner, 0u, memory_order_release);
}
/* "[KEYS]": how often one thread looked a key up while another was changing a table (each of them moved the shared place under the other before). */
static void key_report(void)
{
    static uint32_t next = 1;
    uint32_t n = g_repop_key_again + g_repop_key_waits;
    if (__builtin_expect(n >= next, 0)) {
        next = n * 2u;
        fprintf(stderr, "[KEYS] %u changes; look-ups that met one: %u waited, %u looked again\n",
                (unsigned)(atomic_load_explicit(&s_key_version, memory_order_relaxed) / 2u), (unsigned)g_repop_key_waits, (unsigned)g_repop_key_again);
    }
}
/* The memory manager's own lock (method +48h) and unlock (+4Ch), as 0x00033110 calls them. */
static int key_memory(uint32_t method)
{
    uint32_t mgr = G32(0x46B1A4u), a = g_eax, c = g_ecx, d = g_edx, sp = g_esp;
    void (*fn)(void);
    if (!mgr || !(fn = recomp_lookup(G32(G32(mgr) + method)))) return 0;
    g_ecx = mgr; g_edx = G32(mgr);
    g_esp = sp - 4u; G32(g_esp) = 0x000E006Au;
    fn();
    g_eax = a; g_ecx = c; g_edx = d; g_esp = sp;
    return 1;
}
static int key_free(void) { return !(s_key_lock < 0 ? key_lock_init() : s_key_lock) || atomic_load_explicit(&s_key_owner, memory_order_relaxed) == g_fs_base; }

void sub_000DFF90(void)
{
    uint32_t esp = g_esp, table = g_eax, key = G32(esp + 4u), v, first, last, n, half, k, at, eax, ecx, edx, spins = 0;
    if (__builtin_expect(key_free(), 0)) { sub_000DFF90_gen(); return; }
again:
    v = atomic_load_explicit(&s_key_version, memory_order_acquire);
    if (__builtin_expect(v & 1u, 0)) { if (++spins > 64u) key_nap(); goto again; }
    n = G32(table + 4u); first = G32(table); last = first + n * 8u - 8u;
    eax = 0xFFFFFFFFu; ecx = n; edx = g_edx;
    while (first <= last) {
        half = (uint32_t)((int32_t)n / 2);
        edx = (int32_t)n < 0 ? 0xFFFFFFFFu : 0u;
        if (!half) {
            ecx = n;
            if (n) {
                k = G32(first);
                eax = k == key ? G32(first + 4u) : 0xFFFFFFFFu;
            }
            break;
        }
        at = first + ((n & 1u) ? half : half - 1u) * 8u;
        k = G32(at); edx = k; ecx = at;
        if (key == k) { eax = G32(at + 4u); break; }
        if (key < k) { last = at - 8u; n = (n & 1u) ? half : half - 1u; }
        else { first = at + 8u; n = half; }
        ecx = n;
    }
    atomic_thread_fence(memory_order_acquire);
    if (__builtin_expect(atomic_load_explicit(&s_key_version, memory_order_relaxed) != v, 0)) { g_repop_key_again++; goto again; }
    g_eax = eax; g_ecx = ecx; g_edx = edx;
    g_esp = esp + 4u;
}
void sub_000E0030(void)                                       /* esi = the table; key, value on the stack */
{
    uint32_t table = g_esi;
    int memory = 0;
    if (__builtin_expect(key_free(), 0)) { sub_000E0030_gen(); return; }
    if (G32(table + 4u) == G32(table + 8u)) memory = key_memory(0x48u);
    key_take();
    if (!memory && G32(table + 4u) == G32(table + 8u)) {      /* filled up by the other thread meanwhile */
        key_give(); memory = key_memory(0x48u); key_take();
    }
    sub_000E0030_gen();
    key_give();
    if (memory) key_memory(0x4Cu);
    key_report();
}
void sub_000E0150(void)                                       /* ebx = the table */
{
    if (__builtin_expect(key_free(), 0)) { sub_000E0150_gen(); return; }
    key_take();
    sub_000E0150_gen();
    key_give();
    key_report();
}

/* 0x00097DD0: a block of the streaming cache for a new read (esi = the cache; file, part on the stack; 0 = none is free). There are eight
 * blocks for eight reads. With 0 the file thread (0x00099190) marks the read as failed, nobody asks again, and the level loader waits for
 * it for ever: black screen after quitting to the menu. A cancelled read (0x00095A30) gives its share back before its block is free: that
 * happens in this same thread, one entry of the delete list at each new read (0x0009A2C0). So instead of 0: clear that list, a short wait,
 * another look, until there is a block. RESOT_BLOCK_WAIT=0: as lifted; n: gives up after n looks (tests). */
extern void sub_00097DD0_gen(void);
extern void (*recomp_lookup_kernel(uint32_t xbox_va))(void);
uint32_t g_repop_block_waits, g_repop_block_fails, g_repop_block_cleared;
static void guest_call(uint32_t va, uint32_t this_, uint32_t arg, uint32_t back)   /* one argument; whatever is cleaned from the stack */
{
    uint32_t a = g_eax, c = g_ecx, d = g_edx, sp = g_esp;
    void (*fn)(void) = recomp_lookup(va);
    if (!fn) fn = recomp_lookup_kernel(va);
    if (!fn) return;
    g_ecx = this_;
    G32(sp - 4u) = arg; G32(sp - 8u) = back; g_esp = sp - 8u;
    fn();
    g_eax = a; g_ecx = c; g_edx = d; g_esp = sp;
}
static int block_clear_list(uint32_t worker)                  /* the finished ones of 0x0009A2C0's delete list, all of them */
{
    uint32_t head, x, next, item;
    int n = 0;
    guest_call(G32(0x4180D0u), 0u, worker + 0x10u, 0x0009A2E6u);
    head = G32(worker + 0x48u);
    for (x = G32(head); x != head; x = next) {
        next = G32(x); item = G32(x + 8u);
        if (!item || G32(item + 0x38u) != 0u) continue;       /* not read yet */
        G32(G32(x + 4u)) = next; G32(next + 4u) = G32(x + 4u);
        guest_call(0x00346E99u, 0u, x, 0x0009A322u);
        G32(worker + 0x4Cu) -= 1u;
        guest_call(G32(G32(item)), item, 1u, 0x0009A334u);
        n++;
    }
    guest_call(G32(0x4180CCu), 0u, worker + 0x10u, 0x0009A39Fu);
    return n;
}
void sub_00097DD0(void)
{
    static int most = -2;
    uint32_t esp = g_esp, back = G32(esp), file = G32(esp + 4u), part = G32(esp + 8u);
    int n = 0, cleared = 0;
    sub_00097DD0_gen();
    if (__builtin_expect(g_eax != 0u, 1)) return;
    if (most == -2) { const char *e = getenv("RESOT_BLOCK_WAIT"); most = e ? atoi(e) : -1; }
    if (!most) return;
    while (!g_eax && n != most) {
        g_esp = esp - 0x40u;
        cleared += block_clear_list(G32(file + 4u));
        if (n) { struct timespec t = { 0, 1000000 }; nanosleep(&t, NULL); }
        n++;
        g_esp = esp; G32(esp) = back; G32(esp + 4u) = file; G32(esp + 8u) = part;
        sub_00097DD0_gen();
        if (!g_eax && !(n % 3000)) fprintf(stderr, "[CACHE] file %08X part %u: still no free block after %d looks\n", (unsigned)file, (unsigned)part, n);
    }
    g_repop_block_waits++; g_repop_block_cleared += (uint32_t)cleared;
    if (!g_eax) g_repop_block_fails++;
    if (g_repop_block_waits <= 64u || !g_eax)
        fprintf(stderr, "[CACHE] no free block for file %08X part %u: %s after %d looks, %d cancelled reads cleared (%u times so far, %u without one)\n",
                (unsigned)file, (unsigned)part, g_eax ? "got one" : "NONE", n, cleared, (unsigned)g_repop_block_waits, (unsigned)g_repop_block_fails);
}
