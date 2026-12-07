/* reSOT (Switch) - the settings menu.
 *
 * Minus and Plus pressed together open and close it (input_switch.c). While it
 * is open the game receives a neutral pad. Up/Down choose a row, A or
 * Left/Right change it, B (or Minus + Plus again) closes it. Rows:
 *   FPS counter   On / Off           (the runtime's FPS panel, fb_present.c)
 *   Frame cap     30 / 60 FPS        (xbox_SetFrameLimit)
 *   Resolution    480p / 540p / 720p (internal rendering, options_android.c)
 *   Infinite health On / Off         (the Prince's health kept full,
 *                                     port/game/resot_cheats.h)
 *   Infinite sand On / Off           (the dagger's sand tanks kept full,
 *                                     port/game/resot_cheats.h)
 * Values are kept in sdmc:/switch/rePOP/resot-options.ini.
 * The menu is drawn as the runtime's topmost panel (top left of the screen)
 * with the built-in font (font_switch.c). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern void resot_host_draw_text(uint32_t *bits, int w, int h, int x, int y,
                                 const char *text, uint32_t argb);
extern int  xbox_FramebufferFpsVisible(void);
extern void xbox_FramebufferToggleDebugPanel(void);

/* options_android.c (Switch section) */
extern int  resot_nx_opt_fps_cap(void);
extern void resot_nx_opt_set_fps_cap(int fps);
extern int  resot_nx_opt_resolution(void);
extern int  resot_nx_opt_resolution_count(void);
extern const char *resot_nx_opt_resolution_name(int i);
extern void resot_nx_opt_set_resolution(int i);
extern void resot_nx_opt_set_show_fps(int on);
extern int  resot_game_infinite_health(void);
extern void resot_nx_opt_set_infinite_health(int on);
extern int  resot_game_infinite_sand(void);
extern void resot_nx_opt_set_infinite_sand(int on);

enum { ROW_FPS_COUNTER, ROW_FPS_CAP, ROW_RESOLUTION, ROW_HEALTH, ROW_SAND, ROWS };
enum { PANEL_W = 470, PANEL_H = 236, ROW_Y = 44, ROW_STEP = 28, VALUE_X = 262 };

static volatile int s_open, s_row, s_dirty = 1;

int resot_nx_menu_is_open(void) { return s_open; }

/* Show or hide the FPS counter (without saving it). */
void resot_nx_fps_counter(int on)
{
    if ((xbox_FramebufferFpsVisible() != 0) != (on != 0))
        xbox_FramebufferToggleDebugPanel();
}

void resot_nx_menu_toggle(void)
{
    s_open = !s_open;
    s_dirty = 1;
    fprintf(stderr, "[MENU] settings menu %s\n", s_open ? "opened" : "closed");
}

/* Change the chosen row: dir +1 (A, Right) or -1 (Left). */
static void menu_change(int dir)
{
    switch (s_row) {
    case ROW_FPS_COUNTER: {
        int on = !xbox_FramebufferFpsVisible();
        resot_nx_fps_counter(on);
        resot_nx_opt_set_show_fps(on);
        fprintf(stderr, "[MENU] FPS counter %s\n", on ? "on" : "off");
        break;
    }
    case ROW_FPS_CAP: {
        int fps = resot_nx_opt_fps_cap() == 30 ? 60 : 30;
        resot_nx_opt_set_fps_cap(fps);
        fprintf(stderr, "[MENU] frame cap %d FPS\n", fps);
        break;
    }
    case ROW_RESOLUTION: {
        int n = resot_nx_opt_resolution_count();
        int i = (resot_nx_opt_resolution() + dir + n) % n;
        resot_nx_opt_set_resolution(i);
        fprintf(stderr, "[MENU] resolution %s\n", resot_nx_opt_resolution_name(i));
        break;
    }
    case ROW_HEALTH: {
        int on = !resot_game_infinite_health();
        resot_nx_opt_set_infinite_health(on);
        fprintf(stderr, "[MENU] infinite health %s\n", on ? "on" : "off");
        break;
    }
    case ROW_SAND: {
        int on = !resot_game_infinite_sand();
        resot_nx_opt_set_infinite_sand(on);
        fprintf(stderr, "[MENU] infinite sand %s\n", on ? "on" : "off");
        break;
    }
    }
    s_dirty = 1;
}

/* A key while the menu is open: 'u' 'd' 'l' 'r' 'a' 'b'. */
void resot_nx_menu_key(int key)
{
    if (!s_open) return;
    switch (key) {
    case 'u': s_row = (s_row + ROWS - 1) % ROWS; break;
    case 'd': s_row = (s_row + 1) % ROWS; break;
    case 'l': menu_change(-1); break;
    case 'r': case 'a': menu_change(+1); break;
    case 'b': resot_nx_menu_toggle(); break;
    }
    s_dirty = 1;
}

static void fill(uint32_t *bits, int x, int y, int w, int h, uint32_t argb)
{
    for (int j = y; j < y + h && j < PANEL_H; j++)
        for (int i = x; i < x + w && i < PANEL_W; i++)
            bits[j * PANEL_W + i] = argb;
}

/* The runtime's topmost panel while the menu is open (options_android.c). */
int resot_nx_menu_panel(const uint32_t **pixels, uint32_t *width, uint32_t *height)
{
    static uint32_t bits[PANEL_W * PANEL_H];
    const uint32_t text = 0xFFEBEFF8u, dim = 0xFF9AA4B8u, value = 0xFFFFD27Fu;
    if (!s_open) return 0;
    if (s_dirty) {
        static const char *const names[ROWS] = {"FPS counter", "Frame cap", "Resolution", "Infinite health", "Infinite sand"};
        char v[32];
        s_dirty = 0;
        fill(bits, 0, 0, PANEL_W, PANEL_H, 0xE8151C29u);
        fill(bits, 0, 0, PANEL_W, 2, 0xFFFFD27Fu);
        resot_host_draw_text(bits, PANEL_W, PANEL_H, 14, 12, "rePOP settings", value);
        for (int r = 0; r < ROWS; r++) {
            int y = ROW_Y + r * ROW_STEP;
            if (r == s_row) fill(bits, 6, y - 6, PANEL_W - 12, ROW_STEP - 2, 0xFF2E5F87u);
            resot_host_draw_text(bits, PANEL_W, PANEL_H, 18, y, names[r], text);
            switch (r) {
            case ROW_FPS_COUNTER: snprintf(v, sizeof v, "%s", xbox_FramebufferFpsVisible() ? "On" : "Off"); break;
            case ROW_FPS_CAP: snprintf(v, sizeof v, "%d FPS", resot_nx_opt_fps_cap()); break;
            case ROW_RESOLUTION: snprintf(v, sizeof v, "%s", resot_nx_opt_resolution_name(resot_nx_opt_resolution())); break;
            case ROW_HEALTH: snprintf(v, sizeof v, "%s", resot_game_infinite_health() ? "On" : "Off"); break;
            default: snprintf(v, sizeof v, "%s", resot_game_infinite_sand() ? "On" : "Off"); break;
            }
            if (r == s_row) {
                char sel[40];
                snprintf(sel, sizeof sel, "< %s >", v);
                resot_host_draw_text(bits, PANEL_W, PANEL_H, VALUE_X - 24, y, sel, value);
            } else
                resot_host_draw_text(bits, PANEL_W, PANEL_H, VALUE_X, y, v, value);
        }
        resot_host_draw_text(bits, PANEL_W, PANEL_H, 14, ROW_Y + ROWS * ROW_STEP + 8,
                             "Up/Down: choose  A: change", dim);
        resot_host_draw_text(bits, PANEL_W, PANEL_H, 14, ROW_Y + ROWS * ROW_STEP + 30,
                             "B or - and +: close", dim);
    }
    *pixels = bits; *width = PANEL_W; *height = PANEL_H;
    return 1;
}
