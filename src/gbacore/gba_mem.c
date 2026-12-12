// OpenDSi GBA core: memory bus, I/O, DMA, timers, video timing. Clean-room.
#include <stdlib.h>
#include <string.h>
#include "gba.h"
extern u32 gba_hbpal;                   // per-line backdrop log (see lnlog_hbpal)
static void lnlog_hbpal(gba_t *g, bool pre);
#include "gba_timing.h"

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // no memcpy/memset calls
#endif
#if defined(__GNUC__) && !defined(__clang__)
#define GBA_SMALL __attribute__((optimize("Os")))   // ITCM code: size first (the stubs share the tail)
#else
#define GBA_SMALL
#endif

u32 gba_evcache_wide;                   // A/B: every I/O write clears the next-event cache (old)

// The large memories are allocated once and reused for every run: repeated
// large malloc/free fragmented the DSi heap (measured: out_of_memory on the
// third run in one session).
static u8 *pool_ram, *pool_vram, *pool_sram, *pool_bios, *pool_scratch;
// v148n: every pool 4 KB aligned + a fixed offset (autorun HEAPOFF 4th/5th field):
// their D-cache sets no longer follow the heap blocks before them (v148m: a 96 KB
// malloc before the run changed exact mode by +7 %).
u32 gba_pool_off[2];                    // RAM pool (multiple of 256), VRAM pool (multiple of 32)
static u8 *pool_at(u32 size, u32 off) { u8 *p = aligned_alloc(4096, (size + 8191) & ~4095u); return p ? p + off : NULL; }   // size: a multiple of the alignment (C11; macOS checks it)
u8 *gba_rdirty;                         // written-page marks (gba.h), just before EWRAM

bool gba_mem_alloc(gba_t *g)
{
    // Marks, EWRAM, IWRAM in one block: page index = (host - EWRAM) >> 8
    // (translated stores compute it from the host address).
    if (!pool_ram) pool_ram = pool_at(2048 + GBA_EWRAM_SIZE + GBA_IWRAM_SIZE, gba_pool_off[0] & 0xF00);
    if (!pool_vram)  pool_vram  = pool_at(GBA_VRAM_SIZE, gba_pool_off[1] & 0xFE0);
    if (!pool_sram)  pool_sram  = pool_at(GBA_SRAM_SIZE, 0);
    if (!pool_bios)  pool_bios  = pool_at(GBA_BIOS_SIZE, 0);
    if (!pool_scratch) pool_scratch = pool_at(GBA_SCRATCH_SIZE, 0);
    if (!pool_ram || !pool_vram || !pool_sram || !pool_bios || !pool_scratch)
        return false;
    gba_rdirty = pool_ram + 2048 - GBA_RPAGES;
    memset(gba_rdirty, 0, GBA_RPAGES);
    g->ewram = pool_ram + 2048; g->iwram = g->ewram + GBA_EWRAM_SIZE; g->vram = pool_vram;
    g->sram = pool_sram; g->bios = pool_bios; g->scratch = pool_scratch;
    memset(g->ewram, 0, GBA_EWRAM_SIZE);
    memset(g->iwram, 0, GBA_IWRAM_SIZE);
    memset(g->vram, 0, GBA_VRAM_SIZE);
    memset(g->sram, 0, GBA_SRAM_SIZE);
    memset(g->bios, 0, GBA_BIOS_SIZE);
    return true;
}

void gba_mem_free(gba_t *g)
{
    g->ewram = g->iwram = g->vram = g->sram = g->bios = g->scratch = NULL;   // pool stays
}

#define CYC_LINE   1232
#define CYC_HDRAW  960
#define LINES      228

static void irq_raise(gba_t *g, int bit) { IO16(g, 0x202) |= (u16)(1u << bit); g->epoch++; }

// Restart ("Initial", write-only bit 15) writes to the four PSG channels:
// counted for the frontend (the register value alone cannot show a restart).
// Seen here with the write's own size: a later low-byte frequency write is
// not a restart.
static void psg_restart(gba_t *g, u32 off, u32 v, int size)
{
    u32 reg = off & ~(u32)(size == 4 ? 3 : 1);
    int ch = reg == 0x64 ? 0 : reg == 0x6C ? 1 : reg == 0x74 ? 2 : reg == 0x7C ? 3 : -1;
    if (ch < 0 || !(IO16(g, 0x84) & 0x80)) return;
    if (size == 1 ? (off & 1) && (v & 0x80) : (v & 0x8000) != 0) g->psg_trig[ch]++;
}

GBA_NWS(io_notify) GBA_ARMFN __attribute__((noinline)) static void io_notify(gba_t *g, u32 a, u32 v, int size)
{
    u32 off = a & 0x3FF;
    if (off >= 0x64 && off <= 0x7D) psg_restart(g, off, v, size);
    if (g->on_io_write)
        g->on_io_write(g->ctx, a, v, size, g->r[15]);
}

// ------------------------------------------------------------------ DMA --
static const u32 dma_count_mask[4] = { 0x3FFF, 0x3FFF, 0x3FFF, 0xFFFF };
// Last value each channel moved: what it reads where there is no memory.
// Outside gba_t (DTCM is full; one GBA at a time). Cleared by gba_reset.
static u32 dma_latch[4];
void gba_dma_reset(void) { memset(dma_latch, 0, sizeof(dma_latch)); }
// Savestate (gba_state.c): this file's state outside gba_t.
GBA_NWTAIL void *gba_dma_state(u32 *n) { *n = sizeof(dma_latch); return dma_latch; }

static bool dma_fast(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl);
static bool dma_disp(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl);
u32 gba_dmadisp_off;                    // A/B (autorun V144OFF): DMA into display registers unit by unit (before v144)
u32 gba_dma_slow;                       // A/B: 1 = no contiguous DMA path (per-halfword loop)
// DMA duration (GBATEK DMA Transfers): 2N + 2(n-1)S + xI with each side's
// wait states, xI = 2 (4 if both are Game Pak); a Game Pak read that crosses
// a 128 KB boundary is N again. The CPU stands still: the time is ticked, its
// next opcode fetch is N, and Game Pak traffic empties the prefetch buffer.
// Once per DMA: ITCM in release (GBA_HOTREL).
GBA_HOTREL static void dma_time(gba_t *g, u32 s, u32 d, u32 count, bool word, int sctl)
{
    u32 sr = (s >> 24) & 15, dr = (d >> 24) & 15;
    u32 sn = word ? g->tn32[sr] : g->tn16[sr], ss = word ? g->ts32[sr] : g->ts16[sr];
    u32 dn = word ? g->tn32[dr] : g->tn16[dr], ds = word ? g->ts32[dr] : g->ts16[dr];
    u32 c = sn + dn + (count - 1) * (ss + ds) + ((sr >= 8 && dr >= 8) ? 4 : 2);
    if (sr >= 8 && sctl != 2) {
        u32 step = word ? 4 : 2, a = s;
        for (u32 i = 1; i < count; i++) {
            a += sctl == 1 ? (u32)-(s32)step : step;
            if (!(a & 0x1FFFF)) c += sn - ss;
        }
    }
    g->cycles += c;
    g->tick_pending += c;
}

u32 gba_ev_nosplit;                     // A/B: next-event cache without the HBlank split (old)
#ifdef GBA_PROBE
u32 gba_probe_dma_depth, gba_probe_dma_depth_frame;   // Mac probe only: deepest DMA nesting and its frame
#endif
GBA_HOT static void dma_run(gba_t *g, int n)
{
    g->in_dma++;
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
        u32 last = sctl == 0 ? s - step : sctl == 1 ? s + step : s;
        if (word) dma_latch[n] = gba_read32(g, last & ~3u);
        else { u32 v = gba_read16(g, last & ~1u); dma_latch[n] = v | v << 16; }
    }
    for (u32 i = 0; !bulk && i < count; i++) {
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
    if (fifo || !((cnt & (1 << 9)) && (timing == 1 || timing == 2)) || gba_ev_nosplit)
        g->ev_ok = 0;
    g->in_dma--;
}

static void dma_trigger(gba_t *g, int timing)
{
    for (int n = 0; n < 4; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        if ((cnt & 0x8000) && ((cnt >> 12) & 3) == timing)
            dma_run(g, n);
    }
}

static void dma_control_write(gba_t *g, int n, u16 old, u16 v)
{
    // Per-line backdrop log (frontend): an HBlank DMA into palette RAM.
    // Set on enable, never cleared in the run (a stale flag only costs a
    // compare per line).
    if ((v & 0x8000) && ((v >> 12) & 3) == 2 && ((*(const u32a *)&g->io[0xB4 + 12 * n] >> 24) & 0xF) == 5) gba_hbpal = 1;
    if ((v & 0x8000) && !(old & 0x8000)) {                  // enable edge: latch
        u32 sad, dad;
        sad = *(const u32a *)&g->io[0xB0 + 12 * n];
        dad = *(const u32a *)&g->io[0xB4 + 12 * n];
        g->dma_src[n] = sad & (n == 0 ? 0x07FFFFFF : 0x0FFFFFFF);
        g->dma_dst[n] = dad & (n == 3 ? 0x0FFFFFFF : 0x07FFFFFF);
        g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & dma_count_mask[n];
        if (((v >> 12) & 3) == 0)
            dma_run(g, n);
    }
}

// ---------------------------------------------------------- Direct Sound --
static void snd_push(gba_t *g, int ch, u16 v)
{
    for (int i = 0; i < 2; i++, v >>= 8) {
        if (g->snd_n[ch] >= 32) return;                     // full: byte lost
        g->snd_fifo[ch][(g->snd_r[ch] + g->snd_n[ch]) & 31] = (u8)v;
        g->snd_n[ch]++;
    }
}

// FIFO at 16 bytes or less: the sound DMA (DMA1/2, special timing, aimed at
// this FIFO) moves 4 words.
static void snd_refill(gba_t *g, int ch)
{
    u32 dst = 0x040000A0u + 4 * (u32)ch;
    for (int n = 1; n <= 2; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        if ((cnt & 0x8000) && ((cnt >> 12) & 3) == 3 && (g->dma_dst[n] & ~3u) == dst) {
            dma_run(g, n);
            return;
        }
    }
}

// Timer t overflowed 'ovf' times: each FIFO driven by it plays one byte per
// overflow.
static void snd_timer(gba_t *g, int t, u32 ovf)
{
    u16 h = IO16(g, 0x82);
    if (!(IO16(g, 0x84) & 0x80)) return;                    // sound master off
    for (int ch = 0; ch < 2; ch++) {
        if (((h >> (10 + 4 * ch)) & 1) != (u32)t) continue;
        for (u32 k = 0; k < ovf; k++) {
            s8 v = 0;
            if (g->snd_n[ch]) {
                v = (s8)g->snd_fifo[ch][g->snd_r[ch]];
                g->snd_r[ch] = (g->snd_r[ch] + 1) & 31;
                g->snd_n[ch]--;
            }
            if (g->on_sample) g->on_sample(g->ctx, ch, v);
            if (g->snd_n[ch] <= 16) snd_refill(g, ch);
        }
    }
}

// --------------------------------------------------------------- timers --
static const int tm_shift[4] = { 0, 6, 8, 10 };

// tm_counter = 16-bit counter value; tm_last = prescaler remainder (cycles).
static void timers_tick(gba_t *g, u32 cyc)
{
    u32 prev_overflows = 0;
    for (int n = 0; n < 4; n++) {
        u16 ctl = IO16(g, 0x102 + 4 * n);
        u32 overflows = 0;
        if (ctl & 0x80) {
            u32 ticks;
            if (n > 0 && (ctl & 4)) {
                ticks = prev_overflows;                     // cascade
            } else {
                u32 cn = cyc;
                if (g->tm_delay[n]) { u32 d = cn < g->tm_delay[n] ? cn : g->tm_delay[n]; g->tm_delay[n] -= d; cn -= d; }
                g->tm_last[n] += cn;
                ticks = (u32)(g->tm_last[n] >> tm_shift[ctl & 3]);
                g->tm_last[n] &= (1u << tm_shift[ctl & 3]) - 1;
            }
            u32 c = g->tm_counter[n] + ticks;
            u32 period = 0x10000u - g->tm_reload[n];
            while (c > 0xFFFF) {
                c -= period;
                overflows++;
            }
            g->tm_counter[n] = c;
            if (overflows) g->epoch++;
            if (overflows && (ctl & 0x40))
                irq_raise(g, 3 + n);
            if (overflows && n < 2) snd_timer(g, n, overflows);
        }
        prev_overflows = overflows;
    }
}

// ------------------------------------------------------------- video ----
// One timer by cyc cycles, as timers_tick does for it (translated code stops
// a timer before the cycles up to the stop are ticked). Only for a timer
// without IRQ whose overflows nothing counts (no cascade, not a sound timer).
GBA_NWS(gba_timer_advance) __attribute__((noinline)) void gba_timer_advance(gba_t *g, int n, u32 cyc)
{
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
}

// Fast mode (settings; g->fast_stall set by the frontend governor): after a
// line (gba_fast_all; else visible lines only) the CPU stands still for
// fast_stall cycles (as in a DMA), time goes on. Never in a halt or a DMA, at
// most one stall per tick span, never while
// an IRQ is in service (IRQ mode, or a nested handler in System mode: the IRQ
// stack is below its idle top; a slow handler would overrun the next IRQ:
// Sword of Mana corrupt CPSR), never while SP is a scratch value.
static u64 gba_fast_base;                // start time of the tick span that got the last stall
u32 gba_fast_nomask;                     // A/B (probe FASTNOMASK): no IRQ mask while SP is a scratch value
static u32 gba_fast_debt;                // stall cycles owed (lines in a span that paid already)
#ifdef GBA_PROBE
u32 gba_probe_hstall;
#endif
u32 gba_fast_sp_top, gba_fast_stalled, gba_fast_all, gba_fast_imask, gba_fast_why[7];   // line ends: halt, IRQ mode, IRQ stack (other / System mode), stalled, stall pending or DMA, scratch SP
GBA_COLD static void fast_line(gba_t *g)
{
    // Not in a halt: the CPU does no work there, and the halt path ticks
    // outside gba_sync (a stall left pending > next_event wraps the budget).
    // One stall per tick span: a span of many lines (events skipped) with a
    // stall per line runs far past the next event; the HBlank DMA of each
    // later line then runs inside the sync of the one before (DMA nesting
    // without end, stack overflow: PocketNES 1942/1943 on the DSi). The span
    // is known by its start time (cycles - tick_pending: the same during one
    // gba_tick call, a stall adds to both). v148d used "tick_pending == 0":
    // too strict on the DSi (translated code ticks with cycles pending: mean
    // CPU share 30 % -> 55 %, Xploder 100 %).
    // The game uses SP as a scratch register (a loop that ends before the next
    // IRQ at full speed; NFS Most Wanted: a nested handler pushed to the
    // scratch value and overwrote the IRQ vector): IRQs masked (CPSR I) until
    // SP is a RAM address again, and no stall. Here, not in gba_run: no cost
    // in the hot loop (the governor keeps fast_stall >= 1, so this runs).
    u32 usp = g->r[13];
    bool scratch = usp - 0x03000000u >= 0x8000u && usp - 0x02000000u >= 0x40000u;
    if (scratch && !gba_fast_nomask && !gba_fast_imask && !(g->cpsr & F_I) && (g->cpsr & 0x1F) != 0x12) { g->cpsr |= F_I; gba_fast_imask = 1; }
    else if (!scratch && gba_fast_imask) { gba_fast_imask = 0; g->cpsr &= ~F_I; g->brk = 1; }   // brk: gba_run checks for an IRQ
    if (g->halted) { gba_fast_why[0]++; return; }
    u64 base = g->cycles - g->tick_pending;
    if (g->in_dma) { gba_fast_why[5]++; return; }
    if (!gba_fast_all && g->vcount - 1u >= 160u) return;
    // In an IRQ handler (IRQ mode, or the IRQ stack below its idle top: a
    // nested handler): no stall, handlers must not pile up (a capped stall
    // in handlers: small gain, crashes at some values; Mac 2026-12-11).
    u32 sp = g->bank_r13[2];
    if (sp > gba_fast_sp_top && (g->cpsr & 0x1F) != 0x12) gba_fast_sp_top = sp;
    if ((g->cpsr & 0x1F) == 0x12 || sp < gba_fast_sp_top) {
        gba_fast_why[(g->cpsr & 0x1F) == 0x12 ? 1 : 2 + ((g->cpsr & 0x1F) == 0x1F)]++;
#ifdef GBA_PROBE                                         // Mac test: stall in System-mode handlers too
        if (!(gba_probe_hstall && (g->cpsr & 0x1F) == 0x1F && !scratch))
#endif
        return;
    }
    if (scratch) { gba_fast_why[6]++; return; }
    // Stall debt: each line owes fast_stall; a span pays at most one line's
    // worth (< CYC_LINE: its tick crosses at most one line end, so the sync
    // loop pays the rest line by line, never as one long span).
    u32 d = gba_fast_debt + g->fast_stall;
    gba_fast_debt = d < 8 * CYC_LINE ? d : 8 * CYC_LINE;
    if (base == gba_fast_base) { gba_fast_why[5]++; return; }     // this span paid already
    u32 st = gba_fast_debt < CYC_LINE - 1 ? gba_fast_debt : CYC_LINE - 1;
    gba_fast_debt -= st;
    gba_fast_why[4]++;
    gba_fast_base = base;
    g->cycles += st;
    g->tick_pending += st;
    gba_fast_stalled += st;
}

GBA_HOT void gba_tick(gba_t *g, u32 cyc)
{
    timers_tick(g, cyc);
    u16 *stat = &IO16(g, 0x004);
    g->line_cycle += cyc;
    // Each line in the span: HBlank start, then line end (a span can cover
    // many lines when events are skipped, see gba_event_dist).
    for (;;) {
        if (g->line_cycle >= CYC_HDRAW && !(*stat & 2)) {
            *stat |= 2;                                     // HBlank start
            g->epoch++;
            if (*stat & 0x10)
                irq_raise(g, 1);
            if (g->vcount < 160) {
                if (gba_hbpal && gba_lnlog) lnlog_hbpal(g, true);    // per-line backdrop (frontend)
                dma_trigger(g, 2);
                if (gba_hbpal && gba_lnlog) lnlog_hbpal(g, false);
            }
        }
        if (g->line_cycle < CYC_LINE)
            break;
        g->line_cycle -= CYC_LINE;
        g->epoch++;
        *stat &= ~2;
        g->vcount = g->vcount + 1 == LINES ? 0 : g->vcount + 1;    // (no '%': no divide instruction)
        IO16(g, 0x006) = (u16)g->vcount;
        if (__builtin_expect(g->fast_stall, 0)) fast_line(g);
        if (g->on_poll && (g->vcount & 31) == 0)
            g->on_poll(g->ctx);
        if (g->vcount == 160) {
            *stat |= 1;
            if (*stat & 8)
                irq_raise(g, 0);
            dma_trigger(g, 1);
            g->frames++;
            if (g->on_frame)
                g->on_frame(g->ctx, g->frames);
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
    u16 stat = IO16(g, 0x004);
    u32 d;
    if (stat & 2) d = CYC_LINE - g->line_cycle;
    else if (g->line_cycle >= CYC_HDRAW) return 1;
    else d = CYC_HDRAW - g->line_cycle;
    for (int n = 0; n < 4; n++) {
        u16 ctl = IO16(g, 0x102 + 4 * n);
        if (!(ctl & 0x80) || (n > 0 && (ctl & 4)))
            continue;
        u64 t = ((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n];
        if (t < d) d = (u32)t;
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
GBA_HOT u32 gba_line_dist(gba_t *g, bool hblank)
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
u32 gba_snd_lazy;                       // A/B (reference check only): 1 = sound refill overflows are not events (old)
u32 gba_sync_all;                       // test: every HBlank start and line end is an event (results must not change)
u32 gba_hb_lineend;                     // A/B: 1 = HBlank DMA/IRQ scenes also stop at every line end (old)
u32 gba_hb_allines;                     // A/B: 1 = HBlank DMA only scenes stop at every HBlank (blanking lines too)
// The HBlank part of the next event (next HBlank start that does something),
// from DISPSTAT / VCOUNT / line position only: the rest of the next event
// (line ends, sound, timers) does not move when an HBlank event passes, so
// gba_event_dist recomputes only this part after one (ev_split).
static u64 ev_oabs;                     // absolute time of the next event other than HBlank
static u8 ev_split, ev_hb;              // ev_oabs valid (with ev_ok); HBlank part active
GBA_HOTD static inline u32 hb_dist(const gba_t *g, u16 stat)
{
    if ((stat & 2) && (gba_hb_lineend || gba_sync_all)) return CYC_LINE - g->line_cycle;
    if ((stat & 0x10) || gba_hb_lineend || gba_sync_all || gba_hb_allines)    // HBlank IRQ (or A/B): every line
        return (stat & 2) ? CYC_LINE - g->line_cycle + CYC_HDRAW : CYC_HDRAW - g->line_cycle;
    u32 next = (stat & 2) ? g->vcount + 1 : g->vcount;     // HBlank DMA only: it runs on lines 0..159
    if (next < 160) return (stat & 2) ? CYC_LINE - g->line_cycle + CYC_HDRAW : CYC_HDRAW - g->line_cycle;
    return CYC_LINE - g->line_cycle + CYC_LINE * (LINES - 1 - g->vcount) + CYC_HDRAW;   // line 0
}

GBA_HOTREL GBA_SMALL static u32 event_dist_full(gba_t *g, u32 *other)   // ~60 calls per frame: ITCM in release
{
    u16 stat = IO16(g, 0x004);
    *other = 0;                                         // 0: no split (the caller recomputes in full)
    if (!(stat & 2) && g->line_cycle >= CYC_HDRAW)
        return 1;                                       // HBlank start is due
    // HBlank is an event only when it has an effect the CPU can see without
    // an I/O read (every I/O read syncs first): the HBlank IRQ or HBlank DMA.
    bool hb = stat & 0x10;
    for (int n = 0; n < 4 && !hb; n++) {
        u16 cnt = IO16(g, 0xBA + 12 * n);
        hb = (cnt & 0x8000) && ((cnt >> 12) & 3) == 2;
    }
    // Next line end that must be an event: line 160 (VBlank: IRQ, DMA,
    // frame count) and the VCount match line when its IRQ is on. Other line
    // ends change only VCOUNT/DISPSTAT (seen through synced I/O reads).
    // (no '%': the ARM9 has no divide instruction; both values are < 2 * LINES)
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
    u32 d = (CYC_LINE - g->line_cycle) + CYC_LINE * (lines - 1);
    ev_hb = hb || gba_sync_all;
    u32 dh = ev_hb ? hb_dist(g, stat) : 0xFFFFFFFFu;     // next HBlank start that does something
    // Sound FIFO refill overflows (see above).
    u32 snd_k[2] = { 0, 0 };                            // per timer: overflows to the first refill (0: none)
    bool snd_all = false;
    if (!gba_snd_lazy && (IO16(g, 0x84) & 0x80)) {
        // FIFO A/B fed by DMA1/DMA2 in sound mode (enabled, start = 3, dst = FIFO)
        u32 fed = 0;                                    // bit 0: FIFO A, bit 1: FIFO B
        u16 c1 = IO16(g, 0xC6), c2 = IO16(g, 0xD2);
        if ((c1 & 0xB000) == 0xB000) { u32 a = g->dma_dst[1] & ~3u; fed |= (a == 0x040000A0u) | (a == 0x040000A4u) << 1; }
        if ((c2 & 0xB000) == 0xB000) { u32 a = g->dma_dst[2] & ~3u; fed |= (a == 0x040000A0u) | (a == 0x040000A4u) << 1; }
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
    // timer counts its overflows (cascade).
    for (int n = 0; n < 4; n++) {
        u16 ctl = IO16(g, 0x102 + 4 * n);
        if (!(ctl & 0x80) || (n > 0 && (ctl & 4)))
            continue;
        if (n < 2 && snd_k[n] && !(ctl & 0x40)) {       // sound refill overflow (k-th from now)
            u64 t = ((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n]
                  + (u64)(snd_k[n] - 1) * ((u64)(0x10000u - g->tm_reload[n]) << tm_shift[ctl & 3]);
            if (t < d) d = (u32)t;
        }
        bool need = (ctl & 0x40) || snd_all;
        for (int m = n + 1; m < 4 && !need; m++) {
            u16 c2 = IO16(g, 0x102 + 4 * m);
            if (!((c2 & 0x80) && (c2 & 4))) break;      // chain ends
            need = c2 & 0x40;                           // a cascaded timer IRQ
            if (!need && m == n + 1) need = true;       // keep cascade counts exact
        }
        if (!need) continue;
        u64 t = ((u64)(0x10000u - g->tm_counter[n]) << tm_shift[ctl & 3]) - g->tm_last[n] + g->tm_delay[n];
        if (t < d) d = (u32)t;
    }
    d = d ? d : 1;
    *other = d;
    return dh < d ? dh : d;
}

// The next event's absolute time does not move while time passes: its
// inputs are I/O configuration (DISPSTAT, DMA, timers, sound; changed only by
// I/O writes and DMA ends, which clear ev_ok) and counters that advance with
// time. Recomputed when invalid or when the event has come.
u32 gba_evcache_off, gba_evcache_check, gba_evcache_bad, gba_evcache_early;     // A/B; test: compare with the full computation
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
#ifdef GBA_CACHESIM
    { extern unsigned long long gba_csim_evfull; gba_csim_evfull++; }
#endif
    u32 o, d = event_dist_full(g, &o);
    g->ev_abs = t + d;
    g->ev_ok = !g->in_dma;
    ev_split = o != 0;
    ev_oabs = t + o;
    return d;
}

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
        gba_tick(g, p);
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
        return (u16)g->tm_counter[n];
    }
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
    u32 pc = g->bus_pc;
    if (!(g->cpsr & 0x20)) return code16(g, pc + 8) | (u32)code16(g, pc + 10) << 16;
    u32 r = pc >> 24, lo, hi;
    if (r == 0 || r == 7) {
        if (pc & 2) { lo = code16(g, pc + 2); hi = code16(g, pc + 4); }
        else { lo = code16(g, pc + 4); hi = code16(g, pc + 6); }
    } else if (r == 3) {
        if (pc & 2) { lo = code16(g, pc + 2); hi = code16(g, pc + 4); }
        else { lo = code16(g, pc + 4); hi = code16(g, pc + 2); }
    } else lo = hi = code16(g, pc + 4);
    return lo | hi << 16;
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
static bool io_open(u32 off)
{
    return (off >= 0x010 && off < 0x048) || off == 0x04C || off == 0x04E || (off >= 0x054 && off < 0x060)
        || off == 0x08C || off == 0x08E || (off >= 0x0A0 && off < 0x0B0)
        || (off >= 0x0B0 && off < 0x0E0 && (off - 0x0B0) % 12 < 8) || (off >= 0x0E0 && off < 0x100);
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
    case 0x084: return v & 0x0080;                                   // SOUNDCNT_X (channel flags: 0)
    case 0x066: case 0x06A: case 0x06E: case 0x076: case 0x07A: case 0x07E:
    case 0x086: case 0x08A: case 0x136: case 0x142: case 0x15A: case 0x206: case 0x20A: case 0x302:
        return 0;                                                    // unused, inside a readable block
    case 0x0B8: case 0x0C4: case 0x0D0: case 0x0DC: return 0;        // DMA counts: write-only
    case 0x0BA: case 0x0C6: case 0x0D2: return v & 0xF7E0;           // DMA0-2 control (no Game Pak DRQ)
    case 0x0DE: return v & 0xFFE0;                                   // DMA3 control
    default: return v;
    }
}

u32 *gba_lnlog, gba_lnlog_n, gba_lnlog_max;   // per-line display effects (gba.h)
// Backdrop color (palette entry 0) changed by an HBlank DMA: logged as
// offset 0x58 (after the display registers) when it differs after the
// line's DMAs. pre: remember the value; post: log a change.
u32 gba_hbpal;
GBA_NWS(lnlog_hbpal) __attribute__((noinline)) static void lnlog_hbpal(gba_t *g, bool pre)
{
    static u16 before;
    u16 v = *(const u16a *)&g->pal[0];
    if (pre) { before = v; return; }
    if (v != before && gba_lnlog_n + 2 <= gba_lnlog_max) {
        gba_lnlog[gba_lnlog_n] = (u32)g->vcount << 24 | 0x58u << 16 | v;
        gba_lnlog[gba_lnlog_n + 1] = before;
        gba_lnlog_n += 2;
    }
}
// The same log for DMA into display registers (gba_write16/32 fast path:
// HBlank DMA), before the write: n halfwords from off.
GBA_NWS(lnlog_dma) __attribute__((noinline)) static void lnlog_dma(gba_t *g, u32 off, u32 v, int n)
{
    for (int i = 0; i < n; i++, off += 2, v >>= 16)
        if (off >= 0x10 && off < 0x58 && g->vcount < 160 && gba_lnlog_n + 2 <= gba_lnlog_max) {
            gba_lnlog[gba_lnlog_n] = (u32)g->vcount << 24 | off << 16 | (v & 0xFFFF);
            gba_lnlog[gba_lnlog_n + 1] = IO16(g, off);
            gba_lnlog_n += 2;
        }
}
GBA_NWS(io_write16) GBA_ARMFN static void io_write16(gba_t *g, u32 off, u16 v)
{
    // Next event: recompute when an input changes (DISPSTAT, sound, FIFO
    // A/B, DMA, timers). Other registers do not move it (EVCHECK test).
    if (off == 0x04 || (off >= 0x80 && off < 0x90) || (off >= 0xA0 && off < 0xA8) ||
        (off >= 0xB0 && off < 0xE0) || (off >= 0x100 && off < 0x110) || gba_evcache_wide) {
        // TM2/TM3: the next event uses their counters and controls, not the
        // reload, and skips stopped ones (a stopped timer also ends a cascade
        // chain): a reload write, or a control write that leaves the timer
        // stopped, cannot move it (Flash save loops: 3 of 5 timer writes).
        u32 o = off & 0x3FE;
        bool keep = !gba_evcache_wide && (o == 0x108 || o == 0x10C ||
                    ((o == 0x10A || o == 0x10E) && !((IO16(g, o) | v) & 0x80)));
        if (!keep) g->ev_ok = 0;
    }
    off &= 0x3FE;
    if (off >= 0x400)
        return;
    u16 old = IO16(g, off);
    g->epoch++;
    if (off >= 0x10 && off < 0x58 && gba_lnlog && g->vcount < 160 && gba_lnlog_n + 2 <= gba_lnlog_max) {
        gba_lnlog[gba_lnlog_n] = (u32)g->vcount << 24 | off << 16 | v;   // per-line display effects (frontend)
        gba_lnlog[gba_lnlog_n + 1] = old;
        gba_lnlog_n += 2;
    }
    switch (off) {
    case 0x004: IO16(g, off) = (old & 7) | (v & 0xFFF8); return;   // DISPSTAT
    case 0x006: return;                                             // VCOUNT
    case 0x202: IO16(g, off) = old & ~v; return;                    // IF: ack
    case 0x130: return;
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
        g->flash_bank = g->save_type == GBA_SAVE_FLASH128 ? (v & 1) : 0;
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
            if (v == 0x90) g->flash_id_mode = true;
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
GBA_WARM static u8 *rom_load(gba_t *g, u32 page)
{
    g->rom_gen++; g->brk = 1;                   // brk: refresh fetch window
    u8 *p = g->rom_miss(g->ctx, page);
    if (g->rtc && !page) gba_rtc_patch(g, p);   // cartridge port values live in page 0
    return p;
}

static inline const u8 *rom_at(gba_t *g, u32 o)
{
    if (g->rom) return g->rom + o;
    u8 *p = g->rom_pages[o >> 16];
    if (!p) p = rom_load(g, o >> 16);
    return p + (o & 0xFFFF);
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
static u8 *plain_span(gba_t *g, u32 a, u32 bytes, bool rom, u32 *vo)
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
        return (u8 *)rom_at(g, o);
    }
}

GBA_NWS(dma_fast) static bool dma_fast(gba_t *g, u32 *ps, u32 *pd, u32 count, bool word, int sctl, int dctl)
{
    if (g->save_type == GBA_SAVE_EEPROM && ((*ps >> 24) == 0x0D || (*pd >> 24) == 0x0D)) return false;   // serial chip
    if ((*pd >> 24) == 0x04) {                                    // v144: display registers (DMA only, not BIOS copies)
#ifdef __NDS__
        // Layout pin: 64 bytes keep the NWRAM code after dma_fast at its v143
        // addresses (I-cache sets; 1942 -3 % from a one-line shift). 16 cycles per such DMA.
        asm volatile(".rept 16\n\tnop\n\t.endr");
#endif
        return g->in_dma && !gba_dmadisp_off && dma_disp(g, ps, pd, count, word, sctl, dctl);
    }
    int step = word ? 4 : 2;
    s32 ds = sctl == 0 ? step : sctl == 1 ? -step : 0;
    s32 dd = (dctl == 0 || dctl == 3) ? step : dctl == 1 ? -step : 0;
    u32 s = *ps, d = *pd;
    u32 s_end = s + (u32)(ds * (s32)(count - 1)), d_end = d + (u32)(dd * (s32)(count - 1));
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
                        memcpy(dh + done, rom_at(g, o + done), n);
                        done += n;
                    }
                } else if (ds) memcpy(dh, sh, bytes);
                else if (word) { u32 v; memcpy(&v, sh, 4); for (u32 i = 0; i < count; i++) memcpy(dh + 4 * i, &v, 4); }
                else { u16 v; memcpy(&v, sh, 2); for (u32 i = 0; i < count; i++) memcpy(dh + 2 * i, &v, 2); }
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
    u32 lim = word ? 0x54 : 0x56, m = word ? 0x3FC : 0x3FE;
    if ((d_end >> 24) != 0x04 || (d & 0x00FFFFFF) >= 0x400 || (d_end & 0x00FFFFFF) >= 0x400 ||
        (d & m) < 0x08 || (d_end & m) >= lim || (s_end >> 24) != sr) return false;
    const u8 *base = sr == 2 ? g->ewram : g->iwram;
    u32 smask = sr == 2 ? 0x3FFFF : 0x7FFF;
    u32 *lg = gba_lnlog, ln = gba_lnlog_n, lmax = gba_lnlog_max;
    bool log = lg && g->vcount < 160;
    u32 vc = (u32)g->vcount << 24;
    for (u32 i = 0; i < count; i++, s += (u32)ds, d += (u32)dd) {
        u32 off = d & m, v;
        if (word) v = *(const u32a *)&base[(s & ~3u) & smask];
        else v = *(const u16a *)&base[(s & ~1u) & smask];
        g->mem_writes++;
        for (u32 h = 0; h < (word ? 2u : 1u); h++, off += 2, v >>= 16) {
            if (log && off >= 0x10 && off < 0x58 && ln + 2 <= lmax) {
                lg[ln] = vc | off << 16 | (v & 0xFFFF);
                lg[ln + 1] = IO16(g, off);
                ln += 2;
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
GBA_HOT u8 gba_read8(gba_t *g, u32 a)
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
GBA_NWTAIL void *gba_eeprom_state(u32 *n) { *n = sizeof(ee); return &ee; }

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
        for (u32 b = 0; b < 8; b++) {               // "10": write
            u8 v = 0;
            for (u32 i = 0; i < 8; i++) v = (u8)(v << 1 | ee.in[p + 2 + w + 8 * b + i]);
            g->sram[(addr * 8 + b) & 0x1FFF] = v;
        }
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

GBA_HOT u16 gba_read16(gba_t *g, u32 a)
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

GBA_HOTD u32 gba_read32(gba_t *g, u32 a)   // release ITCM; DEV main RAM (DEV ITCM room for the stubs)
{
    BUSCNT(0, a);
    if ((a >> 24) == 0x0E || (a >> 24) == 0x0F)
        return save_read8(g, a) * 0x01010101u;
    a &= ~3u;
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

GBA_HOT void gba_write16(gba_t *g, u32 a, u16 v)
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
        if (g->in_dma && (a & 0x3FE) >= 0x08 && (a & 0x3FE) < 0x56) {
            if (gba_lnlog) lnlog_dma(g, a & 0x3FE, v, 1);   // per-line display effects (frontend)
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

GBA_HOT void gba_write32(gba_t *g, u32 a, u32 v)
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
