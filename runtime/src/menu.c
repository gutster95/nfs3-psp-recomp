/* In-game settings menu: L + R + SELECT opens it anywhere (title, menus, race). The game thread stops inside rt_poll
 * while the menu is open (the game is paused, SPU output muted); the menu is drawn with pspdebug's 8x8 font into the
 * picture on screen. Every option takes effect at once (the Media Engine at the next start); closing writes them to
 * settings.txt. */
#include <stdio.h>
#include <string.h>
#include <pspctrl.h>
#include <pspdisplay.h>
#include <pspdebug.h>
#include <pspkernel.h>
#include "rt.h"
#include "game.h"
#include "me.h"

extern int g_show_fps, g_lr_shift, g_widescreen, g_tex_filter, g_me_active;
static int g_me_want = -1;   /* Media Engine setting for the next start (-1: as running) */
extern volatile int g_spu_paused;

#define COMBO (PSP_CTRL_LTRIGGER | PSP_CTRL_RTRIGGER | PSP_CTRL_SELECT)

enum { M_WS, M_FLT, M_FPS, M_LR, M_ME, M_CLOSE, M_COUNT };

/* Only the menu's own keys are rewritten; every other line of settings.txt (test options) is kept. */
static void save_settings(void)
{
    static const char *const KEYS[] = {"widescreen", "filter", "fps", "lr_shift", "me_gpu"};
    char path[300], keep[2048] = "", line[256];
    snprintf(path, sizeof path, "%ssettings.txt", g_basedir);
    FILE *f = fopen(path, "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            int ours = 0;
            for (unsigned i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
                size_t n = strlen(KEYS[i]);
                if (!strncmp(line, KEYS[i], n) && line[n] == '=') ours = 1;
            }
            size_t l = strlen(line);
            if (!ours && l > 1 && strlen(keep) + l + 1 < sizeof keep) {
                strcat(keep, line);
                if (line[l - 1] != '\n') strcat(keep, "\n");
            }
        }
        fclose(f);
    }
    f = fopen(path, "w");
    if (!f) { logf_("menu: cannot write %s\n", path); return; }
    fputs(keep, f);
    fprintf(f, "filter=%d\n", g_tex_filter);
    fprintf(f, "widescreen=%d\nfps=%d\nlr_shift=%d\n", g_widescreen, g_show_fps, g_lr_shift);
    fprintf(f, "me_gpu=%d\n", g_me_want >= 0 ? g_me_want : g_me_active);
    fclose(f);
    logf_("menu: settings saved (fps %d, lr_shift %d)\n", g_show_fps, g_lr_shift);
}

static void toggle(int item)
{
    switch (item) {
    case M_FLT: me_set_setting(&g_tex_filter, g_tex_filter ^ 1, 0); break;
    case M_WS: me_set_setting(&g_widescreen, g_widescreen ^ 1, 1); break;
    case M_FPS: me_set_setting(&g_show_fps, g_show_fps ^ 1, 0); break;
    case M_LR: g_lr_shift ^= 1; break;
    case M_ME: g_me_want = (g_me_want >= 0 ? g_me_want : g_me_active) ^ 1; break;   /* takes effect at the next start */
    }
}

static void draw(uint32_t *base, int sel)
{
    char v[M_COUNT][40];
    snprintf(v[M_FLT], 40, "%s", g_tex_filter ? "smooth" : "sharp");
    snprintf(v[M_WS], 40, "%s", g_widescreen ? "16:9" : "4:3");
    snprintf(v[M_FPS], 40, "%s", g_show_fps ? "on" : "off");
    snprintf(v[M_LR], 40, "%s", g_lr_shift ? "L2 / R2" : "L1 / R1");
    {
        int want = g_me_want >= 0 ? g_me_want : g_me_active;
        snprintf(v[M_ME], 40, "%s%s", want ? "on" : "off", want != g_me_active ? " (next start)" : "");
    }
    v[M_CLOSE][0] = 0;
    static const char *const NAMES[M_COUNT] = {"Picture", "Texture filter", "FPS / CPU counter", "L / R buttons", "Media Engine (faster)", "Close and save"};
    pspDebugScreenSetBase(base);
    pspDebugScreenSetBackColor(0xFF301000);
    pspDebugScreenSetTextColor(0xFFFFFFFF);
    int x0 = 8, y0 = 8;
    for (int y = y0 - 1; y <= y0 + M_COUNT + 6; y++) {     /* panel background */
        pspDebugScreenSetXY(x0 - 1, y);
        pspDebugScreenPrintData("                                              ", 46);
    }
    pspDebugScreenSetXY(x0, y0);
    pspDebugScreenPrintf("Need for Speed III PSP - Settings");
    for (int i = 0; i < M_COUNT; i++) {
        pspDebugScreenSetXY(x0, y0 + 2 + i);
        pspDebugScreenSetTextColor(i == sel ? 0xFF40FFFF : 0xFFFFFFFF);
        pspDebugScreenPrintf("%c %-22s %s", i == sel ? '>' : ' ', NAMES[i], v[i]);
    }
    pspDebugScreenSetTextColor(0xFFA0A0A0);
    pspDebugScreenSetXY(x0, y0 + M_COUNT + 3);
    pspDebugScreenPrintf("Up/Down select, X/Left/Right change");
    pspDebugScreenSetXY(x0, y0 + M_COUNT + 4);
    pspDebugScreenPrintf("SELECT + L/R: the other pair of L/R");
    pspDebugScreenSetXY(x0, y0 + M_COUNT + 5);
    pspDebugScreenPrintf("O / START / L+R+SELECT: back to the game");
}

static uint32_t buttons(void)
{
    SceCtrlData p;
    sceCtrlPeekBufferPositive(&p, 1);
    return p.Buttons;
}

static void run(void)
{
    logf_("menu: open\n");
    g_spu_paused = 1;
    static int inited;
    void *top; int bw, fmt;
    sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_NEXTFRAME);
    if (!inited) { pspDebugScreenInitEx((void *)((uintptr_t)top | 0x40000000u), PSP_DISPLAY_PIXEL_FORMAT_5551, 0); inited = 1; }
    pspDebugScreenClearLineDisable();
    while (buttons() & COMBO) sceDisplayWaitVblankStart();
    uint32_t prev = 0;
    int sel = 0;
    for (;;) {
        uint32_t b = buttons(), e = b & ~prev;
        prev = b;
        if ((b & COMBO) == COMBO || (e & (PSP_CTRL_CIRCLE | PSP_CTRL_START))) break;
        if (e & PSP_CTRL_UP) sel = (sel + M_COUNT - 1) % M_COUNT;
        if (e & PSP_CTRL_DOWN) sel = (sel + 1) % M_COUNT;
        if (e & (PSP_CTRL_CROSS | PSP_CTRL_LEFT | PSP_CTRL_RIGHT)) {
            if (sel == M_CLOSE) { if (e & PSP_CTRL_CROSS) break; }
            else toggle(sel);
        }
        sceDisplayGetFrameBuf(&top, &bw, &fmt, PSP_DISPLAY_SETBUF_NEXTFRAME);
        if (top) draw((uint32_t *)((uintptr_t)top | 0x40000000u), sel);
        sceDisplayWaitVblankStart();
    }
    while (buttons()) sceDisplayWaitVblankStart();   /* the game must not see the buttons that closed the menu */
    save_settings();
    g_spu_paused = 0;
    logf_("menu: closed\n");
}

/* game thread, once per vblank (core.c rt_poll) */
void menu_poll(void)
{
    if ((buttons() & COMBO) == COMBO) run();
}
