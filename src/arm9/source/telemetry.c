#include <stdlib.h>
// OpenDSi telemetry. Clean-room code.
#include <nds.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "telemetry.h"

volatile bool tm_fs_busy = false;
bool tm_sd_ok = false;
void (*tm_mirror)(const char *line) = NULL;

// Timers 0+1 cascade at BUS_CLOCK (33.513982 MHz): a free 32-bit counter.
// It wraps after 128 s. We extend it to 64 bits in tm_ticks().
static uint32_t last_lo;
static uint64_t ticks_hi;

static uint64_t tm_ticks(void)
{
    uint32_t lo = cpuGetTiming();
    int old = enterCriticalSection();
    if (lo < last_lo)
        ticks_hi += 0x100000000ull;
    last_lo = lo;
    uint64_t t = ticks_hi | lo;
    leaveCriticalSection(old);
    return t;
}

// CRC-32 (zlib polynomial), 4 bits per step: 64-byte table.
uint32_t odsi_crc32(uint32_t crc, const void *p, size_t n)
{
    static const uint32_t t[16] = {
        0x00000000, 0x1DB71064, 0x3B6E20C8, 0x26D930AC, 0x76DC4190, 0x6B6B51F4,
        0x4DB26158, 0x5005713C, 0xEDB88320, 0xF00F9344, 0xD6D6A3E8, 0xCB61B38C,
        0x9B64C2B0, 0x86D3D2D4, 0xA00AE278, 0xBDBDF21C };
    const uint8_t *b = p;
    crc = ~crc;
    while (n--) {
        crc ^= *b++;
        crc = (crc >> 4) ^ t[crc & 15];
        crc = (crc >> 4) ^ t[crc & 15];
    }
    return ~crc;
}

uint32_t tm_ms(void)
{
    // floor(t / d) with two 32-bit divisions (no 64-bit library call; same
    // value while t < 2^48, 97 days of uptime): t = hi * 2^16 + lo.
    uint64_t t = tm_ticks();
    const uint32_t d = BUS_CLOCK / 1000;
    uint32_t hi = (uint32_t)(t >> 16), lo = (uint32_t)t & 0xFFFF;
    uint32_t q1 = hi / d, r1 = hi - q1 * d;
    return (q1 << 16) + ((r1 << 16) | lo) / d;
}

uint32_t tm_us(void)
{
    return (uint32_t)((tm_ticks() * 1000000ull) / BUS_CLOCK);
}

void tm_timer_start(void)
{
    cpuStartTiming(0);
}

void tm_init(bool sd_ok)
{
    tm_sd_ok = sd_ok;
    if (sd_ok) {
        mkdir(ODSI_DIR, 0777);
        mkdir(ODSI_LOG_DIR, 0777);
    }
}

// Deferred lines (boot): one heap buffer per log, written in one open/append/
// close instead of one per line. Flushed before anything risky (crash log,
// end of boot).
#define DEFER_CAP 24576                  // GBA runs defer all lines (no SD writes in deep callbacks); T190: 24 KB (was 8): gba_run.c log_idle
static char *dbuf[2];
static int dlen[2];
static const char *const dpath[2] = { LOG_BOOT, LOG_TRAP };

static void write_lines(const char *path, const char *text, int n)
{
    if (!tm_sd_ok || n <= 0) return;
    tm_fs_busy = true;
    FILE *f = fopen(path, "a");
    if (f) {
        fwrite(text, 1, n, f);
        fclose(f);
    }
    tm_fs_busy = false;
}

u32 tm_fl_n, tm_fl_ms, tm_fl_max;               // T190: SD writes of log lines: number, time, the longest
int tm_pending(void) { return dbuf[1] ? dlen[1] : 0; }
void tm_flush(void)
{
    if (!dlen[0] && !dlen[1]) return;
    u32 t0 = tm_ms();
    for (int i = 0; i < 2; i++) {
        if (dbuf[i] && dlen[i]) write_lines(dpath[i], dbuf[i], dlen[i]);
        dlen[i] = 0;
    }
    t0 = tm_ms() - t0; tm_fl_n++; tm_fl_ms += t0;
    if (t0 > tm_fl_max) tm_fl_max = t0;
}

void tm_defer(bool on)
{
    if (on) {
        for (int i = 0; i < 2; i++)
            if (!dbuf[i]) { dbuf[i] = malloc(DEFER_CAP); dlen[i] = 0; }
    } else {
        tm_flush();
        for (int i = 0; i < 2; i++) { free(dbuf[i]); dbuf[i] = NULL; }
    }
}

void tm_rotate_logs(void)
{
    if (!tm_sd_ok) return;
    static const char *const logs[2] = { LOG_BOOT, LOG_TRAP };
    for (int i = 0; i < 2; i++) {
        struct stat st;
        if (stat(logs[i], &st) == 0 && st.st_size > 64 * 1024) {
            char old[64];
            snprintf(old, sizeof(old), "%.*sOLD", (int)strlen(logs[i]) - 3, logs[i]);
            remove(old);
            rename(logs[i], old);
        }
    }
}

void tm_log(const char *path, const char *tag, const char *fmt, ...)
{
    char line[512];
    int n = snprintf(line, sizeof(line), "T=%lu %s ", (unsigned long)tm_ms(), tag);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - n, fmt, ap);
    va_end(ap);

    if (tm_sd_ok) {
        // T198: compare the text. The linker keeps more than one copy of the name (gba_run.c has its own): with the addresses, all
        // lines of the game loop went to the SD card one by one, 5 ms each and at times 200-600 ms.
        int k = !strcmp(path, dpath[0]) ? 0 : !strcmp(path, dpath[1]) ? 1 : -1;
        if (k < 0) tm_flush();                  // crash log: earlier lines first
        int len = (int)strlen(line);
        if (k >= 0 && dbuf[k]) {
            if (dlen[k] + len + 1 > DEFER_CAP) tm_flush();
            if (len + 1 <= DEFER_CAP) {
                memcpy(dbuf[k] + dlen[k], line, len);
                dbuf[k][dlen[k] + len] = '\n';
                dlen[k] += len + 1;
            }
        } else {
            line[len] = '\n';
            write_lines(path, line, len + 1);
            line[len] = 0;
        }
    }
    if (tm_mirror) {
        const char *base = strrchr(path, '/');
        char tagged[560];
        snprintf(tagged, sizeof(tagged), "LOG %s %s", base ? base + 1 : path, line);
        tm_mirror(tagged);
    }
}

// FNV-1a hash of a memory range. It shows if a palette is all one color.
static uint32_t fnv1a(const volatile uint16_t *p, int count, bool *all_same)
{
    uint32_t h = 2166136261u;
    uint16_t first = p[0];
    *all_same = true;
    for (int i = 0; i < count; i++) {
        uint16_t v = p[i];
        if (v != first)
            *all_same = false;
        h = (h ^ (v & 0xFF)) * 16777619u;
        h = (h ^ (v >> 8)) * 16777619u;
    }
    return h;
}

void tm_capture_screen_state(const char *why)
{
    bool same_main, same_sub;
    uint32_t hm = fnv1a(BG_PALETTE, 256, &same_main);
    uint32_t hs = fnv1a(BG_PALETTE_SUB, 256, &same_sub);
    TRAPLOG("SCREEN", "why=%s DISPCNT=%08lx DISPCNT_SUB=%08lx BG0CNT=%04x BG1CNT=%04x "
            "BG2CNT=%04x BG3CNT=%04x MASTER_BRIGHT=%04x BLDCNT=%04x POWCNT=%04x",
            why, (unsigned long)REG_DISPCNT, (unsigned long)REG_DISPCNT_SUB,
            REG_BG0CNT, REG_BG1CNT, REG_BG2CNT, REG_BG3CNT,
            REG_MASTER_BRIGHT, REG_BLDCNT, REG_POWERCNT);
    TRAPLOG("PALETTE", "why=%s main_hash=%08lx main_uniform=%d main_c0=%04x "
            "sub_hash=%08lx sub_uniform=%d sub_c0=%04x",
            why, (unsigned long)hm, same_main, BG_PALETTE[0],
            (unsigned long)hs, same_sub, BG_PALETTE_SUB[0]);
}

// The DSi has no time zone. An empty tzset() keeps libc's TZ parser (sscanf,
// vfscanf and the float-parse engines, about 4 KB) out of the binary.
void tzset(void) {}
