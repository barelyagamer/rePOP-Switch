/* RE-SoT: bulk upload conversion. Walk Morton masks once per row instead
 * of regenerating/depositing both masks for every texel (16 ms for retail
 * 512x512 P8 light maps). No host GPU API, shared by Windows and Android. */
#ifndef RESOT_NV2A_TEXTURE_UPLOAD_H
#define RESOT_NV2A_TEXTURE_UPLOAD_H
#include "../d3d/d3d8_swizzle.h"

static int resot_decode_swizzled(uint32_t *dst, const uint8_t *src,
    uint32_t w, uint32_t h, uint32_t fmt, const uint32_t *palette)
{
    uint32_t mx, my, sx, sy = 0, x, y;
    if (fmt != 0x06 && fmt != 0x07 && fmt != 0x0B) return 0;
    if (!w || !h || (w & (w-1)) || (h & (h-1))) return 0;
    if (fmt == 0x0B && !palette) return 0;
    xbox_swizzle_masks(w,h,&mx,&my);
    for (y = 0; y < h; y++) {
        sx = 0;
        for (x = 0; x < w; x++) {
            uint32_t at = sx | sy, argb;
            if (fmt == 0x0B) argb = palette[src[at]];
            else {
                memcpy(&argb, src + (size_t)at*4, 4);
                if (fmt == 0x07) argb |= 0xFF000000u;
            }
            *dst++ = argb;
            sx = (sx - mx) & mx;
        }
        sy = (sy - my) & my;
    }
    return 1;
}
/* RE-SoT (Switch stutter): every format resot_decode_swizzled does not take
 * went through sample_tex one texel at a time -- 1.3 ms for a 256x256 DXT1,
 * 35-100 ms bursts on the executor when a room streams in its textures, and
 * the title thread waits on that. These walk the image once and give
 * bit-identical texels to sample_tex (tests/nv2a_native_gpu checks it). */
static inline uint32_t resot_texel16(uint32_t lin, uint32_t t)
{
    switch (lin) {
    case 0x10: return ((t & 0x8000u) ? 0xFF000000u : 0u)
        | (d3d8_expand_channel((t >> 10) & 0x1F, 5) << 16)
        | (d3d8_expand_channel((t >>  5) & 0x1F, 5) <<  8)
        |  d3d8_expand_channel( t        & 0x1F, 5);
    case 0x1C: return 0xFF000000u
        | (d3d8_expand_channel((t >> 10) & 0x1F, 5) << 16)
        | (d3d8_expand_channel((t >>  5) & 0x1F, 5) <<  8)
        |  d3d8_expand_channel( t        & 0x1F, 5);
    case 0x11: return 0xFF000000u
        | (d3d8_expand_channel((t >> 11) & 0x1F, 5) << 16)
        | (d3d8_expand_channel((t >>  5) & 0x3F, 6) <<  8)
        |  d3d8_expand_channel( t        & 0x1F, 5);
    default: /* 0x1D */ return (d3d8_expand_channel((t >> 12) & 0x0F, 4) << 24)
        | (d3d8_expand_channel((t >>  8) & 0x0F, 4) << 16)
        | (d3d8_expand_channel((t >>  4) & 0x0F, 4) <<  8)
        |  d3d8_expand_channel( t        & 0x0F, 4);
    }
}

static inline uint32_t resot_texel(uint32_t lin, const uint8_t *p, uint32_t u)
{
    uint32_t t;
    switch (lin) {
    case 0x12: memcpy(&t, p + (size_t)u*4, 4); return t;
    case 0x1E: memcpy(&t, p + (size_t)u*4, 4); return t | 0xFF000000u;
    case 0x3F: memcpy(&t, p + (size_t)u*4, 4);
        return (t & 0xFF00FF00u) | ((t & 0xFF) << 16) | ((t >> 16) & 0xFF);
    case 0x40: memcpy(&t, p + (size_t)u*4, 4);
        return ((t & 0xFFu) << 24) | (((t >> 8) & 0xFFu) << 16)
             | (((t >> 16) & 0xFFu) << 8) | ((t >> 24) & 0xFFu);
    case 0x41: memcpy(&t, p + (size_t)u*4, 4); return ((t & 0xFFu) << 24) | (t >> 8);
    case 0x13: t = p[u]; return 0xFF000000u | (t << 16) | (t << 8) | t;
    case 0x1F: return ((uint32_t)p[u] << 24) | 0x00FFFFFFu;
    default: { uint16_t h; memcpy(&h, p + (size_t)u*2, 2); return resot_texel16(lin, h); }
    }
}

static inline uint32_t resot_lin_twin(uint32_t fmt)
{
    switch (fmt) {
    case 0x00: return 0x13; case 0x02: return 0x10; case 0x03: return 0x1C;
    case 0x04: return 0x1D; case 0x05: return 0x11; case 0x06: return 0x12;
    case 0x07: return 0x1E; case 0x19: return 0x1F;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x1C: case 0x1D:
    case 0x1E: case 0x1F: case 0x3F: case 0x40: case 0x41: return fmt;
    default: return 0;
    }
}

/* One DXT1/3/5 block to 16 ARGB texels, the arithmetic of
 * d3d8_dxt_decode_texel done once per block instead of once per texel. */
static inline void resot_dxt_block(const uint8_t *b, uint32_t fmt, uint32_t out[16])
{
    uint32_t alpha[16], c[4], c0, c1, i, idx, a[8];
    int wide = fmt != 0x0C;
    for (i = 0; i < 16; i++) alpha[i] = 255u;
    if (wide) {
        if (fmt == 0x0E) {
            for (i = 0; i < 16; i++) {
                uint32_t nib = b[i >> 1];
                alpha[i] = d3d8_expand_channel((i & 1u) ? (nib >> 4) : (nib & 0x0Fu), 4);
            }
        } else {
            uint32_t a0 = b[0], a1 = b[1];
            uint64_t bits = 0;
            for (i = 0; i < 6; i++) bits |= (uint64_t)b[2 + i] << (8 * i);
            a[0] = a0; a[1] = a1;
            if (a0 > a1)
                for (i = 1; i < 7; i++) a[i + 1] = ((7 - i) * a0 + i * a1) / 7;
            else {
                for (i = 1; i < 5; i++) a[i + 1] = ((5 - i) * a0 + i * a1) / 5;
                a[6] = 0; a[7] = 255;
            }
            for (i = 0; i < 16; i++) alpha[i] = a[(bits >> (3 * i)) & 7u];
        }
        b += 8;
    }
    c0 = (uint32_t)b[0] | ((uint32_t)b[1] << 8);
    c1 = (uint32_t)b[2] | ((uint32_t)b[3] << 8);
    for (i = 0; i < 2; i++) {
        uint32_t rgb = i ? c1 : c0;
        c[i] = (d3d8_expand_channel((rgb >> 11) & 0x1Fu, 5) << 16)
             | (d3d8_expand_channel((rgb >>  5) & 0x3Fu, 6) <<  8)
             |  d3d8_expand_channel( rgb        & 0x1Fu, 5);
    }
    c[2] = c[3] = 0;
    if (c0 > c1 || wide) {
        for (i = 0; i < 3; i++) {
            uint32_t sh = i * 8, m0 = (c[0] >> sh) & 0xFFu, m1 = (c[1] >> sh) & 0xFFu;
            c[2] |= ((2 * m0 + m1) / 3) << sh;
            c[3] |= ((m0 + 2 * m1) / 3) << sh;
        }
    } else {
        for (i = 0; i < 3; i++) {
            uint32_t sh = i * 8, m0 = (c[0] >> sh) & 0xFFu, m1 = (c[1] >> sh) & 0xFFu;
            c[2] |= ((m0 + m1) / 2) << sh;
        }
    }
    idx = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    for (i = 0; i < 16; i++) {
        uint32_t s = (idx >> (2 * i)) & 3u, al = alpha[i];
        if (!wide && c0 <= c1 && s == 3) al = 0;
        out[i] = (al << 24) | (c[s] & 0x00FFFFFFu);
    }
}

/* `pitch` is the row stride of a linear (LIN_) source; ignored otherwise. */
static int resot_decode_fast(uint32_t *dst, const uint8_t *src,
    uint32_t w, uint32_t h, uint32_t pitch, uint32_t fmt)
{
    uint32_t x, y, lin;
    if (!w || !h) return 0;
    if (fmt == 0x0C || fmt == 0x0E || fmt == 0x0F) {
        uint32_t bb = fmt == 0x0C ? 8 : 16, bw = (w + 3) >> 2, bh = (h + 3) >> 2, bx, by;
        uint32_t px[16];
        for (by = 0; by < bh; by++) for (bx = 0; bx < bw; bx++) {
            uint32_t i, j, rows = h - by*4 < 4 ? h - by*4 : 4, cols = w - bx*4 < 4 ? w - bx*4 : 4;
            resot_dxt_block(src + ((size_t)by * bw + bx) * bb, fmt, px);
            for (j = 0; j < rows; j++) for (i = 0; i < cols; i++)
                dst[(size_t)(by*4 + j) * w + bx*4 + i] = px[j*4 + i];
        }
        return 1;
    }
    lin = resot_lin_twin(fmt);
    if (!lin) return 0;
    if (d3d8_format_is_swizzled(fmt)) {
        uint32_t mx, my, sx, sy = 0;
        xbox_swizzle_masks(w, h, &mx, &my);
        for (y = 0; y < h; y++) {
            sx = 0;
            for (x = 0; x < w; x++) {
                *dst++ = resot_texel(lin, src, sx | sy);
                sx = (sx - mx) & mx;
            }
            sy = (sy - my) & my;
        }
    } else {
        for (y = 0; y < h; y++, src += pitch)
            for (x = 0; x < w; x++) *dst++ = resot_texel(lin, src, x);
    }
    return 1;
}
#endif
