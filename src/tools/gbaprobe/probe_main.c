#include <execinfo.h>
#include <time.h>
// OpenDSi GBA boot probe (Mac host build). Clean-room code.
// Usage: gbaprobe <rom.gba> [frames] [io_trace_limit]
// Output lines: "<TAG> key=value ..." like the OpenDSi device logs.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>
#include "../../gbacore/gba.h"

void gba_render(const gba_t *g, u16 *fb, int stride, u16 or_mask);

static void png_be32(FILE *f, u32 v) { u8 b[4] = { v >> 24, v >> 16, v >> 8, v }; fwrite(b, 1, 4, f); }
static void png_chunk(FILE *f, const char *t, const u8 *d, u32 n)
{
    png_be32(f, n);
    u32 c = crc32(0, (const u8 *)t, 4);
    fwrite(t, 1, 4, f);
    if (n) { fwrite(d, 1, n, f); c = crc32(c, d, n); }
    png_be32(f, c);
}
static void write_png(const char *path, const u16 *fb)
{
    static u8 raw[160 * (1 + 240 * 3)], z[160 * (1 + 240 * 3) + 1024];
    u8 *p = raw;
    for (int y = 0; y < 160; y++) {
        *p++ = 0;
        for (int x = 0; x < 240; x++) {
            u16 c = fb[y * 240 + x];
            *p++ = (c & 31) << 3; *p++ = ((c >> 5) & 31) << 3; *p++ = ((c >> 10) & 31) << 3;
        }
    }
    uLongf zl = sizeof(z);
    compress(z, &zl, raw, sizeof(raw));
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    u8 ihdr[13] = { 0,0,0,240, 0,0,0,160, 8, 2, 0, 0, 0 };
    png_chunk(f, "IHDR", ihdr, 13);
    png_chunk(f, "IDAT", z, (u32)zl);
    png_chunk(f, "IEND", NULL, 0);
    fclose(f);
}
static char snap_list[256], snap_dir[256];

// Paging test: same code path as the DSi, with a tiny cache to force evictions.
#define PSLOTS 16
static u8 *backing;
static u8 slots[PSLOTS][65536];
static int slot_page[PSLOTS];
static int clock_hand;
static u32 page_misses;
static gba_t *pg_g;
static u8 *host_miss(void *ctx, u32 page)
{
    (void)ctx;
    int s = clock_hand;
    clock_hand = (clock_hand + 1) % PSLOTS;
    if (slot_page[s] >= 0) pg_g->rom_pages[slot_page[s]] = NULL;
    u64 off = (u64)page << 16, n = off < pg_g->rom_size ? pg_g->rom_size - off : 0;   // last page of an odd-size ROM: part
    if (n > 65536) n = 65536;
    memset(slots[s], 0, 65536);
    memcpy(slots[s], backing + off, n);
    slot_page[s] = (int)page;
    pg_g->rom_pages[page] = slots[s];
    page_misses++;
    return slots[s];
}

typedef struct {
    gba_t *g;
    u32 io_writes;
    u32 io_limit;
    u32 swi_count[256];
    u32 last_dispcnt;
    u32 forced_blank_frames;
    u32 first_display_frame;     // first frame with forced blank off and a BG/OBJ layer on
    u32 dispcnt_changes;
} probe_t;

static const char *io_name(u32 off)
{
    switch (off) {
    case 0x000: return "DISPCNT"; case 0x004: return "DISPSTAT";
    case 0x008: return "BG0CNT"; case 0x00A: return "BG1CNT"; case 0x00C: return "BG2CNT"; case 0x00E: return "BG3CNT";
    case 0x050: return "BLDCNT"; case 0x052: return "BLDALPHA"; case 0x054: return "BLDY";
    case 0x080: return "SOUNDCNT_L"; case 0x082: return "SOUNDCNT_H"; case 0x084: return "SOUNDCNT_X";
    case 0x0BA: return "DMA0CNT_H"; case 0x0C6: return "DMA1CNT_H"; case 0x0D2: return "DMA2CNT_H"; case 0x0DE: return "DMA3CNT_H";
    case 0x102: return "TM0CNT_H"; case 0x106: return "TM1CNT_H"; case 0x10A: return "TM2CNT_H"; case 0x10E: return "TM3CNT_H";
    case 0x200: return "IE"; case 0x202: return "IF"; case 0x204: return "WAITCNT"; case 0x208: return "IME";
    case 0x300: return "POSTFLG"; case 0x301: return "HALTCNT";
    default: return NULL;
    }
}

// LINEW=1: display register writes (0x000-0x055) during visible lines
// (VCOUNT < 160): the per-line effects a frame-based renderer misses.
static int linew_on;
static u32 linew_n, linew_frames, linew_lastf = ~0u, linew_reg[0x2B], linew_dmaf, linew_dmareg[0x2B];
extern u32 gba_iorh[0x200], gba_iorh_on;
extern u32 gba_sck_pc[64], gba_sck_n[64], gba_sck_on, gba_svb[8];
static u32 ioh_lo, ioh_hi, ioh_n[0x400], ioh_pc[0x400];  // IOHIST=lo,hi: I/O writes per register in frames [lo, hi)
static void on_io(void *ctx, u32 addr, u32 value, int size, u32 pc)
{
    probe_t *p = ctx;
    u32 off = addr & 0x3FF;
    p->io_writes++;
    if (ioh_hi && p->g->frames >= ioh_lo && p->g->frames < ioh_hi) { ioh_n[off & ~1u]++; ioh_pc[off & ~1u] = pc; }
    if (ioh_hi && p->g->frames == ioh_lo && getenv("IOHLOG"))     // IOHLOG: every write of the first window frame
        printf("IOWW line=%u cyc=%u pc=%08x off=%03x size=%d value=%08x\n", p->g->vcount, p->g->line_cycle, pc, off, size, value);
    static int iew = -1; if (iew < 0) iew = getenv("IEWLOG") != NULL;   // IEWLOG: every IE/IME and DMA-control write
    if (iew && (off == 0x200 || off == 0x208 || ((off == 0x0BA || off == 0x0C6 || off == 0x0D2 || off == 0x0DE) && size == 2) || ((off == 0x0B8 || off == 0x0C4 || off == 0x0D0 || off == 0x0DC) && size == 4)))
        printf("IEW frame=%u pc=%08x off=%03x size=%d value=%08x\n", p->g->frames, pc, off, size, value);
    if (linew_on && off < 0x56 && p->g->vcount < 160) {
        linew_n++;
        linew_reg[off >> 1]++;
        if (p->g->frames != linew_lastf) { linew_frames++; linew_lastf = p->g->frames; }
    }
    if (off == 0x000 && (value & 0xFFFF) != p->last_dispcnt) {
        p->dispcnt_changes++;
        printf("DISPCNT frame=%u value=%04x mode=%u forced_blank=%u bg=%x obj=%u pc=%08x\n",
               p->g->frames, value & 0xFFFF, value & 7, (value >> 7) & 1, (value >> 8) & 15,
               (value >> 12) & 1, pc);
        p->last_dispcnt = value & 0xFFFF;
    }
    if (p->io_writes <= p->io_limit) {
        const char *n = io_name(off);
        printf("IOW n=%u frame=%u pc=%08x addr=%08x size=%d value=%08x%s%s\n", p->io_writes,
               p->g->frames, pc, addr, size, value, n ? " reg=" : "", n ? n : "");
    }
}

static void on_swi(void *ctx, u32 num, u32 pc)
{
    probe_t *p = ctx;
    if (p->swi_count[num & 0xFF]++ == 0)
        printf("SWI first num=%02x frame=%u pc=%08x\n", num, p->g->frames, pc);
}

// SNAP: the per-line reference picture. Each line y is drawn with the
// display registers as they were for line y (the log of writes in lines
// 0-159, gba_lnlog; a write on line y counts from line y + 1); affine
// reference points reload on a write, else + PB / PD per line.
static u32 snap_log[2 * 8192];
static s32 sx28(u32 lo, u32 hi) { return (s32)((lo | hi << 16) << 4) >> 4; }
static void render_lines(gba_t *g, u16 *fb)
{
    static u16 tmp[240 * 160];
    u32 n = gba_lnlog_n, k = 0;
    const u32 *e = gba_lnlog;
    u8 save[0x58];
    memcpy(save, g->io, 0x58);
    u16 save_bd = *(const u16 *)g->pal;
    u16 cur[0x2D];                                  // [0x2C]: backdrop color (log offset 0x58)
    for (u32 i = 0; i < 0x2C; i++) cur[i] = IO16(g, i * 2);
    cur[0x2C] = save_bd;
    for (int i = (int)n - 2; i >= 0; i -= 2) cur[((e[i] >> 16) & 0xFF) >> 1] = (u16)e[i + 1];
    s32 rx[2], ry[2];
    for (int b = 0; b < 2; b++) {
        u32 o = b ? 0x30 : 0x20;
        rx[b] = sx28(cur[(o + 8) >> 1], cur[(o + 10) >> 1]);
        ry[b] = sx28(cur[(o + 12) >> 1], cur[(o + 14) >> 1]);
    }
    for (u32 y = 0; y < 160; y++) {
        if (y) {
            s16 pb[2] = { (s16)cur[0x22 >> 1], (s16)cur[0x32 >> 1] }, pd[2] = { (s16)cur[0x26 >> 1], (s16)cur[0x36 >> 1] };
            u32 ref = 0;
            while (k < n && (e[k] >> 24) < y) {
                u32 off = (e[k] >> 16) & 0xFF;
                cur[off >> 1] = (u16)e[k];
                if (off >= 0x28 && off < 0x30) ref |= 1;
                if (off >= 0x38 && off < 0x40) ref |= 2;
                k += 2;
            }
            for (int b = 0; b < 2; b++) {
                u32 o = b ? 0x30 : 0x20;
                if (ref & (1u << b)) { rx[b] = sx28(cur[(o + 8) >> 1], cur[(o + 10) >> 1]); ry[b] = sx28(cur[(o + 12) >> 1], cur[(o + 14) >> 1]); }
                else { rx[b] += pb[b]; ry[b] += pd[b]; }
            }
        }
        for (u32 i = 8; i < 0x2C; i++) IO16(g, i * 2) = cur[i];
        for (int b = 0; b < 2; b++) {   // the renderer draws line y at BGxX + y * PB: set the start so it lands on rx
            u32 o = b ? 0x30 : 0x20;
            s32 x0 = rx[b] - (s32)y * (s16)cur[(o + 2) >> 1], y0 = ry[b] - (s32)y * (s16)cur[(o + 6) >> 1];
            IO16(g, o + 8) = (u16)x0; IO16(g, o + 10) = (u16)((u32)x0 >> 16 & 0x0FFF);
            IO16(g, o + 12) = (u16)y0; IO16(g, o + 14) = (u16)((u32)y0 >> 16 & 0x0FFF);
        }
        *(u16 *)g->pal = cur[0x2C];
        gba_render(g, tmp, 240, 0);
        memcpy(fb + y * 240, tmp + y * 240, 240 * 2);
    }
    memcpy(g->io, save, 0x58);
    *(u16 *)g->pal = save_bd;
}

// DMA bulk calls through the per-unit loop (gba_mem.c dma_fast): by kind.
static struct { u32 s, d, count; u8 word, sctl, dctl; u64 n; } dslow[32];
void gba_dbg_slow(u32 s, u32 d, u32 count, bool word, int sctl, int dctl)
{
    u32 key_s = s >> 24, key_d = d >> 24;
    for (int i = 0; i < 32; i++) {
        if (!dslow[i].n || ((dslow[i].s >> 24) == key_s && (dslow[i].d >> 24) == key_d && dslow[i].word == word &&
                            dslow[i].sctl == sctl && dslow[i].dctl == dctl)) {
            if (!dslow[i].n) { dslow[i].s = s; dslow[i].d = d; dslow[i].count = count; dslow[i].word = word; dslow[i].sctl = (u8)sctl; dslow[i].dctl = (u8)dctl; }
            dslow[i].n += count;
            return;
        }
    }
}
static void dslow_report(void)
{
    for (int i = 0; i < 32 && dslow[i].n; i++)
        printf("DMA_SLOW src=%08x dst=%08x count=%u word=%u sctl=%u dctl=%u units=%llu\n", dslow[i].s, dslow[i].d, dslow[i].count,
               dslow[i].word, dslow[i].sctl, dslow[i].dctl, (unsigned long long)dslow[i].n);
}

static u32 hash(const u8 *d, size_t n)
{
    u32 h = 2166136261u;
    for (size_t i = 0; i < n; i++) h = (h ^ d[i]) * 16777619u;
    return h;
}

static unsigned pr_changes, pr_frames;            // PICRATE
static uLong fbh_crc; static unsigned long long fbh_ns; static unsigned fbh_n;

static u32 tr_lo, tr_hi;
static void on_trace(void *ctx, int kind, u32 a, u32 b, u32 c)
{
    probe_t *p = ctx;
    u32 f = p->g->frames;
    if (f >= tr_lo && f <= tr_hi) printf("TRC f=%u k=%d a=%08x b=%u c=%u\n", f, kind, a, b, c);
}
static const char *key_script;
#ifdef GBA_CACHESIM
extern int gba_csim_on; void gba_cachesim_report(u32 frames); static u32 csim_from, csim_frames;
#endif
static u32 snd_hash[2] = { 2166136261u, 2166136261u }, snd_cnt[2];   // SNDHASH: played FIFO samples per channel
static void on_sample_h(void *ctx, int ch, s8 v)
{
    (void)ctx; snd_hash[ch & 1] = (snd_hash[ch & 1] ^ (u8)v) * 16777619u; snd_cnt[ch & 1]++;
    static FILE *df; if (!df && getenv("SNDDUMP")) df = fopen(getenv("SNDDUMP"), "wb"); if (df && !(ch & 1)) fputc((u8)v, df);
}
static void on_frame(void *ctx, u32 frame)
{
    gba_iorh_on = ioh_hi && frame >= ioh_lo && frame < ioh_hi;
    gba_sck_on = gba_iorh_on;   // frames [lo, hi): on_frame runs at each frame end
#ifdef GBA_CACHESIM
    if (frame == csim_from) gba_csim_on = 1;
    if (gba_csim_on) csim_frames++;
#endif
    probe_t *p = ctx;
    gba_t *g = p->g;
    {   // FASTVAR=lo: a new random stall in [lo, 1231] each frame (the DSi governor changes it per frame)
        static int fv = -2; static u32 rs = 12345;
        if (fv == -2) fv = getenv("FASTVAR") ? atoi(getenv("FASTVAR")) : -1;
        if (fv >= 0) { rs = rs * 1103515245u + 12345u; g->fast_stall = (u16)(fv + (rs >> 8) % (1232u - (u32)fv)); }
    }
    // FBHASH=N: render every Nth frame, chain a hash of all framebuffers and
    // time the renderer (exactness check for renderer changes).
    static int fbh_every = -1;
    if (fbh_every < 0) fbh_every = getenv("FBHASH") ? atoi(getenv("FBHASH")) : 0;
    if (fbh_every > 0 && frame % (u32)fbh_every == 0) {
        static u16 fbh[240 * 160];
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        gba_render(g, fbh, 240, 0);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        fbh_ns += (t1.tv_sec - t0.tv_sec) * 1000000000ull + (t1.tv_nsec - t0.tv_nsec);
        fbh_n++;
        fbh_crc = crc32(fbh_crc, (const Bytef *)fbh, sizeof(fbh));
    }
    // PICRATE=lo,hi: render frames lo..hi-1 and count those whose picture differs
    // from the frame before (the game's own picture rate in that window).
    static int pr_lo = -2, pr_hi;
    if (pr_lo == -2) { const char *e = getenv("PICRATE"); pr_lo = e ? atoi(e) : -1; pr_hi = e && strchr(e, ',') ? atoi(strchr(e, ',') + 1) : 0; }
    if (pr_lo >= 0 && frame >= (u32)pr_lo && frame < (u32)pr_hi) {
        static u16 pb[2][240 * 160]; static int cur;
        gba_render(g, pb[cur], 240, 0);
        if (frame > (u32)pr_lo && memcmp(pb[0], pb[1], sizeof(pb[0]))) pr_changes++;
        pr_frames++; cur ^= 1;
    }
    if (key_script) {   // KEYS=frame:BTN[+BTN]:len,...  (hold from frame for len frames)
        static const char *names[10] = { "A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L" };
        u16 k = 0x3FF;
        char *buf = strdup(key_script), *sv0;          // full length (a fixed buffer cut long scripts)
        for (char *e = strtok_r(buf, ",", &sv0); e; e = strtok_r(NULL, ",", &sv0)) {
            unsigned f0 = 0, len = 1; char btn[64] = "";
            if (sscanf(e, "%u:%63[^:]:%u", &f0, btn, &len) < 2) continue;
            if (frame < f0 || frame >= f0 + len) continue;
            for (char *t = btn, *sv; (t = strtok_r(t, "+", &sv)); t = NULL)
                for (int i = 0; i < 10; i++) if (!strcmp(t, names[i])) k &= ~(1u << i);
        }
        free(buf);
        if (k != g->keys) { g->keys = k; g->epoch++; }
    }
    if (getenv("IODUMP") && strstr(getenv("IODUMP"), (char[16]){0}) ) {}
    {   // IODUMP=frame,frame: video registers at those frames
        const char *l = getenv("IODUMP");
        char key[16]; snprintf(key, sizeof(key), ",%u,", frame);
        char lst[256]; if (l) snprintf(lst, sizeof(lst), ",%s,", l);
        if (l && strstr(lst, key)) {
            printf("IO frame=%u", frame);
            for (u32 o = 0; o < 0x56; o += 2) printf(" %02x=%04x", o, IO16(g, o));
            printf("\n");
        }
    }
    if (getenv("EWDUMP") && frame == (u32)atoi(getenv("EWDUMP"))) {   // EWDUMP=frame EWDUMPFILE=path
        FILE *f = fopen(getenv("EWDUMPFILE"), "wb");
        if (f) { fwrite(g->ewram, 1, GBA_EWRAM_SIZE, f); fclose(f); }
    }
    if (getenv("IWDUMP") && frame == (u32)atoi(getenv("IWDUMP"))) {
        FILE *f = fopen(getenv("IWDUMPFILE"), "wb");
        if (f) { fwrite(g->iwram, 1, GBA_IWRAM_SIZE, f); fclose(f); }
    }
    if (getenv("MH2LO") && frame >= (u32)atoi(getenv("MH2LO")) && frame <= (u32)atoi(getenv("MH2HI"))) {
#define CR(p, n) (unsigned long)crc32(crc32(0L, Z_NULL, 0), (const Bytef *)(p), (n))
        printf("MH2 frame=%u r=%08lx c=%08lx ew=%08lx iw=%08lx io=%08lx pal=%08lx vr=%08lx oam=%08lx\n", frame,
               CR(g->r, 60), CR(&g->cycles, 8), CR(g->ewram, GBA_EWRAM_SIZE), CR(g->iwram, GBA_IWRAM_SIZE),
               CR(g->io, sizeof(g->io)), CR(g->pal, sizeof(g->pal)), CR(g->vram, GBA_VRAM_SIZE), CR(g->oam, sizeof(g->oam)));
#undef CR
        printf("MH2C frame=%u cyc=%llu ins=%llu pend=%u ipend=%u pc=%08x vc=%u lc=%u\n", frame, (unsigned long long)g->cycles,
               (unsigned long long)g->instructions, (unsigned)g->tick_pending, (unsigned)g->ins_pending, g->r[15], (unsigned)g->vcount, (unsigned)g->line_cycle);
    }
    if (linew_on) {                     // HBlank DMA into a display register, active at VBlank
        bool any = false;
        for (int n = 0; n < 4; n++) {
            u16 cnt = IO16(g, 0xBA + 12 * n);
            u32 d = g->dma_dst[n];
            if ((cnt & 0x8000) && ((cnt >> 12) & 3) == 2 && d >= 0x04000000u && d < 0x04000056u) {
                any = true;
                linew_dmareg[(d & 0x3FF) >> 1]++;
            }
        }
        linew_dmaf += any;
    }
    if (linew_on && frame % 60 == 0) {
        printf("LINEW frame=%u writes=%u frames_with=%u dma_frames=%u regs:", frame, linew_n, linew_frames, linew_dmaf);
        for (u32 i = 0; i < 0x2B; i++) if (linew_reg[i]) printf(" %03x=%u", i * 2, linew_reg[i]);
        printf(" dma:");
        for (u32 i = 0; i < 0x2B; i++) if (linew_dmareg[i]) printf(" %03x=%u", i * 2, linew_dmareg[i]);
        printf("\n");
        linew_n = linew_frames = linew_dmaf = 0; memset(linew_reg, 0, sizeof(linew_reg)); memset(linew_dmareg, 0, sizeof(linew_dmareg));
    }
    if (getenv("MEMHASH") && frame % 60 == 0) {        // same fields/order as the DSi GBA_MH line
        uLong h = crc32(0L, Z_NULL, 0);
        h = crc32(h, (const Bytef *)g->r, 15 * 4);
        h = crc32(h, (const Bytef *)&g->cycles, sizeof(g->cycles));
        h = crc32(h, g->ewram, GBA_EWRAM_SIZE);
        h = crc32(h, g->iwram, GBA_IWRAM_SIZE);
        h = crc32(h, g->io, sizeof(g->io));
        h = crc32(h, g->pal, sizeof(g->pal));
        h = crc32(h, g->vram, GBA_VRAM_SIZE);
        h = crc32(h, g->oam, sizeof(g->oam));
        printf("MH frame=%u mh=%08lx\n", frame, (unsigned long)h);
    }
    if (snap_list[0]) {
        char key[16];
        snprintf(key, sizeof(key), ",%u,", frame);
        if (strstr(snap_list, key)) {
            static u16 fb[240 * 160];
            gba_render(g, fb, 240, 0);
            char path[400];
            snprintf(path, sizeof(path), "%s/frame_%05u.png", snap_dir, frame);
            write_png(path, fb);
            printf("SNAP frame=%u file=%s\n", frame, path);
            if (gba_lnlog_n) {          // per-line picture (writes to display registers in lines 0-159)
                render_lines(g, fb);
                snprintf(path, sizeof(path), "%s/frame_%05u_ln.png", snap_dir, frame);
                write_png(path, fb);
                printf("SNAP frame=%u file=%s perline_writes=%u\n", frame, path, gba_lnlog_n / 2);
            }
        }
        gba_lnlog_n = 0;
    }
    u16 dc = IO16(g, 0);
    bool fb = dc & 0x80;
    if (fb) p->forced_blank_frames++;
    if (!fb && (dc & 0x1F00) && !p->first_display_frame)
        p->first_display_frame = frame;
    if (frame <= 5 || frame % 60 == 0)
        printf("FRAME n=%u dispcnt=%04x forced_blank=%d bldcnt=%04x bldy=%02x backdrop=%04x "
               "vram_hash=%08x pal_hash=%08x pc=%08x ins=%llu t_epoch=%u waitcnt=%04x\n", frame, dc, fb,
               IO16(g, 0x50), IO16(g, 0x54) & 0x1F, g->pal[0] | g->pal[1] << 8,
               hash(g->vram, GBA_VRAM_SIZE), hash(g->pal, sizeof(g->pal)), g->r[15],
               (unsigned long long)g->instructions, g->t_epoch, IO16(g, 0x204));
}

static u32 trace_frame = 0xFFFFFFFF, trace_left = 0;
static u32 *prof_hist;                          // PROFILE=from: [thumb][region][offset >> 6]
static u32 prof_from;
static void on_insn(void *ctx, u32 pc, u32 op, u32 cpsr)
{
    probe_t *p = ctx;
    if (prof_hist && p->g->frames >= prof_from)
        prof_hist[((cpsr >> 5) & 1) << 24 | (pc >> 24 & 15) << 20 | (pc >> 6 & 0xFFFFF)]++;
    static int wa = -2; static u32 wv;                  // WATCH=iwram offset: report each change of that word (pc = next instruction)
    if (wa == -2) wa = getenv("WATCH") ? (int)(strtoul(getenv("WATCH"), NULL, 16) & 0x7FFC) : -1;
    if (wa >= 0) { u32 v; memcpy(&v, p->g->iwram + wa, 4); if (v != wv) { printf("WATCH frame=%u pc=%08x cpsr=%08x %08x -> %08x\n", p->g->frames, pc, cpsr, wv, v); wv = v; } }
    if (p->g->frames == trace_frame && trace_left) {
        trace_left--;
        printf("TR pc=%08x op=%08x cpsr=%08x r13=%08x r14=%08x r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x cyc=%llu pfc=%u\n", pc, op, cpsr, p->g->r[13], p->g->r[14], p->g->r[0], p->g->r[1], p->g->r[2], p->g->r[3], p->g->r[4], (unsigned long long)(p->g->cycles + p->g->ins_pending), p->g->pf_c);
    }
}

// M4A=1: the native mixer loop (gba_m4a.c) through the translator hook; the
// state must be identical to interpreting. M4A_STATS counts what it ran.
static unsigned long long m4a_ins, m4a_runs;
static u32 m4a_jit(gba_t *g, u32 key, u32 avail, u32 left, u32 *n, u32 *x)
{
    *n = *x = 0;
    if (key & 1) return key & ~1u;
    if (!gba_m4a_at(g, key) && !gba_m4a_at(g, key - 8)) return key;
    g->xl_hot[xl_slot(key)] = (u8)(xl_tag(key) << 4 | XL_RUN);
    u32 pc = gba_m4a_run(g, key, avail, left, n, x);
    if (*n) { m4a_ins += *n; m4a_runs++; }
    return pc;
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

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s rom.gba [frames] [io_limit]\n", argv[0]); return 2; }
    u32 frames = argc > 2 ? (u32)atoi(argv[2]) : 600;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("open"); return 1; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    static gba_t g;
    memset(&g, 0, sizeof(g));
    if (!gba_mem_alloc(&g)) { fprintf(stderr, "out of memory\n"); return 1; }
    g.rom = malloc(size);
    g.rom_size = (u32)size;
    if (fread(g.rom, 1, size, f) != (size_t)size) { perror("read"); return 1; }
    fclose(f);
    memset(g.sram, 0xFF, GBA_SRAM_SIZE);
    {   // save type from the first library tag in the ROM (like the DSi analyzer)
        static const char *tags[] = { "EEPROM_V", "SRAM_V", "SRAM_F_V", "FLASH_V", "FLASH512_V", "FLASH1M_V" };
        long best = -1; const char *bt = NULL;
        for (unsigned k = 0; k < sizeof(tags) / sizeof(tags[0]); k++) {
            const u8 *p = memmem(g.rom, (size_t)size, tags[k], strlen(tags[k]));
            if (p && (best < 0 || p - g.rom < best)) { best = p - g.rom; bt = tags[k]; }
        }
        g.save_type = bt ? (u8)gba_save_type_from_tag(bt) : GBA_SAVE_NONE;
        printf("SAVE_TYPE tag=%s type=%d\n", bt ? bt : "none", g.save_type);
    }
    {   // cartridge clock for games with the clock library (like the DSi analyzer)
        static gba_rtc_t rtc;
        const char *force = getenv("RTC");                 // RTC=0 / RTC=1 override
        if (force ? atoi(force) : memmem(g.rom, (size_t)size, "SIIRTC_V", 8) != NULL) {
            g.rtc = &rtc;
            printf("RTC on\n");
        }
    }
    if (getenv("PAGED")) {
        backing = g.rom;
        g.rom = NULL;
        g.rom_miss = host_miss;
        pg_g = &g;
        for (int i = 0; i < PSLOTS; i++) slot_page[i] = -1;
    }

    probe_t p = { .g = &g, .io_limit = argc > 3 ? (u32)atoi(argv[3]) : 60, .last_dispcnt = 0xFFFFFFFF };
    g.ctx = &p;
    g.on_io_write = on_io;
    g.on_swi = on_swi;
    g.on_frame = on_frame;
    if (getenv("SNAP")) {
        snprintf(snap_list, sizeof(snap_list), ",%s,", getenv("SNAP"));
        snprintf(snap_dir, sizeof(snap_dir), "%s", getenv("SNAPDIR") ? getenv("SNAPDIR") : ".");
        gba_lnlog = snap_log; gba_lnlog_max = 2 * 8192; gba_lnlog_n = 0;   // per-line pictures
    }
    if (getenv("TRACE_FRAME")) {
        trace_frame = (u32)atoi(getenv("TRACE_FRAME"));
        trace_left = getenv("TRACE_N") ? (u32)atoi(getenv("TRACE_N")) : 2000;
        g.on_insn = on_insn;
    }
    if (getenv("WATCH")) g.on_insn = on_insn;
    { extern u32 gba_spin_novbl2; if (getenv("SPINNOVBL2")) gba_spin_novbl2 = 1; }
    { extern u32 gba_spin_io8; if (getenv("SPINIO8")) gba_spin_io8 = 1; }
    if (getenv("IOHIST")) { ioh_lo = (u32)atoi(getenv("IOHIST")); ioh_hi = (u32)atoi(strchr(getenv("IOHIST"), ',') + 1); }
    if (getenv("SNDHASH")) g.on_sample = on_sample_h;
    if (getenv("PROFILE")) {
        prof_from = (u32)atoi(getenv("PROFILE"));
        prof_hist = calloc(2u << 24, 4);
        g.on_insn = on_insn;
    }
    gba_reset(&g);
    printf("PROBE_BEGIN rom=%s size=%ld title=%.12s code=%.4s frames=%u\n", argv[1], size,
           (char *)(g.rom ? g.rom : backing) + 0xA0, (char *)(g.rom ? g.rom : backing) + 0xAC, frames);
#ifdef GBA_CACHESIM
    csim_from = getenv("CSIM_FROM") ? (u32)atoi(getenv("CSIM_FROM")) : 1;
#endif
    key_script = getenv("KEYS");
    {   // scheduler A/B (exactness checks of the event model)
        extern u32 gba_hb_lineend, gba_snd_lazy;
        if (getenv("HBLE")) gba_hb_lineend = 1;          // HBlank-DMA scenes: every line end is an event (old)
        if (getenv("SNDLAZY")) gba_snd_lazy = 1;         // sound refill overflows are not events (old)
        extern u32 gba_sync_all;
        if (getenv("SYNCALL")) gba_sync_all = 1;
        if (getenv("LINEW")) linew_on = 1;         // every HBlank and line end is an event (must not change results)
        extern u32 gba_hb_allines;
        if (getenv("HBALL")) gba_hb_allines = 1;          // HBlank-DMA scenes: events in blanking too (old)
        extern u32 gba_evcache_off, gba_evcache_check;
        if (getenv("EVNOCACHE")) gba_evcache_off = 1;    // next event always computed in full
        extern u32 gba_spin_notimer;
        if (getenv("NOTSKIP")) gba_spin_notimer = 1;     // timer delay loops: every pass
        if (getenv("NOIRQHLE")) { extern u32 gba_noirqhle; gba_noirqhle = 1; }   // the interpreter runs the BIOS IRQ stub (old)
        if (getenv("NOVBLSKIP")) { extern u32 gba_spin_novbl; gba_spin_novbl = 1; }   // VBlank polling: general skip only
        if (getenv("NOVCNTSKIP")) { extern u32 gba_spin_novcnt; gba_spin_novcnt = 1; }   // v137: VCOUNT compare loops: general skip only
        if (getenv("NOSPINCLEAN")) { extern u32 gba_spin_noclean; gba_spin_noclean = 1; }   // v139: clean-pass rule off
        if (getenv("M4A")) { g.jit_arm = m4a_jit; g.xl_thr = 2; }
        if (getenv("FASTSTALL")) g.fast_stall = (u16)atoi(getenv("FASTSTALL"));   // fast mode: CPU stall cycles per line
    if (getenv("FASTALL")) gba_fast_all = 1;
    { extern u32 gba_fast_nomask; if (getenv("FASTNOMASK")) gba_fast_nomask = 1; }
    { extern u32 gba_probe_hstall; if (getenv("FASTHSTALL")) gba_probe_hstall = 1; }
        if (getenv("EVCHECK")) gba_evcache_check = 1;    // cached next event compared with the full computation
    }
    if (getenv("TRACEW")) { tr_lo = (u32)atoi(getenv("TRACEW")); tr_hi = (u32)atoi(strchr(getenv("TRACEW"), ',') + 1); g.on_trace = on_trace; }
    if (getenv("LOADSTATE")) {                       // LOADSTATE=path: continue from a savestate (gba_state.c)
        FILE *sf = fopen(getenv("LOADSTATE"), "rb");
        static u8 sbuf[GBA_STATE_MAX];
        u32 sn = sf ? (u32)fread(sbuf, 1, sizeof(sbuf), sf) : 0;
        if (sf) fclose(sf);
        int r = gba_state_load(&g, sbuf, sn);
        printf("LOADSTATE file=%s bytes=%u result=%d frame=%u\n", getenv("LOADSTATE"), sn, r, g.frames);
        if (r) return 1;
    }
    gba_run(&g, frames, 4000000000ull);
    if (getenv("SAVESTATE")) {                       // SAVESTATE=path: the state at the end
        static u8 sbuf[GBA_STATE_MAX];
        u32 sn = gba_state_save(&g, sbuf, sizeof(sbuf));
        FILE *sf = fopen(getenv("SAVESTATE"), "wb");
        if (sf) { fwrite(sbuf, 1, sn, sf); fclose(sf); }
        printf("SAVESTATE file=%s bytes=%u frame=%u\n", getenv("SAVESTATE"), sn, g.frames);
    }
    { extern u32 gba_evcache_check, gba_evcache_bad, gba_evcache_early; if (gba_evcache_check) printf("EVCHECK bad=%u early=%u\n", gba_evcache_bad, gba_evcache_early); }
    { extern u32 gba_vcnt_skips; printf("VCNT_SKIPS %u\n", gba_vcnt_skips); }
    { extern u32 gba_probe_dma_depth, gba_probe_dma_depth_frame;   // > 2: DMA nesting (the DSi stack overflows near 60)
      printf("DMADEPTH %u frame=%u%s\n", gba_probe_dma_depth, gba_probe_dma_depth_frame, gba_probe_dma_depth > 2 ? " WARN_NESTING" : ""); }
    if (g.fast_stall) printf("FASTWHY halt=%u irqmode=%u irqstk=%u irqstk_sys=%u stalled=%u pending_dma=%u scratch_sp=%u sptop=%08x\n", gba_fast_why[0], gba_fast_why[1], gba_fast_why[2], gba_fast_why[3], gba_fast_why[4], gba_fast_why[5], gba_fast_why[6], gba_fast_sp_top);
    printf("PROBE_END stop=%s pc=%08x opcode=%08x thumb=%d mode=%02x text=\"%s\" frames=%u "
           "instructions=%llu io_writes=%u dispcnt_changes=%u forced_blank_frames=%u "
           "first_display_frame=%u\n",
           stop_name(g.stop), g.stop_pc, g.stop_opcode, (g.cpsr >> 5) & 1, g.cpsr & 0x1F,
           g.stop_text, g.frames, (unsigned long long)g.instructions, p.io_writes,
           p.dispcnt_changes, p.forced_blank_frames, p.first_display_frame);
    {
        uLong h = crc32(0L, Z_NULL, 0);
        h = crc32(h, (const Bytef *)g.r, sizeof(g.r));
        h = crc32(h, (const Bytef *)&g.cpsr, 4);
        h = crc32(h, (const Bytef *)&g.cycles, sizeof(g.cycles));
        h = crc32(h, g.ewram, GBA_EWRAM_SIZE);
        h = crc32(h, g.iwram, GBA_IWRAM_SIZE);
        h = crc32(h, g.io, sizeof(g.io));
        h = crc32(h, g.pal, sizeof(g.pal));
        h = crc32(h, g.vram, GBA_VRAM_SIZE);
        h = crc32(h, g.oam, sizeof(g.oam));
        h = crc32(h, g.sram, GBA_SRAM_SIZE);
#ifdef GBA_CACHESIM
    gba_cachesim_report(csim_frames ? csim_frames : 1);
    { void gba_icsim_report(u32 frames); gba_icsim_report(csim_frames ? csim_frames : 1); }
#endif
    for (int i = 0; i < 64 && ioh_hi; i++)
        if (gba_sck_n[i]) printf("SPINCK pc=%08x calls=%u per_frame=%u\n", gba_sck_pc[i], gba_sck_n[i], gba_sck_n[i] / (ioh_hi - ioh_lo));
    printf("SVB notone=%u noC=%u noexit=%u exitnear=%u eventnear=%u skip=%u\n", gba_svb[0], gba_svb[1], gba_svb[2], gba_svb[3], gba_svb[4], gba_svb[5]);
    for (u32 o = 0; o < 0x400 && ioh_hi; o += 2)
        if (gba_iorh[o >> 1]) printf("IORHIST off=%03x reg=%s reads=%u per_frame=%u\n", o, io_name(o) ? io_name(o) : "?",
                                     gba_iorh[o >> 1], gba_iorh[o >> 1] / (ioh_hi - ioh_lo));
    for (u32 o = 0; o < 0x400 && ioh_hi; o += 2)
        if (ioh_n[o]) printf("IOHIST off=%03x reg=%s writes=%u per_frame=%u last_pc=%08x\n", o, io_name(o) ? io_name(o) : "?",
                             ioh_n[o], ioh_n[o] / (ioh_hi - ioh_lo), ioh_pc[o]);
    if (getenv("SNDHASH")) printf("SNDHASH a=%08x/%u b=%08x/%u\n", snd_hash[0], snd_cnt[0], snd_hash[1], snd_cnt[1]);
    if (getenv("M4A")) printf("M4A_STATS runs=%llu instructions=%llu\n", m4a_runs, m4a_ins);
    dslow_report();
    if (getenv("SAVDUMP")) {                    // SAVDUMP=path: save memory at the end (test logs in SRAM)
        FILE *sf = fopen(getenv("SAVDUMP"), "wb");
        if (sf) { fwrite(g.sram, 1, GBA_SRAM_SIZE, sf); fclose(sf); }
    }
        printf("STATE_HASH crc=%08lx cycles=%llu\n", (unsigned long)h, (unsigned long long)g.cycles);
        if (pr_frames) printf("PICRATE frames=%u changes=%u rate=%.1f\n", pr_frames, pr_changes, pr_frames > 1 ? 59.7275 * pr_changes / (pr_frames - 1) : 0.0);
        if (fbh_n) printf("FB_HASH crc=%08lx renders=%u us_per_render=%llu\n", (unsigned long)fbh_crc, fbh_n, fbh_ns / fbh_n / 1000);
        fprintf(stderr, "SPIN_SKIPPED %llu\n", (unsigned long long)g.spin_skipped);
    }
    if (getenv("DUMP")) {   // DUMP=prefix: write EWRAM and IWRAM at the end
        char fn[400]; FILE *f;
        snprintf(fn, sizeof(fn), "%s.ewram", getenv("DUMP")); if ((f = fopen(fn, "wb"))) { fwrite(g.ewram, 1, GBA_EWRAM_SIZE, f); fclose(f); }
        snprintf(fn, sizeof(fn), "%s.sram", getenv("DUMP")); if ((f = fopen(fn, "wb"))) { fwrite(g.sram, 1, GBA_SRAM_SIZE, f); fclose(f); }
        snprintf(fn, sizeof(fn), "%s.iwram", getenv("DUMP")); if ((f = fopen(fn, "wb"))) { fwrite(g.iwram, 1, GBA_IWRAM_SIZE, f); fclose(f); }
    }
    printf("EVENTS events=%u halts=%u IE=%04x DISPSTAT=%04x DMA0=%04x DMA1=%04x DMA2=%04x DMA3=%04x TM0=%04x TM1=%04x TM2=%04x TM3=%04x\n",
           g.prof_events, g.prof_halts, IO16(&g, 0x200), IO16(&g, 4), IO16(&g, 0xBA), IO16(&g, 0xC6), IO16(&g, 0xD2), IO16(&g, 0xDE),
           IO16(&g, 0x102), IO16(&g, 0x106), IO16(&g, 0x10A), IO16(&g, 0x10E));
    if (prof_hist) {   // PROF lines: count thumb addr (64-byte block), sorted on the host
        for (u32 i = 0; i < (2u << 24); i++)
            if (prof_hist[i] > 1000)
                printf("PROF %u %u %08x\n", prof_hist[i], i >> 24, (i >> 20 & 15) << 24 | (i & 0xFFFFF) << 6);
    }
    printf("REGS r0=%08x r1=%08x r12=%08x lr=%08x cpsr=%08x\n", g.r[0], g.r[1], g.r[12], g.r[14], g.cpsr);
    printf("IRQSTATE IE=%04x IF=%04x IME=%04x DISPSTAT=%04x cpsr=%08x user_handler=%08x bios_if=%04x\n",
           IO16(&g, 0x200), IO16(&g, 0x202), IO16(&g, 0x208), IO16(&g, 0x004), g.cpsr,
           *(u32 *)&g.iwram[0x7FFC], *(u16 *)&g.iwram[0x7FF8]);
    if (getenv("PAGED")) printf("PAGING slots=%d misses=%u\n", PSLOTS, page_misses);
    printf("SWI_SUMMARY");
    for (int i = 0; i < 256; i++) if (p.swi_count[i]) printf(" %02x:%u", i, p.swi_count[i]);
    printf("\n");
    for (int i = 0; i < 16; i++) printf("R%d=%08x%s", i, g.r[i], i == 15 ? "\n" : " ");
    return g.stop == STOP_FRAMES ? 0 : 3;
}
