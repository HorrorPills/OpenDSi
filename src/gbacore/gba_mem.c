// OpenDSi GBA core: memory bus, I/O, DMA, timers, video timing. Clean-room.
#include <stdlib.h>
#include <string.h>
#include "gba.h"
#ifdef __NDS__
#define PSG_COLD __attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os")))
#else
#define PSG_COLD
#endif
PSG_COLD static void frame_rest(gba_t *g);                   // T382
extern u32 gba_hbpal;                   // per-line backdrop log (see lnlog_hbpal)
static void lnlog_hbpal(gba_t *g, bool pre);
#include "gba_timing.h"

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // no memcpy/memset calls
#endif
#if defined(__GNUC__) && !defined(__clang__)
#define GBA_SMALL __attribute__((optimize("Os")))   // ITCM code: size first (the stubs share the tail)
#define GBA_THUMB(s) __attribute__((section(s), noinline, target("thumb"), optimize("Os")))   // T213: ITCM functions with little work per byte: the room is worth more for the translated blocks
#else
#define GBA_THUMB(s)
#define GBA_SMALL
#endif

u32 gba_evdma_old;                      // A/B EVDMAOLD: DMA addresses / counts, SOUNDCNT_L, bias clear the cache (before v151r)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_evdma_old 0
#endif
u32 gba_evcache_wide GBA_DTCMB;                   // A/B: every I/O write clears the next-event cache (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_evcache_wide 0
#endif

// The large memories are allocated once and reused for every run: repeated
// large malloc/free fragmented the DSi heap (measured: out_of_memory on the
// third run in one session).
u8 *gba_vram_nw;                        // T195: VRAM copy in NWRAM (xlate.c tier_init), or NULL
static u8 *pool_ram, *pool_vram, *pool_sram, *pool_bios, *pool_scratch;
// v148n: every pool 4 KB aligned + a fixed offset (autorun HEAPOFF 4th/5th field):
// their D-cache sets no longer follow the heap blocks before them (v148m: a 96 KB
// malloc before the run changed exact mode by +7 %).
u32 gba_pool_off[2];                    // RAM pool (multiple of 256), VRAM pool (multiple of 32)
static u8 *pool_at(u32 size, u32 off) { u8 *p = aligned_alloc(4096, (size + 8191) & ~4095u); return p ? p + off : NULL; }   // size: a multiple of the alignment (C11; macOS checks it)
const u8 *gba_iw_host;
u8 *gba_ew_pool;                        // T97: EWRAM copy above the complete ROM, or NULL (then: heap)
u8 gba_vmark[96] GBA_DTCMB __attribute__((aligned(4)));   // T111: 0 = the 1 KB VRAM block was written by a native store (the frontend adds them to vram_dirty: gba_vmark_fold)
u8 *gba_rdirty GBA_DTCMB, *gba_rdirty_iw GBA_DTCMB;   // written-page marks (gba.h)
#if defined(ARM9) && defined(__NDS__) && !defined(ODSI_IWMAIN)
// v151a: GBA IWRAM in DSi NWRAM (cached; a D-cache line fill costs ~25 cycles
// there, ~80 from main RAM; a9sim 2026-12-13: IWRAM data took 2.4 % of est in
// main-RAM D-fills). .nwbss: zeroed by nwcode_init, before the first ROM.
static u8 iwram_nw[GBA_IWRAM_SIZE] __attribute__((section(".nwiw"), aligned(32768)));   // T96: MPU region (0x03700000)
// T95: the marks apart: every translated RAM store writes one. In main RAM each cost ~15 cycles
// (fit of the ARM9 cycle model to 59 DSi games): IWRAM marks in DTCM, EWRAM marks in NWRAM.
static u8 marks_iw[GBA_IWRAM_SIZE >> 8] __attribute__((section(".sbssend"), aligned(32)));
static u8 marks_ew[GBA_EWRAM_SIZE >> 8] __attribute__((section(".nwend"), aligned(32)));
#define IW_NWRAM 1
#endif

static u32 ob_memo[8][2];                       // T222: pc, value (cleared for each game: gba_mem_alloc)
bool gba_mem_alloc(gba_t *g)
{
    // Marks, EWRAM, IWRAM in one block: page index = (host - EWRAM) >> 8
    // (translated stores compute it from the host address). v151a (IW_NWRAM):
    // IWRAM in NWRAM; the marks get their own block that spans
    // gba_rdirty .. gba_rdirty_iw + 128 (the bytes between are unused).
#ifdef IW_NWRAM
    if (gba_ew_pool && pool_ram != gba_ew_pool) { free(pool_ram); pool_ram = gba_ew_pool; }   // T97: above the ROM (gba_run.c)
#endif
#ifndef IW_NWRAM
    if (!pool_ram) pool_ram = pool_at(2048 + GBA_EWRAM_SIZE + GBA_IWRAM_SIZE, gba_pool_off[0] & 0xF00);
#else
    if (!pool_ram) pool_ram = aligned_alloc(GBA_EWRAM_SIZE, GBA_EWRAM_SIZE);   // T96: on its own size: one MPU region
#endif
    if (!pool_vram && !gba_vram_nw) pool_vram = pool_at(GBA_VRAM_SIZE, gba_pool_off[1] & 0xFE0);
    if (!pool_sram)  pool_sram  = pool_at(GBA_SRAM_SIZE, 0);
    if (!pool_bios)  pool_bios  = pool_at(GBA_BIOS_SIZE, 0);
    if (!pool_scratch) pool_scratch = pool_at(GBA_SCRATCH_SIZE, 0);
    if (!pool_ram || (!pool_vram && !gba_vram_nw) || !pool_sram || !pool_bios || !pool_scratch)
        return false;
    g->vram = gba_vram_nw ? gba_vram_nw : pool_vram;
#ifdef IW_NWRAM
    g->ewram = pool_ram; g->iwram = iwram_nw; gba_rdirty = marks_ew; gba_rdirty_iw = marks_iw;
#else
    g->ewram = pool_ram + 2048; g->iwram = g->ewram + GBA_EWRAM_SIZE;
    gba_rdirty = pool_ram + 2048 - GBA_RPAGES;
    gba_rdirty_iw = gba_rdirty + ((u32)(g->iwram - g->ewram) >> 8);
#endif
    gba_iw_host = g->iwram;
    memset(gba_rdirty, 0, GBA_EWRAM_SIZE >> 8);
    memset(gba_rdirty_iw, 0, GBA_IWRAM_SIZE >> 8);
    g->sram = pool_sram; g->bios = pool_bios; g->scratch = pool_scratch;
    memset(g->ewram, 0, GBA_EWRAM_SIZE);
    memset(g->iwram, 0, GBA_IWRAM_SIZE);
    memset(g->vram, 0, GBA_VRAM_SIZE);
    memset(g->sram, 0, GBA_SRAM_SIZE);
    memset(g->bios, 0, GBA_BIOS_SIZE);
    memset(ob_memo, 0, sizeof ob_memo);
    return true;
}

#ifdef __NDS__
// The menu works in the memory of the game that is not running (T225): EWRAM 256 KB, SRAM pool 128 KB; NULL before the first game.
__attribute__((section(".late9x"))) u8 *gba_idle_mem(int i) { return i ? pool_sram : pool_ram; }
#endif

void gba_mem_free(gba_t *g)
{
    g->ewram = g->iwram = g->vram = g->sram = g->bios = g->scratch = NULL;   // pool stays
}

#define CYC_LINE   1232
#define CYC_HDRAW  960
#define LINES      228
extern u32 gba_irq_count;

static void irq_raise(gba_t *g, int bit) { IO16(g, 0x202) |= (u16)(1u << bit); g->epoch++; }
// T267: once per frame: the frontend (it sets the buttons), then the keypad interrupt (KEYCNT). IRQ 12 comes when the condition
// becomes true. In Stop mode (io 0x302 = IE of the game, see swi_stop) the keys count without the enable bit 14: Yoshi's Island
// sleeps with KEYCNT = 8304h. io 0x304: the condition at the last frame. (Both offsets are unused on the GBA; so they are in the saved states.)
#ifdef ARM9
__attribute__((section(".latez"), noinline, long_call, optimize("Os"), target("thumb")))
#endif
void gba_frame_cb(gba_t *g)
{
    if (g->on_frame) g->on_frame(g->ctx, g->frames);
    if (IO16(g, 0x132) | IO16(g, 0x304) | IO16(g, 0x302) | IO16(g, 0xF2)) frame_rest(g);
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 168\n1:");       // the code behind keeps its address
#endif
}

// Restart ("Initial", write-only bit 15) writes to the four PSG channels:
// counted for the frontend (the register value alone cannot show a restart).
// Seen here with the write's own size: a later low-byte frequency write is
// not a restart.
// T322: wave memory has two banks. The CPU always sees the bank that is not selected (0x70 bit 6): 0x90-0x9F here. The selected one is kept in
// 0xE0-0xEF and the bit it was made for in 0xF0 (no registers there; so saved states have them). A new selection: they change places.
#ifdef __NDS__
GBA_NWTAIL __attribute__((noinline, long_call, target("thumb"), optimize("Os")))
#endif
static void psg_bank(gba_t *g)
{
    if (!((IO16(g, 0x70) ^ IO16(g, 0xF0)) & 0x40)) return;
    IO16(g, 0xF0) = IO16(g, 0x70) & 0x40;
    for (u32 i = 0; i < 16; i += 2) { u16 x = IO16(g, 0x90 + i); IO16(g, 0x90 + i) = IO16(g, 0xE0 + i); IO16(g, 0xE0 + i) = x; }
}
// T382: SOUNDCNT_X bits 0-3: which voices are on (GBATEK: set by a start, cleared when the length has run out, not by the envelope). Kept where no
// registers are (so saved states have them): 0xF2 the four bits, 0xF4-0xFB (voice 1: also 0x8C) the time left of each voice in units of 512 cycles,
// counted from the last picture's end (0: no end), 0xFC-0xFF the lengths written, 0x8E: bits 0-3: written since the last start, bit 4: the end of
// voice 1 comes from its sweep, bits 8-11: the length bits as last written. Checked once per picture (gba_frame_cb): an end is seen up to one picture late. The counters step at fixed times
// (256 Hz, sweep 128 Hz), so an end comes half a step earlier in the mean.
#define PSG_ENV(n) IO16(g, (n) == 0 ? 0x62 : (n) == 1 ? 0x68 : (n) == 2 ? 0x72 : 0x78)
#define PSG_CTL(n) IO16(g, 0x64 + 8 * (n))
PSG_COLD static void psg_flags(gba_t *g, u32 on) { IO16(g, 0xF2) = (u16)on; IO16(g, 0x84) = (u16)((IO16(g, 0x84) & 0x80) | on); }     // the register itself has them too: a read only masks
#ifdef __NDS__
__attribute__((used, aligned(4), section(".rodata"))) static const u8 psg_rpad[28] = { 1 };     // in the place of a table that is gone: the tables behind keep their addresses
#endif
PSG_COLD static u32 psg_left(gba_t *g, u32 n) { return IO16(g, 0xF4 + 2 * n) | (n ? 0 : (u32)IO16(g, 0x8C) << 16); }
PSG_COLD static void psg_setl(gba_t *g, u32 n, u32 e) { IO16(g, 0xF4 + 2 * n) = (u16)e; if (!n) IO16(g, 0x8C) = (u16)(e >> 16); }
PSG_COLD static u32 psg_pos(gba_t *g) { return (((g->vcount + 68u) % 228u) * 1232u + g->line_cycle) >> 9; }            // time since the last picture's end
PSG_COLD static void psg_end(gba_t *g, u32 n) { psg_flags(g, IO16(g, 0xF2) & ~(1u << n)); psg_setl(g, n, 0); if (!n) g->io[0x8E] &= 15; }
PSG_COLD static void psg_time(gba_t *g, u32 n, bool start)   // the end of voice n: its length, or the sweep over 2047
{
    u32 pos = psg_pos(g), old = psg_left(g, n), fl = g->io[0x8E], e = ~0u, sw = ~0u; bool osw = !n && (fl & 16);
    old = old > pos ? old - pos : old ? 1 : 0;
    if (PSG_CTL(n) & 0x4000) {
        u32 len = g->io[0xFC + n];
        if (fl >> n & 1) e = (len ? len : 256) * 128 - 64;
        else if (old && !osw) e = old;                       // a new start without a new length: the counter goes on
        else e = n == 2 ? 256 * 128 - 64 : 64 * 128 - 64;
        fl &= ~(1u << n);
    } else if (old && !osw) { g->io[0xFC + n] = (u8)((old + 127) >> 7); fl |= 1u << n; }        // switched off: the rest stays
    if (!n) {
        u32 s = IO16(g, 0x60), p = s >> 4 & 7, k = s & 7, f = PSG_CTL(0) & 0x7FF;
        if (!start && osw) sw = old;
        else if (!(s & 8)) {
            if (k && f + (f >> k) > 2047) { g->io[0x8E] = (u8)fl; psg_end(g, 0); return; }
            for (u32 i = 1; p && i <= 2048; i++) {
                u32 q = f + (f >> k);
                if (k && q <= 2047) { if (q == f) break; f = q; q = f + (f >> k); }
                if (q > 2047) { sw = i * p * 256 - 128; break; }
                if (!k) break;
            }
        }
        fl &= 15; if (sw < e) { e = sw; fl |= 16; }
    }
    g->io[0x8E] = (u8)fl;
    psg_setl(g, n, e == ~0u ? 0 : e + pos);
}
PSG_COLD static void psg_tick(gba_t *g)
{
    u32 d = 548 + ((g->frames * 5 & 7) < 5);                 // 280896 / 512 = 548.625
    for (u32 n = 0; n < 4; n++) { u32 r = psg_left(g, n); if (!r) continue; if (r <= d) psg_end(g, n); else psg_setl(g, n, r - d); }
}
PSG_COLD static void frame_rest(gba_t *g)                    // the rare part of gba_frame_cb: voices, KEYCNT, the end of Stop
{
    if (IO16(g, 0xF2)) psg_tick(g);
    u32 cnt = IO16(g, 0x132), old = IO16(g, 0x304), ie = IO16(g, 0x302);
    if (!(cnt | old | ie)) return;
    u32 m = cnt & 0x3FF, p = ~(u32)g->keys & m, c = m && (cnt & 0x8000 ? p == m : p != 0) && (cnt & 0x4000 || ie);
    IO16(g, 0x304) = (u16)c;
    if (c && !old) irq_raise(g, 12);
    if (ie && (IO16(g, 0x202) & ie & 0x3000)) {   // the end of Stop
        for (u32 n = 0; n < 4; n++) if (IO16(g, 0x306) >> n & 1) IO16(g, 0xBA + 12 * n) |= 0x8000;
        IO16(g, 0x200) = (u16)ie; IO16(g, 0x302) = IO16(g, 0x306) = 0; g->epoch++;
    }
}

PSG_COLD static void psg_write(gba_t *g, u32 off, u32 v, int size)      // after the store: off 0x60-0x85
{
    if (size == 4) { psg_write(g, off & ~3u, v & 0xFFFF, 2); psg_write(g, (off & ~3u) + 2, v >> 16, 2); return; }
    u32 r = off & 0x3FE, w = IO16(g, r), lo = size != 1 || !(off & 1), hi = size != 1 || (off & 1), on = IO16(g, 0xF2);
    if (!(IO16(g, 0x84) & 0x80)) {                           // sound off: the voices' registers are 0 and stay 0
        for (u32 o = 0x60; o < 0x82; o += 2) IO16(g, o) = 0;
        for (u32 n = 0; n < 4; n++) psg_end(g, n);
        psg_bank(g);
        return;
    }
    if (r == 0x70) { psg_bank(g); if (!(w & 0x80)) psg_end(g, 2); return; }
    if (r >= 0x80) { psg_flags(g, on); return; }             // a game writes 8Fh: its low bits do not count
    u32 n = r < 0x68 ? 0 : (r - 0x60) >> 3, was = g->io[0x8E + 1] >> n & 1 ? 0x4000 : 0;
    { u32 l = psg_left(g, n); if (l && l <= psg_pos(g)) { psg_end(g, n); on = IO16(g, 0xF2); } }          // it ended since the last check
    if (r == 0x62 || r == 0x68 || r == 0x72 || r == 0x78) {
        if (lo) { g->io[0xFC + n] = (u8)(n == 2 ? 256 - (w & 255) : 64 - (w & 63)); g->io[0x8E] |= 1u << n; if ((on >> n & 1) && (PSG_CTL(n) & 0x4000)) psg_time(g, n, false); }
        if (hi && n != 2 && !(w & 0xF800)) psg_end(g, n);
    } else if (r == 0x64 + 8 * n && hi) {
        g->io[0x8F] = (u8)((g->io[0x8F] & ~(1u << n)) | (w >> 14 & 1) << n);
        if (v & (size == 1 ? 0x80 : 0x8000)) {
            g->psg_trig[n]++;                                // for the frontend: the register value alone cannot show a restart
            if (n == 2 ? !(IO16(g, 0x70) & 0x80) : !(PSG_ENV(n) & 0xF800)) return;
            psg_flags(g, IO16(g, 0xF2) | 1u << n);
            psg_time(g, n, true);
        } else if ((on >> n & 1) && ((w ^ was) & 0x4000)) psg_time(g, n, false);        // the length was switched on or off
    }
}

GBA_NWS(io_notify) GBA_ARMFN __attribute__((noinline)) static void io_notify(gba_t *g, u32 a, u32 v, int size)
{
    u32 off = a & 0x3FF;
    if (off >= 0x60 && off <= 0x85) psg_write(g, off, v, size);
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 136\n1:");       // the code behind keeps its address
#endif
    if (g->on_io_write)
        g->on_io_write(g->ctx, a, v, size, g->r[15]);
}

// ------------------------------------------------------------------ DMA --
static u32 dma_hb_held GBA_DTCMB, dma_active GBA_DTCMB;      // v149b: held HBlank DMA starts; running channels (see dma_trigger)
static void dma_trigger(gba_t *g, int timing);
static void dma_held_run(gba_t *g);
static const u32 dma_count_mask[4] GBA_NWR = { 0x3FFF, 0x3FFF, 0x3FFF, 0xFFFF };
// Last value each channel moved: what it reads where there is no memory.
// Outside gba_t (DTCM is full; one GBA at a time). Cleared by gba_reset.
#ifdef __NDS__
// T211: the setup of a channel's last line DMA (dma_line_full wrote it): an equal setup on the next line needs no other test.
// ct: units | ticks << 8 | LR_ROM | LR_EV. src: start of the region; lim: the last source offset that fits; to: host address.
typedef struct { u32 cnt, d, ct, src, lim, delta, to, te; } lrec_t;
#define LR_PAL (1u << 27)               // T221: one unit to the palette
#define LR_GEN (1u << 28)               // T221: not for the fast path of dma_line_run
#define LR_SKIP (1u << 29)
#define LR_ROM (1u << 30)
#define LR_EV (1u << 31)
static lrec_t lrec[4] __attribute__((section(".nwrec,\"aw\",%nobits @"), aligned(32)));
static u32 dma_latch[4] __attribute__((section(".nwrec,\"aw\",%nobits @"), aligned(16)));   // T211: was in main RAM: one uncached write per DMA
u32 gba_latch_pad[4] __attribute__((used));                 // its old place: the data after it stays
// T212: the last checked setups of immediate DMA starts (xl_dma_one): the same control word and the same 32 KB windows of source and
// destination. sd, dd: host - GBA address; mk: page marks - (address >> ms); um: unit - 1.
typedef struct { u32 val, sp, dp, bytes, um, c, ret; s32 sd, dd; u8 *mk; u32 ms, own, gen, te; u32 pad[2]; } xrec_t;   // own: address mask of the RAM (0: video memory)
static xrec_t xrec[4] __attribute__((section(".nwrec,\"aw\",%nobits @"), aligned(32)));
static void lrec_reset(void) { for (u32 i = 0; i < 4; i++) lrec[i].cnt = xrec[i].val = 0; }
#else
static u32 dma_latch[4];
static void lrec_reset(void) { }
#endif
void gba_dma_reset(void) { memset(dma_latch, 0, sizeof(dma_latch)); lrec_reset(); }
// Savestate (gba_state.c): this file's state outside gba_t.
#ifdef __NDS__                  // T70: after dma_disp, pinned to the v152/T66 address (odsi_arm9.ld)
#define GBA_NWTAIL_ST __attribute__((section(".nwtail.st"), aligned(32)))
#else
#define GBA_NWTAIL_ST
#endif
GBA_NWTAIL_ST void *gba_dma_state(u32 *n) { lrec_reset(); *n = sizeof(dma_latch); return dma_latch; }

static bool dma_fast(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl);
#ifdef __NDS__
__attribute__((long_call))
#endif
static bool dma_void(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl);
static bool dma_disp(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl);
#ifdef __NDS__
static bool dma_quick(gba_t *g, int n, u32 cnt);
#endif
u32 gba_dmadisp_off GBA_DTCMB;                    // A/B (autorun V144OFF): DMA into display registers unit by unit (before v144)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_dmadisp_off 0
#endif
u32 gba_dma_slow GBA_DTCMB;                       // A/B: 1 = no contiguous DMA path (per-halfword loop)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_dma_slow 0
#endif
// DMA duration (GBATEK DMA Transfers): 2N + 2(n-1)S + xI with each side's
// wait states, xI = 2 (4 if both are Game Pak); a Game Pak read that crosses
// a 128 KB boundary is N again. The CPU stands still: the time is ticked, its
// next opcode fetch is N, and Game Pak traffic empties the prefetch buffer.
// Once per DMA: ITCM in release (GBA_HOTREL).
#ifdef __NDS__
GBA_NWS(dma_fast) __attribute__((noinline, target("arm")))  // T102: rare (dma_quick has its own): out of the ITCM
#endif
static void dma_time(gba_t *g, u32 s, u32 d, u32 count, bool word, int sctl)
{
    u32 sr = (s >> 24) & 15, dr = (d >> 24) & 15;
    u32 sn = word ? g->tn32[sr] : g->tn16[sr], ss = word ? g->ts32[sr] : g->ts16[sr];
    u32 dn = word ? g->tn32[dr] : g->tn16[dr], ds = word ? g->ts32[dr] : g->ts16[dr];
    u32 c = sn + dn + (count - 1) * (ss + ds) + ((sr >= 8 && dr >= 8) ? 4 : 2);
    if (sr >= 8 && sctl != 2) {
        // T102: closed form (was a loop over all units): the multiples of 0x20000 after s up to the last unit.
        u32 step = word ? 4 : 2, by = (count - 1) * step;
        if (!(s & (step - 1)))
            c += (sctl == 1 ? ((s - 1) >> 17) - ((s - by - 1) >> 17) : ((s + by) >> 17) - (s >> 17)) * (sn - ss);
    }
    g->cycles += c;
    g->tick_pending += c;
}

u32 gba_ev_nosplit GBA_DTCMB;                     // A/B: next-event cache without the HBlank split (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_ev_nosplit 0
#endif
#ifdef GBA_PROBE
u32 gba_probe_dma_depth, gba_probe_dma_depth_frame;   // Mac probe only: deepest DMA nesting and its frame
#endif
static u32 ee_last;                               // T177: ee_dma moved the units: last bit + 1 (a second read would take a bit)
GBA_NWT4 static void dma_run(gba_t *g, int n)
{
    g->in_dma++;
    dma_active |= 1u << n;
#ifdef GBA_PROBE
    if (g->in_dma > gba_probe_dma_depth) { gba_probe_dma_depth = g->in_dma; gba_probe_dma_depth_frame = g->frames; }
#endif
    u16 cnt = IO16(g, 0xBA + 12 * n);
    bool word = cnt & (1 << 10);
    int dctl = (cnt >> 5) & 3, sctl = (cnt >> 7) & 3;
    if (((g->dma_src[n] >> 24) - 8) < 6) sctl = 0;           // Game Pak source: always increments
    u32 count = g->dma_cnt[n];
    if (count == 0)
        count = dma_count_mask[n] + 1;
    bool fifo = ((cnt >> 12) & 3) == 3 && (n == 1 || n == 2);
    if (fifo) { count = 4; word = true; dctl = 2; }         // sound FIFO: 4 words, fixed destination
    int step = word ? 4 : 2;
    u32 s = g->dma_src[n], d = g->dma_dst[n], s0 = s, d0 = d;
    bool bulk = !fifo && dma_fast(g, &s, &d, count, word, sctl, dctl);   // same result, no bus calls
    if (bulk) {                                             // latch: the last unit moved (plain memory)
moved:
        u32 last = sctl == 0 ? s - step : sctl == 1 ? s + step : s;
        if (word) dma_latch[n] = gba_read32(g, last & ~3u);
        else { u32 v = ee_last ? ee_last - 1u : gba_read16(g, last & ~1u); ee_last = 0; dma_latch[n] = v | v << 16; }
    }
    if (!bulk && __builtin_expect(d < 0x02000000, 0)) bulk = dma_void(g, &s, &d, count, word, sctl, dctl);   // T246
    for (u32 i = 0; !bulk && i < count; i++) {
        if (__builtin_expect((d & 0xFF0003FC) == 0x04000008 || d >> 28, 0) && i && dma_fast(g, &s, &d, count - i, word, sctl, dctl)) {   // T206: behind DISPCNT / DISPSTAT; T243: past the last area
            bulk = true; goto moved;
        }
        // A source the DMA cannot read (BIOS, unused areas; DMA0: the
        // cartridge, its address is cut to 27 bits): the channel's latch.
        u32 sr = s >> 24;
        bool none = sr == 0 || sr == 1 || sr >= 0x10;
        if (word) {
            u32 v = none ? dma_latch[n] : gba_read32(g, s & ~3u);
            dma_latch[n] = v;
            gba_write32(g, d & ~3u, v);
        } else {
            u32 v = none ? (u16)(dma_latch[n] >> ((s & 2) * 8)) : gba_read16(g, s & ~1u);
            if (!none) dma_latch[n] = v | v << 16;
            gba_write16(g, d & ~1u, (u16)v);
        }
        if (sctl == 0) s += step; else if (sctl == 1) s -= step;
        if (dctl == 0 || dctl == 3) d += step; else if (dctl == 1) d -= step;
    }
    g->dma_src[n] = s;
    g->dma_dst[n] = d;
    dma_time(g, s0, d0, count, word, sctl);
    if (cnt & (1 << 14))
        irq_raise(g, 8 + n);
    int timing = (cnt >> 12) & 3;
    if ((cnt & (1 << 9)) && timing != 0) {                  // repeat
        g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & dma_count_mask[n];
        if (dctl == 3 && !fifo) {
            u32 dad = *(const u32a *)&g->io[0xB4 + 12 * n];
            g->dma_dst[n] = dad & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);   // v123: masked as at the enable edge
        }
    } else {
        IO16(g, 0xBA + 12 * n) &= 0x7FFF;                   // disable
    }
    // Next event: DMA state changed. A repeating VBlank/HBlank DMA (not a
    // sound FIFO) keeps its configuration: the next event does not move
    // (its I/O writes invalidate through io_write16 as usual).
    // v151v: immediate and VBlank DMA are no input of event_dist_full (it reads enabled
    // HBlank and FIFO channels only; line 160 is an event anyway): their end keeps it too
    // (Jimmy Neutron: ~65 DMA3 per frame, each a full recompute).
    if (gba_evdma_old ? (fifo || !((cnt & (1 << 9)) && (timing == 1 || timing == 2)))
                      : (timing == 3 || (timing == 2 && !(cnt & (1 << 9)))) || gba_ev_nosplit)
        g->ev_ok = 0;
    g->in_dma--;
    dma_active &= ~(1u << n);
    if (__builtin_expect(dma_hb_held != 0, 0)) dma_held_run(g);   // v149c: held HBlank starts (rare; main RAM)
}

// v149c: held HBlank DMA starts whose channels are now free (no running channel of the
// same or a higher priority). Cold: only after a DMA that an HBlank came during.
GBA_COLD __attribute__((noinline)) static void dma_held_run(gba_t *g)
{
    if (dma_active & ((dma_hb_held & -dma_hb_held) * 2 - 1)) return;
    u32 h = dma_hb_held; dma_hb_held = 0;
    for (int k = 0; k < 4; k++) {
        if (!(h & (1u << k))) continue;
        u16 c = IO16(g, 0xBA + 12 * k);
        if ((c & 0x8000) && ((c >> 12) & 3) == 2) {
            if (dma_active & ((2u << k) - 1)) dma_hb_held |= 1u << k;
            else dma_run(g, k);
        }
    }
}

// T54. Only called for enabled, priority-eligible channels in dma_trigger.
// Direct path is the intersection of dma_disp and a repeating HBlank DMA
// from incrementing RAM with an aligned destination. Everything else uses
// the original routine, including nested and held DMA, a short log and IRQs.
u32 gba_line_dma_old;
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_line_dma_old 0
#endif
// T121: also (a) one halfword to DISPCNT (1942, 1943: every line; it went dma_run -> dma_disp -> gba_write16 -> nested
// gba_sync + a full next-event pass: ~1,150 instructions): only when the cycles not yet ticked hold no line end and no
// event other than HBlank (then that sync is a pure time advance), logged as io_write16_ctl does (a change); (b) one unit
// to the palette, also from a loaded Game Pak page (Driver 2: went dma_quick -> plain_copy, both cold in the I-cache).
extern u64 ev_oabs; extern u8 ev_split;
// T138: affine reference points (0x28-0x3F): each write loads the internal counter, also with the same value. x: offset << 16
#define LNLOG_RP(x) ((((x) >> 16 & 0xFF) - 0x28u) < 0x18u)
// T211: on the DSi one word per write (line << 24 | offset << 16 | value). The old values of T20's format were 8 bytes in main RAM
// per entry and only gave the start values of the frame: gba_lnsnap has them (gba_ln_snap at line 0; [0x2C]: the backdrop, at the
// first color of a frame). The host keeps both words (a second, independent form).
#ifdef __NDS__
#define LNW 1u
#define LNPUT(p, e, o) (*(p)++ = (e), (void)(o))
extern u16 gba_lnsnap[0x2D];
#else
#define LNW 2u
#define LNPUT(p, e, o) (*(p)++ = (e), *(p)++ = (o))
#endif
#ifdef __NDS__
__attribute__((section(".nwtail"), noinline, target("thumb"), optimize("Os")))      // T211: only when a setup changes
#endif
static void dma_line_full(gba_t *g, int n, u32 cnt)
{
    if ((cnt & ~0x420u) != 0xA240 || gba_line_dma_old || gba_dmadisp_off || gba_dma_slow || gba_ev_nosplit ||
        (dma_hb_held | dma_active | (u32)g->in_dma))
        goto slow;
    u32 count = g->dma_cnt[n], s = g->dma_src[n], d = g->dma_dst[n], sr = s >> 24;
    u32 sh = (cnt >> 10 & 1) + 1, bytes = count << sh, off = d - 0x04000000, vl = g->vcount;
    if (count - 1u >= 44 || (!(cnt & 0x20) && count != 1) || ((s | d) & ((1u << sh) - 1))) goto slow;      // T211: 44 (was 16): Banjo Pilot 18
    const u16a *from;
    if (sr - 2u <= 1) {
        u32 size = sr == 2 ? 0x40000 : 0x8000, start = s & (size - 1);
        if (start > size - bytes) goto slow;
        from = (const u16a *)((sr == 2 ? g->ewram : g->iwram) + start);
    } else if (sr == 6) {                                    // T321: from video memory (Classic NES Series)
        if ((s & 0x1FFFF) > 0x18000 - bytes) goto slow;
        from = (const u16a *)&g->vram[s & 0x1FFFF];
    } else {
        u32 o = s & 0x01FFFFFF;
        const u8 *p;
        if (sr - 8 > 4 || count != 1 || o + 4 > g->rom_size || !(p = g->rom_pages[o >> 16])) goto slow;
        from = (const u16a *)(p + (o & 0xFFFF));
    }
    u32 last = from[0], first = last, skip = 0;
    if (!off && bytes > 8 && bytes <= 0x58) {   // T211: from DISPCNT on (as dma_disp, T206): the first four halfwords must not change
        if (from[0] != IO16(g, 0) || from[1] != IO16(g, 2) || ((from[2] ^ IO16(g, 4)) & 0xFFF8)) goto slow;
        skip = off = 8; from += 4; bytes -= 8;
    }
    if (off - 8 < 0x50 && bytes <= 0x58 - off) {      // T157: 0x58 (was 0x56): 0x56 has no register
        if (sh == 2 && off + bytes > 0x56 && (!g->ev_ok || !ev_split || g->cycles >= ev_oabs || g->line_cycle + g->tick_pending >= CYC_LINE)) goto slow;   // gba_write32 syncs there
        u32 *lg = gba_lnlog, ln = gba_lnlog_n;
        const u16a *f = from, *e = (const u16a *)((const u8 *)from + bytes);
        u16 *io = &IO16(g, off);
        if (lg && vl < 160) {               // every accepted halfword (T71b), including BGxCNT
            if (ln > gba_lnlog_max || bytes > gba_lnlog_max - ln) goto slow;
            u32 *p = lg + ln, tag = vl << 24 | off << 16;
            do {
                u32 v = *f++, old = *io;
                *io++ = (u16)v;
                if ((v != old && (tag & 0xFF0000) != 0x560000) || LNLOG_RP(tag)) {      // T138: a write of the present value: no entry
                    LNPUT(p, tag | v, old);
                }
                tag += 2 << 16;
            } while (f != e);
            gba_lnlog_n = (u32)(p - lg);
        } else do *io++ = *f++; while (f != e);
        from -= skip >> 1; bytes += skip;
        g->epoch += bytes >> 1;
    } else if (count != 1) goto slow;
    else if (off == 0 && sh == 1) {
        if (!g->ev_ok || !ev_split || g->cycles >= ev_oabs || g->line_cycle + g->tick_pending >= CYC_LINE) goto slow;
        u32 old = IO16(g, 0);
        if (last != old && gba_lnlog && vl < 160 && gba_lnlog_n + 2 <= gba_lnlog_max) {
            u32 *p = gba_lnlog + gba_lnlog_n;
            LNPUT(p, vl << 24 | last, old);
            gba_lnlog_n += LNW;
        }
        IO16(g, 0) = (u16)last;
        g->epoch++;
    } else if (d >> 24 == 5) {
        u16a *p = (u16a *)&g->pal[d & 0x3FE];
        p[0] = (u16)last;
        if (sh == 2) p[1] = from[1];
    } else goto slow;
    if (sh == 2) { last = from[(bytes >> 1) - 1]; first = from[(bytes >> 1) - 2]; } else first = last = from[count - 1];
    dma_latch[n] = last << 16 | first;
    g->mem_writes += count;
    g->dma_src[n] = s + bytes;
    // dma_time
    const u8 *tn = sh == 2 ? g->tn32 : g->tn16;
    u32 ticks = tn[sr] + tn[d >> 24] + 2;
    if (count != 1) { const u8 *ts = sh == 2 ? g->ts32 : g->ts16; ticks += (count - 1) * (ts[sr] + ts[4]); }
    g->cycles += ticks;
    g->tick_pending += ticks;
    const u8 *r = &g->io[0xB0 + 12 * n];
    g->dma_cnt[n] = *(const u16a *)(r + 8) & dma_count_mask[n];
    if (cnt & 0x20)
        g->dma_dst[n] = *(const u32a *)(r + 4) & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
#ifdef __NDS__
    lrec_t *k = &lrec[n];                                   // T211
    bool vr = sr == 6, rom = sr > 7, pal = d >> 24 == 5;
    k->d = d; k->src = rom ? s & 0xFE000000 : vr ? s & 0xFFFE0000 : s & 0xFF000000;
    k->lim = rom ? g->rom_size - 4 : (vr ? 0x18000 : sr == 2 ? 0x40000 : 0x8000) - bytes;
    k->delta = rom ? 0 : (u32)(uintptr_t)(vr ? &g->vram[0] : sr == 2 ? g->ewram : g->iwram) - k->src;
    k->to = (u32)(uintptr_t)(pal ? (u8 *)&g->pal[d & 0x3FE] : (u8 *)&IO16(g, off));
    u32 la[3] = { (u32)(uintptr_t)&gba_lnlog_max, (u32)(uintptr_t)&gba_lnlog_n, (u32)(uintptr_t)&gba_lnlog };   // the fast path loads the three with one LDM
    __asm__ volatile("" : "+m"(la));                         // (GCC takes two variables as never adjacent)
    k->ct = count | ticks << 8 | (rom ? LR_ROM : 0) | (!pal && (!off || (sh == 2 && off + bytes - skip > 0x56)) ? LR_EV : 0) | (skip ? LR_SKIP : 0) |
            (pal ? LR_PAL : 0) | ((la[1] - la[0]) != 4 || (la[2] - la[0]) != 8 ? LR_GEN : 0);
    k->te = g->t_epoch; k->cnt = cnt;
#endif
    return;
slow:
    if (!dma_quick(g, n, cnt)) dma_run(g, n);
}
#ifdef __NDS__
// T211: the same DMA as on the line before (setup equal, the source moved on): dma_line_full without its tests (they took ~600 of
// ~1,250 cycles per line in Driver 2, FIFA, Inspector Gadget). Same effects in the same order; any other case: dma_line_full.
// T221: dma_line_run (in this function's filler) is the short way (not from DISPCNT on, LR_SKIP): the same tests
// and effects in ~110 instructions (320 calls per frame in Inspector Gadget and FIFA, ~370 cycles each outside the copy). Any other case: here.
void dma_line_run(gba_t *g, int n, u32 cnt) __attribute__((long_call));
GBA_NWT3 __attribute__((used, optimize("O2"))) static void dma_line_gen(gba_t *g, int n, u32 cnt)
{
    const lrec_t *k = &lrec[n];
    u32 s = g->dma_src[n], ct = k->ct, count = ct & 0xFF, o = s - k->src, sh = (cnt >> 10 & 1) + 1, d = k->d;
    if (k->cnt != cnt || g->dma_dst[n] != d || g->dma_cnt[n] != count || o > k->lim || (s & ((1u << sh) - 1)) || k->te != g->t_epoch ||
        (dma_hb_held | dma_active | (u32)g->in_dma)) goto full;
    if ((s32)ct < 0 && (!g->ev_ok || !ev_split || g->cycles >= ev_oabs || g->line_cycle + g->tick_pending >= CYC_LINE)) goto full;
    const u16a *f = (const u16a *)(s + k->delta);
    if (ct & LR_ROM) {
        const u8 *p = g->rom_pages[o >> 16];
        if (!p) goto full;
        f = (const u16a *)(p + (o & 0xFFFF));
    }
    u32 bytes = count << sh, x;
    u16a *io = (u16a *)k->to;
    const u16a *e = (const u16a *)((const u8 *)f + bytes);
    if (d >> 24 == 5) {
        io[0] = f[0];
        if (sh == 2) io[1] = f[1];
        f = e;
    } else {
        u32 off = d & 0xFF, vl = g->vcount, *lg = gba_lnlog;
        if (ct & LR_SKIP) {
            if (f[0] != IO16(g, 0) || f[1] != IO16(g, 2) || ((f[2] ^ IO16(g, 4)) & 0xFFF8)) goto full;
            f += 4; off = 8;
        }
        if (lg && vl < 160) {
            u32 ln = gba_lnlog_n, *p = lg + ln, tag = vl << 24 | off << 16, rp = off < 0x40 ? 0xF0F00000u >> (off >> 1) : 0;   // rp (T221: without BG3PA-PD): the reference points of the run (LNLOG_RP)
            if (ln + (bytes >> 1) > gba_lnlog_max) goto full;
            const u16a *le = (s32)ct < 0 && off ? e - 1 : e;       // 0x56 (no register): not logged
            u32 v, w;
            __asm__ volatile(
                "1: ldrh %[v], [%[f]], #2\n"
                "   ldrh %[w], [%[io]]\n"
                "   tst %[rp], #1\n"
                "   strh %[v], [%[io]], #2\n"
                "   cmpeq %[v], %[w]\n"
                "   orrne %[w], %[tag], %[v]\n"
                "   strne %[w], [%[p]], #4\n"
                "   mov %[rp], %[rp], lsr #1\n"
                "   add %[tag], %[tag], #0x20000\n"
                "   cmp %[f], %[le]\n"
                "   bne 1b\n"
                : [v] "=&r"(v), [w] "=&r"(w), [f] "+&r"(f), [io] "+&r"(io), [p] "+&r"(p), [tag] "+&r"(tag), [rp] "+&r"(rp)
                : [le] "r"(le) : "cc", "memory");
            if (f != e) *io = *f++;
            gba_lnlog_n = (u32)(p - lg);
        } else do *io++ = *f++; while (f != e);
        g->epoch += bytes >> 1;
    }
    if (sh == 2) x = (u32)f[-1] << 16 | f[-2]; else { x = f[-1]; x |= x << 16; }
    dma_latch[n] = x;
    g->mem_writes += count;
    g->dma_src[n] = s + bytes;
    u32 ticks = ct >> 8 & 0xFFFF;
    g->cycles += ticks;
    g->tick_pending += ticks;
    const u8 *r = &g->io[0xB0 + 12 * n];
    g->dma_cnt[n] = *(const u16a *)(r + 8) & (n == 3 ? 0xFFFFu : 0x3FFFu);
    if (cnt & 0x20)
        g->dma_dst[n] = *(const u32a *)(r + 4) & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
    return;
full:
    // T212: in this space: rs_dmw = STR rt, [r11] to a DMA source or destination register (Super Monkey Ball Jr: 2,350 per frame). As rs_stw's
    // DMA part (xlate.c), but three saved registers and one table test. Entry per rt (3 words each); any other address: rs_stw2.
    __asm__ volatile("0: b 1f\n .balign 32\n .global rs_dmw\nrs_dmw:\n .irp r, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9\n str r0, [sp, #-4]!\n mov r0, \\r\n b 2f\n .endr\n"
        "2:  push {r1-r3}\n mrs r1, cpsr\n ldr r2, [r12, #0x9c]\n sub r3, r11, #0x04000000\n sub r3, r3, #0xb0\n subs r2, r2, r10\n ble 3f\n"
        "    mov r3, r3, ror #2\n cmp r3, #11\n mov r2, #0x6d0\n orr r2, r2, #0xb\n bhi 3f\n mov r2, r2, lsr r3\n tst r2, #1\n beq 3f\n"   // words 0, 1, 3, 4, 6, 7, 9, 10
        "    add r3, r12, r3, lsl #2\n str r0, [r3, #0xa54]\n ldr r2, [r12, #0xf4]\n add r10, r10, #0x10000\n add r2, r2, #2\n str r2, [r12, #0xf4]\n str r12, [r12, #0xf8]\n"
        "    msr cpsr_f, r1\n pop {r1-r3}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
        "3:  msr cpsr_f, r1\n pop {r1-r3}\n b rs_stw2\n"
        " .balign 32\n .global dma_line_run\n .type dma_line_run, %function\ndma_line_run:\n push {r4-r11, lr}\n ldr r3, =lrec\n add r12, r0, #0x1600\n add r3, r3, r1, lsl #5\n"
        " ldm r3, {r4-r11}\n add r12, r12, r1, lsl #2\n ldr lr, [r12, #0x70]\n"          // cnt d ct src lim delta to te; lr: the source address
        " cmp r4, r2\n ldr r3, [r12, #0x80]\n ldr r4, [r12, #0x90]\n cmpeq r3, r5\n and r3, r6, #0xff\n cmpeq r3, r4\n ldrb r3, [r0, #0x8b]\n sub r7, lr, r7\n cmpeq r3, r11\n bne 9f\n"
        " cmp r7, r8\n bhi 9f\n tst r6, #0x30000000\n and r3, r2, #0x400\n tsteq lr, #1\n tsteq lr, r3, lsr #9\n bne 9f\n"
        " tst r6, #0x40000000\n bne 7f\n add lr, lr, r9\n"                                  // lr: host source; 7: from a loaded Game Pak page
        "8: ldr r4, =dma_hb_held\n ldr r9, =dma_active\n add r8, r0, #0x1000\n ldr r4, [r4]\n ldr r9, [r9]\n ldrb r11, [r8, #0x5bc]\n orr r9, r4, r9\n ldr r4, [r8, #0x748]\n orrs r9, r9, r11\n bne 9f\n"
        " cmp r6, #0\n bmi 6f\n"
        "61: and r11, r6, #0xff\n cmp r3, #0\n movne r11, r11, lsl #1\n tst r6, #0x08000000\n bne 5f\n cmp r4, #160\n bhs 9f\n"                                  // r4: line, r11: halfwords
        " ldr r7, =gba_lnlog_max\n ldm r7, {r7, r8, r9}\n cmp r9, #0\n beq 9f\n add r3, r8, r11\n cmp r3, r7\n bhi 9f\n add r9, r9, r8, lsl #2\n"
        " and r5, r5, #0xff\n mov r4, r4, lsl #8\n orr r4, r4, r5\n mov r4, r4, lsl #16\n mov r3, #0xf0000000\n orr r3, r3, #0xf00000\n cmp r5, #0x40\n mov r5, r5, lsr #1\n movlo r5, r3, lsr r5\n movhs r5, #0\n"
        " tst r11, #1\n add r8, lr, r11, lsl #1\n bne 3f\n cmp r6, #0\n submi r8, r8, #4\n cmpmi lr, r8\n beq 31f\n"        // LR_EV: always words; the last one behind the loop (0x56: no register, not logged)
        "2: ldrh r3, [lr], #2\n ldrh r7, [r10]\n tst r5, #1\n strh r3, [r10], #2\n cmpeq r3, r7\n orrne r7, r4, r3\n strne r7, [r9], #4\n add r4, r4, #0x20000\n"
        "   ldrh r3, [lr], #2\n ldrh r7, [r10]\n tst r5, #2\n strh r3, [r10], #2\n cmpeq r3, r7\n orrne r7, r4, r3\n strne r7, [r9], #4\n add r4, r4, #0x20000\n"
        "   mov r5, r5, lsr #2\n cmp lr, r8\n bne 2b\n cmp r6, #0\n bpl 4f\n"
        "31: ldrh r3, [lr], #2\n ldrh r7, [r10]\n tst r5, #1\n strh r3, [r10], #2\n cmpeq r3, r7\n orrne r7, r4, r3\n strne r7, [r9], #4\n ldrh r3, [lr], #2\n strh r3, [r10]\n"
        "4: ldr r3, =gba_lnlog_max\n ldr r7, [r3, #8]\n ldr r4, [r0, #0xf4]\n sub r9, r9, r7\n mov r9, r9, lsr #2\n str r9, [r3, #4]\n add r4, r4, r11\n str r4, [r0, #0xf4]\n"
        "41: and r8, r6, #0xff\n ldr r9, [r0, #0xf8]\n tst r2, #0x400\n add r9, r9, r8\n str r9, [r0, #0xf8]\n"
        " ldrh r3, [lr, #-2]\n ldr r5, =dma_latch\n moveq r4, r3\n ldrneh r4, [lr, #-4]\n ldr r7, [r12, #0x70]\n orr r3, r4, r3, lsl #16\n str r3, [r5, r1, lsl #2]\n"
        " add r7, r7, r11, lsl #1\n str r7, [r12, #0x70]\n mov r7, r6, lsl #8\n mov r7, r7, lsr #16\n ldr r3, [r0, #0x180]\n ldr r4, [r0, #0x184]\n add r5, r0, #0x1600\n adds r3, r3, r7\n adc r4, r4, #0\n"
        " str r3, [r0, #0x180]\n str r4, [r0, #0x184]\n ldr r3, [r5, #0xa4]\n add r4, r1, r1, lsl #1\n add r4, r0, r4, lsl #2\n add r3, r3, r7\n str r3, [r5, #0xa4]\n"
        " add r4, r4, #0xa00\n ldrh r3, [r4, #0x5c]\n cmp r1, #3\n ldr r5, [r4, #0x58]\n bicne r3, r3, #0xc000\n str r3, [r12, #0x90]\n bic r5, r5, #0xf0000000\n bicne r5, r5, #0x08000000\n"
        " tst r2, #0x20\n strne r5, [r12, #0x80]\n pop {r4-r11, pc}\n"
        "3: ldrh r3, [lr], #2\n ldrh r7, [r10]\n tst r5, #1\n strh r3, [r10], #2\n cmpeq r3, r7\n orrne r7, r4, r3\n strne r7, [r9], #4\n mov r5, r5, lsr #1\n add r4, r4, #0x20000\n cmp lr, r8\n beq 4b\n b 2b\n"      // an odd number of halfwords
        "5: ldrh r4, [lr], #2\n cmp r3, #0\n strh r4, [r10]\n ldrneh r4, [lr], #2\n strneh r4, [r10, #2]\n b 41b\n"
        "7: add r9, r0, #0x198\n mov r4, r7, lsr #16\n ldr r9, [r9, r4, lsl #2]\n bic r7, r7, r4, lsl #16\n cmp r9, #0\n add lr, r9, r7\n bne 8b\n b 9f\n"
        "6: add r9, r0, #0x1f00\n ldrb r9, [r9, #0xf8]\n ldr r11, =ev_split\n cmp r9, #0\n ldrneb r11, [r11]\n cmpne r11, #0\n beq 9f\n"             // as in dma_line_gen: no event may be due
        " ldr r9, [r8, #0x6a0]\n ldr r11, [r8, #0x6a4]\n add r9, r9, r11\n cmp r9, #1232\n bhs 9f\n"
        " ldr r9, =ev_oabs\n ldr r11, [r0, #0x180]\n ldr r7, [r9]\n ldr r9, [r9, #4]\n ldr r8, [r0, #0x184]\n cmp r11, r7\n sbcs r7, r8, r9\n blo 61b\n"
        "9: pop {r4-r11, lr}\n b dma_line_gen\n .ltorg\n"
        " .space 1704 - (. - rs_dmw) - ((rs_dmw - 0b) - 4)\n1:");             // T211: the hot functions behind this one stay at their T210 addresses (I-cache sets)
    if ((cnt & ~0x420u) == 0xA240) dma_line_full(g, n, cnt);
    else if (!dma_quick(g, n, cnt)) dma_run(g, n);
}
#endif

GBA_HOTREL static void dma_trigger(gba_t *g, int timing)   // v149c: not inlined; v151n: release ITCM (a9lib 1.1 % est in main RAM)
{
    // v149b: during a running DMA (its time ticks inside it) a channel starts at once only
    // if it has a higher priority (lower number) than every running channel; a running or
    // lower-priority channel is held and starts when the running DMAs end (hardware: a DMA
    // is interrupted only by a higher-priority one). PocketNES with HBlank DMA in VBlank
    // lines: 66 nested levels before (DSi stack overflow); now at most 4.
    for (int n = 0; n < 4; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        if (!(cnt & 0x8000) || ((cnt >> 12) & 3) != timing) continue;
        if (dma_active && (dma_active & ((2u << n) - 1))) { if (timing == 2) dma_hb_held |= 1u << n; continue; }
#ifdef __NDS__
        dma_line_run(g, n, cnt);
#else
        dma_run(g, n);
#endif
    }
}

static void dma_control_write(gba_t *g, int n, u16 old, u16 v)
{
    // Per-line backdrop log (frontend): an HBlank DMA into palette RAM.
    // Set on enable, never cleared in the run (a stale flag only costs a
    // compare per line).
    if ((v & 0x8000) && ((v >> 12) & 3) == 2 && ((*(const u32a *)&g->io[0xB4 + 12 * n] >> 24) & 0xF) == 5) gba_hbpal = 1;
    // T136: also a channel that still waits for its VBlank/HBlank and is now set to 'immediate' (not 'special': the sound
    // library stops its FIFO DMA with exactly this write, 240 games): the new
    // transfer replaces the waiting one (Iridion 3D: else enabled for ever, the game polls bit 31 without end).
    if ((v & 0x8000) && (!(old & 0x8000) || (!(v & 0x3000) && (((old >> 12) + 1) & 2) && !g->in_dma))) {   // enable edge: latch
        u32 sad, dad;
        sad = *(const u32a *)&g->io[0xB0 + 12 * n];
        dad = *(const u32a *)&g->io[0xB4 + 12 * n];
        g->dma_src[n] = sad & (n == 0 ? 0x07FFFFFF : 0x0FFFFFFF);
        g->dma_dst[n] = dad & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
        g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & dma_count_mask[n];
        if (((v >> 12) & 3) == 0) {
#ifdef __NDS__
            if (dma_quick(g, n, v)) return;
#endif
            dma_run(g, n);
        }
    }
}

// ---------------------------------------------------------- Direct Sound --
__attribute__((used)) static void snd_push(gba_t *g, int ch, u16 v)     // (T327: fewer callers now; the copy stays: the code behind keeps its address)
{
    for (int i = 0; i < 2; i++, v >>= 8) {
        if (g->snd_n[ch] >= 32) return;                     // full: byte lost
        g->snd_fifo[ch][(g->snd_r[ch] + g->snd_n[ch]) & 31] = (u8)v;
        g->snd_n[ch]++;
    }
}

// T173: the usual sound DMA in one step: 4 aligned words from EWRAM / IWRAM, upwards. Same effects in the same order as dma_run:
// there every DMA (20-44 per frame) made 4 gba_read32, 4 gba_write32, 8 io_write16 and 4 io_notify calls. false: nothing changed, dma_run does it.
GBA_NWT3 __attribute__((noinline, optimize("Os"))) static bool snd_quick(gba_t *g, int ch, int n, u32 cnt)
{
    u32 s = g->dma_src[n], sr = s >> 24;
    if (sr - 2 > 1 || (s & 3) || (cnt & 0x180) || gba_ev_nosplit || gba_evcache_wide || gba_evdma_old) return false;
    u32 o = s & (sr == 2 ? 0x3FFFF : 0x7FFF);
    if (o > (sr == 2 ? 0x3FFF0u : 0x7FF0u)) return false;
    const u32a *p = (const u32a *)((sr == 2 ? g->ewram : g->iwram) + o);
#ifndef __NDS__
    if (g->on_io_write) return false;                       // Mac tools that watch every write
#endif
    g->in_dma++;
    dma_active |= 1u << n;
    u32 v = p[0];                                           // read before the pending time runs
    // T221: no gba_sync here: both FIFOs of one timer ask at the same sample, so this one gets its data before the time of the other's DMA
    // runs. Before: when the next sample was due in those ~10 cycles, it was played first, asked again, and this FIFO got the words twice:
    // one sample behind the other for good (183 of 412 games; Sword of Mana's title: a new buffer half every 16 samples, so a 1 kHz buzz).
    _Static_assert(!(offsetof(gba_t, snd_fifo) & 3), "FIFO words");
    u8 *q = g->snd_fifo[ch]; u32 m = g->snd_n[ch], w = g->snd_r[ch] + m, i = 0;
    // (m <= 16: snd_timer)
    if (!(w & 3)) for (;; w += 4) { *(u32a *)(q + (w & 31)) = v; if (++i == 4) break; v = p[i]; }
    else for (;;) { for (u32 b = v, k = 0; k < 4; k++, b >>= 8) q[w++ & 31] = (u8)b; if (++i == 4) break; v = p[i]; }
    g->snd_n[ch] = (u8)(m + 16);
    dma_latch[n] = v;
    g->mem_writes += 4;
    g->epoch += 8;
    g->dma_src[n] = s + 16;
    u32 c = g->tn32[sr] + g->tn32[4] + 3 * (g->ts32[sr] + g->ts32[4]) + 2;   // dma_time
    g->cycles += c;
    g->tick_pending += c;
    if (cnt & (1 << 14)) irq_raise(g, 8 + n);
    if (cnt & (1 << 9)) { g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & 0x3FFF; ev_sfix_c(g, (u32)ch, m ? m : 1); }     // repeat; T327: asks again m samples later
    else { IO16(g, 0xBA + 12 * n) &= 0x7FFF; g->ev_ok = 0; }
    g->in_dma--;
#ifdef __NDS__
    if (__builtin_expect(g->in_dma > 200, 0)) __asm__ volatile(".reloc ., R_ARM_NONE, snd_push");     // never: the code behind keeps its address; the linker keeps snd_push
#endif
    dma_active &= ~(1u << n);
    if (__builtin_expect(dma_hb_held != 0, 0)) dma_held_run(g);
    return true;
}

// T317: which FIFO's request starts sound DMA n (1: A, 2: B): the one it is aimed at; with any other target DMA1 follows A and DMA2 B
// (Magical Vacation: target 0, only the DMA interrupt is used, its handler fills the FIFO).
#define SND_FED(n, a) ((n) == 1 ? 1u + ((a) == 0x040000A4u) : 2u - ((a) == 0x040000A0u))
// FIFO at 16 bytes or less: its sound DMA (DMA1/2, special timing) moves 4 words.
void gba_snd_void(gba_t *g, int n);
#ifdef __NDS__
__attribute__((section(".twl.rodata")))
#endif
void (*const gba_dma_run_p)(gba_t *g, int n) = dma_run;
#ifdef __NDS__
static inline __attribute__((always_inline)) bool snd_refill(gba_t *g, int ch)       // T360: in timer_over
#else
static bool snd_refill(gba_t *g, int ch)
#endif
{
    for (int n = 1; n <= 2; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        u32 a = g->dma_dst[n] & ~3u;
        if ((cnt & 0x8000) && ((cnt >> 12) & 3) == 3 && SND_FED(n, a) == (u32)ch + 1) {
            if ((a & ~4u) == 0x040000A0u && snd_quick(g, ch, n, cnt)) return true;      // T173
            u32 tp = g->tick_pending; g->tick_pending = 0;  // T221: as in snd_quick: the other FIFO's DMA time runs behind this one
            if (__builtin_constant_p(tp)) dma_run(g, n); else gba_snd_void(g, n | ch << 8);     // T325 (the first: never; it keeps the order of the functions)
            g->tick_pending += tp;
            return true;
        }
    }
    return false;                                           // T174: no DMA for this FIFO: nothing changed
}

#ifdef __NDS__
// T319: a halfword of the CPU into a FIFO, without a sync (xl_io_last: no event is due in the cycles not yet ticked). Such a cycle can only hold samples
// that leave 17 bytes or more (the one after them is an event) while a DMA feeds this FIFO: before or after the push is the same, except for a full
// FIFO. The refill can only come later: the old next event stays (one event more). false: nothing changed, the slow way.
GBA_NWTAIL __attribute__((noinline, target("thumb"), optimize("Os"))) bool gba_snd_put(gba_t *g, u32 off, u32 v)
{
    u32 ch = (off >> 2) & 1;
    if (!((IO16(g, 0xC6) & 0xB000) == 0xB000 && SND_FED(1, g->dma_dst[1] & ~3u) == ch + 1) && !((IO16(g, 0xD2) & 0xB000) == 0xB000 && SND_FED(2, g->dma_dst[2] & ~3u) == ch + 1)) return false;
    u32 n = g->snd_n[ch];                                   // T330: with the samples of the owed time still in it
    if (n > 30) { gba_tm_flush(g); n = g->snd_n[ch]; if (n > 30) return false; }
    u32 w = (g->snd_r[ch] + n) & 31; u8 *q = &g->snd_fifo[ch][w];
    if (!(w & 1)) *(u16a *)q = (u16)v; else { *q = (u8)v; g->snd_fifo[ch][(w + 1) & 31] = (u8)(v >> 8); }
    g->snd_n[ch] = (u8)(n + 2);
    return true;
}
#endif

// n bytes of FIFO ch from position q on, then z zeros, to the frontend.
#ifdef __NDS__
void gbaa_run(gba_t *g, u32 ch, u32 k);                    // T361: FIFO ch without data or DMA: the rest of its bytes, then silence, for k samples
// T360: n (0-16) bytes of a FIFO (32-byte ring f, word aligned, from position q on) to position w of the output ring d (GBAA_RING bytes), by words at any alignment
typedef u32 __attribute__((may_alias)) u32c;
static inline __attribute__((always_inline)) void snd_copy(s8 *d, u32 w, const u8 *f, u32 q, u32 n)
{
    while (n && (w & 3)) { d[w & (GBAA_RING - 1)] = (s8)f[q & 31]; w++; q++; n--; }
    if (n >= 4) {
        u32 s = (q & 3) * 8, a = *(const u32c *)(f + (q & 28));
        do {
            u32 v = a;
            a = *(const u32c *)(f + ((q + 4) & 28));
            if (s) v = v >> s | a << (32 - s);
            *(u32c *)(d + (w & (GBAA_RING - 1))) = v;
            w += 4; q += 4; n -= 4;
        } while (n >= 4);
    }
    while (n) { d[w & (GBAA_RING - 1)] = (s8)f[q & 31]; w++; q++; n--; }
}
extern s8 *gbaa_ring; extern u32 gbaa_wpos[2];
static inline __attribute__((always_inline)) void snd_out(gba_t *g, int ch, u32 q, u32 n, u32 z)      // n bytes of the FIFO, then z zeros
{
    if (!g->on_sample) return;
    s8 *d = gbaa_ring + (u32)ch * GBAA_RING; u32 w = gbaa_wpos[ch];
    gbaa_wpos[ch] = w + n;
    g->snd_z[ch] = 0;
    snd_copy(d, w, g->snd_fifo[ch], q, n);
    (void)z;                                               // (0 here)
}
#else
static void snd_out(gba_t *g, int ch, u32 q, u32 n, u32 z)
{
    if (!g->on_sample) return;
    for (; n; n--, q++) g->on_sample(g->ctx, ch, (s8)g->snd_fifo[ch][q & 31]);
    for (; z; z--) g->on_sample(g->ctx, ch, 0);
}
#endif

// Timer t overflowed 'ovf' times: each FIFO driven by it plays one byte per
// overflow.
#ifdef __NDS__
static inline __attribute__((always_inline)) void snd_timer(gba_t *g, int t, u32 ovf)     // T360: in timer_over
#else
static void snd_timer(gba_t *g, int t, u32 ovf)
#endif
{
    u32 h = IO16(g, 0x82);
    if (!(IO16(g, 0x84) & 0x80)) return;                    // sound master off
    for (int ch = 0; ch < 2; ch++) {
        if (((h >> (10 + 4 * ch)) & 1) != (u32)t) continue;
        for (u32 k = ovf; k; ) {
            // T174: a run of samples in one step (was a callback and a refill test per sample, ~490 per frame): down to 16 bytes
            // nothing else happens; from there on every sample asks for a refill, and one that finds no DMA changes nothing.
            u32 m = g->snd_n[ch], q = g->snd_r[ch], c = m > 16 ? (m - 16 < k ? m - 16 : k) : 1, d = m ? c : 0;
#ifdef __NDS__
            if (!m) gbaa_run(g, (u32)ch, 1);                // empty: one sample of silence
            else
#endif
            snd_out(g, ch, q, d, c - d);
            q = (q + d) & 31; m -= d; k -= c;
            g->snd_r[ch] = (u8)q; g->snd_n[ch] = (u8)m;
            if (m > 16 || snd_refill(g, ch)) continue;
#ifdef __NDS__
            gbaa_run(g, (u32)ch, k); break;
#else
            d = m < k ? m : k;                              // no DMA: the rest of the bytes, then silence
            snd_out(g, ch, q, d, k - d);
            g->snd_r[ch] = (u8)((q + d) & 31); g->snd_n[ch] = (u8)(m - d);
            break;
#endif
        }
    }
}

// --------------------------------------------------------------- timers --
static const int tm_shift[4] GBA_NWR = { 0, 6, 8, 10 };   // v150g: NWRAM

// tm_counter = 16-bit counter value; tm_last = prescaler remainder (cycles).
// T118: the overflow part is a call (~130 per frame), so the loop (4 timers, ~480 calls per frame) keeps its values in
// registers; tm_last fits in 32 bits (a remainder below 1024 and the cycles of one tick).
GBA_NWT3 __attribute__((noinline, optimize("Os"))) static void timer_over(gba_t *g, int n, u32 ctl, u32 ovf)
{
    g->epoch++;
    if (ctl & 0x40) irq_raise(g, 3 + n);
    if (n < 2) snd_timer(g, n, ovf);
#ifdef __NDS__
    if (__builtin_expect(ovf == 0xFFFFFFFFu, 0)) __asm__ volatile(".space 36");       // never: the code behind keeps its address
#endif
}
GBA_HOTREL __attribute__((noinline, optimize("Os"))) static void timers_tick(gba_t *g, u32 cyc)   // T125: shared with gba_hbi
{
    u32 prev = 0;
    for (int n = 0; n < 4; n++) {
        u32 ctl = IO16(g, 0x102 + 4 * n), ovf = 0;
        if (ctl & 0x80) {
            u32 ticks = prev;                               // cascade
            if (!n || !(ctl & 4)) {
                u32 cn = cyc, dl = g->tm_delay[n], sh = (0xA860u >> ((ctl & 3) * 4)) & 15;   // 0, 6, 8, 10
                if (dl) { u32 d = cn < dl ? cn : dl; g->tm_delay[n] = dl - d; cn -= d; }
                u32a *lp = (u32a *)&g->tm_last[n];          // (little endian: the low word; the high one is 0)
                cn += *lp;
                ticks = cn >> sh;
                *lp = cn - (ticks << sh);
            }
            u32 c = g->tm_counter[n] + ticks;
            if (c > 0xFFFF) {
                u32 period = 0x10000u - g->tm_reload[n];
                do { c -= period; ovf++; } while (c > 0xFFFF);
                g->tm_counter[n] = c;
                timer_over(g, n, ctl, ovf);
            } else g->tm_counter[n] = c;
        }
        prev = ovf;
    }
}
// T118: does an HBlank start a DMA? (most games: no; dma_trigger is a call and a loop, twice per line pair)
static inline __attribute__((always_inline)) bool hb_dma(gba_t *g)
{
    return (IO16(g, 0xBA) & 0xB000) == 0xA000 || (IO16(g, 0xC6) & 0xB000) == 0xA000 ||
           (IO16(g, 0xD2) & 0xB000) == 0xA000 || (IO16(g, 0xDE) & 0xB000) == 0xA000;
}

// ------------------------------------------------------------- video ----
// One timer by cyc cycles, as timers_tick does for it (translated code stops
// a timer before the cycles up to the stop are ticked). Only for a timer
// whose overflows nothing counts (no cascade, not a sound timer). v152a (review
// E2): an IRQ timer's overflow sets IF as timers_tick does (a lazy one, v151g:
// IRQ on, IE bit off, is no event, so it can lie in these cycles).
GBA_NWS(gba_timer_advance) __attribute__((noinline)) void gba_timer_advance(gba_t *g, int n, u32 cyc)
{
    gba_tm_flush(g);
    u16 ctl = IO16(g, 0x102 + 4 * n);
    if (!(ctl & 0x80)) return;
    u32 cn = cyc;
    if (g->tm_delay[n]) { u32 d = cn < g->tm_delay[n] ? cn : g->tm_delay[n]; g->tm_delay[n] -= d; cn -= d; }
    g->tm_last[n] += cn;
    u32 ticks = (u32)(g->tm_last[n] >> tm_shift[ctl & 3]);
    g->tm_last[n] &= (1u << tm_shift[ctl & 3]) - 1;
    u32 c = g->tm_counter[n] + ticks, period = 0x10000u - g->tm_reload[n], ov = 0;
    while (c > 0xFFFF) { c -= period; ov++; }
    g->tm_counter[n] = c;
    if (ov) g->epoch++;
    if (ov && (ctl & 0x40)) irq_raise(g, 3 + n);
}


u32 gba_hb_visonly GBA_DTCMB;                      // A/B (probe env HBVISONLY): HBlank DMA in lines 0-159 only (before v149b)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_hb_visonly 0
#endif
// T153: palette entries that change while the picture is drawn (Sonic Advance 2, Final Fantasy I/II/V, Digimon Battle Spirit, Super Mario
// Advance 1: 1-16 neighbours per line, by HBlank DMA or CPU). CPU stores to the palette are native code without a hook, so: every 5th
// frame gba_pw_poll compares the palette at lines 0, 32 .. 128 and finds the entries; then only these are compared at each line event
// (pw_check) and written into one row per line (gba_pw_rows, gba_pw halfwords each). Nothing here changes the GBA state.
#define PW_W 8                                              // words
u32 gba_pw GBA_DTCMB;                                       // entries watched: 0 (off) or 2-16, even
u32 gba_pw_lo, gba_pw_rows[160 * PW_W];
u32 gba_pw_new;
u32 gba_hbpal_f;                                            // the last frame in which lnlog_hbpal logged a color
static u32 pw_cur[PW_W], pw_line, pw_hit, pw_age;   // gba_pw_new: first | count << 16 from the next frame on
// T200: palette bands. A change of more than 16 entries at one place of the picture (Harry Potter 3: the battle has one palette, the menu
// below line 113 another; an interrupt copies 374 colors). gba_pw_poll finds it and picks 4 words that change; then these are compared at
// each line event, and the whole palette is kept: the one of line 0 and the one after each change (at most 2). Flag in gba_pw: PS_ON.
#define PS_ON 0x100
u32 gba_ps_pal[3][256] GBA_PSBSS; u8 gba_ps_at[3];               // palette from line gba_ps_at[i] on
static u8 ps_w[4], ps_ok, ps_n, ps_last, ps_full; static u32 ps_cur[4], ps_age;
// T220: no band for a second: the watch per line event stops (Monkey Ball Jr: 2 % of the frame for nothing, for a minute after one palette
// load in the picture) and gba_pw_poll compares the 4 words with those of line 0 at lines 32 .. 160: a change starts it again.
// A game that had a real band keeps the watch for a minute (Harry Potter 3: the next battle has its colors from the first picture on).
#ifdef __NDS__
#define GBA_PADD __attribute__((section(".padcode.d")))         // in the filler too: no variable moves
#else
#define GBA_PADD
#endif
static u8 ps_idle GBA_PADD = 0, ps_seen GBA_PADD = 0;
GBA_LATE static void ps_take(const u32a *p, u32 i) { memcpy(gba_ps_pal[i], (const void *)p, 1024); for (u32 k = 0; k < 4; k++) ps_cur[k] = p[ps_w[k]]; }
// T219: the watch looks at a line event, and quiet lines are none: a palette change by the main program was given to the line of the
// last event (Motoracer Advance: 7 lines too early). So: an event where line 0 starts, and a window of lines that are events around the
// last change found in a long step (none for a game with its own event at each change). At most ~25 more events per frame (T218 had all
// 160 lines: Halt games -16 to -52 %). Not with a VCount or HBlank interrupt: its handler changes the colors, right after an event, so the
// line is right (NFS, Stuntman, Jimmy Neutron: +2 to +8 % time for nothing). The GBA state does not depend on it.
static u8 pw_lo, pw_hi, pw_st;                              // lines lo..hi - 1, step (0: no window)
#ifdef __NDS__
__asm__(".pushsection .late9x,\"ax\",%progbits\n .space 80\n .popsection");      // T351: the old place (the first one of this file in the section)
__attribute__((noinline, long_call, section(".nwx"), target("arm"), optimize("Os")))
#endif
static u32 pw_lines(gba_t *g, u32 lines)           // line_dist: line ends to the next event
{
    u32 v = g->vcount, k;
    if (IO16(g, 4) & 0x30) return lines;
    if (v >= 160) k = LINES - v;
    else if (v < pw_lo) k = pw_lo - v;
    else if (v < pw_hi) k = pw_st;
    else return lines;
    return k - 1 < lines - 1 ? k : lines;                   // k = 0 must never win: the event would be 2^32 cycles away, the game stays in Halt (Rocky)
}
GBA_LATE static void pw_late(gba_t *g, u32 cyc)             // a change was found in this step
{
    u32 v = g->vcount, c = g->line_cycle + cyc, k = 0;
    if (IO16(g, 4) & 0x30) { pw_lo = pw_hi = pw_st = 0; return; }
    while (c >= CYC_LINE) { c -= CYC_LINE; k++; }
    if (k < 2 && (!pw_st || (v >= pw_lo + 2u && v + 3 <= pw_hi))) return;     // exact, and well inside the window
    u32 lo = v > 4 ? v - 4 : 0, hi = v + k + 4;
    if (hi > 160) hi = 160;
    pw_lo = (u8)lo; pw_hi = (u8)hi; pw_st = (u8)(hi - lo <= 24 ? 1 : (hi - lo + 15) >> 4);
}
GBA_LATE static void ps_step(gba_t *g, u32 cyc)
{
    const u32a *p = (const u32a *)g->pal; u32 v = g->vcount;
    if (v >= 160 && v != 227) return;
    if (!ps_ok) { ps_take(p, 0); ps_n = ps_last = ps_full = 0; ps_ok = 1; }   // the first look at this picture (line 227 or, after a skip, later)
    if (v == 227) return;
    if (!((p[ps_w[0]] ^ ps_cur[0]) | (p[ps_w[1]] ^ ps_cur[1]) | (p[ps_w[2]] ^ ps_cur[2]) | (p[ps_w[3]] ^ ps_cur[3]))) {
        if (ps_n && v == gba_ps_at[ps_n]) ps_take(p, ps_n);    // the copy can end in the next line
        return;
    }
    pw_late(g, cyc);
    if (!ps_n || v > ps_last + 3u) { if (ps_n == 2) { ps_full = 1; for (u32 k = 0; k < 4; k++) ps_cur[k] = p[ps_w[k]]; return; } gba_ps_at[++ps_n] = (u8)(v + 1); }
    ps_last = (u8)v; ps_take(p, ps_n);
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 2\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n .space 4\n1:");         // T392: the place of ps_scan (one line each 4 bytes: the compiler counts lines)
#endif
}
// T268: a change after line 159 is not in the picture: its last palette is the one before it (The Lord of the Rings: the palette of the text
// box comes at the end of line 159 when the box is closed; the whole picture had its colours).
#ifdef ARM9
__attribute__((section(".latez"), noinline, long_call, optimize("Os"), target("thumb")))
#endif
static u32 ps_tail(gba_t *g, u32 n)
{
    if (gba_ps_at[n] <= 159) { if (!ps_full) memcpy(gba_ps_pal[n], g->pal, 1024); return n; }   // the palette at the end of the picture
    if (--n) return n;
    gba_ps_at[1] = 159; memcpy(gba_ps_pal[1], gba_ps_pal[0], 1024); return 1;
}
GBA_LATE u32 gba_ps_end(gba_t *g)                           // frame callback (line 160): number of changes in this frame
{
    u32 n = ps_ok ? ps_n : 0;
    if (n) n = ps_tail(g, n);
#if defined(ARM9)
    __asm__ volatile("b 1f\n .space 16\n1:");          // T268: the size it had
#endif
    ps_ok = 0; ps_age = n ? 0 : ps_age + 1;
    if (ps_age > 3600) gba_pw &= ~PS_ON;                    // a minute: the next battle has its colors from the first picture on (T220: ps_look)
    return n;
}
// The changed words from i on (ref follows: the next line sees only later changes): first | end << 16.
#ifndef __NDS__
static u32 ps_scan(const u32a *p, u32 *ref, u32 i)
{
    u32 lo = 256, hi = 0;
    u32 qw[4] = { 256, 256, 256, 256 }, nw = 0;             // T200: a changed word in each quarter; T201: how many (not word 0: the backdrop has its own way)
    for (; i < 256; i++) if (p[i] != ref[i]) { if (lo == 256) lo = i; hi = i + 1; ref[i] = p[i]; if (i) { nw++; qw[i >> 6] = i; } }     // the next line: changes from here on
    // T201: at least 16 words really changed. T200 took the distance: Driver 2 (backdrop per line and one far entry) paid the copies for nothing (-16 % on the DSi).
    if (nw >= 16 && hi - lo > PW_W && (!(gba_pw & PS_ON) || ps_age)) {  // a whole palette: bands, from the next frame on
        for (u32 k = 0; k < 4; k++) ps_w[k] = (u8)(qw[k] < 256 ? qw[k] : hi - 1);
        gba_pw |= PS_ON; ps_ok = 0; ps_age = 0;
    }
    return lo | hi << 16;
}
#endif
#ifdef __NDS__
#define MW_CORE
#include "gba_inpic.h"                                       // T378
#endif
#ifdef __NDS__
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static u32 ps_scan(const u32a *p, u32 *ref, u32 i)
{
    if (mw_look(p, ref, i)) { for (; i < 256; i++) ref[i] = p[i]; return 256 << 16; }      // T392: the change list has the colours: nothing here
    u32 lo = 256, hi = 0;
    u32 qw[4] = { 256, 256, 256, 256 }, nw = 0;             // T200: a changed word in each quarter; T201: how many (not word 0: the backdrop has its own way)
    for (; i < 256; i++) if (p[i] != ref[i]) { if (lo == 256) lo = i; hi = i + 1; ref[i] = p[i]; if (i) { nw++; qw[i >> 6] = i; } }     // the next line: changes from here on
    // T201: at least 16 words really changed. T200 took the distance: Driver 2 (backdrop per line and one far entry) paid the copies for nothing (-16 % on the DSi).
    if (nw >= 16 && hi - lo > PW_W && (!(gba_pw & PS_ON) || ps_age)) {  // a whole palette: bands, from the next frame on
        for (u32 k = 0; k < 4; k++) ps_w[k] = (u8)(qw[k] < 256 ? qw[k] : hi - 1);
        gba_pw |= PS_ON; ps_ok = 0; ps_age = 0;
    }
    return lo | hi << 16;
}
#endif
GBA_NWT3 __attribute__((optimize("Os"))) static void pw_check(gba_t *g, u32 cyc)            // before the event moves the line: a change belongs to the lines after this one
{
#if defined(ARM9) && !defined(ODSI_DEV)
    __asm__ volatile("b 1f\n .space 960\n1:");       // T218: the size it had: the functions behind it keep their addresses
#endif
#ifdef __NDS__
    if (gba_pw & MW_ON && (g->line_cycle + cyc >= CYC_HDRAW)) mw_step(g, cyc);      // T378
#endif
    if (!(IO16(g, 4) & 2) && g->line_cycle + cyc < CYC_LINE) return;
    const u32a *p = (const u32a *)(g->pal + 2 * gba_pw_lo);
    if (gba_pw & PS_ON) ps_step(g, cyc);                    // T200 
    u32 n = (gba_pw & 0xFF) >> 1, d = 0, v = g->vcount;
    if (v >= 160) { for (u32 i = 0; i < n; i++) pw_cur[i] = p[i]; return; }      // T156: VBlank: only the start values for line 0
    for (u32 i = 0; i < n; i++) d |= (p[i] != pw_cur[i]) << i;
    if (!d) return;
    pw_late(g, cyc);                                        // T218
    static u32 pm;                                          // T218: other words than those changed one line before (one word can have a color in each
    u32 o = d & pm;                                         // line): one copy that ended in this line (Motoracer)
    if (pw_st == 1 && pw_hit && pw_line == v && o != d && !(o & (o - 1))) { v--; pm |= d; } else pm = d;
    u32 *r = gba_pw_rows + pw_line * n, *e = gba_pw_rows + (v + 1) * n;
    if (n == 1) for (u32 c = pw_cur[0]; r < e; ) *r++ = c;
    else while (r < e) for (u32 i = 0; i < n; i++) *r++ = pw_cur[i];
    pw_line = v + 1; pw_hit = 1;
    for (u32 i = 0; i < n; i++) pw_cur[i] = p[i];
}
GBA_COLD u32 gba_pw_end(gba_t *g)                           // frame callback (line 160): the rest of the rows; returns 1 when the lines differ
{
    u32 n = (gba_pw & 0xFF) >> 1, h = pw_hit;
    if (n) {
        if (h) for (u32 *r = gba_pw_rows + pw_line * n; pw_line < 160; pw_line++) for (u32 i = 0; i < n; i++) *r++ = pw_cur[i];
        pw_age = h ? 0 : pw_age + 1;
        if (pw_age > 240) gba_pw &= PS_ON | 0x200;
    }
    if (gba_pw_new) { gba_pw_lo = gba_pw_new & 0xFFFF; gba_pw = (gba_pw & (PS_ON | 0x200)) | gba_pw_new >> 16; gba_pw_new = pw_age = 0; }
    if (!gba_pw) pw_lo = pw_hi = pw_st = 0;                 // T219
    n = (gba_pw & 0xFF) >> 1; pw_line = pw_hit = 0;
    const u32a *p = (const u32a *)(g->pal + 2 * gba_pw_lo);
    for (u32 i = 0; i < n; i++) pw_cur[i] = p[i];
    return h;
}
GBA_COLD void gba_pw_reset(void) { gba_hbpal_f = ~0u - 8; gba_pw = gba_pw_new = pw_line = pw_hit = pw_age = 0; ps_ok = ps_n = 0; pw_lo = pw_hi = pw_st = 0; }
__attribute__((noinline)) GBA_COLDIT static u32 pw_diff(const u32a *p, const u32 *q)     // T156: first different group of 4 words, 256: none
{
    for (u32 i = 0; i < 256; i += 4) if ((p[i] ^ q[i]) | (p[i + 1] ^ q[i + 1]) | (p[i + 2] ^ q[i + 2]) | (p[i + 3] ^ q[i + 3])) return i;
    return 256;
}
#ifdef __NDS__
// T211: the display registers when line 0 starts = the start values of the line tables (no write of lines 0-159 comes before).
u16 gba_lnsnap[0x2D] __attribute__((section(".late9x.d")));
GBA_COLD void gba_ln_snap(gba_t *g)
{
    const u16a *io = (const u16a *)g->io;
    gba_lnsnap[0] = io[0]; gba_lnsnap[1] = gba_lnsnap[2] = gba_lnsnap[3] = 0;
    for (u32 i = 4; i < 0x2C; i++) gba_lnsnap[i] = io[i];
}
#if defined(ARM9) && defined(__NDS__)
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os")))
#endif
void gba_ps_reset(void) { ps_seen = ps_idle = 0; mw_reset(); }              // T357: each game
#endif
#ifdef __NDS__
__attribute__((noinline, long_call, section(".padcode")))   // in a filler: the linker's jump stubs do not move (Magi Nation +11 %)
#endif
static void ps_look(gba_t *g)                               // T220: every 32 lines
{
    u32 v = g->vcount, d = 0;
#ifdef __NDS__
    gba_mw_poll(g);                                         // T378
    if (!v) gba_ln_snap(g);                                 // T211
#endif
    if (!v) {
        if ((gba_pw & PS_ON) && !ps_age && ps_seen < 60) ps_seen++;       // the last picture had a band; T341: counted
        if (ps_age > (ps_seen >= 60 ? 3600u : 60u)) { gba_pw &= ~PS_ON; ps_idle = 1; }
    }
    if (!ps_idle || v > 160 || (gba_pw & PS_ON)) return;
    const u32a *q = (const u32a *)g->pal;
    for (u32 k = 0; k < 4; k++) if (!v) ps_cur[k] = q[ps_w[k]]; else d |= q[ps_w[k]] ^ ps_cur[k];
    if (d) { gba_pw |= PS_ON; ps_ok = 0; ps_age = 0; }
}
GBA_COLD void gba_pw_poll(gba_t *g)                         // on_poll: every 32 lines
{
    static u32 ref[256], turn;
    static const u8 at[4] = { 128, 64, 96, 32 };
    u32 v = g->vcount, lo = 256, hi = 0;
    ps_look(g);
#ifdef __NDS__
    __asm__ volatile("nop\n nop");                         // T220: the size it had
#endif
    // T158: a look costs 2 KB of the 4 KB data cache. Colors per line come with an HBlank or VCount interrupt or an HBlank DMA: every 5th
    // frame; else (Super Mario Advance 1, Dexter: the main program waits for the line) once per 61 frames until found
    if (v > 160 || g->frames % ((IO16(g, 4) & 0x30) | gba_hbpal | gba_pw ? 5 : 61)) return;                  // T268: line 160 too (changes in lines 129-159). T155: every 5th frame; odd: Digimon Battle Spirit 2 has its effect on every second frame
    const u32a *p = (const u32a *)g->pal;
    if (!v) { turn++; memcpy(ref, g->pal, 1024); return; }  // line 0: the start values
    if ((gba_pw & 0xFF) && v != at[turn & 3] && v != 128) return;                // T156: entries are watched already: one line per checked frame, in turns
    u32 i = pw_diff(p, ref);
    if (i == 256) return;
    u32 z = (p[0] ^ ref[0]) >> 16;
    { u32 r = ps_scan(p, ref, i); lo = r & 0xFFFF; hi = r >> 16; }     // T200: also starts the palette bands
    if (hi == 1 && !z && g->frames - gba_hbpal_f <= 1) return;     // T156: only the backdrop, and lnlog_hbpal records it (group C)
    if (gba_pw & 0xFF) {                                    // with the entries watched now, when they fit
        u32 a = gba_pw_lo >> 1, b = a + ((gba_pw & 0xFF) >> 1);
        if (lo >= a && hi <= b) return;
        u32 l2 = lo < a ? lo : a, h2 = hi > b ? hi : b;
        if (h2 - l2 <= PW_W) { lo = l2; hi = h2; }
    }
    if (gba_pw_new) {                                           // found at an earlier line of this frame
        u32 a = (gba_pw_new & 0xFFFF) >> 1, b = a + (gba_pw_new >> 17);
        if (a < lo) lo = a;
        if (b > hi) hi = b;
    }
    if (hi - lo <= PW_W) gba_pw_new = lo * 2 | (hi - lo) * 2 << 16;
}
GBA_HOT static void line_tick(gba_t *g, u32 cyc);
GBA_NWT3 void gba_tick(gba_t *g, u32 cyc) { u32 o = g->tm_owed; g->tm_owed = 0; timers_tick(g, cyc + o); line_tick(g, cyc); }
GBA_HOT static void line_tick(gba_t *g, u32 cyc)              // T126: the part of the video lines
{
    u16 *stat = &IO16(g, 0x004);
    if (__builtin_expect(gba_pw, 0)) pw_check(g, cyc);      // T153; T156: at the line end only (T378: the test is there)
#ifdef __NDS__
    __asm__ volatile("b 1f\n .space 44\n1:");         // the size it had
#endif
    g->line_cycle += cyc;
    // Each line in the span: HBlank start, then line end (a span can cover
    // many lines when events are skipped, see gba_event_dist).
    for (;;) {
        if (g->line_cycle >= CYC_HDRAW && !(*stat & 2)) {
            *stat |= 2;                                     // HBlank start
            g->epoch++;
            if (*stat & 0x10)
                irq_raise(g, 1);
            if (!hb_dma(g)) { }
            else if (g->vcount < 160) {
                if (gba_hbpal && gba_lnlog) lnlog_hbpal(g, true);    // per-line backdrop (frontend)
                dma_trigger(g, 2);
                if (gba_hbpal && gba_lnlog) lnlog_hbpal(g, false);
            }
            // T136: HBlank DMA on lines 0-159 only. v149b ran it on the 68 VBlank lines too: Advance GTA, Driver 2 (enable
            // at line 171, one row per line, 160 rows), Swamp Kart, 1942, 1943 read 57 rows too far: road and sky garbage.
            // Iridion 3D, the reason for v149b, needed the restart of a waiting channel (dma_control_write).
        }
        if (g->line_cycle < CYC_LINE)
            break;
        g->line_cycle -= CYC_LINE;
        g->epoch++;
        *stat &= ~2;
        g->vcount = g->vcount + 1 == LINES ? 0 : g->vcount + 1;    // (no '%': no divide instruction)
        IO16(g, 0x006) = (u16)g->vcount;
        if (g->on_poll && (g->vcount & 31) == 0)
            g->on_poll(g->ctx);
        if (g->vcount == 160) {
            *stat |= 1;
            if (*stat & 8)
                irq_raise(g, 0);
            dma_trigger(g, 1);
            g->frames++;
            gba_frame_cb(g);
#ifdef ARM9
            __asm__ volatile(".rept 1\n nop\n .endr");             // T267: the size of T266
#endif
        } else if (g->vcount == 227) {
            *stat &= ~1;
        }
        if ((*stat >> 8) == g->vcount) {
            *stat |= 4;
            if (*stat & 0x20)
                irq_raise(g, 2);
        } else {
            *stat &= ~4;
        }
    }
}

// Event scheduling. gba_tick() is called only when the next event comes
// (HBlank, line end, timer overflow) or before an I/O access. Between events
// gba_tick() only adds to counters, so the result is identical to a tick
// after each instruction (checked: state hash, tools/gbaprobe/check.sh).
// Distance to the next change the CPU could observe by reading I/O (HBlank,
// line end, any timer overflow). Used by the spin skip: a polling loop must
// not jump over such a change. v135: NWRAM (library samples: mean 0.04 %): its ITCM
// space goes to gba_set_mode.
GBA_NWS(gba_obs_dist) GBA_ARMFN __attribute__((noinline)) u32 gba_obs_dist(gba_t *g)
{
    gba_tm_flush(g);
    u16 stat = IO16(g, 0x004);
    u32 d;
    if (stat & 2) d = CYC_LINE - g->line_cycle;
    else if (g->line_cycle >= CYC_HDRAW) return 1;
    else d = CYC_HDRAW - g->line_cycle;
    for (int n = 0; n < 4; n++) {
        u16 ctl = IO16(g, 0x102 + 4 * n);
        if (!(ctl & 0x80) || (n > 0 && (ctl & 4)))
            continue;
        // v152a (review E4): a prescaler change while running keeps tm_last (old divider): it can
        // exceed the time to the overflow (whole ticks pending until timers_tick): t < 0, due now.
        s64 t = (s64)((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n];
        if (t < (s64)d) d = t > 0 ? (u32)t : 0;
    }
    return d ? d : 1;
}

// Cycles after the last sync until the DISPSTAT VBlank flag becomes 'set'
// (set at the start of line 160, clear at the start of line 227); 0: it
// already has that value.
GBA_NWS(gba_vbl_dist) u32 gba_vbl_dist(gba_t *g, bool set)
{
    u32 v = g->vcount, lc = g->line_cycle;
    bool now = IO16(g, 0x004) & 1;
    if (now == set) return 0;
    u32 target = set ? 160 : 227;
    u32 n = target + LINES - v - 1;                         // line ends after the current one, mod LINES
    if (n >= LINES) n -= LINES;
    return (CYC_LINE - lc) + n * CYC_LINE;
}

// v137: VCOUNT compare loop (cmp rd, #k; b<c> back): does it go on with VCOUNT = v?
// The flags of cmp v, #k (v < 228, k < 256: no overflow).
static inline bool vcnt_loops(u32 v, u32 k, u32 c)
{
    bool z = v == k, cf = v >= k, n = v < k;              // N: v - k < 0 (both small)
    switch (c) {
    case 0x0: return z;            case 0x1: return !z;
    case 0x2: return cf;           case 0x3: return !cf;
    case 0x4: return n;            case 0x5: return !n;
    case 0x8: return cf && !z;     case 0x9: return !cf || z;
    case 0xA: return !n;           case 0xB: return n;     // GE / LT (V = 0)
    case 0xC: return !z && !n;     case 0xD: return z || n;
    default: return false;                                  // VS / VC: not a VCOUNT wait form
    }
}
// Cycles (after the last sync) to the first line end after which the loop
// stops (VCOUNT gives a false condition). 0: it stops at the current value;
// 0xFFFFFFFF: never (the condition holds for all lines).
GBA_NWS(gba_vcnt_dist) u32 gba_vcnt_dist(gba_t *g, u32 k, u32 c)
{
    u32 v = g->vcount;
    if (!vcnt_loops(v, k, c)) return 0;
    for (u32 n = 1; n < LINES; n++) {
        if (++v >= LINES) v = 0;
        if (!vcnt_loops(v, k, c)) return (CYC_LINE - g->line_cycle) + (n - 1) * CYC_LINE;
    }
    return 0xFFFFFFFFu;
}

// Cycles to the next line end, or to the next HBlank start too. A loop that
// reads only VCOUNT (or DISPSTAT) sees nothing else change.
GBA_NWT3 u32 gba_line_dist(gba_t *g, bool hblank)
{
    u16 stat = IO16(g, 0x004);
    if (!(stat & 2) && g->line_cycle >= CYC_HDRAW)
        return 1;
    if (hblank && !(stat & 2))
        return CYC_HDRAW - g->line_cycle;
    return CYC_LINE - g->line_cycle;
}

// Sound FIFO refill: the overflow of timer 0/1 after which a FIFO has 16
// bytes or less starts its sound DMA (memory reads, bus cycles): an event at
// that exact overflow (gba_event_dist). A FIFO on a cascaded timer: every
// overflow of the timers is an event (rare, conservative).
u32 gba_snd_lazy GBA_DTCMB;                       // A/B (reference check only): 1 = sound refill overflows are not events (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_snd_lazy 0
#endif
u32 gba_sync_all GBA_DTCMB;                       // test: every HBlank start and line end is an event (results must not change)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_sync_all 0
#endif
u32 gba_hb_lineend GBA_DTCMB;                     // A/B: 1 = HBlank DMA/IRQ scenes also stop at every line end (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_hb_lineend 0
#endif
u32 gba_hb_allines;                     // A/B: 1 = HBlank DMA only scenes stop at every HBlank (blanking lines too)
// The HBlank part of the next event (next HBlank start that does something),
// from DISPSTAT / VCOUNT / line position only: the rest of the next event
// (line ends, sound, timers) does not move when an HBlank event passes, so
// gba_event_dist recomputes only this part after one (ev_split).
u64 ev_oabs GBA_DTCMB;                  // T213: xl_io_ctl clears it. v150h: DTCM                     // absolute time of the next event other than HBlank
u64 ev_tabs GBA_DTCMB;           // T213: absolute time of the next event of the timers, the sound and the serial port (valid with ev_ok and ev_split)
u8 ev_sndoff GBA_DTCMB;          // T213: bit n: sound DMA n is off now, but the kept times count it as on (an early event: one extra sync)
u8 ev_split GBA_DTCMB, ev_hb GBA_DTCMB;   // v150g: DTCM;              // ev_oabs valid (with ev_ok); HBlank part active
GBA_HOTD static inline u32 hb_dist(gba_t *g, u16 stat)
{
    if ((stat & 2) && (gba_hb_lineend || gba_sync_all)) return CYC_LINE - g->line_cycle;
    if ((stat & 0x10) || gba_hb_lineend || gba_sync_all || gba_hb_allines)    // HBlank IRQ (or A/B): every line
        return (stat & 2) ? CYC_LINE - g->line_cycle + CYC_HDRAW : CYC_HDRAW - g->line_cycle;
    u32 next = (stat & 2) ? g->vcount + 1 : g->vcount;     // HBlank DMA only: it runs on lines 0..159
    if (next < 160) return (stat & 2) ? CYC_LINE - g->line_cycle + CYC_HDRAW : CYC_HDRAW - g->line_cycle;
    return CYC_LINE - g->line_cycle + CYC_LINE * (LINES - 1 - g->vcount) + CYC_HDRAW;   // line 0
}

u32 gba_casc_old;                       // A/B CASCOLD: every overflow of a timer that feeds a cascaded IRQ timer is an event (before v151i)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_casc_old 0
#endif
u32 gba_tmie_old;                       // A/B TMIEOLD: timer IRQ overflows are events without their IE bit (before v151g)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_tmie_old 0
#endif
// v151g: timers with their IRQ on but its IE bit off (g->irq_lazy), with v as the
// new value of register off (0: none). Set at IE and timer-control writes (C paths)
// and at state load, not per event (3 Games: 9.5 M est per window per event).
// Native IE stores bail to C while irq_lazy != 0; with irq_lazy == 0 a native IE
// store that clears a timer bit leaves the mask stale at 0: those overflows stay
// events (more events, still exact). NWRAM: ITCM is full.
GBA_NWS(gba_tm_lazy) void gba_tm_lazy(gba_t *g, u32 off, u32 v)
{
    u32 ie = gba_tmie_old ? 0xFFFF : off == 0x200 ? v : IO16(g, 0x200), lazy = 0;
    for (u32 n = 0; n < 4; n++) {
        u32 c = off == 0x102 + 4 * n ? v : IO16(g, 0x102 + 4 * n);
        if ((c & 0xC0) == 0xC0 && !(ie & (8u << n))) lazy |= 1u << n;
    }
    if (lazy != g->irq_lazy) { gba_tm_flush(g); g->irq_lazy = (u8)lazy; g->ev_ok = 0; }   // T179: IF up to date before IE | IF is looked at
}
// T137: the serial port with nothing connected (GBATEK "SIO Normal Mode", "SIO Multi-Player Mode"). Normal mode on the internal
// clock: the bits are shifted out with or without a partner; then the start bit clears, the data register has the received
// bits (SI is high: all ones) and the IRQ comes. Digimon Racing looks for a wireless adapter this way after its logos and
// waited for ever. External clock: no partner, no clock, no end. The end of a transfer is an event (event_dist_full).
GBA_NWS(gba_sio_start) void gba_sio_start(gba_t *g)          // SIOCNT written, or a state loaded
{
    u32 c = IO16(g, 0x128);
    g->ev_ok = 0;
    if ((IO16(g, 0x134) & 0x8000) || (c & 0x2081) != 0x0081) { g->sio_on = 0; return; }
    if (g->sio_on) return;                                   // running: goes on
    g->sio_on = 1;
    g->sio_end = (u32)(g->cycles - g->tick_pending) + ((c & 0x1000 ? 32u : 8u) << (c & 2 ? 3 : 6));   // 2 MHz: 8, 256 KHz: 64 cycles per bit
}
GBA_NWS(sio_dist) __attribute__((noinline)) static u32 sio_dist(gba_t *g, u32 d)      // the next event, not later than the end of the transfer
{
    s32 t = (s32)(g->sio_end - (u32)(g->cycles - g->tick_pending));
    if (t > 0) return (u32)t < d ? (u32)t : d;
    u32 c = IO16(g, 0x128);
    g->sio_on = 0;
    IO16(g, 0x128) = (u16)(c & ~0x80);
    if (c & 0x1000) IO16(g, 0x120) = IO16(g, 0x122) = 0xFFFF; else IO16(g, 0x12A) |= 0xFF;
    g->epoch++;
    if (c & 0x4000) irq_raise(g, 7);
    return d;
}
GBA_NWS(sio_write) __attribute__((noinline)) void sio_write(gba_t *g, u32 v)   // SIOCNT
{
    if (IO16(g, 0x134) & 0x8000) { IO16(g, 0x128) = (u16)v; return; }                 // general purpose, JOY bus
    u32 m = (v >> 12) & 3;
    if (m < 2) v = (v & 0x7F8B) | 4;                         // SI: high (none)
    else if (m == 2) v = (v & 0x7F03) | 0x0C;                // SI high: not the parent (its start bit is read only); SD high; ID 0
    else v = (v & 0x7F8F) | 0x20;                            // UART: nothing received
    IO16(g, 0x128) = (u16)v;
    gba_sio_start(g);
}
// T213: cycles to the next line end that must be an event: line 160 (VBlank: IRQ, DMA,
// frame count) and the VCount match line when its IRQ is on. Other line
// ends change only VCOUNT/DISPSTAT (seen through synced I/O reads).
// (no '%': the ARM9 has no divide instruction; both values are < 2 * LINES)
static inline __attribute__((always_inline)) u32 line_dist(gba_t *g, u32 stat)
{
    u32 lines = 160 + LINES - 1 - g->vcount;                       // then mod LINES, + 1: 1..228
    if (lines >= LINES) lines -= LINES;
    lines++;
    if (stat & 0x20) {
        u32 m = (stat >> 8) & 0xFF;
        if (m < LINES) {
            u32 lm = m + LINES - 1 - g->vcount;
            if (lm >= LINES) lm -= LINES;
            lm++;
            if (lm < lines) lines = lm;
        }
    }
    if (__builtin_expect(gba_pw, 0)) lines = pw_lines(g, lines);     // T219
    return (CYC_LINE - g->line_cycle) + CYC_LINE * (lines - 1);
}
// T213: only DISPSTAT, the lines or an HBlank DMA changed: the next event from the kept part (ev_tabs) and the new line and HBlank
// parts. Needs ev_ok, ev_split, not in a DMA. 0: event_dist_full must do it.
GBA_THUMB(".itcm.text.gbarel") static u32 ev_lines(gba_t *g, u64 t)
{
    u32 stat = IO16(g, 0x004);
    if (t >= ev_tabs || (!(stat & 2) && g->line_cycle >= CYC_HDRAW)) return 0;
    bool hb = (stat & 0x10) || gba_sync_all;
    for (u32 n = 0; n < 4; n++) hb |= (IO16(g, 0xBA + 12 * n) & 0xB000) == 0xA000;
    u32 d = line_dist(g, stat), k = (u32)(ev_tabs - t);
    evs.lin = (u32)(t - evs.base) + d;                       // T327
    if (k < d) d = k;
    ev_oabs = t + d;
    ev_hb = hb;
    if (hb) { k = hb_dist(g, (u16)stat); if (k < d) d = k; }
    g->ev_abs = t + d;
    return d;
}
static u32 ev_tdist GBA_DTCMB;                       // T213: event_dist_full's result without the line part
#ifdef __NDS__
__attribute__((section(".twl.text"), noinline, long_call, target("arm"), optimize("Os")))   // T325: rare now (ev_fast)
#endif
static u32 event_dist_full(gba_t *g, u32 *other)   // ~60 calls per frame: ITCM in release
{
    gba_tm_flush(g);
    u16 stat = IO16(g, 0x004);
    *other = 0;                                         // 0: no split (the caller recomputes in full)
    u32 lazy = g->irq_lazy;                             // v151g
    if (!(stat & 2) && g->line_cycle >= CYC_HDRAW)
        return 1;                                       // HBlank start is due
    // HBlank is an event only when it has an effect the CPU can see without
    // an I/O read (every I/O read syncs first): the HBlank IRQ or HBlank DMA.
    bool hb = stat & 0x10;
    for (int n = 0; n < 4 && !hb; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        hb = (cnt & 0x8000) && ((cnt >> 12) & 3) == 2;
    }
    u32 d = 0x7FFFFFFF;                                  // T213: the lines last
    ev_hb = hb || gba_sync_all;
    u32 dh = ev_hb ? hb_dist(g, stat) : 0xFFFFFFFFu;     // next HBlank start that does something
    // Sound FIFO refill overflows (see above).
    u32 snd_k[2] = { 0, 0 };                            // per timer: overflows to the first refill (0: none)
    bool snd_all = false;
    if (!gba_snd_lazy && (IO16(g, 0x84) & 0x80)) {
        // FIFO A/B fed by DMA1/DMA2 in sound mode (enabled, start = 3)
        u32 fed = 0;                                    // bit 0: FIFO A, bit 1: FIFO B
        u16 c1 = IO16(g, 0xC6), c2 = IO16(g, 0xD2);
        if ((c1 & 0xB000) == 0xB000) fed |= SND_FED(1, g->dma_dst[1] & ~3u);
        if ((c2 & 0xB000) == 0xB000) fed |= SND_FED(2, g->dma_dst[2] & ~3u);
        if (fed) {
            u16 h = IO16(g, 0x82);
            for (u32 ch = 0; ch < 2; ch++) {
                if (!((fed >> ch) & 1)) continue;
                u32 t = (h >> (10 + 4 * ch)) & 1;
                if (t && (IO16(g, 0x106) & 4)) { snd_all = true; continue; }
                u32 kk = g->snd_n[ch] > 17 ? g->snd_n[ch] - 16u : 1u;
                if (!snd_k[t] || kk < snd_k[t]) snd_k[t] = kk;
            }
        }
    }
    // Timer overflow is an event only with its IRQ on, or when the next
    // timer counts its overflows (cascade). v151g: an IRQ also needs its IE
    // bit (else the CPU never takes it; IF is set at the next tick: irq_lazy,
    // IF reads sync or leave native code; IE stores that change a timer bit
    // recompute this). Iridion, Tang Tang, CT Special Forces: timer 0 with
    // its IRQ on but not in IE: hundreds of events per frame in idle waits.
    for (int n = 0; n < 4; n++) {
        u16 ctl = IO16(g, 0x102 + 4 * n);
        if (lazy & (1u << n)) ctl &= ~0x40;             // v151g: as a timer without IRQ (sound refills stay events)
        if (!(ctl & 0x80) || (n > 0 && (ctl & 4)))
            continue;
        // v152a (review E4): a prescaler change while running keeps tm_last (old divider): whole
        // ticks of the new one can be pending until timers_tick (the sums below would wrap): an
        // event now (its tick normalizes tm_last; rare, 8 bytes of ITCM).
        if (g->tm_last[n] >> tm_shift[ctl & 3]) return 1;
        if (n < 2 && snd_k[n] && !(ctl & 0x40)) {       // sound refill overflow (k-th from now)
            u64 t = ((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n]
                  + (u64)(snd_k[n] - 1) * ((u64)(0x10000u - g->tm_reload[n]) << tm_shift[ctl & 3]);
            if (t < d) d = (u32)t;
        }
        bool need = (ctl & 0x40) || snd_all;
        u32 jth = 1;                                    // v151i: the event is this timer's jth overflow
        for (int m = n + 1; m < 4 && !need; m++) {
            u16 c2 = IO16(g, 0x102 + 4 * m);
            if (!((c2 & 0x80) && (c2 & 4))) break;      // chain ends
            need = (c2 & 0x40) && !(lazy & (1u << m));  // a cascaded timer IRQ (v151g: not lazy)
            // v151i: timer n+1 counts these overflows and has the IRQ: only its
            // own overflow is an event (the (0x10000 - counter)-th one of timer
            // n; timers_tick adds cascade counts over any tick, and counter reads
            // sync). Not for a sound timer or a longer chain (as before).
            if (need && m == n + 1 && !gba_casc_old && !(m < 2 && snd_k[m]) &&
                !(m < 3 && (IO16(g, 0x102 + 4 * (m + 1)) & 0x84) == 0x84))
                jth = 0x10000u - g->tm_counter[m];
            if (!need && m == n + 1) need = true;       // keep cascade counts exact
        }
        if (!need) continue;
        u64 t = ((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n]
              + (u64)(jth - 1) * ((u64)(0x10000u - g->tm_reload[n]) << tm_shift[ctl & 3]);
        if (t < d) d = (u32)t;
    }
    if (__builtin_expect(g->sio_on, 0)) d = sio_dist(g, d);  // T137
    d = d ? d : 1;
    ev_tdist = d;
    u32 dl = line_dist(g, IO16(g, 0x004));
    if (dl < d) d = dl;
    *other = d;
    return dh < d ? dh : d;
}

// The next event's absolute time does not move while time passes: its
// inputs are I/O configuration (DISPSTAT, DMA, timers, sound; changed only by
// I/O writes and DMA ends, which clear ev_ok) and counters that advance with
// time. Recomputed when invalid or when the event has come.
u32 gba_evcache_off GBA_DTCMB, gba_evcache_check GBA_DTCMB, gba_evcache_bad, gba_evcache_early;   // v150g: hot flags in DTCM     // A/B; test: compare with the full computation
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_evcache_off 0
#endif
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_evcache_check 0
#endif
// T325: event_dist_full in one pass: the same result. Only a serial transfer, sound from a timer that counts another one and a changed prescaler take the full one.
// T327: and the parts of it (evs).
evs_t evs GBA_DTCMB;
#ifdef __NDS__
__attribute__((naked, used, noinline, section(".twl.text"), target("arm"))) static void ev_fast_place(void) { __asm__ volatile(".space 1236"); }      // T351: the old place
__attribute__((section(".nwx"), long_call, target("arm")))
#endif
__attribute__((noinline, optimize("Os"))) static u32 ev_fast(gba_t *g, u32 *other)
{
    gba_tm_flush(g);
    const u8 *io = g->io;
#define EV_H(o) ((u32)*(const u16a *)(io + (o)))
    u32 c1 = EV_H(0x106), stat = EV_H(4), lazy = g->irq_lazy, a1 = EV_H(0xC6), a2 = EV_H(0xD2), d = 0x7FFFFFFF, fed = 0, h = 0, sv = 0;
    if (__builtin_expect(g->sio_on || gba_snd_lazy, 0)) goto full;
    if (!(stat & 2) && g->line_cycle >= CYC_HDRAW) { *other = 0; return 1; }
    ev_hb = (stat & 0x10) || (a1 & 0xB000) == 0xA000 || (a2 & 0xB000) == 0xA000 || (EV_H(0xBA) & 0xB000) == 0xA000 || (EV_H(0xDE) & 0xB000) == 0xA000 || gba_sync_all;
    if (EV_H(0x84) & 0x80) {
        h = EV_H(0x82);
        if ((a1 & 0xB000) == 0xB000) fed |= SND_FED(1, g->dma_dst[1] & ~3u);
        if ((a2 & 0xB000) == 0xB000) fed |= SND_FED(2, g->dma_dst[2] & ~3u);
        // fed: bit 0, 1: FIFO A, B from timer 0; bit 4, 5: from timer 1
        fed = (h & 0x400 ? (fed & 1) << 4 : fed & 1) | (h & 0x4000 ? (fed & 2) << 4 : fed & 2);
        if (__builtin_expect((fed >> 4) && (c1 & 4), 0)) goto full;
    }
    evs.so[0] = evs.so[1] = 0x7FFFFFFF;
    // Timer 3..0. up: control of the next one when that counts this one's overflows (0: it does not): each overflow is an event, with the next one's interrupt
    // only the overflow that makes the next one overflow, when nothing counts that one (jth in event_dist_full).
    for (u32 n = 4, up = 0; n--; ) {
        u32 c = EV_H(0x102 + 4 * n), kk = 0, was = up, f = n > 1 ? 0 : (fed >> (4 * n)) & 3;
        up = (c & 0x84) == 0x84 ? c | (was ? 0x10000u : 0) : 0;
        if (!(c & 0x80) || (n && (c & 4))) continue;
        u32 sh = (0xA860u >> ((c & 3) * 4)) & 15, last = *(const u32a *)&g->tm_last[n];
        if (__builtin_expect(last >> sh, 0)) goto full;
        if ((c & 0x40) && !((lazy >> n) & 1)) kk = 1;
        else if (was) kk = (was & 0x10040u) == 0x40 && !((lazy >> (n + 1)) & 1) && !gba_casc_old ? 0x10000u - g->tm_counter[n + 1] : 1;
        if (!(kk | f)) continue;
        u32 x = ((0x10000u - g->tm_counter[n]) << sh) - last + g->tm_delay[n], per = (0x10000u - g->tm_reload[n]) << sh;
        if (kk) { u64 y = (u64)(kk - 1) * per + x; if (y < d) d = (u32)y; }
        for (u32 ch = 0; f; ch++, f >>= 1) if (f & 1) { u32 m = g->snd_n[ch]; evs.so[ch] = x + (m > 17 ? m - 17 : 0) * per; evs.per[ch] = per; sv |= 1u << ch; }
    }
    evs.oth = d; evs.sv = (u8)sv; evs.base = g->cycles - g->tick_pending;
    for (u32 ch = 0; ch < 2; ch++) if (evs.so[ch] < d) d = evs.so[ch];
    d = d ? d : 1;
    ev_tdist = d;
    { u32 dl = line_dist(g, stat); evs.lin = dl; if (dl < d) d = dl; }
    *other = d;
    if (ev_hb) { u32 dh = hb_dist(g, (u16)stat); if (dh < d) d = dh; }
    return d;
full:
    evs.sv = 0;
    return event_dist_full(g, other);
#undef EV_H
}
#ifdef EV_CHECK
unsigned long long gba_evf_n, gba_evf_bad;
static u32 ev_chk(gba_t *g, u32 *other)
{
    u32 a, b, d = event_dist_full(g, &a), t = ev_tdist; u8 h = ev_hb; u32 e = ev_fast(g, &b);
    gba_evf_n++; if (d != e || a != b || (a && (t != ev_tdist || h != ev_hb))) gba_evf_bad++;
    *other = a; ev_tdist = t; ev_hb = h; return d;
}
#define ev_fast ev_chk
#endif
GBA_HOT u32 gba_event_dist(gba_t *g)
{
    u64 t = g->cycles - g->tick_pending;
    if (g->ev_ok && t < g->ev_abs && !g->in_dma && !gba_evcache_off) {     // in a DMA (nested syncs): full
        u32 d = (u32)(g->ev_abs - t);
        if (__builtin_expect(gba_evcache_check, 0)) {
            u32 o_, f = event_dist_full(g, &o_);
            if (d > f) {                                    // later than the full answer: an event would be missed
                gba_evcache_bad++;
            }
            else if (d < f) gba_evcache_early++;            // earlier: one extra sync only (results do not depend on syncs)
        }
        return d;
    }
    // An HBlank event has passed, nothing else changed: only the HBlank part.
    if (g->ev_ok && ev_split && ev_hb && t < ev_oabs && !g->in_dma && !gba_evcache_off && !gba_ev_nosplit) {
        u16 stat = IO16(g, 0x004);
        u32 d = (!(stat & 2) && g->line_cycle >= CYC_HDRAW) ? 1 : hb_dist(g, stat);
        u32 o = (u32)(ev_oabs - t);
        if (o < d) d = o;
        if (__builtin_expect(gba_evcache_check, 0)) {
            u32 o_, f = event_dist_full(g, &o_);
            if (d > f) gba_evcache_bad++;
            else if (d < f) gba_evcache_early++;
        }
        g->ev_abs = t + d;
        return d;
    }
    // T213: a line event has passed, no timer event
    if (g->ev_ok && ev_split && !g->in_dma && !gba_evcache_off && !gba_ev_nosplit) {
        u32 d = ev_lines(g, t);
        if (d) {
            if (__builtin_expect(gba_evcache_check, 0)) {
                u32 o_, f = event_dist_full(g, &o_);
                if (d > f) gba_evcache_bad++;
                else if (d < f) gba_evcache_early++;
            }
            return d;
        }
    }
#ifdef GBA_CACHESIM
    { extern unsigned long long gba_csim_evfull; gba_csim_evfull++; }
#endif
    u32 o, d = ev_fast(g, &o);
    ev_tabs = t + ev_tdist;
    ev_sndoff = 0;
    g->ev_abs = t + d;
    g->ev_ok = !g->in_dma;
    ev_split = o != 0;
    ev_oabs = t + o;
    return d;
}

// v151t: the next-event distance (from the last sync, full computation) as it
// would be after CNT_H of DMA channel n := v at its enable edge (destination
// latched as dma_control_write does), the state left as it is. Native code
// (xlate.c) stores a non-immediate DMA enable only when this is not earlier
// than g->next_event (its budget was set from that).
__attribute__((noinline, cold)) u32 gba_ev_probe_dmac(gba_t *g, int n, u16 v)
{
    gba_tm_flush(g);                                    // T139: first: event_dist_full's flush would run owed overflows with the trial value (real sound DMAs)
    u16 *c = &IO16(g, 0xBA + 12 * n), c0 = *c;
    u32 d0 = g->dma_dst[n], o;
    u8 hb0 = ev_hb, hl0 = g->hbl_lazy;
    *c = v;
    g->dma_dst[n] = *(const u32a *)&g->io[0xB4 + 12 * n] & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
    u32 d = ev_fast(g, &o);
    evs.sv = 0;                                         // (trial values)
    *c = c0; g->dma_dst[n] = d0; ev_hb = hb0; g->hbl_lazy = hl0;
    return d;
}

#ifdef __NDS__
// T213: a DMA control (CNT_H, or CNT_L + CNT_H by STR) that switches an HBlank DMA or a sound DMA on or off. Sword of Mana: both sound
// DMAs off and on again after each sound block, 190 stores per frame, ~1,000 cycles each through xl_dma_ok, gba_write16, gba_sync and
// two or three times event_dist_full. HBlank DMA: of the next event only the HBlank part can change. Sound DMA off: the kept times
// stay (ev_sndoff); on again with the same FIFO before anything else changed them: they are right as they are. The caller
// (odsi_xl_dma, rs_sth) has seen: no event due, no lazy state, no prefetch. As io_write16 and dma_control_write do it, without
// a sync: the time not yet ticked has no event (it ends before next_event, and the new event is not earlier).
// Returns the store's cycles; 0: not this case, nothing changed.
GBA_THUMB(".nwpad") __attribute__((used, aligned(32))) u32 xl_hbdma(gba_t *g, u32 a, u32 val)
{
    u8 *io = &g->io[(a & 0x3FC) - 8];                               // SAD of the channel
    u32 w = !(a & 2), old = *(u16a *)(io + 10), v = w ? val >> 16 : val & 0xFFFF, n = (a >> 2) & 3;   // CNT_L of 0..3: 0xB8, 0xC4, 0xD0, 0xDC
    if (n != 3) n = 2 - n;
    u32 os = old & 0x8000 ? (old >> 12) & 3 : 0, vs = v & 0x8000 ? (v >> 12) & 3 : 0, bit = 1u << n;      // 0: off
    // T222: a running sound DMA set to 'immediate' (no enable edge: no transfer) and then off: how most sound libraries stop it.
    // Konami's driver does it for both channels every 16 samples (Shaman King, Yu-Gi-Oh: 22 times per frame, 220,000 cycles).
    if (((old & 0x8000) && os < 2 && (os || (v & 0x8000))) || ((v & 0x8000) && vs < 2 && (vs || os != 3)) || (os && vs && os != vs) || !g->ev_ok || !ev_split || g->in_dma) return 0;
    if (os == 3 || vs == 3) {
        if (n - 1 > 1 || (!os && (!(ev_sndoff & bit) || ((*(const u32a *)(io + 4) ^ g->dma_dst[n]) & 0x07FFFFFC)))) return 0;
        if (vs) ev_sndoff &= ~bit; else ev_sndoff |= bit;
    }
    *(u16a *)(io + 10) = (u16)v;
    if (os == 2 || vs == 2) {
        u32 d = ev_lines(g, g->cycles - g->tick_pending);
        if (!d || d < g->next_event) { *(u16a *)(io + 10) = (u16)old; g->ev_ok = 0; return 0; }   // earlier: the budget must be cut (xl_dma_ok, xl_ne_cut)
    }
    if (w) *(u16a *)(io + 8) = (u16)val;
    g->epoch += 1 + w;
    g->mem_writes += 2;
    if (vs) {
        u32 dad = *(const u32a *)(io + 4);
        if (vs == 2 && ((dad >> 24) & 0xF) == 5) gba_hbpal = 1;
        if (!os) {                                                  // enable edge: latch
            g->dma_src[n] = *(const u32a *)io & (n == 0 ? 0x07FFFFFF : 0x0FFFFFFF);
            g->dma_dst[n] = dad & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
            g->dma_cnt[n] = *(const u16a *)(io + 8) & dma_count_mask[n];
        }
    }
    return w ? g->tn32[4] : g->tn16[4];
}
#endif
GBA_HOT void gba_sync(gba_t *g)
{
#ifdef GBA_CACHESIM
    { extern unsigned long long gba_csim_sync; gba_csim_sync++; }
#endif
    u8 ph = g->phase;
    g->phase = GBA_PH_SYNC;                 // DEV phase profiler: events (lines, timers, DMA, sound, IRQ)
    g->brk = 1;
    gba_fold(g);
    while (g->tick_pending) {              // DMA started by a tick adds its own time: same sync
        u32 p = g->tick_pending;
        g->tick_pending = 0;               // first: gba_tick can do DMA to I/O
        // T126: no timer event up to now (ev_oabs): the timers get these cycles later, before their state is used
        if (g->ev_ok && ev_split && g->cycles < ev_oabs && !g->in_dma) { g->tm_owed += p; line_tick(g, p); }   // T179: also with irq_lazy: IF reads and acks flush
        else gba_tick(g, p);
    }
    g->next_event = gba_event_dist(g);
#ifdef GBA_CACHESIM
    { extern unsigned long long gba_csim_kind[8]; u32 lc = g->line_cycle;
      gba_csim_kind[lc == CYC_HDRAW ? 0 : lc == 0 ? 1 : g->in_loop_sync ? 2 : 3]++;
      if (g->frames == 3000 && g->in_loop_sync) printf("EVDBG v=%u lc=%u stat=%04x tm=%04x,%04x,%04x,%04x dma=%04x,%04x,%04x,%04x ne=%u cyc=%llu halt=%u pc=%08x\n", g->vcount, lc, IO16(g, 4),
          IO16(g, 0x102), IO16(g, 0x106), IO16(g, 0x10A), IO16(g, 0x10E), IO16(g, 0xBA), IO16(g, 0xC6), IO16(g, 0xD2), IO16(g, 0xDE), g->next_event, (unsigned long long)g->cycles, g->halted, g->r[15]); }
#endif
    g->phase = ph;
}

GBA_NWT3 void gba_tm_settle(gba_t *g) { u32 o = g->tm_owed; g->tm_owed = 0; timers_tick(g, o); }

#ifndef __NDS__
#define dma_line_gen(g, n, c) (void)0
#endif
GBA_NWT3 static void hbpal_dma(gba_t *g) { if (!g) dma_line_gen(g, 0, 0); /* never: the call keeps the order of the functions */ lnlog_hbpal(g, true); dma_trigger(g, 2); lnlog_hbpal(g, false); }
// T125: one sync that crosses one HBlank start (and perhaps one line end before it) and nothing else: the HBlank IRQ flag and
// HBlank DMA (ISS, Sword of Mana, Colin, Battle Network, Mario Advance 2, Advance GTA, Tekken: 120-260 per frame; gba_sync,
// gba_tick and gba_event_dist: ~700 cycles). The same changes in the same order; the timers get their cycles later in one step
// (nothing they do before ev_oabs can be seen: a FIFO refill or a timer IRQ is an event there). adv: added to g->cycles after the
// tick (the halted step). 0: nothing done; 1: done, next_event set; 2: done, gba_sync must finish it.
GBA_HOTREL __attribute__((noinline, optimize("Os"))) u32 gba_hbi(gba_t *g, u32 p, u32 adv)
{
    u32 stat = IO16(g, 0x004), lc = g->line_cycle + p, v = g->vcount;
    if (!g->ev_ok || !ev_split || !ev_hb || g->cycles + adv >= ev_oabs || g->in_dma) return 0;
    bool dma = hb_dma(g);
    if (dma && adv) return 0;
    u32 ep = g->epoch + 1;
    if (stat & 2) {                                          // over the line end first
        if (lc < CYC_LINE) return 0;
        lc -= CYC_LINE;
        if (++v == LINES) v = 0;
        if (v == 160) return 0;
        stat &= ~(v == 227 ? 7u : 6u);
        if (stat >> 8 == v) { if (stat & 0x20) return 0; stat |= 4; }
        ep++;
    }
    if (lc < CYC_HDRAW || lc >= CYC_LINE) return 0;
    if (!adv) g->tick_pending = 0;
    g->tm_owed += p;
    if (v != g->vcount) {
        if (__builtin_expect(gba_pw, 0)) pw_check(g, 0);     // T153
        g->vcount = v;
        IO16(g, 0x006) = (u16)v;
        if (!(v & 31) && g->on_poll) { g->line_cycle = lc; IO16(g, 0x004) = (u16)stat; g->on_poll(g->ctx); }
    }
    g->line_cycle = lc;
    stat |= 2;
    IO16(g, 0x004) = (u16)stat;
    if (stat & 0x10) { IO16(g, 0x202) |= 2; ep++; }
    g->epoch = ep;
    if (dma && v < 160) {                                    // T136: not in VBlank lines
        if (gba_hbpal && gba_lnlog) hbpal_dma(g); else dma_trigger(g, 2);
        u32 q = g->tick_pending;
        lc += q;
        if (!g->ev_ok || g->cycles >= ev_oabs || lc >= CYC_LINE) return 2;
        g->tick_pending = 0;
        g->tm_owed += q;
        g->line_cycle = lc;
    }
    g->cycles += adv;
    u32 d = hb_dist(g, stat), o = (u32)(ev_oabs - g->cycles);
    if (o < d) d = o;
    g->ev_abs = g->cycles + d;
    g->next_event = d;
    return 1;
}

// T125: an IRQ from user, system or supervisor mode through the BIOS stub to the game's handler: enter_irq and bios_irq_fast
// in one step (same changes, same checks). The caller has seen the IRQ. Returns the cycles to the next event, *ppc = the
// handler (ARM); 0: nothing done.
GBA_HOTREL __attribute__((noinline, optimize("Os"))) u32 gba_irq_go(gba_t *g, u32 *ppc)
{
    u32 cpsr = g->cpsr, m = cpsr & 0x1F;
    if (m != 0x1F && m != 0x10 && m != 0x13 && m) return 0;   // T214: 0: after MOVS pc, lr with an empty SPSR (Colin McRae): the user bank
    u32 b = m == 0x13 ? 3 : 0, start = g->bank_r13[2] - 24, h = *(const u32a *)&g->iwram[0x7FFC] & ~3u, hr = (h >> 24) & 15;
    if ((start >> 24) != 3 || (start & 0x7FFF) > 0x7FE0 || h < 0x4000 || g->on_trace) return 0;
    u32 s32c = g->ts32[0], fx = s32c > 1 ? s32c - 1 : 0;
    u32 c = g->tick_pending + 2 * g->tn32[3] + 5 * g->ts32[3] + 3 * fx + 2 * s32c + g->tn32[hr] + g->ts32[hr] + g->tn32[0] + g->ts32[0] - 1 + 5;
    if (c >= g->next_event) return 0;
    u32 r12 = g->r[12];
    if (GBA_IRQ_LINE(g) | g->intrwait_active) r12 = gba_irq_pre(g, ppc);   // T245
    g->epoch++;                                              // enter_irq
    gba_irq_count++;
    g->bios_last = 0xE25EF004;
    g->bank_r13[b] = g->r[13]; g->bank_r14[b] = g->r[14]; g->bank_spsr[b] = g->spsr;
    g->spsr = (cpsr & 0x0FFFFFFFu) | (g->nzcv & 0xF0000000u);
    g->cpsr = (cpsr & ~0x3Fu) | 0x92;
    u32 o = start & 0x7FFC;                                  // the stub: stmfd sp!, {r0-r3, r12, lr}; mov r0, #0x04000000; ..; ldr pc
    u32 *w = (u32 *)(void *)&g->iwram[o];
    w[0] = g->r[0]; w[1] = g->r[1]; w[2] = g->r[2]; w[3] = g->r[3]; w[4] = g->r[12]; w[5] = *ppc + 4;
    g->mem_writes += 6;
    gba_rdirty_iw[o >> 8] = 0;
    gba_rdirty_iw[(o + 20) >> 8] = 0;
    g->r[0] = 0x04000000;
    g->r[12] = r12;                                          // T245
    g->r[13] = start; g->r[14] = 0x138; g->r[15] = h + 8;
    g->instructions += 5;
    g->cycles += c - g->tick_pending;
    g->tick_pending = c;
    g->brk = 0;
    *ppc = h;
    return g->next_event - c;
}

// After an I/O write that follows gba_sync: the next event again, unless the
// write left everything it depends on as gba_sync saw it (the event cache
// valid, no time passed, the cached event time the same): then gba_event_dist
// would return exactly the value gba_sync stored (ev_abs - t).
#define IO_EV_SAVE(g) u64 ev_t0 = (g)->cycles - (g)->tick_pending, ev_a0 = (g)->ev_abs
#define IO_EV_NEXT(g) do { if (!(g)->ev_ok || (g)->in_dma || (g)->cycles - (g)->tick_pending != ev_t0 || (g)->ev_abs != ev_a0) \
                               (g)->next_event = gba_event_dist(g); } while (0)

GBA_HOT bool gba_irq_pending(gba_t *g)
{
    return (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF) != 0;
}

// ------------------------------------------------------------ I/O regs --
GBA_NWS(io_read16) static u16 io_read16(gba_t *g, u32 off)
{
    off &= 0x3FE;
    g->io_mask |= off == 0x004 ? 1 : off == 0x006 ? 2 : 4;
    if (off >= 0x100 && off < 0x110 && !(off & 2)) {        // timer counter
        int n = (off - 0x100) >> 2;
        g->epoch++;                                         // value changes with time
        gba_tm_flush(g);
        return (u16)g->tm_counter[n];
    }
    if (off == 0x202 && g->irq_lazy) gba_tm_flush(g);       // T179
    if (off == 0x130)
        return g->keys;                                     // KEYINPUT (active low)
    if (off >= 0x400)
        return 0;
    return IO16(g, off);
}

// Open bus (GBATEK "GBA Unpredictable Things"): reading unused memory or a
// write-only / unused I/O word returns the recently prefetched opcode of the
// instruction doing the read (g->bus_pc): ARM [pc+8]; Thumb [pc+4] in both
// halves, in BIOS/OAM [pc+4]:[pc+6] (aligned) or [pc+2]:[pc+4], in IWRAM
// [pc+4]:[pc+2] or [pc+2]:[pc+4] (OldHI/OldLO = [pc+2], the usual case).
// Only memory that holds data: a pc in unmapped or I/O space would read open
// bus again (unmapped16 -> open_bus -> code16 ...: endless recursion, the DSi
// ARM9 hang of Froggers Adventures).
static u16 code16(gba_t *g, u32 a)
{
    u32 r = a >> 24;
    if (r == 0) return a < GBA_BIOS_SIZE ? (u16)(g->bios[a & ~1u] | g->bios[(a & ~1u) + 1] << 8) : 0;
    if (r == 1 || r == 4 || r >= 0x0E) return 0;
    return gba_read16(g, a);
}

u32 (*gba_bus_resolve)(const u32 *site);

GBA_NWS(open_bus) __attribute__((noinline)) static u32 open_bus(gba_t *g)
{
    gba_bus_fix(g);
    u32 pc = g->bus_pc, r = pc >> 24, d, *m = NULL;         // d: the two halfwords' distances from pc
    if (!(g->cpsr & 0x20)) d = 8 | 10 << 8;
    else if (r - 8 < 4) {
        // T222: Thumb code in the ROM: a constant of the instruction. Dragon Ball Z - Advance Adventure reads back DMA addresses 320 times per
        // frame (1,180 cycles each, a third of them for this fetch).
        m = ob_memo[pc >> 1 & 7];
        if (m[0] == pc) return m[1];
        d = 4 | 4 << 8;
    } else if (r == 0 || r == 7) d = pc & 2 ? 2 | 4 << 8 : 4 | 6 << 8;
    else if (r == 3) d = pc & 2 ? 2 | 4 << 8 : 4 | 2 << 8;
    else d = 4 | 4 << 8;
    u32 v = 0;
    for (int k = 0; k < 2; k++, d >>= 8) v = v >> 16 | (u32)code16(g, pc + (d & 0xFF)) << 16;
    if (m && (pc & 0x01FFFFFF) >= 0x100) { m[0] = pc; m[1] = v; }       // (not next to the clock port 0x080000C4)
    return v;
}

GBA_NWS(open_bus16) __attribute__((noinline)) static u16 open_bus16(gba_t *g, u32 a)
{
    u32 v = open_bus(g);
    return (u16)((a & 2) ? v >> 16 : v);
}

// No memory at a: unused areas read open bus; the BIOS area past our 512-byte
// BIOS reads 0 as before (the real BIOS has data there).
GBA_NWS(unmapped16) __attribute__((noinline)) static u16 unmapped16(gba_t *g, u32 a)
{
    if ((a >> 24) == 0 && a < 0x4000) return 0;
    return open_bus16(g, a);
}

// I/O words that are write-only or unused as a whole: open bus.
// (T222: DMA_CTL: count or control of a DMA channel, off = 0xB0-0xDF: (off - 0xB0) % 12 >= 8 without the division call)
#define DMA_CTL(off) (0xC30C30u >> (((off) - 0xB0) >> 1) & 1)
static bool io_open(u32 off)
{
    return (off >= 0x010 && off < 0x048) || off == 0x04C || off == 0x04E || (off >= 0x054 && off < 0x060)
        || off == 0x08C || off == 0x08E || (off >= 0x0A0 && off < 0x0B0)
        || (off >= 0x0B0 && off < 0x0E0 && !DMA_CTL(off)) || (off >= 0x0E0 && off < 0x100);
}

// A CPU read of a register: only its readable bits (GBATEK register maps;
// matches the mGBA suite "I/O read" values). Unused registers in these
// ranges read 0. Write-only registers (scroll, affine, windows, mosaic, BLDY,
// FIFO, DMA addresses) keep their old behaviour (real hardware: open bus).
// Internal users (byte writes) use io_read16 unmasked.
#ifdef GBA_IORHIST
u32 gba_iorh[0x200], gba_iorh_on;               // Mac probe: CPU I/O reads per halfword register
#endif
GBA_NWS(io_read_cpu) GBA_ARMFN __attribute__((noinline)) static u16 io_read_cpu(gba_t *g, u32 off)
{
#ifdef GBA_IORHIST
    if (gba_iorh_on) gba_iorh[(off & 0x3FE) >> 1]++;
#endif
    if (io_open(off & 0x3FE)) return open_bus16(g, off);
    u16 v = io_read16(g, off);
    off &= 0x3FE;
    switch (off) {
    case 0x008: case 0x00A: return v & 0xDFFF;                       // BG0CNT/BG1CNT: bit 13 unused
    case 0x048: case 0x04A: return v & 0x3F3F;                       // WININ/WINOUT
    case 0x050: return v & 0x3FFF;                                   // BLDCNT
    case 0x052: return v & 0x1F1F;                                   // BLDALPHA
    case 0x060: return v & 0x007F;                                   // SOUND1CNT_L
    case 0x062: case 0x068: return v & 0xFFC0;                       // duty/envelope (length write-only)
    case 0x064: case 0x06C: case 0x074: return v & 0x4000;           // frequency write-only, length flag
    case 0x070: return v & 0x00E0;                                   // SOUND3CNT_L
    case 0x072: return v & 0xE000;                                   // SOUND3CNT_H volume
    case 0x078: return v & 0xFF00;                                   // SOUND4CNT_L envelope
    case 0x07C: return v & 0x40FF;                                   // SOUND4CNT_H
    case 0x080: return v & 0xFF77;                                   // SOUNDCNT_L
    case 0x082: return v & 0x770F;                                   // SOUNDCNT_H (FIFO resets write-only)
    case 0x084: return v & 0x008F;                                   // SOUNDCNT_X (T382: with the voices that are on: psg_flags)
    case 0x066: case 0x06A: case 0x06E: case 0x076: case 0x07A: case 0x07E:
    case 0x086: case 0x08A: case 0x136: case 0x142: case 0x15A: case 0x206: case 0x20A: case 0x302:
        return 0;                                                    // unused, inside a readable block
    case 0x0B8: case 0x0C4: case 0x0D0: case 0x0DC: return 0;        // DMA counts: write-only
    case 0x0BA: case 0x0C6: case 0x0D2: return v & 0xF7E0;           // DMA0-2 control (no Game Pak DRQ)
    case 0x0DE: return v & 0xFFE0;                                   // DMA3 control
    default: return v;
    }
}

// T70: also DISPCNT and BG0-3CNT (0x00, 0x08-0x0E), only when the value changes (per-line splits by
// HBlank DMA or IRQ: 1942/1943, Advance Wars, Pinball Advance; a game that writes the same value
// gives no log entry, so no line tables).
// T70: DMA writes from 0x00 (DISPCNT, BG0-3CNT: HBlank-DMA splits). No value test here (it grew
// dma_disp by 0x4c: DSi cost); the frontend skips 0x02-0x07 and a DISPCNT log costs only its rows.
#define LNLOG_DMA(off) ((off) < 0x58u)
// io_write16 keeps the v152 test (T70e: any change there reshuffles its code: DSi Super Monkey Ball
// Jr -5 %); so CPU writes to DISPCNT/BGxCNT are not logged (IRQ splits: open, see device_logs/t70).
#ifdef __NDS__
#define LNLOG_OK_IO(off) off >= 0x10 && off < 0x58          // (no outer parentheses: the same code as before)
#else
#define LNLOG_OK_IO(off) ((off) < 0x58 && ((off) >= 0x08 || (off) == 0))   // host: also CPU writes (reference)
#endif
u32 *gba_lnlog GBA_DTCMB, gba_lnlog_n GBA_DTCMB, gba_lnlog_max GBA_DTCMB;   // v150h: DTCM   // per-line display effects (gba.h)
// Backdrop color (palette entry 0) changed by an HBlank DMA: logged as
// offset 0x58 (after the display registers) when it differs after the
// line's DMAs. pre: remember the value; post: log a change.
u32 gba_hbpal GBA_DTCMB;
GBA_NWS(lnlog_hbpal) __attribute__((noinline)) static void lnlog_hbpal(gba_t *g, bool pre)
{
    static u16 before;
    u16 v = *(const u16a *)&g->pal[0];
    if (pre) { before = v; return; }
    if (v != before && gba_lnlog_n + 2 <= gba_lnlog_max) {
        u32 *p = gba_lnlog + gba_lnlog_n;
        LNPUT(p, (u32)g->vcount << 24 | 0x58u << 16 | v, before);
#ifdef __NDS__
        if (gba_hbpal_f != g->frames) gba_lnsnap[0x2C] = before;     // T211: the first one of the frame
#endif
        gba_hbpal_f = g->frames;                            // T156
        gba_lnlog_n += LNW;
    }
}
// The same log for DMA into display registers (gba_write16/32 fast path:
// HBlank DMA), before the write: n halfwords from off.
GBA_NWS(lnlog_dma) __attribute__((noinline)) static void lnlog_dma(gba_t *g, u32 off, u32 v, int n)
{
    for (int i = 0; i < n; i++, off += 2, v >>= 16)
        if (LNLOG_DMA(off) && g->vcount < 160 && gba_lnlog_n + 2 <= gba_lnlog_max && ((v & 0xFFFF) != IO16(g, off) || LNLOG_RP(off << 16))) {
            u32 *p = gba_lnlog + gba_lnlog_n;
            LNPUT(p, (u32)g->vcount << 24 | off << 16 | (v & 0xFFFF), IO16(g, off));
            gba_lnlog_n += LNW;
        }
}
#ifdef __NDS__
// T70j: CPU writes to DISPCNT / BG0-3CNT (IRQ splits: Advance Wars [E], Pinball Advance) without a
// change in io_write16's code (any change there re-allocates the whole function: DSi -5 %). The body
// below is io_write16_core (same source, same section); io_write16 is a 16-byte ARM entry after it in
// its slot: off >= 0x10 -> the core; else io_write16_ctl (main RAM: rare) logs the change.
static void io_write16_core(gba_t *g, u32 off, u16 v) __asm__("io_write16_core") __attribute__((noinline));
void io_write16(gba_t *g, u32 off, u16 v);
__attribute__((noinline, long_call, used, section(".nwtail2"), target("thumb"), optimize("Os")))
void io_write16_ctl(gba_t *g, u32 off, u16 v)
{
    u32 o = off & 0x3FE;
    u16 old = IO16(g, o);
    u32 ln = gba_lnlog_n;                // T374: every display register comes here (rare: the first run of a store, the interpreter). o: keep the mask 0x3FE, the compiler takes it for all callers of the core
    io_write16_core(g, o, v);            // o (even, < 0x400): as all callers (GCC's bit-CP facts for the core stay)
    if ((o == 0 || o - 8 < 8) && gba_lnlog && g->vcount < 160 && gba_lnlog_n + 2 <= gba_lnlog_max && IO16(g, o) != old) {
        u32 *p = gba_lnlog + gba_lnlog_n;
        LNPUT(p, (u32)g->vcount << 24 | o << 16 | IO16(g, o), old);
        gba_lnlog_n += LNW;
    }
    if (gba_lnlog_n != ln && !(g->line_cycle >> 9)) gba_lnlog[ln] -= 1u << 24;       // T374: before cycle 512 of a line: this line (line 0: mark 255)
    __asm__ volatile("b 1f\n .space 6\n1:");       // the code behind keeps its address
}
__asm__(
    "    .section .nwram.text.io_write16_e, \"ax\", %progbits\n"
    "    .arm\n"
    "    .align 2\n"
    "    .global io_write16\n"
    "    .type io_write16, %function\n"
    "io_write16:\n"
    "    cmp r1, #0x58\n"
    "    bhs io_write16_core\n"
    "    ldr pc, 1f\n"
    "1:  .word gba_pg_write\n"                    // T389 (gba_run.c): DISPCNT page changes, then io_write16_ctl
    "    .size io_write16, . - io_write16\n"
    "    .text\n");
#define io_write16 io_write16_core
#endif
GBA_NWS(io_write16) GBA_ARMFN static void io_write16(gba_t *g, u32 off, u16 v)
{
    // Next event: recompute when an input changes (DISPSTAT, sound, FIFO
    // A/B, DMA, timers). Other registers do not move it (EVCHECK test).
    // v151r: of DMA only the controls (0xBA + 12 n; event_dist_full reads dma_dst as latched at the
    // enable edge, not SAD / DAD / count), of sound only SOUNDCNT_H / X (0x82, 0x84; not 0x80 PSG
    // volume, 0x88 bias): HBlank code rewrites DMA addresses (DBZ Taiketsu 524 recomputes per frame).
    u32 ob = off & 0x3FE;
    bool dmac = ob >= 0xB0 && ob < 0xE0 && (gba_evdma_old || (ob - 0xBA) % 12 == 0);
    // v151v: a control that is not (and was not) an enabled HBlank / FIFO channel: no input
    if (dmac && !gba_evdma_old && !(((IO16(g, ob) | v) & 0x8000) && (((IO16(g, ob) >> 12) & 3) >= 2 || ((v >> 12) & 3) >= 2))) dmac = false;
    bool sndc = ob >= 0x80 && ob < 0x90 && (gba_evdma_old || ob == 0x82 || ob == 0x84);
    if (off == 0x04 || sndc || (off >= 0xA0 && off < 0xA8) ||
        dmac || (off >= 0x100 && off < 0x110) || gba_evcache_wide) {
        gba_tm_flush(g);                                    // T126
        // TM2/TM3: the next event uses their counters and controls, not the
        // reload, and skips stopped ones (a stopped timer also ends a cascade
        // chain): a reload write, or a control write that leaves the timer
        // stopped, cannot move it (Flash save loops: 3 of 5 timer writes).
        // v152a (review E1): except a TM2 reload while TM3 counts it (below).
        u32 o = off & 0x3FE;
        bool keep = !gba_evcache_wide && (o == 0x108 || o == 0x10C ||
                    ((o == 0x10A || o == 0x10E) && !((IO16(g, o) | v) & 0x80)));
        if (!keep) g->ev_ok = 0;
    }
    { u32 o = off & 0x3FE; if (o == 0x200 || (o >= 0x102 && o <= 0x10E && (o & 3) == 2)) gba_tm_lazy(g, o, v); }   // v151g
    off &= 0x3FE;
    if (off >= 0x400)
        return;
    u16 old = IO16(g, off);
    g->epoch++;
    if (LNLOG_OK_IO(off) && gba_lnlog && g->vcount < 160 && gba_lnlog_n + 2 <= gba_lnlog_max) {
        u32 *p = gba_lnlog + gba_lnlog_n;
        LNPUT(p, (u32)g->vcount << 24 | off << 16 | v, old);   // per-line display effects (frontend)
        gba_lnlog_n += LNW;
    }
    switch (off) {
    case 0x004: IO16(g, off) = (old & 7) | (v & 0xFFF8); return;   // DISPSTAT
    case 0x006: return;                                             // VCOUNT
    case 0x202: if (g->irq_lazy) gba_tm_flush(g); IO16(g, off) &= (u16)~v; return;   // IF: ack (T179: after the owed overflows)
    case 0x130: return;
    case 0x128: sio_write(g, v); return;                            // T137
    case 0x134: IO16(g, off) = v & 0xC1FF; gba_sio_start(g); return;
    case 0x204:                                                     // WAITCNT
        // The cost tables are a function of the value only: a write of the
        // same value changes nothing (and keeps the translated code, which
        // a new t_epoch throws away). The Flash save library writes the
        // same value twice per sector: 64 times in Lazarus' save.
        // v70: SRAM wait bits only (Flash libraries switch them per access):
        // the translated code does not contain SRAM costs (xl_io reads the
        // tables at run time), so the translations stay (same t_epoch).
        IO16(g, off) = v & 0x5FFF;
        if ((v & 0x5FFF) != old) {
            u8 e = g->t_epoch;
            gba_timing_update(g);
            if (!((v ^ old) & 0x5FFC)) g->t_epoch = e;
        }
        return;
    case 0x0A0: case 0x0A2: snd_push(g, 0, v); return;              // FIFO A
    case 0x0A4: case 0x0A6: snd_push(g, 1, v); return;              // FIFO B
    case 0x082:                                                     // SOUNDCNT_H
        if (v & 0x0800) g->snd_r[0] = g->snd_n[0] = 0;              // FIFO A reset
        if (v & 0x8000) g->snd_r[1] = g->snd_n[1] = 0;              // FIFO B reset
        IO16(g, off) = v & 0x770F;
        return;
    case 0x300:
        g->io[0x300] = v & 0xFF;
        if (!(v & 0x8000)) g->halted = true;                         // HALTCNT
        return;
    }
    if (off >= 0x100 && off < 0x110) {
        int n = (off - 0x100) >> 2;
        if (!(off & 2)) {
            g->tm_reload[n] = v;
            // v152a (review E1): TM2 and TM3 running, TM3 counting TM2: the next event can be
            // TM2's jth overflow (v151i); the periods after the first use this reload.
            // (Here, not in the keep test above: io_write16's hot top keeps its code.)
            if (off == 0x108 && (IO16(g, 0x10A) & IO16(g, 0x10E) & 0x80) && (IO16(g, 0x10E) & 4)) g->ev_ok = 0;
            return;
        }
        if ((v & 0x80) && !(old & 0x80)) {                          // start: load, prescaler from 0
            g->tm_counter[n] = g->tm_reload[n];
            g->tm_last[n] = 0;
            g->tm_delay[n] = 2;                                     // counts from the 2nd cycle after the write (Monomyth timer check)
        }
        IO16(g, off) = v;
        return;
    }
    IO16(g, off) = v;
    if (off >= 0xBA && off <= 0xDE && (off - 0xBA) % 12 == 0)
        dma_control_write(g, (off - 0xBA) / 12, old, v);
}
#ifdef __NDS__
#undef io_write16                // T70j: the callers below use the entry (asm above)
#endif

#if defined(ARM9) && defined(__NDS__) && !defined(ODSI_DEV)
extern const u8 *gba_svb;                // xlate.c (T235): the save bank for native loads, NULL: not valid now
#define SVB_OFF() (gba_svb = NULL)
#else
#define SVB_OFF() ((void)0)
#endif

// ----------------------------------------------------------- flash -----
static u8 flash_read(gba_t *g, u32 a)
{
    a &= 0xFFFF;
    if (g->flash_id_mode && a < 2) {
        if (g->save_type == GBA_SAVE_FLASH64)
            return a == 0 ? 0x32 : 0x1B;                    // Panasonic 64 KB
        return a == 0 ? 0x62 : 0x13;                        // Sanyo 128 KB
    }
    return g->sram[(g->flash_bank << 16) | a];
}

GBA_NWS(flash_write) static void flash_write(gba_t *g, u32 a, u8 v)
{
    g->epoch++;
    a &= 0xFFFF;
    u8 *bank = &g->sram[g->flash_bank << 16];
    if (g->flash_cmd == 0xA0) {                             // program byte
        bank[a] &= v;
        g->flash_cmd = 0;
        g->flash_state = 0;
        return;
    }
    if (g->flash_cmd == 0xB0 && a == 0) {                   // bank switch (128 KB only)
        g->flash_bank = g->save_type == GBA_SAVE_FLASH128 ? (v & 1) : 0; SVB_OFF();
        g->flash_cmd = 0;
        g->flash_state = 0;
        return;
    }
    switch (g->flash_state) {
    case 0: if (a == 0x5555 && v == 0xAA) g->flash_state = 1; break;
    case 1: g->flash_state = (a == 0x2AAA && v == 0x55) ? 2 : 0; break;
    case 2:
        g->flash_state = 0;
        if (a == 0x5555) {
            if (v == 0x90) { g->flash_id_mode = true; SVB_OFF(); }
            else if (v == 0xF0) g->flash_id_mode = false;
            else if (v == 0x80) g->flash_cmd = 0x80;
            else if (v == 0xA0 || v == 0xB0) g->flash_cmd = v;
            else if (v == 0x10 && g->flash_cmd == 0x80) {
                memset(g->sram, 0xFF, GBA_SRAM_SIZE);
                g->flash_cmd = 0;
            }
        } else if (v == 0x30 && g->flash_cmd == 0x80) {     // sector erase
            memset(&bank[a & 0xF000], 0xFF, 0x1000);
            g->flash_cmd = 0;
        }
        break;
    }
}

// Save bus: 8 bits wide. Wider reads return the byte repeated; wider stores
// write the byte lane of the address (hardware tests save/*).
static u8 save_read8(gba_t *g, u32 a)
{
    switch (g->save_type) {
    case GBA_SAVE_SRAM: return g->sram[a & 0x7FFF];
    case GBA_SAVE_FLASH64: case GBA_SAVE_FLASH128: return flash_read(g, a);
    default: return 0xFF;
    }
}

// An "EEPROM" game (header tag) that sends an EEPROM command by DMA3 to
// 0x0E000000 (16-bit units, command length 9/17/73/81) is an SRAM-patched
// dump (e.g. Denki Blocks [E]): SRAM from now on. Not: CPU stores (SRAM
// probes), stray DMAs over the region (Super Monkey Ball Jr: 0x0FFFFFFC).
GBA_COLD static void save_eeprom_dma(gba_t *g, u32 a, u8 v)
{
    if (a != 0x0E000000 || (IO16(g, 0xDE) & 0x400)) return;
    u16 c = IO16(g, 0xDC);
    if (c == 9 || c == 17 || c == 73 || c == 81) { g->save_type = GBA_SAVE_SRAM; g->epoch++; g->sram[0] = v; }
}

GBA_NWS(save_write8) GBA_ARMFN static void save_write8(gba_t *g, u32 a, u8 v)
{
    g->save_dirty = 1;
    switch (g->save_type) {
    case GBA_SAVE_SRAM: g->epoch++; g->sram[a & 0x7FFF] = v; return;
    case GBA_SAVE_FLASH64: case GBA_SAVE_FLASH128: flash_write(g, a, v); return;
    case GBA_SAVE_EEPROM: if (g->in_dma) save_eeprom_dma(g, a, v); return;
    default: return;
    }
}

// T137: dumps whose EEPROM library was replaced by SRAM code keep the EEPROM tag: 8 bytes per block at 0x0E000000 + block * 8
// (lsrs r0, r0, #13; movs r1, #0xE0; lsls r1, r1, #20; adds r1, r0, r1). As EEPROM games their saves went nowhere: Zelda
// A Link To The Past, Street Fighter Zero 3, Driver 2, Legacy of Goku II, Rocky; Yoshi's Island stops with "corrupted",
// Go! Go! Beckham never starts. True: p (2-aligned) has this code.
bool gba_sram_patch(const u8 *p, u32 n)
{
    const u16a *h = (const u16a *)p;
    for (u32 i = 3; i < n / 2; i++)
        if (h[i] == 0x1841 && h[i - 1] == 0x0509 && h[i - 2] == 0x21E0 && h[i - 3] == 0x0B40) return true;
    return false;
}

int gba_save_type_from_tag(const char *tag)
{
    if (!strncmp(tag, "FLASH1M_", 8)) return GBA_SAVE_FLASH128;
    if (!strncmp(tag, "FLASH", 5)) return GBA_SAVE_FLASH64;   // FLASH_V, FLASH512_V
    if (!strncmp(tag, "SRAM", 4)) return GBA_SAVE_SRAM;
    if (!strncmp(tag, "EEPROM", 6)) return GBA_SAVE_EEPROM;
    return GBA_SAVE_NONE;
}

// ------------------------------------------------------------- bus -----
static u8 *region(gba_t *g, u32 a, u32 *mask)
{
    switch (a >> 24) {
    case 0x00: if (a < GBA_BIOS_SIZE) { *mask = GBA_BIOS_SIZE - 1; return g->bios; } return NULL;   // rest reads 0
    case 0x02: *mask = 0x3FFFF; return g->ewram;
    case 0x03: *mask = 0x7FFF; return g->iwram;
    case 0x05: *mask = 0x3FF; return g->pal;
    case 0x07: *mask = 0x3FF; return g->oam;
    default: return NULL;
    }
}

static inline u32 vram_off(u32 a)
{
    u32 o = a & 0x1FFFF;
    return o >= 0x18000 ? o - 0x8000 : o;
}

// ROM page not in memory (main RAM: rare; rom_at is inlined into ITCM code).
// T270: the page can be there in part (DSi: 64 KB from the SD card take 9.7 ms, half a picture and more; 4 KB 1 ms): then it has no
// entry in rom_pages, and every read of it comes here. Result: the start of the page; valid are the n bytes from o on.
#ifdef __NDS__
#define RP_BSS __attribute__((section(".bzz,\"aw\",%nobits@")))
#define RP_LATE __attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os")))
#define RP_PAD(f, n) __asm__ volatile(".pushsection .text." #f ",1,\"ax\",%progbits\n .space " #n "\n .popsection");  // the function keeps its size (cache layout)
#else
#define RP_BSS
#define RP_LATE
#define RP_PAD(f, n)
#endif
RP_BSS gba_rpart_t gba_rpart[8]; RP_BSS u32 gba_rom_n;
RP_LATE static u8 *rom_span(gba_t *g, u32 o, u32 n)
{
    u32 page = o >> 16;
    g->rom_gen++; g->brk = 1;                   // brk: refresh fetch window
    gba_rom_n = n;
    u8 *p = g->rom_miss(g->ctx, o);
    if (g->rtc && !page) gba_rtc_patch(g, p);   // cartridge port values live in page 0
    return p;
}
GBA_WARM static u8 *rom_load(gba_t *g, u32 o)   // one byte or halfword
{
    RP_PAD(rom_load, 16)
    gba_rpart_t *r = &gba_rpart[o >> 16 & 7];
    if (r->page == o >> 16 && r->left && (r->have >> (o >> 12 & 15) & 1)) { r->left--; return r->p; }
    return rom_span(g, o, 1);
}

static inline const u8 *rom_at(gba_t *g, u32 o)
{
    if (g->rom) return g->rom + o;
    u8 *p = g->rom_pages[o >> 16];
    if (!p) p = rom_load(g, o);
    return p + (o & 0xFFFF);
}
RP_LATE static const u8 *rom_at_n(gba_t *g, u32 o, u32 n)       // T270: n bytes in one page
{
    if (g->rom) return g->rom + o;
    u8 *p = g->rom_pages[o >> 16];
    if (!p) p = rom_span(g, o, n);
    return p + (o & 0xFFFF);
}

// T160: direct access for the BIOS unpackers. gba_out_span: host bytes of [a, a + bytes) in one piece of EWRAM, IWRAM or VRAM
// (half: 16-bit writes, needed for VRAM), or NULL. gba_out_done: the marks and the write count of that many plain writes.
// gba_in_seg: host bytes from a to the end of its piece of EWRAM, IWRAM or ROM page (*left of them), or NULL.
u8 *gba_out_span(gba_t *g, u32 a, u32 bytes, bool half)
{
    u32 r = a >> 24, o;
    if (half && (a & 1)) return NULL;
    if (r == 2) { o = a & 0x3FFFF; return bytes <= 0x40000 - o ? g->ewram + o : NULL; }
    if (r == 3) { o = a & 0x7FFF; return bytes <= 0x8000 - o ? g->iwram + o : NULL; }
    if (r == 6 && half) { o = a & 0x1FFFF; return o < 0x18000 && bytes <= 0x18000 - o ? g->vram + o : NULL; }
    return NULL;
}
void gba_out_done(gba_t *g, u32 a, u32 bytes, u32 writes)
{
    g->mem_writes += writes;
    if (!bytes) return;
    if ((a >> 24) == 6) {
        u32 o = a & 0x1FFFF;
        for (u32 b = o >> 10; b <= (o + bytes - 1) >> 10; b++) g->vram_dirty[b >> 5] |= 1u << (b & 31);
    } else for (u32 p = 0, n = ((a & 0xFF) + bytes - 1) >> 8; p <= n; p++) gba_rmark(a + (p << 8));
}
RP_LATE static const u8 *rom_seg(gba_t *g, u32 o, u32 *left)
{
    u32 n = 0x10000 - (o & 0xFFFF);
    if (!g->rom && !g->rom_pages[o >> 16]) n = 0x1000 - (o & 0xFFF);    // T270: a page read in part: to the end of the piece
    *left = n < g->rom_size - o ? n : g->rom_size - o;
    return rom_at(g, o);
}
RP_LATE const u8 *gba_rom_give(gba_t *g, u32 a, u32 n)                // (translated code: xlate.c rp_help): the page of a, n bytes from a on are there
{
    u32 o = a & 0x01FFFFFF;
    if (n == 1) { const u8 *p = g->rom_pages[o >> 16]; return p ? p : rom_load(g, o); }
    return rom_at_n(g, o, n) - (o & 0xFFFF);
}
RP_LATE const u8 *gba_rom_part(gba_t *g, u32 a, u32 *end)      // (the sound mixer: gba_m4a_fast)
{
    u32 o = a & 0x01FFFFFF, k = o >> 12 & 15, m = 1u << k | 1u << ((o + 1023) >> 12 & 15);
    if ((o & 0xFFFF) > 0x10000 - 1024) return NULL;
    gba_rpart_t *r = &gba_rpart[o >> 16 & 7];
    const u8 *p = r->p;
    if (!p || r->page != o >> 16 || (m & ~r->have)) p = rom_at_n(g, o, 1024) - (o & 0xFFFF);
    if (g->rom_pages[o >> 16]) return p;
    while (k < 16 && (r->have >> k & 1)) k++;
    *end = (a & ~0xFFFFu) + k * 4096;
    return p;
}
const u8 *gba_in_seg(gba_t *g, u32 a, u32 *left)
{
    u32 r = a >> 24, o;
    if (r == 2) { o = a & 0x3FFFF; *left = 0x40000 - o; return g->ewram + o; }
    if (r == 3) { o = a & 0x7FFF; *left = 0x8000 - o; return g->iwram + o; }
    *left = 0;
    if (r < 8 || r > 0xC) return NULL;
    o = a & 0x01FFFFFF;
    if (o >= g->rom_size) return NULL;
    RP_PAD(gba_in_seg, 60) RP_PAD(rom_at, 4)
    return rom_seg(g, o, left);
}

u8 *gba_rom_page0(gba_t *g) { return (u8 *)rom_at(g, 0); }
u8 *gba_rom_page0_loaded(gba_t *g) { return g->rom ? g->rom : g->rom_pages[0]; }

// DMA bulk path: source and destination each stay in one plain region
// (EWRAM, IWRAM, palette, VRAM, OAM; source also Game Pak ROM). Per unit
// exactly what gba_read16/32 + gba_write16/32 do there, without the bus
// dispatch: same addresses, mirrors, VRAM dirty bits and mem_writes count.
static inline bool dma_plain(u32 a, bool src)
{
    u32 r = a >> 24;
    return r == 2 || r == 3 || r == 5 || r == 6 || r == 7 || (src && r >= 8 && r <= 0xD);
}
// Host span of [a, a + bytes) when it is one contiguous piece of a plain
// region (no mirror wrap, VRAM below 0x18000, ROM inside one 64 KB page and
// inside the ROM). rom: may be Game Pak. Checks first, then rom_at (page miss
// side effects only for a span that is used). *vo: VRAM offset.
static __attribute__((noinline)) u8 *plain_span(gba_t *g, u32 a, u32 bytes, bool rom, u32 *vo)
{
    u32 o;
    switch (a >> 24) {
    case 0x02: o = a & 0x3FFFF; return o + bytes <= 0x40000 ? g->ewram + o : NULL;
    case 0x03: o = a & 0x7FFF; return o + bytes <= 0x8000 ? g->iwram + o : NULL;
    case 0x05: o = a & 0x3FF; return o + bytes <= 0x400 ? g->pal + o : NULL;
    case 0x07: o = a & 0x3FF; return o + bytes <= 0x400 ? g->oam + o : NULL;
    case 0x06: o = a & 0x1FFFF; *vo = o; return o + bytes <= 0x18000 ? g->vram + o : NULL;
    default:
        if (!rom || (a >> 24) < 0x08 || (a >> 24) > 0x0D) return NULL;
        o = a & 0x01FFFFFF;
        if (o + bytes > g->rom_size || (o & 0xFFFF) + bytes > 0x10000) return NULL;
        RP_PAD(plain_span, 44)
        return (u8 *)rom_at_n(g, o, bytes);
    }
}

#ifdef __NDS__
// T102: copy bytes (a multiple of 2, > 0) between halfword-aligned host spans that do not overlap.
// Source 2 bytes off the destination's word grid: whole words with shifts (reads stay in the
// words that hold source bytes).
GBA_NWS(dma_fast) __attribute__((naked, noinline, target("arm"))) static void copy_h(void *d, const void *s, u32 bytes)
{
    __asm__ volatile(
        "    tst     r0, #2\n"
        "    ldrneh  r3, [r1], #2\n"
        "    strneh  r3, [r0], #2\n"
        "    subne   r2, r2, #2\n"
        "    push    {r4-r10, lr}\n"
        "    tst     r1, #2\n"
        "    bne     5f\n"
        "    subs    r2, r2, #32\n"
        "    blo     2f\n"
        "1:  ldmia   r1!, {r3-r10}\n"
        "    subs    r2, r2, #32\n"
        "    stmia   r0!, {r3-r10}\n"
        "    bhs     1b\n"
        "2:  tst     r2, #16\n"
        "    ldmneia r1!, {r3-r6}\n"
        "    stmneia r0!, {r3-r6}\n"
        "    tst     r2, #8\n"
        "    ldmneia r1!, {r3-r4}\n"
        "    stmneia r0!, {r3-r4}\n"
        "    tst     r2, #4\n"
        "    ldrne   r3, [r1], #4\n"
        "    strne   r3, [r0], #4\n"
        "    tst     r2, #2\n"
        "    ldrneh  r3, [r1]\n"
        "    strneh  r3, [r0]\n"
        "    pop     {r4-r10, pc}\n"
        "5:  subs    r2, r2, #16\n"
        "    blo     7f\n"
        "    ldr     r3, [r1, #-2]!\n"              // the word that holds the first source halfword (high half)
        "6:  ldmib   r1!, {r4-r7}\n"
        "    subs    r2, r2, #16\n"
        "    mov     r3, r3, lsr #16\n"
        "    orr     r3, r3, r4, lsl #16\n"
        "    mov     r4, r4, lsr #16\n"
        "    orr     r4, r4, r5, lsl #16\n"
        "    mov     r5, r5, lsr #16\n"
        "    orr     r5, r5, r6, lsl #16\n"
        "    mov     r6, r6, lsr #16\n"
        "    orr     r6, r6, r7, lsl #16\n"
        "    stmia   r0!, {r3-r6}\n"
        "    mov     r3, r7\n"
        "    bhs     6b\n"
        "    add     r1, r1, #2\n"
        "7:  adds    r2, r2, #16\n"
        "    popeq   {r4-r10, pc}\n"
        "8:  ldrh    r3, [r1], #2\n"
        "    subs    r2, r2, #2\n"
        "    strh    r3, [r0], #2\n"
        "    bne     8b\n"
        "    pop     {r4-r10, pc}\n");
}
// The contiguous case of dma_fast (destination ascending, source ascending or fixed, no overlap, ROM
// source inside one loaded page). Returns the host source or NULL before any change (dma_fast then).
GBA_NWS(dma_fast) __attribute__((noinline, target("arm"))) static const u8 *plain_copy(gba_t *g, u32 s, u32 d, u32 count, bool word, bool fixed)
{
    u32 sh = word ? 2 : 1, bytes = count << sh, m = ~((1u << sh) - 1), sb = fixed ? 1u << sh : bytes, o;
    if (count - 1 >= 0x10000) return NULL;
    u32 dr = d >> 24, sr = s >> 24;
    u8 *dh; const u8 *sp;
    d &= m; s &= m;
    if (dr == 6) { o = d & 0x1FFFF; if (o + bytes > 0x18000) return NULL; dh = g->vram + o; }
    else if (dr == 7) { o = d & 0x3FF; if (o + bytes > 0x400) return NULL; dh = g->oam + o; }
    else if (dr == 5) { o = d & 0x3FF; if (o + bytes > 0x400) return NULL; dh = g->pal + o; }
    else if (dr == 3) { o = d & 0x7FFF; if (o + bytes > 0x8000) return NULL; dh = g->iwram + o; }
    else if (dr == 2) { o = d & 0x3FFFF; if (o + bytes > 0x40000) return NULL; dh = g->ewram + o; }
    else return NULL;
    u32 vo = o;
    if (sr - 8 <= 4) {                                      // 8-0xC: Game Pak (0xD can be the EEPROM)
        o = s & 0x01FFFFFF;
        if (o + sb > g->rom_size) return NULL;
        if (g->rom) sp = g->rom + o;
        else {
            sp = g->rom_pages[o >> 16];
            if (!sp || (o & 0xFFFF) + sb > 0x10000) return NULL;
            sp += o & 0xFFFF;
        }
    }
    else if (sr == 3) { o = s & 0x7FFF; if (o + sb > 0x8000) return NULL; sp = g->iwram + o; }
    else if (sr == 2) { o = s & 0x3FFFF; if (o + sb > 0x40000) return NULL; sp = g->ewram + o; }
    else if (sr == 6) { o = s & 0x1FFFF; if (o + sb > 0x18000) return NULL; sp = g->vram + o; }
    else if (sr == 5) { o = s & 0x3FF; if (o + sb > 0x400) return NULL; sp = g->pal + o; }
    else if (sr == 7) { o = s & 0x3FF; if (o + sb > 0x400) return NULL; sp = g->oam + o; }
    else return NULL;
    if (sp < dh + bytes && dh < sp + sb) return NULL;       // overlap
    if (!fixed) copy_h(dh, sp, bytes);
    else {
        u32 v = word ? *(const u32a *)sp : *(const u16a *)sp * 0x10001u, n = bytes;
        u8 *p = dh;
        if ((uintptr_t)p & 2) { *(u16a *)p = (u16)v; p += 2; n -= 2; }
        for (; n >= 16; n -= 16, p += 16) { u32a *q = (u32a *)p; q[0] = v; q[1] = v; q[2] = v; q[3] = v; }
        for (; n >= 4; n -= 4, p += 4) *(u32a *)p = v;
        if (n) *(u16a *)p = (u16)v;
    }
    g->mem_writes += word ? count * 3 : count;
    if (dr == 6) { for (u32 b = vo >> 10; b <= (vo + bytes - 1) >> 10; b++) g->vram_dirty[b >> 5] |= 1u << (b & 31); }
    else if (dr < 4) {
        u8 *mk = dr == 2 ? gba_rdirty : gba_rdirty_iw;
        for (u32 p = vo >> 8; p <= (vo + bytes - 1) >> 8; p++) mk[p] = 0;
    }
    return sp + sb - (1u << sh);
}
// One whole DMA of that kind (immediate, VBlank or HBlank; no IRQ, no other DMA running or held):
// the effects of dma_run in one pass. false: nothing changed, dma_run does it.
GBA_NWS(dma_fast) __attribute__((noinline, target("arm"))) static bool dma_quick(gba_t *g, int n, u32 cnt)
{
    u32 tm = (cnt >> 12) & 3, dc = (cnt >> 5) & 3, sc = (cnt >> 7) & 3;
    if ((cnt & 0x4000) || tm == 3 || dc == 1 || dc == 2 || (dma_active | dma_hb_held | (u32)g->in_dma) ||
        gba_dma_slow || gba_evdma_old || gba_ev_nosplit) return false;
    u32 s = g->dma_src[n], d = g->dma_dst[n], count = g->dma_cnt[n], sr = s >> 24, dr = d >> 24;
    if (sr >= 8) sc = 0;                                    // Game Pak source: always increments (0xD and up: plain_copy declines)
    if (sc & 1) { __asm__ volatile("nop"); return false; }      // T221: the size it had: xl_dma_go stays
    bool word = (cnt & 0x400) != 0;
    const u8 *last = plain_copy(g, s, d, count, word, sc != 0);
    if (!last) return false;
    if (word) dma_latch[n] = *(const u32a *)last;
    else dma_latch[n] = *(const u16a *)last * 0x10001u;
    u32 step = word ? 4 : 2;
    g->dma_src[n] = sc ? s : s + count * step;
    g->dma_dst[n] = d + count * step;
    const u8 *tn = word ? g->tn32 : g->tn16, *ts = word ? g->ts32 : g->ts16;
    u32 c = tn[sr] + tn[dr] + (count - 1) * (ts[sr] + ts[dr]) + 2;                       // dma_time
    if (sr >= 8 && !(s & (step - 1))) c += (((s + (count - 1) * step) >> 17) - (s >> 17)) * (tn[sr] - ts[sr]);
    g->cycles += c;
    g->tick_pending += c;
    if ((cnt & 0x200) && tm) {
        g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & dma_count_mask[n];
        if (dc == 3) g->dma_dst[n] = *(const u32a *)&g->io[0xB4 + 12 * n] & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
    } else {
        IO16(g, 0xBA + 12 * n) &= 0x7FFF;
        if (tm == 2) g->ev_ok = 0;
    }
    return true;
}
#endif

static bool ee_dma(gba_t *g, u32 *ps, u32 *pd, u32 count, int sctl, int dctl);
#ifdef __NDS__
#define GBA_LATEZ __attribute__((section(".latez"), noinline, target("arm")))
#else
#define GBA_LATEZ
#endif
// T243: a target past the last area (10000000h and up: a DMA that ran on from the save area; Super Monkey Ball Jr: 17,000 units per
// picture, one by one): nothing is there, only the write count and the addresses move.
// T246: the same for 00000000h-01FFFFFFh (no write reaches the BIOS).
__attribute__((always_inline)) static inline bool dma_deaf(u32 a, u32 b) { return a >> 28 ? b >> 28 != 0 : a < 0x02000000 && b < 0x02000000; }
// T246: nothing to read either (address 0 in both registers): the channel's latch stays. The sound driver of many games starts DMA1 and DMA2
// that way with 4000h words at each start of the sound: 32,768 units one by one were 4 late pictures (Ghost Rider, Harry Potter IV).
GBA_LATEZ __attribute__((optimize("Os"))) static bool dma_void(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl)
{
    s32 step = word ? 4 : 2, ds = sctl == 0 ? step : 0, dd = (dctl == 0 || dctl == 3) ? step : dctl == 1 ? -step : 0;
    u32 s = *ps, d = *pd;
    if (sctl == 1 || gba_dma_slow || s >= 0x02000000 || s + (u32)ds * (count - 1) >= 0x02000000 || !dma_deaf(d, d + (u32)dd * (count - 1))) return false;
    g->mem_writes += count * (word ? 3u : 1u);
    *ps = s + (u32)ds * count; *pd = d + (u32)dd * count;
    return true;
}
GBA_LATEZ __attribute__((optimize("Os"))) static bool dma_nowhere(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl)
{
    s32 step = word ? 4 : 2, ds = sctl == 0 ? step : 0, dd = (dctl == 0 || dctl == 3) ? step : dctl == 1 ? -step : 0;
    u32 s = *ps, d = *pd, s_end = s + (u32)ds * (count - 1), r = s >> 24;
    if (sctl == 1 || gba_dma_slow || !dma_deaf(d, d + (u32)dd * (count - 1)) || r != s_end >> 24) return false;
    if (r < 2 || r == 4 || r > 0x0D) return false;              // as dma_plain
    g->mem_writes += count * (word ? 3u : 1u);
    *ps = s + (u32)ds * count; *pd = d + (u32)dd * count;
    return true;
}
// T243: a fixed source in whole words (memcpy of 4 bytes was a call that copied byte by byte: Army Men Advance, a million per minute).
GBA_LATEZ static void dma_fill(u8 *p, const u8 *sh, u32 n, bool word, u32 da)
{
    u32 v = word ? *(const u32a *)sh : *(const u16a *)sh * 0x10001u;
    if (da & 2 && !word) { *(u16a *)p = (u16)v; p += 2; n -= 2; }
    for (; n >= 16; n -= 16, p += 16) { ((u32a *)p)[0] = v; ((u32a *)p)[1] = v; ((u32a *)p)[2] = v; ((u32a *)p)[3] = v; }
    for (; n >= 4; n -= 4, p += 4) *(u32a *)p = v;
    if (n) *(u16a *)p = (u16)v;
}
#ifdef __NDS__
__attribute__((naked, used, section(".late9.dma"), noinline)) static void dma_fast_pad(void) { __asm__(".space 108"); }   // T243: dma_fast is smaller: what follows stays
__attribute__((section(".late9.dma"), noinline))            // T102: rare now (page crossing, overlap, descending)
#endif
static bool dma_fast(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl)
{
    if (g->save_type == GBA_SAVE_EEPROM && ((*ps >> 24) == 0x0D || (*pd >> 24) == 0x0D))
        return !word && !gba_dma_slow && ee_dma(g, ps, pd, count, sctl, dctl);    // serial chip (T177)
    if ((*pd >> 24) == 0x04) {                                    // v144: display registers (DMA only, not BIOS copies)
#ifdef __NDS__
#endif
        return g->in_dma && !gba_dmadisp_off && dma_disp(g, ps, pd, count, word, sctl, dctl);
    }
    int step = word ? 4 : 2;
    s32 ds = sctl == 0 ? step : sctl == 1 ? -step : 0;
    s32 dd = (dctl == 0 || dctl == 3) ? step : dctl == 1 ? -step : 0;
    u32 s = *ps, d = *pd;
    u32 s_end = s + (u32)(ds * (s32)(count - 1)), d_end = d + (u32)(dd * (s32)(count - 1));
    if (d >> 28 || d < 0x02000000) return dma_nowhere(g, ps, pd, count, word, sctl, dctl);
    if (!dma_plain(s, true) || (s >> 24) != (s_end >> 24) || !dma_plain(d, false) || (d >> 24) != (d_end >> 24))
        return false;
    // Contiguous case (ascending destination; ascending or fixed source, no
    // overlap): one copy or fill. Same bytes, mem_writes and VRAM dirty bits.
    if (count && !gba_dma_slow && dd == step && (ds == step || ds == 0)) {
        u32 sa = word ? s & ~3u : s & ~1u, da = word ? d & ~3u : d & ~1u, bytes = count * (u32)step;
        u32 sb = ds ? bytes : (u32)step, vo = 0, vs = 0;
        bool src_ok = (sa >> 24) != 0x06 || ((sa & 0x1FFFF) + sb <= 0x18000);
        bool dst_ok = (da >> 24) >= 0x02 && (da >> 24) <= 0x07 && (da >> 24) != 0x04;
        if (src_ok && dst_ok) {
            u8 *dh = plain_span(g, da, bytes, false, &vo);
            u8 *sh = dh && (sa >> 24) < 0x08 ? plain_span(g, sa, sb, false, &vs) : NULL;
            bool overlap = sh && sh < dh + bytes && dh < sh + sb;
            if (dh && (sa >> 24) >= 0x08 && !overlap) sh = plain_span(g, sa, sb, true, &vs);
            // A Game Pak source over 64 KB page boundaries (BeatBeast: 46 KB
            // of tiles per frame from 086ee450): one copy per page (before:
            // the per-unit loop, 38 % of the DSi time). Same bytes.
            bool paged = false;
            if (dh && !sh && ds && (sa >> 24) >= 0x08 && (sa & 0x01FFFFFF) + bytes <= g->rom_size) { sh = dh; paged = true; }
            if (dh && sh && !overlap) {
                if (paged) {
                    u32 o = sa & 0x01FFFFFF;
                    for (u32 done = 0; done < bytes; ) {
                        u32 n = 0x10000 - ((o + done) & 0xFFFF);
                        if (n > bytes - done) n = bytes - done;
                        memcpy(dh + done, rom_at_n(g, o + done, n), n);
                        done += n;
                    }
                } else if (ds) memcpy(dh, sh, bytes);
                else dma_fill(dh, sh, bytes, word, da);
                g->mem_writes += count * (word ? 3u : 1u);
                if ((da >> 24) == 2 || (da >> 24) == 3) gba_rmark_host(g->ewram, dh, bytes);
                if ((da >> 24) == 0x06)
                    for (u32 b = vo >> 10; b <= (vo + bytes - 1) >> 10; b++) g->vram_dirty[b >> 5] |= 1u << (b & 31);
                *ps = s + (u32)ds * count; *pd = d + (u32)dd * count;
                return true;
            }
        }
    }
#if !defined(__NDS__)
    {   // probe diagnostics: DMA bulk calls that take the per-unit loop
        extern void gba_dbg_slow(u32 s, u32 d, u32 count, bool word, int sctl, int dctl);
        gba_dbg_slow(s, d, count, word, sctl, dctl);
    }
#endif
    u32 sr = s >> 24, dr = d >> 24, smask = 0, dmask = 0;
    u8 *sp = (sr >= 8) ? NULL : sr == 6 ? g->vram : region(g, s, &smask);
    u8 *dp = dr == 6 ? g->vram : region(g, d, &dmask);
    if ((sr < 8 && sr != 6 && !sp) || (dr != 6 && !dp)) return false;
    for (u32 i = 0; i < count; i++) {
        for (int h = 0; h < (word ? 2 : 1); h++) {
            u32 a = (word ? (s & ~3u) : (s & ~1u)) + 2 * (u32)h, v;
            if (sr >= 8) {                                        // gba_read16: Game Pak
                u32 o = a & 0x01FFFFFF;
                if (o + 1 < g->rom_size) { const u8 *p = rom_at(g, o); v = p[0] | p[1] << 8; }
                else v = (u16)(o >> 1);
            } else if (sr == 6) { u32 o = vram_off(a); v = g->vram[o] | g->vram[o + 1] << 8; }
            else v = sp[a & smask] | sp[(a + 1) & smask] << 8;
            u32 w = (word ? (d & ~3u) : (d & ~1u)) + 2 * (u32)h;  // gba_write16
            g->mem_writes++;
            switch (dr) {
            case 0x02: *(u16a *)&g->ewram[w & 0x3FFFE] = (u16)v; gba_rmark(w); break;
            case 0x03: *(u16a *)&g->iwram[w & 0x7FFE] = (u16)v; gba_rmark(w); break;
            case 0x05: *(u16a *)&g->pal[w & 0x3FE] = (u16)v; break;
            case 0x06: { u32 o = vram_off(w) & ~1u; *(u16a *)&g->vram[o] = (u16)v; g->vram_dirty[o >> 15] |= 1u << ((o >> 10) & 31); break; }
            default: *(u16a *)&g->oam[w & 0x3FE] = (u16)v; break;
            }
        }
        if (word) g->mem_writes++;                                // gba_write32 counts once more
        s += (u32)ds; d += (u32)dd;
    }
    (void)dmask;
    *ps = s; *pd = d;
    return true;
}

// T206: n halfwords, both addresses up (Banjo Pilot: 18 per line; the general loop below took ~130 cycles for each). at: line << 24 |
// offset << 16, lg: the line log or NULL (room for 2 * n words). Returns the end of the log.
#ifdef __NDS__
__attribute__((section(".nwtail"), noinline, target("arm"), optimize("O2")))
#endif
static u32 *dma_disp_up(u16 *io, const u16a *s, u32 n, u32 at, u32 *lg)
{
    if (!lg) { do *io++ = *s++; while (--n); return lg; }
    do {
        u32 v = *s++, o = *io;
        if (v != o || LNLOG_RP(at)) LNPUT(lg, at | v, o);
        *io++ = (u16)v;
        at += 2u << 16;
    } while (--n);
    return lg;
}

// v144: DMA from EWRAM / IWRAM into display registers (HBlank DMA: scroll,
// affine, windows, blending on every line). The per-unit loop did
// gba_read + gba_write + lnlog_dma calls per unit (Beckham: dma_run,
// gba_read16, gba_write16, lnlog_dma 16 % of DSi time). Same effects as
// gba_write16/32 for these registers (see there): value, epoch, mem_writes,
// line log (dma_run sets the latch from the last unit, as for every bulk
// copy). Called from dma_fast (dma_run in ITCM unchanged). false: other
// cases (the per-unit loop).
GBA_NWTAIL __attribute__((noinline)) static bool dma_disp(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl)
{
    u32 s = *ps, d = *pd, sr = s >> 24, step = word ? 4 : 2;
    if ((sr != 2 && sr != 3) || (sctl != 0 && sctl != 2) || dctl == 1 || !count) return false;
    s32 dd = dctl == 2 ? 0 : (s32)step, ds = sctl == 2 ? 0 : (s32)step;
    u32 d_end = d + (u32)dd * (count - 1), s_end = s + (u32)ds * (count - 1);
    u32 lim = word ? 0x58 : 0x56, m = word ? 0x3FC : 0x3FE;        // T206: the word 0x54 too (BLDY and an unused halfword)
    bool all = (d & m) == 0 && ds && dd && count * step > 8;     // T206: from DISPCNT on (Dr. Mario & Puzzle League: 0x00-0x57 on every line)
    if ((d_end >> 24) != 0x04 || (d & 0x00FFFFFF) >= 0x400 || (d_end & 0x00FFFFFF) >= 0x400 ||
        ((d & m) < 0x08 && !all) || (d_end & m) >= lim || (s_end >> 24) != sr) return false;
    const u8 *base = sr == 2 ? g->ewram : g->iwram;
    u32 smask = sr == 2 ? 0x3FFFF : 0x7FFF;
    u32 *lg = gba_lnlog, ln = gba_lnlog_n, lmax = gba_lnlog_max;
    bool log = lg && g->vcount < 160;
    u32 vc = (u32)g->vcount << 24;
    if (ds && dd) {                                               // T206 (every offset is below 0x58: LNLOG_DMA)
        u32 n = word ? 2 * count : count, so = s & smask & ~(step - 1);
        if (so + 2 * n <= smask + 1 && (!log || ln + 2 * n <= lmax)) {
            const u16a *q = (const u16a *)&base[so];
            u32 k = 0;
            if (all) {                                            // the first four do not change: DISPCNT, 0x02, DISPSTAT (its status bits stay), VCOUNT (read only)
                if (q[0] != IO16(g, 0) || q[1] != IO16(g, 2) || ((q[2] ^ IO16(g, 4)) & 0xFFF8)) return false;
                k = 4;
            }
            u32 *e = dma_disp_up(&IO16(g, (d & m) + 2 * k), q + k, n - k, vc | ((d & m) + 2 * k) << 16, log ? lg + ln : NULL);
            if (log) gba_lnlog_n = (u32)(e - lg);
            g->mem_writes += count; g->epoch += n;
            *ps = s + step * count; *pd = d + step * count;
            return true;
        }
    }
    if (all) return false;
    for (u32 i = 0; i < count; i++, s += (u32)ds, d += (u32)dd) {
        u32 off = d & m, v;
        if (word) v = *(const u32a *)&base[(s & ~3u) & smask];
        else v = *(const u16a *)&base[(s & ~1u) & smask];
        g->mem_writes++;
        for (u32 h = 0; h < (word ? 2u : 1u); h++, off += 2, v >>= 16) {
            if (log && LNLOG_DMA(off) && ln + 2 <= lmax && ((v & 0xFFFF) != IO16(g, off) || LNLOG_RP(off << 16))) {
                u32 *p = lg + ln;
                LNPUT(p, vc | off << 16 | (v & 0xFFFF), IO16(g, off));
                ln += LNW;
            }
            IO16(g, off) = (u16)v;
            g->epoch++;
        }
    }
    gba_lnlog_n = ln;
    *ps = s; *pd = d;
    return true;
}

// Bulk copy/fill for the BIOS (CpuSet/CpuFastSet), ascending: false if a
// region is not plain (the caller uses the bus then).
bool gba_copy_plain(gba_t *g, u32 s, u32 d, u32 count, bool word, bool fixed_src)
{
    if (!count) return true;
#ifdef __NDS__
    if (!gba_dma_slow && plain_copy(g, s, d, count, word, fixed_src)) return true;
#endif
    return dma_fast(g, &s, &d, count, word, fixed_src ? 2 : 0, 0);
}

static inline bool rom_addr(u32 a) { return (a >> 24) >= 0x08 && (a >> 24) <= 0x0D; }

// BIOS read protection: from outside the BIOS a read returns the last
// BIOS fetch (r[15] = pc + 8 / pc + 4 of the running instruction).
static inline bool bios_locked(const gba_t *g, u32 a)
{
    return (a >> 24) == 0 && a < 0x4000 && g->r[15] >= 0x4000 + 8;
}

#if defined(ODSI_IPROF) && defined(ARM9)
u32 gba_bus_cnt[2][16];                                       // IPROF: slow-path accesses [write][region]
#define BUSCNT(w, a) (gba_bus_cnt[w][((a) >> 24) & 15]++)
#else
#define BUSCNT(w, a) do { } while (0)
#endif
GBA_COLDIT u8 gba_read8(gba_t *g, u32 a)
{
    BUSCNT(0, a);
    if (bios_locked(g, a)) return (u8)(g->bios_last >> ((a & 3) * 8));
    if (rom_addr(a)) {
        u32 o = a & 0x01FFFFFF;
        return o < g->rom_size ? *rom_at(g, o) : (u8)((o >> 1) >> ((o & 1) * 8));
    }
    if ((a >> 24) == 0x04 && (a & 0x00FFFFFF) >= 0x400) { u16 v = open_bus16(g, a); return (a & 1) ? v >> 8 : v & 0xFF; }   // no register there
    if ((a >> 24) == 0x04) {
        gba_sync(g);
        g->brk = 1;                     // timing moved: interpreters reload their event countdown
        g->io_reads++;
        u16 v = io_read_cpu(g, a & 0x3FF);
        return (a & 1) ? v >> 8 : v & 0xFF;
    }
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F)
        return save_read8(g, a);
    if ((a >> 24) == 0x06)
        return g->vram[vram_off(a)];
    u32 m;
    u8 *p = region(g, a, &m);
    if (!p) { u16 v = unmapped16(g, a & ~1u); return (a & 1) ? v >> 8 : v & 0xFF; }
    return p[a & m];
}

// Serial EEPROM saves (GBATEK "GBA Cart Backup EEPROM"): one bit per 16-bit
// access at 0x0D000000.. (Game Paks over 16 MB: only 0x0DFFFF00..), driven by
// DMA3. Read request "11" + address + "0", then 68 bits (4 ignored, 64 data,
// MSB first). Write "10" + address + 64 data bits + "0", then the chip reads
// 1 (ready). A command is complete when the game reads: its length gives the
// address width (6: 512 B, 14: 8 KB). Data in g->sram. Writes finish at once.
// All of it runs from main RAM (rare; ITCM is full).
static struct { u8 n, rpos, reading; u16 raddr; u8 in[112]; } ee;   // in: up to two commands (write + read request: 98 bits)

void gba_eeprom_reset(void) { memset(&ee, 0, sizeof(ee)); }
GBA_NWTAIL_ST void *gba_eeprom_state(u32 *n) { *n = sizeof(ee); return &ee; }

static bool ee_at(const gba_t *g, u32 a)
{
    return g->save_type == GBA_SAVE_EEPROM && (a >> 24) == 0x0D && (g->rom_size <= 0x1000000 || a >= 0x0DFFFF00);
}

// Length of the command at bit p for address width w (0: not one).
static u32 ee_len(u32 p, u32 n, u32 w)
{
    if (n - p < 2) return 0;
    u32 cmd = ee.in[p] << 1 | ee.in[p + 1], l = cmd == 3 ? w + 3 : cmd == 2 ? w + 67 : 0;
    return l && l <= n - p ? l : 0;
}
// Can bits p..n be split into whole commands of width w? (a read request only last)
static bool ee_split(u32 p, u32 n, u32 w)
{
    while (p < n) {
        u32 l = ee_len(p, n, w);
        if (!l || (ee.in[p] && ee.in[p + 1] && p + l != n)) return false;
        p += l;
    }
    return true;
}
// Runs the bits written since the last read. Usually one command; a game
// that polls "ready" elsewhere (Denki Blocks: at 0x0E000000) sends a write
// and then a read request before it reads: both run, in order.
__attribute__((noinline)) static void ee_command(gba_t *g)
{
    u32 n = ee.n;
    ee.n = 0;
    u32 w = ee_split(0, n, 6) ? 6 : ee_split(0, n, 14) ? 14 : 0;
    if (!w) return;                                 // not a command
    for (u32 p = 0, l; p < n; p += l) {
        l = ee_len(p, n, w);
        u32 addr = 0;
        for (u32 i = 0; i < w; i++) addr = addr << 1 | ee.in[p + 2 + i];
        addr &= 0x3FF;
        if (ee.in[p + 1]) {                         // "11": read request
            ee.raddr = (u16)addr; ee.reading = 1; ee.rpos = 0;
            continue;
        }
        const u8 *q = &ee.in[p + 2 + w]; u8 *d = &g->sram[(addr * 8) & 0x1FFF];
        for (u32 b = 0; b < 8; b++, q += 8)         // "10": write (T236: unrolled)
            *d++ = (u8)(q[0] << 7 | q[1] << 6 | q[2] << 5 | q[3] << 4 | q[4] << 3 | q[5] << 2 | q[6] << 1 | q[7]);
        g->save_dirty = 1;
    }
}

__attribute__((noinline)) static void ee_write_bit(u32 bit)
{
    if (ee.n >= sizeof(ee.in)) ee.n = 0;
    ee.in[ee.n++] = (u8)(bit & 1);
    ee.reading = 0;
}

__attribute__((noinline)) static u16 ee_read_bit(gba_t *g)
{
    if (ee.n) ee_command(g);
    if (!ee.reading) return 1;                      // ready
    u32 p = ee.rpos++;
    if (ee.rpos >= 68) ee.reading = 0;
    if (p < 4) return 0;
    u32 k = p - 4;
    return (g->sram[(ee.raddr * 8 + k / 8) & 0x1FFF] >> (7 - (k & 7))) & 1;
}

// T177: DMA of halfwords between RAM and the chip in one step (73 to 90 units per 8 bytes; one bus call each, ~400 DS cycles:
// Tony Hawk 4 and ~30 more games read the whole chip at the start and in menus, 10 frames at half speed). Same result as
// gba_read16/gba_write16 per unit: neither syncs here. false: not this shape, nothing done.
#ifdef __NDS__
__attribute__((section(".late9x"), noinline, optimize("O2")))
#endif
static bool ee_dma(gba_t *g, u32 *ps, u32 *pd, u32 count, int sctl, int dctl)
{
    bool rd = (*ps >> 24) == 0x0D;
    u32 ra = (rd ? *pd : *ps) & ~1u, ea = rd ? *ps : *pd, rr = ra >> 24, by = count * 2;
    if (rr - 2u > 1 || sctl != 0 || !(rd ? dctl == 0 : dctl == 0 || dctl == 2 || dctl == 3)) return false;
    u32 size = rr == 2 ? GBA_EWRAM_SIZE : GBA_IWRAM_SIZE, o = ra & (size - 1);
    if (by > size - o || !ee_at(g, ea) || (dctl != 2 && !ee_at(g, ea + by - 2))) return false;
    u16a *m = (u16a *)((rr == 2 ? g->ewram : g->iwram) + o);
    u32 v = 0;
    if (rd) {
        if (ee.n) ee_command(g);
        u32 i = 0;
        if (ee.reading && !ee.rpos && count >= 68) {    // the whole answer: 4 zeros, 8 bytes, MSB first
            const u8 *b = &g->sram[(ee.raddr * 8) & 0x1FFF]; u16a *q = m;
            *q++ = 0; *q++ = 0; *q++ = 0; *q++ = 0;
            if (!((u32)(uintptr_t)q & 2)) {         // T236: two units per word
                u32a *z = (u32a *)(void *)q;
                for (u32 k = 0; k < 8; k++, z += 4) {
                    u32 x = b[k];
                    z[0] = (x >> 7) | (x << 10 & 0x10000); z[1] = (x >> 5 & 1) | (x << 12 & 0x10000);
                    z[2] = (x >> 3 & 1) | (x << 14 & 0x10000); z[3] = (x >> 1 & 1) | (x << 16 & 0x10000);
                }
            } else for (u32 k = 0; k < 8; k++) for (u32 x = b[k], j = 0; j < 8; j++, x <<= 1) *q++ = (x >> 7) & 1;
            v = b[7] & 1; i = 68; ee.rpos = 68; ee.reading = 0;
        }
        for (; i < count; i++) {
            v = 1;                                  // ready
            if (ee.reading) {
                u32 p = ee.rpos++;
                if (ee.rpos >= 68) ee.reading = 0;
                v = p < 4 ? 0 : (g->sram[(ee.raddr * 8 + (p - 4) / 8) & 0x1FFF] >> (7 - ((p - 4) & 7))) & 1;
            }
            m[i] = (u16)v;
        }
        gba_rmark_host(g->ewram, (const u8 *)m, by);
    } else {
        u32 k = ee.n, i = 0;
        if (k + count <= sizeof(ee.in)) {           // T236: no wrap
            const u16a *q = m, *z = m + count; u8 *d = &ee.in[k];
            while (q < z) { v = *q++; *d++ = (u8)(v & 1); }
            k += count; i = count;
        }
        for (; i < count; i++) {
            v = m[i];
            if (k >= sizeof(ee.in)) k = 0;
            ee.in[k++] = (u8)(v & 1);
        }
        ee.n = (u8)k; ee.reading = 0;
    }
    g->mem_writes += count;
    ee_last = v + 1;
    *ps += by;
    if (dctl != 2) *pd += by;
    return true;
}

// 0x0D region of an EEPROM game: the chip, else ROM data (over 16 MB).
__attribute__((noinline)) static u16 cart_read16(gba_t *g, u32 a)
{
    if (ee_at(g, a)) return ee_read_bit(g);
    u32 o = a & 0x01FFFFFF;
    if (o + 1 < g->rom_size) { const u8 *p = rom_at(g, o); return p[0] | p[1] << 8; }
    return (u16)(o >> 1);
}

// Writes into ROM space: the EEPROM (serial bit) or the cartridge port (clock).
__attribute__((noinline)) static void cart_write16(gba_t *g, u32 a, u16 v)
{
    if (ee_at(g, a)) ee_write_bit(v);
    else if (g->rtc) gba_rtc_write(g, a, v);
}

// v148v: a CPU I/O load without gba_sync / brk (translated code, xl_io_do): only for
// registers that change at events alone (IE, IF, IME, DMA control), with no event due
// in the cycles not yet ticked (the caller checks). Same value and io_reads count as
// gba_read8/16/32.
GBA_NWS(gba_io_read_ns) u32 gba_io_read_ns(gba_t *g, u32 a, u32 size)
{
    a &= 0x3FF;
    if (size == 4) { a &= ~3u; g->io_reads += 2; return io_read_cpu(g, a) | (u32)io_read_cpu(g, a + 2) << 16; }
    g->io_reads++;
    u16 v = io_read_cpu(g, a & ~1u);
    return size == 2 ? v : (a & 1) ? v >> 8 : v & 0xFF;
}

GBA_THUMB(".itcm.text.gba") u16 gba_read16(gba_t *g, u32 a)
{
    BUSCNT(0, a);
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F)
        return save_read8(g, a) * 0x0101;
    a &= ~1u;
    if (bios_locked(g, a)) return (u16)(g->bios_last >> ((a & 2) * 8));
    if (rom_addr(a)) {
        if (__builtin_expect((a >> 24) == 0x0D, 0) && g->save_type == GBA_SAVE_EEPROM) return cart_read16(g, a);
        u32 o = a & 0x01FFFFFF;
        if (o + 1 < g->rom_size) { const u8 *p = rom_at(g, o); return p[0] | p[1] << 8; }
        return (u16)(o >> 1);
    }
    if ((a >> 24) == 0x04 && (a & 0x00FFFFFF) >= 0x400) return open_bus16(g, a);   // no register there
    if ((a >> 24) == 0x04) {
        gba_sync(g);
        g->brk = 1;                     // timing moved: interpreters reload their event countdown
        g->io_reads++;
        return io_read_cpu(g, a & 0x3FF);
    }
    if ((a >> 24) == 0x06) {
        u32 o = vram_off(a);
        return g->vram[o] | g->vram[o + 1] << 8;
    }
    u32 m;
    u8 *p = region(g, a, &m);
    if (!p) return unmapped16(g, a);
    return p[a & m] | p[(a + 1) & m] << 8;
}

// T150: a CPU word read of the serial chip's area. No transfer is a CPU word read (the save library uses DMA and 16-bit polls), so
// the chip drives nothing and the bus keeps the address, as past the end of a ROM (GBATEK "GBA Unpredictable Things": address / 2).
// We gave 0001 0001 (ready). Justice League Chronicles walks a list past its end over such addresses to the first zero word:
// with 1 it came into the save area, 3 bytes per step through 32 MB: a black screen after "Press Start".
GBA_NWS(cart_read32) __attribute__((noinline)) static u32 cart_read32(gba_t *g, u32 a)
{
    if (g->save_type != GBA_SAVE_EEPROM || g->in_dma || (a & 0x01FFFFFF) < g->rom_size) return gba_read16(g, a) | (u32)gba_read16(g, a + 2) << 16;
    return ((a >> 1) & 0xFFFF) | ((a >> 1) + 1) << 16;
}
#if defined(ARM9) && !defined(ODSI_DEV)
__attribute__((section(".late9"), target("arm"), noinline)) u32 gba_read32(gba_t *g, u32 a)   // T214: main RAM (rare)
#else
GBA_HOTD u32 gba_read32(gba_t *g, u32 a)   // release ITCM; DEV main RAM (DEV ITCM room for the stubs)
#endif
{
    BUSCNT(0, a);
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F)
        return save_read8(g, a) * 0x01010101u;
    a &= ~3u;
    if (__builtin_expect((a >> 24) == 0x0D, 0)) return cart_read32(g, a);
    return gba_read16(g, a) | (u32)gba_read16(g, a + 2) << 16;
}

GBA_NWS(gba_write8) GBA_WARM void gba_write8(gba_t *g, u32 a, u8 v)   // main RAM: RAM byte writes are inline (wr8, stubs)
{
    BUSCNT(1, a);
    g->mem_writes++;
    switch (a >> 24) {
    case 0x02: g->ewram[a & 0x3FFFF] = v; gba_rmark(a); return;
    case 0x03: g->iwram[a & 0x7FFF] = v; gba_rmark(a); return;
    case 0x04: {
        if ((a & 0x00FFFFFF) >= 0x400) return;             // no register there
        gba_sync(g);
        g->brk = 1;                     // timing moved: interpreters reload their event countdown
        u32 off = a & 0x3FF;
        if (off == 0x301) {                                 // HALTCNT (byte)
            g->io[0x301] = v;
            g->halted = true;
            io_notify(g, a, v, 1);
            g->next_event = gba_event_dist(g);
            return;
        }
        if (off == 0x202 || off == 0x203) {                 // IF byte ack
            if (g->irq_lazy) gba_tm_flush(g);               // T179
            g->io[off] &= ~v;
            return;
        }
        if (off == 0x300) {                                 // v123: POSTFLG byte (not HALTCNT: no halt)
            g->io[0x300] = v;
            io_notify(g, a, v, 1);
            return;
        }
        // v123: timer reload bytes merge with the reload, not the running counter.
        u16 cur = (off >= 0x100 && off < 0x110 && !(off & 2)) ? (u16)g->tm_reload[(off - 0x100) >> 2] : io_read16(g, off & ~1u);
        u16 nv = (off & 1) ? (cur & 0x00FF) | (v << 8) : (cur & 0xFF00) | v;
        io_write16(g, off & ~1u, nv);
        io_notify(g, a, v, 1);
        g->next_event = gba_event_dist(g);
        return;
    }
    case 0x05: { u32 o = a & 0x3FE; g->pal[o] = v; g->pal[o + 1] = v; return; }
    case 0x06: {
        u32 o = vram_off(a) & ~1u;
        if (o >= ((IO16(g, 0) & 7) >= 3 ? 0x14000u : 0x10000u)) return;   // OBJ tiles: byte writes ignored
        g->vram[o] = v; g->vram[o + 1] = v; g->vram_dirty[o >> 15] |= 1u << ((o >> 10) & 31); return;
    }
    case 0x07: return;                                      // byte writes ignored
    case 0x0E: case 0x0F: save_write8(g, a, v); return;
    default: return;
    }
}

GBA_NWT2 void gba_write16(gba_t *g, u32 a, u16 v)
{
    BUSCNT(1, a);
    g->mem_writes++;
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F) {
        save_write8(g, a, (u8)(v >> ((a & 1) * 8)));
        return;
    }
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: *(u16a *)&g->ewram[a & 0x3FFFE] = v; gba_rmark(a); return;
    case 0x03: *(u16a *)&g->iwram[a & 0x7FFE] = v; gba_rmark(a); return;
    case 0x04:
        if ((a & 0x00FFFFFF) >= 0x400) return;             // no register there
        // DMA into display registers (scroll, affine, windows, blending:
        // 0x08-0x55; HBlank DMA does this every line): they change nothing
        // but the picture, and the DMA already runs in event order: no sync.
        if (g->in_dma && (a & 0x3FE) >= 0x08 && (a & 0x3FE) < 0x58) {   // T148: 0x56 (nothing there) as the high half of a word to 0x54: FF VI
            if (gba_lnlog && (a & 0x3FE) != 0x56) lnlog_dma(g, a & 0x3FE, v, 1);   // per-line display effects (frontend)
            IO16(g, a & 0x3FE) = v; g->epoch++; return;
        }
        // Sound DMA into FIFO A/B with nothing pending (no earlier DMA's
        // time to tick): the sync would do nothing, and the DMA end
        // invalidates the next event (dma_run): no sync, no event computation.
        if (g->in_dma && (a & 0x3F8) == 0xA0 && !g->tick_pending && !gba_ev_nosplit) { io_write16(g, a & 0x3FF, v); io_notify(g, a, v, 2); return; }
        gba_sync(g);
        g->brk = 1;                     // timing moved: interpreters reload their event countdown
        IO_EV_SAVE(g);
        io_write16(g, a & 0x3FF, v);
        io_notify(g, a, v, 2);
        IO_EV_NEXT(g);
        return;
    case 0x05: *(u16a *)&g->pal[a & 0x3FE] = v; return;
    case 0x06: { u32 o = vram_off(a) & ~1u; *(u16a *)&g->vram[o] = v; g->vram_dirty[o >> 15] |= 1u << ((o >> 10) & 31); return; }
    case 0x07: *(u16a *)&g->oam[a & 0x3FE] = v; return;
    default: cart_write16(g, a, v); return;                  // ROM space: EEPROM, cartridge port (clock)
    }
}

GBA_NWT3 void gba_write32(gba_t *g, u32 a, u32 v)
{
    BUSCNT(1, a);
    g->mem_writes++;
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F) {
        save_write8(g, a, (u8)(v >> ((a & 3) * 8)));
        return;
    }
    a &= ~3u;
    if ((a >> 24) == 0x04 && (a & 0x00FFFFFF) >= 0x400) return;   // no register there
    if ((a >> 24) == 0x04) {
        if (g->in_dma && (a & 0x3FC) >= 0x08 && (a & 0x3FC) < 0x54) {   // see gba_write16
            if (gba_lnlog) lnlog_dma(g, a & 0x3FC, v, 2);
            IO16(g, a & 0x3FC) = (u16)v; IO16(g, (a & 0x3FC) + 2) = (u16)(v >> 16); g->epoch += 2; return;
        }
        if (g->in_dma && (a & 0x3F8) == 0xA0 && !g->tick_pending && !gba_ev_nosplit) {        // see gba_write16 (sound FIFO)
            io_write16(g, a & 0x3FF, (u16)v);
            io_write16(g, (a + 2) & 0x3FF, (u16)(v >> 16));
            io_notify(g, a, v, 4);
            return;
        }
        gba_sync(g);
        g->brk = 1;                     // timing moved: interpreters reload their event countdown
        IO_EV_SAVE(g);
        io_write16(g, a & 0x3FF, (u16)v);
        io_write16(g, (a + 2) & 0x3FF, (u16)(v >> 16));
        io_notify(g, a, v, 4);
        IO_EV_NEXT(g);
        return;
    }
    gba_write16(g, a, (u16)v);
    gba_write16(g, a + 2, (u16)(v >> 16));
}

#ifdef __NDS__
// T79 (board T78): a native store to DMA CNT_H (16-bit at 0xBA + 12 n, or CNT_L + CNT_H as one word at
// 0xB8 + 12 n) that starts an immediate DMA. The DMA register leaf (odsi_xl_dma, xl_io.s) sends it here
// through xl_dmago (asm below) after its own checks (no irq_lazy / hbl_lazy / prefetch, no event due in
// the cycles not yet ticked). xl_dma_go: the same checks as xl_dma_ok (xlate.c, immediate start), then
// the old route's effects without its layers (odsi_xl_io frame, gba_xl_io decode, xl_dma_store,
// gba_write16/32, gba_sync, io_write16; Digimon: ~1950 DS cycles per start of ~5 halfwords):
//  - mem_writes + 2 (xl_dma_store and gba_write16/32), epoch + 1 per halfword and the halfwords stored
//    (io_write16), the enable-edge latch (dma_control_write), dma_run itself (copy, DMA latch, addresses,
//    disable, its time), then its time out of g->cycles / tick_pending into the store's cost (xl_dma_store)
//    + t_data of I/O (xl_io_do);
//  - not done, as in xl_io_do's other no-sync stores (v148v): gba_sync (no event is due in the cycles not
//    yet ticked), brk, the next-event pass (an immediate DMA is no input of event_dist_full and dma_run
//    keeps ev_ok; declined when gba_evdma_old / gba_ev_nosplit change that), io_notify (on_io: DISPCNT
//    only; psg_restart: 0x64-0x7D only).
// Returns the store's cost (> 0), or 0 before any change: the old route. Code: the fixed cold area.
#ifdef ODSI_DEV
extern u32 gba_xlnoio, gba_xlnoiox, gba_xlnodmax, gba_xlnodmawr;
u32 gba_xldmago_old, gba_dmago_n, gba_dmago_sync;          // A/B XLDMAGOOLD: the old route only (before T79); DEV count of starts here
#define DMAGO_OFF (gba_xlnoio || gba_xlnoiox || gba_xlnodmax || gba_xldmago_old || g->xvj_ptr)
#else
#define gba_xlnodmawr 0
#define DMAGO_OFF 0
#endif
extern u32 gba_astra2_off;
#ifdef ODSI_DEV
#define T79_SEC ".text.xl_dma_go"                // DEV: the cold area is full (layout of no interest)
#else
#define T79_SEC ".nwram.text.dma_fast"
#endif
__attribute__((section(T79_SEC), noinline, used, target("arm"), optimize("Os")))
u32 xl_dma_go(gba_t *g, u32 a, u32 val, u32 r10)
{
    if (DMAGO_OFF || (gba_astra2_off & 1) || gba_evdma_old || gba_ev_nosplit) return 0;
#ifdef ODSI_DEV
    if (g->in_dma || dma_hb_held || dma_active) { gba_dmago_sync += 0x10000; return 0; }   // never: no DMA runs while native code does
#endif
    u32 off = a & 0x3FF, size = (off & 2) ? 2 : 4;
    int n = (int)(((off - 0xB0) & 0x3F) / 12);                         // 0-3 (off 0xB8-0xDE); range 0-5 for GCC (dma_run's code stays)
    u16 v = (u16)(size == 4 ? val >> 16 : val), old = IO16(g, 0xBA + 12 * n);
    if (!(v & 0x8000) || (old & 0x8000) || (v & 0x7000)) return 0;    // an immediate start, no end IRQ
    u32 sad = *(const u32a *)&g->io[0xB0 + 12 * n] & (n == 0 ? 0x07FFFFFFu : 0x0FFFFFFFu);
    u32 dad = *(const u32a *)&g->io[0xB4 + 12 * n] & (n == 3 ? 0x0FFFFFFFu : 0x07FFFFFFu);
    u32 sr = sad >> 24, dr = dad >> 24;
    bool ee = (sr == 0xD || dr == 0xD) && g->save_type == GBA_SAVE_EEPROM && !(v & 0x400) && ee_at(g, sr == 0xD ? sad : dad);   // T177: neither side syncs there
    if (sr < 2 || sr == 4 || (sr >= 0xD && !(ee && sr == 0xD))) return 0;   // EWRAM, IWRAM, video, Game Pak, EEPROM
    u32 cntl = (size == 4 ? val : IO16(g, 0xB8 + 12 * n)) & dma_count_mask[n];
    if (!cntl || cntl > 1024) return 0;                                // r10 keeps extra cycles in 16 bits
    bool w = v & 0x400;
    {   // Astra #1533: the first and the last unit in one region (no I/O, no other region in a slow-loop
        // unit: only region 4 and the save/EEPROM regions sync in gba_read/write16/32). The source address
        // mode as dma_run (Game Pak: always increments; 2 fixed; 3 as fixed in dma_fast), destination 2 fixed.
        s32 st = w ? 4 : 2, ds = sr >= 8 ? st : ((v >> 7) & 3) == 0 ? st : ((v >> 7) & 3) == 1 ? -st : 0;
        u32 dc = (v >> 5) & 3;
        s32 dd = dc == 1 ? -st : dc == 2 ? 0 : st;
        if (((sad + (u32)(ds * (s32)(cntl - 1))) >> 24) != sr || ((dad + (u32)(dd * (s32)(cntl - 1))) >> 24) != dr) return 0;
    }
    if (dr == 2 || dr == 3) {                                          // as xl_dma_ok (v149f): no store into the running block
        if (gba_xlnodmawr) return 0;
        u32 rs = dr == 2 ? 0x40000u : 0x8000u, o = dad & (rs - 1), by = cntl << (w ? 2 : 1);
        u32 lo = (v & 0x60) == 0x20 ? o - by : o, hi = o + by;
        if ((s32)lo < 0 || hi > rs) return 0;
        if (g->xl_hi > g->xl_lo && (g->xl_lo >> 24) == dr) {
            u32 bl = g->xl_lo & (rs - 1), bh = bl + (g->xl_hi - g->xl_lo);
            if (lo < bh + 4 && bl < hi + 4) return 0;
        }
    } else if ((dr < 5 || dr > 7) && !(ee && dr == 0xD && sr < 4)) return 0;   // palette, VRAM, OAM, EEPROM
    u32 c = (w ? g->tn32[sr] + g->tn32[dr] : g->tn16[sr] + g->tn16[dr]) + 4 +
            (cntl - 1) * (w ? g->ts32[sr] + g->ts32[dr] : g->ts16[sr] + g->ts16[dr]);
    if (sr >= 8) c += ((cntl << (w ? 2 : 1)) / 0x20000 + 1) * (w ? g->tn32[sr] : g->tn16[sr]);
    u32 used = XL_CNT(r10);
    if ((s32)(used + c) > 28000 || ((s32)g->jit_dyn_lim >> 16) - (s32)(used + c) < -28000) return 0;   // xl_dma_ok's budget test (T114)
    g->mem_writes += 2;
    if (size == 4) { IO16(g, 0xB8 + 12 * n) = (u16)val; g->epoch++; }  // io_write16 (CNT_L)
    g->epoch++;                                                        // io_write16 (CNT_H)
    IO16(g, 0xBA + 12 * n) = v;
    g->dma_src[n] = sad; g->dma_dst[n] = dad; g->dma_cnt[n] = cntl;    // dma_control_write: the enable-edge latch
    u64 c0 = g->cycles + g->ins_pending;                               // (as xl_dma_store: right also after a fold)
#ifdef ODSI_DEV
    u32 tp0 = g->tick_pending;
#endif
    if (!dma_quick(g, n, v)) dma_run(g, n);
    u32 t = (u32)(g->cycles + g->ins_pending - c0);                    // xl_dma_store: its time into the store's cost
#ifdef ODSI_DEV
    if (g->tick_pending != tp0 + t) gba_dmago_sync++;                  // a sync inside dma_run (must not happen)
#endif
    g->cycles -= t;
    g->tick_pending -= t;
#ifdef ODSI_DEV
    gba_dmago_n++;
#endif
    return (size == 4 ? g->tn32[4] : g->tn16[4]) + t;
}
// T124: the common start in one pass (Super Monkey Ball Jr: 375 per frame of 64 bytes, Game Pak -> VRAM; ~1,400 cycles each,
// 420 of them the copy): immediate, no IRQ, ascending or reloading destination, ascending source, both spans in one piece.
// The same checks and effects as xl_dma_go + dma_quick + plain_copy; any other case goes to xl_dma_go.
// T212: xl_dma_one2 = the whole check. It notes a setup that xl_dma_one can use again: 32-bit control write, <= 256 bytes, aligned,
// destination with page marks. Super Monkey Ball Jr: 1,680 starts per frame, 97 % with one of the last four setups.
__attribute__((noinline, section(".late9"), target("thumb"), optimize("Os"))) static void xrec_fill(gba_t *g, u32 val, const u8 *io, const u8 *sp, const u8 *dh, u8 *mk, u32 ms, u32 c)
{
    u32 s = *(const u32a *)io, d = *(const u32a *)(io + 4), um = (val >> 26 & 1) * 2 + 1, bytes = (val & 0xFFFF) * (um + 1), sr = s >> 24, dr = d >> 24;
    if (bytes > 256 || ((s | d) & um) || sr > 12 || (dr != 2 && dr != 3 && dr != 6) || (dr == 3 && (d & 0xFF8000)) || (dr == 2 && (d & 0xFC0000)) || (sr == dr && ((s | d) & (dr == 3 ? 0xFF8000 : dr == 2 ? 0xFC0000 : 0xFE0000)))) return;
    if (io == &g->io[0xB0] && sr > 7) return;                           // channel 0: 27 address bits
    if (sr >= 8 && ((s & 0x01FFFFFF) | 0x7FFF) >= g->rom_size) return;
    xrec_t *r = &xrec[(val ^ dr) & 3];
    u32 d0 = d & (dr == 3 ? 0x7FFF : dr == 2 ? 0x3FFFF : 0x1FFFF);
    r->sp = s; r->dp = d; r->bytes = bytes; r->um = um; r->c = c; r->ret = g->tn32[4] + c;
    r->sd = (s32)((u32)(uintptr_t)sp - s); r->dd = (s32)((u32)(uintptr_t)dh - d);
    r->mk = (u8 *)((uintptr_t)mk - ((d - d0) >> ms)); r->ms = ms; r->own = dr == 3 ? 0x03007FFF : dr == 2 ? 0x0203FFFF : 0; r->gen = g->rom_gen; r->te = g->t_epoch;
    r->val = val;
}
GBA_NWT3 __attribute__((noinline, used, optimize("Os"))) u32 xl_dma_one2(gba_t *g, u32 a, u32 val, u32 r10)
{
    u32 n = 0, o = (a & 0x3FF) - 0xB0;
    if (o >= 24) { o -= 24; n = 2; }
    if (o >= 12) { o -= 12; n++; }
    u8 *io = &g->io[0xB0 + 12 * n];
    u32 v = o == 8 ? val >> 16 : val & 0xFFFF, dc = v & 0x60;
    if ((v & 0xF000) != 0x8000 || (*(u16a *)(io + 10) & 0x8000) || (dc && dc != 0x60)) goto old;
    u32 s = *(const u32a *)io & (n == 0 ? 0x07FFFFFFu : 0x0FFFFFFFu), d = *(const u32a *)(io + 4) & (n == 3 ? 0x0FFFFFFFu : 0x07FFFFFFu);
    u32 cntl = (o == 8 ? val : *(const u16a *)(io + 8)) & dma_count_mask[n], sr = s >> 24, dr = d >> 24;
    u32 sh = (v >> 10 & 1) + 1, bytes = cntl << sh, m = ~((1u << sh) - 1), so = s & m, d0 = d & m;
    if (cntl - 1 >= 1024) goto old;
    const u8 *sp;
    if (sr - 8 <= 4) {
        so &= 0x01FFFFFF;
        if (so + bytes > g->rom_size || (so & 0xFFFF) + bytes > 0x10000 || !(sp = g->rom_pages[so >> 16])) goto old;
        sp += so & 0xFFFF;
    } else if (v & 0x180) goto old;
    else if (sr == 3) { so &= 0x7FFF; if (so + bytes > 0x8000) goto old; sp = g->iwram + so; }
    else if (sr == 2) { so &= 0x3FFFF; if (so + bytes > 0x40000) goto old; sp = g->ewram + so; }
    else if (sr == 6 && dr != 6) { so &= 0x1FFFF; if (so + bytes > 0x18000) goto old; sp = g->vram + so; }   // T183: read back (Super Monkey Ball Jr: 258 per frame)
    else goto old;
    u8 *dh, *mk = NULL;
    u32 ms = 8;
    if (dr == 6) { d0 &= 0x1FFFF; if (d0 + bytes > 0x18000) goto old; dh = g->vram + d0; mk = gba_vmark; ms = 10; }
    else if (dr == 7) { d0 &= 0x3FF; if (d0 + bytes > 0x400) goto old; dh = g->oam + d0; }
    else if (dr == 5) { d0 &= 0x3FF; if (d0 + bytes > 0x400) goto old; dh = g->pal + d0; }
    else if (dr == 3 || dr == 2) {
        u32 rs = dr == 3 ? 0x8000 : 0x40000;
        d0 &= rs - 1;
        if (d0 + bytes > rs) goto old;
        if (g->xl_hi > g->xl_lo && (g->xl_lo >> 24) == dr) {           // no store into the running block (as xl_dma_go)
            u32 bl = g->xl_lo & (rs - 1), bh = bl + (g->xl_hi - g->xl_lo);
            if (d0 < bh + 4 && bl < d0 + bytes + 4) goto old;
        }
        if (dr == 3) { dh = g->iwram + d0; mk = gba_rdirty_iw; } else { dh = g->ewram + d0; mk = gba_rdirty; }
        if (sp < dh + bytes && dh < sp + bytes) goto old;
    } else goto old;
    const u8 *tn = sh == 2 ? g->tn32 : g->tn16, *ts = sh == 2 ? g->ts32 : g->ts16;
    u32 c = tn[sr] + tn[dr] + 2 + (cntl - 1) * (ts[sr] + ts[dr]);       // dma_time (one 64 KB page: no 128 KB crossing)
    u32 used = XL_CNT(r10);
    if ((s32)(used + c) > 27000 || ((s32)g->jit_dyn_lim >> 16) - (s32)(used + c) < -27000) goto old;
    g->mem_writes += 3;
    if (o == 8) { *(u16a *)(io + 8) = (u16)val; g->epoch++; }
    g->epoch++;
    *(u16a *)(io + 10) = (u16)(v & 0x7FFF);                             // started and done
    g->dma_src[n] = s + bytes; g->dma_dst[n] = d + bytes; g->dma_cnt[n] = cntl;
    if (mk) for (u32 p = d0 >> ms; p <= (d0 + bytes - 1) >> ms; p++) mk[p] = 0;
    dma_latch[n] = sh == 2 ? *(const u32a *)(sp + bytes - 4) : *(const u16a *)(sp + bytes - 2) * 0x10001u;
    copy_h(dh, sp, bytes);
    if (o == 8 && mk && bytes <= 256) xrec_fill(g, val, io, sp, dh, mk, ms, c);
    return (o == 8 ? g->tn32[4] : g->tn16[4]) + c;
old:
#define DMA2_PAD 92
    __asm__ volatile("b 1f\n .space %c0\n1:" : : "i"(DMA2_PAD));       // T213: the size of T211's xl_dma_one: the code behind it stays
    return xl_dma_go(g, a, val, r10);
}
__attribute__((section(".itcm.text.gbarel"), used, noinline, target("arm"), optimize("O2"))) u32 xl_dma_one(gba_t *g, u32 a, u32 val, u32 r10)
{
    u8 *io = &g->io[(a & 0x3FC) - 8];
    u32 s = *(const u32a *)io, d = *(const u32a *)(io + 4);
    const xrec_t *r = &xrec[(val ^ d >> 24) & 3];
    u32 by = r->bytes, um = r->um, c = r->c, used = XL_CNT(r10) + c;
    if (r->val != val || (a & 2) || (((s ^ r->sp) | ((s + by - 1) ^ r->sp) | (d ^ r->dp) | ((d + by - 1) ^ r->dp)) >> 15) || ((s | d) & um)
        || s - d + by - 1 < 2 * by - 1 || (io[11] & 0x80) || r->gen != g->rom_gen || r->te != g->t_epoch
        || (s32)used > 27000 || ((s32)g->jit_dyn_lim >> 16) - (s32)used < -27000
        || (r->own && g->xl_hi > g->xl_lo && d < (g->xl_lo & r->own) + (g->xl_hi - g->xl_lo) + 4 && (g->xl_lo & r->own) < d + by + 4))
        return ((a & 2 ? val << 16 : val) >> 28) == 8 && !(io[11] & 0x80) ? xl_dma_one2(g, a, val, r10) : xl_hbdma(g, a, val);   // T213: not an immediate start without IRQ; T222: nor a channel that is on
      // the block can run at a mirrored address
    u32 n = (a >> 2) & 3;                                               // 0xB8, 0xC4, 0xD0, 0xDC: 2, 1, 0, 3
    if (n != 3) n = 2 - n;
    if (!n && s >> 27) return xl_dma_one2(g, a, val, r10);
    g->mem_writes += 3;
    g->epoch += 2;
    *(u32a *)(io + 8) = val & 0x7FFFFFFF;                               // started and done
    g->dma_src[n] = s + by; g->dma_dst[n] = d + by; g->dma_cnt[n] = val & 0xFFFF;
    r->mk[d >> r->ms] = 0;
    r->mk[(d + by - 1) >> r->ms] = 0;
    const u8 *sp = (const u8 *)(uintptr_t)(s + (u32)r->sd);
    u8 *dh = (u8 *)(uintptr_t)(d + (u32)r->dd);
    dma_latch[n] = um == 3 ? *(const u32a *)(sp + by - 4) : *(const u16a *)(sp + by - 2) * 0x10001u;
    c = r->ret;
    if (um == 3 && by == 16) { u32 *p = (u32 *)(void *)dh; const u32 *q = (const u32 *)(const void *)sp; u32 w0 = q[0], w1 = q[1], w2 = q[2], w3 = q[3]; p[0] = w0; p[1] = w1; p[2] = w2; p[3] = w3; }
    else copy_h(dh, sp, by);
    return c;
}
// From odsi_xl_dma at a CNT_H (r0 10) or CNT_L + CNT_H (r0 8) store: r1 = the store instruction (STR(H)
// rt, [r11], rt <= 9), r11 = the address, r12 = g, r10 = counts, lr = the miss word; stack: r1-r5, CPSR, r0.
// Hit: r11 = xl_sink (the block's store goes there), cost into r10, return to lr + 4 (as the leaf's .Ldone).
// 0: as the leaf's .Lother (odsi_xl_io, the old route; registers as there).
__attribute__((section(T79_SEC), naked, used, target("arm"))) void xl_dmago(void)
{
    __asm__ volatile(
        "    and     r3, r1, #0xF000\n"
        "    movs    r3, r3, lsr #12\n"          // rt
        "    ldreq   r2, [sp, #24]\n"            // rt 0: the saved r0
        "    beq     2f\n"
        "    cmp     r3, #5\n"
        "    addls   r2, sp, r3, lsl #2\n"
        "    ldrls   r2, [r2, #-4]\n"            // r1-r5: [sp + 4 (rt - 1)]
        "    bls     2f\n"
        "    cmp     r3, #7\n"
        "    movlo   r2, r6\n"
        "    moveq   r2, r7\n"
        "    bls     2f\n"
        "    cmp     r3, #9\n"
        "    movlo   r2, r8\n"
        "    moveq   r2, r9\n"
        "2:\n"                                // T213: every control value: xl_dma_one looks at it
        "    push    {r12, lr}\n"                // sp 8-byte aligned here (9 words below the stub's sp)
        "    mov     r0, r12\n"
        "    mov     r1, r11\n"
        "    mov     r3, r10\n"
        "    bl      xl_dma_one\n"
        "    pop     {r12, lr}\n"
        "    cmp     r0, #0\n"
        "    beq     3f\n"
        "    add     r10, r10, r0, lsl #16\n"
        "    push    {r12, lr}\n"               // T124: the next time this site goes to rs_sth / rs_stw
        "    mov     r0, lr\n"
        "    mov     lr, pc\n"
        "    ldr     pc, =gba_pg_patch\n"          // T389
        "    pop     {r12, lr}\n"
        "    ldr     r11, =xl_sink\n"
        "    pop     {r1-r5}\n"
        "    pop     {r0}\n"
        "    msr     cpsr_f, r0\n"
        "    pop     {r0}\n"
        "    add     pc, lr, #4\n"
        "3:  pop     {r1-r5}\n"
        "    ldr     pc, =odsi_xl_io\n"
        "    .ltorg\n    .space 24\n");           // T213: the size as before: the code behind it stays
}
#endif
