// OpenDSi upload mode: the web server. Clean-room code (HTTP/1.1: RFC 9110, 9112).
//
// GET /                      the page (gzip, everything in one file: no internet needed)
// GET /check?name=N&size=B   may this file come? {"dir":..,"exists":0/1,"free":B} or {"error":..}
// PUT /file?name=N           the file. It goes to /OpenDSi/upload.part first and moves at the end: a broken upload changes nothing.
//
// A folder with some hundred games is slow: one search takes 0.5 s, a new name needs about 8 (gba_run.c, T133). So: one search for a check,
// the new name only once at the end, and the watchdog waits (crash_wd_pause).
//
// Safety: the mode runs only while its screen is open. Files go to /roms/gba and /roms/nds only, by their type; a name can hold no
// folder. Other websites cannot use it from the browser of the user: a file needs the header X-OpenDSi (a browser asks us first and
// gets no permission), and the Host must be our own address (no DNS tricks).
// Also builds on a computer for tests (UP_ROOT: the folder that stands for the card).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <malloc.h>
#include <errno.h>
#include <fcntl.h>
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
#define HDR 2048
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
        if (up_tick) up_tick();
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
static void journal_drop(const char *path)                                        // an unfinished old save must not come back over the new one
{
    static struct { uint32_t magic, bytes, crc, pad; char path[496]; } h;           // the header of gba_run.c
    int f = open(UP_JNL, O_RDWR);
    if (f < 0) return;
    if (read(f, &h, sizeof(h)) == (int)sizeof(h) && h.magic) {
        h.path[sizeof(h.path) - 1] = 0;
        const char *a = strrchr(h.path, '/'), *b = strrchr(path, '/');
        if (a && b && !strcasecmp(a, b)) { h.magic = 0; if (lseek(f, 0, SEEK_SET) == 0) (void)!write(f, &h, sizeof(h)); }
    }
    close(f);
}

// --------------------------------------------------------- requests ----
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
        if (!strcasecmp(path + l - 4, ".sav")) journal_drop(path);
        up.last = true; last = tm_ms();
        if (up_tick) up_tick();                                                     // the screen shows the end of the work: the next step can take some seconds
        if (old) remove(path);
        if (rename(UP_TMP, path)) why = "card";
    }
    if (why) remove(UP_TMP);
    up.busy = false;
    BOOTLOG("UPLOAD", "size=%lu ms=%lu card_ms=%lu name_ms=%lu crc=%08lx result=%s", (unsigned long)up.size, (unsigned long)(tm_ms() - t0), (unsigned long)tw, (unsigned long)(why ? 0 : tm_ms() - last), (unsigned long)crc, why ? why : "ok");
    if (why) { fail(c, why); return; }
    up.files++;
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
void up_poll(void)
{
    if (!cn) return;
    for (int r = 0; r < NC; r++) {                                                // a free place, or the oldest connection that says nothing
        int i = 0, k = -1;
        while (i < NC && cn[i].s >= 0) { if ((!cn[i].n || cn[i].end) && (k < 0 || (int32_t)(cn[i].t - cn[k].t) < 0)) k = i; i++; }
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
        if (e) { up_slow(true); serve(c, (int)(e - c->b) + 4); up_slow(false); }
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
