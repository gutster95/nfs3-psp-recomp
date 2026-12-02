/* PS1 GPU primitives on the PSP GE.
 *
 * eDRAM layout (2 MB at 0x04000000):
 *   0x000000  PS1 VRAM, 1024x512 x 16 bit. The PS1 pixel format (R5 G5 B5, bit 15 = mask bit) is bit-identical to
 *             the GE's 5551 format, so the GE renders straight into the PS1 VRAM image, and the CPU (uploads,
 *             readback, software fallback) works on the same memory through the uncached mirror 0x44000000.
 *   0x100000  display buffers 0 and 1 (512x272, 5551) at 0x100000 / 0x144000.
 *
 * Primitives are drawn in through mode: vertex coordinates are PS1 VRAM coordinates (offset 2048 lets them go
 * negative), the drawing area is the scissor, the PS1 mask bit is the GE stencil bit (5551 alpha = stencil).
 *
 * Textures: a PS1 texture page cannot be sampled in place (a 4/8-bit page has a row pitch of 4096/2048 texels, the
 * GE allows at most 2047), so pages are copied by GE block transfers into a cache of T4/T8 textures in RAM. The
 * copy is part of the command stream, which keeps render-to-texture ordered without CPU syncs. A per-page version
 * counter (16x2 pages of 64x256) is bumped on every write by GE or CPU and tells when a cached page is stale.
 * CLUTs are converted by the CPU to 8888 with an alpha code: 0x00 = transparent (PS1 colour 0x0000), 0xFF = opaque,
 * 0x70 = semi-transparency bit set. Semi-transparent textured primitives are drawn twice (alpha test on the code):
 * opaque texels without blending, STP texels with the PS1 blend mode.
 * Texture modulation uses the GE colour doubling bit: GE result = tex * col * 2 / 255 ~ PS1 tex * col / 128.
 *
 * Not on the GE yet (software rasterizer after a sync): 15-bit direct textures, texture windows. */
#include <string.h>
#include <math.h>
#include <malloc.h>
#include <pspgu.h>
#include <pspge.h>
#include <pspkernel.h>
#include <pspdisplay.h>

#include "rt.h"
#include "gpu.h"
#include "raster.h"
#include "me.h"
#include "ge.h"
#include "prof.h"

int g_use_ge = 1;

#define EDRAM 0x04000000u
#define FB_OFF(i) (0x100000u + (unsigned)(i) * 0x44000u)
#define VFMT (GU_TEXTURE_16BIT | GU_COLOR_8888 | GU_VERTEX_16BIT | GU_TRANSFORM_2D)
#define LIST_BYTES (1024 * 1024)

typedef struct { uint16_t u, v; uint32_t c; int16_t x, y, z, pad; } GeVtx;

static uint32_t g_list[2][LIST_BYTES / 4] __attribute__((aligned(65536)));
static int g_open, g_shown;
uint32_t g_hr_on_shown, g_hr_noframe, g_hr_ok, g_tb_moves;   /* hi-res diagnostics */
static int g_hr_logged;

/* Asynchronous presentation (settings.txt async_present, default on; needs the eDRAM vertex arena and 1x frames):
 * the list that ends with the presentation blit is kicked without waiting for the GE - the CPU goes on with the next
 * game frame while the GE finishes (the wait was ~2 ms per race frame). The next list is built in the other list
 * buffer and continues in the vertex ring (see arena_full); the display swap happens once the GE has passed the
 * list's FINISH (counted by the finish callback), checked in rt_poll (ge_poll_async). At most one list is in flight;
 * ge_sync waits for it too, so every CPU access to VRAM still sees the finished picture. CLUT slots stay protected
 * until the next real sync (the batch number only advances there). */
int g_async_present = 1;
int g_list_uncached = 0;   /* settings.txt list_uncached: display list written through the uncached mirror (no write-allocate misses) */
static int g_async;                        /* async presentation active (decided in ge_init) */
static int g_list_idx;                     /* list buffer of the current/next list */
static int g_inflight;                     /* a kicked list may still be running */
static uint32_t g_kicks;                   /* lists ended (statistics) */
static int g_infl_qid;                     /* GE queue id of the in-flight list (pspgu's ge_list_executed[0]) */
extern unsigned int ge_list_executed[];
static int g_pending_show = -1;            /* display buffer to show once the in-flight list is done */
static int g_infl_start;                   /* vertex ring: start of the in-flight list's vertices */
/* peek at the in-flight list: 0 = completed; an error means the id is no longer queued (also completed). Checked
 * before every sceGuStart too (ge_begin), so the id cannot have been reused by a newer list. The FINISH callback
 * (sceGuSetCallback) never fired on the PSP-3000, so the queue is asked directly. */
typedef struct { unsigned int *start, *current; int parent_context; } GuListPriv;
extern GuListPriv *gu_list;
extern int gu_curr_context;
/* Media Engine (me.c): lists are built without pspgu's sceGuStart/sceGuFinish/sceGuSync (system calls) in a
 * non-direct context (no stall updates) and handed to the main CPU's service thread, which enqueues them. */
static GuListPriv g_me_list;
static int g_fps_value = -1;
static uint32_t g_me_req;                  /* last request handed to the main CPU */
int g_me_cached = 0;   /* settings.txt me_cached=1 (untested on hardware): on the ME, display lists and vertices written through its cache
                        * and written back once per list (0: uncached stores, as before) */
static void me_list_start(void *buf)
{
    g_me_list.start = g_me_list.current = (unsigned int *)((uintptr_t)buf | (g_me_cached ? 0 : 0x40000000u));
    g_me_list.parent_context = 0;
    gu_list = &g_me_list;
    gu_curr_context = 2;                   /* GU_SEND: sceGuDrawArray/GetMemory make no stall-update calls */
}
static void me_list_end(void)
{
    *gu_list->current++ = 0x0F000000u;     /* FINISH */
    *gu_list->current++ = 0x0C000000u;     /* END */
    if (g_me_cached) {                     /* the list and its vertices to RAM before the GE reads them */
        extern void vflush_me(void);
        vflush_me();
        me_dcache_wb_range(g_me_list.start, (uint32_t)((uintptr_t)g_me_list.current - (uintptr_t)g_me_list.start));
    }
}
static inline int inflight_done(void)
{
    if (me_on_me()) return me_ge_done(g_me_req);
    int r = sceGeListSync(g_infl_qid, 1);
    return r <= 0;
}
static int g_last_vtype = -1, g_draws;    /* draw_array state */

/* Hot-path GE commands are written straight into pspgu's current display list (same as sceGuSendCommandi, without
 * the call). gu_list is pspgu's internal list descriptor {start, current, parent_context}. */
static inline void cmd(uint32_t c, uint32_t a) { *gu_list->current++ = (c << 24) | (a & 0xFFFFFF); }

/* Vertex arena; valid until the next ge_sync. Written through the data cache: uncached stores cost tens of cycles
 * each on real hardware. The written range is written back (vflush) before every pspgu call that moves the GE's
 * stall address (sceGuDrawArray, sceGuGetMemory, sceGuFinish - checked in libpspgu.a), so the GE never reads
 * vertices still sitting in the cache. */
#define VARENA (512 * 1024)
static uint8_t g_varena[VARENA] __attribute__((aligned(65536)));
/* ---- scratchpad --------------------------------------------------------------------------------------------
 * The PSP's 16 KB on-chip scratchpad (0x10000) holds the state read for every primitive: in the data cache (16 KB,
 * 2-way) the streams of PS1 packets, vertices and display list kept evicting it (GPU path -11% for the GE state and
 * the drawing state alone). 0x10000 GE state cache (S), 0x10100 drawing state (raster.h g_rs), 0x10200 GeHot. */
typedef struct {
    uint32_t vtop, vflushed;                 /* vertex arena fill / written back */
    uint32_t page_ver[32], page_dirty;       /* VRAM page versions (lazy, see touch) */
    uint32_t ge_pending;                     /* pages the GE has drawn into since the last sync */
    int16_t pend_box[32][4];                 /* per pending page: bounding box (x0, y0, x1, y1) of the GE's drawing */
    int disp_rect[4], disp_dirty;            /* 1x presentation: displayed VRAM rectangle, written since the blit */
    uint16_t blk_dirty[16];                  /* CLUT block versions (lazy) */
    uint32_t blk_ver[256];
    uint32_t vlimit, cur_start;              /* vertex ring: end of the free space after vtop, start of this list */
} GeHot;
#define H (*(GeHot *)0x00010200u)
#define g_vtop H.vtop
#define g_vflushed H.vflushed
int g_varena_uncached;   /* settings.txt varena_uncached=1: vertices written uncached (14 vs 24 ns per word on the
                          * PSP-3000 for sequential stores), no writeback needed (experiment, default off) */
int g_varena_edram = 1;  /* vertex arena in the free eDRAM tail: the GE reads vertices without the main bus (race
                          * GPU path -7%); settings.txt varena_edram=0: arena in RAM */
#define VARENA_EDRAM_OFF 0x1CC000u              /* after display buffer 2 (FB_OFF(2) + 0x44000): 208 KB */
static uint32_t g_varena_size = VARENA, g_varena_eoff = VARENA_EDRAM_OFF;
static inline void *valloc_v(int bytes)
{
    void *p = g_varena + g_vtop;
    if (g_varena_edram) p = (void *)(0x40000000u + EDRAM + g_varena_eoff + g_vtop);
    else if (g_varena_uncached) p = (void *)((uintptr_t)p | 0x40000000u);
    g_vtop += ((uint32_t)bytes + 15) & ~15u;
    return p;
}
/* ME: write back the vertices written since the last write-back (the ring may have wrapped to its start) */
void vflush_me(void)
{
    if (g_varena_uncached || g_vtop == g_vflushed) return;
    uint32_t a = g_vflushed & ~63u;
    if (g_vtop > g_vflushed) me_dcache_wb_range(g_varena + a, g_vtop - a);
    else { me_dcache_wb_range(g_varena + a, g_varena_size - a); me_dcache_wb_range(g_varena, g_vtop); }
    g_vflushed = g_vtop;
}
static inline void vflush(void)
{
    if (me_on_me()) { vflush_me(); return; }
    if (!g_varena_uncached && !g_varena_edram && g_vtop > g_vflushed) {
        uint32_t a = g_vflushed & ~63u;
        sceKernelDcacheWritebackRange(g_varena + a, g_vtop - a);
        g_vflushed = g_vtop;
    }
}
#define sceGuDrawArray(...) (vflush(), sceGuDrawArray(__VA_ARGS__))
#define sceGuGetMemory(n) (vflush(), sceGuGetMemory(n))
#define sceGuFinish() (vflush(), sceGuFinish())
extern int g_bench_stage;
uint32_t g_memo_hits, g_memo_miss, g_clut_conv, g_clut_loads4, g_clut_loads8, g_tex_changes;
static int g_cur_fb = -1;             /* GE draw target: -1 PS1 VRAM, 0/1 hi-res frame buffers, 2 scaled present */
static int g_scissor_is_width = 1;    /* sceGuScissor(x, y, w, h) semantics, checked at startup */
uint32_t g_ge_prims, g_ge_sw_prims, g_ge_tex_uploads, g_ge_syncs, g_ge_pgxp;
int g_sync_why;                       /* reason of the next ge_sync (statistics, see SYNC_* in ge.h) */
uint32_t g_sync_stats[16], g_sync_us[16];   /* syncs and ME wait time by reason (g_sync_why) */
#define PUSH_MAX 32
static int16_t g_push_rect[PUSH_MAX][4];  /* shadow -> eDRAM copies since the last ge_sync (ge_upload_needs_sync) */
static int g_npush;                       /* > PUSH_MAX: too many to track, every upload syncs */

static inline int sx11(uint32_t v) { return ((int32_t)(v << 21)) >> 21; }

/* ---- VRAM page versions ------------------------------------------------------------------------------------ */

/* Versions are bumped lazily: touch() only sets dirty bits (a few ORs per primitive - bumping every covered page
 * and block was ~1.7 us per primitive, 3 ms of a heavy race frame), a reader folds them in first. A version read
 * after any write since the previous read differs, which is all the caches need. */
#define g_page_ver_ H.page_ver
#define g_page_dirty H.page_dirty
static inline uint32_t page_ver(int pg)
{
    uint32_t bit = 1u << pg;
    if (g_page_dirty & bit) { g_page_dirty &= ~bit; g_page_ver_[pg]++; }
    return g_page_ver_[pg];
}
/* Finer versions for CLUTs, 64x32 blocks: games keep palettes in rows 480-511, in the same 64x256 pages as the frame
 * buffers, so page versions changed with every primitive drawn and each CLUT was converted again on every use. */
#define g_blk_ver_ H.blk_ver
#define g_blk_dirty H.blk_dirty
static inline int clut_blk(int clx, int cly) { return (cly >> 5) * 16 + ((clx & 1023) >> 6); }
static inline uint32_t blk_ver(int b)
{
    uint32_t bit = 1u << (b & 15);
    if (g_blk_dirty[b >> 4] & bit) { g_blk_dirty[b >> 4] &= (uint16_t)~bit; g_blk_ver_[b]++; }
    return g_blk_ver_[b];
}
#define g_ge_pending H.ge_pending
#define g_pend_box H.pend_box

/* 1x presentation: the displayed VRAM rectangle and whether anything was written into it since the last blit */
#define g_disp_rect H.disp_rect
#define g_disp_dirty H.disp_dirty

/* Media Engine (me.c): the ME cannot reach the GE's eDRAM, so the CPU side of the GPU path works on a shadow of the
 * PS1 VRAM in main RAM (g_vram points there, uncached). CPU writes (uploads, software primitives, CPU fills/copies)
 * are copied into the real VRAM by the GE (ge_push); before the CPU reads what the GE drew (CLUTs, VRAM -> CPU
 * transfers, software primitives), the GE copies it back (ge_pull). g_ge_drawn: 64x32 blocks the GE wrote since
 * their last pull. */
static uint16_t g_ge_drawn[16];
static int g_ge_drawn_any;
static uint16_t *g_vshadow;             /* shadow base (uncached), 0 = not in ME mode */

static void touch(int x0, int y0, int x1, int y1, int by_ge)   /* inclusive */
{
    PHASE_SCOPE(PH_GE_TOUCH);
    if (x0 <= g_disp_rect[2] && x1 >= g_disp_rect[0] && y0 <= g_disp_rect[3] && y1 >= g_disp_rect[1]) g_disp_dirty = 1;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1023) x1 = 1023;
    if (y1 > 511) y1 = 511;
    if (x0 > x1 || y0 > y1) return;
    uint32_t cols = (2u << (x1 >> 6)) - (1u << (x0 >> 6));       /* 64-pixel columns x0..x1 */
    for (int py = y0 >> 8; py <= y1 >> 8; py++) g_page_dirty |= cols << (py * 16);
    for (int by = y0 >> 5; by <= y1 >> 5; by++) g_blk_dirty[by] |= (uint16_t)cols;
    if (!by_ge) return;
    if (g_vshadow) {                                  /* VRAM shadow stale (ME only) */
        for (int by = y0 >> 5; by <= y1 >> 5; by++) g_ge_drawn[by] |= (uint16_t)cols;
        g_ge_drawn_any = 1;
    }
    for (int py = y0 >> 8; py <= y1 >> 8; py++)
        for (int px = x0 >> 6; px <= x1 >> 6; px++) {
            int pg = py * 16 + px;
            {
                int16_t *b = g_pend_box[pg];
                if (!(g_ge_pending & (1u << pg))) { b[0] = (int16_t)x0; b[1] = (int16_t)y0; b[2] = (int16_t)x1; b[3] = (int16_t)y1; }
                else {
                    if (x0 < b[0]) b[0] = (int16_t)x0;
                    if (y0 < b[1]) b[1] = (int16_t)y0;
                    if (x1 > b[2]) b[2] = (int16_t)x1;
                    if (y1 > b[3]) b[3] = (int16_t)y1;
                }
                g_ge_pending |= 1u << pg;
            }
        }
}

void ge_vram_written(int x, int y, int w, int h)
{
    if (x + w > 1024 || y + h > 512) { touch(0, 0, 1023, 511, 0); return; }   /* wrapped transfer */
    touch(x, y, x + w - 1, y + h - 1, 0);
}

/* ---- GE state cache ---------------------------------------------------------------------------------------- */

typedef struct {
    int tex, tfx, blend, atest, stencil, dither, tex_psm, filter;
    int sc[4];
    uintptr_t tex_ptr;
    const void *clut;
} GeState;
/* in the PSP's scratchpad (16 KB on-chip RAM at 0x10000, never misses): see raster.h g_rs */
#define S (*(GeState *)0x00010000u)

/* -1 is a valid value for blend (opaque), so "unknown" is -99 there; everything else uses -1. The GE keeps its
 * state across display lists, so after a restart nothing may be assumed. */
static void invalidate_state(void) { memset(&S, 0xFF, sizeof S); S.blend = -99; }

/* ---- CLUT cache --------------------------------------------------------------------------------------------
 * Converted CLUTs (PS1 15-bit -> 8888) stay valid across frames while their VRAM pages are unchanged (version).
 * 64 sets x 8 ways, one 1 KB slot each (32 x 4 synced the GE 15x per race frame and 40x per GT mode map frame).
 * The GE copies a CLUT when it executes the load command, so a slot used since the last sync must not be overwritten (batch == g_ge_syncs); then the oldest other way is taken, or the GE is
 * synced if all ways were used in this batch. (Before: a per-batch arena, every CLUT converted again each frame with
 * uncached stores - 55 conversions per race frame, ~1.5 ms.) */

#define CLUT_SET_BITS 6
#define CLUT_SETS (1 << CLUT_SET_BITS)
#define CLUT_WAYS 8
static uint32_t g_clut_arena[CLUT_SETS * CLUT_WAYS * 256] __attribute__((aligned(65536)));
typedef struct { uint32_t key, ver, batch, use; int transparent; } ClutEnt;
static ClutEnt g_cluts[CLUT_SETS * CLUT_WAYS];
static int g_clut_transparent;   /* the CLUT of the current texture has transparent entries (no filtering) */
static uint32_t g_clut_clock;

static void ge_begin(void);
uint32_t g_vtop_max, g_list_max;                           /* debug: highest vertex arena fill at a sync */
uint64_t g_wait_us[3]; uint32_t g_wait_n[3];   /* debug: time in scanout wait, 1x present wait, GE sync */
extern uint64_t g_vblank_sync_us;              /* present_scaled */

static void apply_swap(void);
void ge_poll_async(void);

void ge_sync(void)
{
    PHASE_SCOPE(PH_GE_SYNC);
    if (!g_open && !g_inflight) return;
    int ph = g_phase;
    g_phase = PH_GE_SYNC;
    if (me_on_me()) {
        uint64_t t = now_us();
        if (g_open) { me_list_end(); g_kicks++; g_me_req = me_ge_submit(g_me_list.start, g_me_list.current, -1, 0, 1); }
        else while (!me_ge_done(g_me_req)) {}
        uint64_t dt = now_us() - t;
        g_wait_us[2] += dt; g_wait_n[2]++;
        g_sync_us[g_sync_why & 15] += (uint32_t)dt;
    } else {
        if (g_open) { sceGuFinish(); g_kicks++; }
        { uint64_t t = now_us(); sceGuSync(0, 0); g_wait_us[2] += now_us() - t; g_wait_n[2]++; }
    }
    g_phase = ph;
    g_open = 0;
    g_inflight = 0;
    if (g_pending_show >= 0) apply_swap();
    {
        uint32_t used = g_vtop >= H.cur_start ? g_vtop - H.cur_start : g_vtop + g_varena_size - H.cur_start;
        if (used > g_vtop_max) g_vtop_max = used;
    }
    g_vtop = 0;
    H.cur_start = 0;
    H.vlimit = g_varena_size;
    g_vflushed = 0;
    g_ge_pending = 0;
    g_npush = 0;
    g_ge_syncs++;
    g_sync_stats[g_sync_why & 15]++;
    g_sync_why = 0;
}

/* Variants of the 3D-mode setup, probed at startup (selftest_3d): PPSSPP accepts all of them, real hardware
 * drew nothing with variant 0. zs = clip z per unit of w (ndc z), clip = GU_CLIP_PLANES (depth clamp), inv = depth
 * range 65535..0. */
/* xs/ys = viewport scale (vertices are fed as (x/xs*w, y/ys*w, w)); conv = diagnostic only: identity projection,
 * no perspective trick (vertices in NDC, w = 1) - shows whether transform mode draws at all. */
static const struct { float zs; int clip, inv; float xs, ys; int conv; } TVAR[] = {
    {0, 0, 0, 1, 1, 0},      {0.5f, 0, 0, 1, 1, 0},     {0.5f, 1, 0, 1, 1, 0},     {0, 1, 0, 1, 1, 0},
    {0.5f, 0, 1, 1, 1, 0},   {-0.5f, 0, 0, 1, 1, 0},    {0.5f, 1, 1, 1, 1, 0},     {0.5f, 0, 0, 256, 256, 0},
    {0, 0, 0, 256, 256, 0},  {0.5f, 1, 0, 256, 256, 0}, {0.5f, 1, 1, 256, 256, 0}, {0.5f, 0, 0, 64, 64, 0},
    {0, 0, 0, 512, 256, 1},  {0, 1, 0, 512, 256, 1},    {0, 1, 1, 512, 256, 1},
};
#define NTVAR ((int)(sizeof TVAR / sizeof TVAR[0]))
static int g_tvar;
#define VPX 0                    /* 3D viewport centre in the hi-res frame (240/136 made it worse on hardware) */
#define VPY 0
static float g_tix = 1, g_tiy = 1;   /* 1 / viewport scale of the chosen variant */

static void ge_begin(void)
{
    if (g_open) return;
    if (g_inflight) ge_poll_async();             /* before a new queue id can reuse the in-flight list's */
    if (me_on_me()) me_list_start(g_list[g_list_idx]);
    else sceGuStart(GU_DIRECT, g_list_uncached ? (void *)((uintptr_t)g_list[g_list_idx] | 0x40000000u) : (void *)g_list[g_list_idx]);
    sceGuDrawBufferList(GU_PSM_5551, (void *)0, 1024);
    sceGuSendCommandi(0x15, 0);                          /* drawing region: the whole PS1 VRAM */
    sceGuSendCommandi(0x16, (511 << 10) | 1023);
    sceGuOffset(2048, 2048);
    /* 3D mode (perspective-correct hi-res pass): vertices are (x*w, y*w, w); the projection moves w into the
     * homogeneous coordinate, the viewport has scale 1, so screen = (x, y) and attributes interpolate with 1/w. */
    static ScePspFMatrix4 ident = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
    ScePspFMatrix4 proj = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, TVAR[g_tvar].zs, 1}, {0, 0, 0, 0}};
    sceGuSetMatrix(GU_PROJECTION, TVAR[g_tvar].conv ? &ident : &proj);
    sceGuSetMatrix(GU_VIEW, &ident);
    sceGuSetMatrix(GU_MODEL, &ident);
    sceGuViewport(2048 + VPX, 2048 + VPY, (int)(2 * TVAR[g_tvar].xs), -(int)(2 * TVAR[g_tvar].ys));
    if (TVAR[g_tvar].inv) sceGuDepthRange(65535, 0); else sceGuDepthRange(0, 65535);
    if (TVAR[g_tvar].clip) sceGuEnable(GU_CLIP_PLANES); else sceGuDisable(GU_CLIP_PLANES);
    sceGuTexScale(1.0f, 1.0f);
    sceGuTexOffset(0.0f, 0.0f);
    sceGuDisable(GU_DEPTH_TEST);
    sceGuDepthMask(GU_TRUE);
    sceGuDisable(GU_CULL_FACE);
    sceGuDisable(GU_LIGHTING);
    sceGuDisable(GU_FOG);
    sceGuDisable(GU_COLOR_TEST);
    sceGuDisable(GU_COLOR_LOGIC_OP);
    sceGuEnable(GU_SCISSOR_TEST);
    sceGuEnable(GU_STENCIL_TEST);
    sceGuShadeModel(GU_SMOOTH);
    sceGuTexWrap(GU_REPEAT, GU_REPEAT);
    sceGuTexFilter(GU_NEAREST, GU_NEAREST);
    sceGuClutMode(GU_PSM_8888, 0, 0xFF, 0);
    invalidate_state();
    g_last_vtype = -1;
    g_cur_fb = -1;
    g_open = 1;
}

/* Vertex ring (async presentation): the current list's vertices run from cur_start up to vtop and may wrap to the
 * start once; vlimit is where the next occupied range (the in-flight list's) begins. */
static void arena_full(void)
{
    if (g_inflight && inflight_done()) {
        g_inflight = 0;
        if (g_pending_show >= 0) apply_swap();
    }
    if (!g_inflight && g_vtop >= H.cur_start) {             /* not wrapped: the space up to the end is free */
        if (H.vlimit < g_varena_size) { H.vlimit = g_varena_size; if (g_vtop <= H.vlimit - 1024) return; }
        if (H.cur_start >= 2048) { vflush(); g_vtop = 0; g_vflushed = 0; H.vlimit = H.cur_start; return; }
    }
    if (!g_inflight && g_vtop < H.cur_start && H.vlimit < H.cur_start) {   /* wrapped below finished vertices */
        H.vlimit = H.cur_start;
        if (g_vtop <= H.vlimit - 1024) return;
    }
    if (g_inflight && g_vtop >= H.cur_start && H.vlimit == g_varena_size && (uint32_t)g_infl_start < H.cur_start &&
        g_infl_start >= 2048) {                                /* in-flight vertices below this list: wrap up to them */
        vflush(); g_vtop = 0; g_vflushed = 0; H.vlimit = (uint32_t)g_infl_start; return;
    }
    g_sync_why = 9;
    ge_sync();
}

/* End the current list without waiting for the GE (presentation) and show `show` once it is done. */
static void ge_kick(int show)
{
    if (g_inflight && !inflight_done()) { g_sync_why = 11; ge_sync(); }   /* never two lists in flight */
    /* the previous list is done: record its swap before the next one replaces g_pending_show (without this, with
     * the ME the bookkeeping kept the first shown buffer as "on screen" forever and drew into the real one: tearing) */
    if (g_inflight && g_pending_show >= 0) apply_swap();
    g_inflight = 0;
    if (me_on_me()) {
        if (!g_open) ge_begin();                         /* the swap travels with a list */
        uint32_t lb = (uint32_t)((uintptr_t)g_me_list.current - (uintptr_t)g_me_list.start);
        if (lb > g_list_max) g_list_max = lb;
        me_list_end();
        g_me_req = me_ge_submit(g_me_list.start, g_me_list.current, show, g_fps_value, 0);
    } else {
    if (!g_open) { g_pending_show = show; apply_swap(); return; }
    g_infl_qid = (int)ge_list_executed[0];
    { uint32_t lb = (uint32_t)sceGuCheckList(); if (lb > g_list_max) g_list_max = lb; }
    sceGuFinish();
    }
    g_kicks++;
    g_inflight = 1;
    g_open = 0;
    g_list_idx ^= 1;
    g_pending_show = show;
    {
        uint32_t used = g_vtop >= H.cur_start ? g_vtop - H.cur_start : g_vtop + g_varena_size - H.cur_start;
        if (used > g_vtop_max) g_vtop_max = used;
    }
    g_infl_start = (int)H.cur_start;
    H.cur_start = g_vtop;                               /* the next list continues in the ring */
    H.vlimit = g_vtop < (uint32_t)g_infl_start ? (uint32_t)g_infl_start : g_varena_size;
}

/* rt_poll: apply a pending display swap once the in-flight list has finished */
void ge_poll_async(void)
{
    if (g_inflight && inflight_done()) {
        g_inflight = 0;
        if (g_pending_show >= 0) apply_swap();
    }
}

static void check_list(void)
{
    if (sceGuCheckList() > LIST_BYTES - 64 * 1024) { g_sync_why = 5; ge_sync(); }
}

static inline uint32_t c5to8(uint32_t v) { return (v << 3) | (v >> 2); }

static void ge_begin(void);
static void check_list(void);
void ge_sync(void);
/* shadow -> VRAM (GE copy in the current list) */
/* Shadow areas the GE still copies to eDRAM (ge_push since the last ge_sync): a CPU -> VRAM upload on the Media
 * Engine writes the shadow, so it only has to wait for the GE when it overlaps one of them (gpu.c). Movies upload
 * each frame strip by strip; a full sync before every strip made the game wait ~0.5 s per 2 s for the ME. */
int ge_upload_needs_sync(int x, int y, int w, int h)
{
    if (!g_vshadow || (!g_open && !g_inflight)) return !g_vshadow;
    if (g_npush > PUSH_MAX || x + w > 1024 || y + h > 512) return 1;
    for (int i = 0; i < g_npush; i++) {
        const int16_t *r = g_push_rect[i];
        if (x < r[0] + r[2] && r[0] < x + w && y < r[1] + r[3] && r[1] < y + h) return 1;
    }
    return 0;
}

void ge_push(int x, int y, int w, int h)
{
    if (!g_vshadow || w <= 0 || h <= 0) return;
    if (y + h > 512) { ge_push(x, 0, w, y + h - 512); h = 512 - y; }
    if (x + w > 1024) { ge_push(0, y, x + w - 1024, h); w = 1024 - x; }
    if (g_npush < PUSH_MAX) {
        int16_t *r = g_push_rect[g_npush];
        r[0] = (int16_t)x; r[1] = (int16_t)y; r[2] = (int16_t)w; r[3] = (int16_t)h;
    }
    if (g_npush <= PUSH_MAX) g_npush++;
    ge_begin();
    sceGuCopyImage(GU_PSM_5551, x, y, w, h, 1024, (void *)g_vshadow, x, y, 1024, (void *)EDRAM);
    sceGuTexSync();
    check_list();
}
/* VRAM -> shadow, waits for the GE */
void ge_pull(int x, int y, int w, int h)
{
    if (!g_vshadow || w <= 0 || h <= 0) return;
    if (y + h > 512) { ge_pull(x, 0, w, y + h - 512); h = 512 - y; }
    if (x + w > 1024) { ge_pull(0, y, x + w - 1024, h); w = 1024 - x; }
    ge_begin();
    sceGuCopyImage(GU_PSM_5551, x, y, w, h, 1024, (void *)EDRAM, x, y, 1024, (void *)g_vshadow);
    sceGuTexSync();
    g_sync_why = 12;
    ge_sync();
}
static void pull_drawn(int x0, int y0, int x1, int y1)   /* inclusive; pulls the stale 64x32 blocks it touches */
{
    if (!g_vshadow || !g_ge_drawn_any) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > 1023) x1 = 1023;
    if (y1 > 511) y1 = 511;
    uint16_t cols = (uint16_t)((2u << (x1 >> 6)) - (1u << (x0 >> 6)));
    for (int by = y0 >> 5; by <= y1 >> 5; by++)
        if (g_ge_drawn[by] & cols) {
            for (int bx = x0 >> 6; bx <= x1 >> 6; bx++)
                if (g_ge_drawn[by] & (1u << bx)) ge_pull(bx * 64, by * 32, 64, 32);
            g_ge_drawn[by] &= (uint16_t)~cols;
        }
}
/* Like pull_drawn for several rectangles (inclusive, x may run past 1023 and wraps): all stale 64x32 blocks they
 * touch are copied back with one GE sync at the end (pull_drawn waits once per block). Returns the blocks pulled. */
static int pull_rects(const int (*r)[4], int n)
{
    if (!g_vshadow || !g_ge_drawn_any) return 0;
    uint16_t want[16] = {0};
    for (int i = 0; i < n; i++) {
        int x0 = r[i][0], y0 = r[i][1], x1 = r[i][2], y1 = r[i][3];
        if (y0 < 0) y0 = 0;
        if (y1 > 511) y1 = 511;
        if (x0 < 0) x0 = 0;
        if (y0 > y1 || x0 > x1) continue;
        for (int bx = x0 >> 6; bx <= x1 >> 6; bx++)
            for (int by = y0 >> 5; by <= y1 >> 5; by++) want[by] |= (uint16_t)(1u << (bx & 15));
    }
    int pulled = 0;
    for (int by = 0; by < 16; by++) {
        uint16_t m = want[by] & g_ge_drawn[by];
        if (!m) continue;
        if (!pulled) ge_begin();
        for (int bx = 0; bx < 16; bx++)
            if (m & (1u << bx)) {
                int run = bx;                                    /* neighbouring blocks in one copy */
                while (run + 1 < 16 && (m & (1u << (run + 1)))) run++;
                sceGuCopyImage(GU_PSM_5551, bx * 64, by * 32, (run - bx + 1) * 64, 32, 1024, (void *)EDRAM,
                               bx * 64, by * 32, 1024, (void *)g_vshadow);
                pulled += run - bx + 1;
                bx = run;
            }
        g_ge_drawn[by] &= (uint16_t)~m;
    }
    if (pulled) {
        sceGuTexSync();
        g_sync_why = 12;
        ge_sync();
    }
    return pulled;
}
uint32_t g_sw_why[3];   /* software primitives by reason: 15-bit texture, texture window, sw8 diagnostics */
uint32_t g_sw_blocks;   /* 64x32 blocks pulled for software primitives */

void ge_me_attach(uint16_t *shadow) { g_vshadow = shadow; }

static const uint32_t *clut_get(int clx, int cly, int n)
{
    int p = (cly >> 8) * 16 + (clx >> 6), p2 = (cly >> 8) * 16 + (((clx + n - 1) & 1023) >> 6);
    /* palette row inside what the GE has drawn since the last sync: wait for it (page bounding boxes, so that a
     * CLUT next to a frame buffer in the same 64x256 page does not force a sync per primitive) */
    for (int k = 0; k < 2; k++) {
        int pg = k ? p2 : p;
        if (!(g_ge_pending & (1u << pg))) continue;
        const int16_t *b = g_pend_box[pg];
        int cx1 = clx + n - 1;
        if (cly >= b[1] && cly <= b[3] && (cx1 > 1023 || (clx <= b[2] && cx1 >= b[0]))) {
            g_sync_why = 6; ge_sync(); ge_begin();
            break;
        }
    }
    uint32_t key = (n == 256 ? 0x80000000u : 0) | ((uint32_t)cly << 10) | (uint32_t)clx | 0x40000000u;
    uint32_t ver = blk_ver(clut_blk(clx, cly)) ^ (blk_ver(clut_blk(clx + n - 1, cly)) * 0x9E3779B1u);
    int set = (int)((key * 0x9E3779B1u) >> (32 - CLUT_SET_BITS));
    ClutEnt *e = &g_cluts[set * CLUT_WAYS], *victim = 0;
    for (int i = 0; i < CLUT_WAYS; i++)
        if (e[i].key == key) {
            if (e[i].ver == ver) {
                e[i].batch = g_ge_syncs;
                e[i].use = ++g_clut_clock;
                g_clut_transparent = e[i].transparent;
                return g_clut_arena + (set * CLUT_WAYS + i) * 256;
            }
            victim = &e[i];                       /* same palette, VRAM changed: convert again in place */
            break;
        }
    if (victim && victim->batch == g_ge_syncs) victim = 0;
    if (!victim)
        for (int i = 0; i < CLUT_WAYS; i++)
            if (e[i].batch != g_ge_syncs && (!victim || e[i].use < victim->use)) victim = &e[i];
    if (!victim) {                                /* all ways loaded in this batch */
        g_sync_why = 7; ge_sync(); ge_begin();
        victim = &e[0];
        for (int i = 1; i < CLUT_WAYS; i++) if (e[i].use < victim->use) victim = &e[i];
    }
    uint32_t *dst = g_clut_arena + (victim - g_cluts) * 256;
    uint32_t *const ret = dst;
    g_clut_conv++;
    if (g_vshadow) { pull_drawn(clx, cly, clx + n - 1, cly); ge_begin(); }   /* a pull ends the list */
    if (me_on_me()) dst = (uint32_t *)((uintptr_t)dst | 0x40000000u);   /* ME: uncached, the GE reads it from RAM */
    const uint16_t *src = g_vram + cly * 1024;
    int transparent = 0;
    for (int i = 0; i < n; i++) {
        uint32_t t = src[(clx + i) & 1023];
        transparent |= t == 0;
        uint32_t a = t == 0 ? 0 : (t & 0x8000) ? 0x70 : 0xFF;
        dst[i] = (a << 24) | (c5to8((t >> 10) & 31) << 16) | (c5to8((t >> 5) & 31) << 8) | c5to8(t & 31);
    }
    if (!me_on_me()) sceKernelDcacheWritebackRange(dst, (unsigned)n * 4);   /* the GE reads it from memory */
    victim->key = key;
    victim->ver = ver;
    victim->batch = g_ge_syncs;
    victim->use = ++g_clut_clock;
    victim->transparent = transparent;
    g_clut_transparent = transparent;
    return ret;
}

/* ---- texture page cache -------------------------------------------------------------------------------------- */

#define NSLOTS 40
typedef struct { uint32_t key, ver[2], use; uint8_t *buf; } Slot;
static Slot g_slots[NSLOTS];
static uint32_t g_use_clock;
static Slot *g_last_slot;


void ge_note_read(int x, int y, int w, int h);

/* Swizzled texture pages (settings.txt swizzle, default on): the GE fetches texels in 16-byte x 8-line blocks; in
 * linear order each block takes 8 separate memory reads. In hi-res the GE's texture reads from main RAM competed
 * with the CPU for the bus (race: untextured drawing ~10 fps faster with the same CPU work). The pages are copied
 * rarely (tens per race), so the CPU reorders each one after its copy. */
int g_swizzle = 1;
int g_texfresh;   /* settings.txt texfresh=1: copy texture pages again on every use (debug) */
static void swizzle_page(uint8_t *buf, int rb)
{
    static uint32_t tmp[65536 / 4] __attribute__((aligned(64)));
    sceKernelDcacheWritebackInvalidateRange(buf, (unsigned)rb * 256);   /* the GE wrote it */
    uint32_t *d = tmp;
    for (int by = 0; by < 256; by += 8)
        for (int bx = 0; bx < rb; bx += 16)
            for (int r = 0; r < 8; r++) {
                const uint32_t *q = (const uint32_t *)(buf + (by + r) * rb + bx);
                d[0] = q[0]; d[1] = q[1]; d[2] = q[2]; d[3] = q[3];
                d += 4;
            }
    memcpy(buf, tmp, (size_t)rb * 256);
    sceKernelDcacheWritebackRange(buf, (unsigned)rb * 256);
}

static const uint8_t *tex_page(int depth, int tpx, int tpy)
{
    ge_note_read(tpx, tpy, depth == 0 ? 64 : 128, 256);
    int np = depth == 0 ? 1 : 2;
    int p0 = (tpy >> 8) * 16 + (tpx >> 6), p1 = (p0 & 16) | ((p0 + 1) & 15);
    uint32_t key = 1 + ((uint32_t)depth << 8) + (uint32_t)p0;
    /* slot of each (depth, page): direct lookup, the LRU scan only on a miss */
    static int8_t slot_of[4 * 32];
    static int init;
    if (!init) { memset(slot_of, -1, sizeof slot_of); init = 1; }
    int mi = (depth & 3) * 32 + p0;
    Slot *s = slot_of[mi] >= 0 ? &g_slots[slot_of[mi]] : 0;
    int fresh = 0;
    if (!s) {
        Slot *lru = &g_slots[0];
        for (int i = 1; i < NSLOTS; i++)
            if (g_slots[i].use < lru->use) lru = &g_slots[i];
        s = lru;
        if (s->key) slot_of[((s->key - 1) >> 8 & 3) * 32 + ((s->key - 1) & 31)] = -1;
        s->key = key;
        slot_of[mi] = (int8_t)(s - g_slots);
        fresh = 1;
    }
    uint32_t v0 = page_ver(p0), v1 = np > 1 ? page_ver(p1) : 0;
    extern int g_texfresh;
    if (fresh || g_texfresh || s->ver[0] != v0 || s->ver[1] != v1) {
        int w = 64 * np;
        if (tpx + w > 1024) w = 1024 - tpx;
        sceGuCopyImage(GU_PSM_5551, tpx, tpy, w, 256, 1024, (void *)EDRAM, 0, 0, 64 * np, s->buf);
        sceGuTexSync();
        if (g_swizzle) {   /* wait for the copy, then reorder the page into the GE's 16-byte x 8-line blocks */
            g_sync_why = 2;
            ge_sync();
            ge_begin();
            swizzle_page(s->buf, 128 * np);
        }
        sceGuTexFlush();
        s->ver[0] = v0;
        s->ver[1] = v1;
        g_ge_tex_uploads++;
    }
    s->use = ++g_use_clock;
    g_last_slot = s;
    return s->buf;
}

/* ---- render state -------------------------------------------------------------------------------------------- */

static void set_filter(int lin)
{
    if (S.filter == lin) return;
    S.filter = lin;
    cmd(0xC6, lin ? ((GU_LINEAR << 8) | GU_LINEAR) : ((GU_NEAREST << 8) | GU_NEAREST));
}

static void set_tex(int on)
{
    if (S.tex == on) return;
    S.tex = on;
    cmd(0x1E, on ? 1 : 0);
}

static void set_tfx(int raw)
{
    if (S.tfx == raw) return;
    S.tfx = raw;
    /* GE TEXFUNC: bits 0-2 function, bit 8 alpha from texture, bit 16 colour doubling */
    cmd(0xC9, raw ? ((GU_TCC_RGBA << 8) | GU_TFX_REPLACE) : ((1 << 16) | (GU_TCC_RGBA << 8) | GU_TFX_MODULATE));
}

static void set_blend(int mode)                 /* -1: opaque, 0-3: PS1 semi-transparency mode */
{
    if (S.blend == mode) return;
    S.blend = mode;
    if (mode < 0) { cmd(0x21, 0); return; }
    cmd(0x21, 1);
    static const uint32_t fa[4] = {0x808080, 0xFFFFFF, 0xFFFFFF, 0x404040}, fb[4] = {0x808080, 0xFFFFFF, 0xFFFFFF, 0xFFFFFF};
    /* B/2 + F/2, B + F, B - F, B + F/4 */
    cmd(0xDF, GU_FIX | (GU_FIX << 4) | ((mode == 2 ? GU_REVERSE_SUBTRACT : GU_ADD) << 8));
    cmd(0xE0, fa[mode]);
    cmd(0xE1, fb[mode]);
}

static void set_atest(int m)                    /* 0 off, 1 texel not transparent, 2 opaque texels, 3 STP texels */
{
    if (S.atest == m) return;
    S.atest = m;
    if (m == 0) { cmd(0x22, 0); return; }
    cmd(0x22, 1);
    if (m == 1) cmd(0xDB, GU_GREATER | (0 << 8) | (0xFF << 16));
    else if (m == 4) cmd(0xDB, GU_GREATER | (0x30 << 8) | (0xFF << 16));   /* filtered texture with transparent texels */
    else if (m == 2) cmd(0xDB, GU_EQUAL | (0xC0 << 8) | (0xC0 << 16));
    else cmd(0xDB, GU_EQUAL | (0x40 << 8) | (0xC0 << 16));
}

static void set_scissor(int x0, int y0, int x1, int y1)   /* inclusive */
{
    if (S.sc[0] == x0 && S.sc[1] == y0 && S.sc[2] == x1 && S.sc[3] == y1) return;
    S.sc[0] = x0; S.sc[1] = y0; S.sc[2] = x1; S.sc[3] = y1;
    /* via the SDK: pspgu keeps its own scissor state and re-sends it, raw GE commands would be overridden */
    if (g_scissor_is_width) sceGuScissor(x0, y0, x1 - x0 + 1, y1 - y0 + 1);
    else sceGuScissor(x0, y0, x1 + 1, y1 + 1);
}

static void set_mask(void)
{
    int code = (g_rs.mask_check ? 2 : 0) | (g_rs.mask_set ? 1 : 0);
    if (S.stencil == code) return;
    S.stencil = code;
    if (g_rs.mask_check) {               /* draw only where the mask bit is clear */
        cmd(0xDC, GU_EQUAL | (0 << 8) | (0xFF << 16));
        cmd(0xDD, GU_KEEP | (GU_KEEP << 8) | ((g_rs.mask_set ? GU_INVERT : GU_KEEP) << 16));
    } else {
        cmd(0xDC, GU_ALWAYS | ((g_rs.mask_set ? 0xFF : 0) << 8) | (0xFF << 16));
        cmd(0xDD, GU_KEEP | (GU_KEEP << 8) | (GU_REPLACE << 16));
    }
}

static void set_dither(void)
{
    int d = (g_rs.texpage >> 9) & 1;
    if (S.dither == d) return;
    S.dither = d;
    cmd(0x20, d ? 1 : 0);
}


static void setup_texture_full(int depth, int page, uint32_t clut);

static void setup_texture(int depth, int page, uint32_t clut)
{
    PHASE_SCOPE(PH_GE_TEX);
    /* Same texture and CLUT as the previous primitive, nothing written into their pages and no GE sync since then
     * (a sync recycles the CLUT arena): the GE state is already right. Most consecutive primitives share them. */
    typedef struct { int depth, page; uint32_t clut, sync, v[4]; const void *cl; uintptr_t tex; Slot *slot; int psm; uint32_t tw; } Memo;
    Memo *const mp = (Memo *)0x00010B00u;   /* scratchpad, after GeHot; depth = -1 from ge_init */
#define M (*mp)
    int clx = (int)(clut & 0x3F) * 16, cly = (int)(clut >> 6) & 0x1FF, cn = depth ? 256 : 16;
    int tp0 = ((page >> 4) & 1) * 16 + (page & 15), tp1 = (tp0 & 16) | ((tp0 + 1) & 15);
    int cp0 = clut_blk(clx, cly), cp1 = clut_blk(clx + cn - 1, cly);
    /* the texture window is part of the key (windowed textures set another GE texture; hi-res and texture windows
     * skipped the memo before - every road primitive set its texture up from scratch, ~10% of the race) */
    uint32_t tw = (uint32_t)g_rs.tw_mask_x | (uint32_t)g_rs.tw_mask_y << 5 | (uint32_t)g_rs.tw_off_x << 10 |
                  (uint32_t)g_rs.tw_off_y << 15;
    if (M.depth == depth && M.page == page && M.clut == clut && M.sync == g_ge_syncs && M.v[0] == page_ver(tp0) &&
        M.v[1] == page_ver(tp1) && M.v[2] == blk_ver(cp0) && M.v[3] == blk_ver(cp1) && S.clut == M.cl &&
        S.tex_ptr == M.tex && S.tex_psm == M.psm && M.tw == tw) {
        M.slot->use = ++g_use_clock;                     /* keep the LRU order of the texture page cache */
        g_memo_hits++;
        return;
    }
    g_memo_miss++;
    setup_texture_full(depth, page, clut);
    M.depth = depth; M.page = page; M.clut = clut; M.sync = g_ge_syncs;
    M.v[0] = page_ver(tp0); M.v[1] = page_ver(tp1); M.v[2] = blk_ver(cp0); M.v[3] = blk_ver(cp1);
    M.cl = S.clut; M.tex = S.tex_ptr; M.slot = g_last_slot; M.psm = S.tex_psm; M.tw = tw;
#undef M
}

/* Texture window (GP0(E2)) on the GE: u' = (u & ~M) | (O & M) with M = mask * 8, O = offset * 8. When M covers the
 * high bits contiguously (M = 256 - W, W a power of two - the usual case: a tiled W x H piece of the page), that is
 * the W-texel tile at (O & M) repeated: the GE samples a W x H texture whose base is the tile's origin in the cached
 * 256x256 page (buffer width 256) and wraps u mod W itself (GU_REPEAT). The base must be 16-byte aligned.
 * Returns 0 for windows the GE cannot do (software rasterizer); log2 sizes in *lw / *lh, byte offset in *off. */
static int tw_axis(int mask, int offset, int *lg, int *o)
{
    int m = (mask & 31) * 8;
    if (!m) { *lg = 8; *o = 0; return 1; }
    int low = m & -m;
    if (m + low != 256) return 0;                    /* not a contiguous high-bit mask */
    *lg = __builtin_ctz((unsigned)low);
    *o = (offset * 8) & m;
    return 1;
}
int g_tw_ge_on = 1;   /* settings.txt tw_ge=0: all texture windows through the software rasterizer */
static int tw_geom(int depth, int *lw, int *lh, int *off)
{
    int ox, oy;
    if (!g_tw_ge_on) return 0;
    if (!tw_axis(g_rs.tw_mask_x, g_rs.tw_off_x, lw, &ox) || !tw_axis(g_rs.tw_mask_y, g_rs.tw_off_y, lh, &oy)) return 0;
    if (*lw < 4 || *lh < 4) return 0;               /* tiny tiles: software (keeps the GE on sizes >= 16) */
    int rb = depth ? 256 : 128, oxb = depth ? ox : ox / 2;
    if (oxb & 15) return 0;
    /* tile origin in the page: linear, or in swizzled 16-byte x 8-line blocks (oy is a multiple of 8) */
    *off = g_swizzle ? (oy / 8) * rb * 8 + (oxb / 16) * 128 : oy * rb + oxb;
    return 1;
}
uint32_t g_tw_ge;   /* primitives with a texture window drawn by the GE (statistics) */

static void setup_texture_full(int depth, int page, uint32_t clut)
{
    if (g_bench_stage == 7) return;
    const uint32_t *cl = clut_get((int)(clut & 0x3F) * 16, (int)(clut >> 6) & 0x1FF, depth ? 256 : 16);
    if (g_bench_stage == 8) return;
    const uint8_t *buf = tex_page(depth, (page & 15) * 64, ((page >> 4) & 1) * 256);
    if (g_bench_stage == 9) return;
    if (S.clut != cl) {   /* sceGuClutLoad as raw commands */
        cmd(0xB0, (uint32_t)(uintptr_t)cl & 0xFFFFFF);
        cmd(0xB1, ((uint32_t)(uintptr_t)cl >> 8) & 0xF0000);
        cmd(0xC4, depth ? 32 : 2);
        S.clut = cl;
        if (depth) g_clut_loads8++; else g_clut_loads4++;
    }
    int lw = 8, lh = 8, off = 0;
    if ((g_rs.tw_mask_x || g_rs.tw_mask_y) && tw_geom(depth, &lw, &lh, &off)) {
        g_tw_ge++;
    }
    /* tex_psm: depth, plus the window size for windowed textures (then never equal to depth: the memo in
     * setup_texture misses and the next unwindowed primitive sets the full page again) */
    int psm = depth | ((8 - lw) << 2) | ((8 - lh) << 6);
    if (S.tex_ptr != (uintptr_t)(buf + off) || S.tex_psm != psm) {
        /* sceGuTexMode + sceGuTexImage as raw commands (the race changes textures for ~75% of the primitives,
         * NFS3 sorts by depth, not by texture); the mode only when the format changes */
        uint32_t tp = (uint32_t)(uintptr_t)(buf + off);
        if ((S.tex_psm & 3) != depth || S.tex_psm < 0) {
            cmd(0xC2, g_swizzle ? 1 : 0);                  /* mode: no mipmaps, swizzled pages (tex_page) */
            cmd(0xC3, depth ? GU_PSM_T8 : GU_PSM_T4);
        }
        g_tex_changes++;
        cmd(0xA0, tp & 0xFFFFFF);
        cmd(0xA8, ((tp >> 8) & 0xF0000) | 256);
        cmd(0xB8, ((uint32_t)lh << 8) | (uint32_t)lw);
        cmd(0xCB, 0);                                      /* texture cache flush: needed (without it textures
                                                            * showed other textures' texels - HUD icons, road) */
        S.tex_ptr = (uintptr_t)(buf + off);
        S.tex_psm = psm;
    }
}

/* ---- hi-res frames ----------------------------------------------------------------------------------------------
 * A "frame" is a PS1 framebuffer region that has been displayed (display start + size). Primitives whose drawing
 * area lies in a frame are drawn twice: into the PS1 VRAM (exact 1x image for readback and render-to-texture) and,
 * mapped to PSP resolution, into one of the two PSP display buffers. Presenting a frame is then just a flip.
 * Mapping: the 4:3 picture in the centre 363x272, or the full 480 pixels for a 16:9 (anamorphic) picture
 * (ge_wide_now). 3D primitives are recognised by vertices the GTE produced in the last frames (PGXP pass). */

/* Hi-res is off by default: fine in PPSSPP (intro, menus, race), but on the real PSP NFS3's race flickers with
 * half-drawn pictures (2026-11-28) - the game draws in several lists per picture and reads displayed frames back,
 * and in hi-res those draws land in the PSP buffer on screen. The perspective-correct 3D pass (pgxp) stays off as
 * well (GT2: the GE's transform mode dropped or distorted parts of the 3D scene on the PSP). Widescreen (settings.txt widescreen=1) only stretches the picture: NFS3 has no view
 * window patch yet. */
int g_hires = 1, g_widescreen = 0;   /* hi-res: PSP resolution (frames drawn mapped to 480x272); settings.txt hires=0 for 1x */
/* GTE perspective projections (RTPS/RTPT vertices): defined in gte.c, outside the ME data block - the main CPU counts
 * them; read uncached (with the GPU path on the ME, its copy in the ME block was overwritten by the ME's cache
 * write-backs: every race picture counted as a 2D screen - no third buffer, no filtering) */
extern uint32_t g_gte_nproj;
#define GTE_NPROJ() (me_on_me() ? ME_UC(g_gte_nproj) : g_gte_nproj)
int g_disp24;                    /* the display area is in 24-bit mode (gpu.c, GP1(08) bit 4) */
static uint16_t *g_conv24;       /* 512x512 15-bit texture for the 24-bit display mode (present_scaled) */
static int g_conv_rect[4] = {-1, -1, 0, 0}, g_conv_dirty = 1;   /* area converted into g_conv24, new data in it */

typedef struct {
    int x, y, w, h, used, drawn, band_clear, n3d_cur, n3d_last;
    int buf;                            /* PSP display buffer (0-2) this frame is drawn into (triple buffering) */
    uint32_t proj_mark;                 /* g_gte_nproj at this frame's previous picture */
    float kx2, ox2, kx3, ox3, ky, oy;   /* precomputed mappings PS1 -> PSP pixels (2D centre / 3D full width) */
    int dl, dr;                         /* primitives into the left / right half since the last present (tbdiag) */
} Frame;
static Frame g_frames[2];
static int g_frame_gen;   /* bumped whenever a frame's mapping changes */

/* Displayed frames are drawn into PS1 VRAM (1x) as well only while the game reads them (as a texture, by a VRAM
 * copy or a CPU readback); otherwise the 1x pass of frame primitives is skipped - about half the GE work. NFS3
 * reads a whole frame now and then (the pause screen's background): the 1x pass stays on for 4 s after the last
 * read (it stayed on for good before). */
int g_frames_read;                 /* the 1x pass is on */
static uint32_t g_frames_read_vb;  /* vblank of the last read */
int g_frames_forced;   /* settings.txt frames1x=1: always draw frame primitives into PS1 VRAM too (debug) */

static void frame_to_1x(int k);
int g_note_readback;   /* gpu.c: the read is a VRAM -> CPU readback */
static int frame_of(int x, int y);
int g_copylog;   /* settings.txt copylog=<vblank>: log VRAM copies and texture reads of frames (debug) */
void ge_note_read(int x, int y, int w, int h)
{
    if (!g_hires) return;
    {
        static int nr;
        if (g_copylog && nr < 200 && ME_UC(g_vblank_count) >= (uint32_t)g_copylog &&
            (frame_of(x, y) >= 0 || frame_of(x + w - 1, y + h - 1) >= 0)) {
            nr++;
            logf_("read: vb %u %d,%d %dx%d (frames %d,%d %dx%d / %d,%d %dx%d)\n", (unsigned)ME_UC(g_vblank_count), x, y, w, h,
                  g_frames[0].x, g_frames[0].y, g_frames[0].w, g_frames[0].h, g_frames[1].x, g_frames[1].y, g_frames[1].w, g_frames[1].h);
        }
    }
    for (int k = 0; k < 2; k++) {
        const Frame *f = &g_frames[k];
        if (f->used && x < f->x + f->w && x + w > f->x && y < f->y + f->h && y + h > f->y) {
            g_frames_read_vb = ME_UC(g_vblank_count);
            if (!g_frames_read) {
                /* its 1x picture in PS1 VRAM is stale: scale the hi-res picture back into it first (NFS3's pause
                 * screen reads the displayed frame as its background; it showed an old picture every other frame) */
                if (f->drawn && g_note_readback) frame_to_1x(k);
                g_frames_read = 1;
                logf_("ge: game reads a displayed frame (%d,%d %dx%d): 1x frame rendering on\n", x, y, w, h);
            }
            return;
        }
    }
}
static void frames_read_decay(void)   /* ge_present */
{
    if (g_frames_read && ME_UC(g_vblank_count) - g_frames_read_vb > 240) {
        g_frames_read = 0;
        logf_("ge: no frame reads for 4 s: 1x frame rendering off\n");
    }
}

typedef struct { uint16_t u, v; uint32_t c; float x, y, z; } HVtx;
typedef struct { float u, v; uint32_t c; float x, y, z; } PVtx;
#define PFMT (GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_3D)
#define HFMT (GU_TEXTURE_16BIT | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)
typedef struct { float u, v; uint32_t c; float x, y, z; } FVtx;   /* hi-res primitives: sub-texel UVs */
#define FFMT (GU_TEXTURE_32BITF | GU_COLOR_8888 | GU_VERTEX_32BITF | GU_TRANSFORM_2D)

static inline float map_x(const Frame *f, float x) { return f->ox2 + x * f->kx2; }
static inline float map_x3(const Frame *f, float x) { return f->ox3 + x * f->kx3; }

/* Recently GTE-projected screen coordinates (hash set, entries expire after a few vblanks) */
#define XYSET 8192
/* one 32-byte entry (a cache line on the PSP) per vertex: key, stamp and the precise position together */
typedef struct { uint32_t key; uint16_t stamp, pad; float px, py, pz; uint32_t pad2[3]; } XyEnt;
static XyEnt g_xy[XYSET] __attribute__((aligned(64)));
static inline uint16_t xy_now(void) { return (uint16_t)(ME_UC(g_vblank_count) >> 1); }
static inline uint32_t xy_hash(uint32_t k) { return (k * 0x9E3779B1u) >> 19; }

/* Precise data per projected vertex (PGXP-style): sub-pixel screen position and view depth, used to draw 3D
 * primitives perspective-correct and without the integer jitter of PS1 coordinates. */
int g_pgxp = 0;          /* perspective-correct, sub-pixel 3D in the hi-res pass */
float g_filter_inset = 1.5f;   /* texels (settings.txt filter_inset=<tenths>) */
int g_tex_filter = 1;    /* bilinear filtering of opaque 3D textures in the hi-res pass (settings / menu "filter") */

void ge_mark_3d_precise(uint32_t xy, float x, float y, float z)
{
    if (!g_pgxp || !g_widescreen || !g_hires) return;
    uint16_t now = xy_now();
    uint32_t h = xy_hash(xy), j = h;
    for (int i = 0; i < 8; i++) {
        uint32_t k = (h + i) & (XYSET - 1);
        if (g_xy[k].key == xy || (uint16_t)(now - g_xy[k].stamp) > 3) { j = k; break; }
    }
    XyEnt *e = &g_xy[j];
    e->key = xy;
    e->stamp = now;
    e->px = x;
    e->py = y;
    e->pz = z;
}

void ge_mark_3d(uint32_t xy) { ge_mark_3d_precise(xy, 0, 0, 0); }

static int xy_find(uint32_t xy)
{
    if (!g_pgxp || !g_widescreen || !g_hires) return -1;   /* only the pgxp pass needs to know 3D vertices */
    uint16_t now = xy_now();
    uint32_t h = xy_hash(xy);
    for (int i = 0; i < 8; i++) {
        uint32_t j = (h + i) & (XYSET - 1);
        if (g_xy[j].key == xy && (uint16_t)(now - g_xy[j].stamp) <= 3) return (int)j;
    }
    return -1;
}

static int is_3d_xy(uint32_t xy) { return xy_find(xy) >= 0; }

/* 16:9 presentation (settings.txt widescreen=1): the whole picture stretched to 480 pixels. The game itself has no
 * widescreen patch yet, so it is off by default. */
int ge_wide_now(void) { return g_widescreen && !g_disp24; }   /* movies (24-bit display) stay 4:3 */
int ge_is3d_xy(uint32_t xy) { return is_3d_xy(xy); }

static void setup_texture(int depth, int page, uint32_t clut);
static void set_tfx(int raw);
static void set_tex(int on);
static void set_filter(int lin);
static void set_scissor(int x0, int y0, int x1, int y1);
static void passes(int prim, int fmt, int n, const void *gv, int tex, int semi, int mode);
static void bind(int target);
static void arena_full(void);
static void ge_begin(void);
static void set_mask(void);

static inline float map_y(const Frame *f, float y) { return f->oy + y * f->ky; }

/* Display swaps take effect at the next vblank (SETBUF_NEXTFRAME): until then the previously shown buffer is still
 * scanned out. Drawing into it earlier shows half-drawn frames on real hardware (PPSSPP's GE finishes instantly). */
static int g_prev_shown = -1;
static int g_disp_buf = -1;   /* the display buffer set with sceDisplaySetFrameBuf */
static int g_swap_vcount;
/* Each buffer: the display vcount at which it was replaced on screen. A replaced buffer is scanned out until the next
 * vblank; with two swaps in one vblank interval (possible with the ME's service thread) not only the previous but
 * the one before it was still on screen - drawing into it tore the picture. */
static uint32_t g_off_vc[3];
static uint8_t g_off_valid[3];
static inline uint32_t disp_vcount(void) { return me_on_me() ? me_vcount() : sceDisplayGetVcount(); }
static void note_replaced(int old, uint32_t vc)
{
    if (old >= 0 && old < 3) { g_off_vc[old] = vc; g_off_valid[old] = 1; }
}
static inline int still_scanned(int b)
{
    if (b < 0 || b > 2 || !g_off_valid[b]) return 0;
    if (disp_vcount() != g_off_vc[b]) { g_off_valid[b] = 0; return 0; }
    return 1;
}

static void wait_scanout_done(int target)
{
    /* a swap still pending (ME): the target is about to be shown or still on screen - complete the swap first */
    if (g_pending_show >= 0 && (target == g_pending_show || target == g_disp_buf)) { g_sync_why = 12; ge_sync(); }
    if (still_scanned(target)) {
        uint64_t t = now_us();
        if (me_on_me()) { while (still_scanned(target)) {} }
        else { sceDisplayWaitVblankStart(); g_off_valid[target] = 0; }
        g_wait_us[0] += now_us() - t; g_wait_n[0]++;
    }
    if (target == g_prev_shown && me_on_me()) {
        uint32_t v = me_vcount();
        if (v == (uint32_t)g_swap_vcount) {
            uint64_t t = now_us();
            while (me_vcount() == v) {}
            g_wait_us[0] += now_us() - t; g_wait_n[0]++;
        }
        g_prev_shown = -1;
    } else if (target == g_prev_shown) {
        if (sceDisplayGetVcount() == (unsigned)g_swap_vcount) {
            uint64_t t = now_us();
            sceDisplayWaitVblankStart();
            /* no re-phase of the emulated vblank here (unlike present_scaled): this wait happens while the game
             * draws, and re-phasing from it ran NFS3's vblanks at ~120 Hz in hi-res */
            g_wait_us[0] += now_us() - t; g_wait_n[0]++;
        }
        g_prev_shown = -1;
    }
}

static void bind(int target)
{
    if (g_cur_fb == target) return;
    if (target >= 0) wait_scanout_done(target);
    g_cur_fb = target;
    if (target < 0) sceGuDrawBufferList(GU_PSM_5551, (void *)0, 1024);
    else sceGuDrawBufferList(GU_PSM_5551, (void *)FB_OFF(target), 512);
    S.sc[0] = -2;                                  /* scissor must be re-sent for the new target */
}

static int frame_of(int x, int y)
{
    if (!g_hires) return -1;
    for (int k = 0; k < 2; k++) {
        const Frame *f = &g_frames[k];
        if (f->used && x >= f->x && x < f->x + f->w && y >= f->y && y < f->y + f->h) return k;
    }
    return -1;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* 16:9 with hi-res: the 3D scene fills 480 columns (GTE x squeezed to 3/4, gte.c). The race HUD (its own ordering
 * table, game.h NFS3_HUD_OT) keeps its 4:3 proportions and moves out to the 16:9 edges by zones: elements in the
 * left part of the PS1 picture (lap times, right edge before 34%) move left by the width of a side band, elements in the right part
 * (minimap, position, split time with its +/-) move right, the middle (speed, gear, pause menu, messages) stays centred. Whole elements move
 * by the same amount, so digits stay next to their icons (scaling positions towards the edges, as the GT2 port did,
 * tore NFS3's lap time away from its clock icon). The zone of a primitive in a small drawing area of its own (the
 * minimap) is the zone of that area. Primitives over 90% of the frame's width (fades, the pause darkening) stay
 * stretched to the full width. Out: X = b + (x - a) * k (k = 0: plain map_x). */
static void hud_map(const Frame *f, int lo, int hi, int ylo, int yhi, float *k, float *a, float *b)
{
    (void)ylo; (void)yhi;
    float fx = (float)f->x, fw = (float)f->w;
    *k = f->kx3 * 0.75f; *a = fx + fw * 0.5f; *b = 240.0f;
    if ((float)(hi - lo) > fw * 0.9f) { *k = 0; return; }
    /* by the element's edges: the lap times end at 32% of the width, the speed's hundreds digit (a primitive of
     * its own) starts at 35% - by its centre it went left with the lap times */
    float l = (float)lo, r = (float)hi;
    if ((float)(g_rs.clip_x1 - g_rs.clip_x0) < fw * 0.5f) { l = (float)g_rs.clip_x0; r = (float)g_rs.clip_x1; }
    float band = 240.0f - fw * 0.5f * *k;   /* side band: 60 PSP pixels */
    if ((r - fx) / fw < 0.34f) *b -= band;
    else if ((l - fx) / fw > 0.655f) *b += band;   /* the gear dial ends at 65%; the split time's +/- starts after it */
}

/* scissor in the hi-res buffer for the current drawing area */
static void hires_scissor(const Frame *f, int is3d)
{
    /* the mapped rectangle only changes with the drawing area: cache it */
    static const Frame *lf;
    static int lis3d = -1, lgen = -1, lc[4] = {-1, -1, -1, -1}, r[4];
    if (f != lf || lgen != g_frame_gen || is3d != lis3d || lc[0] != g_rs.clip_x0 || lc[1] != g_rs.clip_y0 || lc[2] != g_rs.clip_x1 ||
        lc[3] != g_rs.clip_y1) {
        lf = f; lgen = g_frame_gen; lis3d = is3d; lc[0] = g_rs.clip_x0; lc[1] = g_rs.clip_y0; lc[2] = g_rs.clip_x1; lc[3] = g_rs.clip_y1;
        float (*mx)(const Frame *, float) = is3d ? map_x3 : map_x;
        r[0] = clampi((int)(mx(f, (float)g_rs.clip_x0) + 0.5f), 0, 479);
        r[2] = clampi((int)(mx(f, (float)g_rs.clip_x1 + 1) + 0.5f) - 1, 0, 479);
        r[1] = clampi((int)(map_y(f, (float)g_rs.clip_y0) + 0.5f), 0, 271);
        r[3] = clampi((int)(map_y(f, (float)g_rs.clip_y1 + 1) + 0.5f) - 1, 0, 271);
    }
    set_scissor(r[0], r[1], r[2], r[3]);
}

static void flat_sprite(float x0, float y0, float x1, float y1, uint32_t c)
{
    HVtx *v = sceGuGetMemory(2 * (int)sizeof(HVtx));
    v[0] = (HVtx){0, 0, c, x0, y0, 0};
    v[1] = (HVtx){0, 0, c, x1, y1, 0};
    sceGuDrawArray(GU_SPRITES, HFMT, 2, 0, v);
}

/* Before the first draw into a frame after it was shown: clear the side bands left and right of the picture,
 * which nothing else overwrites (4:3 hi-res showed stale pictures there, e.g. from an earlier screen). */
int g_tbdiag;   /* settings.txt tbdiag=<vblank>: log the triple-buffer decisions from then on */
static void prepare_frame(int k)
{
    Frame *f = &g_frames[k];
    f->drawn = 1;
    if (!f->band_clear) return;
    f->band_clear = 0;
    /* first draw of a new picture into this buffer. 3D pictures: the GTE projections since this buffer's previous
     * picture (/16) - cheap, and robust (counting primitives with marked GTE vertices took a race picture for a 2D
     * screen now and then: in 16:9 it was squeezed to 4:3 with black corners in the sky) */
    uint32_t np = GTE_NPROJ();
    f->n3d_last = (int)((np - f->proj_mark) >> 4);
    f->proj_mark = np;
    f->n3d_cur = 0;
    /* Triple buffering: the frame's PSP buffer may still be on screen (the swap to the other frame takes effect at
     * the next PSP vblank). A 3D picture is drawn completely anew each time, so it moves to the third buffer instead
     * of waiting for that vblank (waiting locked the race to 30 fps). 2D screens may redraw only parts and keep
     * their buffer (bind waits). */
    {
        extern int g_tbdiag;
        static int nd;
        if (g_tbdiag && nd < 40 && ME_UC(g_vblank_count) >= (uint32_t)g_tbdiag) {
            nd++;
            logf_("tb: frame %d n3d %d buf %d disp %d prev %d pending %d other %d\n", k, f->n3d_last, f->buf, g_disp_buf,
                  g_prev_shown, g_pending_show, g_frames[k ^ 1].used ? g_frames[k ^ 1].buf : -1);
        }
    }
    if (f->n3d_last >= 32 && (f->buf == g_disp_buf || f->buf == g_prev_shown || f->buf == g_pending_show)) {
        /* busy: the other frame's buffer, the one on screen and the one whose swap is pending (ME); the previously
         * shown one is free after the next vblank - take it only when nothing else is (bind waits for it) */
        int other = g_frames[k ^ 1].used ? g_frames[k ^ 1].buf : -1, pick = -1;
        for (int pass = 0; pass < 2 && pick < 0; pass++)
            for (int b = 0; b < 3; b++)
                if (b != other && b != g_disp_buf && b != g_pending_show &&
                    (pass || (b != g_prev_shown && !still_scanned(b)))) { pick = b; break; }
        if (pick >= 0 && pick != f->buf) { f->buf = pick; g_tb_moves++; }
    }
    /* 16:9: no bands - every primitive is mapped to the full width or (race HUD) drawn over the 3D picture. (Bands
     * for pictures without GTE projections blacked out the sides of the paused race picture, which the game does
     * not redraw while paused.) */
    float bl = map_x(f, (float)f->x), br = map_x(f, (float)(f->x + f->w));
    if (bl <= 0.5f && br >= 479.5f) return;   /* no bands */
    bind(f->buf);
    set_scissor(0, 0, 479, 271);
    set_tex(0); set_blend(-1); set_atest(0);
    S.stencil = -1;
    sceGuStencilFunc(GU_ALWAYS, 0, 0xFF);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    flat_sprite(0, 0, bl, 272, 0xFF000000u);
    flat_sprite(br, 0, 480, 272, 0xFF000000u);
}

/* Hi-res frame -> the data of a VRAM readback (gpu.c gpu_read): the PSP picture scaled down by the CPU (nearest).
 * Rare (NFS3: the pause screen reads the displayed frame back as its background; its 1x copy in VRAM is stale in
 * hi-res). PS1 VRAM itself is not written: writing the picture there (GE or CPU) broke the road textures for the
 * rest of the race - cause not found yet. */
uint16_t *g_rb_buf;      /* scaled picture, g_rb_rect[2] x g_rb_rect[3] */
int g_rb_rect[4], g_rb_on;
static void frame_to_1x(int k)
{
    Frame *f = &g_frames[k];
    if (me_on_me() || f->w > 640 || f->h > 512) return;   /* the ME cannot read eDRAM */
    if (!g_rb_buf) g_rb_buf = memalign(64, 640 * 512 * 2);
    if (!g_rb_buf) return;
    g_sync_why = 3;
    ge_sync();                                     /* the hi-res picture is complete */
    ge_begin();                                    /* callers may be building a list (tex_page) */
    const uint16_t *src = (const uint16_t *)(0x40000000u | (EDRAM + FB_OFF(f->buf)));
    float x0 = map_x(f, (float)f->x), kx = (map_x(f, (float)(f->x + f->w)) - x0) / (float)f->w;
    float ky = 272.0f / (float)f->h;
    for (int y = 0; y < f->h; y++) {
        int sy = (int)(((float)y + 0.5f) * ky);
        if (sy > 271) sy = 271;
        const uint16_t *srow = src + sy * 512;
        uint16_t *drow = g_rb_buf + y * f->w;
        for (int x = 0; x < f->w; x++) {
            int sx = (int)(x0 + ((float)x + 0.5f) * kx);
            drow[x] = srow[sx < 0 ? 0 : sx > 479 ? 479 : sx];
        }
    }
    g_rb_rect[0] = f->x; g_rb_rect[1] = f->y; g_rb_rect[2] = f->w; g_rb_rect[3] = f->h;
    g_rb_on = 1;
    logf_("ge: hi-res frame %d (%d,%d %dx%d, buffer %d) scaled for a readback\n", k, f->x, f->y, f->w, f->h, f->buf);
}

/* ---- drawing ------------------------------------------------------------------------------------------------- */

/* Draw call without pspgu's sceGuDrawArray, which calls the kernel (sceGeListUpdateStallAddr) every time. The
 * commands go straight into the list; every 32nd draw goes through sceGuDrawArray so the GE keeps running. */

int g_draw_kick = 32;   /* settings.txt draw_kick: every n-th draw goes through sceGuDrawArray (stall address) */
static void draw_array(int prim, int vtype, int n, const void *v)
{
    if (++g_draws >= g_draw_kick) {
        g_draws = 0;
        g_last_vtype = vtype;
        sceGuDrawArray(prim, vtype, n, 0, v);
        return;
    }
    if (vtype != g_last_vtype) { cmd(0x12, (uint32_t)vtype); g_last_vtype = vtype; }
    cmd(0x10, (uint32_t)(((uintptr_t)v >> 8) & 0xF0000));
    cmd(0x01, (uint32_t)((uintptr_t)v & 0xFFFFFF));
    cmd(0x04, (uint32_t)((prim << 16) | n));
}

static void passes(int prim, int fmt, int n, const void *gv, int tex, int semi, int mode)
{
    if (!semi) {
        set_blend(-1);
        set_atest(!tex ? 0 : S.filter ? 4 : 1);   /* filtered: transparent texels fade, cut at alpha 0x30 */
        draw_array(prim, fmt, n, gv);
    } else if (!tex) {
        set_blend(mode);
        set_atest(0);
        draw_array(prim, fmt, n, gv);
    } else {
        set_blend(-1);
        set_atest(2);                    /* texels without the STP bit: opaque */
        draw_array(prim, fmt, n, gv);
        set_blend(mode);
        set_atest(3);                    /* texels with the STP bit: blended */
        draw_array(prim, fmt, n, gv);
    }
}

int g_flatlog;   /* settings.txt flatlog=<vblank>: log flat wide primitives (debug) */
int g_crack_fix = 1;
float g_crack_grow = 0.8f;   /* PSP pixels (settings.txt crack_grow=<tenths>) */   /* settings.txt crack_fix=0: hi-res polygons exactly as mapped */
/* vis1: visible in the PS1 drawing area; fk: hi-res frame or -1 */
static void draw(int prim, int n, const GeVtx *v, int tex, int semi, int mode, int vis1, int fk, int is3d_any,
                 const int *xyj)
{
    PHASE_SCOPE(PH_GE_DRAW);
    int is3d = is3d_any && g_widescreen;   /* 3D mapping (full width) only in 16:9; is3d_any counts 3D pictures */
    set_mask();
    set_dither();
    if (g_bench_stage == 10) { check_list(); return; }
    if (vis1 && (fk < 0 || g_frames_read || g_frames_forced)) {
        bind(-1);
        if (g_bench_stage == 11) { check_list(); return; }
        set_filter(0);
        set_scissor(g_rs.clip_x0, g_rs.clip_y0, g_rs.clip_x1, g_rs.clip_y1);
        if (g_bench_stage == 12) { check_list(); return; }
        GeVtx *gv = valloc_v(n * (int)sizeof(GeVtx));
        if (g_bench_stage == 13) { check_list(); return; }
        memcpy(gv, v, n * sizeof(GeVtx));
        if (g_bench_stage == 5) { check_list(); return; }
        passes(prim, VFMT, n, gv, tex, semi, mode);
        if (g_bench_stage == 6) { g_ge_prims++; check_list(); return; }
    }
    if (fk >= 0) {
        Frame *f = &g_frames[fk];
        if (g_tbdiag) { if (v[0].x - f->x < f->w / 2) f->dl++; else f->dr++; }
        bind(f->buf);
        if (is3d_any) f->n3d_cur++;
        hires_scissor(f, is3d);
        if (g_bench_stage == 16) { check_list(); return; }
        if (is3d && g_pgxp && xyj && prim == GU_TRIANGLE_STRIP) {
            PVtx *pv = valloc_v(n * (int)sizeof(PVtx));
            int ok = 1;
            for (int i = 0; i < n && ok; i++) {
                int rx = v[i].x - g_rs.off_x, ry = v[i].y - g_rs.off_y;
                int j = xyj ? xyj[i] : -1;
                const XyEnt *e = j >= 0 ? &g_xy[j] : 0;
                if (!e || e->pz < 1.0f || e->px - rx > 2 || rx - e->px > 2 ||
                    e->py - ry > 2 || ry - e->py > 2) { ok = 0; break; }
                float z = e->pz;
                float hx = map_x3(f, e->px + g_rs.off_x), hy = map_y(f, e->py + g_rs.off_y);
                pv[i] = (PVtx){v[i].u / 256.0f, v[i].v / 256.0f, v[i].c, (hx - VPX) * g_tix * z, (hy - VPY) * g_tiy * z, z};
            }
            if (ok) {
                /* Perspective-correct interpolation depends only on the ratios of w. The real GE interpolates u/w
                 * with limited precision: with w in the thousands the texture coordinates of near walls collapse into
                 * a few steps (huge blocky texels, PSP only - PPSSPP is exact). Scale w around 1 (geometric mean of
                 * the extremes), so neither the near nor the far end needs a large or a tiny 1/w. */
                float zmax = pv[0].z, zmin = pv[0].z;
                for (int i = 1; i < n; i++) {
                    if (pv[i].z > zmax) zmax = pv[i].z;
                    if (pv[i].z < zmin) zmin = pv[i].z;
                }
                float k = 1.0f / sqrtf(zmin * zmax);
                for (int i = 0; i < n; i++) { pv[i].x *= k; pv[i].y *= k; pv[i].z *= k; }
                /* bilinear for opaque textures; with transparent texels too, but then only where the filtered alpha
                 * is mostly opaque (the transparent texels' black would otherwise darken the edges a lot) */
                int filt = tex && !semi && g_tex_filter;
                set_filter(filt);
                if (filt && g_clut_transparent) {
                    set_blend(-1);
                    set_atest(4);
                    draw_array(prim, PFMT, n, pv);
                } else
                    passes(prim, PFMT, n, pv, tex, semi, mode);
                g_ge_pgxp++;
                g_ge_prims++;
                check_list();
                return;
            }
        }
        FVtx *hv = valloc_v(n * (int)sizeof(FVtx));
        /* 16:9: 2D primitives keep 4:3 proportions (hud_map) */
        float hk = 0, ha = 0, hb = 0;
        if (!is3d && g_widescreen) {
            int lo = v[0].x, hi = v[0].x, ylo = v[0].y, yhi = v[0].y;
            for (int i = 1; i < n; i++) {
                if (v[i].x < lo) lo = v[i].x;
                if (v[i].x > hi) hi = v[i].x;
                if (v[i].y < ylo) ylo = v[i].y;
                if (v[i].y > yhi) yhi = v[i].y;
            }
            hud_map(f, lo, hi, ylo, yhi, &hk, &ha, &hb);
            if (hk != 0) {   /* the drawing area moves with the element (the minimap draws inside its own) */
                int sx0 = clampi((int)(hb + ((float)g_rs.clip_x0 - ha) * hk + 0.5f), 0, 479);
                int sx1 = clampi((int)(hb + ((float)g_rs.clip_x1 + 1 - ha) * hk + 0.5f) - 1, 0, 479);
                int sy0 = clampi((int)(map_y(f, (float)g_rs.clip_y0) + 0.5f), 0, 271);
                int sy1 = clampi((int)(map_y(f, (float)g_rs.clip_y1 + 1) + 0.5f) - 1, 0, 271);
                set_scissor(sx0, sy0, sx1, sy1);
            }
        }
        /* One pass over the vertices in local variables, each output vertex written once: hv lies in uncached eDRAM,
         * and reading it back (UV centre, filter size test) cost ~4 fps in races. */
        float lx[4], ly[4];
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f;
        int su = 0, sv = 0;
        for (int i = 0; i < n; i++) {
            float x = is3d ? map_x3(f, v[i].x) : hk != 0 ? hb + ((float)v[i].x - ha) * hk : map_x(f, v[i].x);
            float y = map_y(f, v[i].y);
            lx[i] = x; ly[i] = y;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
            su += v[i].u; sv += v[i].v;
        }
        /* Bilinear filtering (settings.txt / menu "filter"): opaque textured primitives of 3D pictures, not the race
         * HUD's list, not 2D screens (text, menus stay sharp), not semi-transparent ones (their STP alpha tests need
         * exact texel alpha), not CLUTs with transparent entries (their black blended into the edges), not slivers
         * under 3 PSP pixels (far road rows mixed in the next texture row). */
        extern int g_walk_hud;
        int filt = g_tex_filter && tex && !semi && !g_walk_hud && f->n3d_last >= 32 && !g_clut_transparent &&
                   y1 - y0 >= 3.0f && x1 - x0 >= 3.0f;
        if (g_bench_stage == 21) filt = 0;
        /* Textured polygons: UVs move towards the polygon's UV centre - half a texel, one and a half when filtered.
         * The PS1 never draws the right and bottom edges, so the texels at the maximum u / v are not part of the
         * picture; the GE sampled them at edge pixels (the neighbouring texture's border: dotted / dashed lines). */
        if (tex && prim == GU_TRIANGLE_STRIP && g_bench_stage != 21) {
            float inv = n == 4 ? 0.25f : n == 3 ? (1.0f / 3.0f) : 1.0f / (float)n;
            float cu = (float)su * inv, cv = (float)sv * inv, in = filt ? g_filter_inset : 0.5f;
            for (int i = 0; i < n; i++) {
                float u = (float)v[i].u, w = (float)v[i].v, du = cu - u, dv = cv - w;
                hv[i] = (FVtx){u + (du > in ? in : du < -in ? -in : du), w + (dv > in ? in : dv < -in ? -in : dv),
                               v[i].c, lx[i], ly[i], 0};
            }
        } else {
            for (int i = 0; i < n; i++) hv[i] = (FVtx){(float)v[i].u, (float)v[i].v, v[i].c, lx[i], ly[i], 0};
        }
        set_filter(filt);
        if (g_bench_stage == 17) { check_list(); return; }
        passes(prim, FFMT, n, hv, tex, semi, mode);
        if (g_bench_stage == 18) return;
    }
    g_ge_prims++;
    check_list();
}


static int too_big(const int *b) { return b[2] - b[0] >= 1024 || b[3] - b[1] >= 512; }

/* Clip the bounding box to the drawing area; 0 if nothing of it is inside. */
static int clip_box(int *b)
{
    if (b[0] < g_rs.clip_x0) b[0] = g_rs.clip_x0;
    if (b[1] < g_rs.clip_y0) b[1] = g_rs.clip_y0;
    if (b[2] > g_rs.clip_x1) b[2] = g_rs.clip_x1;
    if (b[3] > g_rs.clip_y1) b[3] = g_rs.clip_y1;
    return b[0] <= b[2] && b[1] <= b[3];
}

int g_cur_gour;   /* the current polygon is gouraud shaded (sw8 diagnostics) */
int g_sw8;   /* settings.txt sw8=1 (diagnostics): 8-bit textured primitives through the software rasterizer */
static int needs_sw(int tex, int depth)
{
    extern int g_cur_gour;
    int sw8 = g_sw8 == 1 || (g_sw8 == 2 && g_cur_gour) || (g_sw8 == 3 && !g_cur_gour);
    if (!tex) return 0;
    if (depth >= 2 || (sw8 && depth == 1)) return 1;
    int lw, lh, off;
    return (g_rs.tw_mask_x || g_rs.tw_mask_y) && !tw_geom(depth, &lw, &lh, &off);
}

static void mirror(int x, int y, int w, int h);

/* Common tail of all primitives: decide targets, run the software fallback or the GE passes. */
static void submit(int prim, int n, const GeVtx *v, int *box, int tex, int depth, int page, uint32_t clut, int raw,
                   int semi, int mode, void (*sw)(const uint32_t *), const uint32_t *w, int is3d, const int *xyj)
{
    if (too_big(box)) return;
    {   /* debug: flat wide primitives (thin dashed lines on the road in hi-res) */
        extern int g_flatlog;
        static int nfl;
        if (g_flatlog && nfl < 300 && ME_UC(g_vblank_count) >= (uint32_t)g_flatlog && box[3] - box[1] <= 1 &&
            box[2] - box[0] >= 16) {
            nfl++;
            logf_("flat: vb %u prim %d n %d box %d,%d-%d,%d tex %d semi %d op %08x %08x %08x %08x %08x %08x\n",
                  (unsigned)g_vblank_count, prim, n, box[0], box[1], box[2], box[3], tex, semi, w[0], w[1], w[2], w[3],
                  w[4], w[5]);
        }
    }
    int vis1 = clip_box(box);
    if (!vis1) return;
    int fk = frame_of(g_rs.clip_x0, g_rs.clip_y0);
    {   /* tbdiag: the primitives of the first pictures from then on */
        static int npl;
        if (g_tbdiag && npl < 80 && ME_UC(g_vblank_count) >= (uint32_t)g_tbdiag) {
            npl++;
            logf_("prim: vb %u fk %d n %d box %d,%d-%d,%d tex %d d%d page %03x clut %04x semi %d m%d 1x %d op %08x %08x %08x %08x\n",
                  (unsigned)ME_UC(g_vblank_count), fk, n, box[0], box[1], box[2], box[3], tex, depth, page & 0x1FF, clut, semi,
                  mode, g_frames_read, w[0], w[1], w[2], w[3]);
        }
    }
    if (g_hires) {   /* hi-res diagnostics (gpu.c log): draws into the PSP buffer on screen, primitives outside frames */
        if (fk >= 0 && (g_frames[fk].buf == g_disp_buf || g_frames[fk].buf == g_prev_shown)) g_hr_on_shown++;
        else if (fk < 0) g_hr_noframe++;
        else g_hr_ok++;
        if (fk < 0 && g_hr_logged < 12) {
            g_hr_logged++;
            logf_("hires: primitive outside the frames: clip %d,%d-%d,%d offset %d,%d frames %d,%d %dx%d / %d,%d %dx%d shown %d\n",
                  g_rs.clip_x0, g_rs.clip_y0, g_rs.clip_x1, g_rs.clip_y1, g_rs.off_x, g_rs.off_y, g_frames[0].x,
                  g_frames[0].y, g_frames[0].w, g_frames[0].h, g_frames[1].x, g_frames[1].y, g_frames[1].w,
                  g_frames[1].h, g_shown);
        }
    }
    if (needs_sw(tex, depth) && sw) {
        g_sync_why = 8;
        ge_sync();
        g_sw_why[depth >= 2 ? 0 : (g_rs.tw_mask_x || g_rs.tw_mask_y) ? 1 : 2]++;
        if (g_vshadow && g_ge_drawn_any) {
            /* the software rasterizer reads the texture page, the CLUT and the drawing area under the primitive
             * (blending, mask check): only their stale blocks come back from the GE (the whole 1 MB VRAM per
             * primitive cost ~7 ms on the ME - 3 fps in race scenes with ~20 such primitives per frame) */
            int tx = (page & 15) * 64, ty = ((page >> 4) & 1) * 256, tw = 64 << depth;
            int clx = (int)(clut & 0x3F) * 16, cly = (int)(clut >> 6) & 0x1FF;
            int r[4][4] = {{box[0], box[1], box[2], box[3]},
                           {tx, ty, tx + (tw > 256 ? 256 : tw) - 1, ty + 255},
                           {0, ty, tx + tw - 1 - 1024, ty + 255},                   /* page past x 1023 wraps */
                           {clx, cly, clx + (depth ? 255 : 15), cly}};
            g_sw_blocks += (uint32_t)pull_rects((const int (*)[4])r, depth < 2 ? 4 : 3);
        }
        sw(w);
        touch(box[0], box[1], box[2], box[3], 0);
        ge_push(box[0], box[1], box[2] - box[0] + 1, box[3] - box[1] + 1);
        g_ge_sw_prims++;
        if (fk >= 0) mirror(box[0], box[1], box[2] - box[0] + 1, box[3] - box[1] + 1);
        return;
    }
    if (g_bench_stage == 3) return;
    if (g_vtop > H.vlimit - 1024) arena_full();
    ge_begin();
    if (fk >= 0) prepare_frame(fk);
    int ph = g_phase;
    g_phase = PH_GE_TEX;
    if (g_bench_stage == 19) tex = 0;   /* benchmark: untextured (texture fetch cost of the GE) */
    if (tex) { setup_texture(depth, page, clut); set_tfx(raw); }
    if (g_bench_stage == 20) tex = 0;   /* benchmark: texture set up, drawn untextured */
    set_tex(tex);
    if (g_bench_stage == 4 || (g_bench_stage >= 7 && g_bench_stage <= 9)) { check_list(); return; }
    g_phase = PH_GE_DRAW;
    /* 16:9: 3D = everything except the race HUD's list (game.h NFS3_HUD_OT) - per-primitive GTE vertex marks cost
     * ~25% of the race; with pgxp the marks decide as before */
    extern int g_walk_hud;
    if (!g_pgxp) is3d = !g_walk_hud;
    draw(prim, n, v, tex, semi, mode, vis1, fk, is3d, xyj);
    g_phase = PH_GE_TOUCH;
    if (g_bench_stage >= 10 && g_bench_stage <= 14) { g_phase = ph; return; }
    /* PS1 VRAM changed only if the 1x pass drew it: a hi-res frame primitive with the 1x pass off went to the PSP
     * buffer only (its VRAM stays as it was; reads of the frame switch the 1x pass on, ge_note_read) */
    if (vis1 && (fk < 0 || g_frames_read || g_frames_forced)) touch(box[0], box[1], box[2], box[3], 1);
    g_phase = ph;
}

/* ---- primitives ---------------------------------------------------------------------------------------------- */

void ge_polygon(const uint32_t *w)
{
    PHASE_SCOPE(PH_GE_PRIM);
    int ph_ = g_phase;
    g_phase = PH_GE_PRIM;
    uint32_t op = w[0] >> 24;
    int quad = op & 8, tex = (op & 4) != 0, gour = op & 0x10, semi = (op & 2) != 0, raw = op & 1;
    int n = quad ? 4 : 3, k = 0, n3d = 0, xyj[4];
    g_cur_gour = gour != 0;
    GeVtx v[4];
    uint32_t col = w[k++] & 0xFFFFFF, clut = 0, page = 0;
    int box[4] = {4096, 4096, -4096, -4096};
    for (int i = 0; i < n; i++) {
        if (i > 0 && gour) col = w[k++] & 0xFFFFFF;
        uint32_t xy = w[k++];
        xyj[i] = xy_find(xy);
        n3d += xyj[i] >= 0;
        int x = sx11(xy) + g_rs.off_x, y = sx11(xy >> 16) + g_rs.off_y;
        if (x < box[0]) box[0] = x;
        if (y < box[1]) box[1] = y;
        if (x > box[2]) box[2] = x;
        if (y > box[3]) box[3] = y;
        v[i].x = (int16_t)x; v[i].y = (int16_t)y; v[i].z = 0; v[i].pad = 0;
        v[i].c = 0xFF000000u | col;
        v[i].u = v[i].v = 0;
        if (tex) {
            uint32_t uv = w[k++];
            v[i].u = uv & 0xFF;
            v[i].v = (uv >> 8) & 0xFF;
            if (i == 0) clut = uv >> 16;
            if (i == 1) page = uv >> 16;
        }
    }
    if (tex) g_rs.texpage = (g_rs.texpage & ~0x9FFu) | (page & 0x9FF);
    int depth = (int)(page >> 7) & 3, mode = (g_rs.texpage >> 5) & 3;
    if (g_bench_stage != 2)
        submit(GU_TRIANGLE_STRIP, n, v, box, tex, depth, (int)page, clut, raw, semi, mode, raster_polygon, w, n3d >= 2, xyj);
    g_phase = ph_;
}

void ge_rect(const uint32_t *w)
{
    PHASE_SCOPE(PH_GE_PRIM);
    int ph_ = g_phase;
    g_phase = PH_GE_PRIM;
    uint32_t op = w[0] >> 24;
    int tex = (op & 4) != 0, semi = (op & 2) != 0, raw = op & 1, sz = (op >> 3) & 3, k = 1;
    uint32_t col = w[0] & 0xFFFFFF, xy = w[k++], clut = 0;
    int x0 = sx11(xy) + g_rs.off_x, y0 = sx11(xy >> 16) + g_rs.off_y, u0 = 0, v0 = 0;
    if (tex) {
        uint32_t uv = w[k++];
        u0 = uv & 0xFF;
        v0 = (uv >> 8) & 0xFF;
        clut = uv >> 16;
    }
    int ww, hh;
    switch (sz) {
    case 0: ww = w[k] & 0x3FF; hh = (w[k] >> 16) & 0x1FF; break;
    case 1: ww = hh = 1; break;
    case 2: ww = hh = 8; break;
    default: ww = hh = 16; break;
    }
    if (!ww || !hh) { g_phase = ph_; return; }
    int depth = (g_rs.texpage >> 7) & 3, mode = (g_rs.texpage >> 5) & 3;
    int box[4] = {x0, y0, x0 + ww - 1, y0 + hh - 1};
    GeVtx v[2] = {
        {(uint16_t)u0, (uint16_t)v0, 0xFF000000u | col, (int16_t)x0, (int16_t)y0, 0, 0},
        {(uint16_t)(u0 + ww), (uint16_t)(v0 + hh), 0xFF000000u | col, (int16_t)(x0 + ww), (int16_t)(y0 + hh), 0, 0},
    };
    if (g_bench_stage == 2) return;
    submit(GU_SPRITES, 2, v, box, tex, depth, (int)(g_rs.texpage & 0x1F) | (depth << 7), clut, raw, semi, mode,
           raster_rect, w, 0, 0);
    g_phase = ph_;
}

void ge_line(int x0, int y0, uint32_t c0, int x1, int y1, uint32_t c1, int semi)
{
    PHASE_SCOPE(PH_GE_PRIM);
    uint32_t x0r = (uint32_t)x0, y0r = (uint32_t)y0, x1r = (uint32_t)x1, y1r = (uint32_t)y1;
    x0 = sx11(x0) + g_rs.off_x; y0 = sx11(y0) + g_rs.off_y;
    x1 = sx11(x1) + g_rs.off_x; y1 = sx11(y1) + g_rs.off_y;
    int box[4] = {x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, x0 > x1 ? x0 : x1, y0 > y1 ? y0 : y1};
    GeVtx v[2] = {
        {0, 0, 0xFF000000u | c0, (int16_t)x0, (int16_t)y0, 0, 0},
        {0, 0, 0xFF000000u | c1, (int16_t)x1, (int16_t)y1, 0, 0},
    };
    int n3d = is_3d_xy(((uint32_t)y0r << 16) | (x0r & 0xFFFF)) + is_3d_xy(((uint32_t)y1r << 16) | (x1r & 0xFFFF));
    if (g_bench_stage == 2) return;
    submit(GU_LINES, 2, v, box, 0, 0, 0, 0, 0, semi, (g_rs.texpage >> 5) & 3, 0, 0, n3d >= 2, 0);
}

/* ---- fills, copies, uploads ---------------------------------------------------------------------------------- */

static void fill_state(void)
{
    set_tex(0);
    set_blend(-1);
    set_atest(0);
    S.stencil = -1;
    sceGuStencilFunc(GU_ALWAYS, 0, 0xFF);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    S.dither = 0;
    sceGuDisable(GU_DITHER);
}

int ge_fill(int x, int y, int w, int h, uint16_t col)
{
    if (!g_use_ge || !w || !h || x + w > 1024 || y + h > 512) return 0;
    ge_begin();
    fill_state();
    bind(-1);
    set_scissor(x, y, x + w - 1, y + h - 1);     /* fill ignores the drawing area and the mask bit */
    uint32_t c = 0xFF000000u | ((uint32_t)((col >> 10) & 31) << 19) | ((uint32_t)((col >> 5) & 31) << 11) | ((uint32_t)(col & 31) << 3);
    GeVtx *gv = sceGuGetMemory(2 * (int)sizeof(GeVtx));
    gv[0] = (GeVtx){0, 0, c, (int16_t)x, (int16_t)y, 0, 0};
    gv[1] = (GeVtx){0, 0, c, (int16_t)(x + w), (int16_t)(y + h), 0, 0};
    sceGuDrawArray(GU_SPRITES, VFMT, 2, 0, gv);
    touch(x, y, x + w - 1, y + h - 1, 1);
    for (int k = 0; k < 2; k++) {                /* same fill in the hi-res frames it touches */
        Frame *f = &g_frames[k];
        if (!g_hires || !f->used || x >= f->x + f->w || x + w <= f->x || y >= f->y + f->h || y + h <= f->y) continue;
        int whole = x <= f->x && y <= f->y && x + w >= f->x + f->w && y + h >= f->y + f->h;
        prepare_frame(k);
        bind(f->buf);
        if (whole && g_widescreen) {
            f->band_clear = 0;
            set_scissor(0, 0, 479, 271);
            flat_sprite(0, 0, 480, 272, c);
        } else {
            set_scissor(0, 0, 479, 271);
            flat_sprite(map_x(f, (float)x), map_y(f, (float)y), map_x(f, (float)(x + w)), map_y(f, (float)(y + h)), c);
        }
    }
    check_list();
    return 1;
}

/* Copy a VRAM rectangle (written by the CPU, a GE copy or the software rasterizer) into the hi-res frames. */
static void mirror(int x, int y, int w, int h)
{
    for (int k = 0; k < 2; k++) {
        Frame *f = &g_frames[k];
        if (!g_hires || !f->used) continue;
        int ix0 = x > f->x ? x : f->x, iy0 = y > f->y ? y : f->y;
        int ix1 = x + w < f->x + f->w ? x + w : f->x + f->w, iy1 = y + h < f->y + f->h ? y + h : f->y + f->h;
        if (ix0 >= ix1 || iy0 >= iy1) continue;
        ge_begin();
        prepare_frame(k);
        bind(f->buf);
        set_scissor(0, 0, 479, 271);
        set_blend(-1); set_atest(0); set_tex(1);
        S.stencil = -1;
        sceGuStencilFunc(GU_ALWAYS, 0, 0xFF);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
        sceGuTexMode(GU_PSM_5551, 0, 0, 0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
        sceGuTexFilter(GU_LINEAR, GU_LINEAR);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuTexFlush();
        S.tfx = -1; S.tex_ptr = 0; S.tex_psm = -1;
        for (int s0 = ix0; s0 < ix1; s0 += 256) {
            int s1 = s0 + 256 < ix1 ? s0 + 256 : ix1, ax = s0 & ~7;
            sceGuTexImage(0, 512, 512, 1024, (void *)(EDRAM + (unsigned)iy0 * 2048 + (unsigned)ax * 2));
            HVtx *v = sceGuGetMemory(2 * (int)sizeof(HVtx));
            v[0] = (HVtx){(uint16_t)(s0 - ax), 0, 0xFFFFFFFFu, map_x(f, (float)s0), map_y(f, (float)iy0), 0};
            v[1] = (HVtx){(uint16_t)(s1 - ax), (uint16_t)(iy1 - iy0), 0xFFFFFFFFu, map_x(f, (float)s1), map_y(f, (float)iy1), 0};
            sceGuDrawArray(GU_SPRITES, HFMT, 2, 0, v);
        }
        sceGuTexFilter(GU_NEAREST, GU_NEAREST); S.filter = 0;
        sceGuTexWrap(GU_REPEAT, GU_REPEAT);
        check_list();
    }
}

void ge_upload_done(int x, int y, int w, int h)
{
    /* 24-bit display: the conversion (present_scaled) is redone only when an upload reaches the displayed area (the
     * area is 3/2 as wide in VRAM halfwords as in pixels) */
    if (x < g_conv_rect[0] + g_conv_rect[2] * 3 / 2 && g_conv_rect[0] < x + w && y < g_conv_rect[1] + g_conv_rect[3] &&
        g_conv_rect[1] < y + h)
        g_conv_dirty = 1;
    ge_push(x, y, w, h);
    if (x + w <= 1024 && y + h <= 512) mirror(x, y, w, h);
}

int ge_copy(int sx, int sy, int dx, int dy, int w, int h)
{
    if (!g_use_ge || sx + w > 1024 || dx + w > 1024 || sy + h > 512 || dy + h > 512) return 0;
    if (sx < dx + w && dx < sx + w && sy < dy + h && dy < sy + h) return 0;   /* overlapping: CPU */
    ge_begin();
    sceGuCopyImage(GU_PSM_5551, sx, sy, w, h, 1024, (void *)EDRAM, dx, dy, 1024, (void *)EDRAM);
    sceGuTexSync();
    touch(dx, dy, dx + w - 1, dy + h - 1, 1);
    /* One hi-res frame into the other (NFS3's pause: the shown race picture becomes the background of both
     * buffers): copy the PSP picture. Mirroring the PS1 VRAM copy showed its stale 1x picture (the 1x pass is off
     * while nothing reads the frames) - the two buffers alternated between it and the real picture: flicker. */
    int ks = frame_of(sx, sy), kd = frame_of(dx, dy);
    if (ks >= 0 && kd >= 0 && ks != kd && frame_of(sx + w - 1, sy + h - 1) == ks && frame_of(dx + w - 1, dy + h - 1) == kd &&
        g_frames[ks].w == g_frames[kd].w && g_frames[ks].h == g_frames[kd].h) {
        Frame *fs = &g_frames[ks], *fd = &g_frames[kd];
        prepare_frame(kd);
        bind(fd->buf);
        int whole = w == fs->w && h == fs->h;
        int x0 = whole ? 0 : clampi((int)(map_x(fs, (float)sx) + 0.5f), 0, 479);
        int y0 = whole ? 0 : clampi((int)(map_y(fs, (float)sy) + 0.5f), 0, 271);
        int x1 = whole ? 480 : clampi((int)(map_x(fs, (float)(sx + w)) + 0.5f), 0, 480);
        int y1 = whole ? 272 : clampi((int)(map_y(fs, (float)(sy + h)) + 0.5f), 0, 272);
        int ox = whole ? 0 : clampi((int)(map_x(fd, (float)dx) + 0.5f), 0, 479);
        int oy = whole ? 0 : clampi((int)(map_y(fd, (float)dy) + 0.5f), 0, 271);
        if (x1 > x0 && y1 > y0 && fs->buf != fd->buf) {
            sceGuCopyImage(GU_PSM_5551, x0, y0, x1 - x0, y1 - y0, 512, (void *)(EDRAM + FB_OFF(fs->buf)), ox, oy, 512,
                           (void *)(EDRAM + FB_OFF(fd->buf)));
            sceGuTexSync();
            /* both frames now hold this picture: their next pictures must not count the projections of the last race
             * picture and move to the third buffer (an older picture: the pause alternated between two pictures) */
            fs->proj_mark = fd->proj_mark = GTE_NPROJ();
            logf_("ge: hi-res frame copy %d (buf %d) -> %d (buf %d), %d,%d %dx%d, shown %d\n", ks, fs->buf, kd, fd->buf, x0, y0, x1 - x0, y1 - y0, g_disp_buf);
            check_list();
            return 1;
        }
    }
    mirror(dx, dy, w, h);
    check_list();
    return 1;
}

/* ---- presentation ------------------------------------------------------------------------------------------- */

/* Find or register the frame for a display start; -1 if hi-res is off. */
/* settings menu switched 4:3 / 16:9: the frames are set up again with the new mapping at the next present */
void ge_picture_changed(void)
{
    memset(g_frames, 0, sizeof g_frames);
    g_frame_gen++;
}

static int frame_for_display(int dx, int dy, int w, int h)
{
    if (!g_hires) return -1;
    for (int k = 0; k < 2; k++) {
        Frame *f = &g_frames[k];
        if (f->used && f->x == dx && f->y == dy && f->w == w && f->h == h) return k;
    }
    for (int k = 0; k < 2; k++)                  /* display mode changed: forget the old frames */
        if (g_frames[k].used && (g_frames[k].w != w || g_frames[k].h != h)) {
            memset(g_frames, 0, sizeof g_frames);
            /* a read of the old screen's frames (e.g. a texture page next to the title's 512-wide frame, read while
             * the race loads) must not keep the double drawing on for the new screen: detect again */
            if (g_frames_read) logf_("ge: display mode changed - 1x frame rendering off again\n");
            g_frames_read = 0;
        }
    int k = !g_frames[0].used ? 0 : !g_frames[1].used ? 1 : (g_frames[0].buf == g_shown ? 1 : 0);
    Frame *f = &g_frames[k];
    int other = g_frames[k ^ 1].used ? g_frames[k ^ 1].buf : -1, nb = 0;
    while (nb == other || nb == g_shown) nb++;   /* a buffer neither the other frame's nor on screen */
    *f = (Frame){dx, dy, w, h, 1, 0, 1, 0, 0, nb, GTE_NPROJ(), 0, 0, 0, 0, 0, 0};
    /* 4:3: 362 columns from 59 to 421 - whole-pixel edges (363 put both at x.5, the GE rounded them differently from
     * picture to picture: the edges at the black bands flickered) */
    f->kx2 = (ge_wide_now() ? 480.0f : 362.0f) / w; f->ox2 = 240.0f - (dx + w * 0.5f) * f->kx2;
    f->kx3 = 480.0f / w; f->ox3 = -dx * f->kx3;
    f->ky = 272.0f / h; f->oy = -dy * f->ky;
    g_frame_gen++;
    return k;
}

/* Fallback: scale the 1x display area from PS1 VRAM into buffer 2 (frames never drawn in hi-res, 24-bit, ...). */
/* Time of the real vblank a 1x present just waited for: the emulated vblank (core.c) re-phases itself to come shortly
 * before the next real one. Both run at ~59.94 Hz, so without this an unlucky phase stays locked for minutes and every
 * emulated vblank blocks the game for almost a whole frame (loading screens took 15-20 s on the PSP). */
extern uint64_t g_vblank_sync_us;   /* core.c */

/* Default (sharp=0, 2026-11-28 NFS3): 4:3 screens scaled to the full height (363x272). settings.txt sharp=1: 240 lines on screen
 * (16-pixel bands above and below), 4:3 wide (320 pixels: 1:1 in the 320 modes, the 368 mode narrowed horizontally).
 * 240-line screens are shown 1:1 vertically - the 240 -> 272 scaling (x1.133) smeared every text line over an uneven
 * number of screen lines. 480-line screens (interlaced screens) are halved exactly: bilinear sampling of a
 * half-height sprite lands between two source lines and averages each pair 50/50 (was 480 -> 272, x0.567). */
int g_sharp = 0;

/* returns 1 when the list was kicked asynchronously (the swap follows in apply_swap) */
static int present_scaled(int tgt, int dx, int dy, int w, int h, int blank)
{
    int ow = ge_wide_now() ? 480 : 363, oh = 272, ox, oy = 0;   /* 16:9: anamorphic picture */
    if (g_sharp && !ge_wide_now() && h <= 512) { ow = 320; oh = h > 256 ? h / 2 : h; oy = (272 - oh) / 2; }
    ox = (480 - ow) / 2;
    int linear = ow != w || oh != h;
    int on_screen = g_shown == tgt && !me_on_me();
    if (on_screen) {                /* redrawing the shown buffer: the game's queued drawing first, then the clear and
                                     * blit right at the start of the vblank (no double buffer left for 1x screens) */
        g_sync_why = 13;
        ge_sync();
        if (!sceDisplayIsVblank()) {
            uint64_t t = now_us();
            sceDisplayWaitVblankStart();
            g_wait_us[1] += now_us() - t; g_wait_n[1]++;
        }
        g_vblank_sync_us = now_us();
    }
    ge_begin();
    bind(tgt);
    set_scissor(0, 0, 479, 271);
    sceGuDisable(GU_DITHER);
    S.dither = 0;
    set_blend(-1);
    set_atest(0);
    set_tex(0);
    flat_sprite(0, 0, 480, 272, 0xFF000000u);
    const uint8_t *tex_base = (const uint8_t *)EDRAM;
    int tex_y = dy, conv = 0;
    if (!blank && g_disp24 && g_conv24 && !g_conv_dirty && g_conv_rect[0] == dx && g_conv_rect[1] == dy &&
        g_conv_rect[2] == w && g_conv_rect[3] == h) {
        /* nothing uploaded into the displayed area since the last conversion (movies: 15 new pictures per second,
         * uploaded into the hidden buffer and presented every vblank - converting each time cost the Media Engine
         * most of its time, profile 2026-11-21) */
        tex_base = (const uint8_t *)g_conv24;
        tex_y = 0;
        conv = 1;
    } else if (!blank && g_disp24 && g_conv24) {
        g_conv_dirty = 0;
        g_conv_rect[0] = dx; g_conv_rect[1] = dy; g_conv_rect[2] = w; g_conv_rect[3] = h;
        /* 24-bit display mode (GP1(08) bit 4, the movies: MDEC output uploaded as RGB888, 3 bytes per
         * pixel): converted into a 15-bit texture in RAM, read from the VRAM of the side that presents (eDRAM on
         * the main CPU, the shadow on the Media Engine). Uncached writes: the GE reads RAM, the ME has no cache ops. */
        uint16_t *d = (uint16_t *)((uintptr_t)g_conv24 | 0x40000000u);
        int hh = h > 512 ? 512 : h, ww = w > 512 ? 512 : w;
#define RGB15(r, g, b) (uint16_t)((((r) & 0xFF) >> 3) | ((((g) & 0xFF) >> 3) << 5) | ((((b) & 0xFF) >> 3) << 10) | 0x8000)
        for (int y = 0; y < hh; y++) {
            /* 4 pixels = 12 bytes = 3 words per (uncached) read; the display x is even, so rows start word-aligned */
            const uint32_t *s = (const uint32_t *)(g_vram + ((dy + y) & 511) * 1024 + (dx & 1023));
            uint16_t *o = d + y * 512;
            for (int x = 0; x + 3 < ww; x += 4, s += 3, o += 4) {
                uint32_t a = s[0], b = s[1], c = s[2];   /* R0 G0 B0 R1 | G1 B1 R2 G2 | B2 R3 G3 B3 */
                o[0] = RGB15(a, a >> 8, a >> 16);
                o[1] = RGB15(a >> 24, b, b >> 8);
                o[2] = RGB15(b >> 16, b >> 24, c);
                o[3] = RGB15(c >> 8, c >> 16, c >> 24);
            }
        }
#undef RGB15
        tex_base = (const uint8_t *)g_conv24;
        tex_y = 0;
        conv = 1;
    }
    if (!blank) {
        int ax = conv ? 0 : dx & ~7, uo = conv ? 0 : dx - ax;
        set_tex(1);
        sceGuTexMode(GU_PSM_5551, 0, 0, 0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB);
        if (linear) sceGuTexFilter(GU_LINEAR, GU_LINEAR); else sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        sceGuTexWrap(GU_CLAMP, GU_CLAMP);
        sceGuTexFlush();
        S.tfx = -1; S.tex_ptr = 0; S.tex_psm = -1;
        /* GE textures are at most 512 wide: 640-pixel modes are drawn in strips */
        for (int s0 = 0; s0 < w; s0 += 256) {
            int s1 = s0 + 256 < w ? s0 + 256 : w;
            if (conv)
                sceGuTexImage(0, 512, h > 256 ? 512 : 256, 512, (void *)(tex_base + (unsigned)s0 * 2));
            else
                sceGuTexImage(0, 512, h > 256 ? 512 : 256, 1024,
                              (void *)(tex_base + (unsigned)tex_y * 2048 + (unsigned)((ax + s0) & 1023) * 2));
            GeVtx *gv = sceGuGetMemory(2 * (int)sizeof(GeVtx));
            gv[0] = (GeVtx){(uint16_t)uo, 0, 0xFFFFFFFFu, (int16_t)(ox + s0 * ow / w), (int16_t)oy, 0, 0};
            gv[1] = (GeVtx){(uint16_t)(uo + s1 - s0), (uint16_t)h, 0xFFFFFFFFu, (int16_t)(ox + s1 * ow / w),
                            (int16_t)(oy + oh), 0, 0};
            sceGuDrawArray(GU_SPRITES, VFMT, 2, 0, gv);
        }
        sceGuTexFilter(GU_NEAREST, GU_NEAREST); S.filter = 0;
        sceGuTexWrap(GU_REPEAT, GU_REPEAT);
    }
    if (g_async && !on_screen) { ge_kick(tgt); return 1; }
    g_sync_why = 14;
    ge_sync();
    return 0;
}

/* ---- FPS counter (top right, settings.txt fps=0 hides it) ---------------------------------------------------
 * Counts the pictures the game actually presents (new frames), drawn by the CPU into the finished display buffer
 * with a 3x5 pixel font at 2x scale. */
int g_show_fps = 1;
static int g_fps_count;
static uint64_t g_fps_t0;
static const uint16_t FONT35[10] = {   /* 3x5 digits, 15 bits, row by row from the top */
    075557, 026227, 071747, 071717, 055711, 074717, 074757, 071111, 075757, 075717};

/* right-aligned number with n digits (leading zeros blank) at the top right, row y0 */
static void draw_num(uint16_t *fb, int v, int n, int y0)
{
    int x0 = 480 - n * 8 - 4;
    for (int y = -1; y < 11; y++)              /* black box behind the digits */
        for (int x = -1; x < n * 8; x++) fb[(y0 + y) * 512 + x0 + x] = 0x8000;
    for (int d = n - 1, p = 1; d >= 0; d--, p *= 10) {
        int digit = v / p % 10;
        if (d < n - 1 && v < p) break;
        uint16_t g = FONT35[digit];
        for (int r = 0; r < 5; r++)
            for (int c = 0; c < 3; c++)
                if (g & (1 << (14 - (r * 3 + c))))
                    for (int yy = 0; yy < 2; yy++)
                        for (int xx = 0; xx < 2; xx++)
                            fb[(y0 + r * 2 + yy) * 512 + x0 + d * 8 + c * 2 + xx] = 0xFFFF;
    }
}

/* fps (top right) and below it the CPU clock in MHz (overclocking with the CFW shows here) */
static void draw_fps_v(int buf, int value)
{
    if (!g_show_fps || value < 0) return;
    uint16_t *fb = (uint16_t *)(0x40000000u | (EDRAM + FB_OFF(buf)));
    draw_num(fb, value > 99 ? 99 : value, 2, 4);
    extern int g_cpu_mhz;                      /* measured, core.c */
    int mhz = me_on_me() ? 0 : g_cpu_mhz;
    if (mhz > 0) draw_num(fb, mhz > 999 ? 999 : mhz, 3, 18);
}

/* main CPU service thread (me.c): fps digits with the value the ME computed, display swap */
static void draw_fps(int buf) { draw_fps_v(buf, g_fps_value); }
void ge_draw_fps_digits(int buf, int value) { draw_fps_v(buf, value); }   /* writes no ME data */
int ge_fps_value(void) { return ME_UC(g_fps_value); }   /* statistics (gpuvbl.c), may be a second old */
void ge_display_buffer_set(int show)
{
    sceDisplaySetFrameBuf((void *)(EDRAM + FB_OFF(show)), 512, PSP_DISPLAY_PIXEL_FORMAT_5551, PSP_DISPLAY_SETBUF_NEXTFRAME);
}

static void fps_frame(void)
{
    uint64_t t = now_us();
    if (!g_fps_t0) g_fps_t0 = t;
    g_fps_count++;
    if (t - g_fps_t0 >= 1000000) {
        g_fps_value = (int)((g_fps_count * 1000000ull + (t - g_fps_t0) / 2) / (t - g_fps_t0));
        g_fps_count = 0;
        g_fps_t0 = t;
    }
}

static void set_display(int show)
{
    if (show == g_disp_buf) return;
    sceDisplaySetFrameBuf((void *)(EDRAM + FB_OFF(show)), 512, PSP_DISPLAY_PIXEL_FORMAT_5551, PSP_DISPLAY_SETBUF_NEXTFRAME);
    g_prev_shown = g_disp_buf;
    g_swap_vcount = (int)sceDisplayGetVcount();
    g_disp_buf = show;
    note_replaced(g_prev_shown, (uint32_t)g_swap_vcount);
}

/* the in-flight presentation list is done: fps digits into the new picture, then show it */
static void apply_swap(void)
{
    int show = g_pending_show;
    g_pending_show = -1;
    if (show < 0) return;
    if (me_on_me()) {                      /* the main CPU's service thread drew the digits and swapped */
        if (show != g_disp_buf) {
            g_prev_shown = g_disp_buf; g_swap_vcount = (int)me_swap_vcount(); g_disp_buf = show;
            note_replaced(g_prev_shown, (uint32_t)g_swap_vcount);
        }
        return;
    }
    draw_fps(show);
    set_display(show);
}

void ge_present(int dx, int dy, int w, int h, int blank)
{
    PHASE_BEGIN(PH_PRESENT);
    frames_read_decay();
    int k = blank ? -1 : frame_for_display(dx, dy, w, h);
    {   /* tbdiag: what each present shows */
        static int np;
        if (g_tbdiag && np < 120 && ME_UC(g_vblank_count) >= (uint32_t)g_tbdiag) {
            np++;
            const Frame *f = k >= 0 ? &g_frames[k] : 0;
            logf_("pres: vb %u disp %d,%d k %d drawn %d buf %d prims L %d R %d | other buf %d | shown %d me %d\n",
                  (unsigned)ME_UC(g_vblank_count), dx, dy, k, f ? f->drawn : -1, f ? f->buf : -1, f ? f->dl : 0, f ? f->dr : 0,
                  k >= 0 && g_frames[k ^ 1].used ? g_frames[k ^ 1].buf : -1, g_shown, me_on_me());
        }
        if (k >= 0) { g_frames[k].dl = g_frames[k].dr = 0; }
    }
    int show;
    if (k >= 0 && g_frames[k].drawn && me_on_me()) {
        /* Media Engine: the ME cannot make system calls or reach eDRAM. The picture's list goes to the main CPU's
         * service thread with the buffer to show; it draws the fps digits and swaps once the GE has finished the
         * list (me.c svc_thread). apply_swap records the swap when the list is seen done. (Before, the ME called
         * sceDisplaySetFrameBuf itself right after its own GE wait - the swap was not tied to the vblank the
         * buffer choice relied on: torn and flickering pictures.) */
        show = g_frames[k].buf;
        if (show != g_shown) {
            fps_frame();
            g_frames[k ^ 1].band_clear = 1;
            ge_kick(show);
        }
        g_shown = show;
        PHASE_END();
        return;
    }
    if (k >= 0 && g_frames[k].drawn) {
        g_sync_why = 10;
        ge_sync();
        show = g_frames[k].buf;
        if (show != g_shown) {
            fps_frame(); draw_fps(show);
            /* a new picture is on screen: the next draw into the other frame starts its next picture. Only then -
             * marked at every present, a slow picture still being drawn into the other frame (the same picture
             * presented again at the next vblank) "started" again mid-way: misread as a 2D screen (16:9 pictures
             * in 4:3 with black bands) and moved to the third buffer half-drawn (flicker). */
            g_frames[k ^ 1].band_clear = 1;
        }
    } else {
        /* without hi-res frames, buffers 0 and 1 are free: alternate between them (double buffering, no wait for
         * the vblank); with hi-res frames the 1x fallback uses buffer 2 */
        int r[4] = {dx, dy, dx + w - 1, dy + h - 1};
        if (!g_hires && !blank && !g_disp_dirty && !memcmp(r, g_disp_rect, sizeof r) && g_shown != 2) {
            PHASE_END();                     /* unchanged picture: no blit, no wait for the GE */
            return;
        }
        memcpy(g_disp_rect, r, sizeof r);
        g_disp_dirty = blank;
        int tgt = g_shown == 0 ? 1 : 0;
        if (g_hires) {   /* 1x fallback: a buffer no hi-res frame uses */
            tgt = 0;
            while ((g_frames[0].used && g_frames[0].buf == tgt) || (g_frames[1].used && g_frames[1].buf == tgt)) tgt++;
        }
        if (g_pending_show >= 0) { g_sync_why = 15; ge_sync(); }   /* the previous picture still waits for the GE */
        int async = present_scaled(tgt, dx, dy, w, h, blank);
        {
            static int n;
            if (n < 6 || (n % 600) == 0)
                logf_("present: tgt %d rect %d,%d %dx%d blank %d async %d async_on %d edram arena %d\n", tgt, dx, dy, w, h,
                      blank, async, g_async, g_varena_edram);
            n++;
        }
        show = tgt;
        fps_frame();
        if (async) { g_shown = show; PHASE_END(); return; }   /* fps digits and swap in apply_swap */
        draw_fps(tgt);
    }
    set_display(show);
    g_shown = show;
    PHASE_END();
}

/* Startup check of the scissor semantics of this pspsdk (logged): a 100-pixel sprite is drawn with
 * sceGuScissor(40, 0, 20, 512); width semantics clip it to 20 columns. */
static void selftest(void)
{
    ge_begin();
    set_tex(0); set_blend(-1); set_atest(0);
    sceGuStencilFunc(GU_ALWAYS, 0, 0xFF);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    sceGuScissor(40, 0, 20, 512);
    GeVtx *gv = sceGuGetMemory(2 * (int)sizeof(GeVtx));
    gv[0] = (GeVtx){0, 0, 0xFF0000FFu, 0, 16, 0, 0};
    gv[1] = (GeVtx){0, 0, 0xFF0000FFu, 100, 17, 0, 0};
    sceGuDrawArray(GU_SPRITES, VFMT, 2, 0, gv);
    ge_sync();
    int hits = 0;
    for (int x = 0; x < 128; x++) if (g_vram[16 * 1024 + x] & 0x1F) hits++;
    g_scissor_is_width = hits == 20;
    logf_("ge selftest: sceGuScissor(40,0,20,512) let %d pixels through -> %s semantics\n", hits,
          g_scissor_is_width ? "width" : "end");
    memset(g_vram, 0, 1024 * 2 * 32);
}

/* Debug self-test of the perspective path: the same triangle in through mode and in 3D mode with very different
 * w per vertex must cover the same pixels. */
static int draw_test_3d(int t)
{
    static const float tx[3] = {10, 300, 40}, ty[3] = {10, 60, 200}, tw[3][3] = {{1000, 1000, 1000}, {5, 2000, 300}, {2, 60000, 20}};
    {
        memset(g_vram, 0, 1024 * 2 * 256);
        ge_begin();
        set_tex(0); set_blend(-1); set_atest(0);
        sceGuStencilFunc(GU_ALWAYS, 0, 0xFF);
        sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
        set_scissor(0, 0, 1023, 511);
        if (t == 0) {
            HVtx *v = sceGuGetMemory(3 * (int)sizeof(HVtx));
            for (int i = 0; i < 3; i++) v[i] = (HVtx){0, 0, 0xFF0000FFu, tx[i], ty[i], 0};
            sceGuDrawArray(GU_TRIANGLES, HFMT, 3, 0, v);
        } else {
            PVtx *v = sceGuGetMemory(3 * (int)sizeof(PVtx));
            float ix = 1.0f / TVAR[g_tvar].xs, iy = 1.0f / TVAR[g_tvar].ys;
            for (int i = 0; i < 3; i++) {
                float w = tw[t - 1][i];
                if (TVAR[g_tvar].conv) v[i] = (PVtx){0, 0, 0xFF0000FFu, (tx[i] - VPX) * ix, (ty[i] - VPY) * iy, 0};
                else v[i] = (PVtx){0, 0, 0xFF0000FFu, (tx[i] - VPX) * ix * w, (ty[i] - VPY) * iy * w, w};
            }
            sceGuDrawArray(GU_TRIANGLES, PFMT, 3, 0, v);
        }
        ge_sync();
        int hits = 0, x0 = 9999, x1 = -1, y0 = 9999, y1 = -1;
        for (int y = 0; y < 256; y++)
            for (int x = 0; x < 512; x++)
                if (g_vram[y * 1024 + x] & 0x1F) {
                    hits++;
                    x0 = x < x0 ? x : x0; x1 = x > x1 ? x : x1; y0 = y < y0 ? y : y0; y1 = y > y1 ? y : y1;
                }
        logf_("ge selftest 3d variant %d case %d: %d pixels, bbox %d,%d-%d,%d\n", g_tvar, t, hits, x0, y0, x1, y1);
        return hits;
    }
}

/* Picks the first 3D-mode variant that covers the same pixels as through mode; none: perspective pass off. */
static void selftest_3d(void)
{
    g_tvar = 0;
    int ref = draw_test_3d(0), found = -1;
    for (int v = 0; v < NTVAR; v++) {          /* all variants are logged (hardware diagnosis) */
        g_tvar = v;
        int ok = 1;
        for (int t = 1; t < (TVAR[v].conv ? 2 : 4); t++) {
            int h = draw_test_3d(t);
            if (h < ref - ref / 50 || h > ref + ref / 50) ok = 0;
        }
        if (ok && found < 0 && !TVAR[v].conv) found = v;
    }
    if (found < 0) {
        g_tvar = 0;
        g_pgxp = 0;
        logf_("ge selftest 3d: no working variant - perspective-correct pass disabled\n");
    } else {
        g_tvar = found;
        g_tix = 1.0f / TVAR[found].xs;
        g_tiy = 1.0f / TVAR[found].ys;
        logf_("ge selftest 3d: using variant %d\n", found);
    }
    memset(g_vram, 0, 1024 * 2 * 256);
}

void ge_init(void)
{
    g_conv24 = memalign(64, 512 * 512 * 2);   /* 24-bit display mode: NFS3 movies */
    if (g_varena_edram) g_varena_size = 0x200000u - VARENA_EDRAM_OFF;
    memset((void *)0x00010000u, 0, 0x1000);         /* scratchpad: S, g_rs (raster_state_init), GeHot, memo */
    raster_state_init();
    for (int i = 0; i < 4; i++) g_disp_rect[i] = -1;
    g_disp_dirty = 1;
    *(int *)0x00010B00u = -1;                        /* texture memo: depth -1 = empty */
    /* Lines of the zero-initialized BSS (display list, vertex arena) may still be dirty in the data cache; written
     * back later they would overwrite what was written through the uncached mirror (PPSSPP has no cache). */
    sceKernelDcacheWritebackInvalidateAll();
    sceGuInit();
    selftest_3d();
    selftest();
    for (int i = 0; i < NSLOTS; i++) {
        g_slots[i].buf = memalign(64, 65536);
        if (!g_slots[i].buf) fatal(0, "out of memory (texture cache)");
        memset(g_slots[i].buf, 0, 65536);
        sceKernelDcacheWritebackInvalidateRange(g_slots[i].buf, 65536);
    }
    sceKernelDcacheWritebackInvalidateRange(g_clut_arena, sizeof g_clut_arena);
    extern int g_me_gpu;
    if (g_me_gpu) { g_varena_edram = 0; g_varena_uncached = !g_me_cached; g_varena_size = VARENA; }   /* no eDRAM on the ME */
    g_async = g_async_present && (g_varena_edram || g_me_gpu) && !g_hires;
    if (g_async) {                 /* display buffer 2 is unused at 1x: vertex ring from there to the end of eDRAM */
        if (g_varena_edram) { g_varena_eoff = FB_OFF(2); g_varena_size = 0x200000u - FB_OFF(2); }
        memset((void *)(0x40000000u | (EDRAM + FB_OFF(0))), 0, 0x44000);
        g_shown = 0;
    } else g_shown = 2;
    H.vlimit = g_varena_size;
    H.cur_start = 0;
    set_display(g_shown);
    logf_("ge: async presentation %s, vertex arena %u KB\n", g_async ? "on" : "off", (unsigned)(g_varena_size >> 10));
}

/* Debug: the display buffer shown last (480x272 inside a 512-pixel stride, 5551). */
const uint16_t *ge_display_buffer(void)
{
    return (const uint16_t *)(0x40000000u | (EDRAM + FB_OFF(g_shown)));
}
