// OpenDSi problem reports. Clean-room code. After a crash or a freeze of OpenDSi, CRASH.LOG on the card has the details. If the player said yes,
// the next start makes a short text from them and update.c sends it to our relay. In the text: the OpenDSi version, the kind of the problem, the
// place in the program, processor registers, and the code, revision and 12-letter title from the header of the game.
// Not in it: file names, the console, Wi-Fi data, saves. A register or stack word that could be a piece of a text is sent as 0.
#include <nds.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../../common/odsi_shared.h"
#include "report.h"
#include "telemetry.h"
#define COLD __attribute__((noinline, section(".latez")))
#define MARK ODSI_LOG_DIR "/SENT"                    // how much of CRASH.LOG is done
#define PART_MAX 8192
int rep_on __attribute__((section(".bzz")));
unsigned long rep_gpc __attribute__((section(".bzz"))), rep_ran __attribute__((section(".bzz"))), rep_info __attribute__((section(".bzz")));
static u32 rep_r[16] __attribute__((section(".bzz")));                  // the GBA game's registers: where it came from (lr) is what finds the cause
COLD void rep_gba(const u32 *r, u32 pc, u32 frames) { rep_gpc = pc; rep_ran = frames / 60; memcpy(rep_r, r, sizeof(rep_r)); }
COLD void rep_fail(const char *title, const char *why, const char *path, char *line)
{
    snprintf(line, 48, "Cause: %.36s", why);
    BOOTLOG("UI", "error=%s cause=%s", title, why);
    if (strncmp(title, "The game ", 9) || !path[0]) { tm_flush(); return; }
    static const char *const no[] = { "unknown", "save_write_failed", "file_open_failed", "user_stop", "frame_limit" };      // the card or the player, not the game
    for (unsigned i = 0; i < sizeof(no) / sizeof(*no); i++) if (!strcmp(why, no[i])) { tm_flush(); return; }
    CRASHLOG("CONTEXT", "build=- ver=%s rom=%s", ODSI_VERSION, path);
    CRASHLOG("FAIL", "kind=%s why=%.47s gpc=%08lx ran=%lu info=%08lx", rep_ran ? "crash" : "start", why, rep_gpc, rep_ran, rep_info);
    if (rep_gpc) {
        char b[16 * 14]; size_t k = 0;
        for (int i = 0; i < 16; i++) k += (size_t)snprintf(b + k, sizeof(b) - k, "%s%s=%08lx", i ? " " : "", (const char *const[]){ "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "r15" }[i], (unsigned long)rep_r[i]);
        CRASHLOG("REGS", "cpu=GBA %s", b);
    }
    rep_gpc = rep_ran = rep_info = 0; tm_flush();
}

COLD static long log_size(void) { struct stat s; return stat(LOG_CRASH, &s) ? 0 : (long)s.st_size; }
COLD void rep_done(long end)
{
    char b[16]; int f = open(MARK, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (f < 0) return;
    int n = snprintf(b, sizeof(b), "%ld\n", end);
    if (write(f, b, (size_t)n) != n) { }
    close(f);
}
COLD int rep_cfg(void)                               // the fourth number of volume.cfg (main.c)
{
    static bool done __attribute__((section(".bzz")));
    if (done) return rep_on;
    done = true;
    char b[32]; int f = open(ODSI_DIR "/volume.cfg", O_RDONLY), n = f < 0 ? 0 : (int)read(f, b, 31);
    if (f >= 0) close(f);
    b[n > 0 ? n : 0] = 0;
    char *p = b; int v = 0;
    for (int i = 0; i < 4; i++) v = (int)strtol(p, &p, 10);       // no fourth number: 0
    return rep_on = v == 1 || v == 2 ? v : 0;
}
COLD void rep_set(int on) { rep_on = on; if (on == 1) rep_done(log_size()); }

COLD static bool texty(u32 w)                        // 3 or 4 letters: perhaps a part of a name
{
    int c = 0;
    for (int i = 0; i < 4; i++, w >>= 8) c += (w & 255) >= 32 && (w & 255) < 127;
    return c >= 3;
}
COLD static const char *val(const char *l, const char *key, char *out, size_t n)       // the value of " key=" in a line, up to the next space
{
    const char *p = l; size_t k = strlen(key), i = 0;
    out[0] = 0;
    while ((p = strstr(p, key))) { if (p > l && p[-1] == ' ' && p[k] == '=') break; p += k; }
    if (!p) return NULL;
    for (p += k + 1; *p && *p != ' ' && i < n - 1; p++) out[i++] = *p;
    out[i] = 0;
    return out;
}
COLD static size_t put(char *o, size_t at, size_t n, const char *k, const char *v)
{
    if (!v[0] || at + strlen(k) + strlen(v) + 3 > n) return at;
    return at + (size_t)snprintf(o + at, n - at, "%s=%s\n", k, v);
}
COLD static size_t game(char *o, size_t at, size_t n, const char *path)                 // from the header of the game, not from its file name
{
    const char *e = strrchr(path, '.'); u8 h[0xC0]; char t[13], c[12]; int f;
    bool gba = e && !strcasecmp(e, ".gba"), nds = e && !strcasecmp(e, ".nds");
    at = put(o, at, n, "sys", gba ? "gba" : nds ? "nds" : "menu");
    if ((!gba && !nds) || (f = open(path, O_RDONLY)) < 0) return at;
    if (read(f, h, sizeof(h)) == (int)sizeof(h)) {
        const u8 *q = h + (gba ? 0xAC : 0x0C); int k = 0;
        for (int i = 0; i < 4; i++) k += (q[i] >= 'A' && q[i] <= 'Z') || (q[i] >= '0' && q[i] <= '9');
        if (k == 4) { snprintf(c, sizeof(c), "%.4s-%d", (const char *)q, h[gba ? 0xBC : 0x1E]); at = put(o, at, n, "code", c); }
        q = h + (gba ? 0xA0 : 0);
        for (k = 0; k < 12; k++) { int x = toupper(q[k]); t[k] = (char)(x && x < 127 && (isalnum(x) || strchr(" .!&'_-", x)) ? x : ' '); }
        while (k && t[k - 1] == ' ') k--;
        t[k] = 0; for (e = t; *e == ' '; e++) { }
        at = put(o, at, n, "title", e);
    }
    close(f);
    return at;
}
static bool nds __attribute__((section(".bzz")));       // a DS game: its program can be anywhere in its 4 MB
COLD static size_t words(char *o, size_t at, size_t n, const char *key, const char *p, bool code)   // up to 16 hex words. code: only addresses in the program
{
    char b[16 * 9 + 1]; size_t k = 0;
    for (int i = 0; i < 16; i++) {
        char *e; while (*p == ' ') p++;
        u32 w = strtoul(p, &e, 16);
        if (e != p + 8) break;
        p = e;
        if (texty(w) || (code && (w - 0x01000000 >= 0x8000 && w - 0x02000000 >= (nds ? 0x400000u : 0x200000u) && w - 0x03000000 >= 0x40000 && w - 0x037F8000 >= 0x18000))) w = 0;
        k += (size_t)snprintf(b + k, sizeof(b) - k, "%s%08lx", k ? " " : "", (unsigned long)w);
    }
    asm volatile("nop\n nop");                         // the size of this code stays (addresses behind it)
    b[k] = 0;
    return put(o, at, n, key, b);
}
// T363: the time; for a DS game also "card": pictures of the ARM9, card requests (last, in work), SD errors
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static size_t secs(char *o, size_t at, size_t n, const char *l, const char *t, char *b)
{
    static const char f[4][5] = { "vbl9", "req", "cur", "errs" }; char a[48], *q = a;
    unsigned long ms = l[0] == 'T' && l[1] == '=' ? strtoul(l + 2, NULL, 10) : 0;
    if (!val(t, "ran", b, 7)) snprintf(b, 50, "%lu", ms / 1000 % 1000000);
    at = put(o, at, n, "secs", b);
    if (!nds || !val(t, "errs", b, 11)) return at;
    for (int i = 0; i < 4; i++) q += snprintf(q, 12, "%s%s", i ? " " : "", val(t, f[i], b, 11) ? b : "0");
    return put(o, at, n, "card", a);
}
// T365: a crash of OpenDSi itself (no game): 8 words of its own program around the crash
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os"))) static size_t text(char *o, size_t at, size_t n, const char *t, const char *rom)
{
    const char *p = rom[0] == '-' && !strncmp(t, "CODE ", 5) ? strstr(t, "words=") : NULL;
    return p ? words(o, at, n, "text", p + 6, false) : at;
}
COLD static size_t one(char *o, size_t n, char *rec, const char *ver, const char *rom)  // rec: the lines from EXCEPTION or HANG on
{
    char a[96], b[50], w[50]; size_t at = 0, k = 0; bool hang = false, fail = false;
    for (char *l = strtok(rec, "\n"); l; l = strtok(NULL, "\n")) {
        char *t = strchr(l, ' ');
        if (!t) continue;
        t++;
        if (!at) {
            hang = !strncmp(t, "HANG ", 5); fail = !strncmp(t, "FAIL ", 5);
            at = put(o, at, n, "ver", ver); at = put(o, at, n, "kind", fail && val(t, "kind", b, 9) ? b : hang ? "freeze" : "crash");
            at = game(o, at, n, rom); { const char *e = strrchr(rom, '.'); nds = e && !strcasecmp(e, ".nds"); }
            val(t, "cpu", b, sizeof(b)); snprintf(a, sizeof(a), "%s ", b);
            if (val(t, "kind", b, sizeof(b))) { strcat(a, b); strcat(a, " "); }
            val(t, "stage", b, sizeof(b)); strcat(a, b);
            if (fail) val(t, "why", a, 49);
            if (val(t, "info", b, 9) && strcmp(b, "00000000")) at = put(o, at, n, "info", b);
            if (val(t, "gpc", b, 9) && strcmp(b, "00000000")) at = put(o, at, n, "gpc", b);
            for (const char *p = a; *p && k < 48; p++) w[k++] = (char)(isalnum((u8)*p) || *p == ' ' || *p == '_' ? tolower((u8)*p) : '_');
            w[k] = 0;
            at = put(o, at, n, "why", w);
            at = put(o, at, n, "pc", val(t, "pc", b, 9) ? b : "");
            at = secs(o, at, n, l, t, b);
            __asm__ volatile(".space 72");
        } else if (!strncmp(t, "REGS ", 5)) {
            static const char *const r[16] = { "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "r15" };
            char s[16 * 9 + 1]; k = 0; s[0] = 0;
            for (int i = 0; i < 16; i++) k += (size_t)snprintf(s + k, sizeof(s) - k, "%s ", val(t, r[i], b, 9) && strlen(b) == 8 ? b : "00000000");
            at = words(o, at, n, "regs", s, false);
            if (val(t, "lr", b, 9) && strlen(b) == 8) at = put(o, at, n, "lr", b);
        } else if (!strncmp(t, "STACK ", 6)) { const char *p = strstr(t, "words="); if (p) at = words(o, at, n, "stack", p + 6, true); }
        else if (!strncmp(t, "GBA_HANG ", 9) && val(t, "pc", b, 9) && strlen(b) == 8) at = put(o, at, n, "gpc", b);
        else at = text(o, at, n, t, rom);
    }
    return at;
}
COLD int rep_next(char *out, size_t n, long *end)
{
    char m[16] = "", ver[12] = "", rom[256] = ""; int f; long at = 0, sz = log_size(); size_t r = 0;
    if (rep_on != 1 || !sz) return 0;
    if ((f = open(MARK, O_RDONLY)) >= 0) { if (read(f, m, 15) > 0) at = strtol(m, NULL, 10); close(f); }
    if (at > sz || at < 0) at = 0;                   // a new CRASH.LOG
    if (sz - at < 40 || (f = open(LOG_CRASH, O_RDONLY)) < 0) return 0;
    char *b = malloc(PART_MAX + 1);
    if (!b) { close(f); return 0; }
    long len = lseek(f, at, SEEK_SET) == at ? (long)read(f, b, PART_MAX) : 0;
    close(f);
    b[len > 0 ? len : 0] = 0;
    *end = at + (len > 0 ? len : sz - at);           // nothing useful in this part: over
    char *first = NULL, *stop = NULL;
    for (char *l = b; l && *l; l = strchr(l, '\n') ? strchr(l, '\n') + 1 : NULL) {
        char *t = strchr(l, ' '), *nl = strchr(l, '\n');
        if (!t || !nl || t > nl) continue;
        t++;
        bool ctx = !strncmp(t, "CONTEXT ", 8), bad = !strncmp(t, "EXCEPTION ", 10) || !strncmp(t, "HANG ", 5) || !strncmp(t, "FAIL ", 5);
        if (first && (ctx || bad)) { stop = l; break; }
        if (ctx) {
            *nl = 0; val(t, "ver", ver, sizeof(ver));
            char *p = strstr(t, " rom="); snprintf(rom, sizeof(rom), "%s", p ? p + 5 : "");         // a path can have spaces: to the end of the line
            *nl = '\n';
        }
        if (bad) first = l;
    }
    if (first) {
        if (stop) { *end = at + (stop - b); *stop = 0; }
        r = one(out, n, first, ver, rom);
        if (!ver[0]) r = 0;                          // which version: unknown
    }
    free(b);
    return (int)r ? 1 : -1;                          // -1: skip this part
}
