// OpenDSi GBA module. Clean-room code.
#ifndef ODSI_GBA_H
#define ODSI_GBA_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char title[13];
    char code[5];
    uint32_t size;
    uint32_t entry;
    bool fixed_ok, complement_ok;
    bool save_found;
    bool rtc;                   // the ROM has the cartridge clock library (SIIRTC_V)
    const char *save_type;
    char save_tag[20];
    uint32_t save_tag_off, save_bytes;
    bool rom_fits;
    uint32_t scan_ms, total_ms;
    char reason[64];
} gba_result_t;

// Returns true only if the ROM ran. Today it always returns false with an
// exact reason in r->reason.
bool gba_analyze(const char *path, gba_result_t *r);

#endif
