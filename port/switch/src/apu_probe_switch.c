/* reSOT (Switch): the APU's state for main_switch.c's periodic report.
 * A file of its own: apu_state.h (QEMU's vocabulary) and libnx's <switch.h>
 * both define names such as Mutex and Event. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "apu_state.h"
#include "apu_regs.h"

extern MCPXAPUState *g_apu_state;

void resot_nx_apu_report(unsigned long traps, unsigned long fails, uint32_t last_va, int last_write)
{
    MCPXAPUState *d = g_apu_state;
    if (!d) {
        fprintf(stderr, "[APU-NX] no APU state; %lu register traps, %lu failed\n", traps, fails);
        return;
    }
    fprintf(stderr, "[APU-NX] %lu register traps handled, %lu failed, last %s 0x%08X; "
            "FECTL=%08X SECTL=%08X ISTS=%08X IEN=%08X FECV=%08X GPRST=%08X; frame thread %s\n",
            traps, fails, last_write ? "write" : "read", last_va,
            d->regs[NV_PAPU_FECTL], d->regs[NV_PAPU_SECTL], d->regs[NV_PAPU_ISTS],
            d->regs[NV_PAPU_IEN], d->regs[NV_PAPU_FECV], d->gp.regs[NV_PAPU_GPRST],
            d->is_idle ? "idle" : "running");
}

/* The hang of the first Switch runs: DirectSound has the front end
 * free-running (FECTL) and waits for it, but SECTL's sample counter is off, so
 * apu_core.c never wakes the frame thread and nothing advances. If that state
 * holds for 10 s, start the thread once and say so. RESOT_APU_FORCE_START=0
 * turns this off, to compare. */
void resot_nx_apu_watch(void)
{
    static int quiet, forced;
    MCPXAPUState *d = g_apu_state;
    const char *e = getenv("RESOT_APU_FORCE_START");
    if (!d || forced || (e && *e == '0')) return;
    uint32_t fectl = d->regs[NV_PAPU_FECTL];
    int free_running = (fectl & NV_PAPU_FECTL_FEMETHMODE) == NV_PAPU_FECTL_FEMETHMODE_FREE_RUNNING && fectl;
    if (!(free_running && d->pause_requested)) { quiet = 0; return; }
    if (++quiet < 2) return;        /* two 5 s reports in a row */
    forced = 1;
    qemu_mutex_lock(&d->lock);
    d->pause_requested = false;
    qemu_cond_broadcast(&d->cond);
    qemu_mutex_unlock(&d->lock);
    fprintf(stderr, "[APU-NX] front end free-running but the frame thread asleep for 10 s "
            "(SECTL=%08X FECTL=%08X): frame thread started\n", d->regs[NV_PAPU_SECTL], fectl);
}
