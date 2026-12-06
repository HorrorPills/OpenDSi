// OpenDSi GBA module. Clean-room code.
// Stage 1 (this file): header check, save-type scan, memory plan.
// Stage 2 (gba_run.c + ../gbacore): run the clean-room core.
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "crash.h"
#include "gba.h"
#include "telemetry.h"

// GBA ROM header (GBATEK "GBA Cartridge Header").
//   0x00 entry branch, 0x04 logo, 0xA0 title[12], 0xAC code[4], 0xB0 maker[2]
//   0xB2 fixed 0x96, 0xBD complement check.
static uint8_t gba_complement(const uint8_t *h)
{
    uint8_t c = 0;
    for (int i = 0xA0; i <= 0xBC; i++)
        c -= h[i];
    return (uint8_t)(c - 0x19);
}

typedef struct { const char *tag; const char *type; uint32_t bytes; } save_sig_t;

// Library ID strings in commercial and decomp ROMs.
static const save_sig_t save_sigs[] = {
    { "EEPROM_V",   "EEPROM",    8192 },   // 512 B or 8 KB; size needs runtime probe
    { "SRAM_F_V",   "SRAM/FRAM", 32768 },
    { "SRAM_V",     "SRAM",      32768 },
    { "FLASH1M_V",  "FLASH",     131072 },
    { "FLASH512_V", "FLASH",     65536 },
    { "FLASH_V",    "FLASH",     65536 },
};

static void entry_target(const uint8_t *h, uint32_t *target)
{
    uint32_t ins = h[0] | h[1] << 8 | h[2] << 16 | (uint32_t)h[3] << 24;
    if ((ins & 0x0F000000u) == 0x0A000000u) {    // B <imm24>
        int32_t off = (int32_t)(ins << 8) >> 6;  // sign-extend imm24 * 4
        *target = 0x08000000u + 8 + off;
    } else {
        *target = 0;
    }
}

bool gba_analyze(const char *path, gba_result_t *r)
{
    memset(r, 0, sizeof(*r));
    uint32_t t0 = tm_ms();
    crash_stage = "gba_header";
    TRAPLOG("GBA_BEGIN", "path=%s", path);

    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(r->reason, sizeof(r->reason), "file_open_failed");
        TRAPLOG("GBA_FAIL", "stage=open reason=%s", r->reason);
        return false;
    }
    fseek(f, 0, SEEK_END);
    r->size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint8_t h[0xC0];
    tm_fs_busy = true;
    size_t got = fread(h, 1, sizeof(h), f);
    tm_fs_busy = false;
    if (got != sizeof(h)) {
        fclose(f);
        snprintf(r->reason, sizeof(r->reason), "header_read_failed");
        TRAPLOG("GBA_FAIL", "stage=header reason=%s", r->reason);
        return false;
    }
    memcpy(r->title, h + 0xA0, 12);
    memcpy(r->code, h + 0xAC, 4);
    r->fixed_ok = h[0xB2] == 0x96;
    r->complement_ok = gba_complement(h) == h[0xBD];
    entry_target(h, &r->entry);
    TRAPLOG("GBA_HEADER", "title=%.12s code=%.4s size=%lu fixed96=%d complement=%d "
            "entry=%08lx", r->title, r->code, (unsigned long)r->size, r->fixed_ok,
            r->complement_ok, (unsigned long)r->entry);

    // Scan the whole ROM for save library tags. 32 KB blocks with overlap.
    crash_stage = "gba_scan";
    // Temporary heap buffer (was 32 KB of static BSS for the whole session).
    uint8_t *buf = malloc(32768 + 16);
    uint32_t off = 0;
    size_t keep = 0;
    uint32_t t_scan = tm_ms();
    r->save_type = "NONE";
    int after_save = 0;
    while (buf) {
        tm_fs_busy = true;
        size_t n = fread(buf + keep, 1, 32768, f);
        tm_fs_busy = false;
        if (n == 0)
            break;
        size_t len = keep + n;
        for (size_t i = 0; i + 12 <= len && !r->save_found; i++) {
            if (buf[i] != 'E' && buf[i] != 'S' && buf[i] != 'F')
                continue;
            for (size_t k = 0; k < sizeof(save_sigs) / sizeof(save_sigs[0]); k++) {
                size_t L = strlen(save_sigs[k].tag);
                if (i + L <= len && !memcmp(buf + i, save_sigs[k].tag, L)) {
                    r->save_found = true;
                    r->save_type = save_sigs[k].type;
                    r->save_bytes = save_sigs[k].bytes;
                    r->save_tag_off = off + i - keep;
                    snprintf(r->save_tag, sizeof(r->save_tag), "%.*s", (int)(L + 3),
                             (const char *)buf + i);
                    break;
                }
            }
        }
        for (size_t i = 0; !r->rtc && i + 8 <= len; i++)
            if (buf[i] == 'S' && !memcmp(buf + i, "SIIRTC_V", 8))
                r->rtc = true;
        off += n;
        keep = len < 16 ? len : 16;
        memmove(buf, buf + len - keep, keep);
        crash_main_beat++;   // long loop: keep the watchdog quiet
        // The clock library's tag sits next to the save tag: one more block.
        if (r->save_found && (r->rtc || after_save++))
            break;
    }
    free(buf);
    fclose(f);
    r->scan_ms = tm_ms() - t_scan;
    TRAPLOG("GBA_SAVE", "rtc=%d type=%s tag=%s tag_off=%08lx bytes=%lu scan_ms=%lu",
            r->rtc, r->save_type, r->save_found ? r->save_tag : "none",
            (unsigned long)r->save_tag_off, (unsigned long)r->save_bytes,
            (unsigned long)r->scan_ms);

    // Memory plan. GBA map vs DSi main RAM (16 MB).
    //   GBA EWRAM 256 KB, IWRAM 32 KB, VRAM 96 KB, ROM up to 32 MB.
    //   OpenDSi code + heap + buffers need about 3 MB. A ROM cache can use
    //   at most about 12 MB.
    const uint32_t rom_cache_max = 12u * 1024 * 1024;
    r->rom_fits = r->size <= rom_cache_max;
    TRAPLOG("GBA_MEMPLAN", "rom_size=%lu rom_cache_max=%lu rom_fits=%d paging_needed=%d",
            (unsigned long)r->size, (unsigned long)rom_cache_max, r->rom_fits, !r->rom_fits);

    // A bad header (no fixed 0x96 byte or a wrong complement check) runs
    // anyway, as on flash carts and emulators: demos and homebrew built
    // without gbafix (M-Type). Only logged.
    if (!r->fixed_ok || !r->complement_ok)
        TRAPLOG("GBA_HEADER_WARN", "fixed_ok=%d complement_ok=%d (runs anyway)", r->fixed_ok, r->complement_ok);

    r->total_ms = tm_ms() - t0;
    snprintf(r->reason, sizeof(r->reason), "analysis_only");
    TRAPLOG("GBA_ANALYSIS_DONE", "analysis_ms=%lu next=core_run", (unsigned long)r->total_ms);
    return true;
}
