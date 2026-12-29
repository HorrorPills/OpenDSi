// Savestates: the whole GBA state at a gba_run exit, field by field.
//
// Purpose: fast DSi benchmarks. The host probe runs a game to a scene and
// saves; the DSi loads that state and measures only the scene (no boot,
// intros, menus). The DSi's state CRC after N more frames must equal the
// host's continuous run (exactness check of the state as well).
//
// Format: header, then each item as raw little-endian bytes in a fixed
// order (the table below). No pointers, no host-only caches: translator
// tables, the next-event cache and spin-skip snapshots start empty (they
// change no results, only speed). A new or changed item: bump the version.
#include "gba.h"
#include <string.h>
#ifdef __NDS__
#include <nds.h>
#endif
#ifdef __NDS__                  // T211: a save or load of a state is rare: main RAM (their NWRAM: dma_line_full)
#define GBA_STFN __attribute__((section(".late9x"), noinline, long_call))
#else
#define GBA_STFN
#endif

#define ST_MAGIC 0x5353444Fu            // "ODSS"
#define ST_VERSION 2   // 2: EEPROM buffer 112 bits

// gba_t fields that are GBA state (everything else: host pointers, callbacks,
// translator state, diagnostics, caches).
#define GF(f) { offsetof(gba_t, f), sizeof(((gba_t *)0)->f) }
static const struct { u16 off, n; } gfields[] = {
    GF(r), GF(cpsr), GF(tn16), GF(ts16), GF(tn32), GF(ts32), GF(pf_en), GF(pf_c), GF(t_nseq),
    GF(pf_cap0), GF(pf_nx0), GF(t_epoch), GF(tns16), GF(mtab), GF(psg_trig), GF(spsr), GF(bios_last),
    GF(bus_pc), GF(nzcv), GF(epoch), GF(mem_writes), GF(io_reads), GF(io_mask), GF(bank_r13), GF(bank_r14),
    GF(bank_spsr), GF(fiq_r8_12), GF(usr_r8_12), GF(halted), GF(intrwait_active), GF(cycles), GF(instructions),
    GF(io), GF(pal), GF(oam), GF(flash_state), GF(keys), GF(save_type), GF(save_dirty), GF(snd_fifo), GF(snd_r),
    GF(snd_n), GF(flash_id_mode), GF(flash_bank), GF(flash_cmd), GF(tm_reload), GF(tm_counter), GF(tm_last),
    GF(tm_delay), GF(dma_src), GF(dma_dst), GF(dma_cnt), GF(line_cycle), GF(tick_pending), GF(next_event),
    GF(ins_pending), GF(in_loop_sync), GF(vcount), GF(frames), GF(pipe_n), GF(pipe_pc), GF(pipe_op),
};
#define RF(f) { offsetof(gba_rtc_t, f), sizeof(((gba_rtc_t *)0)->f) }
static const struct { u16 off, n; } rfields[] = {
    RF(data), RF(dir), RF(ctrl), RF(chip_sio), RF(state), RF(bit), RF(shift), RF(cmd), RF(idx), RF(len),
    RF(status), RF(cs), RF(sck), RF(have_orig), RF(buf), RF(orig), RF(offset),
};

typedef struct { u8 *p; u32 n, cap; const u8 *q; bool bad; u32 (*rd)(void *ctx, void *dst, u32 n); void *ctx; } io_t;
GBA_STFN static void put(io_t *s, const void *src, u32 n)
{
    if (s->n + n > s->cap) { s->bad = true; return; }
    memcpy(s->p + s->n, src, n); s->n += n;
}
GBA_STFN static void get(io_t *s, void *dst, u32 n)
{
    if (s->n + n > s->cap) { s->bad = true; return; }
    if (s->rd) { if (s->rd(s->ctx, dst, n) != n) s->bad = true; }   // stream: straight into the target (no big buffer)
    else memcpy(dst, s->q + s->n, n);
    s->n += n;
}

GBA_STFN u32 gba_rom_id(gba_t *g)
{
    const u8 *p = g->rom ? g->rom : gba_rom_page0(g);
    u32 h = 0xFFFFFFFFu;                                       // CRC-32 (bitwise: small, rare)
    for (u32 i = 0xA0; i < 0xC0; i++) {
        h ^= p[i];
        for (int k = 0; k < 8; k++) h = (h >> 1) ^ (0xEDB88320u & -(h & 1));
    }
    return ~h ^ g->rom_size;
}

// Every item in order; save: dir = 1.
GBA_STFN static void items(gba_t *g, io_t *s, int dir)
{
    void (*mv)(io_t *, void *, u32) = dir ? (void (*)(io_t *, void *, u32))put : get;
    for (u32 i = 0; i < sizeof(gfields) / sizeof(gfields[0]); i++) mv(s, (u8 *)g + gfields[i].off, gfields[i].n);
    mv(s, g->ewram, GBA_EWRAM_SIZE);
    mv(s, g->iwram, GBA_IWRAM_SIZE);
    mv(s, g->vram, GBA_VRAM_SIZE);
    mv(s, g->sram, GBA_SRAM_SIZE);
    u32 n; void *p;
    p = gba_dma_state(&n); mv(s, p, n);
    p = gba_eeprom_state(&n); mv(s, p, n);
    for (u32 i = 0; i < 2; i++) { p = gba_spin_state(i, &n); mv(s, p, n); }
    for (u32 i = 0; i < 2; i++) { p = gba_atan_state(i, &n); mv(s, p, n); }
    u8 has_rtc = g->rtc != NULL;
    mv(s, &has_rtc, 1);
    if (has_rtc && g->rtc)
        for (u32 i = 0; i < sizeof(rfields) / sizeof(rfields[0]); i++) mv(s, (u8 *)g->rtc + rfields[i].off, rfields[i].n);
    else if (has_rtc) s->bad = true;                           // state with a clock, this run without one
}

GBA_STFN u32 gba_state_save(const gba_t *gc, u8 *out, u32 cap)
{
    gba_t *g = (gba_t *)gc;                                    // items() moves both ways; save only reads
    io_t s = { out, 0, cap, NULL, false, NULL, NULL };
    gba_tm_flush(g);
    u32 hdr[4] = { ST_MAGIC, ST_VERSION, gba_rom_id(g), 0 };
    put(&s, hdr, sizeof(hdr));
    items(g, &s, 1);
    if (s.bad) return 0;
    memcpy(out + 12, &s.n, 4);                                 // total size
    return s.n;
}

// Load from a stream (rd: bytes read). The DSi reads the file in place:
// no 520 KB buffer (the ROM cache and the translator use the heap).
GBA_STFN int gba_state_load_fn(gba_t *g, u32 (*rd)(void *ctx, void *dst, u32 n), void *ctx)
{
    u32 hdr[4];
    if (rd(ctx, hdr, sizeof(hdr)) != sizeof(hdr)) return -1;
    if (hdr[0] != ST_MAGIC) return -1;
    if (hdr[1] != ST_VERSION) return -2;
    if (hdr[2] != gba_rom_id(g)) return -3;
#if defined(ARM9) && defined(__NDS__) && !defined(ODSI_DEV)
    { extern const u8 *gba_svb; gba_svb = NULL; }                 // T235: the bank and the ID mode can change
#endif
    io_t s = { NULL, sizeof(hdr), hdr[3], NULL, false, rd, ctx };
    items(g, &s, 0);
    if (s.bad || s.n != hdr[3]) return -4;
    // Caches and host state: start empty (no results depend on them).
    g->stop = STOP_NONE;
    g->ev_ok = 0;
    gba_tm_lazy(g, 0, 0);                                      // v151g
    g->sio_on = 0; gba_sio_start(g);                           // T137: a transfer in a state starts again
    g->hbl_lazy = 1;                                           // v152d: native no-sync I/O to C until xl_hbl_due clears it
    g->brk = 1;
    g->in_dma = 0;
    g->xl_due = 0;
    g->pf_live = 0;
    g->bus_site = 0;
    g->spin_pc = 0;                                            // spin snapshot: none (a new one is taken)
    g->spin_miss = 0;
    gba_spin_late_reset(g);
    memset(g->xl_hot, 0, sizeof(g->xl_hot));
    memset(g->vram_dirty, 0xFF, sizeof(g->vram_dirty));       // the frontend copies all VRAM
    return 0;
}

typedef struct { const u8 *p; u32 n, at; } mem_rd_t;
GBA_STFN static u32 mem_rd(void *ctx, void *dst, u32 n)
{
    mem_rd_t *m = ctx;
    if (m->at + n > m->n) n = m->n - m->at;
    memcpy(dst, m->p + m->at, n); m->at += n;
    return n;
}
GBA_STFN int gba_state_load(gba_t *g, const u8 *in, u32 n)
{
    u32 total;
    if (n < 16) return -1;
    memcpy(&total, in + 12, 4);
    if (total != n) return -1;
    mem_rd_t m = { in, n, 0 };
    return gba_state_load_fn(g, mem_rd, &m);
}

extern void (*const gba_dma_run_p)(gba_t *g, int n);
// T325: dma_run for a sound DMA whose source and target are nowhere (00000000h-01FFFFFFh): only its time, its interrupt and the counts.
#ifdef __NDS__
__attribute__((section(".nwpad"), noinline, target("thumb"), optimize("Os")))
#endif
void gba_snd_void(gba_t *g, int n)                             // n: channel | FIFO << 8
{
    u32 ch = (u32)n >> 8; n &= 3;
    u32 cnt = IO16(g, 0xBA + 12 * n), s = g->dma_src[n], d = g->dma_dst[n];
    if (d >= 0x02000000 || s >= 0x01FFFFF0 || (cnt & 0x180) == 0x80 || !(cnt & 0x200) || g->in_dma) { gba_dma_run_p(g, n); return; }
    if (!(cnt & 0x180)) g->dma_src[n] = s + 16;
    u32 sr = s >> 24, dr = d >> 24, c = g->tn32[sr] + g->tn32[dr] + 3 * (g->ts32[sr] + g->ts32[dr]) + 2;
    g->mem_writes += 12;
    g->cycles += c;
    g->tick_pending += c;
    if (cnt & (1 << 14)) { IO16(g, 0x202) |= (u16)(0x100u << n); g->epoch++; }
    g->dma_cnt[n] = IO16(g, 0xB8 + 12 * n) & 0x3FFF;
    if (ev_sfix(g, ch, 1) && !ev_hb && !ev_sndoff) {              // T331: the next event at once (as gba_snd_fast)
        u32 a = (u32)(ev_tabs - evs.base); if (evs.lin < a) a = evs.lin;
        g->ev_abs = ev_oabs = evs.base + a;
    }
    //                                           // T327: nothing came: asks again at the next sample
}
#ifdef __NDS__
// T325: xl_ne_cut the other way: the event moved from old to g->next_event, which is later. Only when the old event was the end of the budget.
extern u32 xl_avail, xl_avcut, xl_shift;
#define SND_CAP 30000                  // CAP of xlate.c
#ifndef ODSI_DEV
void rs_patch(u32 *miss, u32 a);
extern const u32 rs_stx[1];
#endif
__attribute__((section(".twl.text"), noinline, target("arm"), optimize("O2"))) int xl_snd_put(gba_t *g, u32 os, u32 val, const u32 *saved, const u32 *site)   // as xl_io_last
{
    extern bool gba_snd_put(gba_t *g, u32 off, u32 v) __attribute__((long_call));
    u32 off = os & 0x00FFFFFF, old = g->next_event;
    if (os >> 24 != 2 || g->in_dma || g->hbl_lazy || !(IO16(g, 0x84) & 0x80) || !gba_snd_put(g, off, val)) return 0;
    g->ev_ok = 0;
    g->epoch++;
    g->mem_writes += 2;
#ifndef ODSI_DEV
    // T327: the next time from the site to rs_snd (as rs_patch does it)
    extern const u32 rs_snd[1];
    u32 *miss = (u32 *)(uintptr_t)site;
    if (miss && !((u32)(uintptr_t)miss & 3) && (miss[-1] >> 24) == 0xEB && (miss[1] & 0xFFFF0FFF) == 0xE1CB00B0 && ((miss[1] >> 12) & 15) <= 9 && g->tn16[4] == 1) {
        s32 d = (s32)(rs_snd - (miss + 1)); u32 w = 0xEB000000 | ((u32)d & 0xFFFFFF);
        if (d >= -0x800000 && d < 0x800000 && miss[-1] != w) { miss[-1] = w; DC_FlushRange(miss - 1, 4); IC_InvalidateRange(miss - 1, 4); }
    }
#endif
#if XL_BIAS
    if (g->snd_n[(off >> 2) & 1] < 19) return 2;                  // the other half of the word comes
    u32 cnt = XL_CNT(saved[9]), ne = gba_event_dist(g);
    s32 pos = (s32)(g->xl_used + cnt), rem = (s32)(old - g->tick_pending - g->ins_pending) - pos, rav = (s32)(xl_avail - xl_avcut) - pos;
    g->next_event = ne;
    if (__builtin_expect(ne < old, 0)) {                          // (cannot be; as xl_ne_cut)
        s32 r = (s32)(ne - g->tick_pending - g->ins_pending) - pos;
        if (r < rav) { xl_avcut += (u32)(rav - r); s32 l = (s32)cnt + r - 1; if (l < -1) { u32 e = (u32)(-1 - l); g->xl_used -= e; xl_shift += e; } }
    } else if (ne - old >= 32 && ne - old < 0x100000 && rem == rav && rem > 0) {
        u32 e = ne - old;
        xl_avcut -= e;                                            // (negative: added to avail)
        s32 r = rem + (s32)e < (s32)SND_CAP ? (s32)e : (s32)SND_CAP - rem;     // r10 holds up to CAP cycles
        if (rem + (s32)cnt == 0 && r >= 32) { g->xl_used += (u32)r; xl_shift -= (u32)r; }
    }
#endif
    return 2;
}
#ifndef ODSI_DEV
// T327: STRH into a FIFO that a sound DMA feeds, from its site: xl_snd_put without the way there. o: 0-7, r10: the running code's cycles. The time; 0: rs_stx.
// No event is due up to here (rs_snd). Samples in the cycles not yet ticked leave 17 bytes or more, so the push moves the next request the same.
__attribute__((section(".itcm.text.gbarel"), used, noinline, target("thumb"), optimize("Os"))) u32 gba_snd_fast(gba_t *g, u32 o, u32 v, u32 r10)
{
    u32 ch = o >> 2, n = g->snd_n[ch];
    if (!g->ev_ok || !ev_split || !((evs.sv >> ch) & 1) || (ev_sndoff | g->in_dma) || n > 30) return 0;
    u8 *f = g->snd_fifo[ch]; u32 w = (g->snd_r[ch] + n) & 31;
    if (!(w & 1)) *(u16a *)(f + w) = (u16)v; else { f[w] = (u8)v; f[(w + 1) & 31] = (u8)(v >> 8); }
    g->snd_n[ch] = (u8)(n + 2);
    g->epoch++;
    g->mem_writes += 2;
    u32 cost = g->tn16[4];
    if (n > 15 && ev_sfix(g, ch, n == 16 ? 1 : 2) && n > 16) {    // (n = 16: the other half of the word comes; the old end stays: an early event)
        u32 old = g->next_event, ne, cnt = XL_CNT(r10), tp = g->tick_pending;
        if (ev_hb) { g->ev_abs = ev_oabs = 0; ne = gba_event_dist(g); }
        else {
            u32 a = (u32)ev_tabs - (u32)evs.base; if (evs.lin < a) a = evs.lin;       // (the differences fit in 32 bits)
            g->ev_abs = ev_oabs = evs.base + a;
            ne = (u32)evs.base + a - ((u32)g->cycles - tp);
        }
        u32 q = tp + g->ins_pending + g->xl_used;
        s32 rem = (s32)(old - q - cnt), rav = (s32)(xl_avail - xl_avcut - g->xl_used - cnt);
        u32 e = ne - old;
        if (e - 32 < 0x100000 - 32 && rem == rav && rem > 0) {    // as xl_snd_put
            g->next_event = ne;
            xl_avcut -= e;
            s32 r = rem + (s32)e < (s32)SND_CAP ? (s32)e : (s32)SND_CAP - rem;
            if (rem + (s32)cnt == 0 && r >= 32) { g->xl_used += (u32)r; q += (u32)r; cost -= (u32)r; }
            s32 l = (s32)(ne - q);                                // evl_set
            if (ne >= 0x40000000u || l > 0x7FFF) l = 0x7FFF;
            if (l < -0x7FFF || (g->hbl_lazy | g->pf_live)) l = (s32)0x80000000; else { l = (s32)((u32)l << 16); if (g->irq_lazy) l--; }
            g->xl_evl = (u32)l;
        }
    }
    return cost;
}
__asm__(".pushsection .nwpad, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_snd\n"
    "rs_snd:\n str r0, [sp, #-4]!\n push {r1-r9}\n mrs r9, cpsr\n ldr r2, [r12, #0x9c]\n sub r1, r11, #0x04000000\n sub r1, r1, #0xa0\n subs r2, r2, r10\n ble 8f\n"
    "    cmp r1, #8\n bhs 8f\n tst r1, #1\n bne 8f\n ldr r5, [lr, #4]\n and r4, r5, #0xf000\n subs r4, r4, #0x1000\n movmi r4, #0x9000\n ldr r2, [sp, r4, lsr #10]\n"
    "    push {r12, lr}\n str lr, [sp, #-4]!\n mov r0, r12\n mov r3, r10\n bl gba_snd_fast\n add sp, sp, #4\n pop {r12, lr}\n"
    "    cmp r0, #0\n beq 8f\n add r10, r10, r0, lsl #16\n msr cpsr_f, r9\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "8:  msr cpsr_f, r9\n pop {r1-r9}\n ldr r0, [sp], #4\n ldr pc, =rs_stx\n .ltorg\n .popsection\n");
#endif
#endif

#ifdef __NDS__
__attribute__((section(".itcm.text.gbarel"), noinline, target("thumb"), optimize("Os")))
#endif
void ev_sfix_c(gba_t *g, u32 ch, u32 dk) { ev_sfix(g, ch, dk); }
