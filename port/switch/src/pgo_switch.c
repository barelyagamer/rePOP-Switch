/* reSOT (Switch) - profile collection of the PGO-instrumented build
 * (cmake -DRESOT_PGO=generate). In every other build these do nothing.
 *
 * The method is the one the Renut 360 ports use (renut_nx_ultimate_base,
 * app/src/banjo_pgo.cpp, from sa2-nx): GCC's usual libgcov dump (a .gcda per
 * object at exit, at the build machine's paths) does not fit the Switch (the
 * process is often closed from HOME, and those paths do not exist there). So
 * each object registers its counts in a section (-fprofile-info-section=
 * gcov_info) and this file streams them all into one file,
 * sdmc:/switch/rePOP/pgo/rePOP_pgo_<N>.stream (N = this session):
 *   - every 60 s (resot_pgo_tick from the main loop's 5 s report),
 *   - when the game loses focus (HOME) and at exit;
 * the whole session each time (the counts only grow), through a .tmp file, so
 * a dump cut short leaves the previous one. On the Mac,
 * port/switch/tools/pgo_merge.py turns the stream into .gcda files (gcov-tool
 * merge-stream) and fills in their summary; -DRESOT_PGO=use reads them. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(RESOT_PGO_GENERATE)
#include <gcov.h>
#include <pthread.h>
#include <sys/stat.h>
#include <switch.h>

extern const struct gcov_info *const __start_gcov_info[];
extern const struct gcov_info *const __stop_gcov_info[];

#define PGO_DIR "sdmc:/switch/rePOP/pgo"

static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static char s_file[160];
static u64 s_last;

typedef struct {
    FILE *f;
    int ok;
    void *alloc[64];
    int nalloc;
} pgo_stream;

static void pgo_write(const void *data, unsigned len, void *arg)
{
    pgo_stream *s = arg;
    if (s->ok && len && fwrite(data, 1, len, s->f) != len) s->ok = 0;
}

static void pgo_filename(const char *name, void *arg)
{
    __gcov_filename_to_gcfn(name, pgo_write, arg);
}

static void *pgo_allocate(unsigned len, void *arg)
{
    pgo_stream *s = arg;
    void *p = malloc(len ? len : 1);
    if (p && s->nalloc < 64) s->alloc[s->nalloc++] = p;
    return p;
}

static void pgo_pick_file(void)
{
    int n;
    struct stat st;
    mkdir(PGO_DIR, 0777);
    for (n = 1; n < 10000; n++) {
        char tmp[176];
        snprintf(s_file, sizeof s_file, PGO_DIR "/rePOP_pgo_%d.stream", n);
        snprintf(tmp, sizeof tmp, "%s.tmp", s_file);
        if (stat(s_file, &st) != 0 && stat(tmp, &st) != 0) return;
    }
    s_file[0] = 0;
}

void resot_pgo_dump(const char *why)
{
    static char buffer[1 << 20];
    const struct gcov_info *const *info = __start_gcov_info;
    const struct gcov_info *const *end = __stop_gcov_info;
    char tmp[176];
    pgo_stream s;
    int i, objects = 0;
    long size;
    pthread_mutex_lock(&s_lock);
    if (!s_file[0]) pgo_pick_file();
    if (!s_file[0]) { pthread_mutex_unlock(&s_lock); return; }
    snprintf(tmp, sizeof tmp, "%s.tmp", s_file);
    memset(&s, 0, sizeof s);
    s.ok = 1;
    s.f = fopen(tmp, "wb");
    if (!s.f) { pthread_mutex_unlock(&s_lock); return; }
    setvbuf(s.f, buffer, _IOFBF, sizeof buffer);
    __asm__("" : "+r"(info)); /* the compiler must not reason about the linker's symbols */
    for (; info != end && s.ok; ++info)
        if (*info) { __gcov_info_to_gcda(*info, pgo_filename, pgo_write, pgo_allocate, &s); objects++; }
    size = ftell(s.f);
    if (fclose(s.f) != 0) s.ok = 0;
    for (i = 0; i < s.nalloc; i++) free(s.alloc[i]);
    if (s.ok) {
        remove(s_file);
        if (rename(tmp, s_file) != 0) s.ok = 0;
    }
    fprintf(stderr, "[PGO] dump (%s): %d objects, %ld bytes to %s%s\n", why, objects, size, s_file,
            s.ok ? "" : " FAILED");
    s_last = armGetSystemTick();
    pthread_mutex_unlock(&s_lock);
}

void resot_pgo_tick(void)
{
    if (!s_last) s_last = armGetSystemTick();
    if (armGetSystemTick() - s_last >= armNsToTicks(60000000000ull)) resot_pgo_dump("60 s");
}

#else

void resot_pgo_dump(const char *why) { (void)why; }
void resot_pgo_tick(void) {}

#endif
