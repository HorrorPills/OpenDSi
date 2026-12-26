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
