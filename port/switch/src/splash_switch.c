/* rePOP for Switch: the boot splash ("Ported by Barely A Gamer", the YouTube
 * channel). About 5 seconds before the game starts, shown with the libnx
 * software framebuffer on the default window, which is released again before
 * the renderer (sdl_gpu_deko3d.cpp) makes its deko3d swapchain on it.
 *
 * The picture (1280x720, RGB) is port/switch/splash.rgb.z, zlib-compressed,
 * built from the channel's banner art by port/switch/tools/make_splash.swift.
 * A, B or + skips it; env.txt RESOT_SPLASH=0 turns it off. */
#include <switch.h>
#include <zlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const unsigned char resot_splash_z[];
extern const unsigned char resot_splash_z_end[];
extern u64 resot_nx_input_buttons_down(void);

#define SPLASH_W 1280
#define SPLASH_H 720
#define FADE_FRAMES 18          /* ~0.3 s at 60 Hz */
#define HOLD_NS 4400000000ull   /* the picture at full brightness: 5 s in all with the fades */

static void put_frame(Framebuffer *fb, const u8 *rgb, unsigned level /* 0..256 */)
{
    u32 stride;
    u32 *dst = (u32 *)framebufferBegin(fb, &stride);
    for (int y = 0; y < SPLASH_H; y++) {
        u32 *row = (u32 *)((u8 *)dst + (size_t)y * stride);
        const u8 *src = rgb + (size_t)y * SPLASH_W * 3;
        if (level >= 256) {
            for (int x = 0; x < SPLASH_W; x++, src += 3)
                row[x] = RGBA8_MAXALPHA(src[0], src[1], src[2]);
        } else {
            for (int x = 0; x < SPLASH_W; x++, src += 3)
                row[x] = RGBA8_MAXALPHA((src[0] * level) >> 8, (src[1] * level) >> 8, (src[2] * level) >> 8);
        }
    }
    framebufferEnd(fb);
}

static int skip_pressed(void)
{
    return (resot_nx_input_buttons_down() & (HidNpadButton_A | HidNpadButton_B | HidNpadButton_Plus)) != 0;
}

void resot_nx_splash(void)
{
    const char *env = getenv("RESOT_SPLASH");
    if (env && atoi(env) == 0) return;

    uLongf size = (uLongf)SPLASH_W * SPLASH_H * 3;
    u8 *rgb = malloc(size);
    if (!rgb) return;
    int zr = uncompress(rgb, &size, resot_splash_z, (uLong)(resot_splash_z_end - resot_splash_z));
    if (zr != Z_OK || size != (uLongf)SPLASH_W * SPLASH_H * 3) {
        fprintf(stderr, "[BOOT] splash: picture did not unpack (zlib %d), skipped\n", zr);
        free(rgb);
        return;
    }

    Framebuffer fb;
    Result rc = framebufferCreate(&fb, nwindowGetDefault(), SPLASH_W, SPLASH_H, PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        fprintf(stderr, "[BOOT] splash: framebuffer failed (0x%X), skipped\n", rc);
        free(rgb);
        return;
    }
    framebufferMakeLinear(&fb);

    u64 t0 = armTicksToNs(armGetSystemTick());
    int skipped = 0;
    for (int i = 1; i <= FADE_FRAMES && appletMainLoop(); i++) {
        put_frame(&fb, rgb, (unsigned)(i * 256 / FADE_FRAMES));
        if (skip_pressed()) { skipped = 1; break; }
    }
    if (!skipped) {
        u64 hold_end = armTicksToNs(armGetSystemTick()) + HOLD_NS;
        while (armTicksToNs(armGetSystemTick()) < hold_end && appletMainLoop()) {
            if (skip_pressed()) break;
            svcSleepThread(16000000);
        }
    }
    for (int i = FADE_FRAMES - 1; i >= 0 && appletMainLoop(); i--)
        put_frame(&fb, rgb, (unsigned)(i * 256 / FADE_FRAMES));

    framebufferClose(&fb);
    free(rgb);
    fprintf(stderr, "[BOOT] splash shown for %llu ms%s\n",
            (unsigned long long)((armTicksToNs(armGetSystemTick()) - t0) / 1000000),
            skipped ? " (skipped)" : "");
}
