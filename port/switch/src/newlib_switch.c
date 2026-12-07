/* reSOT (Switch): what newlib and libnx lack for the runtime's POSIX layer.
 * pread/pwrite after street2-nx's switch/stubs.cpp: newlib has neither, and
 * the kernel's file layer reads at offsets from several threads, so the seek
 * and the transfer go together under one lock. */
#include <malloc.h>
#include <pthread.h>
#include <string.h>
#include <stdio.h>
#include <sys/types.h>
#include <unistd.h>

static pthread_mutex_t s_io = PTHREAD_MUTEX_INITIALIZER;

/* File I/O into or out of guest memory, through a 1 MB buffer of ordinary
 * heap memory. Guest memory is code memory (memory_switch.c), which the SD
 * card service cannot address: libnx falls back to reading it a small piece
 * at a time (fsdev_read_safe), one service call each, and a large read from
 * prince.bf took minutes. Other buffers go straight through. */
extern int resot_nx_in_reservation(const void *p, size_t n);
#define BOUNCE_BYTES (1u << 20)
static __thread unsigned char *t_bounce;

static unsigned char *bounce(void)
{
    if (!t_bounce) t_bounce = memalign(0x1000, BOUNCE_BYTES);
    return t_bounce;
}

ssize_t resot_nx_read(int fd, void *buf, size_t n)
{
    unsigned char *b;
    size_t done = 0;
    if (!resot_nx_in_reservation(buf, n) || !(b = bounce())) return read(fd, buf, n);
    while (done < n) {
        size_t want = n - done < BOUNCE_BYTES ? n - done : BOUNCE_BYTES;
        ssize_t got = read(fd, b, want);
        if (got < 0) return done ? (ssize_t)done : got;
        memcpy((unsigned char *)buf + done, b, (size_t)got);
        done += (size_t)got;
        if ((size_t)got < want) break;   /* end of file */
    }
    return (ssize_t)done;
}

ssize_t resot_nx_write(int fd, const void *buf, size_t n)
{
    unsigned char *b;
    size_t done = 0;
    if (!resot_nx_in_reservation(buf, n) || !(b = bounce())) return write(fd, buf, n);
    while (done < n) {
        size_t chunk = n - done < BOUNCE_BYTES ? n - done : BOUNCE_BYTES;
        memcpy(b, (const unsigned char *)buf + done, chunk);
        ssize_t put = write(fd, b, chunk);
        if (put < 0) return done ? (ssize_t)done : put;
        done += (size_t)put;
        if ((size_t)put < chunk) break;
    }
    return (ssize_t)done;
}

ssize_t pread(int fd, void *buf, size_t count, off_t offset)
{
    ssize_t n = -1;
    pthread_mutex_lock(&s_io);
    off_t at = lseek(fd, 0, SEEK_CUR);
    if (lseek(fd, offset, SEEK_SET) >= 0) n = resot_nx_read(fd, buf, count);
    if (at >= 0) lseek(fd, at, SEEK_SET);
    pthread_mutex_unlock(&s_io);
    return n;
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    ssize_t n = -1;
    pthread_mutex_lock(&s_io);
    off_t at = lseek(fd, 0, SEEK_CUR);
    if (lseek(fd, offset, SEEK_SET) >= 0) n = resot_nx_write(fd, buf, count);
    if (at >= 0) lseek(fd, at, SEEK_SET);
    pthread_mutex_unlock(&s_io);
    return n;
}

/* libnx gives newlib no thread_detach, so pthread_detach fails with ENOSYS
 * (street2-nx's stubs.cpp). The runtime's detached threads live as long as
 * the title; one that ends keeps its stack until the process exits. */
struct __pthread_t;
int __syscall_thread_detach(struct __pthread_t *t) { (void)t; return 0; }

/* ── libc functions newlib on libnx does not provide ─────────── */

#include <errno.h>
#include <malloc.h>
#include <stdint.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>
#include <switch.h>

/* The two names the runtime asks for: the page (4 KB on Horizon) and the
 * cores an application may run on (0-2; the fourth belongs to the system). */
long sysconf(int name)
{
    switch (name) {
    case _SC_PAGESIZE: return 0x1000;
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF: return 3;
    default: errno = EINVAL; return -1;
    }
}

int posix_memalign(void **out, size_t alignment, size_t size)
{
    void *p = memalign(alignment < sizeof(void *) ? sizeof(void *) : alignment, size);
    if (!p) return ENOMEM;
    *out = p;
    return 0;
}

/* mktime without the time zone: days since 1970 by the civil calendar. */
time_t timegm(struct tm *tm)
{
    long long y = tm->tm_year + 1900LL, m = tm->tm_mon + 1;
    if (m <= 2) { y--; m += 12; }
    long long era = (y >= 0 ? y : y - 399) / 400;
    long long yoe = y - era * 400;
    long long doy = (153 * (m - 3) + 2) / 5 + tm->tm_mday - 1;
    long long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}

/* The Xbox's free-space queries are answered from the SD card. */
int fstatvfs(int fd, struct statvfs *buf)
{
    FsFileSystem *fs = fsdevGetDeviceFileSystem("sdmc");
    s64 total = 0, free_bytes = 0;
    (void)fd;
    if (!fs || R_FAILED(fsFsGetTotalSpace(fs, "/", &total)) || R_FAILED(fsFsGetFreeSpace(fs, "/", &free_bytes))) {
        errno = ENOSYS;
        return -1;
    }
    memset(buf, 0, sizeof *buf);
    buf->f_bsize = buf->f_frsize = 0x8000;
    buf->f_blocks = (fsblkcnt_t)(total / 0x8000);
    buf->f_bfree = buf->f_bavail = (fsblkcnt_t)(free_bytes / 0x8000);
    buf->f_namemax = 255;
    return 0;
}

/* Spread threads over the application's cores (0-2), and allow each on all
 * of them, so Horizon can run a waiting thread elsewhere while another spins.
 * Horizon gives threads of one priority no time slices (only priorities 59
 * and 63 round-robin), so two threads sharing a core at the same priority
 * leave one stalled for as long as the other busy-waits. */
/* Every spread thread, for the sampler in main_switch.c. */
Handle g_resot_threads[64];
const char *g_resot_thread_kind[64];
volatile unsigned g_resot_thread_count;

void resot_nx_thread_spread(const char *who)
{
    static volatile unsigned next;
    unsigned n = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED);
    if (n < 64) {
        g_resot_threads[n] = threadGetCurHandle();
        g_resot_thread_kind[n] = who;
        __atomic_store_n(&g_resot_thread_count, n + 1, __ATOMIC_RELEASE);
    }
    /* The title thread owns core 0 and the NV2A executor core 1
     * (resot_nx_thread_boost); everything else -- audio, shader compiles, the
     * display thread, game workers -- prefers core 2 and moves only to an idle
     * core. Spread by creation order, the compiler and audio shared the
     * executor's core and the frame rate dipped whenever they ran. */
    int title = !strcmp(who, "title");
    s32 core = title ? 0 : 2;
    u32 mask = title ? 0x1 : 0x7;
    Result rc = svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, mask);
    if (n < 24 || R_FAILED(rc))
        fprintf(stderr, "[THREAD] %s thread %u: ideal core %d, mask 0x%X (0x%X)\n", who, n, (int)core, (unsigned)mask, rc);
}

/* Threads that stand in for hardware interrupts (the kernel timer thread:
 * vblank, DPCs, timers; the NV2A ack thread: busy-bit handshakes and the
 * push-buffer executor) one priority above the guest's threads. Horizon never
 * time-slices threads of equal priority, so a guest thread busy-waiting for
 * one of those bits (D3D's present waits for the vblank acknowledge) kept the
 * thread that clears it off its core: 3-4 fps on the console, fine in
 * Ryujinx, whose host OS time-slices. Like a real interrupt, these now
 * preempt the guest the moment they wake. */
void resot_nx_thread_boost(const char *who)
{
    s32 prio = 0x2C;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    Result rc = svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)(prio - 1));
    if (!strcmp(who, "nv2a-ack")) svcSetThreadCoreMask(CUR_THREAD_HANDLE, 1, 0x2);   /* the executor: core 1 alone */
    fprintf(stderr, "[THREAD] %s: priority 0x%X -> 0x%X (0x%X)\n", who, (unsigned)prio,
            (unsigned)(prio - 1), rc);
}

/* Host files the guest has open, by path, for sharing one descriptor between
 * guest handles. Horizon's file system refuses to open a file again while
 * another open of it can write (the Xbox title holds its raw Partition0.img
 * open and opens it once more: "open FAILED ... errno=5" on the console, the
 * save screen then waiting forever; macOS, under Ryujinx, allows it). On that
 * refusal kernel_file.c shares the open descriptor instead; reads and writes
 * through a shared descriptor go by explicit offset (pread/pwrite), and the
 * descriptor is closed with its last handle. */
#define SHARE_SLOTS 64
static struct { char path[512]; int fd; int refs; } s_share[SHARE_SLOTS];
static pthread_mutex_t s_share_lock = PTHREAD_MUTEX_INITIALIZER;

void resot_nx_file_opened(const char *path, int fd)
{
    pthread_mutex_lock(&s_share_lock);
    for (int i = 0; i < SHARE_SLOTS; i++)
        if (s_share[i].refs == 0) {
            snprintf(s_share[i].path, sizeof s_share[i].path, "%s", path);
            s_share[i].fd = fd;
            s_share[i].refs = 1;
            break;
        }
    pthread_mutex_unlock(&s_share_lock);
}

int resot_nx_file_share(const char *path)
{
    int fd = -1;
    pthread_mutex_lock(&s_share_lock);
    for (int i = 0; i < SHARE_SLOTS; i++)
        if (s_share[i].refs > 0 && !strcmp(s_share[i].path, path)) {
            s_share[i].refs++;
            fd = s_share[i].fd;
            break;
        }
    pthread_mutex_unlock(&s_share_lock);
    return fd;
}

/* 1: other handles still use fd (do not close it); 0: close it. */
int resot_nx_file_release(int fd)
{
    int keep = 0;
    pthread_mutex_lock(&s_share_lock);
    for (int i = 0; i < SHARE_SLOTS; i++)
        if (s_share[i].refs > 0 && s_share[i].fd == fd) {
            keep = --s_share[i].refs > 0;
            break;
        }
    pthread_mutex_unlock(&s_share_lock);
    return keep;
}

int resot_nx_file_shared(int fd)
{
    int shared = 0;
    pthread_mutex_lock(&s_share_lock);
    for (int i = 0; i < SHARE_SLOTS; i++)
        if (s_share[i].refs > 1 && s_share[i].fd == fd) { shared = 1; break; }
    pthread_mutex_unlock(&s_share_lock);
    return shared;
}

/* The lifted code is compiled with -mtp=el0 (CMakeLists.txt): it reads the
 * thread pointer from TPIDR_EL0 in one instruction instead of calling
 * __aarch64_read_tp, which was the title thread's largest single cost in the
 * console profile (4.6%, plus the call around every emulated-register access).
 * libnx keeps the pointer at tpidrro_el0+0x1F8 and leaves TPIDR_EL0 unused;
 * Horizon saves TPIDR_EL0 with each thread. Every thread copies it in before
 * running anything: main() calls this, and every pthread starts through the
 * --wrap'ed pthread_create below. */
void resot_nx_set_tp(void)
{
    uint64_t ro, tp;
    __asm__ volatile("mrs %0, tpidrro_el0" : "=r"(ro));
    tp = *(volatile uint64_t *)(uintptr_t)(ro + 0x1F8);
    __asm__ volatile("msr tpidr_el0, %0" : : "r"(tp) : "memory");
}

struct resot_thread_start { void *(*fn)(void *); void *arg; };
static void *resot_thread_entry(void *p)
{
    struct resot_thread_start s = *(struct resot_thread_start *)p;
    free(p);
    resot_nx_set_tp();
    return s.fn(s.arg);
}
int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    struct resot_thread_start *s = malloc(sizeof *s);
    int rc;
    if (!s) return 12; /* ENOMEM */
    s->fn = fn; s->arg = arg;
    rc = __real_pthread_create(t, a, resot_thread_entry, s);
    if (rc) free(s);
    return rc;
}

#ifdef RESOT_MEMSTAT
/* Diagnostic build only (cmake -DRESOT_MEMSTAT=ON): bytes compared and copied
 * per call site, for finding which memcmp/memcpy calls the executor's time
 * goes to (the profiler sees only the PC inside memcmp). */
extern int __real_memcmp(const void *, const void *, size_t);
extern void *__real_memcpy(void *, const void *, size_t);
extern void *__real_memmove(void *, const void *, size_t);
#define MS_SLOTS 1024
static struct { uintptr_t ra; uint64_t bytes, calls; } s_ms[3][MS_SLOTS];
static void ms_note(int k, uintptr_t ra, size_t n)
{
    unsigned h = (unsigned)((ra * 0x9E3779B97F4A7C15ull) >> 54);
    for (unsigned i = 0; i < MS_SLOTS; i++) {
        unsigned j = (h + i) & (MS_SLOTS - 1);
        if (s_ms[k][j].ra == ra || !s_ms[k][j].ra) {
            s_ms[k][j].ra = ra; s_ms[k][j].bytes += n; s_ms[k][j].calls++;
            return;
        }
    }
}
int __wrap_memcmp(const void *a, const void *b, size_t n)
{ ms_note(0, (uintptr_t)__builtin_return_address(0), n); return __real_memcmp(a, b, n); }
void *__wrap_memcpy(void *d, const void *s, size_t n)
{ ms_note(1, (uintptr_t)__builtin_return_address(0), n); return __real_memcpy(d, s, n); }
void *__wrap_memmove(void *d, const void *s, size_t n)
{ ms_note(2, (uintptr_t)__builtin_return_address(0), n); return __real_memmove(d, s, n); }
void resot_memstat_report(void)
{
    extern char __start__[];
    static const char *const kind[3] = {"memcmp", "memcpy", "memmove"};
    for (int k = 0; k < 3; k++) {
        uint64_t total = 0;
        for (int i = 0; i < MS_SLOTS; i++) total += s_ms[k][i].bytes;
        fprintf(stderr, "[MEMSTAT] %s: %llu KB since the last report; top callers (offset, KB, calls):",
                kind[k], (unsigned long long)(total >> 10));
        for (int t = 0; t < 12; t++) {
            int best = -1;
            for (int i = 0; i < MS_SLOTS; i++)
                if (s_ms[k][i].bytes && (best < 0 || s_ms[k][i].bytes > s_ms[k][best].bytes)) best = i;
            if (best < 0) break;
            fprintf(stderr, " %lx %llu %llu;", (unsigned long)(s_ms[k][best].ra - (uintptr_t)__start__),
                    (unsigned long long)(s_ms[k][best].bytes >> 10), (unsigned long long)s_ms[k][best].calls);
            s_ms[k][best].bytes = 0;   /* taken: not listed twice */
        }
        fprintf(stderr, "\n");
        for (int i = 0; i < MS_SLOTS; i++) { s_ms[k][i].bytes = 0; s_ms[k][i].calls = 0; }
    }
}
#endif
