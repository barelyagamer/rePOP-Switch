/* Diagnostic (-DRESOT_CALLTREE only): times every lifted call of the title thread as
 * a tree (who called whom, how often, how long) and writes it every 30 s. */
#ifdef RESOT_CALLTREE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

__thread int t_ct_depth = 1 << 20;             /* other threads: off */
typedef struct { uint32_t va, parent, child, next, calls, last_calls; uint64_t ticks, last; } Node;
#define MAXN 400000
static Node *s_n; static uint32_t s_used = 1, s_stack[64]; static uint64_t s_t0[64], s_next; static int s_files;

void resot_ct_title(void) { s_n = calloc(MAXN, sizeof *s_n); if (s_n) t_ct_depth = 0; }

static void dump(uint64_t now)
{
    char p[80]; snprintf(p, sizeof p, "sdmc:/switch/rePOP/logs/calltree-%d.txt", s_files++);
    FILE *f = fopen(p, "w"); if (!f) return;
    setvbuf(f, NULL, _IOFBF, 1 << 20);
    fprintf(f, "# nodes %u at %.1f s; node parent va calls ns\n", s_used, armTicksToNs(now) / 1e9);
    for (uint32_t i = 1; i < s_used; i++) {
        Node *n = &s_n[i];
        if (n->calls != n->last_calls) fprintf(f, "%u %u %08X %u %llu\n", i, n->parent, n->va,
            n->calls - n->last_calls, (unsigned long long)armTicksToNs(n->ticks - n->last));
        n->last_calls = n->calls; n->last = n->ticks;
    }
    fclose(f);
}
void resot_ct_enter(uint32_t va)
{
    int d = t_ct_depth;                        /* 1.. */
    uint32_t p = d > 1 ? s_stack[d - 1] : 0, i = s_n[p].child, prev = 0;
    while (i && s_n[i].va != va) { prev = i; i = s_n[i].next; }
    if (!i) {
        if (s_used < MAXN) { i = s_used++; s_n[i].va = va; s_n[i].parent = p; s_n[i].next = s_n[p].child; s_n[p].child = i; }
        else i = p;
    } else if (prev) { s_n[prev].next = s_n[i].next; s_n[i].next = s_n[p].child; s_n[p].child = i; }
    s_stack[d] = i; s_n[i].calls++;
    s_t0[d] = armGetSystemTick();
}
void resot_ct_leave(void)
{
    uint64_t now = armGetSystemTick(); int d = t_ct_depth + 1;
    s_n[s_stack[d]].ticks += now - s_t0[d];
    if (now > s_next) { uint64_t b = now; if (s_next) dump(now); s_next = b + armNsToTicks(30000000000ull);
        uint64_t lost = armGetSystemTick() - now; for (int k = 1; k < d; k++) s_t0[k] += lost; }
}
#endif
