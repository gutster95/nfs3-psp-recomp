/* Hang watchdog: the whole PSP (PSPLink included) froze several times - the game thread stops polling and nothing
 * else runs, so neither the log nor PSPLink's exprint helps. A thread at the highest user priority checks every
 * 500 ms whether the game thread still polls (core.c rt_poll); after 3 s without progress it writes what it can see
 * straight to the memory stick (ms0:/nfs3hang.txt; ms0:, not host0:, which needs PSPLink's USB threads),
 * once per hang, and keeps doing so every 10 s while the hang lasts. */
#include <stdio.h>
#include <string.h>
#include <pspkernel.h>
#include <pspge.h>
#include "rt.h"
#include "prof.h"

extern uint32_t g_watch_polls;          /* core.c: incremented by every rt_poll */
extern uint32_t g_vblank_count;
extern int g_sync_why;
extern uint32_t g_ge_syncs;
SceUID g_game_thid = -1;   /* main.c */

static void dump(const char *why, uint32_t polls, int n)
{
    SceUID f = sceIoOpen("ms0:/nfs3hang.txt", PSP_O_WRONLY | PSP_O_CREAT | PSP_O_APPEND, 0777);
    if (f < 0) return;
    char b[1024];
    int o = snprintf(b, sizeof b,
                     "%s #%d: time %u ms, vblank %u, polls %u, phase %d, sync_why %d, ge syncs %u, GE list status %d, "
                     "trace pos %u, last fns",
                     why, n, (unsigned)(now_us() / 1000), (unsigned)g_vblank_count, (unsigned)polls, g_phase, g_sync_why,
                     (unsigned)g_ge_syncs, sceGeDrawSync(1), (unsigned)g_trace_pos);
    if (g_game_thid >= 0) {   /* running/ready = a loop without polls, waiting = blocked in a system call */
        SceKernelThreadInfo ti;
        memset(&ti, 0, sizeof ti);
        ti.size = sizeof ti;
        if (sceKernelReferThreadStatus(g_game_thid, &ti) >= 0)
            o += snprintf(b + o, sizeof b - o, ", game thread status %d wait type %d wait id %08x prio %d",
                          (int)ti.status, (int)ti.waitType, (unsigned)ti.waitId, (int)ti.currentPriority);
    }
    for (int i = 1; i <= 8 && o < (int)sizeof b - 12; i++)
        o += snprintf(b + o, sizeof b - o, " %08x", (unsigned)g_trace[(g_trace_pos - i) & (TRACE_SIZE - 1)]);
    o += snprintf(b + o, sizeof b - o, "\n");
    sceIoWrite(f, b, o);
    sceIoClose(f);
}

static int watchdog_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    uint32_t last = g_watch_polls;
    uint64_t since = now_us(), told = 0;
    int n = 0;
    for (;;) {
        sceKernelDelayThread(500000);
        uint32_t p = g_watch_polls;
        uint64_t t = now_us();
        if (p != last) { last = p; since = t; told = 0; continue; }
        if (t - since >= 3000000 && (!told || t - told >= 10000000)) {
            told = t;
            dump("HANG", p, ++n);
        }
        /* unattended test runs (settings.txt autoexit): a hang that lasts must not leave the PSP stuck in the game -
         * back to PSPLink / the XMB (the game thread's own autoexit needs it to poll; a wait loop on the ME doesn't) */
        extern int g_autoexit;
        if (g_autoexit > 0 && t - since >= 8000000) {
            extern void me_stop(void);
            dump("HANG-EXIT", p, ++n);
            logf_("watchdog: no progress for 8 s - quitting (autoexit run)\n");
            me_stop();
            sceKernelDelayThread(300000);    /* the log writer */
            sceKernelExitGame();
        }
    }
    return 0;
}

void watchdog_start(void)
{
    SceUID t = sceKernelCreateThread("watchdog", watchdog_thread, 0x08, 0x2000, PSP_THREAD_ATTR_USER, 0);
    if (t >= 0) sceKernelStartThread(t, 0, 0);
}
