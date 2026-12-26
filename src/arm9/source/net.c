// OpenDSi Wi-Fi debug link. Clean-room code.
//
// The DSi dials the Mac (host.cfg). The Mac tool sends one command per line.
// Commands: PING, LS, GET, PUT, RM, RUN, CRASH, SCREEN, REBOOT, BYE.
#include <nds.h>
#include <dswifi9.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <arpa/inet.h>

#include <dirent.h>
#include <stdarg.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../common/odsi_shared.h"
#include "crash.h"
#include "net.h"
#include "clock.h"
#include "telemetry.h"

#define HOST_CFG ODSI_DIR "/host.cfg"
#define WIFI_CFG ODSI_DIR "/wifi.cfg"
#define RETRY_MS 3000

typedef enum {
    NS_OFF, NS_INIT, NS_SCAN, NS_RETRY, NS_ASSOC, NS_CONNECT, NS_CONNECTING, NS_LINKED, NS_FAILED
} net_state_t;

static net_state_t st = NS_OFF;
static bool init_failed;               // Wi-Fi hardware did not start (not: no host.cfg)
static char cfg_host[64] = "";
static int cfg_port = 7777;
static bool cfg_wifi_on;               // wifi.cfg wifi=on: the user wants Wi-Fi (internet clock). host.cfg: development link to a computer
static bool serving;                   // upload mode (upload.c): no link to a computer
static bool ui_busy;                   // the Wi-Fi screen scans or joins: no retries of our own
static char cfg_ssid[33] = "";
static char cfg_pass[65] = "";
static char cfg_ip[20] = "", cfg_gw[20] = "", cfg_mask[20] = "255.255.255.0", cfg_dns[20] = "";
static int sock = -1;
static uint32_t next_try_ms;
static uint32_t scan_start_ms;
static int scan_fails;
static Wifi_AccessPoint last_ap;   // AP record from the last good scan
static bool have_ap;
static char rxbuf[600];
static int rxlen;
static char status_text[64] = "off";

// Network watchdog: no sign of a working network (link to the Mac, or a
// refused connect = the host answered) for net_wd_ms while Wi-Fi is active
// (not paused for a game, not quiet): restart the console. A wedged Wi-Fi
// stack otherwise needs a power cycle by hand (2026-11-27 night: 4 h lost).
static uint32_t alive_ms;
uint32_t net_wd_ms = 3 * 60 * 1000;     // DEV: NETWD s (0 = off). A rejoin after a run takes ~10 s
static void net_alive(void) { alive_ms = tm_ms(); }

// Restart the console; does not return. systemReboot() only sends a FIFO
// request to ARM7 and returns: ask 3 times 5 s apart (main beat kept), then
// stop the main beat: the ARM9 hang path and the ARM7 watchdog (I2C restart,
// ODSI_WD7_S) restart the console. Unlaunch then starts boot.nds.
static void net_reboot(void)
{
    BOOTLOG("NET", "state=reboot_send");
    tm_flush();
    systemReboot();
    for (int i = 0; i < 3; i++) {
        for (uint32_t t = tm_ms(); tm_ms() - t < 5000;) {
            crash_main_beat++;
            swiWaitForVBlank();
        }
        BOOTLOG("NET", "state=reboot_retry try=%d", i + 1);
        tm_flush();
        systemReboot();
    }
    while (1)
        swiWaitForVBlank();
}
static net_run_cb_t run_cb;

const char *net_status(void) { return status_text; }

static void set_status(const char *s)
{
    snprintf(status_text, sizeof(status_text), "%s", s);
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
        s[--n] = 0;
}

static void load_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        char *eq = strchr(line, '=');
        if (!eq)
            continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "wifi")) cfg_wifi_on = !strcmp(v, "on");
        else if (!strcmp(k, "host")) snprintf(cfg_host, sizeof(cfg_host), "%s", v);
        else if (!strcmp(k, "port")) cfg_port = atoi(v);
        else if (!strcmp(k, "ssid")) snprintf(cfg_ssid, sizeof(cfg_ssid), "%s", v);
        else if (!strcmp(k, "pass")) snprintf(cfg_pass, sizeof(cfg_pass), "%s", v);
        else if (!strcmp(k, "ip")) snprintf(cfg_ip, sizeof(cfg_ip), "%s", v);
        else if (!strcmp(k, "gateway")) snprintf(cfg_gw, sizeof(cfg_gw), "%s", v);
        else if (!strcmp(k, "mask")) snprintf(cfg_mask, sizeof(cfg_mask), "%s", v);
        else if (!strcmp(k, "dns")) snprintf(cfg_dns, sizeof(cfg_dns), "%s", v);
    }
    fclose(f);
}

// host.cfg: host=, port=   wifi.cfg: ssid=, pass= (empty ssid = DSi saved settings)
static bool load_cfg(void)
{
    load_file(HOST_CFG);
    load_file(WIFI_CFG);
    FILE *off = fopen(ODSI_DIR "/static_ip.off", "r");
    if (off) {
        fclose(off);
        if (cfg_ip[0])
            BOOTLOG("NET", "ipmode=dhcp reason=static_ip_off_marker");
        cfg_ip[0] = 0;
    }
    static bool nohost;                 // test: /OpenDSi/host.off: this start as for a user, without host.cfg
    if (remove(ODSI_DIR "/host.off") == 0) nohost = true;
    if (nohost) cfg_host[0] = 0;
    return cfg_host[0] != 0 || cfg_wifi_on;
}

// ---------------------------------------------------------------- I/O --

static int last_send_errno;
static uint32_t eagain_count;

// Never stop in the middle of a line: on EAGAIN (socket buffer full, or the
// socket is still non-blocking) let the IP thread run and try again.
static bool send_all(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t t0 = tm_ms();
    while (len) {
        int n = send(sock, p, len, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && tm_ms() - t0 < 10000) {
            eagain_count++;
            cothread_yield();
            continue;
        }
        if (n <= 0) {
            last_send_errno = n < 0 ? errno : -1;
            return false;
        }
        p += n;
        len -= n;
    }
    return true;
}

static void sendf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static bool in_get;                      // file data on the link: no log line between it (the update check logs from its own thread)
static void sendf(const char *fmt, ...)
{
    if (sock < 0 || in_get)
        return;
    char b[600];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b) - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(b) - 2)
        n = sizeof(b) - 2;
    b[n++] = '\n';
    send_all(b, n);
}

static void mirror_line(const char *line)
{
    if (st == NS_LINKED)
        sendf("%s", line);
}

static bool recv_exact(void *dst, size_t len)
{
    uint8_t *p = dst;
    // Use bytes that are already in the line buffer first.
    if (rxlen > 0) {
        size_t take = (size_t)rxlen < len ? (size_t)rxlen : len;
        memcpy(p, rxbuf, take);
        memmove(rxbuf, rxbuf + take, rxlen - take);
        rxlen -= take;
        p += take;
        len -= take;
    }
    uint32_t t0 = tm_ms();
    while (len) {
        int n = recv(sock, p, len, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && tm_ms() - t0 < 10000) {
            cothread_yield();
            continue;
        }
        if (n <= 0)
            return false;
        t0 = tm_ms();
        p += n;
        len -= n;
    }
    return true;
}

#define crc32_update(c, p, n) odsi_crc32((c), (p), (n))

// One transfer buffer for GET and PUT (never used at the same time).
static uint8_t xfer_buf[4096];           // 4 KB: TCP segments are ~1.5 KB

// ----------------------------------------------------------- commands --

static void cmd_ls(const char *path)
{
    DIR *d = opendir(path);
    if (!d) {
        sendf("ERR opendir errno=%d", errno);
        return;
    }
    struct dirent *e;
    char full[300];
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        snprintf(full, sizeof(full), "%s/%s", path, e->d_name);
        struct stat s;
        // T194: one search of the folder per file (was two), and progress for the watchdog: ~230 long names took > 3 s = a restart.
        bool ok = stat(full, &s) == 0;
        if (ok && S_ISDIR(s.st_mode))
            sendf("D %s", e->d_name);
        else
            sendf("F %s %ld", e->d_name, ok ? (long)s.st_size : -1L);
        crash_main_beat++;
    }
    closedir(d);
    sendf("END");
}

static void cmd_get(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        sendf("ERR open errno=%d", errno);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    sendf("DATA %ld", size);
    crash_wd_pause = true;
    uint8_t *buf = xfer_buf;
    long left = size;
    in_get = true;
    while (left > 0) {
        size_t n = fread(buf, 1, left < (long)sizeof(xfer_buf) ? (size_t)left : sizeof(xfer_buf), f);
        if (n == 0)
            break;
        if (!send_all(buf, n))
            break;
        left -= n;
        crash_main_beat++;
    }
    in_get = false;
    fclose(f);
    crash_wd_pause = false;
}

static void cmd_put(char *args)
{
    char *sp = strrchr(args, ' ');
    if (!sp) {
        sendf("ERR usage PUT <path> <size>");
        return;
    }
    *sp = 0;
    long size = atol(sp + 1);
    const char *path = args;
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.part", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        sendf("ERR open errno=%d", errno);
        return;
    }
    sendf("READY");
    crash_wd_pause = true;
    uint8_t *buf = xfer_buf;
    long left = size;
    uint32_t crc = 0;
    uint32_t t0 = tm_ms();
    bool ok = true;
    while (left > 0) {
        size_t want = left < (long)sizeof(xfer_buf) ? (size_t)left : sizeof(xfer_buf);
        if (!recv_exact(buf, want)) { ok = false; break; }
        crc = crc32_update(crc, buf, want);
        if (fwrite(buf, 1, want, f) != want) { ok = false; break; }
        left -= want;
        crash_main_beat++;      // progress: keep the watchdog quiet
    }
    fclose(f);
    crash_wd_pause = false;
    if (!ok) {
        remove(tmp);
        sendf("ERR transfer");
        return;
    }
    remove(path);
    rename(tmp, path);
    if (strstr(path, "wifi.cfg"))
        remove(ODSI_DIR "/static_ip.off");   // new settings: try static IP again
    uint32_t ms = tm_ms() - t0;
    sendf("OK crc=%08lx ms=%lu", (unsigned long)crc, (unsigned long)ms);
    BOOTLOG("NET_PUT", "path=%s size=%ld crc=%08lx ms=%lu", path, size,
            (unsigned long)crc, (unsigned long)ms);
}

static void handle_line(char *line)
{
    trim(line);
    char *arg = strchr(line, ' ');
    if (arg)
        *arg++ = 0;
    else
        arg = "";

    if (!strcmp(line, "PING")) {
        sendf("PONG ms=%lu beat=%lu eagain=%lu", (unsigned long)tm_ms(),
              (unsigned long)crash_main_beat, (unsigned long)eagain_count);
    } else if (!strcmp(line, "LS")) {
        cmd_ls(arg[0] ? arg : "/");
    } else if (!strcmp(line, "GET")) {
        cmd_get(arg);
    } else if (!strcmp(line, "PUT")) {
        cmd_put(arg);
    } else if (!strcmp(line, "RM")) {
        sendf(remove(arg) == 0 ? "OK" : "ERR remove");
    } else if (!strcmp(line, "MKDIR")) {
        mkdir(arg, 0777);
        sendf("OK");
    } else if (!strcmp(line, "SCREEN")) {
        tm_capture_screen_state("net_request");
        sendf("OK");
    } else if (!strcmp(line, "RUN")) {
        sendf("OK run %s", arg);
        if (run_cb)
            run_cb(arg);
    } else if (!strcmp(line, "CRASH")) {
        sendf("OK crash %s", arg);
        if (!strcmp(arg, "arm9undef")) crash_test_arm9(0);
        else if (!strcmp(arg, "arm9abort")) crash_test_arm9(1);
        else if (!strcmp(arg, "arm7")) fifoSendValue32(ODSI_FIFO, ODSI_CMD_CRASHTEST);
        else if (!strcmp(arg, "hang")) crash_test_hang();
        else if (!strcmp(arg, "hangfs")) crash_test_hang_fs();
    } else if (!strcmp(line, "REBOOT")) {
        sendf("OK reboot");
        BOOTLOG("NET", "state=reboot_request");
        // Let TCP send the reply before the socket closes (measured: the
        // reply was lost when the close came at once).
        for (uint32_t t = tm_ms(); tm_ms() - t < 300;)
            cothread_yield_irq(IRQ_VBLANK);
        // No net_shutdown() here (it stays for jumps to a new .nds, where the
        // radio stays on): this is a hard reset (I2C), and the DSi hung once
        // between reboot_request and the shutdown line (2026-11-27 21:07,
        // 22 h until a power cycle): Wifi_DisableWifi/Wifi_Deinit need ARM7.
        // No socket close either: the Mac closes its end after the reply.
        net_reboot();
    } else if (!strcmp(line, "BYE")) {
        sendf("OK bye");
        net_close();
    } else {
        sendf("ERR unknown command '%s'", line);
    }
}

// --------------------------------------------------------------- state --

void net_close(void)
{
    if (sock >= 0) {
        closesocket(sock);
        sock = -1;
    }
    tm_mirror = NULL;
    if (st == NS_LINKED || st == NS_CONNECT || st == NS_CONNECTING) {
        st = NS_CONNECT;
        next_try_ms = tm_ms() + RETRY_MS;
        set_status("link closed, retry");
    }
}

static bool radio_init(void);
static void net_begin_scan(void);
static void scan_now(void);
void net_start(net_run_cb_t cb)
{
    run_cb = cb;
    if (st != NS_OFF)
        return;
    if (!load_cfg()) {
        set_status("off");
        BOOTLOG("NET", "state=off");
        return;
    }
    if (!radio_init()) return;
    net_begin_scan();
}

// The radio starts (blocks for up to some seconds, once per session).
static bool radio_init(void)
{
    if (Wifi_CheckInit()) return true;
    set_status("wifi init");
    uint32_t t0 = tm_ms();
    crash_wd_pause = true;              // blocking: 30 s allowed, then the hang path restarts
    bool wifi_ok = Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE);
    crash_wd_pause = false;
    if (!wifi_ok) {
        set_status("wifi init failed");
        BOOTLOG("NET", "state=failed reason=wifi_init");
        st = NS_FAILED;
        init_failed = true;             // the network watchdog restarts the console (a new start may work)
        net_alive();
        return false;
    }
    BOOTLOG("NET", "init_ms=%lu", (unsigned long)(tm_ms() - t0));
    return true;
}
static void net_begin_scan(void)
{
    // Scan first for 6 s. Log every AP. Then connect.
    net_alive();                        // watchdog: count from the start
    scan_now();
    scan_start_ms = tm_ms();
    st = NS_SCAN;
    set_status("wifi scan");
    BOOTLOG("NET", "state=scan mode=%s ssid=%s", isDSiMode() ? "dsi" : "ds", cfg_ssid[0] ? cfg_ssid : "wfc_saved");
}

static void net_retry(const char *why);
static bool paused;                      // radio off while a game runs (net_pause)
static void net_reinit(void);

// DSWiFi's shared block (wifi_shared.h of the 0.4.2 source): byte 0 = the mode the ARM7 is in, byte 1 = the mode the ARM9 asks for.
// The ARM7 looks at it at VBlank only. Two faults came from that (DSi 2026-12-25):
// - A new join right after a failed one: "stop" and "connect" came in one frame, the ARM7 never saw the stop and kept the old error.
// - Scan request seen before Wifi_AssocStatus() took the access point from the list: the ARM7 cleared the list. After a
//   join a scan finds nothing (the radio still waits for the end of the old scan): "Searching" until a reboot.
// So: ask for the stop, wait until the ARM7 is idle, then start the join and take the access point outside VBlank.
extern volatile u8 *WifiData;
#define WIFI_IDLE 2                      // WIFIMODE_NORMAL
#define WIFI_LOST 7                      // WIFIMODE_CANNOTCONNECT
static bool join_wait, join_saved, radio_used;
static int radio_rst;                    // frames until the radio goes on again (counted from the moment the ARM7 has it off)
static uint32_t radio_t0;
static void scan_now(void)               // a scan that finds networks also after a join: the radio is switched off and on first
{
    if (radio_used) { Wifi_DisableWifi(); radio_rst = 15; radio_t0 = tm_ms(); radio_used = false; }
    else if (!radio_rst) Wifi_ScanMode();
}
static void join_start(bool saved) { join_saved = saved; join_wait = true; scan_start_ms = tm_ms(); }
static void join_now(void)
{
    while (REG_VCOUNT > 170) ;           // at most 6 ms, once for each join
    if (join_saved) Wifi_AutoConnect(); else Wifi_ConnectSecureAP(&last_ap, cfg_pass, strlen(cfg_pass));
    Wifi_AssocStatus();
    join_wait = false; radio_used = true; scan_start_ms = tm_ms();
}
static void join_ap(void)
{
    if (cfg_ip[0] && cfg_gw[0]) {
        // Static IP: no DHCP. Network byte order (measured: the header
        // example shows host order, but that reverses the IP).
        Wifi_SetIP(inet_addr(cfg_ip), inet_addr(cfg_gw), inet_addr(cfg_mask),
                   inet_addr(cfg_dns[0] ? cfg_dns : cfg_gw), 0);
        BOOTLOG("NET", "ipmode=static ip=%s gateway=%s mask=%s", cfg_ip, cfg_gw, cfg_mask);
    } else {
        Wifi_SetIP(0, 0, 0, 0, 0);
    }
    join_start(false);
}

#define CONNECT_TIMEOUT_MS 5000

static bool ever_linked;   // a link came up in this session
// Half-open link guard: the Mac sends a PING at least every 20 s (also in
// wait:). No byte for 90 s = the Mac side is gone (seen 2026-11-25: the DSi
// stayed "linked" after the Mac closed, and never dialed again).
#define IDLE_MS 90000
static uint32_t last_rx_ms;

static int connect_timeouts;
static void connect_fail_reset(void) { connect_timeouts = 0; }

static void connect_failed(int err)
{
    static int fails;
    if (++fails <= 3 || fails % 20 == 0)
        BOOTLOG("NET", "state=connect_failed host=%s port=%d errno=%d try=%d",
                cfg_host, cfg_port, err, fails);
    closesocket(sock);
    sock = -1;
    // A reset/refused reply proves the IP path works (the Mac only does not
    // listen). Measured 2026-11-25: the fallback fired after 2 resets + 1
    // timeout and rebooted for nothing.
    static bool path_ok;
    if (err == ECONNRESET || err == ECONNREFUSED || ever_linked)
        path_ok = true;
    if (err == ECONNRESET || err == ECONNREFUSED)
        net_alive();                    // the host answered: the network works
    // Safety: a bad static IP must never lock us out. After 3 failed
    // connects, drop the static IP and join again with DHCP.
    if (cfg_ip[0] && !path_ok && fails >= 3 && (err == EHOSTUNREACH || err == ETIMEDOUT)) {
        BOOTLOG("NET", "state=static_ip_fallback reason=connect_failed errno=%d", err);
        cfg_ip[0] = 0;
        fails = 0;
        net_reinit();
        net_retry("static_ip_fallback");
        return;
    }
    // Silent dead link (seen 2026-11-25: "linked", but no ping answer and
    // only connect timeouts): after 10 timeouts in a row join the AP again.
    connect_timeouts = (err == ETIMEDOUT || err == EHOSTUNREACH) ? connect_timeouts + 1 : 0;
    if (connect_timeouts >= 10) {
        BOOTLOG("NET", "state=rejoin reason=connect_timeouts n=%d", connect_timeouts);
        connect_timeouts = 0;
        net_retry("rejoin");                             // scan + join again (no re-init)
        return;
    }
    st = NS_CONNECT;
    set_status("host not reachable, retry");
    next_try_ms = tm_ms() + RETRY_MS;
}

static void link_up(void)
{
    unsigned long nb = 0;
    connect_fail_reset();
    ioctl(sock, FIONBIO, &nb);       // back to blocking I/O for the protocol
    st = NS_LINKED;
    ever_linked = true;
    rxlen = 0;
    last_rx_ms = tm_ms();
    struct in_addr ip = { .s_addr = Wifi_GetIP() };
    char me[20];
    snprintf(me, sizeof(me), "%s", inet_ntoa(ip));
    snprintf(status_text, sizeof(status_text), "linked %s -> %s", me, cfg_host);
    tm_mirror = mirror_line;
    sendf("HELLO OpenDSi %s mode=%s ip=%s ms=%lu", ODSI_VERSION,
          isDSiMode() ? "DSi" : "DS", me, (unsigned long)tm_ms());
    BOOTLOG("NET", "state=linked ip=%s host=%s port=%d", me, cfg_host, cfg_port);
}

// Non-blocking connect. A blocking connect() once never returned while the
// GBA core ran (GDB: all cothreads idle, watchdog paused). Now the main loop
// never waits: NS_CONNECTING polls the socket each frame, 5 s timeout.
static uint32_t connect_start_ms;
static void try_connect(void)
{
    sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) {
        set_status("socket failed");
        next_try_ms = tm_ms() + RETRY_MS;
        return;
    }
    unsigned long nb = 1;
    ioctl(sock, FIONBIO, &nb);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(cfg_port);
    a.sin_addr.s_addr = inet_addr(cfg_host);
    int rc = connect(sock, (struct sockaddr *)&a, sizeof(a));
    if (rc == 0) {
        link_up();
        return;
    }
    if (errno != EINPROGRESS) {
        connect_failed(errno);
        return;
    }
    connect_start_ms = tm_ms();
    st = NS_CONNECTING;
    set_status("connect to host");
}

static void poll_connecting(void)
{
    fd_set ws;
    FD_ZERO(&ws);
    FD_SET(sock, &ws);
    struct timeval tv = { 0, 0 };
    if (select(sock + 1, NULL, &ws, NULL, &tv) > 0) {
        int err = 0;
        socklen_t len = sizeof(err);
        getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &len);
        if (err == 0) link_up();
        else connect_failed(err);
        return;
    }
    if (tm_ms() - connect_start_ms > CONNECT_TIMEOUT_MS)
        connect_failed(ETIMEDOUT);
}

// Leave a bad static IP. A second Wi-Fi init in one session waits forever
// for ARM7 (measured: hang in swiIntrWait). So: mark and reboot. The next
// boot uses DHCP while /OpenDSi/static_ip.off exists.
#define STATIC_OFF ODSI_DIR "/static_ip.off"
static void net_reinit(void)
{
    FILE *f = fopen(STATIC_OFF, "w");
    if (f) {
        fputs("static IP failed; DHCP is used until a new wifi.cfg arrives\n", f);
        fclose(f);
    }
    BOOTLOG("NET", "state=static_ip_off action=reboot");
    systemReboot();
    while (1)
        cothread_yield_irq(IRQ_VBLANK);
}

static bool quiet;                      // see net_set_quiet

// Never give up: wait (5 s, 10 s, ... max 60 s), then scan again.
static int assoc_fails;
static uint32_t retry_at;
// The Wi-Fi driver of the ARM7 has stopped its bus (a transfer without an end; before our change to DSWiFi the ARM7 waited for ever there):
// the radio goes off and on, then a new scan and join.
static bool radio_dead;
static bool radio_stopped(void)
{
    static uint32_t last;
    if (!isDSiMode()) return false;
    if (radio_dead) return true;
    volatile uint32_t *b = ODSI_BOX + ODSI_WIFI_DIAG;
    DC_InvalidateRange((void *)b, 32);
    uint32_t n = b[0];
    if (n == last) return false;
    last = n; radio_dead = true;
    BOOTLOG("NET", "state=radio_stopped count=%lu reason=%lu", (unsigned long)(n >> 16), (unsigned long)(n & 0xFFFF));
    return true;
}
void net_radio_note(const char *why)
{
    volatile uint32_t *b = ODSI_BOX + ODSI_WIFI_DIAG;
    if (!isDSiMode()) return;
    DC_InvalidateRange((void *)b, 32);
    BOOTLOG("NET", "radio at=%s stops=%lx credits=%lx used=%lu waits=%lu full_lost=%lx reports=%lu longest=%lu dma=%lu", why, (unsigned long)b[0], (unsigned long)b[1],
            (unsigned long)b[2], (unsigned long)b[3], (unsigned long)b[4], (unsigned long)b[5], (unsigned long)b[6], (unsigned long)b[7]);
}
static void net_retry(const char *why)
{
    if (radio_stopped()) {
        join_wait = have_ap = radio_dead = false; radio_used = true;
        retry_at = tm_ms() + 200; st = NS_RETRY; set_status("wifi restart");
        return;
    }
    assoc_fails++;
    if (!cfg_host[0] && (ui_busy || assoc_fails >= 3)) { st = NS_FAILED; set_status("No connection"); BOOTLOG("NET", "state=failed reason=%s", why); return; }
    uint32_t wait = 5000u * (assoc_fails < 12 ? assoc_fails : 12);
    // wd_s / dead_s: the network watchdog state (DSi 2026-11-28: two rejoin
    // loops of hours without a watchdog restart; this shows why next time).
    BOOTLOG("NET", "state=retry reason=%s try=%d wait_ms=%lu wd_s=%lu dead_s=%lu quiet=%d", why, assoc_fails,
            (unsigned long)wait, (unsigned long)(net_wd_ms / 1000), (unsigned long)((tm_ms() - alive_ms) / 1000), (int)quiet);
    snprintf(status_text, sizeof(status_text), "%s, retry %d", why, assoc_fails);
    // No Wifi_DisconnectAP(): after it, scans see 0 APs and joins fail (measured).
    retry_at = tm_ms() + wait;
    st = NS_RETRY;
}

// Quiet mode: no new Wi-Fi join while long SD work runs. Measured on DSi
// (2026-11-25, twice): a join or rejoin during SD reads stopped ARM7.
void net_set_quiet(bool on)
{
    quiet = on;
    BOOTLOG("NET", "quiet=%d state=%d", on, (int)st);
}

void net_poll(void)
{
    if (paused) return;
    if (radio_rst && (!*WifiData || tm_ms() - radio_t0 > 9000) && !--radio_rst) { Wifi_EnableWifi(); Wifi_ScanMode(); }
    if (st == NS_LINKED || serving) net_alive();
    if (net_wd_ms && cfg_host[0] && st != NS_OFF && (st != NS_FAILED || init_failed) && !quiet && tm_ms() - alive_ms > net_wd_ms) {
        BOOTLOG("NET", "state=net_watchdog action=reboot dead_ms=%lu last_state=%d", (unsigned long)(tm_ms() - alive_ms), (int)st);
        net_reboot();                   // does not return
    }
    switch (st) {
    case NS_RETRY:
        if (!quiet && tm_ms() >= retry_at) {
            scan_start_ms = tm_ms();
            if (have_ap) {
                // A scan after a disconnect finds 0 APs (measured). Join
                // again with the AP record from the first scan.
                BOOTLOG("NET", "state=rejoin ssid=%s cached_ap=1", cfg_ssid);
                join_ap();
                st = NS_ASSOC;
                set_status("wifi connect");
            } else {
                scan_now();
                st = NS_SCAN;
            }
        }
        break;
    case NS_SCAN: {
        // Scan until the SSID shows (max 20 s), or 6 s for saved settings.
        uint32_t el = tm_ms() - scan_start_ms;
        int n = Wifi_GetNumAP();
        bool found = false;
        Wifi_AccessPoint match;
        if (cfg_ssid[0]) {
            for (int i = 0; i < n && !found; i++) {
                Wifi_AccessPoint ap;
                if (Wifi_GetAPData(i, &ap) == WIFI_RETURN_OK &&
                    ap.ssid_len == strlen(cfg_ssid) && !memcmp(ap.ssid, cfg_ssid, ap.ssid_len)) {
                    match = ap;
                    found = true;
                }
            }
        }
        bool done = found || el > (cfg_ssid[0] ? 20000u : 6000u);
        if (!done) {
            snprintf(status_text, sizeof(status_text), "scan: %d networks %lus", n,
                     (unsigned long)(el / 1000));
            break;
        }
        for (int i = 0; i < n; i++) {
            Wifi_AccessPoint ap;
            if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK)
                continue;
            BOOTLOG("NET_AP", "ssid=\"%.32s\" len=%d channel=%d rssi=%d security=%d group=%d "
                    "pair=%d auth=%d", ap.ssid, ap.ssid_len, ap.channel, ap.rssi,
                    ap.security_type, ap.group_crypt_type, ap.pair_crypt_type, ap.auth_type);
        }
        if (cfg_ssid[0]) {
            if (!found) {
                scan_fails++;
                if (!cfg_host[0] && scan_fails >= 2) { st = NS_FAILED; set_status("No connection"); BOOTLOG("NET", "state=failed reason=ssid_not_found"); break; }
                BOOTLOG("NET", "state=retry reason=ssid_not_found aps_seen=%d try=%d", n,
                        scan_fails);
                snprintf(status_text, sizeof(status_text), "name not found, retry %d", scan_fails);
                scan_now();
                scan_start_ms = tm_ms();
                break;
            }
            last_ap = match;
            have_ap = true;
            join_ap();
            BOOTLOG("NET", "state=assoc ssid=%s channel=%d security=%d scan_ms=%lu", cfg_ssid,
                    match.channel, match.security_type, (unsigned long)el);
        } else {
            join_start(true);
            BOOTLOG("NET", "state=assoc ssid=wfc_saved aps_seen=%d", n);
        }
        scan_start_ms = tm_ms();
        st = NS_ASSOC;
        set_status("wifi connect");
        break;
    }
    case NS_ASSOC: {
        if (join_wait) {                 // a join that was stopped can need 5 s (the ARM7 computes its key)
            if (radio_rst) break;
            Wifi_DisconnectAP();
            if (*WifiData == WIFI_IDLE) join_now();
            else if (tm_ms() - scan_start_ms > 9000) { join_wait = false; have_ap = false; radio_used = true; net_retry("radio_busy"); }
            break;
        }
        int s = Wifi_AssocStatus();
        if (s == ASSOCSTATUS_ASSOCIATED) {
            struct in_addr gw, mask, d1, d2;
            struct in_addr ip = Wifi_GetIPInfo(&gw, &mask, &d1, &d2);
            char sip[20], sgw[20];
            snprintf(sip, sizeof(sip), "%s", inet_ntoa(ip));
            snprintf(sgw, sizeof(sgw), "%s", inet_ntoa(gw));
            assoc_fails = 0;
            BOOTLOG("NET", "state=associated ip=%s gateway=%s assoc_ms=%lu", sip, sgw,
                    (unsigned long)(tm_ms() - scan_start_ms));
            st = NS_CONNECT;
            next_try_ms = 0;
        } else if (s == ASSOCSTATUS_CANNOTCONNECT) {
            net_retry("cannot_connect");
        } else if (tm_ms() - scan_start_ms > 12000) {        // normal: ~5.1 s; a stuck join is retried (was 40 s)
            BOOTLOG("NET", "state=assoc_timeout last=%s", ASSOCSTATUS_STRINGS[s]);
            if (cfg_ip[0]) {
                BOOTLOG("NET", "state=static_ip_fallback reason=assoc_timeout");
                cfg_ip[0] = 0;
                net_reinit();
            }
            if (s == ASSOCSTATUS_SEARCHING) have_ap = false;   // the list is empty: scan again
            net_retry("assoc_timeout");
        } else {
            snprintf(status_text, sizeof(status_text), "wifi: %s",
                     ASSOCSTATUS_STRINGS[s]);
        }
        break;
    }
    case NS_CONNECT:
        // (DSWiFi says "associated" for ever once it was; the mode of the ARM7 shows that the network has gone)
        if (radio_stopped() || *WifiData == WIFI_LOST || Wifi_AssocStatus() != ASSOCSTATUS_ASSOCIATED) {
            net_radio_note("lost");
            net_retry("ap_lost");   // the AP dropped us: join again
            break;
        }
        if (cfg_host[0] && !serving && tm_ms() >= next_try_ms)   // no host.cfg: joined, nothing else to do (clock.c asks for the time)
            try_connect();
        break;
    case NS_CONNECTING:
        poll_connecting();
        break;
    case NS_LINKED: {
        fd_set rs;
        FD_ZERO(&rs);
        FD_SET(sock, &rs);
        struct timeval tv = { 0, 0 };
        if (select(sock + 1, &rs, NULL, NULL, &tv) <= 0) {
            if (tm_ms() - last_rx_ms > IDLE_MS) {
                tm_mirror = NULL;
                BOOTLOG("NET", "state=link_lost reason=idle ms=%lu", (unsigned long)(tm_ms() - last_rx_ms));
                net_close();
            }
            break;
        }
        int n = recv(sock, rxbuf + rxlen, sizeof(rxbuf) - 1 - rxlen, 0);
        if (n <= 0) {
            int e = errno;
            tm_mirror = NULL;   // do not try to mirror this line on a dead link
            BOOTLOG("NET", "state=link_lost reason=recv rc=%d errno=%d last_send_errno=%d", n, e,
                    last_send_errno);
            net_close();
            break;
        }
        rxlen += n;
        rxbuf[rxlen] = 0;
        last_rx_ms = tm_ms();
        char *nl;
        while (sock >= 0 && (nl = memchr(rxbuf, '\n', rxlen))) {
            *nl = 0;
            char line[600];
            snprintf(line, sizeof(line), "%s", rxbuf);
            int used = nl - rxbuf + 1;
            memmove(rxbuf, rxbuf + used, rxlen - used);
            rxlen -= used;
            handle_line(line);
        }
        if (rxlen >= (int)sizeof(rxbuf) - 1)
            rxlen = 0;   // overlong line: drop it
        break;
    }
    default:
        break;
    }
}

bool net_linked(void) { return st == NS_LINKED; }

// ---- for the UI: status, the Wi-Fi screen ----
bool net_dev(void) { return cfg_host[0] != 0; }
int net_ui_state(void)                  // 0 off (nothing is shown), 1 not connected, 2 connected
{
    if (st == NS_OFF && !cfg_wifi_on) return 0;
    if (!net_dev() && paused) return clock_state() == 1 ? 2 : 1;
    return net_dev() ? (net_linked() ? 2 : 1) : net_online() ? 2 : 1;
}
const char *net_ui_text(void) { return net_dev() ? status_text : paused && clock_state() == 1 ? "Clock set" : net_online() ? "Connected" : st == NS_FAILED ? "No connection" : "Connecting..."; }
const char *net_ui_ssid(void) { return !cfg_wifi_on ? "Off" : cfg_ssid[0] ? cfg_ssid : "DSi settings"; }

bool net_joining(void) { return radio_rst || st == NS_SCAN || st == NS_ASSOC || st == NS_RETRY; }     // no long SD work now (it stopped the ARM7 in tests)
// The player does nothing for a moment: Wi-Fi has done its work (the clock): radio off until the next start (battery; no radio next to SD reads).
void net_user_idle(void)
{
    if (net_dev() || paused || ui_busy || !Wifi_CheckInit() || !(st == NS_FAILED || (net_online() && clock_state()))) return;
    net_pause();
    st = NS_OFF;
}

static Wifi_AccessPoint *ui_ap;         // the networks of the last scan (kept: after a failed join a new scan finds none)
static int ui_nap;
bool net_scan_open(void)                // false: the radio did not start
{
    ui_busy = true;
    if (!radio_init()) return false;
    if (paused) { Wifi_EnableWifi(); paused = false; }
    if (!ui_ap) ui_ap = calloc(16, sizeof(*ui_ap));
    net_close();
    st = NS_OFF;
    scan_now();
    return ui_ap != NULL;
}
int net_scan_n(void)                    // networks found up to now, the strongest first
{
    for (int i = 0, n = Wifi_GetNumAP(); i < n && ui_ap; i++) {
        Wifi_AccessPoint ap;
        if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK || !ap.ssid_len || ap.ssid_len > 32) continue;
        int k = 0;
        while (k < ui_nap && (ui_ap[k].ssid_len != ap.ssid_len || memcmp(ui_ap[k].ssid, ap.ssid, ap.ssid_len))) k++;
        if (k < ui_nap) { if (ap.rssi > ui_ap[k].rssi) ui_ap[k] = ap; continue; }
        if (ui_nap < 16) ui_ap[ui_nap++] = ap;
    }
    return ui_nap;
}
void net_scan_sort(void)
{
    for (int i = 1; i < ui_nap; i++) for (int k = i; k > 0 && ui_ap[k].rssi > ui_ap[k - 1].rssi; k--) { Wifi_AccessPoint a = ui_ap[k]; ui_ap[k] = ui_ap[k - 1]; ui_ap[k - 1] = a; }
}
void net_scan_get(int i, char *ssid, bool *locked)
{
    memcpy(ssid, ui_ap[i].ssid, ui_ap[i].ssid_len); ssid[ui_ap[i].ssid_len] = 0;
    *locked = ui_ap[i].security_type != AP_SECURITY_OPEN;
}
void net_join(int i, const char *pass)  // i: a network of the scan, -1: the settings saved in the DSi
{
    ui_busy = true; assoc_fails = scan_fails = 0; cfg_ip[0] = 0;
    cfg_ssid[0] = cfg_pass[0] = 0; have_ap = false;
    scan_start_ms = tm_ms();
    if (i >= 0) {
        bool lk; net_scan_get(i, cfg_ssid, &lk);
        snprintf(cfg_pass, sizeof(cfg_pass), "%s", pass);
        last_ap = ui_ap[i]; have_ap = true;
        join_ap();
    } else join_start(true);
    st = NS_ASSOC;
}
bool net_join_failed(void) { return st == NS_FAILED || st == NS_RETRY; }
static void put(FILE *f, const char *k, const char *v) { if (v[0]) fprintf(f, "%s=%s\n", k, v); }
void net_scan_close(bool on, bool save) // leave the Wi-Fi screen; save: write wifi.cfg
{
    ui_busy = false;
    if (save) {
        cfg_wifi_on = on;
        FILE *f = fopen(WIFI_CFG, "w");
        if (f) {
            fprintf(f, "wifi=%s\n", on ? "on" : "off");
            put(f, "ssid", cfg_ssid); put(f, "pass", cfg_pass); put(f, "ip", cfg_ip); put(f, "gateway", cfg_gw); put(f, "dns", cfg_dns);
            fclose(f);
        }
        BOOTLOG("NET", "wifi_setting=%s", on ? "on" : "off");
    }
    if (!cfg_wifi_on && !cfg_host[0]) { net_pause(); st = NS_OFF; return; }
    if (!save) { cfg_wifi_on = false; load_cfg(); if (st == NS_OFF || st == NS_FAILED) { assoc_fails = scan_fails = 0; net_begin_scan(); } }
}
// Joined an access point (Internet may work even when the debug host is not reachable).
bool net_online(void) { return st >= NS_CONNECT && st <= NS_LINKED && Wifi_AssocStatus() == ASSOCSTATUS_ASSOCIATED; }

bool net_failed_or_waiting(void) { return st == NS_RETRY || st == NS_FAILED || st == NS_OFF; }
bool net_off_or_failed(void) { return st == NS_FAILED || st == NS_OFF; }

// True when no Wi-Fi join is in progress (linked, waiting, failed or off).
bool net_settled(void)
{
    return st == NS_LINKED || st == NS_CONNECT || st == NS_CONNECTING ||
           st == NS_RETRY || st == NS_FAILED || st == NS_OFF;
}

// Game running: radio off (no ARM7 Wi-Fi traffic next to SD access; the
// ARM7 hung when both ran together: TEST_LOG 1k). No deinit: a second
// Wi-Fi init in one session hangs.
void net_pause(void)
{
    if (paused || !Wifi_CheckInit()) return;
    net_close();
    Wifi_DisableWifi();
    paused = true; radio_used = join_wait = false; radio_rst = 0;
    // The ARM7 needs a few frames to stop the radio (dswifi9.h: "a frame or
    // two"). SD access before that is the ARM7 freeze class (TEST_LOG 1k).
    for (int i = 0; i < 15; i++) { crash_main_beat++; swiWaitForVBlank(); }
    BOOTLOG("NET", "state=paused");
}

void net_resume(void)
{
    if (!paused) return;
    paused = false;
    net_alive();                        // watchdog: count from the resume
    Wifi_EnableWifi();
    BOOTLOG("NET", "state=resumed");
    net_retry("resume");
}

void net_shutdown(void)
{
    net_close();
    st = NS_OFF;
    if (Wifi_CheckInit()) {
        // Radio off, then the same wait as net_pause before any SD access: SD
        // access while the ARM7 still stops the radio is the ARM7 freeze class
        // (TEST_LOG 1k). DSi 2026-12-20 21:03: RUN of a test NDS while the link
        // retried, ARM7 STOP at nds_stage, SD in=113 out=112 ("state=shutdown"
        // and NDS_JUMP never reached the log).
        // No Wifi_Deinit: right after Wifi_DisableWifi it always returned at
        // once (the ARM7 still had the radio on); after the wait it calls
        // wifi_lwip_deinit, which stops with libndsCrash ("DSWifi can't be
        // disabled if lwIP is active"; DSi 22:07). The next program starts its
        // own ARM7 code.
        Wifi_DisableWifi();
        if (!paused) for (int i = 0; i < 15; i++) { crash_main_beat++; swiWaitForVBlank(); }
        BOOTLOG("NET", "state=shutdown");
    }
}
// The upload mode starts / ends. The radio can be off (net_user_idle): then it joins the network again.
bool net_serve(bool on)                 // false: the radio did not start
{
    serving = on;
    net_alive();
    if (!on) { next_try_ms = 0; return true; }
    if (!radio_init()) return false;
    net_close();
    if (paused) { Wifi_EnableWifi(); paused = false; st = NS_OFF; }
    if (net_off_or_failed()) { assoc_fails = scan_fails = 0; net_begin_scan(); }
    return true;
}
void net_ip(char *s)                    // 16 bytes
{
    struct in_addr a = { .s_addr = Wifi_GetIP() };
    snprintf(s, 16, "%s", inet_ntoa(a));
}
int net_scan_new(void) { return Wifi_GetNumAP(); }
// UITEST 0: the network of wifi.cfg.
void net_test_cfg(char *ssid, char *pass) { snprintf(ssid, 34, "%.33s", cfg_ssid); snprintf(pass, 65, "%.64s", cfg_pass); cfg_ssid[0] = cfg_pass[0] = 0; }
