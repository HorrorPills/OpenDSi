// OpenDSi main program and console UI. Clean-room code.
// UI rules: plain text, dark background, no animation, ASD-STE100 labels.
#include <nds.h>
#include <fat.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "../../common/odsi_shared.h"
#include "crash.h"
#include "gba.h"
#include "gba_run.h"
#include "../../gbacore/gba.h"
#include "nds_loader.h"
#include "net.h"
#include "ui.h"
#include "update.h"
#include "report.h"
#include "telemetry.h"

#define MAX_ENTRIES 512
#define LIST_ROWS   20

// Directory list: names packed in one heap pool (flag byte 'D'/'F', name,
// NUL) plus 16-bit offsets. Uses only what the folder needs (was a fixed
// 512 x 97 byte array, 49.7 KB of BSS).
static char *dpool;
static u32 dpool_len, dpool_cap;
static u16 *doff;

static PrintConsole top, bot;

// One text row on the bottom screen, written straight into the console map
// (no printf state: safe in the watchdog IRQ, crash.c a7_show).
void bot_put(int row, const char *s)
{
    u16 *map = bot.fontBgMap;
    if (!map || row < 0 || row > 23) return;
    for (int x = 0; x < 32 && s[x]; x++) {
        int c = (unsigned char)s[x];
        if (c < bot.font.asciiOffset || c >= bot.font.asciiOffset + bot.font.numChars) c = ' ';
        map[row * 32 + x] = (u16)((bot.fontCurPal << 12) | (c + bot.fontCharOffset - bot.font.asciiOffset));
    }
}
static int n_entries, cursor, scroll;
static char cwd[256] = "/";
static char message[160] = "";
static char pending_run[256] = "";
static bool launch_from_file;          // run_file from the launch request at boot: never restart again
// NDS launch request path: absolute, .nds, < 250 bytes, no CR or LF (writer and reader, review #691)
static bool has_ext(const char *n, const char *ext);
static bool launch_path_ok(const char *p)
{
    return p[0] == '/' && strlen(p) < 250 && !strpbrk(p, "\r\n") && has_ext(p, ".nds");
}

// ---------------------------------------------------------------- util --

static bool has_ext(const char *n, const char *ext)
{
    size_t a = strlen(n), b = strlen(ext);
    return a > b && !strcasecmp(n + a - b, ext);
}

static inline const char *ent_name(int i) { return dpool + doff[i] + 1; }
static inline bool ent_dir(int i) { return dpool[doff[i]] == 'D'; }

static int entry_cmp(const void *a, const void *b)
{
    const char *x = dpool + *(const u16 *)a, *y = dpool + *(const u16 *)b;
    if (*x != *y)
        return *x == 'D' ? -1 : 1;
    return strcasecmp(x + 1, y + 1);
}

// v152c (review M1): false when dir is empty or the path does not fit.
static bool join(char *out, size_t n, const char *dir, const char *name)
{
    size_t len = strlen(dir);
    if (!len) return false;
    int k = snprintf(out, n, "%s%s%s", dir, dir[len - 1] == '/' ? "" : "/", name);
    return k >= 0 && (size_t)k < n;
}

static void set_msg(const char *s)
{
    snprintf(message, sizeof(message), "%s", s);
}

static void read_dir(void)
{
    n_entries = 0;
    dpool_len = 0;
    cursor = scroll = 0;
    tm_fs_busy = true;
    DIR *d = opendir(cwd);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && n_entries < MAX_ENTRIES) {
            if (e->d_name[0] == '.')
                continue;
            bool dir = e->d_type == DT_DIR;
            if (!dir && !has_ext(e->d_name, ".nds") && !has_ext(e->d_name, ".gba") &&
                !has_ext(e->d_name, ".dsi") && !has_ext(e->d_name, ".srl"))
                continue;
            size_t len = strlen(e->d_name);
            if (len > 95) len = 95;
            if (dpool_len + len + 2 > dpool_cap || dpool_len + len + 2 > 0xFFFF) {
                u32 cap = dpool_cap ? dpool_cap * 2 : 1024;
                if (cap > 0x10000) cap = 0x10000;
                char *np = realloc(dpool, cap);
                if (!np || dpool_len + len + 2 > cap) break;
                dpool = np;
                dpool_cap = cap;
            }
            if (!(n_entries & 31)) {
                u16 *no = realloc(doff, sizeof(u16) * (n_entries + 32));
                if (!no) break;
                doff = no;
            }
            doff[n_entries++] = (u16)dpool_len;
            dpool[dpool_len++] = dir ? 'D' : 'F';
            memcpy(dpool + dpool_len, e->d_name, len);
            dpool_len += len;
            dpool[dpool_len++] = 0;
        }
        closedir(d);
    }
    tm_fs_busy = false;
    if (n_entries) qsort(doff, n_entries, sizeof(u16), entry_cmp);
}

// ------------------------------------------------------------- drawing --

static bool ui_load;                    // a game starts from the menu: its loading screen stays, no text screen
static void draw_top(void)
{
    if (ui_load) return;
    consoleSelect(&top);
    consoleClear();
    printf("OpenDSi %s\n", ODSI_VERSION);
    printf("--------------------------------\n");
    printf("Mode:    %s\n", isDSiMode() ? "DSi" : "DS");
    printf("SD card: %s\n", tm_sd_ok ? "ready" : "not found");
    printf("Wi-Fi:   %.22s\n", net_status());
    printf("Time:    %lu s\n", (unsigned long)(tm_ms() / 1000));
    printf("\n");
    printf("A      Start the file\n");
    printf("B      Go up one folder\n");
    printf("X      Examine the file\n");
    printf("Y      Tools\n");
    printf("START  Settings\n");
    printf("L / R  Go up / down one page\n");
    printf("\n");
    printf("%.160s\n", message);
}

static void draw_list(void)
{
    if (ui_load) return;
    consoleSelect(&bot);
    consoleClear();
    printf("\x1b[0;0H%.32s\n", cwd);
    if (n_entries == 0)
        printf("\nThis folder has no .nds or\n.gba files.\n");
    if (cursor < scroll)
        scroll = cursor;
    if (cursor >= scroll + LIST_ROWS)
        scroll = cursor - LIST_ROWS + 1;
    for (int i = scroll; i < n_entries && i < scroll + LIST_ROWS; i++) {
        printf("%c%c%.29s\n", i == cursor ? '>' : ' ', ent_dir(i) ? '/' : ' ', ent_name(i));
    }
    printf("\x1b[23;0H%d/%d", n_entries ? cursor + 1 : 0, n_entries);
}

static void redraw(void)
{
    draw_top();
    draw_list();
}

// ------------------------------------------------------------- actions --

// Video: two text consoles. Black background, light text.
static void video_init(void)
{
    ui_close();                     // the text screen or a game comes: the menu gives its memory back
    videoSetMode(MODE_0_2D);
    videoSetModeSub(MODE_0_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    consoleInit(&top, 3, BgType_Text4bpp, BgSize_T_256x256, 31, 0, true, true);
    consoleInit(&bot, 3, BgType_Text4bpp, BgSize_T_256x256, 31, 0, false, true);
    BG_PALETTE[0] = BG_PALETTE_SUB[0] = 0;      // black: the second screen while a GBA game plays
}


void run_screen(void) { if (ui_load) { ui_load = false; video_init(); } }     // gba_run.c: the game takes the screens
static bool ui_run;                     // the game was started from the menu: errors are shown there
static void run_gba_inner(const char *path, bool examine_only, uint32_t frames);
static uint32_t play_frames = 0xFFFFFFFF;   // DEV GBAPLAY: frame limit for play mode
#ifdef ODSI_DEV
static bool play_wifi_off = false;          // DEV: keep the debug link (WIFIOFF ON to test)
#else
static const bool play_wifi_off = true;     // release: radio off while a game runs
#endif

// SD-heavy work: no Wi-Fi join meanwhile (see net_set_quiet).
static void run_gba(const char *path, bool examine_only, uint32_t frames)
{
    // CRASH.LOG CONTEXT: the game is named before open, scan and save setup,
    // and cleared on return (a later fault must not name this game). A long
    // path keeps its tail (the file name).
    size_t n = strlen(path);
    snprintf(crash_rom, sizeof(crash_rom), "%s", n >= sizeof(crash_rom) ? path + n - (sizeof(crash_rom) - 1) : path);
    net_set_quiet(true);
    run_gba_inner(path, examine_only, frames);
    net_set_quiet(false);
    { extern void sd_note(void); sd_note(); }           // T210
    crash_rom[0] = 0;
    crash_stage = "menu";                               // a later fault is not "gba_run" (DSi test 2026-12-20)
}

// Autorun AFTERRUN REBOOT (test benches): after a GBAPROBE run the logs are
// on the SD (gba_run_probe ends the deferred log); then restart instead of
// net_resume. The ARM7 stopped three times on 2026-11-30 (red bottom screen)
// in the radio rejoin right after a run (BOOT.LOG: resumed, retry, then
// nothing), the "join during SD access" freeze class; a fresh boot joins on
// the tested path. autorun.txt is deleted when read: no second run.
static bool afterrun_reboot;

// Autorun BATCH <frames> <list>: library test, one ROM per boot. The list
// (one SD path per line) is read at index /OpenDSi/batch.pos; the index is
// advanced BEFORE the run, so a ROM that hangs (watchdog restart) is skipped
// and has no result line. Each run appends one line to logs/batch.tsv:
// index, state_crc, frames, avg fps x10, slowest 60-frame window x10,
// stop reason, stop pc, page misses, path. autorun.txt is written again
// before the run (the next boot goes on). Stop: the Mac pushes
// /OpenDSi/batch.stop in the 4 s window after the Wi-Fi join.
#define BATCH_POS ODSI_DIR "/batch.pos"
#define BATCH_OUT ODSI_DIR "/logs/batch.tsv"
static int batch_idx = -1;
static bool batch_loop;                 // BATCH1: all ROMs in one boot
static char (*autorun_lines)[256];
static int autorun_n;
static bool pcwin_auto;                                  // PCWIN AUTO (autorun)
static bool shots_auto;                  // autorun SHOTS AUTO
static bool batch_play;                  // autorun BATCHPLAY ON: batch items run in play mode, saves off (start test as the owner plays)
static void batch_result(const char *path, const gba_run_result_t *r)
{
    FILE *f = fopen(BATCH_OUT, "a");
    if (!f) return;
    // profile columns (per mille of the DSi samples): phases interp/native/xl/transl/halt/sync/frame/sd/other,
    // PC regions itcm (C hot path + stubs) / arena (translated) / main RAM (C) / other
    extern u32 gbav_phase_hist[16], gbav_pc_itcm[64], gbav_pc_arena, gbav_pc_main, gbav_pc_other;
    u32 *h = gbav_phase_hist, pt = 0, it = 0;
    for (int i = 0; i < 9; i++) pt += h[i];
    for (int i = 0; i < 64; i++) it += gbav_pc_itcm[i];
    u32 ct = it + gbav_pc_arena + gbav_pc_main + gbav_pc_other;
    if (!pt) pt = 1;
    if (!ct) ct = 1;
    fprintf(f, "%d\t%08lx\t%lu\t%lu\t%lu\t%s\t%08lx\t%lu\t%s\t%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\t%lu,%lu,%lu,%lu\t%lu\t%lu\t%lu", batch_idx, (unsigned long)r->state_crc,
            (unsigned long)r->frames, (unsigned long)r->fps_x10, (unsigned long)r->min_fps_x10, r->reason,
            (unsigned long)r->stop_pc, (unsigned long)r->page_misses, path,
            (unsigned long)(h[1] * 1000 / pt), (unsigned long)(h[2] * 1000 / pt), (unsigned long)(h[3] * 1000 / pt),
            (unsigned long)(h[4] * 1000 / pt), (unsigned long)(h[5] * 1000 / pt), (unsigned long)(h[6] * 1000 / pt),
            (unsigned long)(h[7] * 1000 / pt), (unsigned long)(h[8] * 1000 / pt), (unsigned long)(h[0] * 1000 / pt),
            (unsigned long)(it * 1000 / ct), (unsigned long)(gbav_pc_arena * 1000 / ct),
            (unsigned long)(gbav_pc_main * 1000 / ct), (unsigned long)(gbav_pc_other * 1000 / ct),
            (unsigned long)r->fast, (unsigned long)r->cpu_x10, (unsigned long)r->over);
    // columns 15-18 (v148e): frame work time histogram, max %, stall reasons (fast mode), DTCM stack bytes used;
    // 19-22 (v148f): sampler: DMA nesting histogram (0, 1, 2, >=3), deepest sp seen, its pc, its in_dma
    // 23-24 (v148j): wanted CPU share x10 (governor; cpu_x10 = share given), mean work time % of a DSi frame
    const uint32_t *fh = r->ft_hist, *w = r->why;
    extern u32 gbav_dma_hist[4], gbav_sp_min, gbav_sp_min_pc, gbav_sp_min_dma;
    fprintf(f, "\t%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\t%lu\t%lu,%lu,%lu,%lu,%lu,%lu,%lu\t%lu\t%lu,%lu,%lu,%lu\t%08lx\t%08lx\t%lu",
            (unsigned long)fh[0], (unsigned long)fh[1], (unsigned long)fh[2], (unsigned long)fh[3], (unsigned long)fh[4],
            (unsigned long)fh[5], (unsigned long)fh[6], (unsigned long)fh[7], (unsigned long)fh[8], (unsigned long)r->ft_max,
            (unsigned long)w[0], (unsigned long)w[1], (unsigned long)w[2], (unsigned long)w[3], (unsigned long)w[4], (unsigned long)w[5], (unsigned long)w[6], (unsigned long)r->stack_used,
            (unsigned long)gbav_dma_hist[0], (unsigned long)gbav_dma_hist[1], (unsigned long)gbav_dma_hist[2], (unsigned long)gbav_dma_hist[3],
            (unsigned long)gbav_sp_min, (unsigned long)gbav_sp_min_pc, (unsigned long)gbav_sp_min_dma);
    fprintf(f, "\t%lu\t%lu\n", (unsigned long)r->want_x10, (unsigned long)r->busy_pct);
    fclose(f);
    if (shots_auto) {                                   // the last GBA frame is still on the top screen;
        // after the row (v148m): a hang in the shot's SD write (v148k JP3: b035.bmp 0 bytes,
        // no CRASH.LOG line) no longer loses the measured row
        char sp[48];
        mkdir(ODSI_DIR "/shots", 0777);
        snprintf(sp, sizeof(sp), ODSI_DIR "/shots/b%03d.bmp", batch_idx);
        bool gbav_shot(const char *path), gbav_shot_put(const char *path);
        if (!gbav_shot_put(sp)) gbav_shot(sp);          // the frame grabbed at the run end (per-line DMA on), else now
    }
#ifndef ODSI_NOPCS
    // Full PC histograms per ROM (batchpcs.txt; src/tools/profagg.py splits them
    // by the symbols of the build's .elf): the same tags as the TRAP.LOG lines.
    f = fopen(ODSI_DIR "/logs/batchpcs.txt", "a");
    if (!f) return;
    extern u32 gbav_pc_mr[1536], gbav_pc_nw[256], gbav_pc_fine[512], gbav_pc_tier, jita_stub_lo, jita_stub_hi;
    extern u32 gba_heap_info[12], *jita_arena_lo;
    fprintf(f, "## %d %s\nGBA_STUBS itcm_stubs=%08lx-%08lx\nGBA_HEAP ewram=%08lx vram=%08lx arena=%08lx cache=%08lx slots=%lu free_above=%lu ring=%08lx psg=%08lx runstack=%08lx slotpage=%08lx dtcm_room=%lu stackpath=%lu\nGBA_PHASES_RAW", batch_idx, path,
            (unsigned long)jita_stub_lo, (unsigned long)jita_stub_hi,
            (unsigned long)gba_heap_info[0], (unsigned long)gba_heap_info[1], (unsigned long)(uintptr_t)jita_arena_lo,
            (unsigned long)gba_heap_info[3], (unsigned long)gba_heap_info[4], (unsigned long)gba_heap_info[5],
            (unsigned long)gba_heap_info[6], (unsigned long)gba_heap_info[7], (unsigned long)gba_heap_info[8], (unsigned long)gba_heap_info[9],
            (unsigned long)gba_heap_info[10], (unsigned long)gba_heap_info[11]);
    for (int i = 0; i < 9; i++) fprintf(f, " %lu", (unsigned long)h[i]);
    fprintf(f, "\nGBA_PCS itcm=%lu arena=%lu mainram=%lu other=%lu tier=%lu\nGBA_PCS_FINE", (unsigned long)it,
            (unsigned long)gbav_pc_arena, (unsigned long)gbav_pc_main, (unsigned long)gbav_pc_other, (unsigned long)gbav_pc_tier);
    for (int i = 0; i < 512; i++) if (gbav_pc_fine[i]) fprintf(f, " %04x:%lu", i << 6, (unsigned long)gbav_pc_fine[i]);
    fprintf(f, "\nGBA_PCS_MR256");
    for (int i = 0; i < 1536; i++) if (gbav_pc_mr[i]) fprintf(f, " %05x:%lu", i << 8, (unsigned long)gbav_pc_mr[i]);
    fprintf(f, "\nGBA_PCS_NW256");
    for (int i = 0; i < 256; i++) if (gbav_pc_nw[i]) fprintf(f, " %04x:%lu", i << 8, (unsigned long)gbav_pc_nw[i]);
    fprintf(f, "\n");
    {   // v132: IRQs and outer-loop passes per frame
        extern u32 gba_irq_count, gba_dbg_breaks;
        u32 fr = r->frames ? r->frames : 1;
        fprintf(f, "GBA_RATES irqs_pf=%lu passes_pf=%lu\n", (unsigned long)(gba_irq_count / fr), (unsigned long)(gba_dbg_breaks / fr));
#ifdef ODSI_DEV
        { extern void jita_rates(void *fp, int reset); jita_rates(f, 0); }   // dispatcher counters (measure window)
#endif
    }
#ifdef ODSI_IPROF
    {   // IPROF lo hi in a batch: interpreted instructions per ROM (top pcs, causes)
        extern u32 gba_iprof_res[24][2], gba_iprof_res_n, gba_iprof_res_cls[3];
        fprintf(f, "GBA_IPROF_CLS after_break=%lu after_native=%lu other=%lu\nGBA_IPROF", (unsigned long)gba_iprof_res_cls[0],
                (unsigned long)gba_iprof_res_cls[1], (unsigned long)gba_iprof_res_cls[2]);
        for (u32 i = 0; i < gba_iprof_res_n; i++) fprintf(f, " %08lx:%lu", (unsigned long)gba_iprof_res[i][0], (unsigned long)gba_iprof_res[i][1]);
        fprintf(f, "\n");
        gba_iprof_res_n = 0; gba_iprof_res_cls[0] = gba_iprof_res_cls[1] = gba_iprof_res_cls[2] = 0;
    }
#endif
    fclose(f);
#endif
}
static void afterrun_restart(bool ok);
static void batch_step(uint32_t frames, const char *list)
{
    for (uint32_t t = tm_ms(); tm_ms() - t < 4000;) {    // stop window: the Mac may push batch.stop
        cothread_yield_irq(IRQ_VBLANK);
        net_poll();
        crash_main_beat++;
    }
    struct stat st;
    if (stat(ODSI_DIR "/batch.stop", &st) == 0) {
        remove(ODSI_DIR "/batch.stop");
        BOOTLOG("BATCH_STOP", "by=batch.stop");
        return;
    }
    int pos = 0;
    FILE *f = fopen(BATCH_POS, "r");
    if (f) { if (fscanf(f, "%d", &pos) != 1) pos = 0; fclose(f); }
    char path[256] = "";
    FILE *l = fopen(list, "r");
    if (!l) { BOOTLOG("BATCH_DONE", "err=no_list list=%s", list); return; }
    for (int i = 0; i <= pos && fgets(path, sizeof(path), l); i++)
        if (i == pos) goto found;
    fclose(l);
    remove(BATCH_POS);
    BOOTLOG("BATCH_DONE", "count=%d", pos);
    return;
found:
    fclose(l);
    for (size_t k = strlen(path); k && (path[k - 1] == '\n' || path[k - 1] == '\r');) path[--k] = 0;
    f = fopen(BATCH_POS, "w");
    if (f) { fprintf(f, "%d\n", pos + 1); fclose(f); }
    f = fopen(ODSI_DIR "/autorun.txt", "w");                 // the next boot goes on with the next ROM
    if (f) { for (int k = 0; k < autorun_n; k++) fprintf(f, "%s\n", autorun_lines[k]); fclose(f); }
    BOOTLOG("BATCH_ITEM", "idx=%d path=%s", pos, path);
    tm_flush();
    batch_idx = pos;
    afterrun_reboot = true;
    run_gba(path, false, frames);
    afterrun_restart(false);                                 // header check failed etc.: next ROM
}

// Autorun BATCH1 <frames> <list>: the library test in ONE boot (BATCH: one
// ROM per boot, ~60 s of reboot, Wi-Fi join and file checks per ROM). A list
// line: "path" or "path<TAB>savestate<TAB>end frame" (the run loads the state,
// measures from its frame to the end frame). The radio stays off from the
// first run to the end (a rejoin right after a run froze the ARM7 before);
// then one reboot: the Mac pulls logs/batch.tsv. batch.pos advances before
// each run and autorun.txt keeps this line: after a hang (watchdog restart)
// the batch goes on with the next ROM.
// A ROM that crashed or hung (watchdog reboot) gets a result row too:
// batch.cur holds its index, path and the CRASH.LOG size before the run; on
// the next boot the crash lines written after that offset give kind and pc
// (reason crash_<KIND>, or crash_nolog when the crash left no line).
#define BATCH_CUR ODSI_DIR "/batch.cur"
GBA_COLD static void batch_crash_row(void)
{
    FILE *f = fopen(BATCH_CUR, "r");
    if (!f) return;
    int idx = -1; long off = 0; char path[512] = "";
    if (fscanf(f, "%d %ld ", &idx, &off) != 2) idx = -1;
    if (!fgets(path, sizeof(path), f)) path[0] = 0;
    fclose(f);
    remove(BATCH_CUR);
    for (size_t k = strlen(path); k && (path[k - 1] == '\n' || path[k - 1] == '\r');) path[--k] = 0;
    if (idx < 0) return;
    char kind[24] = "nolog", ln[512], extra[160] = "";
    unsigned long pc = 0;
    f = fopen(LOG_CRASH, "r");
    if (f) {
        fseek(f, off, SEEK_SET);
        while (fgets(ln, sizeof(ln), f)) {
            char *e = strstr(ln, " EXCEPTION "), *h = strstr(ln, " HANG cpu=ARM9"), *g = strstr(ln, " GBA_HANG ");
            if (e) { char *k = strstr(e, "kind="), *p = strstr(e, " pc=");
                     if (k) sscanf(k + 5, "%23[A-Z_0-9]", kind); if (p) pc = strtoul(p + 4, NULL, 16); }
            else if (h) { snprintf(kind, sizeof(kind), "HANG"); char *p = strstr(h, " pc="); if (p) pc = strtoul(p + 4, NULL, 16); }
            if (g) { snprintf(extra, sizeof(extra), "%.150s", g + 10); for (char *c = extra; *c; c++) if (*c == '\t' || *c == '\n') *c = ' '; }
        }
        fclose(f);
    }
    BOOTLOG("BATCH_CRASH_ROW", "idx=%d kind=%s pc=%08lx path=%s %s", idx, kind, pc, path, extra);
    f = fopen(BATCH_OUT, "a");
    if (!f) return;
    // same columns as batch_result: no crc, no frames, profile columns empty
    fprintf(f, "%d\t00000000\t0\t0\t0\tcrash_%s\t%08lx\t0\t%s\t0,0,0,0,0,0,0,0,0\t0,0,0,0\t%d\t0\t0\t0,0,0,0,0,0,0,0,0\t0\t0,0,0,0,0,0,0\t0\t0,0,0,0\t00000000\t00000000\t0\t0\t0\n",
            idx, kind, pc, path, 0);
    fclose(f);
}

GBA_COLD static void batch_all(uint32_t frames, const char *list)
{
    batch_loop = true;
    FILE *f = fopen(ODSI_DIR "/autorun.txt", "w");          // a restart goes on with this batch
    if (f) { for (int k = 0; k < autorun_n; k++) fprintf(f, "%s\n", autorun_lines[k]); fclose(f); }
    batch_crash_row();                                        // the ROM before a watchdog reboot
    for (;;) {
        int pos = 0;
        f = fopen(BATCH_POS, "r");
        if (f) { if (fscanf(f, "%d", &pos) != 1) pos = 0; fclose(f); }
        char line[512] = "";
        FILE *l = fopen(list, "r");
        bool found = false;
        for (int i = 0; l && i <= pos && fgets(line, sizeof(line), l); i++) if (i == pos) found = true;
        if (l) fclose(l);
        if (!found) break;
        for (size_t k = strlen(line); k && (line[k - 1] == '\n' || line[k - 1] == '\r');) line[--k] = 0;
        f = fopen(BATCH_POS, "w");
        if (f) { fprintf(f, "%d\n", pos + 1); fclose(f); }
        char *st = strchr(line, '\t'), *ef = NULL, *ks = NULL;
        char *ms = NULL;                                        // 5th field: this ROM's MEASURE frame
        if (st) { *st++ = 0; ef = strchr(st, '\t'); if (ef) { *ef++ = 0; ks = strchr(ef, '\t'); if (ks) { *ks++ = 0; ms = strchr(ks, '\t'); if (ms) *ms++ = 0; } } }
        static uint32_t mdef; static bool mdef_set;
        if (!mdef_set) { mdef = gba_measure_from; mdef_set = true; }
        if (ms) batch_play = strchr(ms, 'P') != NULL;           // T329: "1200P": this item in play mode (native speed)
        gba_measure_from = ms && *ms ? (uint32_t)atoi(ms) : mdef;
#ifdef ODSI_IPROF
        { extern uint32_t gba_iprof_auto; if (gba_iprof_auto) { gba_iprof_lo = gba_measure_from; gba_iprof_hi = ef ? (uint32_t)atoi(ef) : frames; } }   // IPROF AUTO: this ROM's window
#endif
        static char kbuf[256];                                  // 4th field: this ROM's key script (else autorun KEYS)
        static const char *kdef; static bool kdef_set;
        if (!kdef_set) { kdef = gba_key_script; kdef_set = true; }
        if (ks && *ks) { snprintf(kbuf, sizeof(kbuf), "%s", ks); gba_key_script = kbuf; } else gba_key_script = kdef;
        snprintf(gba_state_file, sizeof(gba_state_file), "%s", st ? st : "");
        uint32_t end = ef ? (uint32_t)atoi(ef) : frames;
        if (pcwin_auto) { extern uint32_t gbav_pc_lo, gbav_pc_hi; gbav_pc_lo = gba_measure_from; gbav_pc_hi = end; }   // PCWIN AUTO: profile this ROM's measure window
        BOOTLOG("BATCH_ITEM", "idx=%d path=%s state=%s end=%lu", pos, line, gba_state_file, (unsigned long)end);
        tm_flush();
        batch_idx = pos;
        {   // crash row marker (batch_crash_row): index, CRASH.LOG size, path
            struct stat cs; long coff = stat(LOG_CRASH, &cs) == 0 ? (long)cs.st_size : 0;
            f = fopen(BATCH_CUR, "w");
            if (f) { fprintf(f, "%d %ld %s\n", pos, coff, line); fclose(f); }
        }
        run_gba(line, false, end);
        remove(BATCH_CUR);
        gba_state_file[0] = 0;
    }
    remove(BATCH_POS);
    remove(ODSI_DIR "/autorun.txt");                          // done: the next boot is a normal one
    BOOTLOG("BATCH_DONE", "one_boot=1");
    batch_loop = false;
    afterrun_restart(true);                                   // fresh boot: Wi-Fi join, the Mac pulls the results
}

static void afterrun_restart(bool ok)
{
    BOOTLOG("AFTERRUN", "reboot ok=%d", ok);
    tm_flush();
    ui_restart_self();
    for (int i = 0; i < 4; i++) {
        systemReboot();
        for (uint32_t t = tm_ms(); tm_ms() - t < 5000;) {
            crash_main_beat++;
            swiWaitForVBlank();
        }
        BOOTLOG("AFTERRUN", "reboot_retry try=%d", i + 1);
        tm_flush();
    }
    while (1)
        swiWaitForVBlank();
}
extern const char dw_s[5][32];   // T277
__attribute__((noinline, long_call, section(".twl.text"))) static bool gba_fits(u32 size, gba_run_result_t *r)
{
    if (size <= 32u << 20) return true;
    memcpy(r->reason, dw_s[4], 32); return false;
}

static void run_gba_inner(const char *path, bool examine_only, uint32_t frames)
{
    set_msg("Examine the GBA file. Wait.");
    draw_top();
    static gba_result_t g;                              // v148s: static, not on the DTCM stack (the run needs >= 3 KB DTCM room)
    // Radio off before the analysis reads the SD card: a DSi stop (2026-11-28
    // 19:53) froze after GBA_ANALYSIS_DONE with the radio still on.
    if (!examine_only && play_wifi_off) net_pause();
    gba_analyze(path, &g);
    if (examine_only) {
        net_resume();
        snprintf(message, sizeof(message),
                 "GBA %.4s %luKB save=%s\nRAM fit=%s\nCore run: not started\n%s",
                 g.code, (unsigned long)(g.size / 1024), g.save_type,
                 g.rom_fits ? "yes" : "no (paging)",
                 "Push A to run the core.");
        return;
    }
    int st = g.save_found ? gba_save_type_from_tag(g.save_tag) : GBA_SAVE_NONE;
    gba_cart_rtc = g.rtc;
    static gba_run_result_t r;                          // v148s: static (DTCM room, see g)
    memset(&r, 0, sizeof r);
    bool ok;
    if (frames) {                                       // test run (autorun GBAPROBE)
        set_msg("Run the GBA core. Push B to stop.");
        draw_top();
        if (play_wifi_off) net_pause();                 // no Wi-Fi next to SD reads (ARM7 freeze class)
        if (batch_play) {                               // BATCHPLAY ON: play mode (pacing, sound, DSi clock), never a save write
            bool ns = gba_no_save;
            gba_no_save = true;
            ok = gba_play(path, st, frames, &r);
            gba_no_save = ns;
        } else
            ok = gba_run_probe(path, frames, st, &r);
        if (batch_idx >= 0) batch_result(path, &r);
        if (batch_loop) return;                         // BATCH1: radio stays off, next ROM in this boot
        if (afterrun_reboot) afterrun_restart(ok);      // test runs: restart, no radio rejoin (does not return)
        net_resume();
    } else {                                            // play
        set_msg("Exit: hold L+R+START+SELECT.");
        draw_top();
        if (play_wifi_off) net_pause();
        ok = gba_fits(g.size, &r) && gba_play(path, st, play_frames, &r);   // T277
        // The save and the logs are on the SD now (run_common: save_flush,
        // tm_defer). With the radio off during the game, restart instead of the
        // radio rejoin (the ARM7 stops seen 2026-11-30 came in that rejoin).
        if (!ok && ui_run) ui_error(strcmp(r.reason, "save_write_failed") ? "The game stopped" : "Your progress was not saved",
                                    strcmp(r.reason, "save_write_failed") ? "OpenDSi cannot run this game." : "The SD card is full or damaged.", r.reason);
        if (play_wifi_off) afterrun_restart(ok);
        net_resume();
    }
    video_init();
    snprintf(message, sizeof(message),
             "GBA %.4s core run: %s\nFrames %lu in %lu ms\nSpeed %lu.%lu fps (GBA: 59.7)\nStop: %s",
             g.code, ok ? "OK" : "STOP", (unsigned long)r.frames, (unsigned long)r.real_ms,
             (unsigned long)(r.fps_x10 / 10), (unsigned long)(r.fps_x10 % 10), r.reason);
}

static void run_file(const char *path, bool examine_only)
{
    if (has_ext(path, ".gba")) {
        run_gba(path, examine_only, 0);                 // 0 = play
        return;
    }
    nds_result_t r;
    struct stat lst;
    if (!examine_only && !launch_from_file && launch_path_ok(path) && nds_heap_blocks_stage()) {
        // A GBA game used the memory that the NDS stage needs (2026-12-20,
        // Astra #659): restart and start the NDS before the menu and Wi-Fi.
        // Only if no request file exists (ENOENT; any other stat error: no write).
        errno = 0;
        bool none = stat(ODSI_LAUNCH, &lst) != 0 && errno == ENOENT;
        bool ok = false;
        if (none) {
            FILE *lf = fopen(ODSI_LAUNCH, "w");
            ok = lf && fprintf(lf, "%s\n%s\nEND\n", ODSI_LAUNCH_TAG, path) > 0;
            if (lf) ok = fclose(lf) == 0 && ok;
        }
        BOOTLOG("NDS_RELAUNCH", "path=%s none=%d write_ok=%d", path, none, ok);
        if (ok) {
            set_msg("Restart to start the game. Wait.");
            draw_top();
            afterrun_restart(true);                   // does not return
        }
    }
    set_msg(examine_only ? "Examine the file. Wait." : "Load the file. Wait.");
    draw_top();
    bool ok = nds_boot(path, examine_only, &r);
    if (examine_only && ok) {
        snprintf(message, sizeof(message),
                 "%.4s unit=%02x %s\nRead %lu KB in %lu ms.\nThe file is ready to start.",
                 r.gamecode, r.unitcode, r.retail ? "retail" : "homebrew",
                 (unsigned long)(r.bytes / 1024), (unsigned long)r.stage_ms);
        if (r.retail)
            strncat(message, "\nRetail: no card patch.", sizeof(message) - strlen(message) - 1);
    } else {
        snprintf(message, sizeof(message), "Start failed.\nStage: %s\nCause: %s",
                 r.stage, r.reason);
    }
}

__attribute__((noinline, long_call, section(".twl.text"))) static void start_error(const char *c)
{
    bool dw = c && !strcmp(c + 7, dw_s[0]);
    ui_error(dw ? dw_s[1] : "The game did not start", dw ? dw_s[2] : "The file can be damaged.", !c ? "unknown" : strncmp(c + 7, dw_s[3], 21) ? c + 7 : dw_s[3]);   // the long text does not fit in the box
}
static void net_run_request(const char *path)
{
    // Called from the net handler. Run after the handler returns.
    snprintf(pending_run, sizeof(pending_run), "%s", path);
}

static void tools_menu(void)
{
    static const char *items[] = {
        "Capture screen state",
        "Test: ARM9 undefined instr.",
        "Test: ARM9 data abort",
        "Test: ARM7 exception",
        "Test: main loop hang",
        "Close this menu",
    };
    const int n = sizeof(items) / sizeof(items[0]);
    int sel = 0;
    while (1) {
        consoleSelect(&bot);
        consoleClear();
        printf("Tools\n\n");
        for (int i = 0; i < n; i++)
            printf("%c %s\n", i == sel ? '>' : ' ', items[i]);
        printf("\nA: select   B: close\n");
        cothread_yield_irq(IRQ_VBLANK);   // lets the Wi-Fi thread run
        scanKeys();
        net_poll();
        crash_poll();
        int k = keysDown();
        if (k & KEY_UP) sel = (sel + n - 1) % n;
        if (k & KEY_DOWN) sel = (sel + 1) % n;
        if (k & KEY_B) return;
        if (k & KEY_A) {
            switch (sel) {
            case 0: tm_capture_screen_state("user"); set_msg("Screen state is in TRAP.LOG."); return;
            case 1: crash_test_arm9(0); break;
            case 2: crash_test_arm9(1); break;
            case 3: fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST);
                    set_msg("ARM7 test sent. See CRASH.LOG."); return;
            case 4: crash_test_hang(); break;
            default: return;
            }
        }
    }
}

// One-shot command file for tests: /OpenDSi/autorun.txt
// One command per line, run in order. The file is deleted first, so a crash
// or a RUN cannot repeat it on the next boot.
//   RUN <path> | EXAMINE <path> | CRASH <arm9undef|arm9abort|arm7|hang>
void bench_run(void);
void bench2_run(void);
void bench3_run(void);
void gba_core_bench(void);
void gba_jit_poc(void);
extern bool gba_jita_on;

static void volume_set(u32 pct, bool save);
// CP15 c1 bit 14 (ARM946E-S TRM 2.3: 1 = round-robin, 0 = pseudo-random replacement); returns c1 read back
static u32 boot_c1;                                      // CP15 c1 after the boot setting (BOOT.LOG CP15)
__attribute__((target("arm"), noinline)) static u32 cp15_c1_rr(u32 rr)
{
    u32 v; asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    v = rr ? v | (1u << 14) : v & ~(1u << 14);
    asm volatile("mcr p15, 0, %0, c1, c0, 0" :: "r"(v));
    asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
    return v;
}
static void autorun_one(const char *line)
{
    BOOTLOG("AUTORUN", "cmd=\"%s\"", line);
    message[0] = 0;                                     // v150a: a known knob that sets no message logged the last unknown line's error
    if (!strncmp(line, "RUN ", 4))
        run_file(line + 4, false);
    else if (!strncmp(line, "NDSTEST ", 8)) { extern uint32_t nds_test_frames; extern char nds_test_name[24]; char *e; nds_test_frames = strtoul(line + 8, &e, 10); while (*e == ' ') e++; snprintf(nds_test_name, 24, "%s", e); }   // DS card game: picture + restart after n frames, no save files
    else if (!strncmp(line, "EXAMINE ", 8))
        run_file(line + 8, true);
#ifdef ODSI_DEV
    else if (!strcmp(line, "BENCH"))
        bench_run();
    else if (!strcmp(line, "BENCH2"))
        bench2_run();
    else if (!strcmp(line, "BENCH3"))
        bench3_run();
    else if (!strcmp(line, "CORE_BENCH"))
        gba_core_bench();
    else if (!strcmp(line, "JIT_POC"))
        gba_jit_poc();
    else if (!strcmp(line, "WIFIOFF ON"))
        play_wifi_off = true;
    else if (!strcmp(line, "WIFIOFF OFF"))
        play_wifi_off = false;
    else if (!strcmp(line, "XLNOTIME")) {
        extern u32 gba_xlnotime;
        gba_xlnotime = 1;
    }
    else if (!strcmp(line, "XLM4AKEEP")) {               // A/B: MP2K checks stay on in runs without that mixer (old)
        extern u32 gba_xlm4akeep;
        gba_xlm4akeep = 1;
    }
    else if (!strcmp(line, "SPINIO8")) { extern u32 gba_spin_io8; gba_spin_io8 = 1; }   // A/B: I/O polls keep the old spin snapshot up to 8 passes (v124)
    else if (!strcmp(line, "SPINNOCLEAN")) { extern u32 gba_spin_noclean; gba_spin_noclean = 1; }   // A/B: v139 clean-pass rule off
    else if (!strcmp(line, "SPINNOVCNT")) { extern u32 gba_spin_novcnt; gba_spin_novcnt = 1; }   // A/B: VCOUNT compare loops use the general skip (before v137)
    else if (!strcmp(line, "SPINOLD8")) {                // A/B: spin skip re-detection after memory-only changes as before v86
        extern u32 gba_spin_old8;
        gba_spin_old8 = 1;
    }
    else if (!strcmp(line, "NOIRQHLE")) {                // A/B: the interpreter runs the BIOS IRQ stub (before v93)
        extern u32 gba_noirqhle;
        gba_noirqhle = 1;
    }
    else if (!strcmp(line, "XLNOLDPC")) {                // A/B: ARM LDR pc untranslated (before v95)
        extern u32 gba_xlnoldpc;
        gba_xlnoldpc = 1;
    }
    else if (!strcmp(line, "XLNOSTMPC")) {               // A/B: ARM STM with pc untranslated (before v107)
        extern u32 gba_xlnostmpc;
        gba_xlnostmpc = 1;
    }
    else if (!strcmp(line, "SPINNOVBL2")) {              // A/B: the adds/ands/cmp VBlank wait uses the general skip (before v111)
        extern u32 gba_spin_novbl2;
        gba_spin_novbl2 = 1;
    }
    else if (!strcmp(line, "XLNODPPC")) {                // A/B: add/sub pc, pc, #imm untranslated (before v112)
        extern u32 gba_xlnodppc;
        gba_xlnodppc = 1;
    }
    else if (!strcmp(line, "XLNOVCF")) {                 // A/B: VCOUNT loads through the full I/O helper (before v117)
        extern u32 gba_xlnovcf;
        gba_xlnovcf = 1;
    }
    else if (!strcmp(line, "XLNODPIPC")) {               // A/B: op pc, Rn, #imm untranslated (before v121)
        extern u32 gba_xlnodpipc;
        gba_xlnodpipc = 1;
    }
    else if (!strcmp(line, "XLNOVRNG")) {                // A/B: palette/VRAM/OAM range accesses miss (before v121)
        extern u32 gba_xlnovrng;
        gba_xlnovrng = 3;
    }
    else if (!strcmp(line, "XLNOSEQLINK")) { extern u32 gba_xlnoseqlink; gba_xlnoseqlink = 1; }   // A/B: sequential block ends not linked (v123)
    else if (!strcmp(line, "XLNOTRLINK")) { extern u32 gba_xlnotrlink; gba_xlnotrlink = 1; }   // A/B: Thumb RAM blocks not linked (v123)
    else if (!strcmp(line, "XLNOXLINK")) { extern u32 gba_xlnoxlink; gba_xlnoxlink = 1; }     // A/B: ARM<->Thumb BX exits not linked (v146b)
    else if (!strcmp(line, "XLNOFILL4")) { extern u32 gba_xlnofill4; gba_xlnofill4 = 1; }     // DEV A/B: no dtab fill after an ARM->Thumb link miss
    else if (!strcmp(line, "XLNOXGATE")) { extern u32 gba_xlnoxgate; gba_xlnoxgate = 1; }     // A/B: links without the v148u IRQ gate
    else if (!strcmp(line, "XLNOXLA")) { extern u32 gba_xlnoxla; gba_xlnoxla = 1; }           // A/B: Thumb->ARM link off
    else if (!strncmp(line, "XLTRACE ", 8)) { extern u32 gba_xltrace; gba_xltrace = (u32)strtoul(line + 8, NULL, 10); }   // DEV: native-call state trace from frame N
    else if (!strcmp(line, "XLXTALL")) { extern u32 gba_xlxtall; gba_xlxtall = 1; }           // A/B: dtab_x fill also with arena blocks (v149n: tier only)
    else if (!strcmp(line, "XLXCHK")) { extern u32 gba_xlxchk; gba_xlxchk = 1; }             // DEV: dtab_x entries vs blocks
    else if (!strcmp(line, "XLNOXLT")) { extern u32 gba_xlnoxlt; gba_xlnoxlt = 1; }           // A/B: ARM->Thumb link off
    else if (!strcmp(line, "XLNOVRNGL")) { extern u32 gba_xlnovrng; gba_xlnovrng = 1; }   // A/B: loads only
    else if (!strcmp(line, "XLNOVRNGS")) { extern u32 gba_xlnovrng; gba_xlnovrng = 2; }   // A/B: stores only
    else if (!strcmp(line, "XLNOVBLA")) {                // A/B: the ARM VBlank wait form native, no ARM VBlank skip (before T62)
        extern u32 gba_xlnovbla, gba_spin_novbla;
        gba_xlnovbla = gba_spin_novbla = 1;
    }
    else if (!strcmp(line, "XLNOIDLE")) {                // A/B: the Thumb idle counter form native, no idle skip (before T66)
        extern u32 gba_xlnoidle, gba_spin_noidle;
        gba_xlnoidle = gba_spin_noidle = 1;
    }
    else if (!strcmp(line, "XLNOAREGC")) {               // A/B: ARM polling loops with a register compare interpreted (v110-v112)
        extern u32 gba_xlnoaregc;
        gba_xlnoaregc = 1;
    }
    else if (!strcmp(line, "XLAPOLLIO")) {               // A/B: ARM I/O polling loops interpreted too (v110-v113)
        extern u32 gba_xlapollio;
        gba_xlapollio = 1;
    }
    else if (!strcmp(line, "XLNOAPOLL")) {               // A/B: short ARM polling loops translated (before v110)
        extern u32 gba_xlnoapoll;
        gba_xlnoapoll = 1;
    }
    else if (!strcmp(line, "XLNOSAVEST")) {              // A/B: 8-bit 0x0E stores through the C I/O helper (before v108)
        extern u32 gba_xlnosavest;
        gba_xlnosavest = 1;
    }
    else if (!strcmp(line, "XLNOVID")) {                 // A/B: palette/VRAM/OAM through the C I/O helper (before v106)
        extern u32 gba_xlnovid;
        gba_xlnovid = 1;
    }
    else if (!strcmp(line, "XLNOVIMM")) {                // A/B: patched immediates count as code changes (before v142)
        extern u32 gba_xlnovimm;
        gba_xlnovimm = 1;
    }
    else if (!strcmp(line, "XLNODISPS")) { extern u32 gba_xlnodisps; gba_xlnodisps = 1; }     // A/B: DISPCNT stores leave native code (v148v)
    else if (!strcmp(line, "XLNOM4N")) { extern u32 gba_xlnom4n; gba_xlnom4n = 1; }       // A/B: no inline first-word filter before m4a_try (v149h)
    else if (!strcmp(line, "XLNOIRQFAST")) { extern u32 gba_noirqfast; gba_noirqfast = 1; }   // A/B: IRQ stub entry/return step by step (before v149i)
    else if (!strcmp(line, "M4ANOCACHE")) { extern u32 gba_m4a_nocache; gba_m4a_nocache = 1; }   // A/B: no non-loop memory in gba_m4a_at (v149h)
    else if (!strcmp(line, "XLNOSLOTC")) { extern u32 gba_xlnoslotc; gba_xlnoslotc = 1; }   // A/B: slots_evict reads every slot (before v149l)
    else if (!strcmp(line, "XLNODMAWR")) { extern u32 gba_xlnodmawr; gba_xlnodmawr = 1; }     // A/B: native DMA starts into video only (v149f)
    else if (!strcmp(line, "XLNOIRQF")) { extern u32 gba_xlnoirqf; gba_xlnoirqf = 1; }       // A/B: IE/IF/IME through the C helper (v149e)
    else if (!strcmp(line, "XLNOIRQD")) { extern u32 gba_xlnoirqd; gba_xlnoirqd = 1; }       // A/B: IE/IF/IME stores through gba_write16 (v148v)
    else if (!strcmp(line, "XLNODMALD")) { extern u32 gba_xlnodmald; gba_xlnodmald = 1; }     // A/B: DMA control loads leave native code (v148v)
    else if (!strcmp(line, "XLNODMAX")) { extern u32 gba_xlnodmax; gba_xlnodmax = 1; }       // A/B: immediate DMA starts leave native code (v146c)
    else if (!strcmp(line, "XLDTOLD")) { extern u32 gba_xldtold; gba_xldtold = 1; }   // A/B: dtab index before v151k
    else if (!strcmp(line, "XLMSROLD")) { extern u32 gba_xlmsrold; gba_xlmsrold = 1; }   // A/B: MSR CPSR always leaves tagged (before v151p)
    else if (!strcmp(line, "XLDMAGOOLD")) { extern u32 gba_xldmago_old; gba_xldmago_old = 1; }   // A/B: T79 off (the old route)
    else if (!strcmp(line, "XLDMAARMOLD")) { extern u32 gba_xldmaarm_old; gba_xldmaarm_old = 1; }   // A/B: before v151t
    else if (!strcmp(line, "XLIRQRETOLD")) { extern u32 gba_xlirqret_old; gba_xlirqret_old = 1; }   // A/B: before v151u
    else if (!strcmp(line, "XLSWIOLD")) { extern u32 gba_xlswiold; gba_xlswiold = 1; }   // A/B: before v153a
    else if (!strcmp(line, "EVDMAOLD")) { extern u32 gba_evdma_old; gba_evdma_old = 1; }   // A/B: before v151r
    else if (!strcmp(line, "XLEVOLD")) { extern u32 gba_xlevold; gba_xlevold = 1; }   // A/B: ring chunks without the straddling-block fix (before v151j)
    else if (!strcmp(line, "CASCOLD")) { extern u32 gba_casc_old; gba_casc_old = 1; }   // A/B: before v151i
    else if (!strcmp(line, "TMIEOLD")) { extern u32 gba_tmie_old; gba_tmie_old = 1; }   // A/B: timer IRQ overflows are events without IE (before v151g)
    else if (!strcmp(line, "XLNOCART")) {                // A/B: Game Pak WS1/WS2 loads leave native code (before v151b)
#ifdef ODSI_DEV
        extern u32 gba_xlnocart;
        gba_xlnocart = 1;
#endif
    }
    else if (!strcmp(line, "XLNOHIGH")) {                // A/B: loads above 0x0FFFFFFF leave native code (before v140)
#ifdef ODSI_DEV
        extern u32 gba_xlnohigh;
        gba_xlnohigh = 1;
#endif
    }
    else if (!strcmp(line, "XLNOOPEN")) {                // A/B: wide SRAM / BIOS / unmapped loads leave native code (before v105)
        extern u32 gba_xlnoopen;
        gba_xlnoopen = 1;
    }
    else if (!strcmp(line, "XLNOBUSPC")) {               // A/B: native slow reads do not set bus_pc (before v103)
        extern u32 gba_xlnobuspc;
        gba_xlnobuspc = 1;
    }
    else if (!strcmp(line, "XLNOLDMPC")) {               // A/B: ARM LDM with pc untranslated (before v102)
        extern u32 gba_xlnoldmpc;
        gba_xlnoldmpc = 1;
    }
    else if (!strcmp(line, "XLNOBXPC")) {                // A/B: Thumb BX pc untranslated (before v94)
        extern u32 gba_xlnobxpc;
        gba_xlnobxpc = 1;
    }
    else if (!strcmp(line, "XLBADKEEP")) {               // A/B: refusals of RAM code are permanent (before v92)
        extern u32 gba_xlbadkeep;
        gba_xlbadkeep = 1;
    }
    else if (!strcmp(line, "XLNOHAS")) {                 // A/B: jit_resume only at tagged pcs (before T24c)
        extern u32 gba_xlnohas;
        gba_xlnohas = 1;
    }
    else if (!strcmp(line, "XLNOAPC")) {                 // A/B: add pc, pc, Rm targets counted as other targets (before T14)
        extern u32 gba_xlnoapc;
        gba_xlnoapc = 1;
    }
    else if (!strcmp(line, "XLNODYNA")) {                // A/B: ARM dynamic exits always return to xlate_enter (before v100)
        extern u32 gba_xlnodyna;
        gba_xlnodyna = 1;
    }
    else if (!strcmp(line, "XLNOCABX")) {                // A/B: conditional ARM BX / MOV pc untranslated (before v91)
        extern u32 gba_xlnocabx;
        gba_xlnocabx = 1;
    }
    else if (!strcmp(line, "XLMISSRETRY")) {             // A/B: block entry at a missed instruction (before v90)
        extern u32 gba_xlmissretry;
        gba_xlmissretry = 1;
    }
    else if (!strcmp(line, "XLNOBLSUF")) {               // A/B: lone BL low half untranslated (before v89)
        extern u32 gba_xlnoblsuf;
        gba_xlnoblsuf = 1;
    }
    else if (!strcmp(line, "XLNOROMLDM")) {              // A/B: range loads from ROM miss (before v88)
        extern u32 gba_xlnoromldm;
        gba_xlnoromldm = 1;
    }
    else if (!strcmp(line, "XLNOINPP")) {                // A/B: SP PUSH/POP in ROM blocks call the range stub (before M2c)
        extern u32 gba_xlnoinpp;
        gba_xlnoinpp = 1;
    }
    else if (!strcmp(line, "XLNOKIO")) {                 // A/B: KEYINPUT loads through the C I/O helper (before M2b)
        extern u32 gba_xlnokio;
        gba_xlnokio = 1;
    }
    else if (!strcmp(line, "XLNOROMARM")) {              // A/B: ARM code in ROM stays interpreted (before M1)
        extern u32 gba_xlnoromarm;
        gba_xlnoromarm = 1;
    }
    else if (!strcmp(line, "XLNOASTATE")) {              // A/B: ARM BX / MOV pc / MSR CPSR and Thumb BX to ARM leave native code (old)
        extern u32 gba_xlnoastate;
        gba_xlnoastate = 1;
    }
    else if (!strcmp(line, "XLNOCONDM")) {               // A/B: conditional ARM LDM/STM leave native code (old)
        extern u32 gba_xlnocondm;
        gba_xlnocondm = 1;
    }
    else if (!strcmp(line, "XLNOMSRS")) {                // A/B: MSR SPSR leaves native code (old)
        extern u32 gba_xlnomsrs;
        gba_xlnomsrs = 1;
    }
    else if (!strcmp(line, "XLNOALINK")) {               // A/B: ARM RAM blocks are not linked (old)
        extern u32 gba_xlnoalink;
        gba_xlnoalink = 1;
    }
    else if (!strcmp(line, "XLNOLOOPSTOP")) {            // A/B: ARM RAM store loops do not end the block (old)
        extern u32 gba_xlnoloopstop;
        gba_xlnoloopstop = 1;
    }
    else if (!strcmp(line, "XLNOSELFC")) {               // A/B: self-updating registers are not loop counters (old)
        extern u32 gba_xlnoselfc;
        gba_xlnoselfc = 1;
    }
    else if (!strcmp(line, "XLNOMOVPC")) {               // A/B: Thumb MOV/ADD pc, Rm leave native code (old)
        extern u32 gba_xlnomovpc;
        gba_xlnomovpc = 1;
    }
    else if (!strcmp(line, "XLNOFWDSTOP")) {             // A/B: old scan rule past unconditional forward branches
        extern u32 gba_xlnofwdstop;
        gba_xlnofwdstop = 1;
    }
    else if (!strcmp(line, "XLNOVAR")) {                 // A/B: no saved translations of changing blocks (old)
        extern u32 gba_xlnovar;
        gba_xlnovar = 1;
    }
    else if (!strcmp(line, "XLSMCNATIVE")) {             // A/B: always translate changed code again (old)
        extern u32 gba_xlsmcnative;
        gba_xlsmcnative = 1;
    }
    else if (!strcmp(line, "XLNOTKN")) {                 // A/B: no per-K credit helpers (old)
        extern u32 gba_xlnotkn;
        gba_xlnotkn = 1;
    }
    else if (!strcmp(line, "XLMRS")) {                   // A/B: MRS inside ARM blocks (v35)
        extern u32 gba_xlnomrs;
        gba_xlnomrs = 0;
    }
    else if (!strcmp(line, "XLRAMCHAIN")) {              // A/B: short RAM Thumb blocks that end in a branch
        extern u32 gba_xlramchain;
        gba_xlramchain = 1;
    }
    else if (!strcmp(line, "HBLINEEND")) {               // A/B: HBlank-DMA scenes stop at every line end (old scheduling)
        extern u32 gba_hb_lineend;
        gba_hb_lineend = 1;
    }
    else if (!strcmp(line, "HBALL")) {                   // A/B: HBlank-DMA scenes keep events in blanking (old)
        extern u32 gba_hb_allines;
        gba_hb_allines = 1;
    }
    else if (!strcmp(line, "EVWIDE")) {                  // A/B: every I/O write clears the next-event cache
        extern u32 gba_evcache_wide;
        gba_evcache_wide = 1;
    }
    else if (!strcmp(line, "EVNOCACHE")) {               // A/B: next event always computed in full
        extern u32 gba_evcache_off;
        gba_evcache_off = 1;
    }
    else if (!strcmp(line, "SYNCALL")) {                 // test: every HBlank and line end is an event (results must not change)
        extern u32 gba_sync_all;
        gba_sync_all = 1;
    }
    else if (!strcmp(line, "DMASLOW")) {                 // A/B: DMA without the contiguous copy path
        extern u32 gba_dma_slow;
        gba_dma_slow = 1;
    }
    else if (!strncmp(line, "ROMSLOTS ", 9)) {           // test: ROM cache limited to n 64 KB pages (page misses)
        extern u32 gba_romslots;
        gba_romslots = (u32)atoi(line + 9);
    }
    else if (!strcmp(line, "NOTSKIP")) {                 // A/B: timer delay loops run every pass
    }
    else if (!strcmp(line, "XLNORESUME")) {              // A/B: no native resume after a break
        extern u32 gba_jit_noresume;
        gba_jit_noresume = 1;
    }
    else if (!strcmp(line, "XLSEGALL")) {                // A/B: budget check at every label (old)
        extern u32 gba_xlsegall;
        gba_xlsegall = 1;
    }
    else if (!strcmp(line, "M4AC")) {                    // A/B: the native mixer in C, not assembly
        extern u32 gba_m4a_c;
        gba_m4a_c = 1;
    }
    else if (!strcmp(line, "EVNOSPLIT")) {               // A/B: old next-event cache (no HBlank split, FIFO writes sync)
        extern u32 gba_ev_nosplit;
        gba_ev_nosplit = 1;
    }
    else if (!strcmp(line, "XLTSEGINL")) {               // A/B: prefetch-credit updates inline (off: DSi -2.9 %, I-cache)
        extern u32 gba_xltseginl;
        gba_xltseginl = 1;
    }
    else if (!strcmp(line, "XLNOTSEGINL")) {             // prefetch-credit updates through the helper calls (default)
        extern u32 gba_xltseginl;
        gba_xltseginl = 0;
    }
    else if (!strcmp(line, "XLNOWG")) {                  // A/B: RAM blocks compare their source at every entry (old)
        extern u32 gba_xlnowg;
        gba_xlnowg = 1;
    }
    else if (!strcmp(line, "XLWGCHECK")) {               // test: compare anyway; count blocks the page marks call unchanged but are not
        extern u32 gba_xlwgcheck;
        gba_xlwgcheck = 1;
    }
    else if (!strncmp(line, "XLSEG ", 6)) {              // A/B: worst-case cycles between budget checks (default 128)
        extern u32 gba_xlseg;
        u32 v = (u32)atoi(line + 6);
        if (v >= 16 && v <= 128) gba_xlseg = v;
    }
    else if (!strncmp(line, "XLCAREFULN ", 11)) {        // A/B: careful copy length in instructions (default 32)
        extern u32 gba_xlcarefuln;
        u32 v = (u32)atoi(line + 11);
        if (v >= 2 && v <= 255) gba_xlcarefuln = v;
    }
    else if (!strcmp(line, "XLCAREFUL")) {               // A/B: careful copies of declined blocks (off by default: slower)
        extern u32 gba_xlcareful;
        gba_xlcareful = 1;
    }
    else if (!strcmp(line, "XLNOCAREFUL")) {             // A/B: no careful copies (declined blocks interpreted to the event)
        extern u32 gba_xlnocareful;
        gba_xlnocareful = 1;
    }
    else if (!strcmp(line, "M4AV1")) {                   // A/B: the native mixer without its m = 1 fast path
        extern u32 gba_m4a_v1;
        gba_m4a_v1 = 1;
    }
    else if (!strcmp(line, "M4AVERIFY")) {               // test: assembly and C compared every call
        extern u32 gba_m4a_verify;
        gba_m4a_verify = 1;
    }
    else if (!strcmp(line, "XLNOTIRQ")) {                // A/B: IRQ timer starts/stops leave native code (old)
        extern u32 gba_xlnotirq;
        gba_xlnotirq = 1;
    }
    else if (!strcmp(line, "XLNOMULPAIR")) {             // A/B: every MUL computes its own m cycles
        extern u32 gba_xlnomulpair;
        gba_xlnomulpair = 1;
    }
    else if (!strcmp(line, "XLM4A")) {                   // A/B: the native sound mixer loop (off by default: no DSi gain)
        extern u32 gba_xlm4a;
        gba_xlm4a = 1;
    }
    else if (!strcmp(line, "XLNOPEND")) {                // A/B: chain lookups never displace a translated block (old)
        extern u32 gba_xlnopend;
        gba_xlnopend = 1;
    }
    else if (!strcmp(line, "XLNODT")) {                  // A/B: no shared table for dynamic exits (old)
        extern u32 gba_xlnodt;
        gba_xlnodt = 1;
    }
    else if (!strcmp(line, "XLNOIOX")) {                 // A/B: VCOUNT loads and DMA address stores leave native code (old)
        extern u32 gba_xlnoiox;
        gba_xlnoiox = 1;
    }
    else if (!strcmp(line, "XLTXARENA")) {               // A/B: the shared Thumb entry/exit in the arena, not ITCM (old)
        extern u32 gba_xltxarena;
        gba_xltxarena = 1;
    }
    else if (!strcmp(line, "XLTIER")) {                  // A/B: hot blocks move to a DSi NWRAM code tier (WRAM-B)
        extern u32 gba_xltier;
        gba_xltier = 1;
    }
    else if (!strcmp(line, "M4AOLD")) {                  // A/B: with XLM4A, the old wrapper m4a_exec (not gba_m4a_fast)
        extern u32 gba_m4aold;
        gba_m4aold = 1;
    }
    else if (!strcmp(line, "XLNOM4A")) {                 // A/B: the sound mixer loop translated, not native
        extern u32 gba_xlnom4a;
        gba_xlnom4a = 1;
    }
    else if (!strcmp(line, "XLNOIO")) {                  // A/B: I/O, video and save accesses leave the block (old)
        extern u32 gba_xlnoio;
        gba_xlnoio = 1;
    }
    else if (!strcmp(line, "XLOLDCHK")) {                // A/B: budget check with two branches (old)
        extern u32 gba_xloldchk;
        gba_xloldchk = 1;
    }
    else if (!strcmp(line, "XLSTUBMAIN")) {              // test: memory stubs in main RAM (ITCM-full fallback)
        extern u32 gba_xlstubmain;
        gba_xlstubmain = 1;
    }
    else if (!strcmp(line, "XLNOFE2")) {                 // A/B: no RAM front-ends (prefetch loads/stores, IWRAM stores)
        extern u32 gba_xlnofe2;
        gba_xlnofe2 = 1;
    }
    else if (!strcmp(line, "XLTSEG1")) {                 // A/B: one credit helper (no short helpers)
        extern u32 gba_xltseg1;
        gba_xltseg1 = 1;
    }
    else if (!strcmp(line, "XLNOLDF")) {                 // A/B: no fast load front-ends (guessed region)
        extern u32 gba_xlnoldf;
        gba_xlnoldf = 1;
    }
    else if (!strcmp(line, "XLMTAB")) {                  // A/B: MUL m cycles by table load (old code)
        extern u32 gba_xlmtab;
        gba_xlmtab = 1;
    }
    else if (!strcmp(line, "XLNOLOOPW")) {               // A/B: register allocation without loop weights
        extern u32 gba_xlnoloopw;
        gba_xlnoloopw = 1;
    }
    else if (!strcmp(line, "XLNODYN")) {                 // A/B: no inline cache at dynamic exits
        extern u32 gba_xlnodyn;
        gba_xlnodyn = 1;
    }
    else if (!strcmp(line, "XLNOLINK")) {
        extern u32 gba_xlnolink;
        gba_xlnolink = 1;
    }
    else if (!strncmp(line, "XLDUMP ", 7)) {
        extern u32 gba_xldump;
        gba_xldump = (u32)strtoul(line + 7, NULL, 16);
    }
    else if (!strncmp(line, "XLVERIFY", 8)) {               // XLVERIFY [from_frame]
        extern u32 gba_xlverify;
        gba_xlverify = line[8] == ' ' ? (u32)atoi(line + 9) : 1;
        if (!gba_xlverify) gba_xlverify = 1;
    }
    else if (!strcmp(line, "MAINSTACK")) {
        extern bool gba_main_stack;
        gba_main_stack = true;
    }
    else if (!strncmp(line, "XLHOT ", 6)) {
        extern u32 gba_xl_thr;
        gba_xl_thr = (u32)atoi(line + 6);
    }
    else if (!strncmp(line, "XLMASK ", 7)) {
        extern u32 xl_mask;
        xl_mask = (u32)atoi(line + 7);
    }
    else if (!strncmp(line, "IPROFPC", 7)) {
#ifdef ODSI_IPROF
        extern uint32_t gba_iprof_pcmode; gba_iprof_pcmode = 1;
#endif
    }
    else if (!strcmp(line, "IPROF AUTO")) {
#ifdef ODSI_IPROF
        extern uint32_t gba_iprof_auto; gba_iprof_auto = 1;
#endif
    }
    else if (!strncmp(line, "IPROF ", 6)) {
        char *sp = strchr(line + 6, ' ');
        gba_iprof_lo = (uint32_t)atoi(line + 6);
        gba_iprof_hi = sp ? (uint32_t)atoi(sp + 1) : gba_iprof_lo + 60;
        char *sp2 = sp ? strchr(sp + 1, ' ') : NULL;
        if (sp2) { extern uint32_t gba_iprof_win; gba_iprof_win = (uint32_t)strtoul(sp2 + 1, NULL, 16); }
    }
    else if (!strncmp(line, "TRACEW ", 7)) {
        char *sp = strchr(line + 7, ' ');
        gba_tr_lo = (uint32_t)atoi(line + 7);
        gba_tr_hi = sp ? (uint32_t)atoi(sp + 1) : gba_tr_lo;
    }
    else if (!strncmp(line, "EWDUMP ", 7)) {
        extern u32 gba_ewdump;
        gba_ewdump = (u32)atoi(line + 7);
    }
    else if (!strncmp(line, "IWDUMP ", 7))
        gba_iwdump = (uint32_t)atoi(line + 7);
    else if (!strncmp(line, "MEMHASH2 ", 9)) {
        char *sp = strchr(line + 9, ' ');
        gba_mh_lo = (uint32_t)atoi(line + 9);
        gba_mh_hi = sp ? (uint32_t)atoi(sp + 1) : gba_mh_lo;
    }
    else if (!strcmp(line, "MEMHASH"))
        gba_memhash = true;
    else if (!strncmp(line, "CRASHAT ", 8)) {            // DEV test: a data abort in the frame callback of GBA frame n
        extern u32 gba_crash_at;
        gba_crash_at = (u32)atoi(line + 8);
    }
    else if (!strncmp(line, "SHOTS ", 6)) {
        static char sh[128];
        snprintf(sh, sizeof(sh), ",%s,", line + 6);
        gba_shot_frames = sh;
    }
    else if (!strcmp(line, "JITA OFF"))
        gba_jita_on = false;
    else if (!strcmp(line, "JITA ON"))
        gba_jita_on = true;
#endif
    // Release too (test copies of release builds: play-mode timing, and never the player's .sav).
    else if (!strncmp(line, "XLLIST ", 7)) { extern bool gba_xllist_off; gba_xllist_off = !strcmp(line + 7, "OFF"); }   // T176
    else if (!strncmp(line, "SAVEADOPT ", 10)) { bool save_adopt(const char *sav); save_adopt(line + 10); }   // test: T255
    else if (!strcmp(line, "NOSAVE"))
        gba_no_save = true;
    else if (!strncmp(line, "GBAPLAY ", 8)) {         // GBAPLAY <frames> <path>
        char *sp = strchr(line + 8, ' ');
        if (sp) {
            play_frames = (uint32_t)atoi(line + 8);
#ifndef ODSI_DEV
            bool ns = gba_no_save;
            gba_no_save = true;         // release: a test play run never writes the player's .sav (Astra #938)
#endif
            run_gba(sp + 1, false, 0);
#ifndef ODSI_DEV
            gba_no_save = ns;
#endif
            play_frames = 0xFFFFFFFF;
        }
    }
    else if (!strcmp(line, "FAST ON") || !strcmp(line, "FAST OFF")) { }   // fast mode removed (2026-12-13): ignored
    else if (!strncmp(line, "HEAPOFF ", 8)) {           // v148l: heap placement A/B (one binary): arena,table,cache offsets
        extern u32 gba_heapoff[3];
        extern u32 gba_pool_off[2];
        unsigned long a = 0, t = 0, c = 0, rp = 0, vp = 0;
        sscanf(line + 8, "%li,%li,%li,%li,%li", (long *)&a, (long *)&t, (long *)&c, (long *)&rp, (long *)&vp);
        gba_heapoff[0] = a; gba_heapoff[1] = t; gba_heapoff[2] = c;
        gba_pool_off[0] = rp; gba_pool_off[1] = vp;
    }
    else if (!strncmp(line, "HEAPSKIP ", 9)) {          // v148o test: n KB heap block before the run (never freed):
        static void *skip;                              // maps how the heap placement changes speed (v148m: 96 KB = +7 %)
        if (!skip) skip = malloc((size_t)atoi(line + 9) * 1024);
    }
    else if (!strncmp(line, "STACKMODE ", 10)) {        // v148r: 0 = DTCM core + aux callbacks (3 KB room), 1 = old 4 KB rule, 2 = all DTCM
        extern u32 gba_stackmode;
        gba_stackmode = (u32)atoi(line + 10);
    }
    else if (!strncmp(line, "SLOTS ", 6)) {             // v148p: ROM cache cap (release; DEV: ROMSLOTS)
        extern u32 gba_romslots;
        gba_romslots = (u32)atoi(line + 6);
    }
    else if (!strncmp(line, "SHOTMODE ", 9)) {          // v148m: which part of the shot runs (speed side effect test)
        extern u32 gbav_shotmode;
        gbav_shotmode = (u32)atoi(line + 9);
    }
    else if (!strncmp(line, "GOV ", 4)) { }             // fast mode removed (2026-12-13): ignored
    else if (!strcmp(line, "BATCHPLAY ON"))             // batch items in play mode (release too; saves always off)
        batch_play = true;
    else if (!strcmp(line, "SHOTS AUTO")) {             // batch: a screenshot of each ROM after its run (release too)
        bool gbav_shot_prep(void);
        shots_auto = gbav_shot_prep();
        extern bool gba_endshot;
        gba_endshot = shots_auto;
    }
    else if (!strcmp(line, "AFTERRUN REBOOT"))          // test runs: restart after GBAPROBE (no radio rejoin); release too
        afterrun_reboot = true;
    else if (!strncmp(line, "VOLUME ", 7)) {             // sound volume in percent (saved: /OpenDSi/volume.cfg)
        volume_set((u32)atoi(line + 7), true);
    }
    else if (!strncmp(line, "PCPHASE ", 8)) {           // pc samples only in one phase (GBA_PH_* + 1; release too)
        extern uint32_t gbav_pc_phase;
        gbav_pc_phase = (uint32_t)strtoul(line + 8, NULL, 10);
    }
    else if (!strcmp(line, "PCWIN AUTO")) {             // batch: sample only each ROM's measure window (5th field .. end)
        pcwin_auto = true;
    }
    else if (!strncmp(line, "PCWIN ", 6)) {             // sample the pc only in GBA frames [lo, hi) (release builds too)
        extern uint32_t gbav_pc_lo, gbav_pc_hi;
        gbav_pc_lo = (uint32_t)strtoul(line + 6, NULL, 10);
        const char *sp = strchr(line + 6, ' ');
        gbav_pc_hi = sp ? (uint32_t)strtoul(sp + 1, NULL, 10) : 0;
    }
    else if (!strncmp(line, "KEYS ", 5)) {               // scripted buttons (benchmarks; release builds too)
        static char ks[256];
        snprintf(ks, sizeof(ks), "%s", line + 5);
        gba_key_script = ks;
    }
    else if (!strcmp(line, "V144OFF")) {                // A/B: v144 line tables + display DMA off (release too)
        extern uint32_t gbav_lnold, gba_dmadisp_off;
        gbav_lnold = 1; gba_dmadisp_off = 1;
    }
    else if (!strcmp(line, "LNNEW")) { extern uint32_t gbav_lnold; gbav_lnold = 0; }          // A/B: v144 incremental line tables
    else if (!strcmp(line, "LNOLD")) { extern uint32_t gbav_lnold; gbav_lnold = 1; }          // A/B: v143 line tables only
    else if (!strncmp(line, "VFLIP ", 6)) { extern uint32_t gbav_vflip; gbav_vflip = (uint32_t)atoi(line + 6); }   // A/B T51: VRAM double buffer (1 on)
    else if (!strcmp(line, "DISPOFF")) { extern uint32_t gba_dmadisp_off; gba_dmadisp_off = 1; } // A/B: display DMA off only
    else if (!strncmp(line, "MEASURE ", 8))            // fps from GBA frame n (release too)
        gba_measure_from = (uint32_t)atoi(line + 8);
    else if (!strncmp(line, "TIERADAPT ", 10)) {       // v150i: 0 = fixed tier threshold, 1 = double it at each tier wrap (default)
        extern u32 gba_xltiernoadapt;
        gba_xltiernoadapt = !atoi(line + 10);
    }
    else if (!strncmp(line, "TIERNOA ", 8)) {          // v150f: 1 = no WRAM-A for the tier (448 KB); before the first run of a boot
        extern u32 gba_xltiernoa;
        gba_xltiernoa = (u32)atoi(line + 8);
    }
    else if (!strncmp(line, "TIERRESET ", 10)) {       // v150e: 1 = full tier reset when full (before v150e), 0 = tier ring (default)
        extern u32 gba_xltierreset;
        gba_xltierreset = (u32)atoi(line + 10);
    }
    else if (!strncmp(line, "TIERHITS ", 9)) {         // v150d: tier move threshold (runs of a block; default 64)
        extern u32 gba_xltierhits;
        int v = atoi(line + 9);
        if (v >= 1 && v <= 60000) gba_xltierhits = (u32)v;
    }
    else if (!strncmp(line, "TMKEEP ", 7)) {            // v150c: 2 = moved ROM blocks: old copy jumps to the tier copy (default), 1 = keep links only, 0 = full scan
        extern u32 gba_xltmkeep;
        gba_xltmkeep = (u32)atoi(line + 7);
    }
    else if (!strncmp(line, "CACHERR ", 8)) {           // v149o: cache replacement A/B (one binary): 1 round-robin, 0 pseudo-random (release too)
        int old = enterCriticalSection();
        u32 c1 = cp15_c1_rr(atoi(line + 8) ? 1 : 0);
        leaveCriticalSection(old);
        BOOTLOG("CACHERR", "c1=%08lx", (unsigned long)c1);
    }
    else if (!strncmp(line, "BATCH1 ", 7)) {            // BATCH1 <frames> <list path>: all ROMs in one boot (release too)
        char *sp = strchr(line + 7, ' ');
        if (sp) batch_all((uint32_t)atoi(line + 7), sp + 1);
    }
    else if (!strncmp(line, "BATCH ", 6)) {             // BATCH <frames> <list path> (release too)
        char *sp = strchr(line + 6, ' ');
        if (sp) batch_step((uint32_t)atoi(line + 6), sp + 1);
    }
    else if (!strncmp(line, "GBAPROBE ", 9)) {
        // GBAPROBE <frames> <path>
        char *sp = strchr(line + 9, ' ');
        if (sp)
            run_gba(sp + 1, false, (uint32_t)atoi(line + 9));
    }
    else if (!strcmp(line, "CRASH arm9undef"))
        crash_test_arm9(0);
    else if (!strcmp(line, "CRASH arm9abort"))
        crash_test_arm9(1);
    else if (!strcmp(line, "A7SHOW")) {                // test: the ARM7-stop text rows (drawn, read back from the map)
        void crash_a7_show_test(void);
        crash_a7_show_test();
        for (int row = 18; row < 24; row++) {
            char s[33];
            for (int x = 0; x < 32; x++) {
                int c = (bot.fontBgMap[row * 32 + x] & 0x3FF) - bot.fontCharOffset + bot.font.asciiOffset;
                s[x] = (c >= 32 && c < 127) ? (char)c : '?';
            }
            s[32] = 0;
            TRAPLOG("A7SHOW", "row=%d text=\"%s\"", row, s);
        }
    }
    else if (!strcmp(line, "CRASH arm7"))
        fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST);
    else if (!strcmp(line, "CRASH hang"))
        crash_test_hang();
    else if (!strcmp(line, "CRASH hangfs"))
        crash_test_hang_fs();
    else if (!strcmp(line, "CRASH hardhang"))          // IRQs off: only the ARM7 watchdog can restart
        crash_test_hard_hang();
    else if (({ extern bool box_cmd(const char *); box_cmd(line); })) {}          // T209, T210: CRASH nested, SDLOSE n
    else if (!strcmp(line, "CRASH wd7probe"))          // ARM7 watchdog trigger test (no real hang)
        crash_test_wd7_probe();
    else if (!strncmp(line, "UITEST ", 7)) ui_test(atoi(line + 7));       // speed of the UI
    else if (!strncmp(line, "NETWD ", 6)) {            // network watchdog timeout in s (0 = off; test)
        extern uint32_t net_wd_ms;
        net_wd_ms = (uint32_t)atoi(line + 6) * 1000u;
    }
    else                                                // a typo or a DEV-only command in a release build: no effect, say so
        set_msg("ERR unknown command (no effect)");
    char flat[sizeof(message)];
    snprintf(flat, sizeof(flat), "%s", message);
    for (char *c = flat; *c; c++)
        if (*c == '\n')
            *c = '|';
    BOOTLOG("AUTORUN_RESULT", "cmd=\"%s\" msg=\"%s\"", line, flat[0] ? flat : "ok");
}

__attribute__((noinline)) static void autorun(void)   // noinline: its locals stay off main's frame (DTCM stack under a run)
{
    const char *p = ODSI_DIR "/autorun.txt";
    FILE *f = fopen(p, "r");
    if (!f)
        return;
    char (*lines)[256] = malloc(16 * 256);         // heap while the autorun runs (was static)
    if (!lines) { fclose(f); return; }
    int n = 0;
    while (n < 16 && fgets(lines[n], sizeof(lines[0]), f)) {
        size_t k = strlen(lines[n]);
        while (k && (lines[n][k - 1] == '\n' || lines[n][k - 1] == '\r'))
            lines[n][--k] = 0;
        if (k)
            n++;
    }
    fclose(f);
    remove(p);
    autorun_lines = lines; autorun_n = n;
    for (int i = 0; i < n; i++) {
        crash_main_beat++;
        // RUN and CRASH normally do not return: keep the rest for the next boot.
        // v152c (review R2): when the command returns (start failed), the rest
        // runs now, so the kept copy goes (else it runs again at the next boot).
        bool kept = false;
        if (!strncmp(lines[i], "RUN ", 4) || !strncmp(lines[i], "CRASH ", 6)) {
            if (i + 1 < n) {
                FILE *q = fopen(p, "w");
                if (q) {
                    for (int k = i + 1; k < n; k++)
                        fprintf(q, "%s\n", lines[k]);
                    kept = fclose(q) == 0;
                }
            }
        }
        autorun_one(lines[i]);
        if (kept && remove(p) != 0) {
            BOOTLOG("AUTORUN", "continuation not removed: rest at next boot");
            break;
        }
    }
    free(lines);
}

// ---------------------------------------------------------------- main --

// Sound volume (percent of full): /OpenDSi/volume.cfg holds one number.
// gba_audio.c applies it as the DS master volume when a game's sound starts.
static void volume_set(u32 pct, bool save)
{
    extern u32 gbaa_volume_pct;
    if (pct > 100) pct = 100;
    gbaa_volume_pct = pct;
    if (save && tm_sd_ok) {
        int rp = rep_cfg();
        FILE *f = fopen(ODSI_DIR "/volume.cfg", "w");
        if (f) { fprintf(f, "%lu %d %d %d\n", (unsigned long)pct, ui_dark, (int)upd_off, rp); fclose(f); }
    }
    BOOTLOG("VOLUME", "pct=%lu saved=%d", (unsigned long)pct, (int)save);
}
__attribute__((noinline, section(".latez"))) void cfg_save(void) { extern u32 gbaa_volume_pct; volume_set(gbaa_volume_pct, true); }
static void volume_load(void)
{
    FILE *f = tm_sd_ok ? fopen(ODSI_DIR "/volume.cfg", "r") : NULL;
    if (!f) return;
    unsigned long v = 100; int d = 0, u = 0;                    // also the dark mode and the update check: one file, no time lost at the start
    if (fscanf(f, "%lu %d %d", &v, &d, &u) >= 1) { ui_dark = d; upd_off = u != 0; volume_set((u32)v, false); }
    fclose(f);
}

// Settings: the volume only (volume.cfg). Fast mode was removed (2026-12-13):
// OpenDSi runs the GBA exactly; an old settings.cfg "fast=" line is ignored.
// DSi volume (0-31) and backlight (0-4): the ARM7 talks to the power chip (I2C).
// Saved in /OpenDSi/dsihw.cfg ("vol bright") and applied again at boot.
static bool dsihw_get(int *vol, int *bright)
{
    if (!isDSiMode()) return false;
    odsi_mbox_t *m = ODSI_MBOX;
    m->hw.valid = 0;
    DC_FlushRange((void *)&m->hw, 32);
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_HW_GET);
    for (int i = 0; i < 30; i++) {                       // the ARM7 answers in its next frame
        swiWaitForVBlank();
        DC_InvalidateRange((void *)&m->hw, 32);
        if (m->hw.valid) { *vol = m->hw.vol & 31; *bright = m->hw.bright > 4 ? 4 : m->hw.bright; return true; }
    }
    return false;
}
static void dsihw_set(int vol, int bright, bool save)
{
    if (!isDSiMode()) return;
    odsi_mbox_t *m = ODSI_MBOX;
    m->hw.vol = (u8)vol; m->hw.bright = (u8)bright; m->hw.valid = 0;
    DC_FlushRange((void *)&m->hw, 32);
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_HW_SET);
    if (save) {
        FILE *f = fopen(ODSI_DIR "/dsihw.cfg", "w");
        if (f) { fprintf(f, "%d %d\n", vol, bright); fclose(f); }
    }
}
static void dsihw_boot(void)
{
    FILE *f = isDSiMode() ? fopen(ODSI_DIR "/dsihw.cfg", "r") : NULL;
    if (!f) return;
    int v, b;
    if (fscanf(f, "%d %d", &v, &b) == 2 && v >= 0 && v <= 31 && b >= 0 && b <= 4) dsihw_set(v, b, false);
    fclose(f);
}

// Settings in the UI (ui.c): game volume, and on DSi the console volume and backlight.
static int set_gv, set_hv, set_hb;
static void set_gv_apply(int v) { extern u32 gbaa_volume_pct; gbaa_volume_pct = (u32)v; }           // saved once, when the player leaves the settings: no SD work between two pictures
static void set_hw_apply(int v) { (void)v; dsihw_set(set_hv, set_hb - 1, false); }
static int settings_ui(void)
{
    extern u32 gbaa_volume_pct;
    int hb0 = 0;
    bool hw = dsihw_get(&set_hv, &hb0);
    set_gv = (int)gbaa_volume_pct; set_hb = hb0 + 1;
    ui_setting_t it[3] = {
        { "Game volume", &set_gv, 0, 100, 10, " %", set_gv_apply },
        { "DSi volume", &set_hv, 0, 31, 1, " / 31", set_hw_apply },
        { "Brightness", &set_hb, 1, 5, 1, " / 5", set_hw_apply },
    };
    int gv = set_gv, hv = set_hv, hb = set_hb, dk = ui_dark, uo = upd_off, ro = rep_on, r = ui_settings(it, hw ? 3 : 1);
    if (set_gv != gv || dk != ui_dark || uo != upd_off || ro != rep_on) volume_set((u32)set_gv, true);
    if (hw && (set_hv != hv || set_hb != hb)) dsihw_set(set_hv, set_hb - 1, true);
    return r;
}

// The UI (ui.c): home, browser, settings. Returns only when Wi-Fi has a job (pending_run).
static void tools_menu(void);
static bool ui_hook(void) { return pending_run[0] != 0; }
__attribute__((noinline)) static void go_home(bool intro)   // noinline: its locals stay off main's frame (DTCM stack under a run)
{
    ui_poll_hook = ui_hook;
    for (;;) {
        int c = ui_home(intro);
        intro = false;
        if (c == UI_POLL) break;
        if (c == UI_SETTINGS) { if (settings_ui() == UI_POLL) break; continue; }
        if (c == UI_UPLOAD) { if (ui_upload(0) == UI_POLL) break; continue; }
        if (c == UI_TOOLS) { video_init(); tools_menu(); continue; }
        for (;;) {                                   // browser (NDS / GBA / SD card)
            char p[256];
            int r = ui_browse(c, p, sizeof(p));
            if (r == UI_POLL) goto out;
            if (r == UI_BACK) break;
            if (r == UI_SETTINGS) { if (settings_ui() == UI_POLL) goto out; continue; }
            if (r == UI_RUN) {
                ui_note_played(p);
                ui_loading();                        // the game's name stays; the menu's memory is free
                ui_load = ui_run = true;
                run_file(p, false);                  // back here only on an error: show it
                ui_load = false;
                char *c = strstr(message, "Cause: ");
                if (!pending_run[0]) start_error(c);   // T277
                ui_run = false;
                if (pending_run[0]) goto out;
            }
        }
    }
out:
    video_init();
    redraw();
}

int main(int argc, char **argv)
{
    uint32_t t_boot0;
    extern void nwcode_init(void);
    nwcode_init();                  // first: the hot GBA code that runs from NWRAM (nwcode.c)
    {   // v150a: round-robin cache line replacement (CP15 c1 bit 14). DSi A/B v149o (59 ROMs, same
        // binary): +0.48 % mean vs the default pseudo-random, 37 up / 5 down (min -0.4 %), Crash 2
        // +7.3 %, Doom 2 +3.7 % (KNOWLEDGE F36). Also the policy of the a9sim cache model.
        int old = enterCriticalSection();
        boot_c1 = cp15_c1_rr(1);
        leaveCriticalSection(old);
    }

    // The ARM9/ARM7 mailbox (odsi_shared.h) is a fixed address: keep the
    // heap below it (it would otherwise grow past it: runs use ~12 MB).
    uint32_t heap_lim0 = (uint32_t)(uintptr_t)getHeapLimit();
    int heap_rc = 0;
    if (heap_lim0 > ODSI_MBOX_ADDR)
        heap_rc = reduceHeapSize(heap_lim0 - ODSI_MBOX_ADDR);

    tm_timer_start();               // T=0 here: the SD init is timed too
    // Video: two text consoles. Black background, light text.
    video_init();

    consoleSelect(&top);
    printf("OpenDSi %s\nStart the SD card. Wait.\n", ODSI_VERSION);
    setBrightness(3, -16);          // black until the settings are read (27 ms), then the menu color until the start animation; the text only shows if there is no SD card

    crash_init();                   // first: the ARM7 watchdog also covers a stuck SD start
    crash_wd_pause = true;          // a known blocking call (30 s allowed, normal 21 ms)
    bool sd = fatInitDefault();
    crash_wd_pause = false;
    if (!sd) setBrightness(3, 0);
    uint32_t fat_ms = tm_ms();
    tm_init(sd);
    volume_load();
    if (sd && !ui_dark_now()) setBrightness(3, 16);
    tm_defer(true);                 // boot lines: one SD write per log
    t_boot0 = 0;
    crash_stage = "boot";

    nds_check_last_session();   // must run before the new BOOT line
    tm_rotate_logs();
    BOOTLOG("BOOT", "version=%s mode=%s sd=%d sd_init_ms=%lu arm9_scfg_ext=%08lx",
            ODSI_VERSION, isDSiMode() ? "DSi" : "DS", sd, (unsigned long)fat_ms,
            (unsigned long)(isDSiMode() ? REG_SCFG_EXT : 0));
    ui_self(argc, argv);
    BOOTLOG("CP15", "c1=%08lx (bit 14: round-robin cache replacement)", (unsigned long)boot_c1);
    BOOTLOG("HEAP", "start=%08lx limit_was=%08lx limit=%08lx mailbox=%08lx reduce_rc=%d",
            (unsigned long)(uintptr_t)getHeapStart(), (unsigned long)heap_lim0,
            (unsigned long)(uintptr_t)getHeapLimit(), (unsigned long)ODSI_MBOX_ADDR, heap_rc);

    { extern void crash_box_init(void); crash_box_init(); }   // T209: the last session's black box
    if (sd) {                       // one-shot NDS start after a restart (run_file: heap of a GBA run)
        FILE *lf = fopen(ODSI_LAUNCH, "r");
        if (lf) {
            // Record: tag line, path line, END line, end of file. Check all of it
            // first; an invalid or unknown file stays (it is never started).
            static char tag[32], lp[256], end[8], more[4];   // static: not on the DTCM stack under a run
            tag[0] = lp[0] = end[0] = more[0] = 0;
            bool got = fgets(tag, sizeof(tag), lf) && fgets(lp, sizeof(lp), lf) && fgets(end, sizeof(end), lf);
            bool eof = !fgets(more, sizeof(more), lf) && feof(lf) && !ferror(lf);   // a read error is not EOF
            fclose(lf);
            size_t k = strlen(lp);
            bool valid = got && eof && !strcmp(tag, ODSI_LAUNCH_TAG "\n") && !strcmp(end, "END\n")
                         && k > 1 && lp[k - 1] == '\n';
            if (valid) lp[--k] = 0;
            valid = valid && launch_path_ok(lp);
            bool gone = valid && remove(ODSI_LAUNCH) == 0;   // before the start: a failed start must not loop
            BOOTLOG("NDS_LAUNCH_FILE", "valid=%d removed=%d path=%s", valid, gone, valid ? lp : "-");
            if (gone) {
                crash_stage = "menu"; setBrightness(3, 0);
                launch_from_file = true;    // no second restart (Astra #678)
                tm_defer(false);            // write the boot lines before the jump (Astra #782)
                run_file(lp, false);        // returns only on an error (nds_boot's guard, shown on the menu)
                tm_defer(true);
                launch_from_file = false;
            }
        }
    }
    if (sd) {
        struct stat s;
        if (stat("/roms", &s) == 0)
            snprintf(cwd, sizeof(cwd), "/roms");
    }
    read_dir();
    keysSetRepeat(20, 4);
    crash_stage = "menu";
    dsihw_boot();                   // DSi volume / brightness from dsihw.cfg
    struct stat ast;
    bool has_auto = sd && stat(ODSI_DIR "/autorun.txt", &ast) == 0;
    if (has_auto) { redraw(); setBrightness(3, 0); }         // test benches: the list (the home screen waits for keys)
    uint32_t menu_ms = tm_ms();

    net_start(net_run_request);
    BOOTLOG("BOOT_DONE", "boot_ms=%lu menu_ms=%lu", (unsigned long)(tm_ms() - t_boot0),
            (unsigned long)menu_ms);
    tm_capture_screen_state("boot");
    tm_defer(false);                // write the boot lines now
    // Autorun only if a command file exists. Measured on DSi (2026-11-25):
    // long SD reads during the Wi-Fi join at boot froze ARM7, so wait for
    // the join to end first (max 60 s). Without the file: no wait.
    if (has_auto) {
        uint32_t t = tm_ms();
        // Up to 60 s, through join retries (a join that stalls after a reboot
        // is retried after 12 s; the run turns the radio off, so wait here).
        extern bool net_off_or_failed(void);
        while (!net_linked() && !net_off_or_failed() && tm_ms() - t < 60000) {
            cothread_yield_irq(IRQ_VBLANK);
            net_poll();
            crash_main_beat++;
        }
        // Linked: 2 s for the PC to take the rest of an old test chain away (it writes a new autorun.txt). After a hang the chain would
        // go on by itself at the next power-on, with the image that hung (2026-12-24).
        for (uint32_t g = tm_ms(); net_linked() && tm_ms() - g < 2000;) { cothread_yield_irq(IRQ_VBLANK); net_poll(); crash_main_beat++; }
        BOOTLOG("AUTORUN_GATE", "wait_ms=%lu linked=%d", (unsigned long)(tm_ms() - t), net_linked());
        autorun();
        gba_no_save = false;            // a test's NOSAVE never reaches normal play this boot (Astra #938/#939)
        redraw();
    }
    if (!has_auto) go_home(true);
    uint32_t last_top = 0;
    while (1) {
        cothread_yield_irq(IRQ_VBLANK);   // lets the Wi-Fi thread run
        crash_poll();
        net_poll();
        if (pending_run[0]) {
            static char p[256];             // static: not on the DTCM stack under a run
            snprintf(p, sizeof(p), "%s", pending_run);
            pending_run[0] = 0;
            bool examine = false;
            run_file(p, examine);
            redraw();
            if (!has_auto) go_home(false);
        }

        scanKeys();
        uint32_t k = keysDownRepeat();
        bool dirty = false;
        if (k & KEY_UP && n_entries) { cursor = (cursor + n_entries - 1) % n_entries; dirty = true; }
        if (k & KEY_DOWN && n_entries) { cursor = (cursor + 1) % n_entries; dirty = true; }
        if (k & KEY_L) { cursor = cursor > LIST_ROWS ? cursor - LIST_ROWS : 0; dirty = true; }
        if (k & KEY_R && n_entries) {
            cursor = cursor + LIST_ROWS < n_entries ? cursor + LIST_ROWS : n_entries - 1;
            dirty = true;
        }
        if (k & KEY_B && strcmp(cwd, "/")) {
            char *s = strrchr(cwd, '/');
            if (s == cwd) cwd[1] = 0; else *s = 0;
            read_dir();
            dirty = true;
        }
        if ((k & (KEY_A | KEY_X)) && n_entries) {
            static char path[256];          // static: not on the DTCM stack under a run
            if (!join(path, sizeof(path), cwd, ent_name(cursor))) {
                set_msg("Path too long.");
                dirty = true;
            } else if (ent_dir(cursor)) {
                if (k & KEY_A) {
                    snprintf(cwd, sizeof(cwd), "%s", path);
                    read_dir();
                }
            } else {
                run_file(path, (k & KEY_X) != 0);
            }
            dirty = true;
        }
        if (k & KEY_Y) {
            tools_menu();
            dirty = true;
        }
        if (k & KEY_START) {
            settings_ui();
            video_init();
            dirty = true;
        }
        if (k & KEY_SELECT) {          // back to the home screen
            go_home(false);
            dirty = true;
        }
        if (dirty) {
            redraw();
            last_top = tm_ms();
        } else if (tm_ms() - last_top > 1000) {
            draw_top();
            last_top = tm_ms();
        }
    }
}
