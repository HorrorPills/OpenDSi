// OpenDSi GBA runner on the DSi. Clean-room code.
// Runs the clean-room GBA core (interpreter) for N frames. Shows frames on
// the top screen, logs progress to TRAP.LOG, and keeps the watchdog and the
// Wi-Fi link alive. This is a diagnostic run, not full-speed play.
#include <fat.h>
#include <nds.h>
#include <stdio.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../../common/odsi_shared.h"
#include "../../gbacore/gba.h"
#include "crash.h"

static void run_long_beat(void) { crash_main_beat++; }
#include "gba_run.h"
#include "gba_video.h"
#include "gba_audio.h"
#include "net.h"
#include "telemetry.h"

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);

#define PAGE 65536u

typedef struct {
    gba_t *g;
    FILE *f;
    u8 *cache;
    int slots;
    int *slot_page;
    int hand;
    u32 misses;
    u32 miss_ms;
    u32 t0;
    u32 win_ms, min_x10;        // 60-frame windows: last end, slowest fps x10
    u32 f0;                     // first frame of this run (savestate: its frame; else 0)
    u32 last_dispcnt;
    u32 dispcnt_logged;
    u32 forced_blank_frames;
    u32 render_ms, poll_ms, frame_cb_ms;
    u16 *screen;
    bool user_stop;
    bool play;                  // interactive (gba_play)
    char save_path[260];
    u32 refill_ok;              // T134: frames that may run without the VBlank wait
    int sav_fd, jnl_fd;         // T133: open for the whole run (-1: not)
    u32 save_bytes, save_crc, save_quiet, save_wait; // save_wait: quiet frames before a write (60; 600 after a failed write)
    u32 play_t0;                // real ms at frame 0
    u32 pf_next, pf_p, pf_off, pf_hits, pf_chunks, pf_pages, rom_bytes;   // T151 (rom_ahead)
    int pf_s, pf_hand;
    u32 last_vbl, waits, late, refill;  // frame lock: DS VBlank of the last frame, frames that waited / were late
} run_t;

static run_t *R;
#ifdef ODSI_DEV
#define XL_BLOCKS jita_stats.blocks
#define XL_MS (jita_stats.xl_us / 1000)
#else
#define XL_BLOCKS 0
#define XL_MS 0
#endif

bool jita_init(gba_t *g);
u8 *gba_rom_win;                       // T97: the complete ROM in one piece (4 MB boundary), else NULL
void jita_mirror(bool begin); void fm_begin(gba_t *g); void fm_end(void);
bool jita_alloc(void);
bool gba_jita_on = true;   // block translator, ARM + Thumb (TEST_LOG 1i, 1j), exact
#ifdef ODSI_DEV
void jita_log(void);
typedef struct { u32 blocks, runs, declined, retrans, flushes, words; u64 insns; u32 xl_us, checks; u64 nat_t, all_t, tinsns; u32 itcm, itcm_free; u32 t_scan, t_emit, t_cache, recs; u32 coll, evicted; u64 decl_cyc; u32 decl0; } jita_stats_t;
extern jita_stats_t jita_stats;
#endif

// State CRC: zlib CRC-32, the same as the host probe's STATE_HASH: the DSi
// run must give the host's value (exactness on the device itself).
#define crc32_buf(c, p, n) odsi_crc32((c), (p), (n))

static u32 state_crc(const gba_t *g)
{
    u32 h = 0;
    h = crc32_buf(h, g->r, sizeof(g->r));
    h = crc32_buf(h, &g->cpsr, 4);
    h = crc32_buf(h, &g->cycles, sizeof(g->cycles));
    h = crc32_buf(h, g->ewram, GBA_EWRAM_SIZE);
    h = crc32_buf(h, g->iwram, GBA_IWRAM_SIZE);
    h = crc32_buf(h, g->io, sizeof(g->io));
    h = crc32_buf(h, g->pal, sizeof(g->pal));
    h = crc32_buf(h, g->vram, GBA_VRAM_SIZE);
    h = crc32_buf(h, g->oam, sizeof(g->oam));
    h = crc32_buf(h, g->sram, GBA_SRAM_SIZE);
    return h;
}

// Raw bus ticks (33.5 MHz) from the telemetry timers 0+1.
static u32 prof_ticks(void) { return (u32)cpuGetTiming(); }

// Core state in DTCM (1-cycle data RAM, no main-RAM bus traffic for the
// registers, I/O, palette, OAM and page table). Large memories: main RAM.
// v150a: own section, linked first in .sbss (odsi_arm9.ld) and 256-byte aligned: the emitter's
// written-page marks need g & 0xFF == 0 (xlate.c rm_ok). A 1-byte DTCM variable linked before it
// (gba_core at 0x02FF4008) turned rm_ok off: a9sim est +12.8 % mean, 1943 +99 % (TEST_LOG v150a).
static gba_t gba_core __attribute__((section(".sbss.gbacore"), aligned(256)));
_Static_assert(sizeof(gba_t) <= 8 * 1024, "gba_t too large for DTCM");

// The GBA run gets its own 32 KB stack in main RAM. DMA to I/O syncs
// events, and those can start more DMA (sound FIFO, HBlank DMA): the
// recursion overflowed the 8.6 KB DTCM stack into the core struct (Lazarus,
// frame ~1930: crash in dma_run, sp inside gba_core; TEST_LOG 1r).
#define RUN_STACK_BYTES (32 * 1024)
#define DTCM_MIN_ROOM (3 * 1024)    // 1.5x the measured core-only depth on DTCM (GBA_STACK dtcm_used: 2,028 B).
                                    // v148r: was 4 KB; batch runs have ~3.8 KB, so EVERY run went to the main-RAM
                                    // aux stack (v148q: DTCM use 256 B, -7 % exact). Watermark guard: crash.c.
u32 gba_stackmode;                  // STACKMODE n: 0 = 3 KB threshold (default), 1 = old 4 KB, 2 = all on DTCM (no aux)
typedef struct { gba_t *g; u32 frames; u64 max_ins; } run_args_t;
static void run_entry(void *arg) { run_args_t *a = arg; gba_run(a->g, a->frames, a->max_ins); }
__attribute__((naked, target("arm"), noinline))
static void call_on_stack(void *arg, void (*fn)(void *), void *sp_top)
{
    asm volatile("push {r4, lr}\n\t"
                 "mov r4, sp\n\t"
                 "mov sp, r2\n\t"
                 "blx r1\n\t"
                 "mov sp, r4\n\t"
                 "pop {r4, pc}\n\t");
}

// Hybrid stack: the core runs on the DTCM stack (zero wait state: FireRed
// +3 % against a main-RAM stack). The deep callbacks (SD reads, the frame
// callback with saves, video and log flush) move to the aux stack in main
// RAM. Host probe: the deepest core-only chain is two levels of sound-DMA
// recursion (dma_run -> write -> sync -> tick -> snd_timer -> dma_run).
static u8 *aux_top;          // top of the aux stack, NULL = core already on it
static u8 *run_stack;        // aux stack (RUN_STACK_BYTES), allocated before the ROM cache (v148t)
static bool on_aux;
typedef struct { void *ctx; u32 arg; u8 *ret; } cb_args_t;
#define ON_AUX(fn, c, a, rettype) do {                                     \
        if (aux_top && !on_aux) {                                         \
            cb_args_t ca = { (c), (a), NULL };                            \
            on_aux = true;                                                \
            call_on_stack(&ca, fn##_aux, aux_top);                        \
            on_aux = false;                                               \
            return (rettype)ca.ret;                                       \
        }                                                                 \
    } while (0)

// T97: 8 MB on a 4 MB boundary. aligned_alloc wants 12 MB in one block: fill up to the boundary instead.
// T203: the filler can land in another hole of the heap (after a ROM over 8 MB the gap was only 24 KB: all later games of the session ran
// without the ROM window, -5 %, up to -16 %). Such a filler stays as a plug until the end, so the next one goes to the large block.
#define ROM_PAGES 155                                   // T355: 02400000 .. 02DB0000, the EWRAM copy at 02DC0000
#define ROM_FN __attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os")))
ROM_FN static u8 *rom_reserve(u32 size)
{
    u8 *plug[17], *got = NULL; u32 n = 0, k = 0;
    while (!got && k < 4) {
        u8 *at = malloc(size);
        free(at);
        if (!at) break;
        u32 pad = -(u32)(uintptr_t)at & 0x3FFFFF;
        if (pad && pad < 64) pad += 1u << 22;
        u8 *fill = pad ? malloc(pad - 8 * k) : NULL, *p = malloc(size);
        asm volatile("" :: "r"(fill), "r"(at));         // GCC drops an unused malloc / free pair
        if (p && !((uintptr_t)p & 0x3FFFFF)) got = p;
        else free(p);
        if (fill && (got || (fill != at && n < 16))) plug[n++] = fill;     // got: held too, so that the EWRAM copy goes above the ROM
        else { free(fill); k++; }
    }
    extern u8 *gba_ew_pool;
    if (got && !gba_ew_pool) {
        u8 *e = aligned_alloc(256 * 1024, 256 * 1024);  // T97: EWRAM copy above the ROM
        if (size > 8u << 20) {                          // room for the translator (2 MB, only below the store; the same request as in jita_alloc) and the rest of the run (0.7 MB) + 512 KB?
            while (n) free(plug[--n]);
            void *volatile a = aligned_alloc(4096, (2u << 20) + 4096), *volatile b = malloc(1200 * 1024);
            bool ok = a && b && (uintptr_t)e >= 0x02C00000 && (uintptr_t)e < 0x02E00000;
            free(b); free(a);
            if (!ok) { free(e); free(got); return NULL; }
            gba_ew_pool = e;
            jita_alloc();                               // it takes its place at once: SRAM (gba_mem_alloc) went into the gap first, and there was no translator (T355)
        }
        else gba_ew_pool = e;
    }
    while (n) free(plug[--n]);
    return got;
}
// The store for this ROM: *pool, or NULL (then gba_run_rom makes one of pages). kind: -1 no game yet, 0 pages, 1 on a 4 MB boundary (it stays). Result: the ROM is loaded whole
ROM_FN __attribute__((noipa)) static int rom_store(u8 **pool, u8 **raw, int *slots, int *kind, int whole)
{
    if (*kind == 1) return whole;
    if (*kind < 0 && gba_jita_on && isDSiMode()) {
        if ((*pool = rom_reserve(ROM_PAGES * PAGE))) *slots = ROM_PAGES;
    } else if (whole && *pool) { free(*raw); *pool = NULL; }
    if (!*pool && (whole || (*kind < 0 && gba_jita_on && isDSiMode())) && (*pool = rom_reserve(8u << 20))) *slots = 128;
    if (*pool && (*kind < 0 || whole)) { *raw = *pool; *kind = 1; return whole; }
    *kind = 0;
    return 0;
}

#define PAGE_FN __attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os")))
PAGE_FN static u8 *page_miss_body(void *ctx, u32 o);
static void page_miss_aux(void *a) {
    __asm__ volatile(".pushsection .text.page_miss_aux,1,\"ax\",%progbits\n .space 576\n .popsection");   // (keeps its size)
    cb_args_t *c = a; c->ret = page_miss_body(c->ctx, c->arg); }
static u8 *page_miss(void *ctx, u32 o)
{
    __asm__ volatile(".pushsection .text.page_miss,1,\"ax\",%progbits\n .space 340\n .popsection");   // (keeps its size)
    ON_AUX(page_miss, ctx, o, u8 *);
    return page_miss_body(ctx, o);
}

// T151: ROMs larger than the cache (8 MB): a new 64 KB page costs 9.5 ms on the DSi (DSi logs: 30-66 pages in the first 300 frames after
// a state: 0.3-0.6 s), more than half a frame. rom_preload fills the cache at the start (as for the smaller ROMs), rom_ahead reads the
// pages after the last new one in the idle time of a frame. Such a page has no entry in rom_pages before its first use, so the use is
// seen (a miss that only maps), and a real miss takes the slot of a page that was never used first.
bool gba_xllist_off;                                    // autorun XLLIST OFF
static u8 pf_new[256];                                  // slot: read ahead, not used yet (2: a page of the list, T188)
// T188: the ROM pages a game used are kept with its block list (ROMs over 8 MB): the next start reads these first. A session uses
// 30-60 pages, the cache has 128 or more: no SD stall (9.5 ms) in scenes seen before.
static u16 pf_have[256] __attribute__((section(".bzz,\"aw\",%nobits@")));   // T270: slot: pieces of 4 KB there (0xFFFF: the whole page)
static u32 pf_in[8] __attribute__((section(".bzz,\"aw\",%nobits@"))); u32 gba_rom_parts __attribute__((section(".bzz,\"aw\",%nobits@")));
__attribute__((long_call)) void gba_xl_part(bool on);
#define PG_AT (16 + 12 * GBA_PRE_LOW + 4 * GBA_PRM_MAX) // in the list file, after the RAM records: magic, 512 bits
#define PG_MAGIC 0x31474150u
static struct { u32 magic; u8 use[64]; } pg; static bool pg_new;
static u32 pre_id;
static inline __attribute__((always_inline)) void pg_mark(u32 p) { u8 b = (u8)(1u << (p & 7)); if (!(pg.use[(p >> 3) & 63] & b)) { pg.use[(p >> 3) & 63] |= b; pg_new = true; } }
__attribute__((long_call, noinline, section(".late9x"), target("thumb"), optimize("Os"))) static void pre_name(char *nm, size_t n, const u8 *page0, const char *path, u32 size)
{
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    pre_id = odsi_crc32(odsi_crc32(size, page0, 4096), b, strlen(b));
    snprintf(nm, n, "/OpenDSi/xl/%08lx.bin", (unsigned long)pre_id);
}
static u8 pf_last[512] __attribute__((section(".twl.bss")));      // T324: page: its last place (checked each time)
__attribute__((used, noinline, section(".twl.text"), target("arm"))) int pf_find2(run_t *r, u32 page)
{
    u8 *l = &pf_last[page & 511];
    if (*l < r->slots && r->slot_page[*l] == (int)page) return *l;
    for (int s = 0; s < r->slots; s++) if (r->slot_page[s] == (int)page) { *l = (u8)s; return s; }
    return -1;
}
__attribute__((naked, noinline, target("thumb"))) static int pf_find(run_t *r, u32 page)     // the old size: the code behind keeps its address
{
    __asm__("0: ldr r2, 1f\n bx r2\n .align 2\n1: .word pf_find2\n .space 36 - (. - 0b)\n");
}
static int pf_slot(run_t *r, u32 keep)                  // an empty slot, else one never used (not of the pages keep-4 .. keep+4), else -1
{
    for (int s = 0; s < r->slots; s++) if (r->slot_page[s] < 0 && s != r->pf_s) return s;
    for (int k = 0; k < r->slots; k++) {
        int s = r->pf_hand;
        r->pf_hand = (s + 1) % r->slots;
        if (pf_new[s] == 1 && s != r->pf_s && (keep == ~0u || (u32)r->slot_page[s] - (keep - 4) > 8)) return s;
    }
    if (keep == ~0u) for (int s = r->slots - 1; s >= 0; s--) if (pf_new[s] && s != r->pf_s) return s;   // T188: then those of the list
    return -1;
}
__attribute__((long_call, noinline, section(".late9x"), target("thumb"), optimize("Os"))) static void rom_preload(run_t *r, u32 size, const char *path)      // path: NULL: no list
{
    u32 t = tm_ms(), n = (size + PAGE - 1) / PAGE;
    if (n > (u32)r->slots) n = (u32)r->slots;
    if (r->slots > (int)sizeof(pf_new)) return;
    tm_fs_busy = true;
    fseek(r->f, 0, SEEK_SET);
    size_t got = 0; static u16 ord[256]; u32 np = (size + PAGE - 1) / PAGE, known = 0;
    memset(&pg, 0, sizeof pg); pg_new = false;
    if (path && fread(r->cache, 1, PAGE, r->f) == PAGE) {
        char nm[40]; int fd; pre_name(nm, sizeof nm, r->cache, path, size);
        if ((fd = open(nm, O_RDONLY)) >= 0) {
            if (lseek(fd, PG_AT, SEEK_SET) != PG_AT || read(fd, &pg, sizeof pg) != (int)sizeof pg || pg.magic != PG_MAGIC) memset(&pg, 0, sizeof pg);
            close(fd);
        }
    }
    u32 k = 0;
    for (u32 w = 0; w < 2; w++)                         // the pages of the list, then the others from the start of the ROM
        for (u32 p = 0; p < np && p < 512 && k < n; p++)
            if ((pg.use[p >> 3] >> (p & 7) & 1) != w) { ord[k++] = (u16)p; known += !w; }
    for (u32 i = 0, c; i < k; i += c) {
        for (c = 1; i + c < k && ord[i + c] == ord[i] + c; c++) { }
        fseek(r->f, (long)ord[i] * PAGE, SEEK_SET);
        size_t m = fread(r->cache + i * PAGE, 1, c * PAGE, r->f) / PAGE;
        for (u32 j = i; j < i + m; j++) { r->slot_page[j] = ord[j]; pf_new[j] = j < known ? 2 : 1; }
        got += m * PAGE;
    }
    tm_fs_busy = false;
    TRAPLOG("GBA_ROMPRE", "pages=%lu known=%lu ms=%lu", (unsigned long)(got / PAGE), (unsigned long)known, (unsigned long)(tm_ms() - t));
}
// T270: a page that is missing in play is read in pieces of 4 KB: at once only what the read needs, the rest in the idle time of the
// next pictures (86 games over 10 MB: 1-3 pieces are needed, a scene change can need 28 pages in one picture: 270 ms). Until it is
// whole it has no entry in rom_pages: all reads come to page_miss_body (or gba_rpart in gba_mem.c); after PF_READS of them the rest is read.
#define PIECE 4096u
#define PF_READS 4096u
#define PF_LINES 48                                     // screen lines two pieces may take (8 KB: about 1.2 ms, 19 lines)
PAGE_FN static void pf_mark(run_t *r, int s)            // pages in part and in use: while there is one, translated code takes the longer way for ROM loads
{
    bool now = r->slot_page[s] >= 0 && !pf_new[s] && pf_have[s] != 0xFFFF;
    if (now == (bool)(pf_in[s >> 5] >> (s & 31) & 1)) return;
    pf_in[s >> 5] ^= 1u << (s & 31);
    gba_rom_parts += now ? 1u : ~0u;
    if (gba_rom_parts == (now ? 1u : 0u)) gba_xl_part(now);
}
PAGE_FN static bool pf_read(run_t *r, int s, u32 want)  // pieces of the page of slot s
{
    u8 *dst = r->cache + (u32)s * PAGE; u32 at = (u32)r->slot_page[s] * PAGE; bool ok = true;
    tm_fs_busy = true;
    for (u32 i = 0, e; i < 16; i = e) {
        e = i + 1;
        if (!(want >> i & 1)) continue;
        while (e < 16 && (want >> e & 1)) e++;
        u32 n = (e - i) * PIECE, a = at + i * PIECE;
        fseek(r->f, (long)a, SEEK_SET);
        size_t m = fread(dst + i * PIECE, 1, n, r->f);
        if (m < n) { memset(dst + i * PIECE + m, 0xFF, n - m); if (a + m < r->g->rom_size) ok = false; }
    }
    tm_fs_busy = false;
    pf_have[s] |= (u16)want;
    gba_rpart_t *q = &gba_rpart[r->slot_page[s] & 7];
    if (q->p == dst) { q->have = pf_have[s]; if (q->have == 0xFFFF) { q->p = NULL; q->left = 0; } }
    if (pf_have[s] == 0xFFFF && !pf_new[s]) r->g->rom_pages[r->slot_page[s]] = dst;      // whole and in use
    pf_mark(r, s);
    return ok;
}
PAGE_FN static void pf_reset(run_t *r, const char *path) // start of a run: no page
{
    // Where the parts of the file are on the card: a seek does not read the FAT from the start of the file any more (4 KB: 1.4 -> 1.1 ms
    // on the DSi; much more with small clusters). A table without room would stay attached and be wrong: then the file is opened again.
    fseek(r->f, 0, SEEK_END);
    if (ftell(r->f) > 8 << 20) {
        tm_fs_busy = true;
        if (fatInitLookupCacheFile(r->f, 65536 + 16) > 0) { fclose(r->f); r->f = fopen(path, "rb"); }
        tm_fs_busy = false;
    }
    for (int i = 0; i < r->slots; i++) r->slot_page[i] = -1;
    memset(pf_have, 0xFF, sizeof pf_have); memset(gba_rpart, 0, sizeof gba_rpart); memset(pf_in, 0, sizeof pf_in);
    gba_rom_parts = 0; gba_xl_part(false);
}
PAGE_FN static void pf_take(run_t *r, int s, u32 page)  // slot s for another page, nothing read yet
{
    if (r->slot_page[s] >= 0) {
        gba_rpart_t *q = &gba_rpart[r->slot_page[s] & 7];
        if (q->p == r->cache + (u32)s * PAGE) { q->p = NULL; q->left = 0; }
        r->g->rom_pages[r->slot_page[s]] = NULL;
    }
    if (r->pf_s == s) r->pf_s = -1;
    r->slot_page[s] = -1; pf_mark(r, s);
    r->slot_page[s] = (int)page; pf_have[s] = 0; pf_new[s] = 1;             // (in use: the caller)
}
static u8 pf_age __attribute__((section(".bzz,\"aw\",%nobits@")));   // T271: pictures without a piece while a page in part is in use
PAGE_FN static bool pf_step(run_t *r, u32 size)         // the next two pieces; false: nothing to do
{
    pf_age = 0;
    int s = r->pf_s;
    if (s < 0 || pf_have[s] == 0xFFFF) {                // a page in part, first one in use
        s = -1;
        for (int i = 0; i < r->slots; i++) if (r->slot_page[i] >= 0 && pf_have[i] != 0xFFFF && (s < 0 || (pf_new[s] && !pf_new[i]))) s = i;
        if (s < 0) {                                    // the next page not read yet: up to 4 ahead
            u32 p = r->pf_next, e = p + 4;
            while (p < e && p * PAGE < size && pf_find(r, p) >= 0) p++;
            if (p >= e || (p + 1) * PAGE > size || (s = pf_slot(r, r->pf_next)) < 0) return false;
            pf_take(r, s, p); r->pf_pages++;
        }
        r->pf_s = s;
    }
    u32 i = 0; while (pf_have[s] >> i & 1) i++;
    r->pf_chunks++;
    return pf_read(r, s, (i < 15 ? 3u << i : 1u << i) & ~(u32)pf_have[s]);
}
PAGE_FN static bool pf_more(run_t *r, u32 size) { return pf_step(r, size); }   // (in the idle time)
PAGE_FN static void pf_busy(run_t *r)                   // each picture while a page in part is in use: no idle time for 8 pictures: two pieces now, then every 4 pictures
{
    if (++pf_age < 8) return;
    if (r->pf_s >= 0 && pf_new[r->pf_s]) r->pf_s = -1;  // the page in use first
    pf_step(r, r->rom_bytes);
    pf_age = 4;
}
static void rom_ahead(run_t *r, u32 size)               // play_frame, before the wait for the VBlank
{
    if (r->slots > (int)sizeof(pf_new)) return;
    while (r->pf_next) {
        u32 left = (192u + 263u - REG_VCOUNT) % 263u;
        if (left < PF_LINES || gbav_vblanks != r->last_vbl) return;
        if (!pf_more(r, size)) r->pf_next = 0;
    }
}

PAGE_FN static u8 *page_miss_body(void *ctx, u32 o)     // gba_rom_n bytes from o on are needed (in one page). Result: the start of the page
{
    run_t *r = ctx;
    u32 page = o >> 16, m = (2u << (((o & 0xFFFF) + gba_rom_n - 1) >> 12)) - (1u << (o >> 12 & 15));
    r->pf_next = page + 1;                              // T151: the idle time reads on from here
    pg_mark(page);
    int s = pf_find(r, page);
    if (s >= 0 && pf_have[s] == 0xFFFF) {               // read before (rom_preload, rom_ahead): only map it
        pf_new[s] = 0; r->pf_hits++;
        return r->g->rom_pages[page] = r->cache + (u32)s * PAGE;
    }
    if (s < 0) {
        s = pf_slot(r, ~0u);
        if (s < 0) {                                    // all in use: the oldest
            s = r->hand;
            r->hand = (r->hand + 1) % r->slots;
        }
        pf_take(r, s, page); r->misses++;
    }
    pf_new[s] = 0;
    u8 *dst = r->cache + (u32)s * PAGE;
    gba_rpart_t *q = &gba_rpart[page & 7];
    if (q->p != dst) { q->p = dst; q->page = page; q->have = pf_have[s]; q->left = PF_READS + 1; }
    if (!page || !q->left) m = 0xFFFF;
    else q->left--;
    if (m &= ~(u32)pf_have[s]) {
        u32 t = tm_ms();
        u8 ph_in = r->g->phase;
        r->g->phase = GBA_PH_SD;
        pf_read(r, s, m);
        r->miss_ms += tm_ms() - t;
        r->g->phase = ph_in;
    }
    pf_mark(r, s);
    return dst;
}

GBA_NWS(on_io) static void on_io(void *ctx, u32 addr, u32 value, int size, u32 pc)
{
    run_t *r = ctx;
    if ((addr & 0x3FF) == 0 && (value & 0xFFFF) != r->last_dispcnt) {
        r->last_dispcnt = value & 0xFFFF;
        if (r->dispcnt_logged++ < 48)
            TRAPLOG("GBA_DISPCNT", "frame=%lu value=%04lx mode=%lu forced_blank=%lu bg=%lx obj=%lu pc=%08lx",
                    (unsigned long)r->g->frames, (unsigned long)(value & 0xFFFF),
                    (unsigned long)(value & 7), (unsigned long)((value >> 7) & 1),
                    (unsigned long)((value >> 8) & 15), (unsigned long)((value >> 12) & 1),
                    (unsigned long)pc);
    }
    (void)size;
}

__attribute__((used)) static void on_swi(void *ctx, u32 num, u32 pc) { (void)ctx; (void)num; (void)pc; }

static u32 save_size(int type)
{
    switch (type) {
    case GBA_SAVE_FLASH128: return 128 * 1024;
    case GBA_SAVE_FLASH64: return 64 * 1024;
    case GBA_SAVE_SRAM: return 32 * 1024;
    case GBA_SAVE_EEPROM: return 8 * 1024;              // 512 B chips use the first 512 bytes
    default: return 0;
    }
}

// v152c (review R1): the .sav is replaced, never truncated in place. The new
// image goes to <save>.new (complete and closed), the old .sav becomes
// <save>.old, the .new becomes the .sav, then the .old goes. A stop at any step
// leaves one complete image: save_load takes the .sav, else the .new (only
// complete ones have the full size), else the .old.
static void save_side(char *out, size_t n, const char *save_path, const char *ext)
{
    snprintf(out, n, "%s%s", save_path, ext);
}

static bool save_replace(run_t *r)
{
    char nw[sizeof(r->save_path) + 4], old[sizeof(r->save_path) + 4];
    save_side(nw, sizeof(nw), r->save_path, ".new");
    save_side(old, sizeof(old), r->save_path, ".old");
    FILE *f = fopen(nw, "wb");
    if (!f) return false;
    size_t n = fwrite(r->g->sram, 1, r->save_bytes, f);
    if ((fclose(f) != 0) | (n != r->save_bytes)) { remove(nw); return false; }
    remove(old);                                        // left by an earlier stop (rename does not replace)
    bool had = rename(r->save_path, old) == 0;          // no .sav yet: first save
    if (rename(nw, r->save_path) != 0) {
        if (had) rename(old, r->save_path);
        return false;
    }
    if (had) remove(old);
    return true;
}

// Read the save into SRAM (the caller filled it with 0xFF). A shorter file
// (512-byte EEPROM, other tools) fills the start; a longer one gives its start.
// Returns the bytes read.
__attribute__((noinline, section(".latez"))) static size_t save_load(run_t *r)
{
    FILE *f = fopen(r->save_path, "rb");
    if (!f) {                                           // stopped inside save_replace: recover
        char side[sizeof(r->save_path) + 4];
        static const char *const ext[2] = { ".new", ".old" };
        for (int k = 0; k < 2 && !f; k++) {
            save_side(side, sizeof(side), r->save_path, ext[k]);
            FILE *s = fopen(side, "rb");
            if (!s) continue;
            bool whole = fseek(s, 0, SEEK_END) == 0 && ftell(s) == (long)r->save_bytes;
            fclose(s);
            if ((whole || k) && rename(side, r->save_path) == 0) {
                TRAPLOG("GBA_SAVE_RECOVER", "from=%s", side);
                f = fopen(r->save_path, "rb");
            }
        }
        if (!f) return 0;
    }
    size_t got = fread(r->g->sram, 1, r->save_bytes, f);
    fclose(f);
    return got;
}

// T255: no save here: the one in the folder "saves" (nds_loader.c)
bool save_adopt(const char *sav);
__attribute__((noinline, section(".latez"))) static size_t save_first(run_t *r)
{
    size_t got = save_load(r); u32 i = 0;
    while (i < r->save_bytes && r->g->sram[i] == 0xFF) i++;
    return i == r->save_bytes && save_adopt(r->save_path) ? save_load(r) : got;
}

// T133: a save must not search the game folder. With some hundred games one search takes 0.5 s (DSi, 2026-12-22) and
// save_replace needs about 8: the game stood still for 4 s with the last sound looping, the watchdog (3 s) took it for a
// hang, its report waited for the card in use, and the console restarted. Now the .sav is opened (or made) once before the
// run and written in place. Power loss: the image goes to one journal file first (own small folder), complete with its CRC,
// then into the .sav, then the journal is marked done. save_journal_replay repairs an unfinished .sav at the next start.
#define SAVE_JNL ODSI_DIR "/save.jnl"
#define SAVE_JMAGIC 0x314A534Fu          // "OSJ1"
typedef struct { u32 magic, bytes, crc, pad; char path[496]; } save_jhdr_t;   // 512 bytes, then the image
_Static_assert(sizeof(save_jhdr_t) == 512, "journal header");
static save_jhdr_t save_jh;
extern volatile bool crash_wd_pause;
#define SAVE_FN __attribute__((noinline, section(".late9"), target("thumb"), optimize("Os")))

SAVE_FN static bool fd_put(int fd, u32 off, const void *p, u32 n)
{
    return lseek(fd, (off_t)off, SEEK_SET) == (off_t)off && write(fd, p, n) == (ssize_t)n && fsync(fd) == 0;
}

// An unfinished save of any game (buf: room for 128 KB; the caller fills it again after this).
SAVE_FN static void save_journal_replay(u8 *buf)
{
    int j = open(SAVE_JNL, O_RDWR);
    if (j < 0) return;
    save_jhdr_t *h = &save_jh;
    if (read(j, h, sizeof(*h)) == (ssize_t)sizeof(*h) && h->magic == SAVE_JMAGIC && h->bytes && h->bytes <= 128 * 1024 &&
        read(j, buf, h->bytes) == (ssize_t)h->bytes && odsi_crc32(0, buf, h->bytes) == h->crc) {
        h->path[sizeof(h->path) - 1] = 0;
        int f = open(h->path, O_RDWR | O_CREAT, 0666);
        bool ok = f >= 0 && fd_put(f, 0, buf, h->bytes);
        if (f >= 0 && close(f) != 0) ok = false;
        TRAPLOG("GBA_SAVE_REPLAY", "path=%s bytes=%lu ok=%d", h->path, (unsigned long)h->bytes, ok);
        if (ok) { h->magic = 0; fd_put(j, 0, h, sizeof(*h)); }
    }
    close(j);
}

// Before the run, after save_load: from here on no save searches a folder.
SAVE_FN static void save_open(run_t *r)
{
    r->jnl_fd = open(SAVE_JNL, O_RDWR | O_CREAT, 0666);
    r->sav_fd = open(r->save_path, O_RDWR);
    if (r->sav_fd < 0) {                                // no save yet: make it now (the chip's erased state)
        r->sav_fd = open(r->save_path, O_RDWR | O_CREAT, 0666);
        if (r->sav_fd >= 0 && !fd_put(r->sav_fd, 0, r->g->sram, r->save_bytes)) { close(r->sav_fd); r->sav_fd = -1; }
    }
    TRAPLOG("GBA_SAVE_OPEN", "sav=%d journal=%d", r->sav_fd >= 0, r->jnl_fd >= 0);
}

SAVE_FN static void save_close(run_t *r)
{
    if (r->sav_fd >= 0) close(r->sav_fd);
    if (r->jnl_fd >= 0) close(r->jnl_fd);
    r->sav_fd = r->jnl_fd = -1;
}

SAVE_FN static bool save_write(run_t *r, u32 crc)
{
    if (r->sav_fd < 0 || r->jnl_fd < 0) return save_replace(r);
    save_jhdr_t *h = &save_jh;
    memset(h, 0, sizeof(*h));                           // an old header must not name a half-written image
    if (!fd_put(r->jnl_fd, 0, h, sizeof(*h)) || !fd_put(r->jnl_fd, sizeof(*h), r->g->sram, r->save_bytes)) return false;
    h->magic = SAVE_JMAGIC; h->bytes = r->save_bytes; h->crc = crc;
    snprintf(h->path, sizeof(h->path), "%s", r->save_path);
    if (!fd_put(r->jnl_fd, 0, h, sizeof(*h))) return false;
    if (!fd_put(r->sav_fd, 0, r->g->sram, r->save_bytes)) return false;   // the journal stays valid: repaired at the next start
    h->magic = 0;
    fd_put(r->jnl_fd, 0, h, sizeof(*h));
    return true;
}

// Write the .sav if its content changed since the last load/write.
__attribute__((noinline)) static bool save_flush(run_t *r)   // (v152e: not inlined into on_frame_body: its hot slot)
{
    gba_t *g = r->g;
    g->save_dirty = 0;
    r->save_quiet = 0;
    if (!r->save_bytes) return true;
    u32 crc = odsi_crc32(0, g->sram, r->save_bytes);
    if (crc == r->save_crc) return true;
    u32 t = tm_ms();
    bool wp = crash_wd_pause;
    crash_wd_pause = true;                              // a slow card is not a hang (30 s limit stays)
    bool ok = save_write(r, crc);
    crash_wd_pause = wp; crash_main_beat++;
    if (ok) r->save_crc = crc;
    else r->save_quiet = 1;                             // retry after 600 quiet frames (a full or locked card: no stall each second)
    r->save_wait = ok ? 60 : 600;
    TRAPLOG("GBA_SAVE_WRITE", "path=%s bytes=%lu ok=%d crc=%08lx ms=%lu", r->save_path,
            (unsigned long)r->save_bytes, ok, (unsigned long)crc, (unsigned long)(tm_ms() - t));
    return ok;
}

bool gba_no_save;              // NOSAVE autorun: no .sav read or write (tests; release too: test copies run GBAPLAY)
bool gba_endshot;              // SHOTS AUTO: grab the last frame before gbav_stop (gba_video.c gbav_shot_grab)
char gba_state_file[128];       // savestate to load before the run ("": none; main.c batch)
u32 gba_measure_from;           // autorun MEASURE n: fps from GBA frame n (multiple of 60; the frames before warm the translator)
#ifdef ODSI_DEV
const char *gba_shot_frames;   // SHOTS autorun: ",600,1200,"
u32 gba_crash_at;              // CRASHAT autorun: data abort test at this GBA frame (DEV)
bool gba_memhash;              // MEMHASH autorun: state hash every 60 frames
u32 gba_mh_lo, gba_mh_hi;      // MEMHASH2 lo hi: per frame, per region
u32 gba_iwdump, gba_ewdump;                // IWDUMP frame
u32 gba_tr_lo, gba_tr_hi;      // TRACEW lo hi: IRQ/spin/native trace
u32 gba_iprof_lo, gba_iprof_hi;   // IPROF lo hi [window]
u32 gba_iprof_win;
u32 gba_iprof_res[24][2], gba_iprof_res_n, gba_iprof_res_cls[3], gba_iprof_auto;   // last IPROF result (batch output)
u32 gba_xl_thr;                // XLHOT n (0 = default)
bool gba_main_stack;           // MAINSTACK: whole run on the main-RAM stack (A/B)
#endif
// Scripted buttons (release builds too: benchmarks of the real product) for device tests (autorun KEYS): "BTN@start[/period*count][:len],..."
// e.g. "A@1900/40*250:4" = A for 4 frames at 1900, 1940, ... (250 times).
const char *gba_key_script;
static u32 script_keys(u32 frame)
{
    static const char *names[10] = { "A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L" };
    u32 held = 0;
    const char *p = gba_key_script;
    while (p && *p) {
        char btn[8] = ""; unsigned st = 0, per = 0, cnt = 1, len = 4;
        int i = 0;
        while (*p && *p != '@' && i < 7) btn[i++] = *p++;
        if (*p == '@') p++;
        st = (unsigned)strtoul(p, (char **)&p, 10);
        if (*p == '/') { per = (unsigned)strtoul(p + 1, (char **)&p, 10); if (*p == '*') cnt = (unsigned)strtoul(p + 1, (char **)&p, 10); }
        if (*p == ':') len = (unsigned)strtoul(p + 1, (char **)&p, 10);
        if (*p == ',') p++;
        if (frame >= st) {
            u32 d = frame - st, k = per ? d / per : 0;
            if (k < cnt && d - k * per < len)
                for (int b = 0; b < 10; b++) if (!strcmp(btn, names[b])) held |= 1u << b;
        }
    }
    return held;
}

// T176: the list of translated blocks on the card: /OpenDSi/xl/<id>.bin, 16 bytes + 12 per block + RAM code (T180). The file gets its full size when it is
// made (before the game starts): in play only bytes inside it change, never the folder or the FAT. xlate.c has the list itself.
#define PRE_FN __attribute__((long_call, noinline, section(".late9x"), target("thumb"), optimize("Os")))
typedef struct { u32 k, r0, r1; } pre_t;
extern pre_t *gba_pre; extern u32 gba_pre_n;
bool jita_pre_alloc(void); bool jita_pre_add(u32 k, u32 r0, u32 r1); bool jita_pre_step(gba_t *g, u32 left); extern u32 *gba_prm, gba_prm_n; void jita_pre_log(void); bool jita_pre_heat(void);
#define PRE_MAGIC 0x33584C4Fu                           // "OLX3": T180: then the RAM records; T308: regions of the accesses
#define PRM_AT (16 + 12 * GBA_PRE_LOW)
#define PRX_AT (PG_AT + 80)                             // T256: blocks from GBA_PRE_LOW on (25 s of a fight in a large romhack: 3,400 blocks)
#define PRE_CORE 3072u                                  // T263: these are the first ones (the core code of a game: learned first, used everywhere)
#define PRE_KEEP 8448u                                  // blocks kept when the list is nearly full
static int pre_fd = -1;
static u32 pre_saved, prm_saved, pre_frame;
static u32 ht_at __attribute__((section(".twl.bss"))), ht_next __attribute__((section(".twl.bss")));   // T338: heat levels: next block to write, next time
static u8 *page_miss(void *ctx, u32 o);
PAGE_FN const u8 *gba_rom_src(gba_t *g, u32 o, u32 n)    // T271: n bytes of code (one page) from a page in use that is there in part; NULL: no such page
{
    int s;
    if (!gba_rom_parts || (s = pf_find(g->ctx, o >> 16)) < 0 || pf_new[s]) return NULL;
    gba_rom_n = n;
    return page_miss(g->ctx, o) + (o & 0xFFFF);
}
PRE_FN bool gba_rom_here(gba_t *g, u32 a)
{
    // T180: a page that was read but not used yet is mapped here (as page_miss_body): the translator reads mapped pages only (Mario
    // Advance 1: 914 of 1605 blocks were not made). Also the next one for a block near the page end.
    run_t *r = g->ctx;
    for (u32 p = (a & 0x1FFFFFF) / PAGE, e = ((a & 0x1FFFFFF) + 512) / PAGE; p <= e && p * PAGE < g->rom_size; p++) {
        if (g->rom_pages[p]) continue;
        int s = pf_find(r, p);
        if (s < 0 || pf_have[s] != 0xFFFF) return false;
        pf_new[s] = 0; r->pf_hits++; pg_mark(p);
        g->rom_pages[p] = r->cache + (u32)s * PAGE;
    }
    return true;
}
PRE_FN static bool pre_put(u32 off, const void *p, u32 n) { return lseek(pre_fd, (off_t)off, SEEK_SET) == (off_t)off && write(pre_fd, p, n) == (ssize_t)n; }
static u32 blk_at(u32 i) { return i < GBA_PRE_LOW ? 16 + 12 * i : PRX_AT + 12 * (i - GBA_PRE_LOW); }
PRE_FN static bool blk_put(u32 i, u32 n)                // blocks i.. of the list into the file
{
    u32 a = i < GBA_PRE_LOW ? GBA_PRE_LOW - i : 0;
    if (a > n) a = n;
    return (!a || pre_put(blk_at(i), gba_pre + i, 12 * a)) && (a == n || pre_put(blk_at(i + a), gba_pre + i + a, 12 * (n - a)));
}
__asm__(".section .late9x,\"ax\",%progbits\n .space 616\n .previous");   // T258: the data behind keeps its address
PRE_FN static void pg_write(void)
{
    if (!pg_new) return;
    pg.magic = PG_MAGIC; pg_new = false;
    pre_put(PG_AT, &pg, sizeof pg);
}
PRE_FN static bool pre_write(u32 max)      // up to max new entries, then the header with the count
{
    u32 n = gba_pre_n - pre_saved;
    if (n > max) n = max;
    u32 m = gba_prm_n - prm_saved;
    if (m > (max - n) * 3) m = (max - n) * 3;
    u32 h[4] = { PRE_MAGIC, pre_id, pre_saved + n, prm_saved + m };
    tm_fs_busy = true;
    pg_write();
    bool ok = blk_put(pre_saved, n) && (!m || pre_put(PRM_AT + 4 * prm_saved, gba_prm + prm_saved, 4 * m)) && pre_put(0, h, 16);
    fsync(pre_fd);
    tm_fs_busy = false;
    if (ok) { pre_saved += n; prm_saved += m; } else { close(pre_fd); pre_fd = -1; }
    return ok;
}
__attribute__((long_call, noinline, section(".latez"), target("thumb"), optimize("Os"))) static void pre_open(run_t *r, const char *path, u32 size)
{
    gba_t *g = r->g; char nm[40]; u32 h[4] = { 0 };
    pre_fd = -1; pre_saved = prm_saved = pre_frame = 0; gba_pre = NULL;
    if (gba_xllist_off || !gba_jita_on || !isDSiMode() || !jita_pre_alloc()) return;
    u32 t = tm_ms();
    pre_name(nm, sizeof nm, gba_rom_page0(g), path, size);
    tm_fs_busy = true;
    pre_fd = open(nm, O_RDWR);
    u32 n = 0; bool again = false;
    if (pre_fd >= 0 && read(pre_fd, h, 16) == 16 && h[0] == PRE_MAGIC && h[1] == pre_id && h[2] <= GBA_PRE_MAX) {
        n = h[2];
        u32 skip = n > GBA_PRE_MAX * 7 / 8 ? n - PRE_KEEP : 0; pre_t e[42];
        for (u32 i = 0, go = 1; i < n; go = 0) {
            if (skip && i == PRE_CORE) { i += skip; skip = 0; go = 1; }
            u32 c = n - i < 42 ? n - i : 42;
            if (skip && c > PRE_CORE - i) c = PRE_CORE - i;
            if (i < GBA_PRE_LOW && c > GBA_PRE_LOW - i) c = GBA_PRE_LOW - i;
            if (go || i == GBA_PRE_LOW) lseek(pre_fd, blk_at(i), SEEK_SET);
            if (read(pre_fd, e, 12 * c) != (int)(12 * c)) break;
            for (u32 j = 0; j < c; j++) jita_pre_add(e[j].k, e[j].r0, e[j].r1);
            i += c;
        }
        again = gba_pre_n != n;                         // some left out: written again below
        if (h[3] <= GBA_PRM_MAX && lseek(pre_fd, PRM_AT, SEEK_SET) == PRM_AT && read(pre_fd, gba_prm, 4 * h[3]) == (int)(4 * h[3])) {
            u32 i = 0;                                  // whole records only (the power can go at any time)
            while (i + 4 <= h[3] && gba_prm[i + 3] - 1u < 256 && i + 4 + gba_prm[i + 3] <= h[3]) i += 4 + gba_prm[i + 3];
            gba_prm_n = prm_saved = i;
        }
    } else {
        if (pre_fd >= 0) close(pre_fd);
        mkdir("/OpenDSi/xl", 0777);
        pre_fd = open(nm, O_RDWR | O_CREAT | O_TRUNC, 0666);
        memset(gba_pre, 0, 12 * GBA_PRE_LOW);
        if (pre_fd >= 0 && (!pre_put(0, h + 3, 4) || !pre_put(16, gba_pre, 12 * GBA_PRE_LOW) || !pre_put(PRM_AT, memset(gba_prm, 0, 4 * GBA_PRM_MAX), 4 * GBA_PRM_MAX))) { close(pre_fd); pre_fd = -1; }
        if (pre_fd >= 0) fsync(pre_fd);
    }
    if (pre_fd >= 0 && size > 8u << 20 && (pg.magic != PG_MAGIC || h[0] != PRE_MAGIC || h[1] != pre_id)) { pg_new = true; pg_write(); fsync(pre_fd); }   // the file grows here, not in play
    if (pre_fd >= 0 && lseek(pre_fd, 0, SEEK_END) < (off_t)blk_at(GBA_PRE_MAX)) { pre_put(PRX_AT, gba_pre, 12 * (GBA_PRE_MAX - GBA_PRE_LOW)); fsync(pre_fd); }   // T256: the room, once (any content: the header counts)
    tm_fs_busy = false;
    if (!again) pre_saved = gba_pre_n; else if (pre_fd >= 0) pre_write(GBA_PRE_MAX);
    TRAPLOG("GBA_XLLIST", "file=%s ok=%d n=%lu of=%lu ms=%lu", nm, pre_fd >= 0, (unsigned long)gba_pre_n, (unsigned long)n, (unsigned long)(tm_ms() - t));
}
PRE_FN static void pre_close(void)
{
    if (pre_fd >= 0 && gba_pre && (gba_pre_n > pre_saved || gba_prm_n > prm_saved || pg_new)) pre_write(2 * GBA_PRE_MAX);
    if (pre_fd >= 0 && gba_pre && jita_pre_heat()) blk_put(0, pre_saved);     // T337
    if (pre_fd >= 0) close(pre_fd);
    pre_fd = -1;
    jita_pre_log(); ht_at = ht_next = 0;
    gba_pre = NULL;
}
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) static void pre_heat_idle(u32 frame)   // T338: the heat levels, 170 blocks per call
{
    if (frame < 3600 || (s32)(frame - ht_next) < 0) return;
    if (!ht_at && !jita_pre_heat()) { ht_next = frame + 14400; return; }
    u32 n = pre_saved - ht_at;
    if (n > 170) n = 170;
    tm_fs_busy = true;
    bool ok = blk_put(ht_at, n); ht_at += n;
    if (ht_at >= pre_saved) { fsync(pre_fd); ht_at = 0; ht_next = frame + 14400; }
    tm_fs_busy = false;
    if (!ok) { close(pre_fd); pre_fd = -1; }
}
// The idle time of a frame: blocks of the list; every 30 s the new entries (2 KB per frame, only with half a frame left).
PRE_FN static void pre_idle(run_t *r, u32 frame)
{
    for (;;) {
        u32 left = (192u + 263u - REG_VCOUNT) % 263u;       // a block takes 6 lines, seldom 20
        if (left < 32 || gbav_vblanks != r->last_vbl) return;
        if (!jita_pre_step(r->g, left)) {
            if (pre_fd >= 0 && left > 130 && !r->save_quiet && gba_pre_n + gba_prm_n > pre_saved + prm_saved && (gba_pre_n - pre_saved + (gba_prm_n - prm_saved) / 16 >= 32 || frame - pre_frame >= 7200) && frame - pre_frame >= 1800) {
                pre_write(170);
                if (gba_pre_n == pre_saved && gba_prm_n == prm_saved) pre_frame = frame;
            } else if (pre_fd >= 0 && left > 130 && !r->save_quiet) pre_heat_idle(frame);
            return;
        }
    }
}

// Recorder (gba_audio.c): time of this frame in screen lines since the VBlank it started at, what the last wait did, SD reads for the ROM.
__attribute__((noinline, long_call, section(".late9x"))) void gba_rec_run(u32 *q)
{
    static u32 p[4] __attribute__((section(".late9x.d")));
    run_t *r = R; u32 v = REG_VCOUNT, b = gbav_vblanks, l;
    if (!r) { q[0] = q[1] = q[6] = 0; return; }
    l = (b - r->last_vbl) * 263 + (v >= 192 ? v - 192 : v + 71);
    q[0] = (r->g->frames & 0xFFFF) | b << 16;
    q[1] = (l > 0xFFFF ? 0xFFFF : l) | ((r->late - p[0]) & 255) << 16 | ((r->refill - p[1]) & 255) << 24;
    q[6] = ((r->misses - p[2]) & 0xFFFF) | (r->miss_ms - p[3]) << 16;
    p[0] = r->late; p[1] = r->refill; p[2] = r->misses; p[3] = r->miss_ms;
}
// Play mode, once per GBA frame: buttons, exit combo, save, speed limit.
static void play_frame(run_t *r, u32 frame)
{
    gba_t *g = r->g;
    u32 held = keysHeld();
    if (gba_key_script) held = script_keys(frame);
    u16 k = (u16)(~held & 0x3FF);                       // DS and GBA: same bit layout, active low
    if (k != g->keys) { g->keys = k; g->epoch++; }
    const u32 quit = KEY_L | KEY_R | KEY_START | KEY_SELECT;
    if ((held & quit) == quit) {
        r->user_stop = true;
        g->stop = STOP_FRAMES;
        snprintf(g->stop_text, sizeof(g->stop_text), "exit (L+R+START+SELECT)");
    }
    // Save: write when the game has not touched the chip for 60 frames.
    if (g->save_dirty) { g->save_dirty = 0; r->save_quiet = 1; }
    else if (r->save_quiet && ++r->save_quiet > r->save_wait) save_flush(r);
    // Frame lock to the DS screen (59.83 Hz, GBA 59.73 Hz: audio rate control
    // absorbs the 0.17 %). Early: sleep until the next VBlank (CPU halted,
    // other threads run). Late (a VBlank already passed): no wait, and no
    // catch-up burst afterwards.
    (void)frame;
    // T134: frames without the wait only for VBlanks the game missed (and the first fill of the sound buffer). Without this
    // limit a game with a silent or unused channel A never filled the buffer and ran too fast (Lego Island 2: 79 fps).
    if (gba_rom_parts) pf_busy(r);                      // T271
    u32 missed = gbav_vblanks - r->last_vbl;
    if (missed) {
        r->late++;
        // T199: this frame itself uses one of the VBlanks; only the others were missed. Before, each frame that crossed a VBlank gave a
        // free frame: with a stopped sound channel the game ran at up to 97 fps (Sword of Mana, owner's log 2026-12-24).
        r->refill_ok = r->refill_ok + missed - 1 > 20 ? 20 : r->refill_ok + missed - 1;
    } else if (r->refill_ok && gbaa_wants_more()) {
        r->refill_ok--;
        r->refill++;                                    // early, sound buffer low: catch up (no wait)
    } else {
        r->waits++;
    __asm__ volatile(".pushsection .text.on_frame_body,1,\"ax\",%progbits\n .space 324\n .popsection");   // (keeps its size)
        if (r->rom_bytes) rom_ahead(r, r->rom_bytes);   // T151
        if (gba_pre) pre_idle(r, frame);                // T176
        // T195: a VBlank between the test and the start of the wait was lost: the wait went on to the next one, a whole frame
        // (DSi log: waits that start at line 191). With interrupts off for the test; cothread_yield_irq turns them on when it waits.
        while (gbav_vblanks == r->last_vbl) {
            REG_IME = 0;
            if (gbav_vblanks == r->last_vbl) cothread_yield_irq(IRQ_VBLANK);
            REG_IME = 1;
        }
    }
    r->last_vbl = gbav_vblanks;
}

static void on_trace(void *ctx, int kind, u32 a, u32 b, u32 c)
{
    run_t *r = ctx;
    u32 f = r->g->frames;
    if (f >= gba_tr_lo && f <= gba_tr_hi)
        TRAPLOG("TRC", "f=%lu k=%d a=%08lx b=%lu c=%lu", (unsigned long)f, kind, (unsigned long)a, (unsigned long)b, (unsigned long)c);
}

u32 gba_romslots;                 // ROMSLOTS n (DEV) / SLOTS n (release, v148p): ROM cache limited to n pages (0 = all)
u32 gba_heap_info[12];                  // ewram, vram, arena, cache, slots, heap end, ring, psg, run stack, slot table, DTCM room, stack path (0 DTCM+aux, 1 all aux, 2 all DTCM)
u32 gba_heapoff[3];                     // v148l: arena, block table, ROM cache: offset in a 4 KB page (autorun HEAPOFF a,t,c)
static u8 *cache_raw;

// The rare part of a frame (every 60th): the slowest window, the wait loops
extern void gba_spin_again(gba_t *g) __attribute__((long_call));
// T369: the picture with the DISPCNT of its last visible line. A write in line 159 shows on no line (Mother 3: the layer of the letter goes off there
// in each picture); the log is in the order of the lines, so only its end is read. The register has its real value again after the call.
// T371: bitmap modes 4 and 5 with a band of lines from the other page (DISPCNT bit 4 changes and comes back, or it is set back in each VBlank). T388: the copy
// for the DS (stage_bitmap_hw) takes the rows of the band from the other page. One change to a new page that
// stays is a page flip without VBlank wait: the whole new page is shown, as before. dc: DISPCNT of the last visible line.
static u8 pg_last __attribute__((section(".twl.bss"))), pg_band __attribute__((section(".twl.bss")));
// T389: rows of the picture that is on the screen now, saved when the game leaves their page (it may draw into it at once). Valid for one picture.
u8 gba_pg_buf[320 * 128] __attribute__((section(".twl.bss"), aligned(32))); u32 gba_pg_sv[5] __attribute__((section(".twl.bss"))), gba_pg_dv[5] __attribute__((section(".twl.bss"))), gba_pg_stat[2] __attribute__((section(".twl.bss")));   // stat: pictures with saved rows, with a band without them
static u32 pg_fr __attribute__((section(".twl.bss"))); static u8 pg_done __attribute__((section(".twl.bss")));
static inline __attribute__((always_inline)) s32 pg_row(gba_t *g, s32 y)
{
    s32 pd = (s16)IO16(g, 0x26), ry = (s32)(*(const u32 *)(const void *)&g->io[0x2C] << 4) >> 4;
    return (ry + pd * y) >> 8;
}
__attribute__((noinline, long_call, used, section(".twlz.text"), target("thumb"), optimize("Os"))) void gba_pg_write(gba_t *g, u32 off, u16 v)      // from io_write16: a write below 0x58
{
    extern void io_write16_ctl(gba_t *g, u32 off, u16 v) __attribute__((long_call));
    u32 old = IO16(g, 0), m = old & 7;
    if (!(off & 0x3FE) && ((old ^ v) & 0x10) && m - 4 < 2 && g->vcount < 160) {
        u32 l = g->vcount + (g->line_cycle >> 9 ? 1 : 0), w = m == 4 ? 240 : 320, h = m == 4 ? 160 : 128;       // the first line of the new page, as io_write16_ctl (T374)
        if (pg_fr != g->frames + 1) { pg_fr = g->frames + 1; pg_done = 0; memset(gba_pg_sv, 0, sizeof gba_pg_sv); memset(gba_pg_dv, 0, sizeof gba_pg_dv); }
        extern u8 *gbav_pg_hidden(void) __attribute__((long_call)); extern u32 gbav_bm_mosaic(gba_t *g) __attribute__((long_call)); u8 *hd = m == 4 && !gbav_bm_mosaic(g) ? gbav_pg_hidden() : NULL;      // T390
        for (u32 y = pg_done; y < l; y++) {
            u32 r = (u32)pg_row(g, (s32)y);
            if (r >= h || ((gba_pg_sv[r >> 5] | gba_pg_dv[r >> 5]) >> (r & 31) & 1)) continue;
            (hd ? gba_pg_dv : gba_pg_sv)[r >> 5] |= 1u << (r & 31);
            memcpy(hd ? hd + r * 256 : gba_pg_buf + r * w, g->vram + (old & 0x10 ? 0xA000 : 0) + r * w, w);
        }
        if (l > pg_done) pg_done = (u8)l;
    }
    io_write16_ctl(g, off, v);
}
__attribute__((noinline, long_call, used, section(".twlz.text"), target("thumb"), optimize("Os"))) void gba_pg_patch(u32 *miss, u32 a)              // rs_patch, but not for a store to DISPCNT in modes 4 and 5
{
    extern void rs_patch(u32 *miss, u32 a) __attribute__((long_call));
    if ((a == 0x04000000 || a == (u32)(uintptr_t)&IO16(&gba_core, 0)) && (IO16(&gba_core, 0) & 7) - 4u < 2) return;
    rs_patch(miss, a);
}
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static bool page_band(gba_t *g, u16 dc)
{
    extern u32 gbav_pgrows[5];                                // T388: rows that come from the other page
    extern u32 *gba_lnlog, gba_lnlog_n, gba_lnlog_max; extern u16 gba_lnsnap[];
    static u32 ln[5] __attribute__((section(".twl.bss")));
    u32 m = dc & 7, h = m == 4 ? 160 : 128;
    bool sv = pg_fr == g->frames && pg_done && (m == 4 || m == 5); u32 any_sv = 0;
    for (u32 i = 0; i < 5; i++) { gbav_pgrows[i] = 0; if (!sv) gba_pg_sv[i] = gba_pg_dv[i] = 0; any_sv |= gba_pg_sv[i] | gba_pg_dv[i]; }
    pg_done = 0;
    {
        u32 n = gba_lnlog_n, c = gba_lnsnap[0], ch = 0, y = 0, any = 0, old = pg_last; const u32 *b = gba_lnlog;
        pg_last = (u8)(IO16(g, 0) >> 4 & 1);
        ln[0] = ln[1] = ln[2] = ln[3] = ln[4] = 0;
        if ((m != 4 && m != 5) || !b || n >= gba_lnlog_max) return false;
        for (u32 i = 0; i <= n; i++) {
            u32 e = i < n ? b[i] : 159u << 24, end = (e >> 24) + 1;    // a write in line y counts from line y + 1
            if (i < n && ((e >> 16) & 0xFF)) continue;
            if (end > 160) end = 160;
            for (; y < end; y++) if ((c ^ dc) & 0x10) { ln[y >> 5] |= 1u << (y & 31); any = 1; }
            if (i < n && y < 160) { if ((c ^ e) & 0x10) ch++; c = (u16)e; }
        }
        if (any_sv) gba_pg_stat[0]++; else if (any) gba_pg_stat[1]++;
        if (!any_sv && (!any || (ch == 1 && old == (gba_lnsnap[0] >> 4 & 1)))) return false;
    }
    for (u32 y = 0; y < 160; y++) if (ln[y >> 5] >> (y & 31) & 1) {
        s32 r = pg_row(g, (s32)y);
        if (r < 0 || r >= (s32)h) continue;
        gbav_pgrows[r >> 5] |= 1u << (r & 31);
    }
    return true;
}
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static void present_vis(gba_t *g)
{
    extern u32 *gba_lnlog, gba_lnlog_n, gba_lnlog_max; extern u16 gba_lnsnap[];
    if (gba_lnlog && gba_lnlog_n && gba_lnlog[0] >> 24 == 255) {          // T374: written at the start of line 0: start values of the picture
        u32 k = 0, m = gba_lnlog_n;
        for (; k < m && gba_lnlog[k] >> 24 == 255; k++) gba_lnsnap[gba_lnlog[k] >> 17 & 0x7F] = (u16)gba_lnlog[k];
        memmove(gba_lnlog, gba_lnlog + k, (m - k) * 4); gba_lnlog_n = m - k;
    }
    u32 n = gba_lnlog_n; u16 now = IO16(g, 0); const u32 *b = gba_lnlog, *e = b + n;
    if (b && n && n < gba_lnlog_max) {
        bool hit = false;
        while (e != b && (e[-1] >> 24) >= 159) if (!((*--e >> 16) & 0xFF)) hit = true;
        if (hit) {
            u16 v = gba_lnsnap[0];
            while (e != b) if (!((*--e >> 16) & 0xFF)) { v = (u16)*e; break; }
            IO16(g, 0) = v;
        }
    }
    u16 dc = IO16(g, 0);
    IO16(g, 0) = now; bool band = page_band(g, dc); IO16(g, 0) = dc;
    if (band || pg_band) { g->vram_dirty[0] = g->vram_dirty[1] = ~0u; g->vram_dirty[2] |= 0xFFFF; }   // the page is copied with the band, and once more after the last one
    pg_band = band;
    { extern void gba_mw_fold(gba_t *g) __attribute__((long_call)); gba_mw_fold(g); }     // T378
    gbav_present(g);
    IO16(g, 0) = now;
}
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static u32 frame60(run_t *r, u32 frame)
{
    u32 ms = tm_ms() - r->t0;
    if (frame >= r->f0 + 120 && ms > r->win_ms) {
        u32 w = 600000u / (ms - r->win_ms);
        if (!r->min_x10 || w < r->min_x10) r->min_x10 = w;
    }
    r->win_ms = ms;
    gba_spin_again(r->g);
    return ms;
}

static void on_frame_body(void *ctx, u32 frame);
static void on_frame_aux(void *a) { cb_args_t *c = a; on_frame_body(c->ctx, c->arg); }
GBA_NWS(on_frame) static void on_frame(void *ctx, u32 frame)
{
    if (aux_top && !on_aux) {
        cb_args_t ca = { ctx, frame, NULL };
        on_aux = true;
        call_on_stack(&ca, on_frame_aux, aux_top);
        on_aux = false;
        return;
    }
    on_frame_body(ctx, frame);
}

// MEASURE n: the fps of the result count from frame n (translator warm).
GBA_COLD static void measure_restart(run_t *r)
{
    r->t0 = tm_ms();
    r->f0 = r->g->frames;
    r->win_ms = 0;
    r->min_x10 = 0;
#ifdef ODSI_DEV
    { extern void jita_rates(void *fp, int reset); jita_rates(NULL, 1); }   // DEV: dispatcher counters from here
#endif
}

static void on_frame_body(void *ctx, u32 frame)
{
    run_t *r = ctx;
    gba_t *g = r->g;
    u8 ph_in = g->phase;
    g->phase = GBA_PH_FRAME;
    crash_main_beat++;
    if (IO16(g, 0) & 0x80)
        r->forced_blank_frames++;
    if (frame % 600 == 0) { extern void jita_smc_sweep(gba_t *g); jita_smc_sweep(g); }   // XL_SMC_FRAMES (xlate.c)
#ifdef ODSI_DEV
    if (gba_crash_at && frame == gba_crash_at) crash_test_arm9(1);   // DEV CRASHAT: the crash handler inside a GBA run
#endif
    u32 t_cb = tm_ms();
    {                                                   // picture: DS 2D engine (gba_video.c)
        u32 t_r = tm_ms();
        present_vis(g);                                 // T369
        r->render_ms += tm_ms() - t_r;
    }
    gbaa_frame();
#ifdef ODSI_DEV
    if (gba_shot_frames) {                              // SHOTS: ",600,1200,"
        char key[16];
        snprintf(key, sizeof(key), ",%lu,", (unsigned long)frame);
        if (strstr(gba_shot_frames, key)) {
            char path[64];
            snprintf(path, sizeof(path), ODSI_DIR "/shot_%05lu.bmp", (unsigned long)frame);
            bool gbav_shot_live(const char *path);
            bool ok = gbav_shot_live(path);             // per-line DMA on, staged frame shown
            TRAPLOG("GBA_SHOT", "frame=%lu path=%s ok=%d", (unsigned long)frame, path, ok);
        }
    }
#endif
#ifdef ODSI_DEV
    if (gba_iwdump && frame == gba_iwdump) {            // IWDUMP: IWRAM at this frame -> SD
        FILE *f = fopen(ODSI_DIR "/iwram.bin", "wb");
        if (f) { fwrite(g->iwram, 1, GBA_IWRAM_SIZE, f); fclose(f); }
    }
    if (gba_ewdump && frame == gba_ewdump) {            // EWDUMP: EWRAM at this frame -> SD
        FILE *f = fopen(ODSI_DIR "/ewram.bin", "wb");
        if (f) { fwrite(g->ewram, 1, GBA_EWRAM_SIZE, f); fclose(f); }
    }
#ifdef ODSI_IPROF
    if (frame == gba_iprof_hi && gba_iprof_lo) {
        extern u64 gba_iprof_cls[4];
        for (int k = 0; k < 3; k++) gba_iprof_res_cls[k] = (u32)gba_iprof_cls[k];   // batchpcs.txt (GBA_IPROF)
        TRAPLOG("IPROF_CLS", "after_break=%llu after_native=%llu other=%llu",
                (unsigned long long)gba_iprof_cls[0], (unsigned long long)gba_iprof_cls[1], (unsigned long long)gba_iprof_cls[2]);
        extern u32 gba_bus_cnt[2][16];
        for (int w = 0; w < 2; w++)
            TRAPLOG("IPROF_BUS", "%s r2=%lu r3=%lu r4=%lu r5=%lu r6=%lu r7=%lu r8=%lu r9=%lu re=%lu", w ? "write" : "read",
                    (unsigned long)gba_bus_cnt[w][2], (unsigned long)gba_bus_cnt[w][3], (unsigned long)gba_bus_cnt[w][4],
                    (unsigned long)gba_bus_cnt[w][5], (unsigned long)gba_bus_cnt[w][6], (unsigned long)gba_bus_cnt[w][7],
                    (unsigned long)gba_bus_cnt[w][8], (unsigned long)gba_bus_cnt[w][9], (unsigned long)gba_bus_cnt[w][14]);
    }
    if (frame == gba_iprof_lo) { extern u64 gba_iprof_cls[4]; extern u32 gba_bus_cnt[2][16]; memset(gba_iprof_cls, 0, sizeof(gba_iprof_cls)); memset(gba_bus_cnt, 0, sizeof(gba_bus_cnt)); }
    if (gba_iprof_lo) {                                 // IPROF lo hi: interpreted pcs in [lo, hi)
        if (frame == gba_iprof_lo && g->iprof) memset(g->iprof, 0, (0x20481 + 0x8000) * 4);
        if (frame == gba_iprof_hi && g->iprof) {
            for (int k = 0; k < 24; k++) {              // top 24 buckets
                u32 best = 0, bi = 0;
                for (u32 i = 0; i < 0x20481 + 0x8000; i++) if (g->iprof[i] > best) { best = g->iprof[i]; bi = i; }
                if (!best) break;
                u32 pcb = bi < 0x20000 ? 0x08000000 + (bi << 8) : bi < 0x20080 ? 0x03000000 + ((bi - 0x20000) << 8)
                        : bi < 0x20480 ? 0x02000000 + ((bi - 0x20080) << 8) : bi == 0x20480 ? 0
                        : gba_iprof_win + ((bi - 0x20481) << 1);
                TRAPLOG("IPROF", "pc=%08lx count=%lu", (unsigned long)pcb, (unsigned long)best);
                gba_iprof_res[k][0] = pcb; gba_iprof_res[k][1] = best; gba_iprof_res_n = k + 1;
                g->iprof[bi] = 0;
            }
            free(g->iprof); g->iprof = NULL;   // lo stays: the next batch ROM profiles too
        }
    }
#endif
    if (gba_mh_lo && frame >= gba_mh_lo && frame <= gba_mh_hi) {   // MEMHASH2: per frame, per region
        TRAPLOG("GBA_MH2", "frame=%lu r=%08lx c=%08lx ew=%08lx iw=%08lx io=%08lx pal=%08lx vr=%08lx oam=%08lx",
                (unsigned long)frame, (unsigned long)odsi_crc32(0, g->r, 60), (unsigned long)odsi_crc32(0, &g->cycles, 8),
                (unsigned long)odsi_crc32(0, g->ewram, GBA_EWRAM_SIZE), (unsigned long)odsi_crc32(0, g->iwram, GBA_IWRAM_SIZE),
                (unsigned long)odsi_crc32(0, g->io, sizeof(g->io)), (unsigned long)odsi_crc32(0, g->pal, sizeof(g->pal)),
                (unsigned long)odsi_crc32(0, g->vram, GBA_VRAM_SIZE), (unsigned long)odsi_crc32(0, g->oam, sizeof(g->oam)));
        TRAPLOG("GBA_MH2C", "frame=%lu cyc=%llu ins=%llu pend=%lu ipend=%lu pc=%08lx vc=%lu lc=%lu",
                (unsigned long)frame, (unsigned long long)g->cycles, (unsigned long long)g->instructions,
                (unsigned long)g->tick_pending, (unsigned long)g->ins_pending, (unsigned long)g->r[15], (unsigned long)g->vcount, (unsigned long)g->line_cycle);
    }
    if (gba_memhash && frame % 60 == 0) {               // MEMHASH: divergence search vs the Mac core
        u32 h = 0;
        h = odsi_crc32(h, g->r, 15 * 4);
        h = odsi_crc32(h, &g->cycles, sizeof(g->cycles));
        h = odsi_crc32(h, g->ewram, GBA_EWRAM_SIZE);
        h = odsi_crc32(h, g->iwram, GBA_IWRAM_SIZE);
        h = odsi_crc32(h, g->io, sizeof(g->io));
        h = odsi_crc32(h, g->pal, sizeof(g->pal));
        h = odsi_crc32(h, g->vram, GBA_VRAM_SIZE);
        h = odsi_crc32(h, g->oam, sizeof(g->oam));
        TRAPLOG("GBA_MH", "frame=%lu mh=%08lx", (unsigned long)frame, (unsigned long)h);
    }
#endif
#ifdef ODSI_DEV
    if (frame <= 16) {                                   // hang evidence: first frames of a run (flushed below)
        odsi_mbox_t *m = ODSI_MBOX;
        DC_InvalidateRange(m, 32);
        TRAPLOG("GBA_ALIVE", "frame=%lu ms=%lu arm7_beat=%lu page_misses=%lu", (unsigned long)frame,
                (unsigned long)(tm_ms() - r->t0), (unsigned long)m->arm7_heartbeat, (unsigned long)r->misses);
    }
#endif
    if (frame % 60 == 0) {
        if (__builtin_expect(frame == gba_measure_from, 0)) measure_restart(r);   // after the warm-up: time from here
        u32 ms = frame60(r, frame);                      // T353
        if (__builtin_expect(ms == 0xFFFFFFFFu, 0)) __asm__ volatile(".space 36");   // (keeps the size; zeros do nothing)
        if (frame <= 1800 || frame % 300 == 0)          // T190
        TRAPLOG("GBA_FRAME", "frame=%lu real_ms=%lu fps_x10=%lu dispcnt=%04x bldcnt=%04x bldy=%02x "
                "pc=%08lx instructions=%llu spin_skipped=%llu page_misses=%lu miss_ms=%lu "
                "render_ms=%lu poll_ms=%lu frame_cb_ms=%lu xl_blocks=%lu xl_ms=%lu",
                (unsigned long)frame, (unsigned long)ms,
                (unsigned long)(ms ? frame * 10000ull / ms : 0), IO16(g, 0), IO16(g, 0x50),
                IO16(g, 0x54) & 31, (unsigned long)g->r[15],
                (unsigned long long)g->instructions, (unsigned long long)g->spin_skipped,
                (unsigned long)r->misses, (unsigned long)r->miss_ms,
                (unsigned long)r->render_ms, (unsigned long)r->poll_ms, (unsigned long)r->frame_cb_ms,
                (unsigned long)XL_BLOCKS, (unsigned long)XL_MS);
    }
    scanKeys();
    if (r->play) play_frame(r, frame);
    else if (gba_key_script) {                          // benchmark: scripted buttons, no speed cap
        u16 k = (u16)(~script_keys(frame) & 0x3FF);
        if (k != g->keys) { g->keys = k; g->epoch++; }
    }
    else if (keysDown() & KEY_B) {
        r->user_stop = true;
        g->stop = STOP_FRAMES;
        snprintf(g->stop_text, sizeof(g->stop_text), "stopped by user (B)");
    }
    // Log lines (deferred: no SD writes from deep callbacks; DTCM stack overflow, 1r). T190: not after each frame with a line: that was
    // an open / append / close on the SD card at least once per second of play, 10-20 ms, and at times a stall of the card up to 600 ms
    // (2 % of all seconds, a third of the slow ones). Now each minute, or with 16 KB.
    static u32 log_fr;
    if (frame < log_fr) log_fr = 0;
    if (tm_pending() > 16384 || frame - log_fr >= 3600) { log_fr = frame; tm_flush(); }
    net_poll();
    cothread_yield();
    r->frame_cb_ms += tm_ms() - t_cb;
    g->phase = ph_in;
}

// Every 32 scanlines: let the Wi-Fi/IP threads run. Once per GBA frame is
// too rare at interpreter speed: the TCP link died (measured in melonDS).
static void on_poll(void *ctx)
{
    run_t *r = ctx;
    u32 t = tm_ms();
    { extern void gba_pw_poll(gba_t *g); gba_pw_poll(r->g); }   // T153
    cothread_yield();
    r->poll_ms += tm_ms() - t;
}

static const char *stop_name(stop_t s)
{
    switch (s) {
    case STOP_FRAMES: return "frame_limit";
    case STOP_UNDEFINED: return "undefined_instruction";
    case STOP_UNKNOWN_SWI: return "unknown_bios_call";
    case STOP_BAD_PC: return "bad_pc";
    case STOP_HALT_FOREVER: return "halt_forever";
    default: return "none";
    }
}

bool gba_cart_rtc;

// Cartridge clock in play mode: the DSi's clock (s since 2000-01-01).
static u64 clock_now(void *ctx)
{
    (void)ctx;
    time_t t = time(NULL);
    return t > 946684800 ? (u64)(t - 946684800) : 0;
}

GBA_COLD static u32 state_rd(void *ctx, void *dst, u32 n) { return (u32)fread(dst, 1, n, (FILE *)ctx); }
// Savestate before the run (BATCH1 lists): false = not loaded (run ends).
GBA_COLD static bool state_begin(run_t *r, gba_run_result_t *out)
{
    gba_t *g = r->g;
    FILE *sf = fopen(gba_state_file, "rb");
    u32 sn = 0;
    if (sf) { fseek(sf, 0, SEEK_END); sn = (u32)ftell(sf); fseek(sf, 0, SEEK_SET); }
    int rc = sf ? gba_state_load_fn(g, state_rd, sf) : -9;
    if (sf) fclose(sf);
    TRAPLOG("GBA_STATE_LOAD", "file=%s bytes=%lu result=%d frame=%lu", gba_state_file, (unsigned long)sn, rc,
            (unsigned long)g->frames);
    { extern void gba_ln_snap(gba_t *g); gba_ln_snap(g); }      // T211: a state inside the picture: the start values are those of now
    if (!rc) { r->f0 = g->frames; return true; }
    snprintf(out->reason, sizeof(out->reason), "state_load_%d", rc);
    gbav_stop();
    gbaa_end();
    gba_mem_free(g);
    free(r->slot_page);
    fclose(r->f);
    return false;
}

// HANG report (crash.c): the GBA state at the hang (cold; SD log only).
GBA_COLD static void gba_hang_state(void)
{
    gba_t *g = &gba_core;
    CRASHLOG("GBA_HANG", "frame=%lu pc=%08lx cpsr=%08lx sp=%08lx irqsp=%08lx halted=%d in_dma=%d cycles=%lu tick_pending=%lu next_event=%lu "
             "line_cycle=%lu vcount=%lu irq_lazy=%u ie=%04x if=%04x ime=%u dma=%04x,%04x,%04x,%04x dmacnt=%lu,%lu,%lu,%lu",
             (unsigned long)g->frames, (unsigned long)g->r[15], (unsigned long)g->cpsr, (unsigned long)g->r[13], (unsigned long)g->bank_r13[2],
             (int)g->halted, (int)g->in_dma, (unsigned long)(u32)g->cycles, (unsigned long)g->tick_pending, (unsigned long)g->next_event,
             (unsigned long)g->line_cycle, (unsigned long)g->vcount, (unsigned)g->irq_lazy,
             IO16(g, 0x200), IO16(g, 0x202), (unsigned)IO16(g, 0x208),
             IO16(g, 0xBA), IO16(g, 0xC6), IO16(g, 0xD2), IO16(g, 0xDE),
             (unsigned long)g->dma_cnt[0], (unsigned long)g->dma_cnt[1], (unsigned long)g->dma_cnt[2], (unsigned long)g->dma_cnt[3]);
    {   extern char __sbss_end[]; const u32 *gw = (const u32 *)(((uintptr_t)__sbss_end + 3) & ~3u);
        CRASHLOG("GBA_HANG_STACK", "guard=%s (BROKEN: the DTCM stack ran into gba_core, the values above are unreliable)", gw[0] == 0x57AC57ACu && gw[1] == 0x57AC57ACu && !crash_stack_bad ? "ok" : "BROKEN"); }
    if (R) CRASHLOG("GBA_HANG2", "dma_src0=%08lx dma_dst0=%08lx", (unsigned long)g->dma_src[0], (unsigned long)g->dma_dst[0]);
}

// Keep run_common in the named section used by the warm placement rule.
// GCC can otherwise split this function into run_common.part.0.
__attribute__((noipa))
static bool run_common(const char *path, u32 max_frames, int save_type, bool play, gba_run_result_t *out)
{
    crash_hang_extra = gba_hang_state;
    memset(out, 0, sizeof(*out));
    static run_t r;                     // static: 1 KB less on the DTCM stack under the run (T51: DKC2 used all 3,732 B)
    memset(&r, 0, sizeof(r));
    R = &r;
    crash_stage = "gba_run";
    {   // the hot GBA_NW code runs from NWRAM (nwcode.c): it must be there
        extern bool nwcode_ok;
        extern void nwcode_log(void);
        nwcode_log();
        if (!nwcode_ok) { snprintf(out->reason, sizeof(out->reason), "no_nwram_code"); return false; }
    }

    r.f = fopen(path, "rb");
    crash_main_beat++;                                  // T194
    if (!r.f) { snprintf(out->reason, sizeof(out->reason), "file_open_failed"); return false; }
    fseek(r.f, 0, SEEK_END);
    u32 size = (u32)ftell(r.f);

    memset(&gba_core, 0, sizeof(gba_core));
    // T97: a ROM of at most 8 MB is loaded complete, in one piece on a 4 MB boundary: translated code reads it
    // with one constant from the GBA address (xlate.c fm_begin: MPU windows). ~1.2 s for 8 MB; no SD stall in play.
    // Reserved before the other blocks (they go below it).
    static u8 *cache_pool;
    static int cache_slots, cache_kind = -1;
    int whole = gba_jita_on && !gba_romslots && isDSiMode() && size <= 8u << 20;
    { extern void gba_ps_reset(void) __attribute__((long_call)); gba_ps_reset(); }
    whole = rom_store(&cache_pool, &cache_raw, &cache_slots, &cache_kind, whole);          // T355
    if (gba_jita_on && isDSiMode()) { extern void jita_mem_early(void); jita_mem_early(); }   // T195
    r.g = gba_mem_alloc(&gba_core) ? &gba_core : NULL;
    // ROM cache: allocated first and once per session (no fragmentation).
    // DSi: as many 64 KB pages as fit (max 200 = 12.5 MB) with 1 MB of heap
    // left for the rest (FireRed 16 MB: 8 MB cache gave SD stalls in play).
#ifdef ODSI_IPROF
    if (gba_iprof_lo && r.g && !r.g->iprof) r.g->iprof = calloc(0x20481 + 0x8000, 4);   // before the ROM cache takes the heap
#endif
    if (gba_jita_on && !jita_alloc())                   // translator memory first (Lazarus: 3 MB arena
        TRAPLOG("GBA_JITA", "alloc_failed=1");          // failed after the cache: 16.8 instead of ~45 fps)
    gbaa_prealloc();                                    // v148t: audio + run stack before the ROM cache (never fail late)
    if (!run_stack) run_stack = aligned_alloc(8, RUN_STACK_BYTES);
    if (!cache_pool) {
        cache_slots = isDSiMode() ? 200 : 12;
        while (cache_slots >= 12) {
            u8 *cp = aligned_alloc(4096, (size_t)cache_slots * PAGE + 4096);   // v148l: fixed cache sets (HEAPOFF)
            cache_pool = cp ? cp + (gba_heapoff[2] & 0xFE0) : NULL;
            cache_raw = cp;
            // T187: volatile: the compiler took the malloc / free pair out, the cache got all of the heap, and the block list
            // (first start of a ROM over 8 MB after boot) and other late buffers had no room.
            void *volatile reserve = cache_pool ? malloc(512 * 1024) : NULL;   // heap for the rest of the run
            if (reserve) { free(reserve); break; }
            free(cache_raw);
            cache_pool = NULL;
            cache_slots -= 8;
        }
    }
    r.slots = cache_slots;
    if (gba_romslots >= 4 && gba_romslots < r.slots) r.slots = gba_romslots;   // ROMSLOTS / SLOTS n: test ROM page misses, slot count
    r.cache = cache_pool;
    {   extern char *fake_heap_end;
        void *probe = malloc(16);                       // heap end now: the free heap after the run's blocks
        gba_heap_info[0] = (u32)(uintptr_t)(r.g ? r.g->ewram : 0); gba_heap_info[1] = (u32)(uintptr_t)(r.g ? r.g->vram : 0);
        gba_heap_info[3] = (u32)(uintptr_t)cache_pool; gba_heap_info[4] = r.slots;
        gba_heap_info[5] = (u32)((uintptr_t)fake_heap_end - (uintptr_t)probe);
        free(probe); }
    {   extern u32 *jita_arena_lo;                      // v148l: heap placement in the log (cache sets differ per build)
        TRAPLOG("GBA_HEAP", "ewram=%08lx vram=%08lx arena=%08lx cache=%08lx off=%lx,%lx,%lx", (unsigned long)(uintptr_t)(r.g ? r.g->ewram : 0),
                (unsigned long)(uintptr_t)(r.g ? r.g->vram : 0), (unsigned long)(uintptr_t)jita_arena_lo, (unsigned long)(uintptr_t)cache_pool,
                (unsigned long)gba_heapoff[0], (unsigned long)gba_heapoff[1], (unsigned long)gba_heapoff[2]); }
    r.slot_page = malloc(sizeof(int) * r.slots);
    if (!r.g || !r.cache || !r.slot_page) {
        snprintf(out->reason, sizeof(out->reason), "out_of_memory");
        if (r.g)
            gba_mem_free(r.g);
        free(r.slot_page);
        fclose(r.f);
        return false;
    }
    pf_reset(&r, path);
    gba_t *g = r.g;
    g->rom = NULL;
    g->rom_size = size;
    g->rom_miss = page_miss;
    g->ctx = &r;
    g->on_io_write = on_io;
    g->on_swi = NULL;                                       // T306: an empty hook kept the short Div away (T211)
    g->on_frame = on_frame;
    g->on_poll = on_poll;
    g->prof_ticks = prof_ticks;
#ifdef ODSI_DEV
    if (gba_tr_hi) g->on_trace = on_trace;
#endif
    gba_rom_win = NULL;
    if (whole) {
        u32 t = tm_ms(), n = (size + PAGE - 1) / PAGE;
        tm_fs_busy = true;
        fseek(r.f, 0, SEEK_SET);
        size_t got = fread(r.cache, 1, size, r.f);
        tm_fs_busy = false;
        memset(r.cache + got, 0xFF, n * PAGE - got);
        for (u32 p = 0; p < n; p++) { g->rom_pages[p] = r.cache + p * PAGE; r.slot_page[p] = (int)p; }
        r.hand = (int)(n % (u32)r.slots);
        if (got == size) gba_rom_win = r.cache;
        TRAPLOG("GBA_ROMALL", "bytes=%lu got=%lu ms=%lu at=%08lx", (unsigned long)size, (unsigned long)got, (unsigned long)(tm_ms() - t), (unsigned long)(uintptr_t)r.cache);
    }
    r.pf_s = -1;
    if (!whole) { rom_preload(&r, size, play && !gba_xllist_off && gba_jita_on && isDSiMode() ? path : NULL); r.rom_bytes = size; }   // T151
    if (gba_jita_on && !jita_init(g))
        TRAPLOG("GBA_JITA", "init_failed=1");
#ifdef ODSI_DEV
    if (gba_xl_thr >= 1 && gba_xl_thr <= 13) g->xl_thr = (u8)gba_xl_thr;
#endif
    memset(g->sram, 0xFF, GBA_SRAM_SIZE);
    g->save_type = (u8)save_type;
    r.last_dispcnt = 0xFFFFFFFF;
    r.play = play;
    r.sav_fd = r.jnl_fd = -1;
    r.refill_ok = 12;                                   // the sound buffer's lead (gba_audio.c LAT: ~10 frames)
    gba_pre = NULL;
    if (play) {
        pre_open(&r, path, size);                       // T176
        r.save_bytes = save_size(save_type);
        if (gba_no_save) r.save_bytes = 0;              // tests: never touch the player's .sav
        const char *dot = strrchr(path, '.');
        int stem = dot ? (int)(dot - path) : (int)strlen(path);
        snprintf(r.save_path, sizeof(r.save_path), "%.*s.sav", stem, path);
        r.save_wait = 60;
        bool wp = crash_wd_pause;
        crash_wd_pause = true; crash_main_beat++;
        if (r.save_bytes) { save_journal_replay(g->sram); memset(g->sram, 0xFF, GBA_SRAM_SIZE); }
        size_t got = r.save_bytes ? save_first(&r) : 0;
        if (r.save_bytes) save_open(&r);
        crash_wd_pause = wp; crash_main_beat++;
        r.save_crc = odsi_crc32(0, g->sram, r.save_bytes);
        TRAPLOG("GBA_SAVE_LOAD", "path=%s bytes=%lu loaded=%lu", r.save_path,
                (unsigned long)r.save_bytes, (unsigned long)got);
    }

    // Top screen: the DS 2D engine shows the GBA picture. The console comes
    // back after the run (video_init).
    { extern void run_screen(void); run_screen(); }
    gbav_start(g);
    gbaa_begin(g);

    // Cartridge clock: test runs follow emulated time (same values as the Mac
    // reference), play uses the DSi clock.
    static gba_rtc_t rtc_state;
    rtc_state.lib = gba_cart_rtc;                       // T249: else at the first use of the port
    rtc_state.now = play ? clock_now : NULL;
    g->rtc = &rtc_state;
    gba_reset(g);
    if (gba_state_file[0] && !state_begin(&r, out)) return false;   // savestate (batch: measure a scene, not the boot)
    gba_long_beat = run_long_beat;      // long BIOS calls keep the watchdog quiet
    // DSi mode: ARM9 at 134 MHz for the run (restored after).
    bool old_clock = isDSiMode() ? setCpuClock(true) : false;
    { extern u32 gba_irq_count, gba_dbg_breaks; gba_irq_count = 0; gba_dbg_breaks = 0; }
    TRAPLOG("GBA_RUN_BEGIN", "path=%s size=%lu frames=%lu cache_slots=%d cache_kb=%d heap_top=%08lx "
            "arm9_mhz_before=%d arm9_mhz=%d core_bytes=%u core_at=%08lx",
            path, (unsigned long)size, (unsigned long)max_frames, r.slots, r.slots * 64,
            (unsigned long)(uintptr_t)sbrk(0), old_clock ? 134 : 67,
            (isDSiMode() && (REG_SCFG_CLK & SCFG_CLK_ARM9_TWL)) ? 134 : 67,
            (unsigned)sizeof(gba_t), (unsigned long)(uintptr_t)&gba_core);
#ifdef ODSI_DEV
    // Stack watermark: paint the run stack (allocated below on first use).
    static u8 *wm_stack;
    if (!wm_stack) wm_stack = NULL;
    u32 *paint_lo = NULL, *paint_hi = NULL;
#endif
    tm_defer(true);
    tm_fl_n = tm_fl_ms = tm_fl_max = 0;
    r.t0 = tm_ms();
    r.play_t0 = r.t0;
    r.last_vbl = gbav_vblanks;
    u32 stack_used = 0;
    {   void *gbaa_bufs(int i);
        gba_heap_info[6] = (u32)(uintptr_t)gbaa_bufs(0); gba_heap_info[7] = (u32)(uintptr_t)gbaa_bufs(1);
        gba_heap_info[8] = (u32)(uintptr_t)run_stack; gba_heap_info[9] = (u32)(uintptr_t)r.slot_page; }
    run_args_t ra = { g, max_frames, 0xFFFFFFFFFFFFull };
#ifdef ODSI_DEV
    if (run_stack) for (u32 *p = (u32 *)run_stack; p < (u32 *)(run_stack + RUN_STACK_BYTES); p++) *p = 0x57AC57ACu;
#endif
    // DTCM room below the current sp (core frames + IRQ nesting need < 3 KB,
    // measured: GBA_STACK dtcm_used). Too little room: whole run on the aux stack.
    extern char __sbss_end[];
    u32 sp_now; asm volatile("mov %0, sp" : "=r"(sp_now));
    u32 dtcm_room = sp_now - (u32)(uintptr_t)__sbss_end;
    u32 *dlo = (u32 *)(((uintptr_t)__sbss_end + 3) & ~3u), *dhi = (u32 *)((sp_now - 256) & ~3u);
    for (u32 *p = dlo; p < dhi; p++) *p = 0x57AC57ACu;  // stack watermark + guard (crash.c watchdog tick), release too
    crash_stack_bad = false;
    crash_stack_guard = dlo;
#ifdef ODSI_DEV
    if (gba_main_stack) dtcm_room = 0;                   // A/B: whole run on main RAM
#endif
    u32 need = gba_stackmode == 1 ? 4096 : DTCM_MIN_ROOM;
    gba_heap_info[10] = dtcm_room;
    gba_heap_info[11] = !run_stack || gba_stackmode == 2 ? 2 : dtcm_room >= need ? 0 : 1;
    if (gba_jita_on) { jita_mirror(true); fm_begin(g); }
    if (gba_heap_info[11] == 2) gba_run(g, max_frames, 0xFFFFFFFFFFFFull);
    else if (dtcm_room >= need) {
        aux_top = run_stack + RUN_STACK_BYTES;
        run_entry(&ra);
        aux_top = NULL;
    } else call_on_stack(&ra, run_entry, run_stack + RUN_STACK_BYTES);
    if (gba_jita_on) { fm_end(); jita_mirror(false); }
    TRAPLOG("GBA_LOGIO", "writes=%lu ms=%lu max_ms=%lu", (unsigned long)tm_fl_n, (unsigned long)tm_fl_ms, (unsigned long)tm_fl_max);
    tm_defer(false);
    {   // DTCM stack use of the run (release too: batch column)
        u32 *d = dlo;
        while (d < dhi && *d == 0x57AC57ACu) d++;
        stack_used = sp_now - (u32)(uintptr_t)d;
        crash_stack_guard = NULL;
    }
#ifdef ODSI_DEV
    {
        (void)paint_lo; (void)paint_hi; (void)wm_stack;
        u32 *lo = (u32 *)run_stack, *p = lo;
        while (p && p < lo + RUN_STACK_BYTES / 4 && *p == 0x57AC57ACu) p++;
        u32 *d = dlo;
        while (d < dhi && *d == 0x57AC57ACu) d++;
        TRAPLOG("GBA_STACK", "run_stack_used_bytes=%lu of %u dtcm_room=%lu dtcm_used=%lu",
                (unsigned long)(RUN_STACK_BYTES - ((uintptr_t)p - (uintptr_t)lo)), RUN_STACK_BYTES,
                (unsigned long)dtcm_room, (unsigned long)(sp_now - (u32)(uintptr_t)d));
    }
#endif
    if (gba_endshot) {                                  // SHOTS AUTO: the last frame with per-line DMA still on
        int gbav_shot_grab(void);
        int rc = gbav_shot_grab();                      // 1 ok, -1 staged frame not shown, -2 no buffer
        TRAPLOG("GBA_SHOT_GRAB", "frame=%lu rc=%d", (unsigned long)g->frames, rc);
    }
    gbav_stop();
    gbaa_end();
    bool saved = true;
    if (play) {
        saved = save_flush(&r);
        save_close(&r);
        pre_close();                                    // T176
        if (r.rom_bytes) TRAPLOG("GBA_ROMPF", "read=%lu mapped=%lu ahead_pages=%lu ahead_chunks=%lu miss_ms=%lu", (unsigned long)r.misses, (unsigned long)r.pf_hits,
                                 (unsigned long)r.pf_pages, (unsigned long)r.pf_chunks, (unsigned long)r.miss_ms);
        TRAPLOG("GBA_PACING", "frames_waited=%lu frames_late=%lu frames_refill=%lu",
                (unsigned long)r.waits, (unsigned long)r.late, (unsigned long)r.refill);
    }
    u32 ms = tm_ms() - r.t0;
    if (isDSiMode())
        setCpuClock(old_clock);

#ifdef ODSI_DEV
    if (gba_jita_on)
        TRAPLOG("GBA_JITA", "blocks=%lu runs=%lu insns=%llu declined=%lu retrans=%lu flushes=%lu words=%lu xl_ms=%lu checks=%lu",
                (unsigned long)jita_stats.blocks, (unsigned long)jita_stats.runs,
                (unsigned long long)jita_stats.insns, (unsigned long)jita_stats.declined,
                (unsigned long)jita_stats.retrans, (unsigned long)jita_stats.flushes,
                (unsigned long)jita_stats.words, (unsigned long)(jita_stats.xl_us / 1000),
                (unsigned long)jita_stats.checks);
    { extern void jita_why_log(void); if (gba_jita_on) jita_why_log(); }
    if (gba_jita_on)
        TRAPLOG("GBA_JITA_LOSS", "collisions=%lu evicted=%lu decl_first=%lu decl_mcyc=%lu", (unsigned long)jita_stats.coll, (unsigned long)jita_stats.evicted, (unsigned long)jita_stats.decl0, (unsigned long)(jita_stats.decl_cyc / 1000000));
    if (gba_jita_on)
        TRAPLOG("GBA_JITA_TIME", "native_ms=%lu enter_ms=%lu thumb_insns=%llu native_cyc_per_insn_x10=%lu itcm_blocks=%lu itcm_free=%lu",
                (unsigned long)(jita_stats.nat_t / (BUS_CLOCK / 1000)), (unsigned long)(jita_stats.all_t / (BUS_CLOCK / 1000)),
                (unsigned long long)jita_stats.tinsns,
                (unsigned long)(jita_stats.insns ? jita_stats.nat_t * 4 * 10 / jita_stats.insns : 0),
                (unsigned long)jita_stats.itcm, (unsigned long)jita_stats.itcm_free);
    if (gba_jita_on)
        TRAPLOG("GBA_XL_PHASES", "blocks=%lu recs=%lu scan_ms=%lu emit_ms=%lu cache_ms=%lu",
                (unsigned long)jita_stats.blocks, (unsigned long)jita_stats.recs,
                (unsigned long)(jita_stats.t_scan / (BUS_CLOCK / 1000)), (unsigned long)(jita_stats.t_emit / (BUS_CLOCK / 1000)),
                (unsigned long)(jita_stats.t_cache / (BUS_CLOCK / 1000)));
#endif
    // Phase and PC samples (3 per DS frame, gba_video.c): release builds too
    // (the DSi profile of the real code layout; pcmap.py).
    {
        extern u32 gbav_phase_hist[16];
        u32 *h = gbav_phase_hist, tot = 0;
        for (int i = 0; i < 9; i++) tot += h[i];
        if (tot)
            TRAPLOG("GBA_PHASES", "samples=%lu interp=%lu native=%lu xl=%lu transl=%lu halt=%lu sync=%lu frame=%lu sd=%lu other=%lu",
                    (unsigned long)tot, (unsigned long)(h[1] * 1000 / tot), (unsigned long)(h[2] * 1000 / tot),
                    (unsigned long)(h[3] * 1000 / tot), (unsigned long)(h[4] * 1000 / tot), (unsigned long)(h[5] * 1000 / tot),
                    (unsigned long)(h[6] * 1000 / tot), (unsigned long)(h[7] * 1000 / tot), (unsigned long)(h[8] * 1000 / tot),
                    (unsigned long)(h[0] * 1000 / tot));
    }
    {
        extern u32 gbav_pc_itcm[64], gbav_pc_arena, gbav_pc_main, gbav_pc_other;
        u32 it = 0;
        for (int i = 0; i < 64; i++) it += gbav_pc_itcm[i];
        extern u32 jita_stub_lo, jita_stub_hi;
        if (jita_stub_lo) TRAPLOG("GBA_STUBS", "itcm_stubs=%08lx-%08lx", (unsigned long)jita_stub_lo, (unsigned long)jita_stub_hi);
        else TRAPLOG("GBA_STUBS", "itcm_stubs=none STUBS_IN_MAIN_RAM (ITCM full: slow)");
        TRAPLOG("GBA_PCS", "itcm=%lu arena=%lu mainram=%lu other=%lu", (unsigned long)it, (unsigned long)gbav_pc_arena,
                (unsigned long)gbav_pc_main, (unsigned long)gbav_pc_other);
        char line[400]; int o = 0;
        line[0] = 0;
        for (int i = 0; i < 64; i++)
            if (gbav_pc_itcm[i] * 200 > it && o < (int)sizeof(line) - 24)
                o += snprintf(line + o, sizeof(line) - o, "%03x:%lu ", i << 9, (unsigned long)gbav_pc_itcm[i]);
        TRAPLOG("GBA_PCS_ITCM", "%s", line);
        extern u32 gbav_pc_mr[1536];        // GBAV_MR_N (gba_video.c)
        o = 0; line[0] = 0;
        for (int i = 0; i < 1536; i++) {                 // 256-byte buckets >= 0.1 % (several lines; pcmap.py)
            if (gbav_pc_mr[i] * 1000 > gbav_pc_main)
                o += snprintf(line + o, sizeof(line) - o, "%05x:%lu ", i << 8, (unsigned long)gbav_pc_mr[i]);
            if (o > (int)sizeof(line) - 24 || (i == 1535 && o)) { TRAPLOG("GBA_PCS_MR256", "%s", line); o = 0; line[0] = 0; }
        }
        extern u32 gbav_pc_nw[256];
        o = 0; line[0] = 0;
        for (int i = 0; i < 256; i++) {                  // NWRAM code (other=): 256-byte buckets (pcmap.py)
            if (gbav_pc_nw[i] * 1000 > gbav_pc_other && gbav_pc_nw[i])
                o += snprintf(line + o, sizeof(line) - o, "%04x:%lu ", i << 8, (unsigned long)gbav_pc_nw[i]);
            if (o > (int)sizeof(line) - 24 || (i == 255 && o)) { TRAPLOG("GBA_PCS_NW256", "%s", line); o = 0; line[0] = 0; }
        }
        extern u32 gbav_pc_fine[512];
        o = 0; line[0] = 0;
        for (int i = 0; i < 512; i++) {
            if (gbav_pc_fine[i] * 4000 > it) o += snprintf(line + o, sizeof(line) - o, "%04x:%lu ", i << 6, (unsigned long)gbav_pc_fine[i]);
            if (o > (int)sizeof(line) - 24 || (i == 511 && o)) { TRAPLOG("GBA_PCS_FINE", "%s", line); o = 0; line[0] = 0; }
        }
    }
    {   // hottest translated code: arena / tier buckets -> the GBA block there at the end of the run
        extern u32 gbav_pc_tier, gbav_pc_arena;
        TRAPLOG("GBA_PCS_NATIVE", "arena=%lu tier=%lu", (unsigned long)gbav_pc_arena, (unsigned long)gbav_pc_tier);
#ifdef ODSI_DEV
        extern u32 gbav_pc_ar[8192 + 2560];
        extern u32 jita_tier_lo;
        extern u32 jita_block_at(u32 host, u32 *start);
        extern u32 *jita_arena_lo;
        for (int k = 0; k < 24; k++) {
            u32 best = 0, bi = 0;
            for (u32 i = 0; i < 8192 + 2560; i++) if (gbav_pc_ar[i] > best) { best = gbav_pc_ar[i]; bi = i; }
            if (!best) break;
            u32 host = bi < 8192 ? (u32)(uintptr_t)jita_arena_lo + (bi << 8) : jita_tier_lo + ((bi - 8192) << 8), st = 0;
            u32 key = jita_block_at(host + 128, &st);
            TRAPLOG("GBA_PCS_HOT", "host=%08lx n=%lu key=%08lx block_host=%08lx", (unsigned long)host, (unsigned long)best,
                    (unsigned long)key, (unsigned long)st);
            gbav_pc_ar[bi] = 0;
        }
#endif
    }
#ifdef ODSI_DEV
    if (gba_jita_on) jita_log();
#endif
    out->frames = g->frames;
    out->instructions = g->instructions;
    out->real_ms = ms;
    out->fps_x10 = ms ? (u32)((g->frames - r.f0) * 10000ull / ms) : 0;   // frames run here (not those of a savestate)
    out->stop = g->stop;
    out->stop_pc = g->stop_pc;
    out->page_misses = r.misses;
    out->state_crc = (u32)state_crc(g);
    out->min_fps_x10 = r.min_x10;
    out->fast = 0;                                      // fast mode removed (2026-12-13): exact only; columns kept
    out->cpu_x10 = 1000;
    out->want_x10 = 1000;
    snprintf(out->reason, sizeof(out->reason), "%s", crash_stack_bad ? "stack_overflow" : r.user_stop ? "user_stop" : stop_name(g->stop));
    { extern void rep_gba(const u32 *r, u32 pc, u32 frames); rep_gba(g->r, g->stop_pc, g->frames); }      // T253: for the error screen
    if (!saved) snprintf(out->reason, sizeof(out->reason), "save_write_failed");   // v152c (review R1)
    out->stack_used = stack_used;
    extern u32 jita_stub_hi;
    { extern void jita_tier_log(void); if (gba_jita_on) jita_tier_log(); }   // NWRAM tier use (release too)
#ifdef ODSI_DEV
    if (g->stop != STOP_FRAMES) { extern void jita_ring_dump(void); if (gba_jita_on) jita_ring_dump(); }
#endif
#ifdef ODSI_DEV
    { extern u32 gba_irq_count;
    TRAPLOG("GBA_IRQST", "ie=%04x if=%04x ime=%u stat=%04x tmctl=%04x,%04x,%04x,%04x dmactl=%04x,%04x,%04x,%04x irqs=%lu",
            IO16(g, 0x200), IO16(g, 0x202), (unsigned)IO16(g, 0x208), IO16(g, 0x004), IO16(g, 0x102), IO16(g, 0x106),
            IO16(g, 0x10A), IO16(g, 0x10E), IO16(g, 0xBA), IO16(g, 0xC6), IO16(g, 0xD2), IO16(g, 0xDE), (unsigned long)gba_irq_count); }
#endif
    TRAPLOG("GBA_RUN_END", "stop=%s pc=%08lx opcode=%08lx thumb=%lu text=\"%s\" frames=%lu "
            "instructions=%llu spin_skipped=%llu real_ms=%lu fps_x10=%lu mips_x10=%lu page_misses=%lu "
            "miss_ms=%lu render_ms=%lu poll_ms=%lu frame_cb_ms=%lu forced_blank_frames=%lu "
            "halt_ms=%lu halts=%lu sync_ms=%lu events=%lu state_crc=%08lx cycles=%llu "
            "xl=%d itcm_stubs_end=%08lx fast=%lu cpu_x10=%lu over=%lu",
            out->reason, (unsigned long)g->stop_pc, (unsigned long)g->stop_opcode,
            (unsigned long)((g->cpsr >> 5) & 1), g->stop_text, (unsigned long)g->frames,
            (unsigned long long)g->instructions, (unsigned long long)g->spin_skipped,
            (unsigned long)ms, (unsigned long)out->fps_x10,
            (unsigned long)(ms ? g->instructions / 100 / ms : 0),
            (unsigned long)r.misses, (unsigned long)r.miss_ms,
            (unsigned long)r.render_ms, (unsigned long)r.poll_ms, (unsigned long)r.frame_cb_ms,
            (unsigned long)r.forced_blank_frames,
            (unsigned long)(g->prof_halt / (BUS_CLOCK / 1000)), (unsigned long)g->prof_halts,
            (unsigned long)(g->prof_sync / (BUS_CLOCK / 1000)), (unsigned long)g->prof_events,
            (unsigned long)state_crc(g), (unsigned long long)g->cycles,
            gba_jita_on, (unsigned long)jita_stub_hi,   // 0: stubs in main RAM (slow)
            (unsigned long)out->fast, (unsigned long)out->cpu_x10, (unsigned long)out->over);

    fclose(r.f);
    if (r.g)
        gba_mem_free(r.g);
    free(r.slot_page);
    return g->stop == STOP_FRAMES && !r.user_stop;
}

#ifdef ODSI_DEV
// ---- CORE_BENCH: the core alone on a synthetic program in IWRAM ----
// Thumb loop (registers change each pass: no spin skip):
//   loop: adds r0,#1 ; adds r1,r1,r0 ; lsls r2,r1,#3 ; eors r3,r2 ;
//         ldr r4,[r5,#0] ; str r3,[r5,#4] ; b loop
static const u16 bench_thumb[] = { 0x3001, 0x1809, 0x00CA, 0x4053, 0x682C, 0x606B, 0xE7F8 };
// ARM loop like a sound mixer step:
//   loop: ldrsb r6,[r5,#1] ; mla r1,r6,r2,r1 ; add r0,r0,r1,lsr #8 ; bic r3,r0,#0xFF000000 ;
//         ldrh r4,[r5,#2] ; strh r3,[r5,#4] ; subs r7,r7,#1 ; b loop
static const u32 bench_arm[] = { 0xE1D560D1, 0xE0211296, 0xE0800421, 0xE3C034FF,
                                 0xE1D540B2, 0xE1C530B4, 0xE2577001, 0xEAFFFFF7 };

static void core_bench_one(const char *name, u32 n, bool profile, bool irq_off, bool arm)
{
    gba_t *g = &gba_core;
    memset(g, 0, sizeof(*g));
    if (!gba_mem_alloc(g)) { TRAPLOG("CORE_BENCH", "alloc_failed=1"); return; }
    gba_reset(g);
    if (arm) memcpy(g->iwram, bench_arm, sizeof(bench_arm));
    else memcpy(g->iwram, bench_thumb, sizeof(bench_thumb));
    g->r[5] = 0x03001000;
    g->r[2] = 3;
    g->r[15] = 0x03000000;
    if (!arm) g->cpsr |= F_T;
    if (profile) g->prof_ticks = prof_ticks;
    u32 ime = REG_IME;
    if (irq_off) REG_IME = 0;
    u32 t0 = cpuGetTiming();
    gba_run(g, 0xFFFFFFFF, n);
    u32 dt = cpuGetTiming() - t0;
    REG_IME = ime;
    crash_main_beat++;
    u32 us = (u32)((u64)dt * 1000000ull / BUS_CLOCK);
    TRAPLOG("CORE_BENCH", "test=%s instructions=%llu us=%lu ns_per_insn=%lu arm9_cycles_per_insn=%lu "
            "events=%lu sync_us=%lu frames=%lu",
            name, (unsigned long long)g->instructions, (unsigned long)us,
            (unsigned long)((u64)us * 1000 / (g->instructions ? g->instructions : 1)),
            (unsigned long)((u64)us * 134 / (g->instructions ? g->instructions : 1)),
            (unsigned long)g->prof_events,
            (unsigned long)(g->prof_sync * 1000000ull / BUS_CLOCK), (unsigned long)g->frames);
    gba_mem_free(g);
}

// Calibration: 4 ALU ops + loop = 6 instructions, about 8 cycles per pass
// on ARM946E-S (taken branch 3 cycles).
__attribute__((section(".itcm.text.cal"), target("arm"), noinline))
static u32 cal_loop(u32 n)
{
    u32 a = 1, b = 2;
    for (u32 i = 0; i < n; i++) {
        a += b; b ^= a; a = a << 1 | a >> 31;
        asm volatile("" : "+r"(a), "+r"(b));
    }
    return a ^ b;
}

void gba_core_bench(void)
{
#ifdef ODSI_EDGE_TESTS
    // Synthetic GBA code. Compare the hot loop with and without translation.
    static const u32 mirror[] = {
        0xe5810000, 0xe1a00000, 0xe1a00000, 0xe1a00000, // str r0,[r1], 3 nops
        0xe3a02001, 0xe0844002, 0xe5813000, 0xeafffff7  // mov, add, restore, b
    };
    static const u32 limit[] = {0xe2844001,0xe2844001,0xe2844001,0xeafffffb};
    for (int test=0; test<2; test++) for (int jit=0; jit<2; jit++) {
        gba_t *g=&gba_core;
        memset(g,0,sizeof(*g));
        if (!gba_mem_alloc(g)) return;
        gba_reset(g);
        if (jit && !jita_init(g)) return;
        memcpy(g->iwram,test ? limit : mirror,test ? sizeof(limit) : sizeof(mirror));
        g->r[15]=0x03000000;
        g->r[0]=0xe3a02002; g->r[1]=0x03008010; g->r[3]=0xe3a02001;
        gba_run(g,10,test ? 159999 : 160000);
        TRAPLOG("EDGE", "test=%d jit=%d n=%llu r4=%lu pc=%08lx",test,jit,
                (unsigned long long)g->instructions,(unsigned long)g->r[4],(unsigned long)g->r[15]);
        gba_mem_free(g);
    }
    return;
#endif
    core_bench_one("arm_mixer", 1000000, false, false, true);
    core_bench_one("thumb_irq_on", 1000000, false, false, false);
    for (int off = 0; off < 2; off++) {
        u32 ime = REG_IME;
        if (off) REG_IME = 0;
        u32 t0 = cpuGetTiming();
        u32 r = cal_loop(10000000);
        u32 dt = cpuGetTiming() - t0;
        REG_IME = ime;
        crash_main_beat++;
        u32 us = (u32)((u64)dt * 1000000ull / BUS_CLOCK);
        TRAPLOG("CORE_BENCH", "test=cal_loop irq_off=%d passes=10000000 us=%lu cycles_per_pass_x10=%lu chk=%lu",
                off, (unsigned long)us, (unsigned long)((u64)us * 1340 / 10000000), (unsigned long)r);
    }
}
#endif // ODSI_DEV

bool gba_run_probe(const char *path, u32 max_frames, int save_type, gba_run_result_t *out)
{
    return run_common(path, max_frames, save_type, false, out);
}

bool gba_play(const char *path, int save_type, u32 max_frames, gba_run_result_t *out)
{
    run_common(path, max_frames, save_type, true, out);
    return out->stop == STOP_FRAMES && strcmp(out->reason, "save_write_failed");   // exit by the player, no fault, save written
}
