// OpenDSi telemetry. Clean-room code.
// Line format (all logs):  T=<ms> <TAG> key=value key=value ...
#ifndef ODSI_TELEMETRY_H
#define ODSI_TELEMETRY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ODSI_DIR        "/OpenDSi"
#define ODSI_LAUNCH     ODSI_DIR "/nds_launch.v1"   // one-shot NDS start after a restart (main.c launch_read)
#define ODSI_LAUNCH_TAG "ODSI_NDS_LAUNCH 1"
#define ODSI_LOG_DIR    "/OpenDSi/logs"
#define LOG_BOOT        "/OpenDSi/logs/BOOT.LOG"
#define LOG_TRAP        "/OpenDSi/logs/TRAP.LOG"
#define LOG_CRASH       "/OpenDSi/logs/CRASH.LOG"

// Set when an SD/FAT call is in progress. The watchdog checks it.
extern volatile bool tm_fs_busy;
extern bool tm_sd_ok;

void tm_timer_start(void);      // first thing in main: times the SD init too
void tm_init(bool sd_ok);
void tm_rotate_logs(void);      // logs over 64 KB -> *.OLD (bounded size and boot time)
void tm_defer(bool on);         // on: BOOT/TRAP lines collect in RAM; off: flush
int tm_pending(void);           // bytes of TRAP lines not written yet
extern u32 tm_fl_n, tm_fl_ms, tm_fl_max;
void tm_flush(void);            // write collected lines now
uint32_t tm_ms(void);
uint32_t odsi_crc32(uint32_t crc, const void *p, size_t n);   // zlib CRC-32
uint32_t tm_us(void);

// Append one line to a log file. Also echo to the network link.
void tm_log(const char *path, const char *tag, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#define BOOTLOG(tag, ...) tm_log(LOG_BOOT, tag, __VA_ARGS__)
#define TRAPLOG(tag, ...) tm_log(LOG_TRAP, tag, __VA_ARGS__)
#define CRASHLOG(tag, ...) tm_log(LOG_CRASH, tag, __VA_ARGS__)

// Screen state capture (DISPCNT, BGxCNT, palette hash) to TRAP.LOG.
void tm_capture_screen_state(const char *why);

// Optional hook: net.c sets it to mirror log lines over Wi-Fi.
extern void (*tm_mirror)(const char *line);

#endif
