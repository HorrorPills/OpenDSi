// OpenDSi Wi-Fi bisect test. Clean-room code.
// Same ARM9 code, two ARM7 cores (VARIANT). Writes /OpenDSi/logs/WIFITEST.LOG.
#include <nds.h>
#include <dswifi9.h>
#include <fat.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <arpa/inet.h>

#ifndef VARIANT
#define VARIANT "unknown"
#endif

static FILE *lf;
static char ssid[33], pass[65];

static void logf_(const char *fmt, ...)
{
    char b[300];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    printf("%s\n", b);
    if (lf) {
        fprintf(lf, "variant=%s T=%lu %s\n", VARIANT, (unsigned long)(cpuGetTiming() / 33514), b);
        fflush(lf);
    }
}

static void load_cfg(void)
{
    FILE *f = fopen("/OpenDSi/wifi.cfg", "r");
    if (!f)
        return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "ssid=", 5)) snprintf(ssid, sizeof(ssid), "%s", line + 5);
        if (!strncmp(line, "pass=", 5)) snprintf(pass, sizeof(pass), "%s", line + 5);
    }
    fclose(f);
}

int main(void)
{
    consoleDemoInit();
    cpuStartTiming(0);
    printf("OpenDSi wifitest (%s)\n", VARIANT);
    if (fatInitDefault()) {
        mkdir("/OpenDSi", 0777);
        mkdir("/OpenDSi/logs", 0777);
        lf = fopen("/OpenDSi/logs/WIFITEST.LOG", "a");
    }
    load_cfg();
    logf_("START dsi_mode=%d scfg_ext=%08lx ssid=%s", isDSiMode(),
          (unsigned long)(isDSiMode() ? REG_SCFG_EXT : 0), ssid);

    bool ok = Wifi_InitDefault(INIT_ONLY | WIFI_ATTEMPT_DSI_MODE);
    logf_("INIT ok=%d", ok);
    Wifi_ScanMode();
    int last = -1;
    for (int t = 0; t < 15 * 60; t++) {
        cothread_yield_irq(IRQ_VBLANK);   // lets the Wi-Fi thread run
        int n = Wifi_GetNumAP();
        if (n != last) {
            logf_("SCAN t=%dms aps=%d", t * 1000 / 60, n);
            last = n;
        }
    }
    int n = Wifi_GetNumAP();
    Wifi_AccessPoint match;
    bool found = false;
    for (int i = 0; i < n; i++) {
        Wifi_AccessPoint ap;
        if (Wifi_GetAPData(i, &ap) != WIFI_RETURN_OK)
            continue;
        logf_("AP ssid=\"%.32s\" ch=%d rssi=%d sec=%d", ap.ssid, ap.channel, ap.rssi,
              ap.security_type);
        if (!found && ssid[0] && !strcmp(ap.ssid, ssid)) {
            match = ap;
            found = true;
        }
    }
    if (found) {
        Wifi_ConnectSecureAP(&match, pass, strlen(pass));
        int st = -1;
        for (int t = 0; t < 40 * 60; t++) {
            cothread_yield_irq(IRQ_VBLANK);
            int s = Wifi_AssocStatus();
            if (s != st) {
                logf_("ASSOC t=%dms status=%s", t * 1000 / 60, ASSOCSTATUS_STRINGS[s]);
                st = s;
            }
            if (s == ASSOCSTATUS_ASSOCIATED || s == ASSOCSTATUS_CANNOTCONNECT)
                break;
        }
        struct in_addr ip = { .s_addr = Wifi_GetIP() };
        logf_("RESULT ip=%s", inet_ntoa(ip));
    } else {
        logf_("RESULT ssid_not_seen");
    }
    if (lf)
        fclose(lf);
    printf("\nDONE. Hold POWER to turn off.\n");
    while (1)
        cothread_yield_irq(IRQ_VBLANK);   // lets the Wi-Fi thread run
}
