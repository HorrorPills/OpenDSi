// OpenDSi upload mode: the web server. Clean-room code (HTTP/1.1: RFC 9110, 9112).
//
// GET /                      the page (gzip, everything in one file: no internet needed)
// GET /check?name=N&size=B   may this file come? {"dir":..,"exists":0/1,"free":B} or {"error":..}
// PUT /file?name=N           the file. It goes to /OpenDSi/upload.part first and moves at the end: a broken upload changes nothing.
// GET /list?dir=D            the games, saves and folders of D: {"free":B,"files":[["name",bytes],..]}, a folder has -1
// GET /file?path=P           the file P, to keep a copy
// POST /delete?path=P&save=1 P goes; save=1: the save of this game too
// POST /rename?path=P&to=N   P gets the name N in the same folder; the save of a game gets the new name too
//
// A folder with some hundred games is slow: one search takes 0.5 s, a new name needs about 8 (gba_run.c, T133). So: one search for a check,
// the new name only once at the end, and the watchdog waits (crash_wd_pause).
//
// Safety: the mode runs only while its screen is open. It works in /roms/gba and /roms/nds and their folders only, with .gba, .nds and
// .sav files only (path_ok). Other websites cannot use it from the browser of the user: each change needs the header X-OpenDSi (a browser
// asks us first and gets no permission), and the Host must be our own address (no DNS tricks).
// Also builds on a computer for tests (UP_ROOT: the folder that stands for the card).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <malloc.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <stddef.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "upload.h"
#ifdef ARM9
#include <nds.h>
#include "crash.h"
#include "telemetry.h"
#include "../../common/odsi_shared.h"
#define UP_ROOT ""
#define UP_JNL ODSI_DIR "/save.jnl"
#define UP_TMP ODSI_DIR "/upload.part"
#define up_slow(on) (crash_wd_pause = (on))
#define up_yield() do { crash_main_beat++; cothread_yield(); } while (0)
#define close_socket closesocket
#else
#include "upload_host.h"
#endif

up_state_t up;
#define NC 4                    // connections: a browser opens some more than it uses
#define HDR 4096
#define BLK 65536               // bytes for one write to the card
typedef struct { int s, n; uint32_t t; bool end; char b[HDR + 1]; } conn_t;     // end: answered, the rest is read away until the browser closes
static conn_t *cn;
static int ls = -1;
static char my_ip[20];
static bool (*up_tick)(void);

static void nonblock(int s) { unsigned long on = 1; ioctl(s, FIONBIO, &on); }
static bool again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static bool put_all(int s, const void *d, size_t n)
{
    const char *p = d;
    for (uint32_t t = tm_ms(); n;) {
        int k = send(s, p, n, 0);
        if (k > 0) { p += k; n -= (size_t)k; t = tm_ms(); continue; }
        if (k == 0 || !again() || tm_ms() - t > 5000) return false;
        if (up_tick && !up_tick()) return false;
        up_yield();
    }
    return true;
}
static void answer(conn_t *c, const char *status, const char *type, const void *body, size_t n)
{
    char h[520];
    int k = snprintf(h, sizeof(h), "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n%s\r\n", status, type, (unsigned)n, body != up_page ? "" :
        "Content-Encoding: gzip\r\nContent-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; "
        "img-src data:; font-src data:; connect-src 'self'; form-action 'none'; base-uri 'none'; frame-ancestors 'none'\r\n");
    if (put_all(c->s, h, (size_t)k)) put_all(c->s, body, n);
    shutdown(c->s, SHUT_WR);
    c->end = true; c->t = tm_ms();
}
static void json(conn_t *c, const char *status, const char *s) { answer(c, status, "application/json", s, strlen(s)); }
static void fail(conn_t *c, const char *what) { char s[48]; snprintf(s, sizeof(s), "{\"error\":\"%s\"}", what); json(c, "200 OK", s); }

// ------------------------------------------------------------ names ----
static int hex(int c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
static bool arg_get(const char *q, const char *key, char *out, size_t max)       // a value of the query, %XX decoded
{
    size_t kl = strlen(key), n = 0;
    while (q && *q) {
        if (!strncmp(q, key, kl) && q[kl] == '=') {
            for (q += kl + 1; *q && *q != '&'; q++) {
                int v = (unsigned char)*q;
                if (v == '%') { int a = hex(q[1]), b = a < 0 ? -1 : hex(q[2]); if (b < 0) return false; v = a << 4 | b; q += 2; }
                if (!v || n + 1 >= max) return false;
                out[n++] = (char)v;
            }
            out[n] = 0;
            return true;
        }
        q = strchr(q, '&');
        if (q) q++;
    }
    return false;
}
static bool name_ok(const char *s)
{
    size_t n = strlen(s);
    if (n < 5 || n > 180 || s[0] == '.' || s[0] == ' ') return false;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        int more = *p < 0x80 ? 0 : *p >= 0xC2 && *p < 0xE0 ? 1 : *p >= 0xE0 && *p < 0xF0 ? 2 : *p >= 0xF0 && *p < 0xF5 ? 3 : -1;
        if (more < 0 || *p < 32 || *p == 127 || strchr("\\/:*?\"<>|", *p)) return false;
        while (more--) if ((*++p & 0xC0) != 0x80) return false;                    // UTF-8 only: FAT keeps 16-bit names
    }
    return true;
}
static bool there(const char *p) { struct stat s; return stat(p, &s) == 0; }
#define PMAX 230
static const char *place(const char *name, char *path, bool *old)                 // the path on the card; NULL: good, else what is wrong; old: a file is there
{
    if (!name_ok(name)) return "name";
    const char *e = name + strlen(name) - 4, *d = !strcasecmp(e, ".gba") ? "/roms/gba" : !strcasecmp(e, ".nds") ? "/roms/nds" : NULL;
    if (!d && strcasecmp(e, ".sav")) return "type";
    if (!d) {                                                                      // a save goes next to its game
        static const char *const f[2] = { "/roms/gba", "/roms/nds" }, *const x[2] = { ".gba", ".nds" };
        for (int i = 0; i < 2 && !d; i++) { snprintf(path, PMAX, UP_ROOT "%s/%.*s%s", f[i], (int)(e - name), name, x[i]); if (there(path)) d = f[i]; }
        if (!d) return "game";
    }
    snprintf(path, PMAX, UP_ROOT "%s/%s", d, name);
    struct stat s;
    *old = stat(path, &s) == 0;
    return *old && S_ISDIR(s.st_mode) ? "name" : NULL;
}
static uint64_t card_free(void) { struct statvfs v; return statvfs(UP_ROOT "/", &v) ? 0 : (uint64_t)v.f_bfree * v.f_frsize; }
#define SPARE (4u << 20)                                                          // stays free: saves and settings
// An unfinished save of path (gba_run.c): it must not come back over a new or deleted one (to: NULL), and it follows a new name.
static void journal_fix(const char *path, const char *to)
{
    static struct { uint32_t magic, bytes, crc, pad; char path[496]; } h;           // the header of gba_run.c
    int f = open(UP_JNL, O_RDWR);
    if (f < 0) return;
    if (read(f, &h, sizeof(h)) == (int)sizeof(h) && h.magic) {
        h.path[sizeof(h.path) - 1] = 0;
        const char *a = strrchr(h.path, '/'), *b = strrchr(path, '/');
        if (a && b && !strcasecmp(a, b)) { if (to) snprintf(h.path, sizeof(h.path), "%s", to + sizeof(UP_ROOT) - 1); else h.magic = 0; if (lseek(f, 0, SEEK_SET) == 0) (void)!write(f, &h, sizeof(h)); }
    }
    close(f);
}

static const char *type_of(const char *n)                                          // ".gba", ".nds", ".sav" or NULL
{
    static const char *const x[3] = { ".gba", ".nds", ".sav" };
    size_t l = strlen(n);
    for (int i = 0; i < 3; i++) if (l > 4 && !strcasecmp(n + l - 4, x[i])) return x[i];
    return NULL;
}
#define LONGP 700
// A path of the page: /roms/gba or /roms/nds, then plain names. dir: a folder, else one of our files. full: the path on the card.
static bool path_ok(const char *q, bool dir, char *full)
{
    char p[LONGP - 40];
    if (!arg_get(q, dir ? "dir" : "path", p, sizeof(p)) || (strncmp(p, "/roms/gba", 9) && strncmp(p, "/roms/nds", 9)) || (p[9] && p[9] != '/')) return false;
    if (!p[9]) { if (!dir) return false; }
    else for (char *s = p + 9; s; ) {
        char *e = strchr(s + 1, '/');
        size_t n = e ? (size_t)(e - s) - 1 : strlen(s + 1);
        if (!n || s[1] == '.' || s[n] == '.' || s[n] == ' ') return false;                // "", ".", "..", hidden, names that FAT would cut
        for (const unsigned char *c = (const unsigned char *)s + 1; c < (const unsigned char *)s + 1 + n; c++) if (*c < 32 || *c == 127 || strchr("\\:*?\"<>|", *c)) return false;
        s = e;
    }
    if (!dir && !type_of(p)) return false;
    snprintf(full, LONGP, UP_ROOT "%s", p);
    return true;
}
static bool save_of(const char *game, char *s)                                      // the save's path of a game; false: it is no game
{
    size_t l = strlen(game);
    memcpy(s, game, l + 1);
    if (!strcasecmp(s + l - 4, ".sav")) return false;
    memcpy(s + l - 4, ".sav", 4);
    return true;
}
static bool is_file(const char *p) { struct stat s; return stat(p, &s) == 0 && !S_ISDIR(s.st_mode); }

// One pass over a folder with the sizes. readdir gives no sizes, and stat searches the folder again for each file (minutes for some hundred
// games). So we ask the file system below it (FatFs in BlocksDS 1.25); the first file is compared with stat, another layout gives no sizes.
typedef struct { const char *name; uint32_t size; bool dir; } entry_t;
#ifdef ARM9
typedef struct { uint32_t size, cluster; uint16_t t[4]; uint8_t attr, drive; char alt[13], name[257]; } ffinfo_t;
_Static_assert(offsetof(ffinfo_t, name) == 31 && sizeof(ffinfo_t) == 288, "FILINFO");
extern int libnds_f_readdir(void *dir, ffinfo_t *fi);
static bool next(DIR *d, entry_t *e)
{
    static ffinfo_t i;
    if (libnds_f_readdir(d->dp, &i) || !i.name[0]) return false;
    e->name = i.name; e->size = i.size; e->dir = (i.attr & 16) != 0;
    return true;
}
#else
static bool next(DIR *d, entry_t *e)
{
    struct dirent *x = readdir(d); struct stat s;
    if (!x) return false;
    e->name = x->d_name; e->dir = fstatat(dirfd(d), x->d_name, &s, 0) == 0 && S_ISDIR(s.st_mode); e->size = (uint32_t)s.st_size;
    return true;
}
#endif

// --------------------------------------------------------- requests ----
static void do_list(conn_t *c, const char *q)
{
    char p[LONGP], full[LONGP + 260];
    if (!path_ok(q, true, p)) { fail(c, "name"); return; }
    DIR *d = opendir(p);
    if (!d) { fail(c, "gone"); return; }
    uint32_t t0 = tm_ms();
    size_t cap = 32768, n = 0; char *b = malloc(cap); int files = 0; bool sizes = true, seen = false; entry_t e;
    if (b) n = (size_t)snprintf(b, cap, "{\"free\":%llu,\"files\":[", (unsigned long long)card_free());
    while (b && next(d, &e)) {
        if (e.name[0] == '.' || (!e.dir && !type_of(e.name)) || strpbrk(e.name, "\"\\")) continue;
        if (!e.dir && !seen) { struct stat s; seen = true; snprintf(full, sizeof(full), "%s/%s", p, e.name); sizes = stat(full, &s) == 0 && (uint32_t)s.st_size == e.size; }
        if (cap - n < strlen(e.name) + 40) { char *x = realloc(b, cap *= 2); if (!x) break; b = x; }
        n += (size_t)snprintf(b + n, cap - n, "%s[\"%s\",%lld]", files++ ? "," : "", e.name, e.dir ? -1ll : sizes ? (long long)e.size : 0ll);
        if (!(files & 15)) up_yield();
    }
    closedir(d);
    BOOTLOG("UPLOAD", "list files=%d bytes=%lu ms=%lu sizes=%d", files, (unsigned long)n, (unsigned long)(tm_ms() - t0), sizes);
    if (!b) { fail(c, "card"); return; }
    memcpy(b + n, "]}", 3);
    answer(c, "200 OK", "application/json", b, n + 2);
    free(b);
}
static void done(conn_t *c) { char s[48]; up.changed = true; snprintf(s, sizeof(s), "{\"ok\":1,\"free\":%llu}", (unsigned long long)card_free()); json(c, "200 OK", s); }
#ifdef ARM9
#define COLD __attribute__((noinline, section(".latez")))
#else
#define COLD
#endif
COLD static bool drop_save(const char *s)                                                // also the copies of an interrupted save (gba_run.c): they would come back
{
    char x[LONGP + 4];
    journal_fix(s, NULL);
    if (is_file(s) && remove(s)) return false;
    snprintf(x, sizeof(x), "%s.new", s); remove(x);
    snprintf(x, sizeof(x), "%s.old", s); remove(x);
    return true;
}
COLD bool up_has_save(const char *game) { char s[LONGP]; return strlen(game) < LONGP && type_of(game) && save_of(game, s) && is_file(s); }
COLD int up_delete(const char *p, bool save)                                             // from the page and from the game list
{
    char s[LONGP];
    if (strlen(p) >= LONGP) return 1;
    bool game = !type_of(p) || save_of(p, s);
    if (!game) return drop_save(p) ? 0 : 1;
    if (is_file(p) && remove(p)) return 1;
    up_moved(p + sizeof(UP_ROOT) - 1, NULL);
    BOOTLOG("UPLOAD", "deleted game=1 save=%d", save);
    return save && type_of(p) && !drop_save(s) ? 2 : 0;
}
static void do_delete(conn_t *c, const char *q)
{
    char p[LONGP], v[4];
    if (!path_ok(q, false, p)) { fail(c, "name"); return; }
    if (!is_file(p)) { fail(c, "gone"); return; }
    int r = up_delete(p, arg_get(q, "save", v, sizeof(v)) && v[0] == '1');
    if (r) { up.changed |= r == 2; fail(c, "card"); return; }
    done(c);
}
static void do_rename(conn_t *c, const char *q)
{
    char p[LONGP], s[LONGP], to[200], np[LONGP], ns[LONGP];
    if (!path_ok(q, false, p) || !arg_get(q, "to", to, sizeof(to)) || !name_ok(to) || strcasecmp(to + strlen(to) - 4, type_of(p))) { fail(c, "name"); return; }
    if (!is_file(p)) { fail(c, "gone"); return; }
    int dir = (int)(strrchr(p, '/') - p) + 1;
    if (snprintf(np, sizeof(np), "%.*s%s", dir, p, to) >= (int)sizeof(np)) { fail(c, "name"); return; }
    bool same = !strcasecmp(p, np), save = save_of(p, s) && is_file(s);                // same: only other capital letters
    save_of(np, ns);
    if (!same && (there(np) || (save && there(ns)))) { fail(c, "exists"); return; }
    if (rename(p, np)) { fail(c, "card"); return; }
    if (save && rename(s, ns)) { rename(np, p); fail(c, "card"); return; }            // both or none
    if (save || !strcasecmp(p + strlen(p) - 4, ".sav")) journal_fix(save ? s : p, save ? ns : np);
    up_moved(p + sizeof(UP_ROOT) - 1, np + sizeof(UP_ROOT) - 1);
    BOOTLOG("UPLOAD", "renamed save=%d", save);
    done(c);
}
static void do_get(conn_t *c, const char *q)
{
    char p[LONGP], h[200];
    struct stat st;
    const bool lg = false;
    if ((!lg && !path_ok(q, false, p)) || stat(p, &st) || S_ISDIR(st.st_mode)) { answer(c, "404 Not Found", "text/plain", "Not found", 9); return; }
    char *buf = memalign(32, BLK);
    int f = buf ? open(p, O_RDONLY) : -1;
    if (f < 0) { free(buf); answer(c, "500 Internal Server Error", "text/plain", "SD card", 7); return; }
    snprintf(up.name, sizeof(up.name), "%.99s", strrchr(p, '/') + 1);
    up.size = (uint32_t)st.st_size; up.done = up.kbs = 0; up.last = false; up.busy = up.out = true;
    uint32_t t0 = tm_ms();
    int k = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\nContent-Length: %lu\r\nContent-Disposition: attachment\r\n"
        "Connection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n\r\n", (unsigned long)up.size);
    bool ok = put_all(c->s, h, (size_t)k);
    while (ok && up.done < up.size) {
        uint32_t n = up.size - up.done > BLK ? BLK : up.size - up.done;
        if (read(f, buf, n) != (int)n || !put_all(c->s, buf, n)) { ok = false; break; }   // a broken download: the browser sees too few bytes
        up.done += n;
        up.kbs = (uint32_t)((uint64_t)up.done * 1000 / 1024 / (tm_ms() - t0 + 1));
        if (up_tick && !up_tick()) ok = false;
    }
    close(f); free(buf);
    up.busy = up.out = false;
    BOOTLOG("UPLOAD", "sent size=%lu ms=%lu ok=%d", (unsigned long)up.size, (unsigned long)(tm_ms() - t0), ok);
    if (!ok) { close_socket(c->s); c->s = -1; c->n = 0; return; }                       // no clean end: the browser must not take it as complete
    shutdown(c->s, SHUT_WR);
    c->end = true; c->t = tm_ms();
}
static void do_check(conn_t *c, const char *q)
{
    char name[200], path[PMAX], n[16], s[120];
    bool old;
    if (!arg_get(q, "name", name, sizeof(name))) { fail(c, "name"); return; }
    const char *bad = place(name, path, &old);
    if (bad) { fail(c, bad); return; }
    uint64_t size = arg_get(q, "size", n, sizeof(n)) ? strtoull(n, NULL, 10) : 0, fr = card_free();
    if (size >= 0xFFFFFFFFull || size + SPARE > fr) { fail(c, "space"); return; }
    snprintf(s, sizeof(s), "{\"dir\":\"%s\",\"exists\":%d,\"free\":%llu}", strstr(path, "/roms/gba/") ? "/roms/gba" : "/roms/nds", old, (unsigned long long)fr);
    json(c, "200 OK", s);
}
static void do_file(conn_t *c, const char *q, int hn, uint64_t size, bool cont)     // hn: length of the head, the first bytes of the file can follow it
{
    char name[200], path[PMAX];
    bool old;
    if (!arg_get(q, "name", name, sizeof(name))) { fail(c, "name"); return; }
    const char *bad = place(name, path, &old);
    if (!bad && (size >= 0xFFFFFFFFull || size + SPARE > card_free())) bad = "space";
    if (bad) { fail(c, bad); return; }
    unsigned char *buf = memalign(32, BLK);
    int f = buf ? open(UP_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0666) : -1;
    if (f < 0) { free(buf); fail(c, "card"); return; }
    if (cont) put_all(c->s, "HTTP/1.1 100 Continue\r\n\r\n", 25);
    snprintf(up.name, sizeof(up.name), "%.99s", name);
    up.size = (uint32_t)size; up.done = up.kbs = 0; up.busy = true; up.last = false;
    uint32_t t0 = tm_ms(), last = t0, seen = t0, tw = 0, crc = 0, n = (uint32_t)(c->n - hn);
    if (n > size) n = (uint32_t)size;
    memcpy(buf, c->b + hn, n);
    up.done = n;
    const char *why = NULL;
    while (!why) {
        if (n == BLK || up.done == up.size) {
            if (n) { uint32_t t = tm_ms(); crc = odsi_crc32(crc, buf, n); if (write(f, buf, n) != (int)n) { why = "card"; break; } tw += tm_ms() - t; }
            n = 0;
            if (up.done == up.size) break;
            last = tm_ms();                                                         // the time of the card does not count as silence
        }
        uint32_t want = BLK - n, now;
        if (want > up.size - up.done) want = up.size - up.done;
        int k = recv(c->s, buf + n, want, 0);
        now = tm_ms();
        if (k > 0) { n += (uint32_t)k; up.done += (uint32_t)k; last = now; }
        else if (k == 0 || !again() || now - last > 15000) why = "lost";
        else up_yield();
        if (now - seen >= 30) { seen = now; up.kbs = (uint32_t)((uint64_t)up.done * 1000 / 1024 / (now - t0 + 1)); if (up_tick && !up_tick()) why = "stopped"; }
    }
    if (close(f) && !why) why = "card";
    free(buf);
    if (!why) {
        size_t l = strlen(path);
        if (!strcasecmp(path + l - 4, ".sav")) journal_fix(path, NULL);
        up.last = true; last = tm_ms();
        if (up_tick) up_tick();                                                     // the screen shows the end of the work: the next step can take some seconds
        if (old) remove(path);
        if (rename(UP_TMP, path)) why = "card";
    }
    if (why) remove(UP_TMP);
    up.busy = false;
    BOOTLOG("UPLOAD", "size=%lu ms=%lu card_ms=%lu name_ms=%lu crc=%08lx result=%s", (unsigned long)up.size, (unsigned long)(tm_ms() - t0), (unsigned long)tw, (unsigned long)(why ? 0 : tm_ms() - last), (unsigned long)crc, why ? why : "ok");
    if (why) { fail(c, why); return; }
    up.files++; up.changed = true;
    char s[64]; snprintf(s, sizeof(s), "{\"ok\":1,\"crc\":%lu}", (unsigned long)crc);
    json(c, "200 OK", s);
}
static const char *head_get(const char *h, const char *key, char *out, size_t max)   // a head line's value ("": not there)
{
    size_t kl = strlen(key);
    out[0] = 0;
    for (const char *p = strstr(h, "\r\n"); p && p[2] != '\r'; p = strstr(p + 2, "\r\n"))
        if (!strncasecmp(p + 2, key, kl) && p[2 + kl] == ':') {
            const char *v = p + 3 + kl; size_t n = 0;
            while (*v == ' ' || *v == '\t') v++;
            while (*v && *v != '\r' && n + 1 < max) out[n++] = *v++;
            while (n && out[n - 1] == ' ') n--;
            out[n] = 0;
            break;
        }
    return out;
}
static void serve(conn_t *c, int hn)
{
    char v[64], *b = c->b;
    head_get(b, "Host", v, sizeof(v));
    char *port = strchr(v, ':'); if (port) *port = 0;
    if (strcmp(v, my_ip)) { answer(c, "403 Forbidden", "text/plain", "Use the address on the screen of the DSi.", 41); return; }
    char *u = strchr(b, ' '), *e = u ? strchr(u + 1, ' ') : NULL, *cr = strstr(b, "\r\n");
    if (!u || !e || e > cr || u[1] != '/') { answer(c, "400 Bad Request", "text/plain", "Bad request", 11); return; }
    char host_len[24], cont[24], own[8];
    head_get(b, "Content-Length", host_len, sizeof(host_len)); head_get(b, "Expect", cont, sizeof(cont)); head_get(b, "X-OpenDSi", own, sizeof(own));
    *u++ = 0; *e = 0;
    char *q = strchr(u, '?'); if (q) *q++ = 0;
    bool get = !strcmp(b, "GET");
    if (get && !strcmp(u, "/")) { up.seen++; answer(c, "200 OK", "text/html; charset=utf-8", up_page, up_page_n); }
    else if (get && !strcmp(u, "/check")) do_check(c, q);
    else if (get && !strcmp(u, "/list")) do_list(c, q);
    else if (get && !strcmp(u, "/file")) do_get(c, q);
    else if (!strcmp(b, "POST") && (!strcmp(u, "/delete") || !strcmp(u, "/rename"))) {
        if (!own[0]) answer(c, "403 Forbidden", "text/plain", "Forbidden", 9);
        else if (u[1] == 'd') do_delete(c, q);
        else do_rename(c, q);
    }
    else if (!strcmp(b, "PUT") && !strcmp(u, "/file")) {
        if (!own[0]) answer(c, "403 Forbidden", "text/plain", "Forbidden", 9);
        else if (host_len[0] < '0' || host_len[0] > '9') answer(c, "411 Length Required", "text/plain", "Length required", 15);
        else do_file(c, q, hn, strtoull(host_len, NULL, 10), cont[0] != 0);
    } else answer(c, "404 Not Found", "text/plain", "Not found", 9);
}

// ----------------------------------------------------------- server ----
static void drop(conn_t *c) { if (c->s >= 0) close_socket(c->s); c->s = -1; c->n = 0; c->end = false; }
bool up_open(const char *ip, int port, bool (*tick)(void))
{
    up_close();
    memset(&up, 0, sizeof(up));
    snprintf(my_ip, sizeof(my_ip), "%s", ip); up_tick = tick;
    cn = calloc(NC, sizeof(conn_t));
    if (!cn) return false;
    for (int i = 0; i < NC; i++) cn[i].s = -1;
    ls = socket(AF_INET, SOCK_STREAM, 0);
    int on = 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(port);
    if (ls >= 0) setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    if (ls < 0 || bind(ls, (struct sockaddr *)&a, sizeof(a)) || listen(ls, NC)) { up_close(); return false; }
    nonblock(ls);
    return true;
}
#ifdef ARM9
#include <nds/fifomessages.h>
#define UP_COLD __attribute__((noinline, long_call, section(".twl.text")))
UP_COLD static void up_work(bool on)                             // with the lid closed the console must not sleep in the middle of a file (the ARM7 looks at the lid)
{
    fifoSendValue32(FIFO_PM, on ? PM_REQ_SLEEP_DISABLE : PM_REQ_SLEEP_ENABLE);
    up_slow(on);
}
#else
#define up_work up_slow
#endif
void up_poll(void)
{
    if (!cn) return;
    for (int r = 0; r < NC; r++) {                                                // a free place, or the oldest connection that says nothing
        int i = 0, k = -1;
        // (it must have had its time: 0.3 s for a first byte, 1 s for the end of an answer; the others wait in the queue of the network stack)
        while (i < NC && cn[i].s >= 0) { if ((!cn[i].n || cn[i].end) && tm_ms() - cn[i].t > (cn[i].end ? 1000 : 300) && (k < 0 || (int32_t)(cn[i].t - cn[k].t) < 0)) k = i; i++; }
        if (i == NC) i = k;
        int s = i < 0 ? -1 : accept(ls, NULL, NULL);
        if (s < 0) break;
        drop(&cn[i]);
        nonblock(s);
        cn[i].s = s; cn[i].t = tm_ms();
    }
    for (int i = 0; i < NC; i++) {
        conn_t *c = &cn[i];
        if (c->s < 0) continue;
        uint32_t age = tm_ms() - c->t;
        if (c->end) {
            char x[256]; int k = 0;
            for (int r = 0; r < 16 && (k = recv(c->s, x, sizeof(x), 0)) > 0; r++) ;
            if (k == 0 || (k < 0 && !again()) || age > 2000) drop(c);
            continue;
        }
        int k = recv(c->s, c->b + c->n, (size_t)(HDR - c->n), 0);
        if (k == 0 || (k < 0 && !again())) { drop(c); continue; }
        if (k < 0) { if (age > (c->n ? 5000 : 3000)) drop(c); continue; }             // opened in advance and not used: the place is for others
        c->n += k; c->b[c->n] = 0;
        if (c->b[0] < 'A' || c->b[0] > 'Z') { drop(c); continue; }                      // not HTTP
        char *e = strstr(c->b, "\r\n\r\n");
        if (e) { up_work(true); serve(c, (int)(e - c->b) + 4); up_work(false); }      // up to a whole file
        else if (c->n == HDR) answer(c, "431 Request Header Fields Too Large", "text/plain", "Too large", 9);
    }
}
void up_close(void)
{
    if (cn) for (int i = 0; i < NC; i++) drop(&cn[i]);
    free(cn); cn = NULL;
    if (ls >= 0) close_socket(ls);
    ls = -1;
}
