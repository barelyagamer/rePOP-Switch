/* RE-SoT (Switch): Switch-style button icons in place of the Xbox ones.
 *
 * Retail draws its button prompts (A/B/X/Y, white/black, triggers, START,
 * BACK, thumbsticks, arrows) and the controls-screen pad from one 512x256
 * ARGB sheet, stored upside down; FNV-1a hash of its decoded pixels 0x72F72D83
 * (Ryujinx run 139, RESOT_TEX_DUMP). The sheet is enlarged RESOT_SWITCH_ICONS_SCALE
 * times (bilinear, as the GPU would sample it) and the icons of
 * port/game/resot_switch_icons_data.h (tools/switch-icons.swift, original
 * drawings) are painted over the Xbox ones. The draws keep their coordinates:
 * the sampler scales by the guest size (tscale), as for the HD font.
 * Positional controls (input_switch.c): Xbox A shows B, B shows A, X shows Y,
 * Y shows X, white/black L/R, triggers ZL/ZR, START +, BACK -. The controls
 * screen's Xbox pad becomes a Switch Lite whose label lines end in Switch
 * button icons (run 43).
 * The game's code is not changed. RESOT_SWITCH_ICONS=0 keeps the Xbox icons. */
#ifndef RESOT_SWITCH_ICONS_INCLUDED
#define RESOT_SWITCH_ICONS_INCLUDED
#if defined(__SWITCH__) && RESOT_RUNTIME_RETAIL && defined(__has_include)
#if __has_include("../../../../game/resot_switch_icons_data.h")
#include "../../../../game/resot_switch_icons_data.h"
#ifdef RESOT_SWITCH_ICONS_DATA_HASH
/* reWW: WW's font sheet (its button prompts are font characters); the data
 * header names the sheet it was drawn for. */
#define RESOT_SWITCH_ICONS_SHEET_W RESOT_SWITCH_ICONS_DATA_W
#define RESOT_SWITCH_ICONS_SHEET_H RESOT_SWITCH_ICONS_DATA_H
#define RESOT_SWITCH_ICONS_HASH RESOT_SWITCH_ICONS_DATA_HASH
#else
#define RESOT_SWITCH_ICONS_SHEET_W 512u
#define RESOT_SWITCH_ICONS_SHEET_H 256u
#define RESOT_SWITCH_ICONS_HASH 0x72F72D83u
#endif

/* The enlarged sheet with Switch icons, or NULL (caller frees). px is the
 * guest sheet, 0xAARRGGBB, 512x256. */
static uint32_t *resot_switch_icons_pixels(const uint32_t *px)
{
    const uint32_t S = RESOT_SWITCH_ICONS_SCALE;
    const uint32_t W = RESOT_SWITCH_ICONS_SHEET_W, H = RESOT_SWITCH_ICONS_SHEET_H;
    const uint32_t BW = W * S, BH = H * S;
    uint32_t *big = (uint32_t *)malloc((size_t)BW * BH * 4);
    uint32_t x, y, i;
    if (!big) return NULL;
    /* bilinear, texel centres, clamped */
    for (y = 0; y < BH; y++) {
        float fy = ((float)y + 0.5f) / (float)S - 0.5f;
        int y0 = (int)floorf(fy), y1;
        float ty = fy - (float)y0;
        if (y0 < 0) { y0 = 0; ty = 0; }
        y1 = y0 + 1 < (int)H ? y0 + 1 : y0;
        for (x = 0; x < BW; x++) {
            float fx = ((float)x + 0.5f) / (float)S - 0.5f;
            int x0 = (int)floorf(fx), x1;
            float tx = fx - (float)x0;
            uint32_t a, b, c, d, out = 0;
            int sh;
            if (x0 < 0) { x0 = 0; tx = 0; }
            x1 = x0 + 1 < (int)W ? x0 + 1 : x0;
            a = px[(size_t)y0 * W + x0]; b = px[(size_t)y0 * W + x1];
            c = px[(size_t)y1 * W + x0]; d = px[(size_t)y1 * W + x1];
            for (sh = 0; sh < 32; sh += 8) {
                float top = (float)((a >> sh) & 255) * (1 - tx) + (float)((b >> sh) & 255) * tx;
                float bot = (float)((c >> sh) & 255) * (1 - tx) + (float)((d >> sh) & 255) * tx;
                uint32_t v = (uint32_t)(top * (1 - ty) + bot * ty + 0.5f);
                out |= (v > 255 ? 255 : v) << sh;
            }
            big[(size_t)y * BW + x] = out;
        }
    }
#ifdef RESOT_SWITCH_ICONS_HAS_MODE
    /* reWW: face icons follow the controls (input_switch.c): by position by
     * default, by letter with RESOT_BUTTONS=letter. */
    const char *btn = getenv("RESOT_BUTTONS");
    const unsigned skip_mode = btn && !strcmp(btn, "letter") ? 1u : 2u;
#endif
    /* each icon replaces its rectangle; upright icon -> upside-down sheet */
    for (i = 0; i < sizeof s_resot_switch_icons / sizeof s_resot_switch_icons[0]; i++) {
#ifdef RESOT_SWITCH_ICONS_HAS_MODE
        if (s_resot_switch_icons[i].mode == skip_mode) continue;
#endif
        uint32_t iw = (s_resot_switch_icons[i].x1 - s_resot_switch_icons[i].x0 + 1u) * S;
        uint32_t ih = (s_resot_switch_icons[i].y1 - s_resot_switch_icons[i].y0 + 1u) * S;
        uint32_t bx = s_resot_switch_icons[i].x0 * S, by = s_resot_switch_icons[i].y0 * S;
        const uint32_t *src = s_resot_switch_icons[i].px;
        /* clear one sheet pixel around the rectangle too (old icon's edge) */
        uint32_t cx0 = bx >= S ? bx - S : 0, cy0 = by >= S ? by - S : 0;
        uint32_t cx1 = bx + iw + S <= BW ? bx + iw + S : BW, cy1 = by + ih + S <= BH ? by + ih + S : BH;
        for (y = cy0; y < cy1; y++)
            for (x = cx0; x < cx1; x++) big[(size_t)y * BW + x] = src[0] & 0x00FFFFFFu;
        for (y = 0; y < ih; y++)
            memcpy(big + (size_t)(by + ih - 1 - y) * BW + bx, src + (size_t)y * iw, (size_t)iw * 4);
    }
#ifdef RESOT_SWITCH_PAD_X0
    /* the controls screen: a Switch Lite with Switch button icons at the
     * label lines' ends, over the Xbox pad (upright drawing, sheet upside down) */
    for (y = 0; y < RESOT_SWITCH_PAD_H * S && y < BH; y++)
        memcpy(big + (size_t)(BH - 1 - y) * BW + RESOT_SWITCH_PAD_X0 * S,
               s_resot_switch_pad + (size_t)y * RESOT_SWITCH_PAD_W * S, (size_t)RESOT_SWITCH_PAD_W * S * 4);
#endif
    return big;
}

/* 1 and the enlarged sheet in *px / *w / *h when px is the button sheet. */
static int resot_switch_icons_apply(uint32_t **px, uint32_t *w, uint32_t *h)
{
    static int enabled = -1;
    static uint32_t *made;
    const size_t bytes = (size_t)RESOT_SWITCH_ICONS_SHEET_W * RESOT_SWITCH_ICONS_SCALE
                       * RESOT_SWITCH_ICONS_SHEET_H * RESOT_SWITCH_ICONS_SCALE * 4;
    uint32_t *copy;
    if (enabled < 0) {
        const char *e = getenv("RESOT_SWITCH_ICONS");
        enabled = !(e && *e == '0');
        fprintf(stderr, "[ICONS] Switch button icons: %s\n", enabled ? "on" : "off (RESOT_SWITCH_ICONS=0)");
    }
    if (!enabled || *w != RESOT_SWITCH_ICONS_SHEET_W || *h != RESOT_SWITCH_ICONS_SHEET_H) return 0;
    if (resot_hd_font_hash(*px, *w, *h) != RESOT_SWITCH_ICONS_HASH) return 0;
    /* the hash is exact: the result is always the same, made once */
    if (!made) {
        made = resot_switch_icons_pixels(*px);
        fprintf(stderr, "[ICONS] button sheet replaced (%ux%u)\n",
            RESOT_SWITCH_ICONS_SHEET_W * RESOT_SWITCH_ICONS_SCALE,
            RESOT_SWITCH_ICONS_SHEET_H * RESOT_SWITCH_ICONS_SCALE);
    }
    if (!made || !(copy = (uint32_t *)malloc(bytes))) return 0;
    memcpy(copy, made, bytes);
    free(*px); *px = copy;
    *w = RESOT_SWITCH_ICONS_SHEET_W * RESOT_SWITCH_ICONS_SCALE;
    *h = RESOT_SWITCH_ICONS_SHEET_H * RESOT_SWITCH_ICONS_SCALE;
    return 1;
}
#define RESOT_SWITCH_ICONS_AVAILABLE 1
#endif
#endif
#endif
