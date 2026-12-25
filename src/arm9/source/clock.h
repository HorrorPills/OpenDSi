// Internet clock (clock.c): NTP once per boot in the background, then the RTC.
#pragma once
void clock_start(void);              // starts the background thread (once)
int clock_state(void);               // 0 waiting, 1 synced, 2 failed
void clock_text(char *buf, int n);   // "09:34 Thu Dec 12"
// Regions for the internet clock (setup, settings).
typedef struct { const char *name; int tz; const char *dst; } clock_zone_t;
extern const clock_zone_t clock_zones[];
extern const int clock_nzone;
int clock_zone(void);
void clock_set_zone(int i);
