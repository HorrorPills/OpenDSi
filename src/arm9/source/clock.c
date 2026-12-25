// Internet clock: once per boot, a background thread waits for Wi-Fi, asks an NTP
// server (UDP 123, fixed IPs: no DNS wait), converts UTC to local time and has the
// ARM7 write it to the RTC. The UI never waits for it.
// Local time: /OpenDSi/clock.cfg "tz=<minutes east of UTC> dst=<eu|none>" (default: 60 eu).
#include <nds.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include "clock.h"
#include "net.h"
#include "telemetry.h"
#include "../../common/odsi_shared.h"

static volatile int state;           // 0 waiting, 1 synced, 2 failed
int clock_state(void) { return state; }

static long days_from_civil(int y, int m, int d)   // days since 1970-01-01
{
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (unsigned)((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1);
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}
static long last_sunday(int y, int m)               // day number of the last Sunday of a month
{
    static const u8 dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int d = dim[m - 1] + (m == 2 && ((y % 4 == 0 && y % 100) || y % 400 == 0));
    long n = days_from_civil(y, m, d);
    return n - ((n + 4) % 7);                        // 1970-01-01 was a Thursday (4)
}

static long sunday(int y, int m, int nth)           // day number of the nth Sunday of a month (1 = first)
{
    long n = days_from_civil(y, m, 1);
    return n + (3 - n % 7 + 7) % 7 + 7 * (nth - 1);  // 1970-01-04 (day 3) was a Sunday
}
// Summer time now? utc: seconds, tz: minutes east of UTC (standard time), rule: eu, us (US and Canada), au (south-east Australia), nz.
static bool summer(time_t utc, int tz, const char *rule)
{
    time_t st = utc + tz * 60;                       // local standard time
    int y = gmtime(&st)->tm_year + 1900;
    if (!strcmp(rule, "eu")) return utc >= (time_t)last_sunday(y, 3) * 86400 + 3600 && utc < (time_t)last_sunday(y, 10) * 86400 + 3600;
    if (!strcmp(rule, "us")) return st >= (time_t)sunday(y, 3, 2) * 86400 + 7200 && st < (time_t)sunday(y, 11, 1) * 86400 + 3600;
    if (!strcmp(rule, "au")) return st >= (time_t)sunday(y, 10, 1) * 86400 + 7200 || st < (time_t)sunday(y, 4, 1) * 86400 + 7200;
    if (!strcmp(rule, "nz")) return st >= (time_t)last_sunday(y, 9) * 86400 + 7200 || st < (time_t)sunday(y, 4, 1) * 86400 + 7200;
    return false;
}

// Regions of the setup (standard time in minutes east of UTC, summer time rule).
const clock_zone_t clock_zones[] = {
    { "Hawaii", -600, "none" }, { "Alaska", -540, "us" }, { "Los Angeles, Vancouver", -480, "us" }, { "Phoenix", -420, "none" }, { "Denver, Calgary", -420, "us" },
    { "Chicago, Winnipeg", -360, "us" }, { "Mexico City", -360, "none" }, { "New York, Toronto", -300, "us" }, { "Bogota, Lima", -300, "none" },
    { "Halifax", -240, "us" }, { "Caracas, La Paz", -240, "none" }, { "Sao Paulo, Buenos Aires", -180, "none" }, { "Azores", -60, "eu" },
    { "London, Dublin, Lisbon", 0, "eu" }, { "Reykjavik", 0, "none" }, { "Paris, Berlin, Warsaw", 60, "eu" }, { "Lagos", 60, "none" },
    { "Athens, Helsinki", 120, "eu" }, { "Johannesburg", 120, "none" }, { "Istanbul, Moscow, Riyadh", 180, "none" }, { "Dubai", 240, "none" },
    { "Karachi", 300, "none" }, { "Delhi, Mumbai", 330, "none" }, { "Dhaka", 360, "none" }, { "Bangkok, Jakarta", 420, "none" },
    { "Beijing, Singapore, Perth", 480, "none" }, { "Tokyo, Seoul", 540, "none" }, { "Darwin", 570, "none" }, { "Adelaide", 570, "au" }, { "Brisbane", 600, "none" },
    { "Sydney, Melbourne", 600, "au" }, { "Auckland", 720, "nz" },
};
const int clock_nzone = sizeof(clock_zones) / sizeof(clock_zones[0]);
static int zone = -1;
static int rtc_put(time_t lt);
int clock_zone(void)                                 // the region in clock.cfg (default: Paris, Berlin, Warsaw)
{
    if (zone >= 0) return zone;
    int tz = 60; char dst[8] = "eu";
    FILE *f = fopen(ODSI_DIR "/clock.cfg", "r");
    if (f) { if (fscanf(f, " tz=%d dst=%7s", &tz, dst) < 1) tz = 60; fclose(f); }
    zone = 15;
    for (int i = 0; i < clock_nzone; i++) if (clock_zones[i].tz == tz && !strcmp(clock_zones[i].dst, dst)) { zone = i; break; }
    return zone;
}
void clock_set_zone(int i)
{
    const clock_zone_t *a = &clock_zones[clock_zone()], *b = &clock_zones[i];
    zone = i;
    if (state == 1 && a != b) {                      // set from the internet before: the new region counts now
        time_t utc = time(NULL) - a->tz * 60;
        if (summer(utc, a->tz, a->dst)) utc -= 3600;
        rtc_put(utc + b->tz * 60 + (summer(utc, b->tz, b->dst) ? 3600 : 0));
    }
    FILE *f = fopen(ODSI_DIR "/clock.cfg", "w");
    if (f) { fprintf(f, "tz=%d dst=%s\n", clock_zones[i].tz, clock_zones[i].dst); fclose(f); }
}

static int rtc_put(time_t lt)                        // sets the clock of the console (ARM7). 1: done
{
    struct tm *tm = gmtime(&lt);
    odsi_mbox_t *m = ODSI_MBOX;
    m->rtc.year = (u8)(tm->tm_year % 100); m->rtc.month = (u8)(tm->tm_mon + 1); m->rtc.day = (u8)tm->tm_mday;
    m->rtc.wday = (u8)tm->tm_wday; m->rtc.hour = (u8)tm->tm_hour; m->rtc.min = (u8)tm->tm_min; m->rtc.sec = (u8)tm->tm_sec;
    m->rtc.done = 0;
    DC_FlushRange((void *)&m->rtc, 32);
    fifoSendValue32(ODSI_FIFO, ODSI_CMD_RTC_SET);
    u32 t1 = tm_ms();
    int done = 0;
    while (!done && tm_ms() - t1 < 2000) { cothread_yield(); DC_InvalidateRange((void *)&m->rtc, 32); done = m->rtc.done; }
    return done;
}
static u32 ntp_query(const char *ip)                 // Unix UTC seconds, 0 on failure
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return 0;
    unsigned long nb = 1;
    ioctl(s, FIONBIO, &nb);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(123);
    a.sin_addr.s_addr = inet_addr(ip);
    u8 pkt[48];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x1B;                                   // LI 0, version 3, client
    u32 t = 0;
    if (sendto(s, pkt, sizeof(pkt), 0, (struct sockaddr *)&a, sizeof(a)) == (int)sizeof(pkt)) {
        u32 t0 = tm_ms();
        while (tm_ms() - t0 < 2000) {
            int n = recvfrom(s, pkt, sizeof(pkt), 0, NULL, NULL);
            if (n >= 48) {
                u32 sec = (u32)pkt[40] << 24 | (u32)pkt[41] << 16 | (u32)pkt[42] << 8 | pkt[43];
                if (sec > 2208988800u) t = sec - 2208988800u;   // NTP era 0 (to 2036)
                break;
            }
            cothread_yield();
        }
    }
    closesocket(s);
    return t;
}

static int clock_thread(void *arg)
{
    (void)arg;
    u32 t0 = tm_ms();
    while (!net_online()) {                          // up to 90 s for Wi-Fi
        if (tm_ms() - t0 > 90000) { state = 2; BOOTLOG("CLOCK", "state=no_wifi"); return 0; }
        cothread_yield();
    }
    static const char *const srv[] = { "162.159.200.123", "162.159.200.1", "216.239.35.0", "216.239.35.4" };
    u32 utc = 0;
    for (int k = 0; k < 8 && !utc; k++) utc = ntp_query(srv[k % 4]);
    if (!utc) { state = 2; BOOTLOG("CLOCK", "state=no_answer"); return 0; }

    int tz = 60; char dst[8] = "eu";
    FILE *f = fopen(ODSI_DIR "/clock.cfg", "r");
    if (f) { if (fscanf(f, " tz=%d dst=%7s", &tz, dst) < 1) tz = 60; fclose(f); }
    time_t lt = (time_t)utc + tz * 60;
    if (summer((time_t)utc, tz, dst)) lt += 3600;
    int done = rtc_put(lt);
    struct tm *tm = gmtime(&lt);
    state = done == 1 ? 1 : 2;
    BOOTLOG("CLOCK", "state=%s utc=%lu local=%04d-%02d-%02d_%02d:%02d:%02d tz=%d dst=%s wait_ms=%lu",
            done == 1 ? "synced" : "rtc_fail", (unsigned long)utc, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
            tm->tm_hour, tm->tm_min, tm->tm_sec, tz, dst, (unsigned long)(tm_ms() - t0));
    return 0;
}

void clock_start(void)
{
    static bool started;
    if (state == 2) started = false;                 // failed before: the Wi-Fi settings may be new
    if (started || !net_ui_state()) return;          // Wi-Fi is off: the clock of the DSi as it is
    started = true; state = 0;
    cothread_create(clock_thread, NULL, 8192, COTHREAD_DETACHED);
}

// "09:34 Thu Dec 12" (the RTC holds local time).
void clock_text(char *buf, int n)
{
    static const char *const wd[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *const mo[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    time_t t = time(NULL);
    struct tm *tm = gmtime(&t);
    snprintf(buf, (size_t)n, "%02d:%02d %s %s %d", tm->tm_hour, tm->tm_min, wd[tm->tm_wday % 7], mo[tm->tm_mon % 12], tm->tm_mday);
}
