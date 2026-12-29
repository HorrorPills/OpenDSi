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
// channels in HBlank mode copy one table row per line. T70: BG0-3CNT are in
// group A (from 0x08), and the DISPCNT layer enables (bits 7-12) have their
// own table on DS DMA channel 3 (16-bit, low half), in tile modes. Mode,
// windows and OBJ mapping stay frame state (the value at VBlank).
#include <nds.h>
#include <string.h>
#include <stddef.h>
#include <stdlib.h>

#include "../../gbacore/gba.h"
#include "gba_video.h"
#include "telemetry.h"
#if defined(ARM9) && !defined(ODSI_DEV)
int odsi_memcmp(const void *a, const void *b, size_t n);   // T109 (nwcode.c)
#define memcmp odsi_memcmp
#endif

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);   // gba_ppu.c (software)

#define DX 8
#define DY 16

static bool bitmap_shown;               // last frame used the bitmap fallback
// Bitmap modes 3-5 on the DS engine (v60): BG blocks written since the last
// bitmap copy (1 KB blocks 0-79, including the bitmap area above 64 KB), a full BG refresh
// owed to the tile modes after a bitmap phase, and the copied picture.
static u32 bm_pend[3];
static bool bg_stale;
static u32 bm_key = ~0u;                // mode | page << 4 of the copied picture
static gba_t *prof_g;                   // phase sampling (3 samples per DS frame)
u32 gbav_phase_hist[16];
#define GBAV_MR_N 1536                 // also in gba_run.c
// PC sampler: interrupted pc from the BIOS IRQ frame {r0-r3, r12, lr}.
u32 gbav_pc_itcm[64], gbav_pc_arena, gbav_pc_main, gbav_pc_other, gbav_pc_mr[GBAV_MR_N], gbav_pc_fine[512];   // mr: 256-byte buckets of 0x02000000-0x0205FFFF
u32 gbav_pc_ar[8192 + 2560], gbav_pc_tier;   // arena (2 MB) and NWRAM tier (up to 640 KB, v150f) in 256-byte buckets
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
    if ((pc >> 24) == 1) pc &= 0x01007FFFu;             // ITCM mirrors (the tier calls 0x01FF8000)
    if (pc >= 0xFFFF0000u) { gbav_pc_nw[255]++; gbav_pc_other++; return; }   // BIOS
    if (pc - 0x01000000u < 0x8000u) { gbav_pc_itcm[(pc - 0x01000000u) >> 9]++; gbav_pc_fine[(pc - 0x01000000u) >> 6]++; }
    else if (jita_arena_lo && pc >= (u32)(uintptr_t)jita_arena_lo && pc < (u32)(uintptr_t)jita_arena_hi) { gbav_pc_arena++; gbav_pc_ar[(pc - (u32)(uintptr_t)jita_arena_lo) >> 8]++; jita_samp[jita_samp_w++ & 7] = pc; }
    else if (pc >= jita_tier_lo && pc < jita_tier_hi) { gbav_pc_tier++; gbav_pc_ar[8192 + ((pc - jita_tier_lo) >> 8)]++; jita_samp[jita_samp_w++ & 7] = pc; }   // T146: tier pcs too (pool_sample)
    else if (pc - 0x03000000u < 0x10000u) { gbav_pc_other++; gbav_pc_nw[(pc - 0x03000000u) >> 8]++; }
    else if ((pc >> 24) == 2) { gbav_pc_main++; if (pc - 0x02000000u < GBAV_MR_N * 256u) gbav_pc_mr[(pc - 0x02000000u) >> 8]++; }
    else gbav_pc_other++;
    __asm__ volatile("b 1f\n .space 26\n1:");       // T375: the code behind keeps its address
}
static void vcount_irq(void);
static void vblank_irq(void);
static volatile bool st_ready, st_busy;   // staged state (see vblank_irq)
// T51 step 3, A/B VFLIP (default on since T135): VRAM double buffer. Page 0 = BG in bank A
// 0x06000000 + OBJ in bank B; page 1 = BG in bank A + 64 KB (DISPCNT char/screen base 1) +
// OBJ in banks F+G. copy_vram writes the page that is not on screen (its OBJ banks are LCD
// mapped); vblank_apply switches the page together with palette, OAM and I/O, so the LCD
// never shows new tiles with the old OAM/scroll. vf_stale: blocks a page still lacks.
u32 gbav_vflip = 1;                     // T135: on (owner report 2026-12-22: torn animations; VFLIP 0 wrote the shown page in 75-87 % of frames)
static u8 vf_on;
#define SIDE_PIX 0x8000u                // T250: black pixels of side_cover, bytes behind the start of bank B
#define BM_VRAM 0x06040000               // T172: the bitmap modes' picture (bank D)
static volatile u8 vf_shown;             // the VBlank IRQ updates it (Astra #924)
static u32 vf_stale[2][3];
#if defined(ODSI_DEV) || defined(ODSI_FLKSTAT)
#define GBAV_FLK 1                      // T51 counters: DEV, or a release build with XDEF=-DODSI_FLKSTAT (release timing)
#endif
#ifdef GBAV_FLK
// T51 flicker counters (DEV / FLKSTAT): presents while the DS scans the visible lines (copy_vram
// then writes VRAM that is on screen before palette/OAM/I/O follow at the VBlank),
// KB copied then, stages overwritten before shown, DS frames per shown GBA frame.
static u32 fl_pres, fl_scan, fl_scan_end, fl_kb_bg, fl_kb_obj, fl_n_bg, fl_n_obj, fl_drop, fl_hist[4], fl_last_vbl;
#endif

// Per-line tables, two buffers (staged / shown). Group A: registers
// 0x10-0x3F (BG scroll, BG2/BG3 affine), group B: 0x40-0x57 (windows,
// mosaic, blend); one DS DMA channel each. A row holds only the word range
// of the registers the game wrote this frame (a wave: 1 word), rows packed:
// row r = DS line r (the HBlank DMA of line r - 1 writes it).
#define LN_ROWS 193
#define LN_LOG 4096                     // T211: one word per write (see LNW, gba_mem.c); room for 2 * LN_LOG of them per GBA frame
static u32 ln_logs[3][2 * LN_LOG];   // T20: three logs in turn: the logs of both staged results stay (no copy)
static u8 ln_logi;                     // the log being written
// group A: 0x08-0x3F (T70: from BG0CNT). + 126 words: T70 grows the BSS by exactly 0x1000, so the
// data after it and the heap keep their cache sets (D-cache way 1 KB, I-cache way 2 KB; gate est).
static u32 ln_ta[2][LN_ROWS * 14 + 126] __attribute__((aligned(32)));
static u32 ln_tb[2][LN_ROWS * 6] __attribute__((aligned(32)));
static u16 ln_tc[2][LN_ROWS + 1] __attribute__((aligned(32)));   // group C: backdrop color (palette 0), DS DMA0
static u8 ln_stage, ln_shown;           // buffer index
static u8 ln_ph[2] __attribute__((section(".late9x.d"))) = { 0, 1 };   // T211: the line tables (groups A-D) of a buffer index: both can use the same ones
static u8 bm_clr;                       // T157: the bitmap mode whose outside pixels are cleared
static u8 obj_z[2];                     // T154 (obj_low): sprite tiles 0-511 of this VRAM page are empty
static u16 ln_tp[2][LN_ROWS * 16 + 16] __attribute__((aligned(32), section(".late9x.d")));   // T153 group P: 2-16 palette entries per line, DS DMA0
static u8 ln_tp_n[2]; static u16 ln_tp_lo[2];
u32 gbav_pw_frames, gbav_pb_frames;    // frames with palette rows (T153), with palette bands (T200)
static u8 ln_st_lo[2], ln_st_w[2], ln_sh_lo[2], ln_sh_w[2];   // per group: first offset, words (0: off)
static u8 ln_st_c, ln_sh_c;             // group C on (staged, shown); T70: bit 1 = group D on
static u16 ln_td[2][LN_ROWS + 1] __attribute__((aligned(32), section(".late9x.d")));   // T70 group D: DISPCNT low half, DS DMA3 (rare: main RAM after the cold area)
u32 gbav_ln_frames, gbav_ln_overflow;   // frames drawn with per-line tables; logs that overflowed
#ifdef ODSI_DEV
extern u32 gbav_lnr_eq1, gbav_lnr_eq2, gbav_lnr_n, gbav_lnr_words, gbav_lnq_bad, gbav_lnb_n, gbav_lnb_bad;   // T20 DEV (ln_build_old)
#endif
// T20: the line tables are a pure function of the frame's log, the registers 0x10-0x57 at the frame
// end, the backdrop, the mode and the window flag. Each staging buffer keeps the inputs it was built
// from; equal inputs: the buffer already holds the result (only ln_build_old writes it; a mode switch
// to ln_build or a restart clears the record). gba_lnq_off: A/B (1 = build every frame).
u32 gba_lnq_off, gbav_lnq_reuse, gbav_lnq_copy;   // reuse: own buffer or copied from the other
static u32 lnq_n[2], lnq_md[2];
static u8 lnq_logi[2];                  // the log (ln_logs index) each staged result was built from
static u16 lnq_reg[2][0x2D];
static u8 lnq_ok[2], lnq_lo[2][2], lnq_w[2][2], lnq_c[2];
extern u16 gba_lnsnap[0x2D];            // T211: the start values of the frame (gba_mem.c): an input too
static u16 lnq_snap[2][0x2E] __attribute__((aligned(4), section(".late9x.d")));
#ifdef __NDS__      // T221: not linked: the object keeps its number of sections (the linker orders its jump stubs by the section numbers)
__attribute__((used, section(".text.lnq_next_log.part.0"))) static void lnq_pad(void) { }
#endif
__attribute__((noinline, section(".nwtail2"), target("arm"), optimize("Os"))) static void lnq_next_log(void)          // the next log: one that no staged result refers to (callers: not gba_lnq_off)
{
    for (u8 i = 0; i < 3; i++)
        if (!(lnq_ok[0] && lnq_logi[0] == i) && !(lnq_ok[1] && lnq_logi[1] == i)) { ln_logi = i; gba_lnlog = ln_logs[i]; return; }
}
#ifdef ODSI_DEV
u32 gba_lnverify, gbav_lnq_bad;          // DEV LNVERIFY: build anyway after a reuse and compare
u32 gba_lnbv, gbav_lnb_n, gbav_lnb_bad;   // DEV: compare the template row loop with the old loop
u32 gba_lnflip;                          // DEV (a9sim: no DS VBlank): toggle the stage after each build, as a shown frame
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_lnflip 0
#endif
static u32 lnv_ta[LN_ROWS * 14], lnv_tb[LN_ROWS * 6]; static u16 lnv_tc[LN_ROWS + 1];   // T72: group A up to 14 words (from 0x08)
static u16 lnv_td[LN_ROWS + 1];       // T72: group D (DISPCNT) of a reused build
#endif

static void edge_irq(void); static void band_reset(void);
void gbav_start(gba_t *g)
{
    { extern void gba_pw_reset(void); gba_pw_reset(); }       // T153
    // T172: BG tiles at or above 64 KB (character base + number): the GBA shows nothing there. Page 0 = bank E (64 KB, nothing mapped
    // behind it), page 1 = bank A at 128 KB (its upper half is 0), bitmaps = bank D at 256 KB. Before: page 1 lay behind page 0 and
    // the bitmap behind page 1 (WrestleMania, MegaMan Zero 3, Pokemon LeafGreen, 24 games: garbage tiles in every second picture).
    vramSetBankD(VRAM_D_MAIN_BG_0x06040000);
    vramSetBankA(VRAM_A_MAIN_BG_0x06020000);
    vramSetBankE(VRAM_E_MAIN_BG);
    vramSetBankB(VRAM_B_MAIN_SPRITE_0x06400000);
    for (vu32 *z = (vu32 *)0x06030000; z < (vu32 *)0x06040000; z++) *z = 0;
    vf_on = gbav_vflip != 0; vf_shown = 0;
    for (int p = 0; p < 2; p++) for (int w = 0; w < 3; w++) vf_stale[p][w] = ~0u;
    if (vf_on) { vramSetBankF(VRAM_F_LCD); vramSetBankG(VRAM_G_LCD); }
    g->vram_dirty[0] = g->vram_dirty[1] = g->vram_dirty[2] = ~0u;
    bm_clr = 0; obj_z[0] = obj_z[1] = 0;                                  // T154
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
    bm_pend[0] = bm_pend[1] = bm_pend[2] = 0; bg_stale = false; bm_key = ~0u;
    band_reset();                                             // T200
    REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x003F) | ((DY - 1) << 8));
    irqSet(IRQ_HBLANK, edge_irq);
    irqEnable(IRQ_HBLANK);
    irqSet(IRQ_VCOUNT, vcount_irq);
    irqEnable(IRQ_VCOUNT);
    st_ready = false;
    ln_st_w[0] = ln_st_w[1] = ln_sh_w[0] = ln_sh_w[1] = 0;
    ln_st_c = ln_sh_c = 0;
    gbav_ln_frames = gbav_ln_overflow = 0;
    lnq_ok[0] = lnq_ok[1] = 0; gbav_lnq_reuse = gbav_lnq_copy = 0;   // T20
    ln_logi = 0; gba_lnlog = ln_logs[0];
    gba_lnlog_max = 2 * LN_LOG;
    gba_lnlog_n = 0;
    irqSet(IRQ_VBLANK, vblank_irq);
    irqEnable(IRQ_VBLANK);
}

// T154: in the bitmap modes the GBA shows no sprite pixels from tiles 0-511 (that VRAM holds the bitmap); the DS would show them (Army Men
// Advance: garbage at the top left). So these 16 KB of the DS sprite VRAM are empty while a bitmap mode is on; back in a tile mode: all copied.
__attribute__((noinline, long_call, section(".late9x"), target("thumb"), optimize("Os"))) static u32 obj_low(u32 m, bool bitmap, int pg)
{
    u8 *z = &obj_z[pg > 0];
    if (!bitmap) { *z = 0; return m | 0xFFFF; }
    if (!*z) {
        u32 *d = (u32 *)(pg < 0 ? 0x06400000u : pg ? 0x06890000u : 0x06420000u);
        for (u32 i = 0; i < 4096; i++) d[i] = 0;
        *z = 1;
    }
    return m & ~0xFFFFu;
}
GBA_NWS(copy_vram) static void copy_vram(gba_t *g, bool bitmap, int pg)   // pg: VFLIP page to write (-1: off)
{
    gba_vmark_fold(g);
    if (!bitmap && bg_stale) {
        g->vram_dirty[0] = g->vram_dirty[1] = ~0u;
        bg_stale = false;
        bm_key = ~0u;   // Tile writes and software rendering can invalidate the saved bitmap.
    }
    for (int w = 0; w < 3; w++) {
        u32 m = g->vram_dirty[w];
        g->vram_dirty[w] = 0;
        if (bitmap) {
            bm_pend[w] |= m;
            if (w < 2) { bg_stale = true; continue; }
            // Blocks 64-79 can contain bitmap pixels. Keep the OBJ copy for tile mode.
        }
        if (pg >= 0) { u32 now = m; m |= vf_stale[pg][w]; vf_stale[pg][w] = 0; vf_stale[pg ^ 1][w] |= now; }
        if (w == 2 && (bitmap | obj_z[pg > 0])) m = obj_low(m, bitmap, pg);   // T154
        while (m) {
            int b = __builtin_ctz(m);
            m &= m - 1;
            u32 blk = (u32)w * 32 + (u32)b;                   // 1 KB block 0..95
            const u32 *s = (const u32 *)(g->vram + blk * 1024);
            u32 obj = pg < 0 ? 0x06400000u : pg ? 0x06890000u : 0x06420000u;   // VFLIP: F+G or B, LCD mapped
            u32 *d = blk < 64 ? (u32 *)(0x06000000 + (pg == 1 ? 0x20000u : 0) + blk * 1024)   // BG
                              : (u32 *)(obj + (blk - 64) * 1024);                          // OBJ
            const u32 *e = s + 256;                           // T140: ldm/stm
            do __asm__ volatile("ldmia %0!, {r0, r1, r4, r5}\n stmia %1!, {r0, r1, r4, r5}\n ldmia %0!, {r0, r1, r4, r5}\n stmia %1!, {r0, r1, r4, r5}"
                                : "+l"(s), "+l"(d) : : "r0", "r1", "r4", "r5", "memory"); while (s != e);
        }
    }
}

static inline u16 io16(const gba_t *g, u32 o) { return *(const u16 *)&g->io[o]; }
static inline s32 io28(const gba_t *g, u32 o) { return (s32)(*(const u32 *)&g->io[o] << 4) >> 4; }

// LNTEST{
// GBA window edges moved into the centered area (T375: win_map, xlate.c, the exact rule).
extern u16 win_map(u32 v, u32 reg) __attribute__((long_call));
// for callers in the same memory: only these registers change
static inline __attribute__((always_inline)) u32 win_map_n(u32 v, u32 reg)
{
    register u32 a __asm__("r0") = v, b __asm__("r1") = reg;
    __asm__("bl win_map" : "+r"(a), "+r"(b) : : "r2", "r3", "lr", "cc");
    return a;
}
static u16 win_h(u16 v) { return win_map(v, 0x40); }
static u16 win_v(u16 v) { return win_map(v, 0x44); }
__attribute__((used, noinline, naked, section(".nwtail2"), target("arm"))) static void win_fill2(void) { __asm__(".space 44"); }
// LNTEST}

// Black bars above and below the picture (lines 0-15 and 176-191): master
// brightness to black from line 176, normal again at line 16. T199: the VCount IRQ of the line before switches the HBlank IRQ on, and
// that one writes the brightness between the two lines. Before, the write came inside line 16 / 176, each frame at another place:
// a flickering line in the backdrop colour at the edge of the picture (owner report 2026-12-24; not visible in captures).
static u32 vcount_n, vcount_bad;
// T200: the same way for the palette bands (gba_mem.c): places of the VCount IRQ are 0 (top edge), 1..n (bands), EDGE_BOT.
typedef struct { u32 pal[3][256]; u32 m[3]; u8 n, line[3]; } band_t;   // m[i]: groups of 8 words that differ from band i - 1; m[0]: all of them
static band_t bd[2] __attribute__((aligned(32), section(".late9x.d")));   // staged / shown (index as the line tables)
#define EDGE_BOT 9
static u8 vc_at, edge_at;               // place of the VCount match; place the HBlank IRQ works for
__attribute__((noinline, long_call, section(".late9x"), target("arm"), optimize("O2"))) static void band_pal(const u32 *s, u32 m)
{
    for (vu32 *d = (vu32 *)0x05000000; m; m >>= 1, s += 8, d += 8) if (m & 1) {
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3]; d[4] = s[4]; d[5] = s[5]; d[6] = s[6]; d[7] = s[7];
    }
}
__attribute__((noinline, long_call, section(".late9x"))) static void edge_irq(void)   // HBlank IRQ, once per place
{
    REG_DISPSTAT &= (u16)~0x10;
    if (!edge_at) REG_MASTER_BRIGHT = 0;
    else if (edge_at == EDGE_BOT) REG_MASTER_BRIGHT = (u16)((2 << 14) | 16);   // brightness down, full: black
    else { const band_t *b = &bd[ln_shown]; band_pal(b->pal[edge_at], b->m[edge_at]); }
}
static u32 vc_line(u32 at) { return at == EDGE_BOT ? 159 + DY : at ? DY - 1u + bd[ln_shown].line[at] : DY - 1u; }
static void band_reset(void) { vc_at = edge_at = 0; bd[0].n = bd[1].n = 0; }
__attribute__((noinline, long_call, section(".late9x"))) static void edge_reset(void)   // VBlank: a lost place must not shift the others
{
    if (vc_at) { REG_MASTER_BRIGHT = (u16)((2 << 14) | 16); vcount_bad++; }
    vc_at = 0; REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x002F) | (DY - 1) << 8);
}
static void vcount_irq(void)
{
    vcount_n++;
    if (prof_g && (!gbav_pc_hi || prof_g->frames - gbav_pc_lo < gbav_pc_hi - gbav_pc_lo)) { gbav_phase_hist[prof_g->phase & 15]++; if (!gbav_pc_phase || (prof_g->phase & 15) == gbav_pc_phase - 1) pc_sample(); }
    u16 line = REG_VCOUNT;
    u32 at = vc_at, nx = at == EDGE_BOT ? 0 : at < bd[ln_shown].n ? at + 1 : EDGE_BOT, me = vc_line(at);
    edge_at = (u8)at; vc_at = (u8)nx;
    REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x002F) | vc_line(nx) << 8 | 0x10);   // HBlank IRQ on
    if (line != me || (REG_DISPSTAT & 2)) { vcount_bad++; edge_irq(); }   // late: at once
}

// Per-line DMA off (channels 0-2; T70: 3, which ui.c also uses for copies). Main RAM (.late9):
// gbav_stop keeps its hot-main slot (0xc0).
__attribute__((noinline, long_call, section(".late9x"), target("thumb"), optimize("Os"))) static void ln_dma_off(void)
{
    for (u32 c = 0; c < 4; c++) REG_DMA_CR(c) = 0;
}

void gbav_stop(void)
{
    irqSet(IRQ_VBLANK, NULL);                                 // VBlank stays enabled (waits use it)
    if (vf_on) { vramSetBankF(VRAM_F_LCD); vramSetBankG(VRAM_G_LCD); vramSetBankB(VRAM_B_MAIN_SPRITE_0x06400000); vf_on = 0; }
    ln_dma_off();                                             // per-line DMA off
    vramSetBankE(VRAM_E_LCD); vramSetBankA(VRAM_A_MAIN_BG_0x06000000); vramSetBankD(VRAM_D_MAIN_BG_0x06020000);   // T172: the menu's layout
    gba_lnlog = NULL;
#ifdef ODSI_DEV
    TRAPLOG("GBA_PERLINE", "frames=%lu overflow=%lu reuse=%lu copy=%lu lnr_n=%lu eq1=%lu eq2=%lu log_words=%lu verify_bad=%lu rows_cmp=%lu rows_bad=%lu", (unsigned long)gbav_ln_frames, (unsigned long)gbav_ln_overflow,
            (unsigned long)gbav_lnq_reuse, (unsigned long)gbav_lnq_copy, (unsigned long)gbav_lnr_n, (unsigned long)gbav_lnr_eq1, (unsigned long)gbav_lnr_eq2, (unsigned long)gbav_lnr_words, (unsigned long)gbav_lnq_bad, (unsigned long)gbav_lnb_n, (unsigned long)gbav_lnb_bad);
#else
    { extern u32 gba_pw, gba_pw_lo; TRAPLOG("GBA_PALLINE", "bands=%lu frames=%lu entries=%lu first=%lu", (unsigned long)gbav_pb_frames, (unsigned long)gbav_pw_frames, (unsigned long)gba_pw, (unsigned long)gba_pw_lo); gbav_pw_frames = gbav_pb_frames = 0; }
    TRAPLOG("GBA_PERLINE", "frames=%lu overflow=%lu reuse=%lu copy=%lu", (unsigned long)gbav_ln_frames, (unsigned long)gbav_ln_overflow, (unsigned long)gbav_lnq_reuse, (unsigned long)gbav_lnq_copy);
#endif
    irqDisable(IRQ_VCOUNT);
    irqDisable(IRQ_HBLANK); irqClear(IRQ_HBLANK);
    TRAPLOG("GBA_BORDER", "edges=%lu late=%lu", (unsigned long)vcount_n, (unsigned long)vcount_bad);
#ifdef GBAV_FLK
    TRAPLOG("GBA_FLICKER", "pres=%lu start_scan=%lu end_scan=%lu bg_copies_scan=%lu obj_copies_scan=%lu kb_bg_scan=%lu kb_obj_scan=%lu drop=%lu shown_1=%lu shown_2=%lu shown_3plus=%lu",
            (unsigned long)fl_pres, (unsigned long)fl_scan, (unsigned long)fl_scan_end, (unsigned long)fl_n_bg, (unsigned long)fl_n_obj,
            (unsigned long)fl_kb_bg, (unsigned long)fl_kb_obj, (unsigned long)fl_drop,
            (unsigned long)fl_hist[1], (unsigned long)fl_hist[2], (unsigned long)fl_hist[3]);
    fl_pres = fl_scan = fl_scan_end = fl_n_bg = fl_n_obj = fl_kb_bg = fl_kb_obj = fl_drop = fl_hist[0] = fl_hist[1] = fl_hist[2] = fl_hist[3] = 0;
    fl_last_vbl = gbav_vblanks;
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
    s8 page;                            // VFLIP page of this stage (-1: off)
} st;
#define SR(off, v) (st.io[((off) - 8) / 2] = (u16)(v))

volatile u32 gbav_vblanks;              // DS VBlanks during the game (frame pacing)

static void vblank_apply(void);
static void ln_rearm(void);
static void vblank_irq(void)
{
    gbav_vblanks++;
    if (prof_g && (!gbav_pc_hi || prof_g->frames - gbav_pc_lo < gbav_pc_hi - gbav_pc_lo)) { gbav_phase_hist[prof_g->phase & 15]++; if (!gbav_pc_phase || (prof_g->phase & 15) == gbav_pc_phase - 1) pc_sample(); }
    if (vc_at) edge_reset();                                  // T200
    if (!st_ready || st_busy) { if (bd[ln_shown].n) band_pal(bd[ln_shown].pal[0], bd[ln_shown].m[0]); if (ln_sh_w[0] | ln_sh_w[1] | ln_sh_c) ln_rearm(); return; }
#ifdef GBAV_FLK
    { u32 d = gbav_vblanks - fl_last_vbl; fl_last_vbl = gbav_vblanks; fl_hist[d > 3 ? 3 : d]++; }
#endif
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
    if (vf_on && st.page >= 0 && st.page != vf_shown) {      // VFLIP: the written page goes on screen
        if (st.page) { vramSetBankB(VRAM_B_MAIN_SPRITE_0x06420000); vramSetBankF(VRAM_F_MAIN_SPRITE_0x06400000); vramSetBankG(VRAM_G_MAIN_SPRITE_0x06404000); }
        else { vramSetBankF(VRAM_F_LCD); vramSetBankG(VRAM_G_LCD); vramSetBankB(VRAM_B_MAIN_SPRITE_0x06400000); }
        vf_shown = (u8)st.page; __asm__ volatile("nop\n nop");   // T250: same size
    }
    REG_DISPCNT = st.dispcnt;
    st_ready = false;
    ln_shown = ln_stage;                                      // the staged per-line tables go with it
    for (int k = 0; k < 2; k++) { ln_sh_lo[k] = ln_st_lo[k]; ln_sh_w[k] = ln_st_w[k]; }
    ln_sh_c = ln_st_c;
    ln_stage ^= 1;
}

// Restart the per-line DMA for the next DS frame (every DS VBlank: the
// source walks through the table and must start again at row 1).
#define LN_PAD ".rept 18\n nop\n .endr"           // 0x24 bytes (Thumb): see ln_rearm
static void mw_vbl(void) __attribute__((long_call));
__attribute__((used, naked, noinline, section(".late9x"), target("thumb"))) static void rearm_room(void) { __asm__(".space 236"); }   // T378: the place of ln_rearm_cd: the code behind it stays
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static void ln_rearm_cd(void)
{
    if (ln_sh_c & 8) mw_vbl();                                // T378
    if (ln_sh_c & 4) {                                        // T153 group P: palette entries per line, DMA0
        u32 k = ln_tp_n[ln_shown]; const u16 *t = ln_tp[ln_shown]; vu16 *d = (vu16 *)0x05000000 + ln_tp_lo[ln_shown];
        for (u32 i = 0; i < k; i++) d[i] = t[i];
        REG_DMA_SRC(0) = (u32)(t + k);
        REG_DMA_DEST(0) = (u32)d;
        REG_DMA_CR(0) = DMA_ENABLE | DMA_START_HBL | DMA_REPEAT | DMA_16_BIT | DMA_SRC_INC | DMA_DST_RESET | k;
    } else if (ln_sh_c & 1) {                                 // group C: backdrop color per line, DMA0
        const u16 *tc = ln_tc[ln_ph[ln_shown]];
        *(vu16 *)0x05000000 = tc[0];
        REG_DMA_SRC(0) = (u32)(tc + 1);
        REG_DMA_DEST(0) = 0x05000000;
        REG_DMA_CR(0) = DMA_ENABLE | DMA_START_HBL | DMA_REPEAT | DMA_16_BIT | DMA_SRC_INC | DMA_DST_RESET | 1;
    }
    if (ln_sh_c & 2) {                                        // T70 group D: DISPCNT low half, DMA3 (after REG_DISPCNT)
        const u16 *td = ln_td[ln_ph[ln_shown]];
        *(vu16 *)0x04000000 = td[0];
        REG_DMA_SRC(3) = (u32)(td + 1);
        REG_DMA_DEST(3) = 0x04000000;
        REG_DMA_CR(3) = DMA_ENABLE | DMA_START_HBL | DMA_REPEAT | DMA_16_BIT | DMA_SRC_INC | DMA_DST_RESET | 1;
    }
}
static void ln_rearm(void)
{
    REG_DMA_CR(0) = 0;
    REG_DMA_CR(1) = 0;
    REG_DMA_CR(2) = 0;
    REG_DMA_CR(3) = 0;
    if (ln_sh_c) {                                            // backdrop color (C), DISPCNT (D) per line: rare (main RAM helper)
        ln_rearm_cd();
        __asm__ volatile(LN_PAD);                             // T70: ln_rearm keeps its v152 size (0x124): the main-RAM code after it keeps its I-cache sets
    }
    for (int k = 0; k < 2; k++) {
        u32 w = ln_sh_w[k];
        if (!w) continue;
        const u32 *tab = k ? ln_tb[ln_ph[ln_shown]] : ln_ta[ln_ph[ln_shown]];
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
    u16 *fb = (u16 *)BM_VRAM;
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 74\n1:");               // T221: the place of lnq_next_log: the code behind it stays
#endif
    if (!bitmap_shown) {
        for (int i = 0; i < 256 * 192; i++) fb[i] = 0x8000;
        bitmap_shown = true;
    }
    gba_render(g, fb + DY * 256 + DX, 256, 0x8000);
    st.full = false;
    SR(0x0E, BG_BMP16_256x256 | BG_BMP_BASE(16));             // BG3CNT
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
        SR(0x10 + 4 * i, (io16(g, 0x10 + 4 * i) - DX) & 0x1FF);   // T77: every BG (DS: ignored for an affine BG;
        SR(0x12 + 4 * i, (io16(g, 0x12 + 4 * i) - DY) & 0x1FF);   // a line can change the mode, see ln_runs)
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
// LNTEST{
static s32 sx28(u32 lo, u32 hi) { return (s32)((lo | hi << 16) << 4) >> 4; }
// LNTEST}
// A/B (autorun V144OFF): the line tables as before v144 (every register of every line).
u32 gbav_lnold = 1;                     // v144j: v143 line tables (DSi A/B: new build -0.43 %); LNNEW = 0
#ifdef ODSI_DEV
// T20 DEV: frames whose line-table inputs (log, registers 0x10-0x57 at the frame end, backdrop, mode,
// window flag) equal those of 1 / 2 frames before. ln_build_old is a function of these inputs, and the
// staging buffer alternates: equal to 2 frames before = the buffer already holds this result.
u32 gbav_lnr_eq1, gbav_lnr_eq2, gbav_lnr_n, gbav_lnr_words;
static u32 *lnr_log[2], lnr_cnt[2], lnr_md[2]; static u16 lnr_reg[2][0x2D]; static u8 lnr_i, lnr_ok[2];
static void lnr_note(gba_t *g, const u32 *e, u32 n, u32 md)
{
    if (!lnr_log[0]) { lnr_log[0] = malloc(gba_lnlog_max * 4); lnr_log[1] = malloc(gba_lnlog_max * 4); }
    if (!lnr_log[0] || !lnr_log[1]) return;
    u16 reg[0x2D] = { 0 };
    for (u32 i = 8; i < 0x2C; i++) reg[i] = io16(g, i * 2);
    reg[0x2C] = *(const u16 *)g->pal;
    gbav_lnr_n++; gbav_lnr_words += n;
    for (u32 b = 0; b < 2; b++) {                               // b 0: 2 frames before (this slot), 1: 1 frame before
        u32 sl = b ? lnr_i ^ 1 : lnr_i;
        bool eq = lnr_ok[sl] && lnr_cnt[sl] == n && lnr_md[sl] == md && !memcmp(lnr_reg[sl], reg, 0x2D * 2) && !memcmp(lnr_log[sl], e, n * 4);
        if (eq) { if (b) gbav_lnr_eq1++; else gbav_lnr_eq2++; }
    }
    memcpy(lnr_log[lnr_i], e, n * 4); memcpy(lnr_reg[lnr_i], reg, 0x2D * 2);
    lnr_cnt[lnr_i] = n; lnr_md[lnr_i] = md; lnr_ok[lnr_i] = 1;
    lnr_i ^= 1;
}
#endif
// LNTEST{
// T20 (2): the row loop of ln_build_old. cur: registers at line 0 (changed); e, n: the log; lo, w:
// the written range per group; ta, tb, tc: table bases (row r at + r * w).
u32 gba_lnb_old;                        // A/B: 1 = the old row loop (each register of each row)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_lnb_old 0
#endif
static void ln_rows_old(u16 *cur, const u32 *e, u32 n, u32 mode, bool win, const u32 *lo, const u32 *w, u32 *ta, u32 *tb, u16 *tc)
{
    u32 k = 0;
    u16 *row[2];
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
                if (off >= 0x28 && off < 0x30) ref |= off < 0x2C ? 1 : 4;    // T154: X and Y restart alone
                if (off >= 0x38 && off < 0x40) ref |= off < 0x3C ? 2 : 8;
                k++;
            }
            if (ref & 1) rx[0] = sx28(cur[0x28 >> 1], cur[0x2A >> 1]); else rx[0] += pb2;
            if (ref & 4) ry[0] = sx28(cur[0x2C >> 1], cur[0x2E >> 1]); else ry[0] += pd2;
            if (ref & 2) rx[1] = sx28(cur[0x38 >> 1], cur[0x3A >> 1]); else rx[1] += pb3;
            if (ref & 8) ry[1] = sx28(cur[0x3C >> 1], cur[0x3E >> 1]); else ry[1] += pd3;
        }
        u32 r = y + DY;                                       // DS line of GBA line y
        tc[r] = cur[0x2C];
        row[0] = (u16 *)(ta + r * w[0]);
        row[1] = (u16 *)(tb + r * w[1]);
        for (u32 q = 0; q < 2; q++) {
            u16 *d = row[q];
            for (u32 o = lo[q], end = lo[q] + 4 * w[q]; o < end; o += 2) {
                u16 v;
                if (o < 0x10) v = cur[o >> 1] & 0xFFCF;      // T70: BG0-3CNT (DS char base high: 0)
                else if (o < 0x20) {                          // text BG scroll (T77: every BG, see ln_conv)
                    v = (o & 2) ? (u16)((cur[o >> 1] - DY) & 0x1FF) : (u16)((cur[o >> 1] - DX) & 0x1FF);
                } else if (o < 0x40) {                        // affine: parameters, reference points
                    u32 b = o >= 0x30, kk = o - (b ? 0x30 : 0x20);
                    if (kk < 8) v = cur[o >> 1];
                    else {
                        s16 pa = (s16)cur[(b ? 0x30 : 0x20) >> 1], pc = (s16)cur[(b ? 0x34 : 0x24) >> 1];
                        s32 x = kk < 12 ? rx[b] - DX * pa : ry[b] - DX * pc;   // DS line start = GBA pixel -DX
                        v = (kk & 2) ? (u16)((u32)x >> 16) : (u16)x;
                    }
                } else if (o < 0x48) {                        // window edges (or the border mask)
                    if (win) v = (u16)win_map_n(cur[o >> 1], o);
                    else v = o == 0x40 ? DX << 8 | (240 + DX) : o == 0x44 ? DY << 8 | (160 + DY) : 0;
                } else if (o == 0x48) v = win ? cur[o >> 1] : 0x003F;
                else if (o == 0x4A) v = win ? cur[o >> 1] : 0;
                else if (o == 0x4E || o == 0x56) v = 0;
                else v = cur[o >> 1];                         // mosaic, blend
                *d++ = v;
            }
        }
    }
}

// One table value from the registers (not the affine reference points: see ln_rows_tmpl).
__attribute__((section(".nwtail2"), noinline, target("arm"), optimize("Os"))) static u16 ln_conv(u32 o, const u16 *cur, u32 mode, bool win)
{
    if (o < 0x20) {                                           // text BG scroll (T70: 0x00-0x0F give no
        (void)mode;                                           // used value: ln_ctl_rows writes the BGxCNT columns)
        // T77: every BG, in every mode (the DS ignores the scroll of an affine BG; a line can change the mode)
        return (o & 2) ? (u16)((cur[o >> 1] - DY) & 0x1FF) : (u16)((cur[o >> 1] - DX) & 0x1FF);
    }
    if (o < 0x40) return cur[o >> 1];                         // affine parameters (reference points: below)
    if (o < 0x48) {                                           // window edges (or the border mask)
        if (win) {                                            // T221: win_edge in place (was a call to Thumb code in main RAM)
            return (u16)win_map_n(cur[o >> 1], o);       // T375
        }
        return o == 0x40 ? DX << 8 | (240 + DX) : o == 0x44 ? DY << 8 | (160 + DY) : 0;
    }
    if (o == 0x48) return win ? cur[o >> 1] : 0x003F;
    if (o == 0x4A) return win ? cur[o >> 1] : 0;
    if (o == 0x4E || o == 0x56) return 0;
    return cur[o >> 1];                                       // mosaic, blend
}

// Same tables as ln_rows_old: one row template (the value of each offset); a logged write changes
// only its own value; the reference points of BG2/BG3 change on each row. Each row: a word copy.
// LNTEST}
// T77: the DS DISPCNT low half of a line from the GBA DISPCNT c on that line and the frame value fr:
// forced blank and layers (bits 7-12) and the BG mode per line (GBA mode 0 -> DS 0, 1/2 -> DS 2, layer
// masks as stage_tiles: mode 1 no BG3, mode 2 no BG0/1); OBJ mapping and windows: frame value.
// A bitmap mode on the line (3-5, the frame in a tile mode): the frame's mode and mask (as before T77).
__attribute__((noinline, long_call, section(".linepad"), target("arm"), optimize("O2")))   // T77: out of .late9 (its size stays)
static u16 ln_dsdc(u32 c, u32 fr, u32 mode)
{
    u32 m = c & 7;
    if (mode > 2) return (u16)((fr & ~0x1480u) | (c & 0x1480));  // T377: a bitmap picture: sprites, layer 2, forced blank
    if (m > 2) {                                              // as before T77: frame mode and mask
        u32 fmm = mode == 1 ? 0x1780 : mode == 2 ? 0x1C80 : 0x1F80;
        return (u16)((fr & ~0x1F80u) | (c & fmm));
    }
    u32 mm = m == 1 ? 0x1780 : m == 2 ? 0x1C80 : 0x1F80;
    return (u16)((fr & ~0x1F87u) | (m ? 2 : 0) | (c & mm));
}
// T70 group D: DISPCNT layer enables (bits 7-12) per line; the rest of the low half (mode, OBJ
// mapping, windows) is the frame value. c: DISPCNT at line 0. Main RAM (.late9): rare.
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os")))
static void ln_rows_d(const u32 *e, u32 n, u16 c, u16 fr, u32 mode, u16 *td)
{
    u32 k = 0;
    for (u32 y = 0; y < 160; y++) {
        for (; k < n && (e[k] >> 24) < y; k++)
            if (!((e[k] >> 16) & 0xFF)) c = (u16)e[k];
        td[y + DY] = ln_dsdc(c, fr, mode);
    }
    for (u32 r = 0; r < LN_ROWS; r++)                         // border lines: the nearest picture line
        if (r < DY || r >= DY + 160) td[r] = td[r < DY ? DY : DY + 159];
    DC_FlushRange(td, sizeof(ln_td[0]));
    __asm__ volatile(".rept 22\n nop\n .endr");            // T70/T77: .late9 keeps the v152/T66 size before tloop_idle (0xb4)
}
// T70: a frame log with an entry below 0x10 (group A's low end < 0x10): DISPCNT (0x00), BGxCNT
// (0x08-0x0E), or 0x02-0x06 (no use). One pass over the entries below 0x10 only; the BGxCNT ones (tile
// modes: in bitmap modes DS BG2CNT is the bitmap BG) go to ln_ci for ln_ctl_rows. Group A's low end:
// the lowest BGxCNT offset, else 0x10 (at most 4 more columns than needed: they carry the template).
// Returns: a DISPCNT entry changes bits 7-12 (forced blank, layers: group D); mode, OBJ mapping and
// windows are frame state (Mario Kart: mode 0 -> 1 only). Main RAM: rare.
// T72. Collect changes to the displayed DISPCNT bits during the control
// scan. Replay constant runs including both borders. Overflow or disorder
// uses the original full scan. Mode changes remain frame state.
#define LN_DC 32
u32 gba_runs_old __attribute__((section(".linepad.d")));
static u32 ln_dc[LN_DC] __attribute__((section(".linepad.d")));
static u32 ln_dn __attribute__((section(".linepad.d")));
__attribute__((noinline, long_call, section(".linepad"), target("arm"), optimize("O2")))
static void ln_runs(const u32 *e, u32 n, u16 c, u16 fr, u32 mode, u16 *td)
{
    if (gba_runs_old || ln_dn > LN_DC) {
        ln_rows_d(e, n, c, fr, mode, td);
        return;
    }
    u32 at = 0;
    for (u32 j = 0; j <= ln_dn; ++j) {
        u32 x = j < ln_dn ? ln_dc[j] : 0xff000000u;
        u32 end = (x >> 24) < 159 ? DY + (x >> 24) + 1 : LN_ROWS;
        u16 value = ln_dsdc(c, fr, mode);                     // T77: mode per line too
        while (at < end) td[at++] = value;
        c = (u16)x;
        if (at == LN_ROWS) break;
    }
    DC_FlushRange(td, sizeof(ln_td[0]));
}
#define LN_CI 64
static u16 ln_ci[LN_CI] __attribute__((section(".late9x.d")));
static __attribute__((used)) u32 ln_cn __attribute__((section(".late9x.d")));       // T221: free (ln_ctl_pre is gone), they keep the place
static __attribute__((used)) u16 ln_bg0[4] __attribute__((section(".late9x.d")));
// T211: which registers the log writes (bit = offset / 2; [1]: from 0x40, bit 12: the backdrop), and the range of each group.
static inline __attribute__((always_inline)) void ln_mask(const u32 *e, u32 n, u32 *m)
{
    u32 a = 0, b = 0;
    for (const u32 *z = e + n; e != z; ) {
        u32 x = *e++;
        if (x & 0x400000) b |= 1u << (x >> 17 & 31); else a |= 1u << (x >> 17 & 31);
    }
    m[0] = a; m[1] = b;
}
static inline __attribute__((always_inline)) void ln_range(const u32 *m, u32 *lo, u32 *hi)
{
    u32 a = m[0], b = m[1] & 0xFFF;
    lo[0] = a ? 2 * (u32)__builtin_ctz(a) : 0x40; hi[0] = a > 0xFF ? 2 * (32 - (u32)__builtin_clz(a)) : 0x10;
    lo[1] = b ? 0x40 + 2 * (u32)__builtin_ctz(b) : 0x58; hi[1] = b ? 0x40 + 2 * (32 - (u32)__builtin_clz(b)) : 0x40;
}
// T221: no library calls for the short row copies (two memcpy per line, 66 k cycles per frame in Inspector Gadget)
#define LN_ROWS_ATTR GBA_NWT3 __attribute__((noinline, optimize("O2,no-tree-loop-distribute-patterns"))) static
#include "ln_tmpl.h"
GBA_NWT3 __attribute__((noinline, optimize("Os"))) static void ln_build_old(gba_t *g, u16 dc, u32 mode)
{
    // T118: the present runs on the main RAM stack, and a store does not load its cache line: each of ~1000 stores per frame
    // into these arrays cost ~15 cycles. One load per line first.
    struct { u16 reg[0x30], cur[0x30]; u32 t32[24]; } wk __attribute__((aligned(32)));
    u16 *const reg = wk.reg, *const cur = wk.cur;
    u32 n = gba_lnlog_n;
    gba_lnlog_n = 0;
    ln_st_w[0] = ln_st_w[1] = 0;
    ln_st_c = 0;
    if (!n) return;
    if (n >= gba_lnlog_max) { gbav_ln_overflow++; return; }  // too many writes: frame state only
    const u32 *e = gba_lnlog;
#ifdef ODSI_DEV
    lnr_note(g, e, n, mode | (dc & 0xE000));
#endif
    u32 sb0 = ln_stage, md = mode | (dc & 0xE000);
    for (u32 i = 0; i < sizeof wk; i += 32) (void)*(volatile u32 *)(void *)((u8 *)&wk + i);
                                                              // T70: from DISPCNT (0x04, 0x06: DISPSTAT, VCOUNT not inputs)
    reg[0] = io16(g, 0); reg[1] = reg[2] = reg[3] = 0;
    for (u32 i = 4; i < 0x2C; i++) reg[i] = io16(g, i * 2);
    reg[0x2C] = *(const u16 *)g->pal;
#ifdef ODSI_DEV
    bool lnv = false;
#endif
    // Own buffer first (no work); then the other buffer (copy: the stage alternates on the DSi only
    // when a frame is shown, so equal frames can sit in either buffer).
    u32 src = 2;
    for (u32 t = 0; t < 2 && src == 2 && !gba_lnq_off; t++) {
        u32 b = sb0 ^ t;
        if (lnq_ok[b] && lnq_n[b] == n && lnq_md[b] == md && !memcmp(lnq_reg[b], reg, 0x2D * 2) && !memcmp(lnq_snap[b], gba_lnsnap, 0x2D * 2) && !memcmp(ln_logs[lnq_logi[b]], e, n * 4)) src = b;
    }
    if (src != 2 && src != sb0) {                             // the other buffer: copy its tables and record
        gbav_lnq_copy++;
        ln_ph[sb0] = ln_ph[src];                              // T211: use its tables (was: a copy of up to 13 KB in main RAM)
        lnq_logi[sb0] = ln_logi; memcpy(lnq_reg[sb0], reg, 0x2D * 2); memcpy(lnq_snap[sb0], gba_lnsnap, 0x2D * 2);
        lnq_n[sb0] = n; lnq_md[sb0] = md; lnq_c[sb0] = lnq_c[src];
        for (u32 q = 0; q < 2; q++) { lnq_lo[sb0][q] = lnq_lo[src][q]; lnq_w[sb0][q] = lnq_w[src][q]; }
        lnq_ok[sb0] = 1;
    }
    if (src != 2) {
        gbav_lnq_reuse++;
#ifdef ODSI_DEV
        if (gba_lnverify) {                                   // keep the reused result, build, compare below
            memcpy(lnv_ta, ln_ta[ln_ph[sb0]], sizeof lnv_ta); memcpy(lnv_tb, ln_tb[ln_ph[sb0]], sizeof lnv_tb); memcpy(lnv_tc, ln_tc[ln_ph[sb0]], sizeof lnv_tc);
            memcpy(lnv_td, ln_td[ln_ph[sb0]], sizeof lnv_td);
            lnv = true;
        } else
#endif
        {
            for (u32 q = 0; q < 2; q++) { ln_st_lo[q] = lnq_lo[sb0][q]; ln_st_w[q] = lnq_w[sb0][q]; }
            ln_st_c = lnq_c[sb0];
            if (src != sb0) lnq_next_log();               // the copy refers to this log now
#ifdef ODSI_DEV
            if (gba_lnflip) ln_stage ^= 1;
#endif
            gbav_ln_frames++;
            return;
        }
    }
    ln_ph[sb0] = ln_ph[sb0 ^ 1] ^ 1;                          // T211: the tables that the other buffer does not use
    // cur: GBA registers 0x00-0x57, [0x2C]: backdrop (log offset 0x58)
    u32 lo[2], hi[2], lm[2];                                  // written range per group
    // T221: the log is read once: the set of written registers is guessed (all of the last 64-128 frames) and checked behind the rows. More registers
    // than written do no harm when their start value is the present one: the same values in a wider table. Else: once more with the right set.
    typedef struct { u32 u[2][2], k, no; } __attribute__((may_alias)) lm_t;
    lm_t *const lms = (lm_t *)(void *)ln_ci;                  // the list of ln_ctl_pre is free now; a new variable would move others
#define lm_u lms->u
#define lm_k lms->k
#define lm_no lms->no
                // lm_no: frames without a guess (a register had another start value)
    bool guess = !lm_no;
    if (guess) { lm[0] = lm_u[0][0] | lm_u[1][0]; lm[1] = lm_u[0][1] | lm_u[1][1]; } else { lm_no--; ln_mask(e, n, lm); }                 // T211: the written registers; their start values: gba_lnsnap
again:;
    for (u32 i = 0; i < 32; i++) cur[i] = lm[0] >> i & 1 ? gba_lnsnap[i] : reg[i];
    for (u32 i = 32; i < 0x2D; i++) cur[i] = lm[1] >> (i - 32) & 1 ? gba_lnsnap[i] : reg[i];
    bool bd = lm[1] >> 12 & 1;                                // group C: backdrop written
    const u32 c0 = cur[0], la = lm[0] & (mode >= 3 ? ~0xFFu : ~0xFu);       // T70: BGxCNT (in bitmap modes DS BG2CNT is the bitmap BG); DISPCNT: group D
    { const u32 lr[2] = { la, lm[1] }; ln_range(lr, lo, hi); }
    if (mode) {                                               // T152: a line's scale moves its start point (DX, DY): the reference points belong
        if (lo[0] < 0x28 && hi[0] > 0x20 && hi[0] < 0x30) hi[0] = 0x30;   // to it, also when the game writes only PA-PD (Alienators)
        if (lo[0] < 0x38 && hi[0] > 0x30 && hi[0] < 0x40) hi[0] = 0x40;
    }
    u32 w[2], sb = ln_stage, ph = ln_ph[sb];
    for (int q = 0; q < 2; q++) {
        lo[q] &= ~3u;
        w[q] = hi[q] > lo[q] ? (hi[q] - lo[q] + 3) >> 2 : 0;
    }
    bool win = dc & 0xE000;
    u32 *ta = ln_ta[ph], *tb = ln_tb[ph];
#ifdef ODSI_DEV
    bool lnbv = gba_lnbv && !gba_lnb_old && !lnv;            // DEV: the old loop into scratch, compare
    if (lnbv) {
        u16 c2[0x2D]; memcpy(c2, cur, sizeof c2); ln_rows_old(c2, e, n, mode, win, lo, w, lnv_ta, lnv_tb, lnv_tc);
    }
#endif
    if (gba_lnb_old) ln_rows_old(cur, e, n, mode, win, lo, w, ta, tb, ln_tc[ph]);
    else {
        u32 got[3];
        ln_rows_tmpl(wk.t32, cur, gba_lnlog, n, mode, win, lo, w, ta, tb, ln_tc[ph], bd, got);
        if (guess) {
            u32 bad = 0;
            for (u32 q = lm[0] & ~got[0] & ~0xFu; q; q &= q - 1) { u32 i = (u32)__builtin_ctz(q); bad |= gba_lnsnap[i] ^ reg[i]; }
            for (u32 q = lm[1] & ~got[1]; q; q &= q - 1) { u32 i = 32 + (u32)__builtin_ctz(q); bad |= gba_lnsnap[i] ^ reg[i]; }
            if (bad) lm_no = 32;
            if (bad | (got[0] & ~lm[0] & ~0xEu) | (got[1] & ~lm[1])) { lm[0] = got[0]; lm[1] = got[1]; guess = false; goto again; }
        }
        lm_u[0][0] |= got[0]; lm_u[0][1] |= got[1];
        if (!(++lm_k & 63)) { lm_u[1][0] = lm_u[0][0]; lm_u[1][1] = lm_u[0][1]; lm_u[0][0] = got[0]; lm_u[0][1] = got[1]; }
        if (got[2]) { ln_runs(e, n, (u16)c0, (u16)st.dispcnt, mode, ln_td[ph]); ln_st_c = 2; }
    }
#ifdef ODSI_DEV
    if (lnbv) {
        gbav_lnb_n++;
        if (memcmp(lnv_tc + DY, ln_tc[ph] + DY, 160 * 2) || memcmp(lnv_ta + DY * w[0], ta + DY * w[0], 160 * w[0] * 4) ||
            memcmp(lnv_tb + DY * w[1], tb + DY * w[1], 160 * w[1] * 4)) gbav_lnb_bad++;
    }
#endif
    if (bd) {                                                 // group C: border lines, flush
        u16 *tc = ln_tc[ph];
        for (u32 r = 0; r < LN_ROWS; r++) if (r < DY || r >= DY + 160) tc[r] = tc[r < DY ? DY : DY + 159];
        DC_FlushRange(tc, sizeof(ln_tc[0]));
        ln_st_c |= 1;
    }
    for (u32 q = 0; q < 2; q++) {
        if (!w[q]) continue;
        u32 *tab = q ? ln_tb[ph] : ln_ta[ph], sz = w[q] * 4;
        // border lines: the nearest picture line (a copy that starts one row behind repeats the row)
        u32 *dd = tab + (DY + 160) * w[q], *ds = dd - w[q], *de = tab + LN_ROWS * w[q];
        while (dd != de) { *dd++ = *ds++; __asm__ volatile("" ::: "memory"); }
        dd = tab + DY * w[q]; ds = dd + w[q];
        while (dd != tab) { *--dd = *--ds; __asm__ volatile("" ::: "memory"); }
        DC_FlushRange(tab, LN_ROWS * sz);
        ln_st_lo[q] = (u8)lo[q];
        ln_st_w[q] = (u8)w[q];
    }
#ifdef ODSI_DEV
    if (lnv) {                                                // the reused tables must equal the new build
        bool bad = lnq_c[sb] != ln_st_c || memcmp(lnv_tc, ln_tc[ph], sizeof lnv_tc);
        if (ln_st_c & 2) bad |= memcmp(lnv_td + DY, ln_td[ph] + DY, 160 * 2) != 0;   // T72: group D lines 0-159
        for (u32 q = 0; q < 2; q++) {
            bad |= lnq_lo[sb][q] != ln_st_lo[q] || lnq_w[sb][q] != ln_st_w[q];
            if (ln_st_w[q]) bad |= memcmp(q ? (void *)lnv_tb : (void *)lnv_ta, q ? (void *)ln_tb[ph] : (void *)ln_ta[ph], LN_ROWS * ln_st_w[q] * 4) != 0;
        }
        if (bad) gbav_lnq_bad++;
    }
#endif
    if (!gba_lnq_off) {                                       // T20: the inputs of this buffer's result
        lnq_logi[sb] = ln_logi; memcpy(lnq_reg[sb], reg, 0x2D * 2); memcpy(lnq_snap[sb], gba_lnsnap, 0x2D * 2);
        lnq_n[sb] = n; lnq_md[sb] = md; lnq_c[sb] = ln_st_c;
        for (u32 q = 0; q < 2; q++) { lnq_lo[sb][q] = ln_st_lo[q]; lnq_w[sb][q] = ln_st_w[q]; }
        lnq_ok[sb] = 1;
        lnq_next_log();
    }
#ifdef ODSI_DEV
    if (gba_lnflip) ln_stage ^= 1;
#endif
    gbav_ln_frames++;
}

// T70: main RAM (.late9): A/B only (LNNEW); its NWRAM space keeps .nwtail within its 0x2000 (NWRAM data addresses).
__attribute__((noinline, long_call, section(".late9x"))) static void ln_build(gba_t *g, u16 dc, u32 mode)
{
    lnq_ok[0] = lnq_ok[1] = 0;                                // T20: this builder writes the buffers too
    __asm__ volatile("b 1f\n .space 18\n1:");       // T375: the code behind keeps its address
    u32 n = gba_lnlog_n;
    gba_lnlog_n = 0;
    ln_st_w[0] = ln_st_w[1] = 0;
    ln_st_c = 0;
    if (!n) return;
    if (n >= gba_lnlog_max) { gbav_ln_overflow++; return; }  // too many writes: frame state only
    const u32 *e = gba_lnlog;
    u16 cur[0x2D];                                            // GBA registers 0x00-0x57, [0x2C]: backdrop (log offset 0x58)
    for (u32 i = 0; i < 0x2C; i++) cur[i] = i - 1 < 3 ? 0 : io16(g, i * 2);
    cur[0x2C] = *(const u16 *)g->pal;
    u32 lo[2] = { 0x40, 0x58 }, hi[2] = { 0x10, 0x40 };     // written range per group
    bool bd = false;                                          // group C: backdrop written
    for (int i = (int)n - 1; i >= 0; i--) {                   // start values (T211: gba_lnsnap)
        u32 off = (e[i] >> 16) & 0xFF;
        cur[off >> 1] = gba_lnsnap[off >> 1];
        if (off == 0x58) { bd = true; continue; }
        if (off < 0x10 && (!off || mode >= 3)) continue;     // T70: DISPCNT (group D: ln_build_old only), BGxCNT in tile modes
        u32 k = off >= 0x40;
        if (off < lo[k]) lo[k] = off;
        if (off + 2 > hi[k]) hi[k] = off + 2;
    }
    u32 w[2], sb = ln_stage, k = 0, ph = ln_ph[sb] = ln_ph[sb ^ 1] ^ 1;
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
                if (off >= 0x28 && off < 0x30) ref |= off < 0x2C ? 1 : 4;    // T154: X and Y restart alone
                if (off >= 0x38 && off < 0x40) ref |= off < 0x3C ? 2 : 8;
                u32 q = off >= 0x40, j = (off - lo[q]) >> 1;
                if (off < 0x58 && off >= lo[q] && j < 2 * w[q]) dm[q] |= 1u << j;
                k++;
            }
            if (ref & 1) rx[0] = sx28(cur[0x28 >> 1], cur[0x2A >> 1]); else rx[0] += pb2;
            if (ref & 4) ry[0] = sx28(cur[0x2C >> 1], cur[0x2E >> 1]); else ry[0] += pd2;
            if (ref & 2) rx[1] = sx28(cur[0x38 >> 1], cur[0x3A >> 1]); else rx[1] += pb3;
            if (ref & 8) ry[1] = sx28(cur[0x3C >> 1], cur[0x3E >> 1]); else ry[1] += pd3;
            dm[0] |= rm[0]; dm[1] |= rm[1];
        }
        u32 r = y + DY;                                       // DS line of GBA line y
        ln_tc[ph][r] = cur[0x2C];
        for (u32 q = 0; q < 2; q++) {
            if (!w[q]) continue;
            for (u32 m = dm[q]; m; m &= m - 1) {
                u32 j = (u32)__builtin_ctz(m), o = lo[q] + 2 * j;
                u16 v;
                if (o < 0x10) v = cur[o >> 1] & 0xFFCF;      // T70: BG0-3CNT (DS char base high: 0)
                else if (o < 0x20) {                          // text BG scroll (T77: every BG, see ln_conv)
                    v = (o & 2) ? (u16)((cur[o >> 1] - DY) & 0x1FF) : (u16)((cur[o >> 1] - DX) & 0x1FF);
                } else if (o < 0x40) {                        // affine: parameters, reference points
                    u32 b = o >= 0x30, kk = o - (b ? 0x30 : 0x20);
                    if (kk < 8) v = cur[o >> 1];
                    else {
                        s16 pa = (s16)cur[(b ? 0x30 : 0x20) >> 1], pc = (s16)cur[(b ? 0x34 : 0x24) >> 1];
                        s32 x = kk < 12 ? rx[b] - DX * pa : ry[b] - DX * pc;   // DS line start = GBA pixel -DX
                        v = (kk & 2) ? (u16)((u32)x >> 16) : (u16)x;
                    }
                } else if (o < 0x48) {                        // window edges (or the border mask)
                    if (win) v = win_map(cur[o >> 1], o);
                    else v = o == 0x40 ? DX << 8 | (240 + DX) : o == 0x44 ? DY << 8 | (160 + DY) : 0;
                } else if (o == 0x48) v = win ? cur[o >> 1] : 0x003F;
                else if (o == 0x4A) v = win ? cur[o >> 1] : 0;
                else if (o == 0x4E || o == 0x56) v = 0;
                else v = cur[o >> 1];                         // mosaic, blend
                rv[q][j] = v;
            }
            dm[q] = 0;
            u32 *d = (q ? ln_tb[ph] : ln_ta[ph]) + r * w[q];
            const u32a *sw = (const u32a *)(const void *)rv[q];
            for (u32 i = 0; i < w[q]; i++) d[i] = sw[i];
        }
    }
    if (bd) {                                                 // group C: border lines, flush
        u16 *tc = ln_tc[ph];
        for (u32 r = 0; r < LN_ROWS; r++) if (r < DY || r >= DY + 160) tc[r] = tc[r < DY ? DY : DY + 159];
        DC_FlushRange(tc, sizeof(ln_tc[0]));
        ln_st_c = 1;
    }
    for (u32 q = 0; q < 2; q++) {
        if (!w[q]) continue;
        u32 *tab = q ? ln_tb[ph] : ln_ta[ph], sz = w[q] * 4;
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
// T118: h rows of n words (a multiple of 4), 256 bytes per row in VRAM: 4 words per step (was one word per loop pass).
GBA_NWT3 __attribute__((optimize("O2"))) static void bm_copy(u32 *d, const u32 *s, u32 h, u32 n)
{
    do {
        const u32 *e = s + n;
        u32 *t = d;
        do {
            __asm__ volatile("ldmia %0!, {r3, r4, r5, r6}\n\tstmia %1!, {r3, r4, r5, r6}" : "+r"(s), "+r"(t) : : "r3", "r4", "r5", "r6", "memory");
        } while (s < e);
        d += 64;
    } while (--h);
    __asm__ volatile("b 1f\n .space 16\n1:");             // T388, T372: same size as before
}
// T157: the GBA shows nothing outside its bitmap (240x160, mode 5: 160x128); the DS bitmap is 256x256, so its other pixels must be 0
// (ET: garbage beside a rotated picture). Once per bitmap mode: nothing else writes bank D during a game.
__attribute__((noinline, long_call, section(".late9x"), target("thumb"), optimize("Os"))) static void bm_outside(u32 w, u32 h)     // w: words per row; 64 or 128 words stride
{
    u32 *d = (u32 *)BM_VRAM, st_w = w > 64 || h == 128 ? 128 : 64;
    for (u32 y = 0; y < 256; y++, d += st_w) for (u32 x = y < h ? w : 0; x < st_w; x++) d[x] = 0;
}
// T372: mode 4 has two pages of 64 KB in bank D. The copy goes to the page that is not on the screen, BG2CNT follows with the sprites in the VBlank.
// Modes 3 and 5 (16-bit, 128 KB): one page, as before. Cold code: the work is bm_copy.
static u8 bm_half __attribute__((section(".twl.bss")));       // page of the newest copy
u32 gbav_pgrows[5] __attribute__((section(".twl.bss")));     // T388: rows from the other page (gba_run.c page_band)
// T384: h rows of n words (a multiple of 8) of 16-bit dots, 512 bytes per row in VRAM, bit 15 set.
__attribute__((noinline, long_call, section(".twlz.text"), target("arm"), optimize("O2"))) static void bm_copy16(u32 *d, const u32 *s, u32 h, u32 n)
{
    u32 k = 0x80008000u;
    do {
        const u32 *e = s + n; u32 *t = d;
        do {
            __asm__ volatile("ldmia %0!, {r3, r4, r5, r6}\n\torr r3, r3, %2\n\torr r4, r4, %2\n\torr r5, r5, %2\n\torr r6, r6, %2\n\tstmia %1!, {r3, r4, r5, r6}\n\t"
                             "ldmia %0!, {r3, r4, r5, r6}\n\torr r3, r3, %2\n\torr r4, r4, %2\n\torr r5, r5, %2\n\torr r6, r6, %2\n\tstmia %1!, {r3, r4, r5, r6}"
                             : "+r"(s), "+r"(t) : "r"(k) : "r3", "r4", "r5", "r6", "memory");
        } while (s < e);
        d += 128;
    } while (--h);
}
// T390: the page of bank D that is not on the screen, NULL when a picture waits for its VBlank. The same choice as bm_half below: without a waiting picture the IRQ does not change BG2CNT's page.
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) u8 *gbav_pg_hidden(void)
{
    if (st_ready || st_busy || gbav_soft) return NULL;
    return (u8 *)BM_VRAM + ((*(vu16 *)0x0400000C >> 8 & 31) != 20 ? 0x10000 : 0);
}
// T391: MOSAIC bits 0-7 when BG2 of a bitmap mode has a mosaic that the copy makes (bitmap not moved, not scaled), else 0
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) u32 gbav_bm_mosaic(gba_t *g)
{
    if (!(io16(g, 0x0C) & 0x40) || io16(g, 0x20) != 0x100 || io16(g, 0x22) || io16(g, 0x24) || io16(g, 0x26) != 0x100) return 0;
    if (io16(g, 0x28) | (io16(g, 0x2A) & 0xFFF) | io16(g, 0x2C) | (io16(g, 0x2E) & 0xFFF)) return 0;
    return io16(g, 0x4C) & 0xFF;
}
// one row of w dots (1 or 2 bytes) of s, blocks of n dots, into mz_b
static u32 mz_b[120] __attribute__((section(".twl.bss"), aligned(32)));
__attribute__((noinline, long_call, section(".twlz.text"), target("arm"), optimize("O2"))) static void bm_mosrow(const u8 *s, u32 w, u32 bpp, u32 n)
{
    u8 *p = (u8 *)mz_b; u16 *q = (u16 *)mz_b;
    for (u32 x = 0; x < w; x += n) {
        u32 e = x + n < w ? x + n : w, i = x;
        if (bpp == 1) { u8 v = s[x]; do p[i] = v; while (++i < e); }
        else { u16 v = ((const u16 *)(const void *)s)[x] | 0x8000; do q[i] = v; while (++i < e); }
    }
}
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static void stage_bitmap_hw(gba_t *g, u16 dc, u32 mode)
{
    stage_tiles(g, dc, 2);
    bitmap_shown = false;
    u32 page = (mode != 3 && (dc & 0x10)) ? 1 : 0;
    u32 w = mode == 5 ? 160 : 240, h = mode == 5 ? 128 : 160, bpp = mode == 4 ? 1 : 2;
    u32 src = page ? 0xA000 : 0, bytes = (mode == 4 ? 240 * 160 : mode == 3 ? 240 * 160 * 2 : 160 * 128 * 2);
    u32 b0 = src >> 10, b1 = (src + bytes - 1) >> 10, hit = 0;
    for (u32 b = b0; b <= b1; b++) hit |= (bm_pend[b >> 5] >> (b & 31)) & 1;
    u32 mz = gbav_bm_mosaic(g), key = mode | page << 4 | mz << 8;      // T391
    if (bm_clr != mode) { bm_clr = (u8)mode; bm_outside(w * bpp / 4, h);
        if (mode == 4) for (u32 i = 0; i < 0x4000; i++) if ((i & 63) >= 60 || i >= 160 * 64) ((vu32 *)(BM_VRAM + 0x10000))[i] = 0; }
    if (hit || key != bm_key) {
        for (u32 b = b0; b <= b1; b++) bm_pend[b >> 5] &= ~(1u << (b & 31));
        bm_key = key;
        bm_half = mode == 4 && (*(vu16 *)0x0400000C >> 8 & 31) != 20;     // st_busy is set: the shown page does not change now
        for (u32 y = 0; y < h;) {                             // T388: runs of rows of one page
            extern u8 gba_pg_buf[]; extern u32 gba_pg_sv[];   // T389: rows saved when the game left their page
            extern u32 gba_pg_dv[];                           // T390: these are in the hidden page already
            #define PGR(y) ((gba_pg_dv[(y) >> 5] >> ((y) & 31) & 1) ? 3 : (gba_pg_sv[(y) >> 5] >> ((y) & 31) & 1) ? 2 : gbav_pgrows[(y) >> 5] >> ((y) & 31) & 1)
            u32 k = y, o = PGR(y);
            while (++y < h && PGR(y) == o) ;
            if (o == 3) continue;
            const u32 *s = (const u32 *)(const void *)((o == 2 ? gba_pg_buf : g->vram + (page ^ o ? 0xA000 : 0)) + k * w * bpp);
            if (mz) {                                         // T391
                const u8 *b0 = (const u8 *)s - k * w * bpp; u32 v = (mz >> 4) + 1;
                for (u32 z = k; z < y; z++) {
                    u32 m = z % v; if (!m || z == k) bm_mosrow(b0 + (z - m) * w * bpp, w, bpp, (mz & 15) + 1);
                    bm_copy((u32 *)(BM_VRAM + 0x10000 * bm_half) + 64 * bpp * z, mz_b, 1, w * bpp / 4);
                }
                continue;
            }
            if (bpp == 1) bm_copy((u32 *)(BM_VRAM + 0x10000 * bm_half) + 64 * k, s, y - k, w / 4);   // T118
            else bm_copy16((u32 *)BM_VRAM + 128 * k, s, y - k, w / 2);
        }
    }
    SR(0x0C, (mode == 4 ? BG_BMP8_256x256 : BG_BMP16_256x256) | BG_BMP_BASE(16 + 4 * bm_half) | (io16(g, 0x0C) & (mz ? 0x03 : 0x43)));   // BG2CNT: priority, mosaic
    st.dispcnt = (st.dispcnt & ~7u & ~(0xBu << 8)) | 5;       // DS mode 5, BG2 only (BG0/1/3 off)
}

// T153: the rows of this frame into the staged buffer. Group C (entry 0 from an HBlank DMA) uses the same DS channel: its entry must be
// in the rows, else it keeps the channel.
__attribute__((noinline, long_call, section(".late9x"), target("thumb"), optimize("O2"))) static void ln_pal(gba_t *g)
{
    extern u32 gba_pw, gba_pw_lo, gba_pw_rows[]; u32 gba_pw_end(gba_t *g);
    u32 k = gba_pw & 0xFF, lo = gba_pw_lo, sb = ln_stage;
    extern u32 gba_ps_pal[3][256], gba_ps_end(gba_t *g); extern u8 gba_ps_at[3];
    if (gba_pw & 0x100) {                                     // T200: palette bands
        u32 n = gba_ps_end(g); band_t *b = &bd[sb];
        if (n && st.full) {
            memcpy(b->pal, gba_ps_pal, 1024 * (n + 1)); memcpy(st.pal, gba_ps_pal[0], 1024); b->m[0] = 0;
            for (u32 i = 1; i <= n; i++) {
                b->line[i] = gba_ps_at[i]; b->m[i] = 0;
                for (u32 j = 0; j < 32; j++) if (memcmp(b->pal[i] + 8 * j, b->pal[i - 1] + 8 * j, 32)) b->m[i] |= 1u << j;
                b->m[0] |= b->m[i];
            }
            b->n = (u8)n; gbav_pb_frames++;
        }
    }
    if (!gba_pw_end(g) || !k || ((ln_st_c & 1) && lo)) return;
    u16 *t = ln_tp[sb];
    for (u32 r = 0; r < DY; r++) memcpy(t + r * k, gba_pw_rows, 2 * k);
    memcpy(t + DY * k, gba_pw_rows, 160 * 2 * k);
    for (u32 r = DY + 160; r < LN_ROWS; r++) memcpy(t + r * k, (const u16 *)gba_pw_rows + 159 * k, 2 * k);
    DC_FlushRange(t, LN_ROWS * 2 * k);
    ln_tp_n[sb] = (u8)k; ln_tp_lo[sb] = (u16)lo;
    ln_st_c = (u8)((ln_st_c & ~1u) | 4);
    gbav_pw_frames++;
}
// T250 (GitHub issue 9: "strange bars in the sides"): the 8-pixel columns beside the picture showed the backdrop colour and the layers
// outside the game's windows. Six black bitmap sprites cover them (first in the OAM, so above everything). Their pixels lie in bank B
// behind the sprite tiles; while page 1 is shown, bank B is at 0x06420000 (before: LCD), so they are there for both pages. The game's
// sprites keep their order behind them: hidden ones and those outside the picture give the places (the affine values do not move).
// Windows: the columns get a window of their own (X1 = 248, X2 = 8: the DS window wraps) with sprites only and no colour effect.
// Only when the columns would show something.
// The visible sprites of st.oam to entries 6.. in their order (in place: down over the hidden ones, then up by 6), the rest hidden.
// The affine values (the upper half of each second word) stay. Returns the number of visible ones; over 122: no change that shows.
__attribute__((used, naked, noinline, section(".latez"), target("arm"))) static void oam_room0(void) { __asm__(".space 0x13c"); }
__attribute__((noinline, long_call, section(".twlz.text"), target("arm"), optimize("O2"))) static u32 oam_room(u32 all)
{
    u32 *d = st.oam, n = 0, l0 = 0x200, l1 = 0;
    __asm__ volatile(".reloc ., R_ARM_NONE, oam_room0");      // keeps the section of the old place in the file
    // T396: the last one kept: the same sprite again cannot be seen (a list never filled: 128 equal ones)
    for (const u32 *s = d, *e = d + 2 * all; s != e; s += 2) {
        u32 a = s[0], m = a & 0x300;
        if (m == 0x200) continue;                             // hidden
        if (m != 0x300 && ((a & 0xFF) - (160 + DY) <= 32 || ((a >> 16) & 0x1FF) - (240 + DX) <= 200)) continue;   // outside the picture (up to 64 x 64)
        if (a == l0 && (u16)s[1] == l1) continue;
        l0 = a; l1 = (u16)s[1];
        if (d != s) { d[0] = a; *(u16 *)&d[1] = (u16)s[1]; }
        d += 2; n++;
    }
    if (n > 122) { for (u32 *e = st.oam + 256; d != e; d += 2) *(u16 *)d = 0x0200; return n; }
    for (u32 *e = st.oam + 256 - 12; d < e; d += 2) *(u16 *)(d + 12) = 0x0200;
    for (d = st.oam + 2 * n; d != st.oam;) { d -= 2; d[12] = d[0]; *(u16 *)&d[13] = (u16)d[1]; }
    return n;
}
// T378: the changes inside the picture (gba_inpic.h) on the DS: the picture starts with the state of line 0 (sprites, tiles); the places are lines
// where the VCount interrupt switches the HBlank interrupt on, as for the palette bands, and both lists are one here.
#include "../../gbacore/gba_inpic.h"
#define MW_PL 162                                           // T392 (80)
typedef struct { u8 n, page, bg, line[MW_PL], band[MW_PL]; u16 a[MW_PL + 1], b[MW_PL + 1], s0, s1; u32 oam[256]; } mw_show;    // place 1..n: DS line, band, runs a..b - 1; s0..s1: tiles of line 0
static mw_show mw_sh[2] MW_BSS;                               // staged / shown (index as the line tables)
static u8 mw_ix[2] MW_BSS, mw_ent[6] MW_BSS; static u32 mw_used[4] MW_BSS;
#define MW_BOT 0xFF
MW_ARM static void mw_put(const mw_show *s, const mw_log *l, u32 a, u32 b)
{
    for (const mw_run *r = l->r + a, *e = l->r + b; r < e; r++) {
        vu32 *d = r->vram == 2 ? (vu32 *)0x05000000 + r->to : !r->vram ? (vu32 *)0x07000000 + r->to : r->to < 0x4000 ? (vu32 *)(0x06000000 + (s->page == 1 ? 0x20000 : 0)) + r->to : (vu32 *)0x06400000 + (r->to - 0x4000);
        const u32 *w = l->w + r->at;
        for (u32 n = r->n; n; n--) *d++ = *w++;
    }
}
static u8 mw_due MW_BSS;                                      // a place waits for its HBlank (edge_at)
static u32 mw_line(const mw_show *s, u32 at) { return at == MW_BOT ? 159 + DY : at ? s->line[at] : DY - 1u; }
MW_ARM static void mw_do(u32 at)
{
    if (!at) { REG_MASTER_BRIGHT = 0; return; }
    if (at == MW_BOT) { REG_MASTER_BRIGHT = (u16)((2 << 14) | 16); return; }
    const mw_show *s = &mw_sh[ln_shown];
    mw_put(s, &gba_mw[mw_ix[ln_shown]], s->a[at], s->b[at]);
    if (s->band[at]) { const band_t *b = &bd[ln_shown]; band_pal(b->pal[s->band[at]], b->m[s->band[at]]); }
}
// Place at is the next one. The line match interrupt comes only when the match begins, so not for the line after one that matched: neighbours go
// from HBlank to HBlank. A place whose line has passed (the interrupt was late) is done at once, else all later ones would be lost.
MW_ARM static void mw_arm(u32 at)
{
    const mw_show *s = &mw_sh[ln_shown];
    for (;;) {
        u32 line = REG_VCOUNT, hb = REG_DISPSTAT & 2, me = mw_line(s, at);
        if (me < line || (me == line && hb)) {
            vcount_bad++; mw_do(at); at = at == MW_BOT ? 0 : at < s->n ? at + 1 : MW_BOT;
            if (at) continue;
            mw_due = 0; vc_at = 0; REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x002F) | (DY - 1) << 8); return;
        }
        vc_at = (u8)at;
        if (me == line + (hb ? 1 : 0)) { mw_due = 1; REG_DISPSTAT |= 0x10; return; }     // the next HBlank is the one of this place
        mw_due = 0; REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x002F) | me << 8);
        if (REG_VCOUNT < me) return;
    }
}
MW_ARM static void mw_edge(void)                              // HBlank IRQ
{
    if (!(ln_sh_c & 8)) { edge_irq(); return; }
    if (!mw_due) { REG_DISPSTAT &= (u16)~0x10; return; }
    u32 at = vc_at, nx = at == MW_BOT ? 0 : at < mw_sh[ln_shown].n ? at + 1u : MW_BOT;
    mw_do(at);
    if (nx) mw_arm(nx); else { mw_due = 0; vc_at = 0; REG_DISPSTAT = (u16)((REG_DISPSTAT & 0x002F) | (DY - 1) << 8); }
}
MW_ARM static void mw_vc(void)                                // VCount IRQ
{
    if (!(ln_sh_c & 8)) { vcount_irq(); return; }
    vcount_n++; mw_arm(vc_at);
}
MW_ARM static void mw_vbl(void)                               // VBlank: the picture starts (again) with the state of line 0
{
    const mw_show *s = &mw_sh[ln_shown]; mw_due = 0;
    vu32 *d = (vu32 *)0x07000000;
    for (u32 i = 0; i < 256; i++) d[i] = s->oam[i];
    mw_put(s, &gba_mw[mw_ix[ln_shown]], s->s0, s->s1);
}
static inline void mw_conv(u32 *d, const u32 *s)              // as stage_tiles
{
    u32 a0 = s[0] & 0xFFFF, a1 = s[0] >> 16;
    if ((a0 & 0x0C00) == 0x0C00) a0 = 0x0200;
    d[0] = (a0 & 0xFF00) | ((a0 + DY) & 0xFF) | (((a1 & 0xFE00) | ((a1 + DX) & 0x1FF)) << 16); d[1] = s[1];
}
MW_CODE static bool mw_stage(gba_t *g, int pg)
{
    mw_log *l = gba_mw_end(g);
    if (!l) return false;
    if (gba_mw_new) { gba_mw_new = 0; mw_ix[0] = 0; mw_ix[1] = 1; irqSet(IRQ_VCOUNT, mw_vc); irqSet(IRQ_HBLANK, mw_edge); }   // the first list of this game
    u32 n = l->n, sb = ln_stage, k = 0; bool tiles = (io16(g, 0) & 7) < 3 && pg >= 0; mw_show *s = &mw_sh[sb]; const band_t *b = &bd[sb];
    s->s0 = (u16)n;
    if (tiles) for (u32 i = 0; i < n; i++) if (l->r[i].vram == 1 && !gba_mw_add(l, 255, 1, l->r[i].to, l->r[i].n, gba_mw_start(l->r[i].to))) return false;
    if (!gba_mw_pal0(l)) return false;                       // T392
    s->s1 = (u16)l->n; s->page = (u8)pg; s->bg = 0;
    mw_used[0] = mw_used[1] = mw_used[2] = mw_used[3] = 0;
    for (u32 i = 0; i < l->n; i++) {
        mw_run *r = &l->r[i]; u32 *w = l->w + r->at;
        if (r->vram == 2) { if (!r->to) s->bg = 1; if (i >= n) for (u32 j = 0; j < r->n; j++) st.pal[r->to + j] = w[j]; continue; }
        if (r->vram) {
            if (!tiles) { r->n = 0; continue; }
            if (i < n) continue;
            u32 bl = r->to >> 8; vu32 *d = r->to < 0x4000 ? (vu32 *)(0x06000000 + (pg == 1 ? 0x20000 : 0)) + r->to : (vu32 *)(pg == 1 ? 0x06890000 : 0x06420000) + (r->to - 0x4000);
            for (u32 j = 0; j < r->n; j++) d[j] = w[j];       // the page that is shown next: the tiles of line 0
            vf_stale[pg][bl >> 5] |= 1u << (bl & 31);          // and the block again when this page is written the next time
            continue;
        }
        for (u32 j = 0; j < r->n; j += 2) { u32 t = r->to + j; mw_conv(w + j, w + j); mw_conv(st.oam + t, gba_mw_s + t); mw_used[t >> 6] |= 1u << (t >> 1 & 31); }
    }
    for (u32 i = 0, j = 1; i < n || j <= b->n;) {             // the places: both lists in the order of the lines
        u32 li = i < n ? l->r[i].line + DY : 999, lj = j <= b->n ? DY - 1u + b->line[j] : 999, at = li < lj ? li : lj;
        if (at >= 159 + DY || k + 1 == MW_PL) break;
        k++; s->line[k] = (u8)at; s->band[k] = 0; s->a[k] = (u16)i;
        while (i < n && l->r[i].line + DY == at) i++;
        s->b[k] = (u16)i;
        if (lj == at) s->band[k] = (u8)j++;
    }
    s->n = (u8)k;
    u8 t = mw_ix[sb]; mw_ix[sb] = gba_mw_w; gba_mw_w = t;
    ln_st_c |= 8;
    return true;
}
static inline __attribute__((always_inline)) bool mw_out(u32 a) { u32 m = a & 0x300; return m == 0x200 || (m != 0x300 && ((a & 0xFF) - (160 + DY) <= 32 || ((a >> 16) & 0x1FF) - (240 + DX) <= 200)); }      // T398: hidden or outside the picture, as in oam_room
MW_CODE static bool mw_room(void)                             // six sprites for the black columns: hidden ones that do not change
{
    u32 k = 0;
    for (u32 i = 0; i < 128 && k < 6; i++) if (mw_out(st.oam[2 * i]) && !(mw_used[i >> 5] >> (i & 31) & 1)) mw_ent[k++] = (u8)i;
    return k == 6;
}
__attribute__((used, naked, noinline, section(".latez"), target("thumb"))) static void cover_room(void) { __asm__(".space 808"); }   // the place of side_cover and stage_end
// T396: the rows of the side layer: the end of bank A (0x0603C000: no tile number reaches it). row 0: black, see-through, black; row 1 with white (forced blank)
#define SB_ROWS ((vu32 *)0x0603C000)
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static void side_layer(u32 row)
{
    vu32 *z = SB_ROWS;
    if (z[0] != 0x00008000u || z[79] != 0x8000FFFFu) for (u32 i = 0; i < 16; i++) {
        z[i] = i == 0 ? 0x00008000u : i == 15 ? 0x80000000u : 0; z[64 + i] = i == 0 ? 0xFFFF8000u : i == 15 ? 0x8000FFFFu : 0xFFFFFFFFu;
    }
    SR(0x0E, BG_BMP16_128x128 | BG_BMP_BASE(15));             // BG3CNT, priority 0
    SR(0x30, 0x20); SR(0x32, 0); SR(0x34, 0); SR(0x36, 0); SR(0x38, 0); SR(0x3A, 0); SR(0x3C, row << 8); SR(0x3E, 0);
}
static inline __attribute__((always_inline)) bool side_rows(u32 a, u32 b)                          // are registers a .. b - 1 in the tables per line?
{
    for (u32 k = 0; k < 2; k++) if (ln_st_w[k] && ln_st_lo[k] < b && a < ln_st_lo[k] + 4u * ln_st_w[k]) return true;
    return false;
}
__attribute__((noinline, long_call, section(".twlz.text"), target("arm"), optimize("O2"))) static void side_tab(u32 ph)      // T400: background 3 in the tables per line
{
    for (u32 k = 0; k < 2; k++) {
        u32 w = ln_st_w[k], lo = ln_st_lo[k]; if (!w) continue;
        u16 *b = (u16 *)(k ? (void *)ln_tb[ph] : (void *)ln_ta[ph]); bool ch = false;
        for (u32 f = 0x0E; f < 0x40; f = f == 0x0E ? 0x30 : f + 2) {
            if (f < lo || f >= lo + 4 * w) continue;
            u16 *c = b + (f - lo) / 2, v = st.io[(f - 8) / 2]; u32 d = 0;
            for (u32 r = 0; r < LN_ROWS; r++, c += 2 * w) { d |= *c ^ v; *c = v; }
            if (d) ch = true;
        }
        if (ch) DC_FlushRange(b, LN_ROWS * 4 * w);
    }
}
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static void side_cover(gba_t *g, int pg)
{
    u32 dc = io16(g, 0), sb = ln_stage, ph = ln_ph[sb], on = 0;
    if (!st.full) return;
    if (dc & 0x80) {                                          // T396: the picture is off: white, but black at the sides
        if (ln_st_c & 2) return;
        side_layer(1); SR(0x50, 0); ln_st_w[0] = ln_st_w[1] = 0;
        st.dispcnt = (st.dispcnt & ~0xFFFFu) | 0x800 | 5; return;
    }
    bool win = dc & 0xE000;
    if (!((st.pal[0] & 0x7FFF) || (io16(g, 0x50) >> 5 & 7) == 5 || (ln_st_c & 1) || ((ln_st_c & 4) && !ln_tp_lo[sb]) || bd[sb].n || ((ln_st_c & 8) && mw_sh[sb].bg) || (win && (io16(g, 0x4A) & (dc >> 8) & 0x1F)))) return;
    bool two = (dc & 0x6000) == 0x6000; u32 wx = io16(g, 0x4A) & 0x3F;                          // T398: both windows in use: the sides follow WINOUT
    u32 md = dc & 7; bool bg = (md == 1 || (md >= 3 && md <= 5) || !(dc & 0x800)) && !(ln_st_c & 2);      // T396, T400
    bool cov = false;                                         // T399
    if (two && !side_rows(0x40, 0x4C)) for (u32 k = 0; k < 2; k++) { u32 h = io16(g, 0x40 + 2 * k), v = io16(g, 0x44 + 2 * k); if (!(h >> 8) && (h & 255) >= 240 && !(v >> 8) && (v & 255) >= 160) cov = true; }
    if (two && (cov || (wx & 0x10))) bg = false;
    else if (two) { bg = bg && !side_rows(0x4A, 0x4C); for (u32 b = 0; b < 3; b++) if ((dc >> 8 & wx) >> b & 1 && !(io16(g, 8 + 2 * b) & 3)) bg = false; if (!bg) return; }
    if (bg) { side_layer(0); st.dispcnt = (st.dispcnt & ~7u) | (md == 0 ? 3 : md < 3 ? 4 : 5); goto window; }
    vu32 *z = (vu32 *)((pg ? 0x06400000 : 0x06420000) + SIDE_PIX);   // bank B now (page 0 or 1 on screen; st_busy: no change here)
    if (z[0] != 0x80008000u || z[1023] != 0x80008000u) for (u32 i = 0; i < 1024; i++) z[i] = 0x80008000u;   // first use in this game
    bool mw = ln_st_c & 8;                                    // T378
    if (mw ? !mw_room() : oam_room((dc & 0x1000) || (ln_st_c & 2) ? 128 : 0) > 122) return;
    u32 *o = st.oam;
    for (u32 i = 0; i < 6; i++) {                             // 32 x 64, bitmap, priority 0, opaque
        u32 y = i % 3 == 2 ? 112 : DY + 64 * (i % 3), x = i < 3 ? 512 - 24 : 240 + DX;
        u32 q = 2 * (mw ? mw_ent[i] : i);
        o[q] = y | 0x0C00 | 0x8000 | (x | 0xC000) << 16;
        *(u16 *)&o[q + 1] = (u16)(0xF000 | (SIDE_PIX + (pg == 1 ? 0x20000 : 0)) >> 8);
    }
    window:;
    if (bg && (ln_st_w[0] | ln_st_w[1])) side_tab(ph);        // T400
    u32 cv = bg ? 0x08 : 0x10, e = 0x42, wm = 0x00FF, wv = cv << 8, wo = bg ? 0x3F : 0x10;      // window 1 for the columns; WININ
    if (two || (!win && !bg)) e = 0;
    else if (dc & 0x4000) { e = 0x40; wm = 0xFF00; wv = cv; on = 0x2000; }
    else on = 0x4000;
    if (e) { SR(e, 248 << 8 | 8); SR(e + 4, 192); SR(0x48, (st.io[0x20] & wm) | wv); }
    if (!win) SR(0x4A, wo); else if (two && bg) SR(0x4A, st.io[0x21] | 8); else if (cov) SR(0x4A, 0x10);
    if (bg) on |= 0x800; else on |= 0x40 | (1u << 22);        // bitmap sprites: 1D, steps of 256 bytes
    if (bg) ;
    else if (!(ln_st_c & 2)) on |= 0x1000;
    else {
        u16 *td = ln_td[ph];
        if ((td[LN_ROWS - 1] & on & 0xFFFF) != (on & 0xFFFF)) {
            for (u32 r = 0; r < LN_ROWS; r++) td[r] |= (u16)on;
            DC_FlushRange(td, sizeof(ln_td[0]));
        }
    }
    st.dispcnt |= on;
    u32 w = ln_st_w[1], lo = ln_st_lo[1];                     // the same for the per-line rows that hold window registers
    if (!w) return;
    u16 *b = (u16 *)ln_tb[ph]; bool ch = false;
    for (u32 q = 0; q < 4; q++) {
        if (q == 3 ? win : !e) continue;                      // q 3: WINOUT when the game has no window
        u32 f = q == 0 ? e : q == 1 ? e + 4 : q == 2 ? 0x48 : 0x4A, m = q == 2 ? wm : 0, v = q == 0 ? 248 << 8 | 8 : q == 1 ? 192 : q == 2 ? wv : wo;
        if (f < lo || f >= lo + 4 * w) continue;
        u16 *c = b + (f - lo) / 2;
        if ((c[2 * w * (LN_ROWS - 1)] & (u16)~m) == v) continue;   // these rows have it (tables are used again)
        for (u32 r = 0; r < LN_ROWS; r++, c += 2 * w) *c = (u16)((*c & m) | v);
        ch = true;
    }
    if (ch) DC_FlushRange(b, LN_ROWS * 4 * w);
}
__attribute__((noinline, long_call, section(".twlz.text"))) static void stage_end(gba_t *g, int pg)
{
    extern u32 gba_pw, gba_pw_new; if (gba_pw | gba_pw_new) ln_pal(g);   // T153
    bool mw = (gba_pw & MW_ON) && mw_stage(g, pg);             // T378
    side_cover(g, pg);
    if (mw) memcpy(mw_sh[ln_stage].oam, st.oam, 1024);
}
GBA_NWS(gbav_present) void gbav_present(gba_t *g)
{
    u16 dc = io16(g, 0);
    u32 mode = dc & 7;
#ifdef GBAV_FLK
    fl_pres++;
    if (st_ready) fl_drop++;                                  // the stage before was never shown
    u32 fl_vc0 = REG_VCOUNT;
    if (fl_vc0 < 192) {                                       // a risk, not proof of a tear (Astra #825)
        u32 kb = (u32)__builtin_popcount(g->vram_dirty[0]) + (u32)__builtin_popcount(g->vram_dirty[1]);
        u32 ko = (u32)__builtin_popcount(g->vram_dirty[2]);
        fl_scan++; fl_kb_bg += kb; fl_kb_obj += ko;
        if (kb) fl_n_bg++;
        if (ko) fl_n_obj++;
    }
#endif
    int pg = -1;
    if (vf_on) { st_busy = true; __asm__ volatile("" ::: "memory"); pg = vf_shown ^ 1; }   // VFLIP: busy first (barrier before the vf_shown read), so the IRQ cannot show a half-written page
    copy_vram(g, mode >= 3 && mode <= 5 && !gbav_soft, pg);
#ifdef GBAV_FLK
    if (REG_VCOUNT < 192 || (fl_vc0 < 192 && REG_VCOUNT < fl_vc0)) fl_scan_end++;   // the copy ended in (or wrapped through) the visible lines
#endif                   // also in bitmap modes (sprites)
    st_busy = true;                                           // the IRQ skips a half-written stage
    memset(st.io, 0, sizeof(st.io));
    if (mode >= 3 && gbav_soft) { stage_bitmap(g); gba_lnlog_n = 0; ln_st_w[0] = ln_st_w[1] = 0; ln_st_c = 0; }
    else if (mode >= 3 && mode <= 5) { stage_bitmap_hw(g, dc, mode); if (gbav_lnold) ln_build_old(g, dc, mode); else ln_build(g, dc, mode); }
    else if (mode >= 3) { stage_bitmap(g); gba_lnlog_n = 0; ln_st_w[0] = ln_st_w[1] = 0; ln_st_c = 0; }   // modes 6, 7: invalid
    else { stage_tiles(g, dc, mode); if (gbav_lnold) ln_build_old(g, dc, mode); else ln_build(g, dc, mode); }
    bd[ln_stage].n = 0;
    stage_end(g, pg);                                         // T250
    __asm__ volatile("b 1f\n .space 20\n1:");             // the code behind keeps its place
    st.page = (s8)pg;
    if (pg == 1 && mode < 3) st.dispcnt |= (2u << 24) | (2u << 27);   // tile modes: BG char/screen base + 128 KB (T172)
    st_ready = true;
    st_busy = false;
}
GBA_NWS(gbav_present) __attribute__((used, naked)) static void present_room(void) { __asm__ volatile(".space 576"); }   // T372: the bitmap part is cold code now; the code behind keeps its place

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

// SHOTS AUTO (batch, 2026-12-21): capture the last frame at the end of the run,
// before gbav_stop switches off the per-line DMA (a shot after the stop shows
// a flat picture in per-line games: Beckham, Mario Kart). Only the capture
// happens here; main.c writes the file after the batch row (v148m: a hang in
// the SD write must not lose the row). The pixels wait in VRAM bank C (LCD; the
// sub screen shows them until gbav_shot_put restores it from shot_save).
static bool shot_held;
GBA_COLD int gbav_shot_grab(void)
{
    for (int i = 0; i < 4 && st_ready; i++) swiWaitForVBlank();
    if (st_ready) return -1;                            // the staged frame was not shown
    if (!shot_save) return -2;                          // gbav_shot_prep had no memory
    vramSetBankC(VRAM_C_LCD);
    memcpy(shot_save, (const void *)0x06840000, 0x18000);
    REG_DISPCAPCNT = (1u << 31) | (3u << 20) | (2u << 16);   // enable, 256x192, bank C, source A = 2D
    for (int i = 0; i < 3 && (REG_DISPCAPCNT & (1u << 31)); i++) swiWaitForVBlank();
    while (REG_DISPCAPCNT & (1u << 31)) swiWaitForVBlank();
    shot_held = true;
    return 1;
}
// Write a grabbed frame (false: none grabbed; the caller takes a normal shot).
GBA_COLD bool gbav_shot_put(const char *path)
{
    if (!shot_held) return false;
    shot_held = false;
    const u16 *px = (const u16 *)0x06840000;
    FILE *f = fopen(path, "wb");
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
    memcpy((void *)0x06840000, shot_save, 0x18000);
    vramSetBankC(VRAM_C_SUB_BG);
    return ok;
}

// Live shot (DEV SHOTS f, 2026-12-20): inside the frame callback, after
// gbav_present. Wait until vblank_irq applied the staged frame (st_ready
// clear; VBlank IRQ and per-line DMA still on), then capture the next frame.
GBA_COLD bool gbav_shot(const char *path);
// T79: in the fixed .late9x slot of this file (screenshots only), so the fixed cold area has room for xl_dma_go.
__attribute__((section(".late9x"), noinline)) bool gbav_shot_live(const char *path)
{
    for (int i = 0; i < 4 && st_ready; i++) swiWaitForVBlank();
    bool ok = !st_ready && gbav_shot(path);
    TRAPLOG("GBA_SHOT_LIVE", "path=%s st_ready=%d ok=%d", path, (int)st_ready, ok);
    return ok;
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

#ifdef __NDS__
// T81 (Astra #1562, from astra_t63/firstgen2.py): the infrequent FIQ bank copy of gba_set_mode outside
// the ITCM dispatcher (no GBA game in the library sets FIQ mode): ITCM room for the stub area. Here:
// NWRAM is full, this file's fixed .late9x slot has room, and ITCM reaches it with a plain BL.
// Called before g->cpsr changes: old mode = g->cpsr, new mode = mode (bank 1 = FIQ).
__attribute__((section(".late9x"), noinline, used, target("arm"))) void gba_fiq_bank_copy(gba_t *g, u32 mode)
{
    bool of = (g->cpsr & 0x1F) == 0x11, nf = (mode & 0x1F) == 0x11;
    for (int i = 0; i < 5; i++) {
        if (of) { g->fiq_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->usr_r8_12[i]; }
        if (nf) { g->usr_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->fiq_r8_12[i]; }
    }
}
// Entry from gba_set_mode (r0 = g, r1 = mode): all caller-saved registers kept.
__attribute__((section(".late9x"), naked, used, target("arm"))) void gba_fiq_bank_call(void)
{
    __asm__ volatile("push {r0-r3, r12, lr}\n\tbl gba_fiq_bank_copy\n\tpop {r0-r3, r12, pc}");
}
#endif

#ifdef __NDS__
#ifdef ODSI_DEV
u32 gba_xlvbyte_off;   // A/B XLVBYTEOFF: VRAM byte stores through odsi_xl_io (before T84)
#endif
// T84: a native VRAM byte store (STRB rt, [r11], from odsi_xl_dma's first decline), the effects of
// xl_io_do + gba_write8 for it: the byte into both halves below the OBJ tiles (DISPCNT mode >= 3:
// 0x14000, else 0x10000), nothing above; vram_dirty; mem_writes + 2 (xl_io_do, gba_write8); cost
// tn16[6]. Declined (0: odsi_xl_io as before): prefetch (pf_c), a lazy HBlank DMA (gba_xl_io_hbl),
// an event due in the pending cycles (xl_pending), DEV knobs. Here: the fixed .nwtail slot of this file.
#ifdef ODSI_DEV   // T87: release builds: xl_vbyte_vram (asm) in its place
__attribute__((section(".nwtail"), noinline, used, target("arm"), optimize("O2")))
u32 xl_vbyte_c(gba_t *g, u32 a, u32 v, u32 r10)
{
#ifdef ODSI_DEV
    extern u32 gba_xlnoio, gba_xlvbyte_off;
    if (gba_xlnoio || gba_xlvbyte_off || g->xvj_ptr) return 0;
#endif
    if (g->pf_live || g->hbl_lazy) return 0;
    u32 p = XL_CNT(r10) + g->tick_pending + g->ins_pending + g->xl_used;
    if (p >= g->next_event) return 0;
    u32 d = g->tn16[6];
    if (!d) return 0;
    g->mem_writes += 2;
    u32 o = a & 0x1FFFF;
    if (o >= 0x18000) o -= 0x8000;
    o &= ~1u;
    if (o < ((*(const u16 *)&g->io[0] & 7) >= 3 ? 0x14000u : 0x10000u)) {
        g->vram[o] = (u8)v; g->vram[o + 1] = (u8)v;
        g->vram_dirty[o >> 15] |= 1u << ((o >> 10) & 31);
    }
    return d;
}
#endif
#ifndef ODSI_DEV
// T87: the VRAM byte store in asm (release builds; DEV keeps xl_vbyte_c: knobs, checkers): xl_vbyte_c's
// checks and effects without its call frame (Doom 2: 2.4 M per run, 14 % of its time in xl_vbyte +
// xl_vbyte_c). From xl_vbyte (r0 free; stack: CPSR, r0 from the stub; r11 = address, r12 = g, r10 = counts,
// lr = the miss word). Exactly xl_vbyte_c's size (0x114): xl_io4_c and xl_vbyte keep their T86 addresses.
_Static_assert(offsetof(gba_t, pf_live) == 0x87 && offsetof(gba_t, hbl_lazy) == 0x16BB && offsetof(gba_t, tick_pending) == 0x16A4 &&
               offsetof(gba_t, ins_pending) == 0x16B0 && offsetof(gba_t, xl_used) == 0xB4 && offsetof(gba_t, next_event) == 0x16A8 &&
               offsetof(gba_t, tn16) == 0x44 && offsetof(gba_t, mem_writes) == 0xF8 && offsetof(gba_t, io) == 0x9A4 &&
               offsetof(gba_t, vram) == 0x11A4 && offsetof(gba_t, vram_dirty) == 0x15C8, "xl_vbyte_vram (T87) offsets");
__attribute__((section(".nwtail"), naked, used, target("arm"))) void xl_vbyte_vram(void)
{
    __asm__ volatile(
        "1:  push    {r1-r9}\n"
        "    ldr     r1, [lr, #4]\n"            // the block's store
        "    eor     r3, r1, #0xE5000000\n"
        "    eor     r3, r3, #0x00CB0000\n"
        "    bics    r3, r3, #0xF000\n"         // strb rt, [r11]
        "    bne     8f\n"
        "    ldrb    r2, [r12, #0x87]\n"        // pf_live
        "    add     r3, r12, #0x1600\n"
        "    ldrb    r0, [r3, #0xbb]\n"         // hbl_lazy
        "    orrs    r0, r0, r2\n"
        "    bne     8f\n"
        "    ldr     r0, [r3, #0xa4]\n"         // tick_pending
        "    ldr     r2, [r3, #0xb0]\n"         // ins_pending
        "    add     r0, r0, r2\n"
        "    ldr     r2, [r12, #0xb4]\n"        // xl_used
        "    add     r0, r0, r2\n"
        "    mov     r2, r10, lsl #16\n"
        "    add     r0, r0, r2, lsr #16\n"
        "    add     r0, r0, r10, asr #16\n"
        "    ldr     r2, [r3, #0xa8]\n"         // next_event
        "    cmp     r0, r2\n"
        "    bhs     8f\n"                      // an event due in the cycles not yet ticked
        "    ldrb    r2, [r12, #0x4a]\n"        // tn16[6]: the cost (0: declined, as xl_vbyte_c)
        "    cmp     r2, #0\n"
        "    beq     8f\n"
        "    and     r3, r1, #0xF000\n"
        "    movs    r3, r3, lsr #12\n"         // rt -> r0
        "    subne   r3, r3, #1\n"
        "    ldrne   r0, [sp, r3, lsl #2]\n"    // r1-r9: pushed
        "    ldreq   r0, [sp, #40]\n"           // rt 0: the stub's saved r0
        "    cmp     r3, #8\n"
        "    bhi     8f\n"                      // as xl_io_do: rt > 9 not here
        "2:  add     r10, r10, r2, lsl #16\n"
        "    ldr     r2, [r12, #0xf8]\n"        // mem_writes + 2 (xl_io_do, gba_write8)
        "    add     r2, r2, #2\n"
        "    str     r2, [r12, #0xf8]\n"
        "    mov     r1, r11, lsl #15\n"
        "    mov     r1, r1, lsr #15\n"         // o = a & 0x1FFFF
        "    cmp     r1, #0x18000\n"
        "    subhs   r1, r1, #0x8000\n"         // mirror of 0x10000-0x17FFF
        "    bic     r1, r1, #1\n"
        "    add     r2, r12, #0x900\n"
        "    ldrh    r2, [r2, #0xa4]\n"         // DISPCNT
        "    and     r2, r2, #7\n"
        "    cmp     r2, #3\n"
        "    movhs   r2, #0x14000\n"
        "    movlo   r2, #0x10000\n"
        "    cmp     r1, r2\n"
        "    bhs     3f\n"                      // OBJ tiles: byte stores ignored
        "    and     r0, r0, #0xFF\n"
        "    orr     r0, r0, r0, lsl #8\n"      // the byte into both halves
        "    add     r2, r12, #0x1100\n"
        "    ldr     r2, [r2, #0xa4]\n"         // g->vram
        "    strh    r0, [r2, r1]\n"
        "    mov     r0, r1, lsr #15\n"
        "    add     r2, r12, r0, lsl #2\n"
        "    add     r2, r2, #0x1500\n"
        "    ldr     r3, [r2, #0xc8]\n"         // vram_dirty[o >> 15]
        "    mov     r0, r1, lsr #10\n"
        "    and     r0, r0, #31\n"
        "    mov     r1, #1\n"
        "    orr     r3, r3, r1, lsl r0\n"
        "    str     r3, [r2, #0xc8]\n"
        "3:  b       xl_vb_hit9\n"             // hit (tail at xl_vbyte's end)
        "8:  b       xl_vb_decl9\n"            // odsi_xl_io (tail at xl_vbyte's end)
        "9:  .space  0x114 - (9b - 1b)\n");
}
#endif
// T86: a native store to a display register (STRH / STR rt, [r11] at 0x04000008-0x04000055: BG control,
// scroll, affine, window, mosaic, blend; from xl_vbyte's region-4 branch): what xl_io_do's plain-store
// path (mem_writes + 1, gba_write16/32: sync, io_write16 per half) leaves, without the sync, brk and
// next-event pass (as xl_io_do's IE/IF/IME store): no event is due in the cycles not yet ticked, these
// registers are no event input (io_write16: ev_ok untouched), io_notify does nothing for them. Per half:
// epoch + 1, the per-line log entry (frontend) with the line the old route's sync would leave (vcount:
// no HBlank start or line end in tick_pending + ins_pending, gba_fold), then the store. Declined (0: odsi_xl_io as before): an
// event due, a lazy HBlank DMA (its line could log first in the old route's sync), DEV knobs.
// Mid-frame raster stores: Sword of Mana 240 k, Colin McRae 190 k, Frogger 137 k, Prehistorik 134 k per run
// at ~105 BUS ticks each through gba_xl_io (sync + next event).
#ifdef ODSI_DEV
u32 gba_xlraster_off, gba_xlraster_chk, gba_rs_n[8];   // XLRASTEROFF; XLRASTERCHK: n, chk, bad_io, bad_log, epoch_diff, logs, declined
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlraster_chk 0
#endif
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlraster_off 0
#endif
#endif
__attribute__((section(".nwtail"), noinline, used, target("arm"), optimize("Os")))
u32 xl_io4_c(gba_t *g, u32 ta, u32 val, u32 r10)
{
#ifdef ODSI_DEV
    extern u32 gba_xlnoio, gba_xlnoiox;
    if (gba_xlnoio || gba_xlnoiox || gba_xlraster_off || g->xvj_ptr) return 0;
#endif
    u32 size = (ta >> 31) ? 4 : 2, a = ta & 0x7FFFFFFFu, off = a & 0x00FFFFFFu;
    if (off < 0x08 || off + size > 0x56 || (a & (size - 1))) return 0;
    if (g->hbl_lazy) return 0;
    u32 p = XL_CNT(r10) + g->tick_pending + g->ins_pending + g->xl_used;
    if (p >= g->next_event) return 0;
    u32 d = size == 4 ? g->tn32[4] : g->tn16[4];
    if (!d) return 0;
    // T217: the line of this store: g->vcount is the line of the last sync, the native code can be many lines further (quiet lines are
    // no events). It was logged with g->vcount: splits at the wrong line, moving with the block layout (28 of 410 games in 100
    // frames, F-24 Stealth Fighter, Army Men; found with the interpreter's line tables: lnint.py). A new frame in between: the interpreter (the start values are noted at line 0).
    // T220: two lines or more: the interpreter does it, and its sync brings g->vcount to now, so that the next stores take rs_sth again (Rayman 10th
    // Anniversary writes the fade value 4,000 times per frame: all came here, 1.33 -> 2.12 M cycles per frame).
    u32 lc = g->line_cycle + p, vl = g->vcount;
    if (lc >= 1232u) { lc -= 1232u; vl++; }
    if (lc >= 1232u || vl == 228) return 0;
    bool lg = gba_lnlog && vl < 160;
    vl -= lc < 512u;                                             // T374 (vl: only for the log from here on; line 0: mark 255)
#ifdef ODSI_DEV
    if (gba_xlraster_chk) {     // A (predicted) vs B (the old route: mem_writes + 1, gba_write16/32, sync included); B continues
        u32 lg[4], nl = 0, ev[2], e0 = g->epoch, n0 = gba_lnlog_n, w0 = g->mem_writes;
        for (u32 k = 0; k < size / 2; k++) {
            u32 o = off + 2 * k, h = (u16)(val >> (16 * k));
            ev[k] = h;
            u32 od = *(const u16 *)&g->io[o];
            if ((o >= 0x10 || h != od) && gba_lnlog && vl < 160 && n0 + nl + 2 <= gba_lnlog_max) {
                lg[nl++] = vl << 24 | o << 16 | h; (void)od;
            }
        }
        gba_rs_n[0]++; gba_rs_n[1]++;
        g->mem_writes++;
        if (size == 4) gba_write32(g, a, val); else gba_write16(g, a, (u16)val);
        bool bad = g->mem_writes - w0 != 2;
        for (u32 k = 0; k < size / 2; k++) if (*(const u16 *)&g->io[off + 2 * k] != ev[k]) bad = true;
        if (bad) gba_rs_n[2]++;
        if (gba_lnlog_n - n0 != nl) gba_rs_n[3]++;
        else for (u32 i = 0; i < nl; i++) if (gba_lnlog[n0 + i] != lg[i]) { gba_rs_n[3]++; break; }
        if (g->epoch - e0 != size / 2) gba_rs_n[4]++;
        gba_rs_n[5] += nl;
        if (g->pf_live) { u32 k = g->pf_c + d; g->pf_c = (u8)(k > g->pf_cap0 ? g->pf_cap0 : k); }
        return d;
    }
    gba_rs_n[0]++;
#endif
    g->mem_writes += 2;
    for (u32 k = 0; k < size / 2; k++) {
        u32 o = off + 2 * k, h = (u16)(val >> (16 * k));
        u16 old = *(const u16 *)&g->io[o];
        g->epoch++;
        // o >= 0x10: io_write16_core's log (LNLOG_OK_IO); 0x08-0x0F: io_write16_ctl's (T70j: BGxCNT, after
        // the store, only a change)
        if ((h != old || o - 0x28u < 0x18u) && lg && gba_lnlog_n + 2 <= gba_lnlog_max) {   // T138
            gba_lnlog[gba_lnlog_n++] = vl << 24 | o << 16 | h;       // T211
        }
        *(u16 *)&g->io[o] = (u16)h;
    }
    if (g->pf_live) { u32 k = g->pf_c + d; g->pf_c = (u8)(k > g->pf_cap0 ? g->pf_cap0 : k); }
    return d;
}
__attribute__((naked, used, noinline, section(".nwtail"), target("arm"))) static void xl_io4_fill(void) { __asm__(".space 20"); }   // T220: xl_vbyte keeps its address
// Entry (odsi_xl_dma: r0 free; stack: CPSR, r0 from the stub; r11 = address, r12 = g, r10 = counts,
// lr = the miss word, the block's store at lr + 4). Hit: r11 = xl_sink, cost into r10, return to lr + 4.
__attribute__((section(".nwtail"), naked, used, target("arm"))) void xl_vbyte(void)
{
    __asm__ volatile(
        "    mov     r0, r11, lsr #24\n"
        "    cmp     r0, #6\n"
#ifdef ODSI_DEV
        "    bne     4f\n"                      // T86: region 4 below
        "    push    {r1-r3, r12, lr}\n"
        "    ldr     r1, [lr, #4]\n"            // the block's store
        "    bic     r3, r1, #0xF000\n"
        "    ldr     r2, =0xE5CB0000\n"         // strb rt, [r11]
        "    cmp     r3, r2\n"
        "    bne     .Lvb_decl\n"
        "    and     r3, r1, #0xF000\n"
        "    movs    r3, r3, lsr #12\n"         // rt
        "    ldreq   r2, [sp, #24]\n"           // rt 0: the stub's saved r0
        "    beq     2f\n"
        "    cmp     r3, #9\n"
        "    bhi     .Lvb_decl\n"                      // as xl_io_do: rt > 9 not here
        "    cmp     r3, #3\n"
        "    addls   r2, sp, r3, lsl #2\n"
        "    ldrls   r2, [r2, #-4]\n"           // r1-r3: pushed
        "    bls     2f\n"
        "    sub     r3, r3, #4\n"
        "    add     pc, pc, r3, lsl #3\n"
        "    nop\n"
        "    mov     r2, r4\n    b       2f\n"
        "    mov     r2, r5\n    b       2f\n"
        "    mov     r2, r6\n    b       2f\n"
        "    mov     r2, r7\n    b       2f\n"
        "    mov     r2, r8\n    b       2f\n"
        "    mov     r2, r9\n"
        "2:  mov     r0, r12\n"
        "    mov     r1, r11\n"
        "    mov     r3, r10\n"
        "    bl      xl_vbyte_c\n"
        "    b       .Lvb_res\n"
#else
        "    beq     xl_vbyte_vram\n"            // T87: VRAM byte stores in asm (above); region 4: next
#endif
        "4:  sub     r0, r11, #0x04000000\n"   // T86: display register stores (STRH / STR, rt <= 9)
        "    sub     r0, r0, #8\n"
        "    cmp     r0, #0x4E\n"
        "    bhs     .Lvb_oth\n"                // not 0x04000008-0x04000055 (T88: DISPSTAT there)
        "    push    {r1-r3, r12, lr}\n"
        "    ldr     r1, [lr, #4]\n"
        "    bic     r3, r1, #0xF000\n"
        "    ldr     r2, =0xE1CB00B0\n"
        "    cmp     r3, r2\n"
        "    moveq   r0, r11\n"
        "    beq     6f\n"
        "    ldr     r2, =0xE58B0000\n"
        "    cmp     r3, r2\n"
        "    bne     .Lvb_decl\n"
        "    orr     r0, r11, #0x80000000\n"
        "6:  and     r3, r1, #0xF000\n"   // rt (as above)
        "    movs    r3, r3, lsr #12\n"
        "    ldreq   r2, [sp, #24]\n"
        "    beq     7f\n"
        "    cmp     r3, #9\n"
        "    bhi     .Lvb_decl\n"
        "    cmp     r3, #3\n"
        "    addls   r2, sp, r3, lsl #2\n"
        "    ldrls   r2, [r2, #-4]\n"
        "    bls     7f\n"
        "    sub     r3, r3, #4\n"
        "    add     pc, pc, r3, lsl #3\n"
        "    nop\n"
        "    mov     r2, r4\n"
        "    b       7f\n"
        "    mov     r2, r5\n"
        "    b       7f\n"
        "    mov     r2, r6\n"
        "    b       7f\n"
        "    mov     r2, r7\n"
        "    b       7f\n"
        "    mov     r2, r8\n"
        "    b       7f\n"
        "    mov     r2, r9\n"
        "7:  mov     r1, r0\n"
        "    mov     r0, r12\n"
        "    mov     r3, r10\n"
        "    bl      xl_io4_c\n"
        ".Lvb_res:\n"                          // a C helper's result: 0 = odsi_xl_io, else the cost
        "    cmp     r0, #0\n"
        "    beq     .Lvb_decl\n"
        "    add     r10, r10, r0, lsl #16\n"
#ifndef ODSI_DEV
        "    ldr     r0, [sp, #16]\n"          // T120: the next time this site goes to rs_sth / rs_stw
        "    mov     r1, r11\n"
        "    mov     lr, pc\n"
        "    ldr     pc, =gba_pg_patch\n"
#endif
        "    ldr     r11, =xl_sink\n"
        "    pop     {r1-r3, r12, lr}\n"
        "    pop     {r0}\n"
        "    msr     cpsr_f, r0\n"
        "    pop     {r0}\n"
        "    add     pc, lr, #4\n"
        ".Lvb_decl:\n"
        "    pop     {r1-r3, r12, lr}\n"
        "    ldr     pc, =odsi_xl_io\n"
        ".Lvb_oth:\n"   // T88: DISPSTAT (0x04000004) LDRH: the value after the cycles not yet ticked (see README_T75 s21)
        "    cmn     r0, #4\n"
        "    beq     .Lvb_ds\n"
        "    cmn     r0, #8\n"                     // T222: DISPCNT: xl_vb_more
        "    cmnne   r0, #3\n"                     // T224: the match line byte of DISPSTAT
        "    subne   r0, r0, #0xF8\n"               // T90: a - 0x04000100
        "    bicnes  r0, r0, #0xF\n"                // the timer registers: xl_vb_more (main RAM)
        "    ldrne   pc, =odsi_xl_io\n"
        "    ldr     pc, =xl_vb_more\n"
        ".Lvb_ds:\n"
        "    push    {r1-r9}\n"   // tails: xl_vb_hit9 / xl_vb_decl9
        "    ldr     r1, [lr, #4]\n"
        "    eor     r1, r1, #0xE1000000\n"
        "    eor     r1, r1, #0x00DB0000\n"
        "    eor     r1, r1, #0xB0\n"
        "    bics    r1, r1, #0xF000\n"   // ldrh rt, [r11]
        "    bne     xl_vb_decl8\n"       // T224: a store: xl_vb_more (rs_patch)
        "    add     r3, r12, #0x1600\n"
        "    ldrb    r2, [r3, #0xbb]\n"   // hbl_lazy
        "    ldrb    r1, [r12, #0x87]\n"   // pf_live (declined: no prefetch credit code here)
        "    orrs    r2, r2, r1\n"
        "    bne     xl_vb_decl9\n"
        "    ldr     r0, [r3, #0xa4]\n"   // tick_pending
        "    ldr     r2, [r3, #0xb0]\n"   // ins_pending
        "    add     r0, r0, r2\n"
        "    ldr     r2, [r12, #0xb4]\n"   // xl_used
        "    add     r0, r0, r2\n"
        "    mov     r2, r10, lsl #16\n"
        "    add     r0, r0, r2, lsr #16\n"
        "    add     r0, r0, r10, asr #16\n"   // p: the cycles not yet ticked
        "    ldr     r2, [r3, #0xa8]\n"   // next_event
        "    cmp     r0, r2\n"
        "    bhs     xl_vb_decl9\n"   // an event due in them
        "    ldr     r2, [r3, #0xa0]\n"   // line_cycle
        "    add     r0, r0, r2\n"   // lc after them
        "    cmp     r0, #1216\n"
        "    bhs     xl_vb_decl9\n"   // a line end in them or within 16 cycles
        "    sub     r2, r0, #944\n"
        "    cmp     r2, #31\n"
        "    bls     xl_vb_decl9\n"   // within 16 cycles of the HBlank start
        "    add     r2, r12, #0x900\n"
        "    ldrh    r2, [r2, #0xa8]\n"   // DISPSTAT (io + 4)
        "    bic     r2, r2, #2\n"
        "    cmp     r0, #960\n"
        "    orrhs   r2, r2, #2\n"   // HBlank flag at lc
        "    ldr     r1, =xl_sink\n"
        "    str     r2, [r1]\n"   // the value (the block's LDRH reads it)
        "    ldr     r1, [r12, #0x108]\n"
        "    orr     r1, r1, #1\n"
        "    str     r1, [r12, #0x108]\n"   // io_mask |= 1 (io_read16)
        "    ldr     r1, [r12, #0xfc]\n"
        "    add     r1, r1, #1\n"
        "    str     r1, [r12, #0xfc]\n"   // io_reads + 1
        "    str     lr, [r12, #0xec]\n"   // bus_site
        "    ldrb    r0, [r12, #0x48]\n"   // tn16[4]
        "    add     r0, r0, #1\n"
        "    add     r10, r10, r0, lsl #16\n"   // cost tn16[4] + 1
        "    b       xl_vb_hit9\n"
#if 1   // T88 uses them in DEV builds too
        "xl_vb_hit9:\n"                         // T87: xl_vbyte_vram's tails (its fixed size)
        "    ldr     r11, =xl_sink\n"
        "    pop     {r1-r9}\n"
        "    pop     {r0}\n"
        "    msr     cpsr_f, r0\n"
        "    pop     {r0}\n"
        "    add     pc, lr, #4\n"
        "xl_vb_decl9:\n"
        "    pop     {r1-r9}\n"
        "    ldr     pc, =odsi_xl_io\n"
        "xl_vb_decl8:\n"
        "    pop     {r1-r9}\n"
        "    ldr     pc, =xl_vb_more\n"
#endif
        "    .ltorg\n");
}
// T85: a native timer counter read (LDRH rt, [r11] of 0x04000100/104/108/10C, from odsi_xl_dma's first
// decline; T90: from xl_vbyte .Lvb_oth -> xl_vb_more): what xl_io_do + io_read16 give it, without a sync (as xl_io_do's VCOUNT load): the counter
// after the cycles not yet ticked (ticks are linear in them: tm_last remainder, tm_delay first).
// Declined (0: odsi_xl_io, the interpreter as before): an event due in those cycles, an overflow in
// them (IF, sound, reload), a cascade timer, a lazy HBlank DMA (hbl_lazy), DEV knobs. As xl_io_do's
// load hit: bus_site, io_reads + 1, cost tn16[4] + 1 (prefetch credit as there); as io_read16: epoch + 1,
// io_mask 4. SMB Jr: 79 k reads per run left native code here.
__attribute__((section(".late9"), noinline, used, target("arm"), optimize("O2")))   // T90: .late9 (no other code moves)
u32 xl_tmr_c(gba_t *g, u32 a, u32 r10, const u32 *site)
{
#ifdef ODSI_DEV
    extern u32 gba_xlnoio, gba_xlnoiox, gba_xlnobuspc, gba_xltmr_off;
    if (gba_xlnoio || gba_xlnoiox || gba_xlnobuspc || gba_xltmr_off || g->xvj_ptr) return 0;
#endif
    extern u32 gba_astra2_off, xl_sink;
    if ((gba_astra2_off & 1) || g->hbl_lazy) return 0;
    u32 p = XL_CNT(r10) + g->tick_pending + g->ins_pending + g->xl_used;
    if (p >= g->next_event) return 0;
    u32 off = a & 0xFFFFFF;
    int n = (int)(off - 0x100) >> 2;
    u16 ctl = *(const u16 *)&g->io[off + 2];
    u32 p0 = p;
again:;                                                      // T126: with the cycles the timers have not got yet; an overflow in them: settle first
    u32 c = g->tm_counter[n];
    p = p0 + g->tm_owed;
    if (ctl & 0x80) {
        if (n > 0 && (ctl & 4)) {
            // T105: a cascade timer: its count, when the timer below cannot overflow in the p cycles (SMB Jr: ~200 per frame)
            u16 cb = *(const u16 *)&g->io[off - 2];
            if (cb & 0x80) {
                if (n > 1 && (cb & 4)) return 0;
                u32 pb = cb & 3;
                if (g->tm_counter[n - 1] + ((g->tm_last[n - 1] + p) >> (pb ? 4 + 2 * pb : 0)) > 0xFFFF) { if (g->tm_owed) { gba_tm_flush(g); goto again; } return 0; }
            }
            goto have;
        }
        u32 dl = g->tm_delay[n], ps = ctl & 3;
        u32 q = p > dl ? p - dl : 0;
        c += (u32)((g->tm_last[n] + q) >> (ps ? 4 + 2 * ps : 0));   // prescaler 1, 64, 256, 1024 (no table: rodata keeps its layout)
        if (c > 0xFFFF) { if (g->tm_owed) { gba_tm_flush(g); goto again; } return 0; }
    have:;
    }
#ifdef ODSI_DEV
    { extern u32 gba_xltmr_chk, gba_xltmr_exp, gba_tmr_n[4];
      if (gba_xltmr_chk) { gba_xltmr_exp = 0x80000000u | (u32)n << 16 | c; gba_tmr_n[0]++; return 0; } }
#endif
    g->epoch++;
    g->io_mask |= 4;
    g->bus_site = (u32)(uintptr_t)site;
    g->io_reads++;
    xl_sink = c;
    u32 d = g->tn16[4] + 1u;
    if (g->pf_live) { u32 k = g->pf_c + d; g->pf_c = (u8)(k > g->pf_cap0 ? g->pf_cap0 : k); }
    return d;
}
// T90: from xl_vbyte's .Lvb_oth for a timer counter address (TM0-3CNT_L; main RAM .late9: xl_vbyte's slot has
// 16 bytes left): an LDRH -> xl_tmr_c (T85); else odsi_xl_io as before. Stack: CPSR, r0.
__attribute__((section(".late9"), naked, used, target("arm"))) void xl_vb_more(void)
{
    __asm__ volatile(
        "    push    {r1-r3, r12, lr}\n"           // a timer counter (xl_vbyte tested the address)
        "    ldr     r1, [lr, #4]\n"
        "    bic     r3, r1, #0xF000\n"
        "    ldr     r2, =0xE1CB00B0\n"          // T222, T224: STRH / STRB to DISPCNT, DISPSTAT, the timers, LDRH of DISPCNT: the next time this site goes to
        "    cmp     r3, r2\n"                    // rs_sth / rs_stx / rs_ldt; now the old route
        "    ldrne   r2, =0xE5CB0000\n"
        "    cmpne   r3, r2\n"
        "    beq     2f\n"
        "    cmp     r11, #0x04000000\n"
        "    bne     1f\n"
        "    ldr     r2, =0xE1DB00B0\n"
        "    cmp     r3, r2\n"
        "    bne     9f\n"
        "2:  mov     r0, lr\n"
        "    mov     r1, r11\n"
        "    mov     lr, pc\n"
        "    ldr     pc, =gba_pg_patch\n"
        "    b       9f\n"
        "1:  tst     r11, #3\n"                  // T224: the counters only (not the controls)
        "    bne     9f\n"
        "    ldr     r2, =0xE1DB00B0\n"          // ldrh rt, [r11]
        "    cmp     r3, r2\n"
        "    bne     9f\n"
        "    mov     r0, r12\n"
        "    mov     r1, r11\n"
        "    mov     r2, r10\n"
        "    mov     r3, lr\n"
        "    bl      xl_tmr_c\n"
        "    cmp     r0, #0\n"
        "    beq     9f\n"
        "    add     r10, r10, r0, lsl #16\n"    // the cost
        "    ldr     r0, [sp, #16]\n"           // T224: the next time this site goes to rs_ldt
        "    mov     r1, r11\n"
        "    mov     lr, pc\n"
        "    ldr     pc, =gba_pg_patch\n"
        "    ldr     r11, =xl_sink\n"
        "    pop     {r1-r3, r12, lr}\n"
        "    pop     {r0}\n"
        "    msr     cpsr_f, r0\n"
        "    pop     {r0}\n"
        "    add     pc, lr, #4\n"
        "9:  pop     {r1-r3, r12, lr}\n"
        "    ldr     pc, =odsi_xl_io\n"
        "    .ltorg\n");
}
#endif
