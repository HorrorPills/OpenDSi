// OpenDSi: GBA picture on the DS 2D engine (top screen). Clean-room code.
//
// The DS engine A is a superset of the GBA picture unit: same tile and map
// formats, palette layout, OAM format, and the same register offsets for BG
// control, scroll, affine, windows, mosaic and blending. So tile modes 0-2
// need no software rendering: once per frame the frontend copies the changed
// 1 KB VRAM blocks (dirty bits set by the core), the palette, the OAM, and
// translates the registers. Bitmap modes 3-5 use the software renderer into
// a DS bitmap BG.
//
// The 240x160 picture is centered on the 256x192 screen: BG scroll -8/-16,
// sprite positions +8/+16, window edges and affine reference points moved
// the same way. If the game uses no windows, window 0 masks the border.
// Per-line effects (HBlank DMA or HBlank IRQ writes to scroll, affine,
// window and blend registers): the core logs those writes (gba_lnlog), the
// frontend builds a table of DS register values per line, and two DS DMA
// channels in HBlank mode copy one table row per line. Not per line:
// DISPCNT, BGxCNT (frame state), and the bitmap modes (software renderer).
#include <nds.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "gba_video.h"
#include "telemetry.h"

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);   // gba_ppu.c (software)

#define DX 8
#define DY 16

static bool bitmap_shown;               // last frame used the bitmap fallback
// Bitmap modes 3-5 on the DS engine (v60): BG blocks written since the last
// bitmap copy (the 1 KB blocks 0-63 of the frame buffers), a full BG refresh
// owed to the tile modes after a bitmap phase, and the copied picture.
static u32 bm_pend[2];
static bool bg_stale;
static u32 bm_key = ~0u;                // mode | page << 4 of the copied picture
static gba_t *prof_g;                   // phase sampling (3 samples per DS frame)
u32 gbav_phase_hist[16];
#define GBAV_MR_N 1536                 // also in gba_run.c
// PC sampler: interrupted pc from the BIOS IRQ frame {r0-r3, r12, lr}.
u32 gbav_pc_itcm[64], gbav_pc_arena, gbav_pc_main, gbav_pc_other, gbav_pc_mr[GBAV_MR_N], gbav_pc_fine[512];   // mr: 256-byte buckets of 0x02000000-0x0205FFFF
u32 gbav_pc_ar[8192 + 1792], gbav_pc_tier;   // arena (2 MB) and NWRAM tier (up to 448 KB) in 256-byte buckets
u32 gbav_pc_nw[256];             // NWRAM code (nwcode.c, 0x03700000-0x0370FFFF) in 256-byte buckets
u32 gbav_pc_lo, gbav_pc_hi;      // PCWIN lo hi: sample only in GBA frames [lo, hi) (0 0: all)
u32 gbav_pc_phase;               // PCPHASE n: pc samples only in phase n - 1 (GBA_PH_*; 0: all)
extern char __sp_irq[];
extern u32 *jita_arena_lo, *jita_arena_hi;
extern u32 jita_tier_lo, jita_tier_hi;
extern volatile u32 jita_samp[8], jita_samp_w;   // v128: arena pcs for tier moves (xlate.c)   // xlate.c (0 when the tier is off)
u32 gbav_dma_hist[4];            // samples by DMA nesting (in_dma 0, 1, 2, >= 3)
u32 gbav_sp_min, gbav_sp_min_pc, gbav_sp_min_dma;   // deepest stack seen by the sampler (libnds handlers run on the interrupted stack), its pc and in_dma
static inline void pc_sample(void)
{
    u32 pc = *(volatile u32 *)((uintptr_t)__sp_irq - 4) - 4;
    {   u32 d = prof_g->in_dma; gbav_dma_hist[d > 3 ? 3 : d]++;
        u32 sp; asm volatile("mov %0, sp" : "=r"(sp));
        if (sp - 0x02FF0000u < 0x8000u && sp < gbav_sp_min) { gbav_sp_min = sp; gbav_sp_min_pc = pc; gbav_sp_min_dma = d; } }   // DTCM stack only (on_frame runs on the main-RAM aux stack)
    if (pc - 0x01000000u < 0x8000u) { gbav_pc_itcm[(pc - 0x01000000u) >> 9]++; gbav_pc_fine[(pc - 0x01000000u) >> 6]++; }
    else if (jita_arena_lo && pc >= (u32)(uintptr_t)jita_arena_lo && pc < (u32)(uintptr_t)jita_arena_hi) { gbav_pc_arena++; gbav_pc_ar[(pc - (u32)(uintptr_t)jita_arena_lo) >> 8]++; jita_samp[jita_samp_w++ & 7] = pc; }
    else if (pc >= jita_tier_lo && pc < jita_tier_hi) { gbav_pc_tier++; gbav_pc_ar[8192 + ((pc - jita_tier_lo) >> 8)]++; }
    else if (pc - 0x03700000u < 0x10000u) { gbav_pc_other++; gbav_pc_nw[(pc - 0x03700000u) >> 8]++; }
    else if ((pc >> 24) == 2) { gbav_pc_main++; if (pc - 0x02000000u < GBAV_MR_N * 256u) gbav_pc_mr[(pc - 0x02000000u) >> 8]++; }
    else gbav_pc_other++;
}
static void vcount_irq(void);
static void vblank_irq(void);
static volatile bool st_ready, st_busy;   // staged state (see vblank_irq)

// Per-line tables, two buffers (staged / shown). Group A: registers
// 0x10-0x3F (BG scroll, BG2/BG3 affine), group B: 0x40-0x57 (windows,
// mosaic, blend); one DS DMA channel each. A row holds only the word range
// of the registers the game wrote this frame (a wave: 1 word), rows packed:
// row r = DS line r (the HBlank DMA of line r - 1 writes it).
#define LN_ROWS 193
#define LN_LOG 4096                     // logged writes per GBA frame (two words each)
static u32 ln_log[2 * LN_LOG];
static u32 ln_ta[2][LN_ROWS * 12] __attribute__((aligned(32)));
static u32 ln_tb[2][LN_ROWS * 6] __attribute__((aligned(32)));
static u16 ln_tc[2][LN_ROWS + 1] __attribute__((aligned(32)));   // group C: backdrop color (palette 0), DS DMA0
static u8 ln_stage, ln_shown;           // buffer index
static u8 ln_st_lo[2], ln_st_w[2], ln_sh_lo[2], ln_sh_w[2];   // per group: first offset, words (0: off)
static u8 ln_st_c, ln_sh_c;             // group C on (staged, shown)
u32 gbav_ln_frames, gbav_ln_overflow;   // frames drawn with per-line tables; logs that overflowed

void gbav_start(gba_t *g)
{
    vramSetBankA(VRAM_A_MAIN_BG_0x06000000);
    vramSetBankB(VRAM_B_MAIN_SPRITE_0x06400000);
    vramSetBankD(VRAM_D_MAIN_BG_0x06020000);
    g->vram_dirty[0] = g->vram_dirty[1] = g->vram_dirty[2] = ~0u;
    prof_g = g;
    for (int i = 0; i < 16; i++) gbav_phase_hist[i] = 0;
    for (int i = 0; i < 4; i++) gbav_dma_hist[i] = 0;
    gbav_sp_min = ~0u; gbav_sp_min_pc = gbav_sp_min_dma = 0;
    for (int i = 0; i < 64; i++) gbav_pc_itcm[i] = 0;
    gbav_pc_arena = gbav_pc_main = gbav_pc_other = 0;
    for (int i = 0; i < GBAV_MR_N; i++) gbav_pc_mr[i] = 0;
    for (int i = 0; i < 512; i++) gbav_pc_fine[i] = 0;
    for (int i = 0; i < 8192 + 1792; i++) gbav_pc_ar[i] = 0;
    gbav_pc_tier = 0;
    for (int i = 0; i < 256; i++) gbav_pc_nw[i] = 0;
    u16 *oam = (u16 *)0x07000000;
    for (int i = 0; i < 128; i++) oam[i * 4] = 0x0200;      // all sprites hidden
    REG_DISPCNT = DISPLAY_SCREEN_OFF;
    bitmap_shown = false;
    bm_pend[0] = bm_pend[1] = 0; bg_stale = false; bm_key = ~0u;
    REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | ((160 + DY) << 8));
    irqSet(IRQ_VCOUNT, vcount_irq);
    irqEnable(IRQ_VCOUNT);
    st_ready = false;
    ln_st_w[0] = ln_st_w[1] = ln_sh_w[0] = ln_sh_w[1] = 0;
    ln_st_c = ln_sh_c = 0;
    gbav_ln_frames = gbav_ln_overflow = 0;
    gba_lnlog = ln_log;
    gba_lnlog_max = 2 * LN_LOG;
    gba_lnlog_n = 0;
    irqSet(IRQ_VBLANK, vblank_irq);
    irqEnable(IRQ_VBLANK);
}

GBA_NWS(copy_vram) static void copy_vram(gba_t *g, bool bitmap)
{
    if (!bitmap && bg_stale) { g->vram_dirty[0] = g->vram_dirty[1] = ~0u; bg_stale = false; }
    for (int w = 0; w < 3; w++) {
        u32 m = g->vram_dirty[w];
        g->vram_dirty[w] = 0;
        if (bitmap && w < 2) { bm_pend[w] |= m; bg_stale = true; continue; }   // BG blocks: the bitmap path
        while (m) {
            int b = __builtin_ctz(m);
            m &= m - 1;
            u32 blk = (u32)w * 32 + (u32)b;                   // 1 KB block 0..95
            const u32 *s = (const u32 *)(g->vram + blk * 1024);
            u32 *d = blk < 64 ? (u32 *)(0x06000000 + blk * 1024)          // BG
                              : (u32 *)(0x06400000 + (blk - 64) * 1024);  // OBJ
            for (int i = 0; i < 256; i += 4) {
                d[i] = s[i]; d[i + 1] = s[i + 1]; d[i + 2] = s[i + 2]; d[i + 3] = s[i + 3];
            }
        }
    }
}

static inline u16 io16(const gba_t *g, u32 o) { return *(const u16 *)&g->io[o]; }
static inline s32 io28(const gba_t *g, u32 o) { return (s32)(*(const u32 *)&g->io[o] << 4) >> 4; }

// GBA window edges: X2 > 240 or X1 > X2 means X2 = 240 (Y: 160). Then moved
// into the centered area; an empty window stays empty (0, 0).
static u16 win_edge(u16 v, u32 lim, u32 d)
{
    u32 a = v >> 8, b = v & 0xFF;
    if (b > lim || a > b) b = lim;
    if (a >= b) return 0;
    return (u16)((a + d) << 8 | (b + d));
}
static u16 win_h(u16 v) { return win_edge(v, 240, DX); }
static u16 win_v(u16 v) { return win_edge(v, 160, DY); }

// Black bars above and below the picture (lines 0-15 and 176-191): master
// brightness to black from line 176, normal again at line 16 (VCount IRQ).
static u32 vcount_n, vcount_bad;
static void vcount_irq(void)
{
    vcount_n++;
    if (prof_g && (!gbav_pc_hi || prof_g->frames - gbav_pc_lo < gbav_pc_hi - gbav_pc_lo)) { gbav_phase_hist[prof_g->phase & 15]++; if (!gbav_pc_phase || (prof_g->phase & 15) == gbav_pc_phase - 1) pc_sample(); }
    u16 line = REG_VCOUNT;
    if (line != 16 && line != 176) vcount_bad++;
    if (line < 96) {
        REG_MASTER_BRIGHT = 0;
        REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | ((160 + DY) << 8));
    } else {
        REG_MASTER_BRIGHT = (u16)((2 << 14) | 16);            // brightness down, full: black
        REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | (DY << 8));
    }
}

void gbav_stop(void)
{
    irqSet(IRQ_VBLANK, NULL);                                 // VBlank stays enabled (waits use it)
    REG_DMA_CR(0) = 0;                                            // per-line DMA off
    REG_DMA_CR(1) = 0;
    REG_DMA_CR(2) = 0;
    gba_lnlog = NULL;
    TRAPLOG("GBA_PERLINE", "frames=%lu overflow=%lu", (unsigned long)gbav_ln_frames, (unsigned long)gbav_ln_overflow);
    irqDisable(IRQ_VCOUNT);
#ifdef ODSI_DEV
    TRAPLOG("GBA_BORDER", "vcount_irqs=%lu off_line=%lu", (unsigned long)vcount_n, (unsigned long)vcount_bad);
#endif
    vcount_n = vcount_bad = 0;
    irqClear(IRQ_VCOUNT);
    REG_MASTER_BRIGHT = 0;
}

// Staged picture state, applied in the DS VBlank IRQ: the screen never shows
// half of one GBA frame and half of the next (sprites, palette, scroll).
// VRAM tile blocks are copied at once (rarely visible as tearing).
static struct {
    u32 pal[256], oam[256];
    u16 io[40];                         // DS registers 0x08..0x57: index (off - 8) / 2
    u32 dispcnt;
    bool full;                          // palette + OAM too (tile modes)
} st;
#define SR(off, v) (st.io[((off) - 8) / 2] = (u16)(v))

volatile u32 gbav_vblanks;              // DS VBlanks during the game (frame pacing)

static void vblank_apply(void);
static void ln_rearm(void);
static void vblank_irq(void)
{
    gbav_vblanks++;
    if (prof_g && (!gbav_pc_hi || prof_g->frames - gbav_pc_lo < gbav_pc_hi - gbav_pc_lo)) { gbav_phase_hist[prof_g->phase & 15]++; if (!gbav_pc_phase || (prof_g->phase & 15) == gbav_pc_phase - 1) pc_sample(); }
    if (!st_ready || st_busy) { if (ln_sh_w[0] | ln_sh_w[1] | ln_sh_c) ln_rearm(); return; }
    vblank_apply();
    ln_rearm();
}

static void vblank_apply(void)
{
    if (st.full) {
        vu32 *pd = (vu32 *)0x05000000, *od = (vu32 *)0x07000000;
        for (int i = 0; i < 256; i++) { pd[i] = st.pal[i]; od[i] = st.oam[i]; }
    }
    vu16 *io = (vu16 *)0x04000008;
    for (int i = 0; i < 40; i++) io[i] = st.io[i];
    REG_DISPCNT = st.dispcnt;
    st_ready = false;
    ln_shown = ln_stage;                                      // the staged per-line tables go with it
    for (int k = 0; k < 2; k++) { ln_sh_lo[k] = ln_st_lo[k]; ln_sh_w[k] = ln_st_w[k]; }
    ln_sh_c = ln_st_c;
    ln_stage ^= 1;
}

// Restart the per-line DMA for the next DS frame (every DS VBlank: the
// source walks through the table and must start again at row 1).
static void ln_rearm(void)
{
    REG_DMA_CR(0) = 0;
    REG_DMA_CR(1) = 0;
    REG_DMA_CR(2) = 0;
    if (ln_sh_c) {                                            // backdrop color per line
        const u16 *tc = ln_tc[ln_shown];
        *(vu16 *)0x05000000 = tc[0];
        REG_DMA_SRC(0) = (u32)(tc + 1);
        REG_DMA_DEST(0) = 0x05000000;
        REG_DMA_CR(0) = DMA_ENABLE | DMA_START_HBL | DMA_REPEAT | DMA_16_BIT | DMA_SRC_INC | DMA_DST_RESET | 1;
    }
    for (int k = 0; k < 2; k++) {
        u32 w = ln_sh_w[k];
        if (!w) continue;
        const u32 *tab = k ? ln_tb[ln_shown] : ln_ta[ln_shown];
        vu32 *d = (vu32 *)(0x04000000 + ln_sh_lo[k]);
        for (u32 i = 0; i < w; i++) d[i] = tab[i];            // row 0 now
        REG_DMA_SRC(1 + k) = (u32)(tab + w);
        REG_DMA_DEST(1 + k) = 0x04000000 + ln_sh_lo[k];
        REG_DMA_CR(1 + k) = DMA_ENABLE | DMA_START_HBL | DMA_REPEAT | DMA_32_BIT | DMA_SRC_INC | DMA_DST_RESET | w;
    }
}

// Bitmap modes 3-5: software renderer into a 16-bit bitmap BG (bank D).
static void stage_bitmap(gba_t *g)
{
    u16 *fb = (u16 *)0x06020000;
    if (!bitmap_shown) {
        for (int i = 0; i < 256 * 192; i++) fb[i] = 0x8000;
        bitmap_shown = true;
    }
    gba_render(g, fb + DY * 256 + DX, 256, 0x8000);
    st.full = false;
    SR(0x0E, BG_BMP16_256x256 | BG_BMP_BASE(8));             // BG3CNT
    SR(0x30, 256); SR(0x36, 256);                             // BG3PA, BG3PD (others 0)
    st.dispcnt = MODE_5_2D | DISPLAY_BG3_ACTIVE;
}

GBA_NWS(stage_tiles) static void stage_tiles(gba_t *g, u16 dc, u32 mode)   // NWRAM: two callers now (not inlined into gbav_present)
{
    bitmap_shown = false;
    st.full = true;
    const u32 *ps = (const u32 *)g->pal;
    for (int i = 0; i < 256; i++) st.pal[i] = ps[i];
    const u16 *so = (const u16 *)g->oam;
    u16 *d = (u16 *)st.oam;
    for (int i = 0; i < 128; i++, so += 4, d += 4) {
        u16 a0 = so[0], a1 = so[1];
        if ((a0 & 0x0C00) == 0x0C00) a0 = 0x0200;             // GBA "prohibited" mode: hide (DS: bitmap OBJ)
        a0 = (u16)((a0 & 0xFF00) | ((a0 + DY) & 0xFF));
        a1 = (u16)((a1 & 0xFE00) | ((a1 + DX) & 0x1FF));
        d[0] = a0; d[1] = a1; d[2] = so[2]; d[3] = so[3];    // d[3]: affine parameter
    }
    for (int i = 0; i < 4; i++) {
        SR(0x08 + 2 * i, io16(g, 0x08 + 2 * i) & 0xFFCF);    // GBA bits 4-5 unused (DS: char base high)
        if (mode == 0 || (mode == 1 && i < 2)) {
            SR(0x10 + 4 * i, (io16(g, 0x10 + 4 * i) - DX) & 0x1FF);
            SR(0x12 + 4 * i, (io16(g, 0x12 + 4 * i) - DY) & 0x1FF);
        }
    }
    for (int bg = 2; bg <= 3; bg++) {                         // affine BGs
        u32 o = bg == 2 ? 0x20 : 0x30;
        s16 pa = (s16)io16(g, o), pb = (s16)io16(g, o + 2), pc = (s16)io16(g, o + 4), pd = (s16)io16(g, o + 6);
        SR(o, pa); SR(o + 2, pb); SR(o + 4, pc); SR(o + 6, pd);
        s32 x = io28(g, o + 8) - DX * pa - DY * pb, y = io28(g, o + 12) - DX * pc - DY * pd;
        SR(o + 8, x); SR(o + 10, (u32)x >> 16); SR(o + 12, y); SR(o + 14, (u32)y >> 16);
    }
    u32 ds = (1u << 16)                                       // display mode: BG/OBJ
           | (dc & 0x0080)                                    // forced blank
           | (dc & 0xFF00)                                    // BG/OBJ/window enables
           | ((dc & 0x0040) ? (1u << 4) : 0)                  // OBJ 1D mapping
           | ((dc & 0x0020) ? (1u << 23) : 0);                // OBJ during HBlank
    if (mode == 1) { ds |= 2; ds &= ~(1u << 11); }            // GBA BG2 affine, no BG3
    else if (mode == 2) { ds |= 2; ds &= ~(3u << 8); }        // GBA BG2+3 affine, no BG0/1
    if (dc & 0xE000) {                                        // the game's windows, moved
        SR(0x40, win_h(io16(g, 0x40))); SR(0x42, win_h(io16(g, 0x42)));
        SR(0x44, win_v(io16(g, 0x44))); SR(0x46, win_v(io16(g, 0x46)));
        SR(0x48, io16(g, 0x48)); SR(0x4A, io16(g, 0x4A));
    } else {                                                  // border mask: window 0 = GBA area
        SR(0x40, DX << 8 | (240 + DX));
        SR(0x44, DY << 8 | (160 + DY));
        SR(0x48, 0x003F);
        ds |= 1u << 13;
    }
    SR(0x4C, io16(g, 0x4C));
    SR(0x50, io16(g, 0x50));
    SR(0x52, io16(g, 0x52));
    SR(0x54, io16(g, 0x54));
    st.dispcnt = ds;
}

// Per-line tables from this frame's log (see above). A write logged on line
// y takes effect from line y + 1 (HBlank DMA and HBlank IRQ writes are made
// in the HBlank before the line they are for). The affine reference points
// follow the GBA rule: reloaded on a write, else + PB / PD after each line.
static s32 sx28(u32 lo, u32 hi) { return (s32)((lo | hi << 16) << 4) >> 4; }
// A/B (autorun V144OFF): the line tables as before v144 (every register of every line).
u32 gbav_lnold = 1;                     // v144j: v143 line tables (DSi A/B: new build -0.43 %); LNNEW = 0
GBA_NWTAIL static void ln_build_old(gba_t *g, u16 dc, u32 mode)
{
    u32 n = gba_lnlog_n;
    gba_lnlog_n = 0;
    ln_st_w[0] = ln_st_w[1] = 0;
    ln_st_c = 0;
    if (!n) return;
    if (n >= gba_lnlog_max) { gbav_ln_overflow++; return; }  // too many writes: frame state only
    const u32 *e = gba_lnlog;
    u16 cur[0x2D];                                            // GBA registers 0x00-0x57, [0x2C]: backdrop (log offset 0x58)
    for (u32 i = 8; i < 0x2C; i++) cur[i] = io16(g, i * 2);
    cur[0x2C] = *(const u16 *)g->pal;
    u32 lo[2] = { 0x40, 0x58 }, hi[2] = { 0x10, 0x40 };     // written range per group
    bool bd = false;                                          // group C: backdrop written
    for (int i = (int)n - 2; i >= 0; i -= 2) {                // start values: old value of the first write
        u32 off = (e[i] >> 16) & 0xFF;
        cur[off >> 1] = (u16)e[i + 1];
        if (off == 0x58) { bd = true; continue; }
        u32 k = off >= 0x40;
        if (off < lo[k]) lo[k] = off;
        if (off + 2 > hi[k]) hi[k] = off + 2;
    }
    u32 w[2], sb = ln_stage, k = 0;
    u16 *row[2];
    for (int q = 0; q < 2; q++) {
        lo[q] &= ~3u;
        w[q] = hi[q] > lo[q] ? (hi[q] - lo[q] + 3) >> 2 : 0;
    }
    bool win = dc & 0xE000;
    s32 rx[2], ry[2];                                         // BG2/BG3 internal reference points
    for (int b = 0; b < 2; b++) {
        u32 o = b ? 0x30 : 0x20;
        rx[b] = sx28(cur[(o + 8) >> 1], cur[(o + 10) >> 1]);
        ry[b] = sx28(cur[(o + 12) >> 1], cur[(o + 14) >> 1]);
    }
    for (u32 y = 0; y < 160; y++) {
        if (y) {
            s16 pb2 = (s16)cur[0x22 >> 1], pd2 = (s16)cur[0x26 >> 1];
            s16 pb3 = (s16)cur[0x32 >> 1], pd3 = (s16)cur[0x36 >> 1];
            u32 ref = 0;
            while (k < n && (e[k] >> 24) < y) {
                u32 off = (e[k] >> 16) & 0xFF;
                cur[off >> 1] = (u16)e[k];
                if (off >= 0x28 && off < 0x30) ref |= 1;
                if (off >= 0x38 && off < 0x40) ref |= 2;
                k += 2;
            }
            if (ref & 1) { rx[0] = sx28(cur[0x28 >> 1], cur[0x2A >> 1]); ry[0] = sx28(cur[0x2C >> 1], cur[0x2E >> 1]); }
            else { rx[0] += pb2; ry[0] += pd2; }
            if (ref & 2) { rx[1] = sx28(cur[0x38 >> 1], cur[0x3A >> 1]); ry[1] = sx28(cur[0x3C >> 1], cur[0x3E >> 1]); }
            else { rx[1] += pb3; ry[1] += pd3; }
        }
        u32 r = y + DY;                                       // DS line of GBA line y
        ln_tc[sb][r] = cur[0x2C];
        row[0] = (u16 *)(ln_ta[sb] + r * w[0]);
        row[1] = (u16 *)(ln_tb[sb] + r * w[1]);
        for (u32 q = 0; q < 2; q++) {
            u16 *d = row[q];
            for (u32 o = lo[q], end = lo[q] + 4 * w[q]; o < end; o += 2) {
                u16 v;
                if (o < 0x20) {                               // text BG scroll
                    u32 i = (o - 0x10) >> 2;
                    bool text = mode == 0 || (mode == 1 && i < 2);
                    v = !text ? 0 : (o & 2) ? (u16)((cur[o >> 1] - DY) & 0x1FF) : (u16)((cur[o >> 1] - DX) & 0x1FF);
                } else if (o < 0x40) {                        // affine: parameters, reference points
                    u32 b = o >= 0x30, kk = o - (b ? 0x30 : 0x20);
                    if (kk < 8) v = cur[o >> 1];
                    else {
                        s16 pa = (s16)cur[(b ? 0x30 : 0x20) >> 1], pc = (s16)cur[(b ? 0x34 : 0x24) >> 1];
                        s32 x = kk < 12 ? rx[b] - DX * pa : ry[b] - DX * pc;   // DS line start = GBA pixel -DX
                        v = (kk & 2) ? (u16)((u32)x >> 16) : (u16)x;
                    }
                } else if (o < 0x48) {                        // window edges (or the border mask)
                    if (win) v = o < 0x44 ? win_h(cur[o >> 1]) : win_v(cur[o >> 1]);
                    else v = o == 0x40 ? DX << 8 | (240 + DX) : o == 0x44 ? DY << 8 | (160 + DY) : 0;
                } else if (o == 0x48) v = win ? cur[o >> 1] : 0x003F;
                else if (o == 0x4A) v = win ? cur[o >> 1] : 0;
                else if (o == 0x4E || o == 0x56) v = 0;
                else v = cur[o >> 1];                         // mosaic, blend
                *d++ = v;
            }
        }
    }
    if (bd) {                                                 // group C: border lines, flush
        u16 *tc = ln_tc[sb];
        for (u32 r = 0; r < LN_ROWS; r++) if (r < DY || r >= DY + 160) tc[r] = tc[r < DY ? DY : DY + 159];
        DC_FlushRange(tc, sizeof(ln_tc[0]));
        ln_st_c = 1;
    }
    for (u32 q = 0; q < 2; q++) {
        if (!w[q]) continue;
        u32 *tab = q ? ln_tb[sb] : ln_ta[sb], sz = w[q] * 4;
        for (u32 r = 0; r < LN_ROWS; r++) {                  // border lines: the nearest picture line
            if (r >= DY && r < DY + 160) continue;
            u32 s = r < DY ? DY : DY + 159;
            memcpy(tab + r * w[q], tab + s * w[q], sz);
        }
        DC_FlushRange(tab, LN_ROWS * sz);
        ln_st_lo[q] = (u8)lo[q];
        ln_st_w[q] = (u8)w[q];
    }
    gbav_ln_frames++;
}

GBA_NWTAIL static void ln_build(gba_t *g, u16 dc, u32 mode)
{
    u32 n = gba_lnlog_n;
    gba_lnlog_n = 0;
    ln_st_w[0] = ln_st_w[1] = 0;
    ln_st_c = 0;
    if (!n) return;
    if (n >= gba_lnlog_max) { gbav_ln_overflow++; return; }  // too many writes: frame state only
    const u32 *e = gba_lnlog;
    u16 cur[0x2D];                                            // GBA registers 0x00-0x57, [0x2C]: backdrop (log offset 0x58)
    for (u32 i = 8; i < 0x2C; i++) cur[i] = io16(g, i * 2);
    cur[0x2C] = *(const u16 *)g->pal;
    u32 lo[2] = { 0x40, 0x58 }, hi[2] = { 0x10, 0x40 };     // written range per group
    bool bd = false;                                          // group C: backdrop written
    for (int i = (int)n - 2; i >= 0; i -= 2) {                // start values: old value of the first write
        u32 off = (e[i] >> 16) & 0xFF;
        cur[off >> 1] = (u16)e[i + 1];
        if (off == 0x58) { bd = true; continue; }
        u32 k = off >= 0x40;
        if (off < lo[k]) lo[k] = off;
        if (off + 2 > hi[k]) hi[k] = off + 2;
    }
    u32 w[2], sb = ln_stage, k = 0;
    for (int q = 0; q < 2; q++) {
        lo[q] &= ~3u;
        w[q] = hi[q] > lo[q] ? (hi[q] - lo[q] + 3) >> 2 : 0;
    }
    bool win = dc & 0xE000;
    s32 rx[2], ry[2];                                         // BG2/BG3 internal reference points
    for (int b = 0; b < 2; b++) {
        u32 o = b ? 0x30 : 0x20;
        rx[b] = sx28(cur[(o + 8) >> 1], cur[(o + 10) >> 1]);
        ry[b] = sx28(cur[(o + 12) >> 1], cur[(o + 14) >> 1]);
    }
    // v144: one row of DS values per group, kept from line to line. A line
    // recomputes only the registers written before it and the affine
    // reference points (they move by PB / PD on every line), then copies the
    // row (was: every register of every line, 160 x up to 36 values;
    // Beckham ln_build 11.8 % of DSi time).
    u16 rv[2][24] __attribute__((aligned(4)));
    u32 dm[2], rm[2] = { 0, 0 };                              // dirty / reference point values (bit = halfword)
    for (u32 q = 0; q < 2; q++) {
        u32 nh = 2 * w[q];
        dm[q] = nh ? (nh >= 32 ? ~0u : (1u << nh) - 1) : 0;
        for (u32 j = 0; j < nh; j++) {
            u32 o = lo[q] + 2 * j;
            if ((o >= 0x28 && o < 0x30) || (o >= 0x38 && o < 0x40)) rm[q] |= 1u << j;
        }
    }
    for (u32 y = 0; y < 160; y++) {
        if (y) {
            s16 pb2 = (s16)cur[0x22 >> 1], pd2 = (s16)cur[0x26 >> 1];
            s16 pb3 = (s16)cur[0x32 >> 1], pd3 = (s16)cur[0x36 >> 1];
            u32 ref = 0;
            while (k < n && (e[k] >> 24) < y) {
                u32 off = (e[k] >> 16) & 0xFF;
                cur[off >> 1] = (u16)e[k];
                if (off >= 0x28 && off < 0x30) ref |= 1;
                if (off >= 0x38 && off < 0x40) ref |= 2;
                u32 q = off >= 0x40, j = (off - lo[q]) >> 1;
                if (off < 0x58 && off >= lo[q] && j < 2 * w[q]) dm[q] |= 1u << j;
                k += 2;
            }
            if (ref & 1) { rx[0] = sx28(cur[0x28 >> 1], cur[0x2A >> 1]); ry[0] = sx28(cur[0x2C >> 1], cur[0x2E >> 1]); }
            else { rx[0] += pb2; ry[0] += pd2; }
            if (ref & 2) { rx[1] = sx28(cur[0x38 >> 1], cur[0x3A >> 1]); ry[1] = sx28(cur[0x3C >> 1], cur[0x3E >> 1]); }
            else { rx[1] += pb3; ry[1] += pd3; }
            dm[0] |= rm[0]; dm[1] |= rm[1];
        }
        u32 r = y + DY;                                       // DS line of GBA line y
        ln_tc[sb][r] = cur[0x2C];
        for (u32 q = 0; q < 2; q++) {
            if (!w[q]) continue;
            for (u32 m = dm[q]; m; m &= m - 1) {
                u32 j = (u32)__builtin_ctz(m), o = lo[q] + 2 * j;
                u16 v;
                if (o < 0x20) {                               // text BG scroll
                    u32 i = (o - 0x10) >> 2;
                    bool text = mode == 0 || (mode == 1 && i < 2);
                    v = !text ? 0 : (o & 2) ? (u16)((cur[o >> 1] - DY) & 0x1FF) : (u16)((cur[o >> 1] - DX) & 0x1FF);
                } else if (o < 0x40) {                        // affine: parameters, reference points
                    u32 b = o >= 0x30, kk = o - (b ? 0x30 : 0x20);
                    if (kk < 8) v = cur[o >> 1];
                    else {
                        s16 pa = (s16)cur[(b ? 0x30 : 0x20) >> 1], pc = (s16)cur[(b ? 0x34 : 0x24) >> 1];
                        s32 x = kk < 12 ? rx[b] - DX * pa : ry[b] - DX * pc;   // DS line start = GBA pixel -DX
                        v = (kk & 2) ? (u16)((u32)x >> 16) : (u16)x;
                    }
                } else if (o < 0x48) {                        // window edges (or the border mask)
                    if (win) v = o < 0x44 ? win_h(cur[o >> 1]) : win_v(cur[o >> 1]);
                    else v = o == 0x40 ? DX << 8 | (240 + DX) : o == 0x44 ? DY << 8 | (160 + DY) : 0;
                } else if (o == 0x48) v = win ? cur[o >> 1] : 0x003F;
                else if (o == 0x4A) v = win ? cur[o >> 1] : 0;
                else if (o == 0x4E || o == 0x56) v = 0;
                else v = cur[o >> 1];                         // mosaic, blend
                rv[q][j] = v;
            }
            dm[q] = 0;
            u32 *d = (q ? ln_tb[sb] : ln_ta[sb]) + r * w[q];
            const u32a *sw = (const u32a *)(const void *)rv[q];
            for (u32 i = 0; i < w[q]; i++) d[i] = sw[i];
        }
    }
    if (bd) {                                                 // group C: border lines, flush
        u16 *tc = ln_tc[sb];
        for (u32 r = 0; r < LN_ROWS; r++) if (r < DY || r >= DY + 160) tc[r] = tc[r < DY ? DY : DY + 159];
        DC_FlushRange(tc, sizeof(ln_tc[0]));
        ln_st_c = 1;
    }
    for (u32 q = 0; q < 2; q++) {
        if (!w[q]) continue;
        u32 *tab = q ? ln_tb[sb] : ln_ta[sb], sz = w[q] * 4;
        for (u32 r = 0; r < LN_ROWS; r++) {                  // border lines: the nearest picture line
            if (r >= DY && r < DY + 160) continue;
            u32 s = r < DY ? DY : DY + 159;
            memcpy(tab + r * w[q], tab + s * w[q], sz);
        }
        DC_FlushRange(tab, LN_ROWS * sz);
        ln_st_lo[q] = (u8)lo[q];
        ln_st_w[q] = (u8)w[q];
    }
    gbav_ln_frames++;
}

// GBA bitmap modes on DS BG2 as an extended-rotation bitmap (bank D,
// 0x06020000, 256-pixel stride): mode 4 = 8-bit paletted (the BG palette),
// modes 3 and 5 = 16-bit direct color (bit 15 set: opaque on the DS). The
// rest is tile mode 2 (affine BG2 registers, sprites, windows, blending).
// Only the shown page is copied, and only after a write into it or a page
// change. gbav_soft = 1: the old software renderer.
u32 gbav_soft;
GBA_NWS(stage_bitmap_hw) static void stage_bitmap_hw(gba_t *g, u16 dc, u32 mode)
{
    stage_tiles(g, dc, 2);
    bitmap_shown = false;
    u32 page = (mode != 3 && (dc & 0x10)) ? 1 : 0;
    u32 w = mode == 5 ? 160 : 240, h = mode == 5 ? 128 : 160, bpp = mode == 4 ? 1 : 2;
    u32 src = page ? 0xA000 : 0, bytes = (mode == 4 ? 240 * 160 : mode == 3 ? 240 * 160 * 2 : 160 * 128 * 2);
    u32 b0 = src >> 10, b1 = (src + bytes - 1) >> 10, hit = 0;
    for (u32 b = b0; b <= b1 && b < 64; b++) hit |= (bm_pend[b >> 5] >> (b & 31)) & 1;
    u32 key = mode | page << 4;
    if (hit || key != bm_key) {
        for (u32 b = b0; b <= b1 && b < 64; b++) bm_pend[b >> 5] &= ~(1u << (b & 31));
        bm_key = key;
        const u8 *s = g->vram + src;
        vu32 *d = (vu32 *)0x06020000;
        for (u32 y = 0; y < h; y++, s += w * bpp, d += 256 * bpp / 4) {
            const u32 *sw = (const u32 *)s;
            u32 n = w * bpp / 4;
            if (bpp == 1) for (u32 i = 0; i < n; i++) d[i] = sw[i];
            else for (u32 i = 0; i < n; i++) d[i] = sw[i] | 0x80008000u;
        }
    }
    SR(0x0C, (mode == 4 ? BG_BMP8_256x256 : BG_BMP16_256x256) | BG_BMP_BASE(8) | (io16(g, 0x0C) & 0x43));   // BG2CNT: priority, mosaic
    if (!(io16(g, 0x20) | io16(g, 0x22) | io16(g, 0x24) | io16(g, 0x26))) {
        // A game that never set the BG2 matrix (write-only registers; zero
        // in the core, 0100h after the BIOS on hardware): 1:1, as the
        // software renderer draws bitmap modes (Attack on Voxelburg: a
        // zero matrix gave one flat color).
        SR(0x20, 0x100); SR(0x22, 0); SR(0x24, 0); SR(0x26, 0x100);
        s32 x = io28(g, 0x28) - DX * 0x100, y = io28(g, 0x2C) - DY * 0x100;
        SR(0x28, x); SR(0x2A, (u32)x >> 16); SR(0x2C, y); SR(0x2E, (u32)y >> 16);
    }
    st.dispcnt = (st.dispcnt & ~7u & ~(0xBu << 8)) | 5;       // DS mode 5, BG2 only (BG0/1/3 off)
}

GBA_NWS(gbav_present) void gbav_present(gba_t *g)
{
    u16 dc = io16(g, 0);
    u32 mode = dc & 7;
    copy_vram(g, mode >= 3 && !gbav_soft);                   // also in bitmap modes (sprites)
    st_busy = true;                                           // the IRQ skips a half-written stage
    memset(st.io, 0, sizeof(st.io));
    if (mode >= 3 && gbav_soft) { stage_bitmap(g); gba_lnlog_n = 0; ln_st_w[0] = ln_st_w[1] = 0; ln_st_c = 0; }
    else if (mode >= 3 && mode <= 5) { stage_bitmap_hw(g, dc, mode); if (gbav_lnold) ln_build_old(g, dc, mode); else ln_build(g, dc, mode); }
    else if (mode >= 3) { stage_bitmap(g); gba_lnlog_n = 0; ln_st_w[0] = ln_st_w[1] = 0; ln_st_c = 0; }   // modes 6, 7: invalid
    else { stage_tiles(g, dc, mode); if (gbav_lnold) ln_build_old(g, dc, mode); else ln_build(g, dc, mode); }
    st_ready = true;
    st_busy = false;
}

#include <stdio.h>
// Screenshot of the top screen as the LCD shows it: display capture of
// engine A into VRAM bank D (LCDC), then a 24-bit BMP on SD.
// Capture into bank C (the bottom-screen console, saved and restored):
// bank D holds the bitmap modes' picture (v60), so a capture there showed
// those frames without their bitmap.
static u16 *shot_save;                  // bank C copy while a shot uses it (taken before a GBA run fills the heap)
GBA_COLD bool gbav_shot_prep(void)
{
    if (!shot_save) shot_save = malloc(0x18000);
    return shot_save != NULL;
}

u32 gbav_shotmode;                      // v148m test (autorun SHOTMODE n): 0 full, 1 buffer only, 2 capture only, 3 file only
GBA_COLD bool gbav_shot(const char *path)
{
    if (!gbav_shot_prep()) return false;
    if (gbav_shotmode == 1) return true;
    u16 *save = shot_save;
    if (gbav_shotmode == 3) {                           // the SD write alone (no capture, no VRAM switch)
        FILE *f = fopen(path, "wb");
        if (!f) return false;
        static u8 row[256 * 3];
        for (int y = 0; y < 193; y++) fwrite(row, 1, y ? sizeof(row) : 54, f);
        fclose(f);
        return true;
    }
    vramSetBankC(VRAM_C_LCD);
    memcpy(save, (const void *)0x06840000, 0x18000);
    REG_DISPCAPCNT = (1u << 31) | (3u << 20) | (2u << 16);   // enable, 256x192, bank C, source A = 2D
    for (int i = 0; i < 3 && (REG_DISPCAPCNT & (1u << 31)); i++) swiWaitForVBlank();
    while (REG_DISPCAPCNT & (1u << 31)) swiWaitForVBlank();
    const u16 *px = (const u16 *)0x06840000;
    FILE *f = gbav_shotmode == 2 ? NULL : fopen(path, "wb");
    bool ok = false;
    if (f) {
        static const u8 hdr[54] = { 'B', 'M', 0x36, 0x40, 0x02, 0, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
                                    0, 1, 0, 0, 192, 0, 0, 0, 1, 0, 24, 0, 0, 0, 0, 0, 0, 0x40, 0x02, 0 };
        fwrite(hdr, 1, sizeof(hdr), f);
        static u8 row[256 * 3];
        for (int y = 191; y >= 0; y--) {
            for (int x = 0; x < 256; x++) {
                u16 c = px[y * 256 + x];
                row[x * 3 + 0] = (u8)(((c >> 10) & 31) << 3);
                row[x * 3 + 1] = (u8)(((c >> 5) & 31) << 3);
                row[x * 3 + 2] = (u8)((c & 31) << 3);
            }
            fwrite(row, 1, sizeof(row), f);
        }
        ok = !ferror(f);
        fclose(f);
    }
    memcpy((void *)0x06840000, save, 0x18000);
    vramSetBankC(VRAM_C_SUB_BG);
    return ok;
}
