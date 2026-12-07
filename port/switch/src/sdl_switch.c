/* reSOT (Switch): the part of SDL3's core API the shared runtime calls --
 * mutexes, conditions, atomics, threads, properties, errors, the performance
 * counter and the window -- on newlib's pthreads and libnx. No SDL code is
 * linked; the declarations are SDL3's own headers, so every signature here is
 * checked against them. The GPU half is sdl_gpu_deko3d.cpp. */
#include <SDL3/SDL.h>
#include <switch.h>

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── errors and log ─────────────────────────────────────────── */

static __thread char t_error[256];

bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t_error, sizeof t_error, fmt, ap);
    va_end(ap);
    return false;
}

const char *SDL_GetError(void) { return t_error; }

static SDL_LogOutputFunction s_log_fn;
static void *s_log_data;
void SDL_SetLogOutputFunction(SDL_LogOutputFunction callback, void *userdata)
{
    s_log_fn = callback;
    s_log_data = userdata;
}

void resot_sdl_log(const char *text)
{
    if (s_log_fn) s_log_fn(s_log_data, SDL_LOG_CATEGORY_GPU, SDL_LOG_PRIORITY_INFO, text);
    else fprintf(stderr, "[SDL] %s\n", text);
}

/* ── time ───────────────────────────────────────────────────── */

Uint64 SDL_GetPerformanceCounter(void) { return armGetSystemTick(); }
Uint64 SDL_GetPerformanceFrequency(void) { return armGetSystemTickFreq(); }

/* ── atomics ────────────────────────────────────────────────── */

int SDL_GetAtomicInt(SDL_AtomicInt *a) { return __atomic_load_n(&a->value, __ATOMIC_SEQ_CST); }
int SDL_SetAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_exchange_n(&a->value, v, __ATOMIC_SEQ_CST); }
int SDL_AddAtomicInt(SDL_AtomicInt *a, int v) { return __atomic_fetch_add(&a->value, v, __ATOMIC_SEQ_CST); }

/* ── mutexes and conditions (SDL's mutexes are recursive) ───── */

struct SDL_Mutex { pthread_mutex_t m; };
struct SDL_Condition { pthread_cond_t c; };

SDL_Mutex *SDL_CreateMutex(void)
{
    SDL_Mutex *m = malloc(sizeof *m);
    pthread_mutexattr_t a;
    if (!m) return NULL;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->m, &a);
    pthread_mutexattr_destroy(&a);
    return m;
}
void SDL_LockMutex(SDL_Mutex *m) { if (m) pthread_mutex_lock(&m->m); }
void SDL_UnlockMutex(SDL_Mutex *m) { if (m) pthread_mutex_unlock(&m->m); }
void SDL_DestroyMutex(SDL_Mutex *m) { if (m) { pthread_mutex_destroy(&m->m); free(m); } }

SDL_Condition *SDL_CreateCondition(void)
{
    SDL_Condition *c = malloc(sizeof *c);
    if (c) pthread_cond_init(&c->c, NULL);
    return c;
}
void SDL_DestroyCondition(SDL_Condition *c) { if (c) { pthread_cond_destroy(&c->c); free(c); } }
void SDL_SignalCondition(SDL_Condition *c) { if (c) pthread_cond_signal(&c->c); }
void SDL_BroadcastCondition(SDL_Condition *c) { if (c) pthread_cond_broadcast(&c->c); }
void SDL_WaitCondition(SDL_Condition *c, SDL_Mutex *m) { pthread_cond_wait(&c->c, &m->m); }
bool SDL_WaitConditionTimeout(SDL_Condition *c, SDL_Mutex *m, Sint32 ms)
{
    struct timespec ts;
    if (ms < 0) { pthread_cond_wait(&c->c, &m->m); return true; }
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(&c->c, &m->m, &ts) == 0;
}

/* ── threads ────────────────────────────────────────────────── */

struct SDL_Thread { pthread_t t; SDL_ThreadFunction fn; void *data; int status; };

static void *thread_main(void *arg)
{
    SDL_Thread *t = arg;
    extern void resot_nx_thread_spread(const char *who);
    resot_nx_thread_spread("renderer");
    /* RE-SoT (console runs 47/48, ~100 ms frames each time a vertex program was
     * translated): the renderer's threads are the shader compiler ("resot-pso"),
     * which runs glslang, SPIRV-Cross and uam for 50-150 ms at a time. With mask
     * 0x7 Horizon moved it onto core 0 whenever the title thread blocked for a
     * moment (a KickOff or flip wait), and at the title's own priority it was
     * never preempted there: the title thread sat out the whole compile (spike
     * samples: title thread waiting, a frame of 100-400 ms). Core 2 only, one
     * step below the default priority, so the title (core 0), the executor
     * (core 1) and audio are never held up by a compile. */
    {
        s32 prio = 0x3B;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 0x4);
        if (prio < 0x3F) svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)(prio + 1));
    }
    t->status = t->fn(t->data);
    return NULL;
}

/* The renderer's pipeline workers compile shaders on these threads; uam's
 * Mesa front end and nv50_ir recurse deeply (8 MB, as street2-nx gives its
 * compile thread). */
SDL_Thread *SDL_CreateThreadRuntime(SDL_ThreadFunction fn, const char *name, void *data,
                                    SDL_FunctionPointer begin, SDL_FunctionPointer end)
{
    SDL_Thread *t = calloc(1, sizeof *t);
    pthread_attr_t a;
    (void)name; (void)begin; (void)end;
    if (!t) return NULL;
    t->fn = fn;
    t->data = data;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8u << 20);
    if (pthread_create(&t->t, &a, thread_main, t) != 0) { free(t); t = NULL; }
    pthread_attr_destroy(&a);
    return t;
}

void SDL_WaitThread(SDL_Thread *t, int *status)
{
    if (!t) return;
    pthread_join(t->t, NULL);
    if (status) *status = t->status;
    free(t);
}

/* ── properties ─────────────────────────────────────────────── */

#define MAX_PROPS 64
#define MAX_PROP_ITEMS 32
typedef struct {
    char name[64];
    int type;                 /* 1 pointer, 2 string, 3 number, 4 boolean */
    void *pointer;
    char string[128];
    Sint64 number;
    bool boolean;
} PropItem;
typedef struct { int used; PropItem items[MAX_PROP_ITEMS]; } PropSet;
static PropSet s_props[MAX_PROPS];
static pthread_mutex_t s_props_lock = PTHREAD_MUTEX_INITIALIZER;

SDL_PropertiesID SDL_CreateProperties(void)
{
    pthread_mutex_lock(&s_props_lock);
    for (int i = 0; i < MAX_PROPS; i++)
        if (!s_props[i].used) {
            memset(&s_props[i], 0, sizeof s_props[i]);
            s_props[i].used = 1;
            pthread_mutex_unlock(&s_props_lock);
            return (SDL_PropertiesID)(i + 1);
        }
    pthread_mutex_unlock(&s_props_lock);
    return 0;
}

void SDL_DestroyProperties(SDL_PropertiesID id)
{
    if (id >= 1 && id <= MAX_PROPS) s_props[id - 1].used = 0;
}

static PropItem *prop(SDL_PropertiesID id, const char *name, int create)
{
    if (id < 1 || id > MAX_PROPS || !s_props[id - 1].used || !name) return NULL;
    PropSet *s = &s_props[id - 1];
    for (int i = 0; i < MAX_PROP_ITEMS; i++)
        if (s->items[i].type && !strcmp(s->items[i].name, name)) return &s->items[i];
    if (!create) return NULL;
    for (int i = 0; i < MAX_PROP_ITEMS; i++)
        if (!s->items[i].type) {
            snprintf(s->items[i].name, sizeof s->items[i].name, "%s", name);
            return &s->items[i];
        }
    return NULL;
}

bool SDL_SetPointerProperty(SDL_PropertiesID id, const char *name, void *value)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 1);
    if (p) { p->type = 1; p->pointer = value; }
    pthread_mutex_unlock(&s_props_lock);
    return p != NULL;
}
bool SDL_SetStringProperty(SDL_PropertiesID id, const char *name, const char *value)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 1);
    if (p) { p->type = 2; snprintf(p->string, sizeof p->string, "%s", value ? value : ""); }
    pthread_mutex_unlock(&s_props_lock);
    return p != NULL;
}
bool SDL_SetNumberProperty(SDL_PropertiesID id, const char *name, Sint64 value)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 1);
    if (p) { p->type = 3; p->number = value; }
    pthread_mutex_unlock(&s_props_lock);
    return p != NULL;
}
bool SDL_SetBooleanProperty(SDL_PropertiesID id, const char *name, bool value)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 1);
    if (p) { p->type = 4; p->boolean = value; }
    pthread_mutex_unlock(&s_props_lock);
    return p != NULL;
}
void *SDL_GetPointerProperty(SDL_PropertiesID id, const char *name, void *fallback)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 0);
    void *r = p && p->type == 1 ? p->pointer : fallback;
    pthread_mutex_unlock(&s_props_lock);
    return r;
}
const char *SDL_GetStringProperty(SDL_PropertiesID id, const char *name, const char *fallback)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 0);
    const char *r = p && p->type == 2 ? p->string : fallback;
    pthread_mutex_unlock(&s_props_lock);
    return r;
}
Sint64 SDL_GetNumberProperty(SDL_PropertiesID id, const char *name, Sint64 fallback)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 0);
    Sint64 r = p && p->type == 3 ? p->number : fallback;
    pthread_mutex_unlock(&s_props_lock);
    return r;
}
bool SDL_GetBooleanProperty(SDL_PropertiesID id, const char *name, bool fallback)
{
    pthread_mutex_lock(&s_props_lock);
    PropItem *p = prop(id, name, 0);
    bool r = p && p->type == 4 ? p->boolean : fallback;
    pthread_mutex_unlock(&s_props_lock);
    return r;
}

/* ── the window: the applet's default NWindow ───────────────── */

struct SDL_Window {
    volatile int width, height;
    volatile unsigned epoch;    /* bumped on a docked/handheld change */
    SDL_PropertiesID props;
};
static SDL_Window s_window;

void *resot_nx_window(int width, int height)
{
    s_window.width = width;
    s_window.height = height;
    s_window.props = SDL_CreateProperties();
    /* nv2a_hw_native.inc checks the Android surface pointer before reclaiming
     * a presentation window; the NWindow never goes away here. */
    SDL_SetPointerProperty(s_window.props, SDL_PROP_WINDOW_ANDROID_SURFACE_POINTER, nwindowGetDefault());
    return &s_window;
}

void resot_nx_window_resize(int width, int height)
{
    s_window.width = width;
    s_window.height = height;
    __atomic_add_fetch(&s_window.epoch, 1, __ATOMIC_SEQ_CST);
}

unsigned resot_nx_window_epoch(SDL_Window *w) { return __atomic_load_n(&w->epoch, __ATOMIC_SEQ_CST); }

bool SDL_GetWindowSizeInPixels(SDL_Window *w, int *width, int *height)
{
    if (!w) return SDL_SetError("no window");
    if (width) *width = w->width;
    if (height) *height = w->height;
    return true;
}

SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *w)
{
    (void)w;
    return SDL_WINDOW_FULLSCREEN;
}

SDL_PropertiesID SDL_GetWindowProperties(SDL_Window *w) { return w ? w->props : 0; }
