/* NFS3 PSP runtime entry point. */
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <pspkernel.h>
#include <pspdebug.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspiofilemgr.h>
#include <psppower.h>
#include "rt.h"
#include "game.h"
#include "gpu.h"
#include "cdrom.h"
#include "sio.h"
#include "card.h"
#include "spu.h"
#include "ge.h"
#include "prof.h"
#include "me.h"
#include <stdio.h>

PSP_MODULE_INFO("NFS3PSP", 0, 0, 1);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);
PSP_MAIN_THREAD_STACK_SIZE_KB(4096);
PSP_HEAP_SIZE_KB(-2048);

static PsxCpu g_cpu;

/* the EXE's LBA on the disc (game.h, profiles.py exe_lba); it is read from the pack */
#define EXE_LBA NFS3_EXE_LBA

static int load_exe(void)
{
    static uint8_t hdr[2048];
    if (!cdrom_read_data(EXE_LBA, 1, hdr) || memcmp(hdr, "PS-X EXE", 8)) return 0;
    uint32_t pc0 = *(uint32_t *)(hdr + 0x10), taddr = *(uint32_t *)(hdr + 0x18), tsize = *(uint32_t *)(hdr + 0x1C);
    if (tsize > 0x1F0000 || (tsize & 2047)) return 0;
    if (!cdrom_read_data(EXE_LBA + 1, tsize / 2048, g_ram + (taddr & 0x1FFFFF))) return 0;
    logf_("%s: pc0=%08x text=%08x size=%08x\n", NFS3_EXE_NAME, (unsigned)pc0,
          (unsigned)taddr, (unsigned)tsize);
    return 1;
}

/* Optional settings.txt next to the EBOOT, lines "name=value" (test and debug options, the settings menu). */
int g_snap_at[2];   /* settings.txt snap_at1/2 (gpuvbl.c) */
int g_shot_at[2];   /* settings.txt shot_at / shot_every (gpuvbl.c) */
int g_shot_max;
int g_burst_at[2];  /* settings.txt burst_at / burst_at2 (gpuvbl.c) */     /* settings.txt shot_max (default 16) */
int g_crack_grow10;   /* settings.txt crack_grow (tenths of a PSP pixel) */
int g_log_prio;   /* settings.txt log_prio (log.c), 0 = keep 0x48 */

static void load_settings(void)
{
    extern int g_reverb, g_pad_analog, g_audio, g_autoexit, g_frames_forced, g_show_fps, g_gebench,
        g_membench, g_varena_uncached, g_walklog, g_gedump, g_gebenchfile, g_varena_edram, g_sharp, g_async_present,
        g_list_uncached, g_me_gpu, g_cd_prefetch, g_lr_shift, g_period_us, g_cd_pause_us, g_cd_seek_us,
        g_cd_first_us, g_card_event_us, g_cd_ack_us, g_cd_legacy, g_me_snapshot, g_snap_at[2], g_sw8, g_tw_ge_on, g_rec_record, g_rec_play, g_bench_stage, g_draw_kick, g_crack_fix, g_flatlog, g_crack_grow10, g_me_async, g_swizzle, g_me_ahead, g_tbdiag, g_me_cached, g_copylog, g_texfresh;
    /* all values are integers (0/1 for switches) */
    static const struct { const char *name; int *var; } opts[] = {
        {"widescreen", &g_widescreen}, {"hires", &g_hires}, {"pgxp", &g_pgxp}, {"filter", &g_tex_filter},
        {"analog", &g_pad_analog}, {"audio", &g_audio}, {"reverb", &g_reverb},
        {"autoexit", &g_autoexit}, {"frames1x", &g_frames_forced}, {"ge", &g_use_ge}, {"fps", &g_show_fps},
        {"gebench", &g_gebench}, {"membench", &g_membench}, {"varena_uncached", &g_varena_uncached},
        {"walklog", &g_walklog}, {"gedump", &g_gedump}, {"gebenchfile", &g_gebenchfile},
        {"varena_edram", &g_varena_edram}, {"sharp", &g_sharp}, {"async_present", &g_async_present},
        {"list_uncached", &g_list_uncached}, {"me_gpu", &g_me_gpu}, {"cd_prefetch", &g_cd_prefetch},
        {"lr_shift", &g_lr_shift}, {"cd_period_us", &g_period_us}, {"cd_pause_us", &g_cd_pause_us},
        {"cd_seek_us", &g_cd_seek_us}, {"cd_first_us", &g_cd_first_us}, {"cd_ack_us", &g_cd_ack_us},
        {"cd_legacy", &g_cd_legacy}, {"snap_at1", &g_snap_at[0]}, {"snap_at2", &g_snap_at[1]},
        {"me_snapshot", &g_me_snapshot}, {"log_prio", &g_log_prio}, {"sw8", &g_sw8}, {"tw_ge", &g_tw_ge_on}, {"bench_stage", &g_bench_stage}, {"draw_kick", &g_draw_kick}, {"crack_fix", &g_crack_fix}, {"flatlog", &g_flatlog}, {"crack_grow", &g_crack_grow10}, {"filter_inset", &g_crack_grow10}, {"me_async", &g_me_async}, {"swizzle", &g_swizzle}, {"me_ahead", &g_me_ahead}, {"tbdiag", &g_tbdiag}, {"me_cached", &g_me_cached}, {"record", &g_rec_record}, {"shot_at", &g_shot_at[0]}, {"shot_every", &g_shot_at[1]}, {"shot_max", &g_shot_max}, {"burst_at", &g_burst_at[0]}, {"burst_at2", &g_burst_at[1]}, {"play", &g_rec_play}, {"copylog", &g_copylog}, {"texfresh", &g_texfresh},
        {"card_event_us", &g_card_event_us},
    };
    char path[300], line[64];
    snprintf(path, sizeof path, "%ssettings.txt", g_basedir);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = 0;
            for (unsigned i = 0; i < sizeof opts / sizeof opts[0]; i++)
                if (!strcmp(line, opts[i].name)) *opts[i].var = atoi(eq + 1);
        }
        fclose(f);
    }
    { extern float g_filter_inset; if (g_crack_grow10 > 0) g_filter_inset = (float)g_crack_grow10 / 10.0f; }
    logf_("settings: widescreen %d hires %d pgxp %d filter %d\n", g_widescreen, g_hires, g_pgxp, g_tex_filter);
}

/* HOME button: the XMB "quit game" dialog only appears with a registered exit callback. */
/* Quit: stop the audio threads first (they release their channels; a reserved SRC channel or a thread blocked in an
 * audio output can keep sceKernelExitGame from finishing), then close the log with a bounded wait. The game thread is
 * parked by rt_poll (core.c) once g_quit is set. */
void quit_game(const char *why)
{
    extern volatile int g_quit, g_audio_running;
    static volatile int quitting;
    if (quitting) for (;;) sceKernelDelayThread(100000);   /* second request (another thread): the first one finishes */
    quitting = 1;
    {
        extern void me_stop(void);
        me_stop();
    }
    logf_("exit requested (%s)\n", why);
    g_quit = 1;
    for (int i = 0; i < 100 && g_audio_running > 0; i++) sceKernelDelayThread(5000);
    logf_("audio stopped (%d still running)\n", g_audio_running);
#ifdef NFS3_PGO_GEN
    {   /* profile-guided optimization, instrumented build: write the .gcda files (host0:/pgo, see scripts/dev/pgo.sh) */
        extern void __gcov_dump(void);
        logf_("writing profile data\n");
        __gcov_dump();
        logf_("profile data written\n");
    }
#endif
    { extern void rec_flush(void); rec_flush(); }
    log_close();
    sceKernelExitGame();
}

/* HOME -> quit: the game thread quits itself at its next poll (core.c rt_poll), as autoexit does - quitting from
 * this thread while the game thread kept running left the PSP at "please wait". Fallback after 2 s (the game thread
 * does not poll). */
volatile int g_quit_req;
static int exit_callback(int a, int b, void *arg)
{
    (void)a; (void)b; (void)arg;
    g_quit_req = 1;
    for (int i = 0; i < 200; i++) sceKernelDelayThread(10000);
    quit_game("HOME (fallback)");
    return 0;
}

static int callback_thread(SceSize args, void *argp)
{
    (void)args; (void)argp;
    int cb = sceKernelCreateCallback("exit", exit_callback, 0);
    sceKernelRegisterExitCallback(cb);
    sceKernelSleepThreadCB();
    return 0;
}

int main(int argc, char **argv)
{
    char dir[256] = "";
    if (argc > 0 && argv[0]) {
        strncpy(dir, argv[0], sizeof dir - 1);
        char *s = strrchr(dir, '/');
        if (s) s[1] = 0; else dir[0] = 0;
    }
    log_init(dir);
    SceUID cbt = sceKernelCreateThread("callbacks", callback_thread, 0x11, 0x1000, PSP_THREAD_ATTR_USER, 0);
    if (cbt >= 0) sceKernelStartThread(cbt, 0, 0);
    scePowerSetClockFrequency(333, 333, 166);   /* default is 222 MHz */
    logf_("CPU %d MHz, bus %d MHz\n", scePowerGetCpuClockFrequencyInt(), scePowerGetBusClockFrequencyInt());
    {   /* load addresses (cache set mapping differs between launches if these move relative to each other) */
        extern uint8_t g_ram[];
        int local = 0;
        void *heap = malloc(64);
        logf_("addresses: text %p ram %p stack %p heap %p\n", (void *)&load_settings, (void *)g_ram, (void *)&local, heap);
        free(heap);
    }
    logf_("NFS3 PSP runtime, base dir '%s'\n", dir);
    load_settings();
    {
        extern void log_set_prio(int prio);
        log_set_prio(g_log_prio);
    }
    logf_("game: %s (%s, profile %s)\n", NFS3_TITLE, NFS3_EXE_NAME, NFS3_PROFILE);
    prof_init();
    { extern SceUID g_game_thid; g_game_thid = sceKernelGetThreadId(); }
    { extern void watchdog_start(void); watchdog_start(); }

    extern void gte_init(void);
    gte_init();
    gpu_init();
    io_init();
    cdrom_init();
    sio_init();
    card_init();
    spu_init();
    extern void membench(void);
    membench();
    ge_bench_file();
    {   /* GPU emulation on the Media Engine (me.c): needs the 1x path with asynchronous presentation */
        extern int g_hires, g_gebench, g_gedump, g_async_present;
        if (g_gebench || g_gedump || !g_async_present) g_me_gpu = 0;
        { extern int g_swizzle; if (g_me_gpu) g_swizzle = 0; }   /* the ME cannot reorder pages (system calls) */
        extern void ge_sync(void);
        ge_sync();
        me_gpu_start();
    }
    if (!load_exe()) fatal(0, "cannot load the game from " NFS3_PAK_NAME " (EBOOT directory)");

    memset(&g_cpu, 0, sizeof g_cpu);
    g_cpu.r[29] = 0x801FFF00u;            /* SYSTEM.CNF STACK */
    g_cpu.cop0[12] = 0x40000401u;          /* SR: COP2 enabled, IEc, IM2 */
    /* C0 table entry 6 (exception handler, as in the real BIOS at 0xC80): PsyQ's libapi reads two instruction words
     * from it (+112/+116, a lui/ori address pair) and patches the handler code at that address + 40. Point both
     * into the unused kernel RAM above 0x400 - physical 0x000-0x3FF holds the scratchpad (nfs3rt.h). */
    mem_w32(0x674u + 6 * 4, 0x00000C80u);
    mem_w32(0xC80u + 112, 0x3C1A0000u);    /* lui k0, 0x0000 */
    mem_w32(0xC80u + 116, 0x375A1000u);    /* ori k0, k0, 0x1000 -> patches land at 0x1028 */
    run_program(&g_cpu);
    fatal(&g_cpu, "program finished");
    return 0;
}
