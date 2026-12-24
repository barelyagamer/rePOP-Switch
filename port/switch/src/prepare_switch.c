/* rePOP: first-run shader preparation (RE-SoT, 2026-12-23, ported from reWW).
 *
 * Every program the game can ask for is compiled here, at boot, after the splash
 * and before the game starts, behind a progress screen; the result is kept in
 * sdmc:/switch/rePOP/shadercache/shaders.pack, so it happens once. When nothing is
 * missing the screen never appears. A program first met while playing is drawn by
 * the reference programs until it is compiled, which makes the first visit to an
 * area stutter.
 *
 * Surface programs ("specialized combiners") are generated from our own template
 * and a key of register-combiner settings: the built-in list (combiner_list.c) and
 * the keys this console met (shadercache/combiners.txt, nv2a_hw_native.inc).
 *
 * Vertex programs are the game's own, so none ship with the port: they are read
 * from the player's game files. game/shaders.bin holds them: records of {4-byte id,
 * size, 2078h | instructions << 16, NV2A instructions} (Warrior Within's id is 8
 * bytes). Any made elsewhere are learnt in shadercache/vertex.txt.
 *
 * RESOT_PREPARE=0 skips this; B (or +) on the screen skips the rest until the
 * next start.
 */
#include <switch.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define KEY_WORDS 41   /* RESOT_PS_KEY_WORDS (resot_native_combiner.h) */
#define SCREEN_W 1280
#define SCREEN_H 720

extern const uint32_t resot_builtin_combiners[][KEY_WORDS];
extern const unsigned resot_builtin_combiner_count;
extern const unsigned resot_builtin_combiner_met;   /* the first ones of the list were met while playing */
extern void nv2a_ng_combiner_canonical(uint32_t key[KEY_WORDS]);
extern int nv2a_ng_combiner_cached(const uint32_t key[KEY_WORDS]);
extern uint32_t nv2a_ng_pack_vertex(const uint32_t *raw, uint32_t count, uint32_t *packed);
extern uint64_t nv2a_ng_vertex_key(const uint32_t *packed, uint32_t count);
extern int nv2a_ng_vertex_cached(uint64_t key);
extern int nv2a_ng_prepare_vertex(const uint32_t *packed, uint32_t count);
extern void resot_dk_prep_begin(void);
extern unsigned resot_dk_prep_end(int drop, unsigned *failed, double *uam_seconds);
extern unsigned resot_dk_prep_count(void);
extern int nv2a_ng_prepare_combiner(const uint32_t key[KEY_WORDS]);
extern void resot_dk_src_cache_wait(void);
extern u64 resot_nx_input_buttons_down(void);
extern void resot_host_draw_text(uint32_t *bits, int w, int h, int x, int y, const char *text, uint32_t argb);

typedef struct { uint32_t w[KEY_WORDS]; } Key;
static Key *s_keys;
static unsigned s_count, s_cap;
static volatile unsigned s_refused;       /* never reached the compiler thread */
static volatile int s_stop, s_finished;

#define VS_MAX 136                        /* NV2A_VSH_SLOTS */
typedef struct { uint64_t key; uint32_t count, *packed; } Vertex;
static Vertex *s_vs;
static unsigned s_vs_count, s_vs_cap;
static uint64_t *s_vs_seen;               /* open addressing, 0 = free */
#define VS_SEEN 8192u

static unsigned s_met;    /* how many of s_keys were met while playing */

static void add_key(const uint32_t *words, int listed)
{
    uint32_t w[KEY_WORDS];
    memcpy(w, words, sizeof w);
    nv2a_ng_combiner_canonical(w);
    /* the built-in list is canonical and holds each key once (make_combiner_list.py) */
    for (unsigned i = 0; !listed && i < s_count; i++)
        if (!memcmp(s_keys[i].w, w, sizeof w)) return;
    if (s_count == s_cap) {
        unsigned cap = s_cap ? s_cap * 2 : 256;
        Key *k = realloc(s_keys, cap * sizeof *k);
        if (!k) return;
        s_keys = k; s_cap = cap;
    }
    memcpy(s_keys[s_count++].w, w, sizeof s_keys[0].w);
}

static void read_log(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[600];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        uint32_t w[KEY_WORDS];
        char *p = line, *end;
        int n = 0;
        if (strncmp(p, "c1", 2)) continue;
        p += 2;
        for (; n < KEY_WORDS; n++) {
            unsigned long v = strtoul(p, &end, 16);
            if (end == p) break;
            w[n] = (uint32_t)v; p = end;
        }
        if (n == KEY_WORDS) add_key(w, 0);
    }
    fclose(f);
}

/* Adds a packed program unless it was listed already or is compiled. Returns 1
 * for one not seen before. */
static int add_vertex(const uint32_t *packed, uint32_t count)
{
    uint64_t key = nv2a_ng_vertex_key(packed, count);
    unsigned at = (unsigned)(key >> 20) & (VS_SEEN - 1), probes = 0;
    if (!key || !s_vs_seen) return 0;
    while (s_vs_seen[at]) {
        if (s_vs_seen[at] == key || ++probes >= VS_SEEN - 1) return 0;
        at = (at + 1) & (VS_SEEN - 1);
    }
    s_vs_seen[at] = key;
    if (nv2a_ng_vertex_cached(key)) return 1;
    if (s_vs_count == s_vs_cap) {
        unsigned cap = s_vs_cap ? s_vs_cap * 2 : 512;
        Vertex *v = realloc(s_vs, cap * sizeof *v);
        if (!v) return 1;
        s_vs = v; s_vs_cap = cap;
    }
    uint32_t *copy = malloc((size_t)count * 16);
    if (!copy) return 1;
    memcpy(copy, packed, (size_t)count * 16);
    s_vs[s_vs_count++] = (Vertex){key, count, copy};
    return 1;
}

static unsigned read_game_programs(const char *game_dir)
{
    char path[600];
    uint32_t packed[VS_MAX * 4], raw[VS_MAX * 4];
    unsigned found = 0, records = 0;
    uint8_t *data = NULL;
    long n = 0, at = 0;
    snprintf(path, sizeof path, "%s/shaders.bin", game_dir);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[PREPARE] %s: not found; vertex programs build while playing\n", path); return 0; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n > 0 && n <= (16 << 20) && (data = malloc((size_t)n)) != NULL && fread(data, 1, (size_t)n, f) != (size_t)n) n = 0;
    fclose(f);
    while (data && at + 12 <= n) {   /* SoT: {4-byte id, size, header, instructions} */
        uint32_t size, head, count;
        memcpy(&size, data + at + 4, 4);
        memcpy(&head, data + at + 8, 4);
        count = head >> 16;
        if ((head & 0xFFFFu) != 0x2078u || !count || count > VS_MAX || size != 4 + count * 16 || size > (uint32_t)(n - at - 8)) break;
        memcpy(raw, data + at + 12, (size_t)count * 16);
        records++;
        count = nv2a_ng_pack_vertex(raw, count, packed);
        if (count) found += (unsigned)add_vertex(packed, count);
        at += 8 + (long)size;
    }
    if (at != n) fprintf(stderr, "[PREPARE] shaders.bin: stopped at %ld of %ld bytes\n", at, n);
    free(data);
    fprintf(stderr, "[PREPARE] shaders.bin: %u records, %u different programs\n", records, found);
    return found;
}

static unsigned read_vertex_log(const char *path)
{
    static char line[VS_MAX * 4 * 9 + 16];
    uint32_t w[VS_MAX * 4];
    unsigned found = 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        char *p = line, *end;
        int n = 0;
        if (strncmp(p, "v1", 2)) continue;
        for (p += 2; n < VS_MAX * 4; n++) {
            unsigned long v = strtoul(p, &end, 16);
            if (end == p) break;
            w[n] = (uint32_t)v; p = end;
        }
        if (n >= 4 && n % 4 == 0 && (w[n - 4] & (1u << 26))) found += (unsigned)add_vertex(w, (uint32_t)n / 4);
    }
    fclose(f);
    return found;
}

static void *worker(void *arg)
{
    (void)arg;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 0x4);   /* uam's thread has core 1 */
    /* Most needed first, for a player who skips: surfaces met while playing, the
     * game's vertex programs, then the surfaces the game could still ask for
     * (normally all in the shader pack that comes with a release). */
    for (unsigned i = 0; i < s_met && !s_stop; i++)
        if (!nv2a_ng_prepare_combiner(s_keys[i].w)) s_refused++;
    for (unsigned i = 0; i < s_vs_count && !s_stop; i++)
        if (!nv2a_ng_prepare_vertex(s_vs[i].packed, s_vs[i].count)) s_refused++;
    for (unsigned i = s_met; i < s_count && !s_stop; i++)
        if (!nv2a_ng_prepare_combiner(s_keys[i].w)) s_refused++;
    s_finished = 1;
    return NULL;
}

static void fill(uint32_t *px, unsigned stride, int x, int y, int w, int h, uint32_t c)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++) px[(size_t)j * stride + i] = c;
}

static void text_c(uint32_t *canvas, int y, const char *s, uint32_t argb)
{
    resot_host_draw_text(canvas, SCREEN_W, SCREEN_H, (SCREEN_W - (int)strlen(s) * 12) / 2, y, s, argb);
}

/* Text is drawn by font_switch.c into a packed ARGB buffer; the framebuffer
 * wants RGBA8 (R in the low byte) with its own stride. */
static void draw(Framebuffer *fb, uint32_t *canvas, unsigned done, unsigned total, double elapsed)
{
    char line[96];
    u32 stride;
    uint32_t *dst;
    memset(canvas, 0, (size_t)SCREEN_W * SCREEN_H * 4);
    text_c(canvas, 300, "Preparing shaders for smooth play", 0xFFE8D8B0u);
    text_c(canvas, 330, "This happens once: on the first start, or after an update", 0xFFA0A0A0u);
    if (done >= 30 && done < total) {
        unsigned left = (unsigned)(elapsed / done * (total - done) + 0.5);
        if (left >= 90) snprintf(line, sizeof line, "%u / %u   about %u minutes left", done, total, (left + 30) / 60);
        else snprintf(line, sizeof line, "%u / %u   about %u seconds left", done, total, (left + 5) / 10 * 10);
    } else snprintf(line, sizeof line, "%u / %u", done, total);
    text_c(canvas, 400, line, 0xFFA0A0A0u);
    text_c(canvas, 450, "B: skip for now (the game may stutter; the rest is built next time)", 0xFF707070u);
    fill(canvas, SCREEN_W, 340, 370, 600, 16, 0xFF303030u);
    if (total) fill(canvas, SCREEN_W, 340, 370, (int)(600ull * done / total), 16, 0xFFC09040u);
    dst = (uint32_t *)framebufferBegin(fb, &stride);
    for (int y = 0; y < SCREEN_H; y++) {
        uint32_t *row = (uint32_t *)((uint8_t *)dst + (size_t)y * stride);
        const uint32_t *src = canvas + (size_t)y * SCREEN_W;
        for (int x = 0; x < SCREEN_W; x++) {
            uint32_t c = src[x];
            row[x] = RGBA8_MAXALPHA((c >> 16) & 255, (c >> 8) & 255, c & 255);
        }
    }
    framebufferEnd(fb);
}

static void forget_lists(void)
{
    for (unsigned i = 0; i < s_vs_count; i++) free(s_vs[i].packed);
    free(s_vs); s_vs = NULL; s_vs_count = s_vs_cap = 0;
    free(s_vs_seen); s_vs_seen = NULL;
    free(s_keys); s_keys = NULL; s_count = s_cap = 0;
}

static unsigned progress(unsigned total)
{
    unsigned n = resot_dk_prep_count() + s_refused;
    return n < total ? n : total;
}

void resot_nx_prepare_shaders(const char *game_dir)
{
    const char *env = getenv("RESOT_PREPARE");
    u64 t0 = armGetSystemTick(), t1;
    unsigned listed, missing = 0, programs, total, built, failed = 0;
    double uam_seconds = 0;
    if (env && *env == '0') return;
    mkdir("shadercache", 0777);
    for (unsigned i = 0; i < resot_builtin_combiner_count; i++) add_key(resot_builtin_combiners[i], 1);
    read_log("shadercache/combiners.txt");
    listed = s_count;
    resot_dk_src_cache_wait();
    for (unsigned i = 0; i < s_count; i++)       /* keep only the missing ones, in order */
        if (!nv2a_ng_combiner_cached(s_keys[i].w)) {
            if (i < resot_builtin_combiner_met) s_met = missing + 1;
            s_keys[missing++] = s_keys[i];
        }
    s_count = missing;
    s_vs_seen = calloc(VS_SEEN, sizeof *s_vs_seen);
    programs = read_game_programs(game_dir);
    programs += read_vertex_log("shadercache/vertex.txt");
    total = s_count + s_vs_count;
    fprintf(stderr, "[PREPARE] %u combiners listed (%u built in), %u not cached; %u vertex programs, %u not cached (%.0f ms to check)\n",
            listed, resot_builtin_combiner_count, missing, programs, s_vs_count, armTicksToNs(armGetSystemTick() - t0) / 1e6);
    if (!total) { forget_lists(); return; }

    pthread_t thread;
    pthread_attr_t attr;
    t1 = armGetSystemTick();
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    resot_dk_prep_begin();
    if (pthread_create(&thread, &attr, worker, NULL) != 0) {
        pthread_attr_destroy(&attr);
        resot_dk_prep_end(1, NULL, NULL);
        forget_lists();
        fprintf(stderr, "[PREPARE] no worker thread: shaders build while playing\n");
        return;
    }
    pthread_attr_destroy(&attr);

    Framebuffer fb;
    uint32_t *canvas = malloc((size_t)SCREEN_W * SCREEN_H * 4);
    int shown = canvas && R_SUCCEEDED(framebufferCreate(&fb, nwindowGetDefault(), SCREEN_W, SCREEN_H,
                                                         PIXEL_FORMAT_RGBA_8888, 2));
    if (shown) framebufferMakeLinear(&fb);
    appletSetMediaPlaybackState(true);           /* no auto sleep or dimming meanwhile */
    while (!s_finished || (!s_stop && progress(total) < total)) {
        if (!appletMainLoop()) { s_stop = 1; break; }
        if (resot_nx_input_buttons_down() & (HidNpadButton_B | HidNpadButton_Plus)) s_stop = 1;
        if (shown) draw(&fb, canvas, progress(total), total, armTicksToNs(armGetSystemTick() - t1) / 1e9);
        svcSleepThread(66000000ll);
    }
    pthread_join(thread, NULL);
    built = resot_dk_prep_end(s_stop, &failed, &uam_seconds);
    appletSetMediaPlaybackState(false);
    if (shown) {
        const char *hold = getenv("RESOT_PREPARE_HOLD");   /* test aid: ms to keep the screen up */
        u64 end = armGetSystemTick() + armNsToTicks((u64)(hold ? atoi(hold) : 0) * 1000000ull);
        do { draw(&fb, canvas, progress(total), total, armTicksToNs(armGetSystemTick() - t1) / 1e9); svcSleepThread(33000000ll); }
        while (armGetSystemTick() < end && appletMainLoop());
        framebufferClose(&fb);
    }
    free(canvas);
    fprintf(stderr, "[PREPARE] built %u of %u (%u failed)%s in %.1f s (%.1f s of it uam)\n", built, total, failed + s_refused,
            s_stop ? ", skipped by the player" : "", armTicksToNs(armGetSystemTick() - t1) / 1e9, uam_seconds);
    forget_lists();
}
