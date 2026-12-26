// OpenDSi updater (update.c): looks for a new release on GitHub, loads it, checks its signature and installs it.
#pragma once
#include <stdbool.h>
#include <stdint.h>
enum { UPS_NONE = 0, UPS_NEW, UPS_LOAD, UPS_CHECK, UPS_DONE, UPS_FAIL };
extern bool upd_off;                     // Settings: do not look for updates
extern volatile int upd_state;           // UPS_...
extern char upd_ver[16];                 // the new version
extern volatile uint32_t upd_got, upd_size;
extern int upd_err;                      // UE_... (updater/upd.h)
void upd_check(const char *self);        // once per start, in the background. self: the file of this program
bool upd_install(void);                  // in the background, after UPS_NEW or UPS_FAIL: UPS_LOAD, UPS_CHECK, then UPS_DONE (restart now) or UPS_FAIL
void upd_stop(void);                     // before a game, or the player stops the download
