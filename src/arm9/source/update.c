// OpenDSi updater, the part in the program. Clean-room code. The HTTPS client and the check of the signature are a module (updater/): it lies in
// the file system of OpenDSi.nds and is in memory only while it works. So a start and a game lose no time and no memory.
// Install: /OpenDSi/update.part gets the new program and its signature is checked from the card. Then the old file becomes /OpenDSi/old.nds, the new
// one takes its name, and the console restarts. The new version deletes old.nds at its first check: until then a user can still start it.
#include <nds.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <dswifi9.h>
#include "update.h"
#include "clock.h"
#include "crash.h"
#include "net.h"
#include "report.h"
#include "telemetry.h"
#include "../../updater/upd.h"
#include "../../common/odsi_shared.h"
#define PART ODSI_DIR "/update.part"
#define OLD  ODSI_DIR "/old.nds"
#define WB   32768u
bool upd_off; int ui_dark;     // settings (here: the picture data of the GBA keeps its place)
volatile int upd_state; char upd_ver[16]; volatile uint32_t upd_got, upd_size; int upd_err;
static const char *self; static volatile bool run, stop; static int fd; static u8 *wb; static u32 wn; static const uint32_t *api_size;

static void rest(void) { crash_main_beat++; cothread_yield(); }
static bool ready(int s, bool wr, u32 ms)                 // waits until the connection can send or has data
{
    for (u32 t0 = tm_ms(); !stop && tm_ms() - t0 < ms; rest()) {
        fd_set f; FD_ZERO(&f); FD_SET(s, &f); struct timeval tv = { 0, 0 };
        if (select(s + 1, wr ? NULL : &f, wr ? &f : NULL, NULL, &tv) > 0) return true;
    }
    return false;
}
// Name lookup (DNS, RFC 1035): one UDP question for an IPv4 address. Our build of the Wi-Fi library has no DNS (memory). First the router, then
// two public servers. 0: no answer.
static u32 lookup(const char *host)
{
    static const char *const pub[] = { "1.1.1.1", "8.8.8.8" };
    u8 q[300], *w = q + 12; struct in_addr gw, x[3]; u32 ip = 0; u16 id = (u16)(tm_us() * 40503u >> 7);
    if (strlen(host) > 200) return 0;
    memset(q, 0, 12); q[0] = (u8)(id >> 8); q[1] = (u8)id; q[2] = 1; q[5] = 1;         // recursion wanted, one question
    for (const char *h = host; *h;) { int n = (int)strcspn(h, "."); *w++ = (u8)n; memcpy(w, h, (size_t)n); w += n; h += n; if (*h) h++; }
    memcpy(w, "\0\0\1\0\1", 5); w += 5;
    Wifi_GetIPInfo(&gw, &x[0], &x[1], &x[2]);
    int s = socket(AF_INET, SOCK_DGRAM, 0); unsigned long nb = 1;
    if (s < 0) return 0;
    ioctl(s, FIONBIO, &nb);
    for (int k = 0; k < 6 && !ip && !stop; k++) {
        struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(53);
        a.sin_addr.s_addr = k % 3 ? inet_addr(pub[k % 3 - 1]) : gw.s_addr;
        if (!a.sin_addr.s_addr || sendto(s, q, (size_t)(w - q), 0, (struct sockaddr *)&a, sizeof(a)) < 0) continue;
        u8 r[600]; int n;
        while (!ip && ready(s, false, 1500) && (n = recvfrom(s, r, sizeof(r), 0, NULL, NULL)) > 0) {
            if (n < w - q || r[0] != q[0] || r[1] != q[1] || !(r[2] & 0x80)) continue;
            int o = (int)(w - q);                                                     // the answers: name, type, class, time, length, data
            for (int c = r[6] << 8 | r[7]; c > 0 && o < n; c--) {
                while (o < n && r[o] && r[o] < 0xC0) o += r[o] + 1;
                o += o < n && r[o] ? 2 : 1;
                if (o + 10 > n) break;
                int l = r[o + 8] << 8 | r[o + 9];
                if (r[o] == 0 && r[o + 1] == 1 && l == 4 && o + 14 <= n) { memcpy(&ip, r + o + 10, 4); break; }
                o += 10 + l;
            }
            if (!ip) break;                                                           // an answer without an address: the next server
        }
    }
    closesocket(s);
    return ip;
}
static int u_dial(const char *host)
{
    if (!net_online()) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(443);
#ifdef ODSI_UPDHOST                                       // a test build only: a server on the development computer
    a.sin_port = htons(4443); a.sin_addr.s_addr = inet_addr(ODSI_UPDHOST); (void)host;
#else
    u32 ip = lookup(host);
    if (!ip || stop) return -1;
    a.sin_addr.s_addr = ip;
#endif
    int s = socket(AF_INET, SOCK_STREAM, 0); unsigned long nb = 1;
    if (s < 0) return -1;
    ioctl(s, FIONBIO, &nb);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) && errno != EINPROGRESS) { closesocket(s); return -1; }
    int e = 0; socklen_t l = sizeof(e);
    if (!ready(s, true, 10000) || getsockopt(s, SOL_SOCKET, SO_ERROR, &e, &l) || e) { closesocket(s); return -1; }
    return s;
}
static int u_send(int s, const void *p, int n) { return ready(s, true, 10000) ? (int)send(s, p, (size_t)n, 0) : -1; }
static int u_recv(int s, void *p, int n) { return ready(s, false, 15000) ? (int)recv(s, p, (size_t)n, 0) : -1; }
static void u_hang(int s) { closesocket(s); }
static bool flush(void) { u32 n = wn; wn = 0; return !n || write(fd, wb, n) == (ssize_t)n; }
static int u_sink(const void *p, uint32_t n)
{
    const u8 *q = p;
    upd_got += n; upd_size = api_size ? *api_size : 0;
    while (n) { u32 k = WB - wn < n ? WB - wn : n; memcpy(wb + wn, q, k); wn += k; q += k; n -= k; if (wn == WB && !flush()) return 0; }
    return !stop;
}
static int u_back(void *p, uint32_t n) { rest(); return stop ? -1 : (int)read(fd, p, n); }

// The module: the first file in the file system of our own .nds. *mem: free it after the work.
static upd_fn_t module(void **mem)
{
    u32 h[20], e[2], m[4]; u8 *b = NULL; upd_fn_t fn = NULL;
    int f = open(self, O_RDONLY);
    *mem = NULL;
    if (f < 0) return NULL;
    if (read(f, h, 80) == 80 && h[19] >= 8 && lseek(f, (off_t)h[18], SEEK_SET) > 0 && read(f, e, 8) == 8 &&
        lseek(f, (off_t)e[0], SEEK_SET) > 0 && read(f, m, 16) == 16 && m[0] == UPD_MAGIC && m[1] < 32768 && m[2] < 4096) {
        u32 n = m[1] * 4 + m[2] * 2, s = 0, *w;
        b = memalign(32, (n + 63) & ~31u); w = (u32 *)(void *)b;
        if (b && read(f, b, n) == (ssize_t)n) {
            for (u32 i = 0; i < n / 4; i++) s += w[i];
            if (s == m[3]) {
                const u16 *r = (const u16 *)(void *)(w + m[1]);
                for (u32 i = 0; i < m[2]; i++) if (r[i] < m[1]) w[r[i]] += (u32)(uintptr_t)b;
                ((u32 *)b)[1] = (u32)(uintptr_t)rest;                    // the breaks in the key calculation
                DC_FlushRange(b, n); IC_InvalidateRange(b, n);
                fn = (upd_fn_t)(uintptr_t)w[0];
            }
        }
    }
    close(f);
    if (!fn) { free(b); return NULL; }
    *mem = b;
    return fn;
}
static bool newer(const char *a, const char *b)           // 0.5.10 is newer than 0.5.9
{
    for (int i = 0; i < 3; i++) {
        unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
        if (x != y) return x > y;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return false;
}
static int install(upd_fn_t fn, upd_api_t *a)
{
    int r; struct stat s;
    upd_got = 0; wn = 0; strcpy(a->ver, upd_ver);
    wb = memalign(32, WB);
    if (!wb) return UE_CARD;
    fd = open(PART, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    r = fd < 0 ? UE_CARD : fn(a, UPD_LOAD);
    if (fd >= 0) { if (!r && !flush()) r = UE_CARD; if (close(fd) && !r) r = UE_CARD; }
    free(wb); wb = NULL;
    if (r) return r;
    upd_state = UPS_CHECK;
    if (stat(PART, &s) || (u32)s.st_size != a->size) return UE_CARD;
    fd = open(PART, O_RDONLY);
    if (fd < 0) return UE_CARD;
    r = fn(a, UPD_VERIFY); close(fd);
    if (r) return r;
    if (strcmp(a->ver, upd_ver) || !newer(a->ver, ODSI_VERSION)) return UE_FILE;
    if (stop) return UE_STOP;
    remove(OLD);
    if (rename(self, OLD)) return UE_CARD;
    if (rename(PART, self)) { rename(OLD, self); return UE_CARD; }
    return UE_OK;
}
// The problem reports (report.c): after the check for an update, the same module and the same memory.
#define RELAY "https://opendsi-reports.opendsi.workers.dev/r"
__attribute__((noinline, section(".latez"))) static void reports(upd_fn_t fn, upd_api_t *a)
{
    char *o = malloc(1500); long end; int k = 0, sent = 0;
    for (int i = 0; o && !stop && i < 40 && sent < 4 && (k = rep_next(o, 1500, &end)); i++, rest()) {
        if (k > 0) {
            u32 t0 = tm_ms(); a->url = RELAY; a->text = o;
            int r = fn(a, UPD_REPORT);
            a->text = NULL;
            BOOTLOG("REPORT", "result=%d http=%d tls=%d bytes=%u ms=%lu", r, a->status, a->tls, (unsigned)strlen(o), (unsigned long)(tm_ms() - t0));
            if (r && a->status != 400 && a->status != 413) break;        // not sent: at the next start
            sent++;
        }
        rep_done(end);
    }
    free(o);
}
static int thread(void *arg)
{
    bool inst = arg != NULL; int r = UE_STOP; void *mod = NULL; upd_api_t *a = NULL; upd_fn_t fn; u32 t0 = tm_ms();
    if (!inst) {
        while (!stop && !(net_online() && clock_state()) && tm_ms() - t0 < 120000) rest();       // after the clock: one after the other
        if (stop || !net_online()) goto end;
        struct stat s; if (!stat(OLD, &s)) BOOTLOG("UPDATE", "old_file_removed=%d", remove(OLD) == 0);
        rest(); remove(PART); rest();
    }
    r = UE_CARD; fn = module(&mod); rest(); a = calloc(1, sizeof(*a) + UPD_MEM); rest();
    if (fn && a) {
        *a = (upd_api_t){ .dial = u_dial, .send = u_send, .recv = u_recv, .hang = u_hang, .sink = u_sink, .back = u_back, .mem = a + 1, .repo = "/HorrorPills/OpenDSi" };
        for (int i = 0; i < 8; i++) { a->seed[i] = tm_us() * 2654435761u ^ (u32)time(NULL) ^ (u32)REG_VCOUNT << 20 ^ crash_main_beat << i; rest(); }
        t0 = tm_ms(); api_size = &a->size;
        r = inst ? install(fn, a) : upd_off ? UE_OK : fn(a, UPD_LATEST);
        upd_size = a->size;
        if (!inst && !r && newer(a->ver, ODSI_VERSION)) { strcpy(upd_ver, a->ver); upd_state = UPS_NEW; }
        BOOTLOG("UPDATE", "%s result=%d http=%d tls=%d version=%.15s bytes=%lu ms=%lu", inst ? "install" : "check", r, a->status, a->tls, a->ver, (unsigned long)upd_got, (unsigned long)(tm_ms() - t0));
        if (!inst && rep_on == 1) reports(fn, a);
    } else BOOTLOG("UPDATE", "module=%d memory=%d self=%s", fn != NULL, a != NULL, self);
    api_size = NULL; free(a); free(mod);
end:
    if (inst) { if (stop) r = UE_STOP; if (r) remove(PART); upd_err = r; upd_state = r ? UPS_FAIL : UPS_DONE; }
    run = false;
    return 0;
}
static bool begin(void *arg)
{
    if (run) return false;
    run = true; stop = false;
    if (cothread_create(thread, arg, 16384, COTHREAD_DETACHED) >= 0) return true;
    run = false;
    return false;
}
void upd_check(const char *path)
{
    static bool once;
    if (once || (upd_off && rep_on != 1) || !isDSiMode() || !path[0] || !net_ui_state()) return;      // Wi-Fi is off: nothing to ask
    self = path; once = begin(NULL);
}
bool upd_install(void) { upd_got = upd_size = 0; upd_state = UPS_LOAD; if (begin((void *)(uintptr_t)1)) return true; upd_err = UE_CARD; upd_state = UPS_FAIL; return false; }
void upd_stop(void) { stop = true; for (u32 t = tm_ms(); run && tm_ms() - t < 3000;) rest(); }
