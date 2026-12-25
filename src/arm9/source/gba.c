// OpenDSi GBA module. Clean-room code.
// Stage 1 (this file): header check, save-type scan, memory plan.
// Stage 2 (gba_run.c + ../gbacore): run the clean-room core.
#include <nds.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "crash.h"
#include "gba.h"
#include "save_scan.h"
#include "telemetry.h"


// T187: the result of the scan is kept on the card (/OpenDSi/xl/saves.bin, 512 records of 32 bytes): the scan read the whole
// ROM at every start (2.8 s for 8 MB, 5.5 s for 16 MB). Key: path, size, date of the file, header. The tag is read again.
typedef struct { uint32_t key, magic, off; uint8_t kind, rtc, pad[2]; char tag[16]; } save_rec_t;   // kind: index in save_sigs, SAVE_NSIGS: none, + 1: SRAM patch
#define SREC_MAGIC 0x31565353u
#define SREC_N 512u
#define SREC_FN __attribute__((noinline, target("thumb"), optimize("Os")))
_Static_assert(sizeof(save_rec_t) == 32, "save_rec_t");
static const char srec_path[] = "/OpenDSi/xl/saves.bin";
SREC_FN static uint32_t srec_key(const char *path, uint32_t size, const uint8_t *h)
{
    struct stat st; uint32_t v[2] = { size, 0 };
    if (stat(path, &st) == 0) v[1] = (uint32_t)st.st_mtime;
    return odsi_crc32(odsi_crc32(odsi_crc32(0, v, 8), h, 0xC0), path, strlen(path));
}
SREC_FN static bool srec_get(FILE *rom, uint32_t key, save_rec_t *o)
{
    save_rec_t c[4];
    FILE *f = fopen(srec_path, "rb");
    if (!f) return false;
    bool ok = fseek(f, (long)(key % (SREC_N / 4) * sizeof c), SEEK_SET) == 0 && fread(c, sizeof c, 1, f) == 1;
    fclose(f);
    for (int i = 0; ok && i < 4; i++) {
        if (c[i].magic != SREC_MAGIC || c[i].key != key || c[i].kind > SAVE_NSIGS + 1) continue;
        *o = c[i]; o->tag[15] = 0;
        if (o->kind == SAVE_NSIGS) return true;
        const char *want = o->kind < SAVE_NSIGS ? save_sigs[o->kind].tag : "EEPROM_V"; char t[12];
        return fseek(rom, (long)o->off, SEEK_SET) == 0 && fread(t, strlen(want), 1, rom) == 1 && !memcmp(t, want, strlen(want));
    }
    return false;
}
SREC_FN static void srec_put(const save_rec_t *n)
{
    save_rec_t c[4];
    mkdir("/OpenDSi/xl", 0777);
    FILE *f = fopen(srec_path, "r+b");
    if (!f) {
        if (!(f = fopen(srec_path, "w+b"))) return;
        memset(c, 0, sizeof c);
        for (uint32_t i = 0; i < SREC_N / 4; i++) if (fwrite(c, sizeof c, 1, f) != 1) { fclose(f); remove(srec_path); return; }
    }
    long at = (long)(n->key % (SREC_N / 4) * sizeof c);
    if (fseek(f, at, SEEK_SET) == 0 && fread(c, sizeof c, 1, f) == 1) {
        int s = -1;
        for (int i = 0; i < 4 && s < 0; i++) if (c[i].magic != SREC_MAGIC || c[i].key == n->key) s = i;
        if (s < 0) { memmove(c, c + 1, 3 * sizeof *c); s = 3; }   // full: the oldest goes
        c[s] = *n;
        if (fseek(f, at, SEEK_SET) == 0) fwrite(c, sizeof c, 1, f);
    }
    fclose(f);
}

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

    crash_main_beat++;       // T194: a search of a folder with some hundred games takes 0.5 s; three failed starts in a row were > 3 s = a restart
    FILE *f = fopen(path, "rb");
    crash_main_beat++;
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
    uint32_t off = sizeof(h);   // The header has already been read.
    size_t keep = 0;
    uint32_t t_scan = tm_ms();
    r->save_type = "NONE";
    int after_save = 0;
    bool sram_patch = false, known = false;
    save_rec_t rec = { .kind = SAVE_NSIGS };
    tm_fs_busy = true;
    uint32_t key = srec_key(path, r->size, h);
    if (srec_get(f, key, &rec)) {
        known = true; r->rtc = rec.rtc; sram_patch = rec.kind == SAVE_NSIGS + 1;
        if (rec.kind != SAVE_NSIGS) {
            const save_sig_t *sg = &save_sigs[sram_patch ? 0 : rec.kind];
            r->save_found = true; r->save_type = sg->type; r->save_bytes = sg->bytes; r->save_tag_off = rec.off;
            snprintf(r->save_tag, sizeof(r->save_tag), "%s", rec.tag);
        }
    } else fseek(f, sizeof(h), SEEK_SET);
    tm_fs_busy = false;
    while (buf && !known) {
        tm_fs_busy = true;
        size_t n = fread(buf + keep, 1, 32768, f);
        tm_fs_busy = false;
        if (n == 0)
            break;
        size_t len = keep + n;
        save_hit_t hit = { r->save_found, r->rtc, 0, 0 };
        save_scan_block(buf, len, &hit);                 // save_scan.h (memchr on '_'; same result as the old byte loop)
        if (!r->save_found && !sram_patch) sram_patch = save_patch(buf, len);   // T137 (the code is before the tag; off - keep is even)
        if (hit.found && !r->save_found) {
            const save_sig_t *sg = &save_sigs[hit.sig];
            size_t L = strlen(sg->tag);
            r->save_found = true;
            r->save_type = sg->type; rec.kind = (uint8_t)hit.sig;
            r->save_bytes = sg->bytes;
            r->save_tag_off = off + hit.pos - keep;
            size_t available = len - hit.pos;
            size_t tag_len = L + 3 < available ? L + 3 : available;
            snprintf(r->save_tag, sizeof(r->save_tag), "%.*s", (int)tag_len, (const char *)buf + hit.pos);
        }
        r->rtc = hit.rtc;
        off += n;
        keep = len < 16 ? len : 16;
        memmove(buf, buf + len - keep, keep);
        crash_main_beat++;   // long loop: keep the watchdog quiet
        // The clock library's tag sits next to the save tag: one more block.
        if (r->save_found && (r->rtc || after_save++))
            break;
    }
    if (buf && !known && ((size_t)off >= r->size || r->save_found)) {     // the whole scan was done
        rec.key = key; rec.magic = SREC_MAGIC; rec.off = r->save_tag_off; rec.rtc = r->rtc;
        if (sram_patch && r->save_found && !strncmp(r->save_tag, "EEPROM", 6)) rec.kind = SAVE_NSIGS + 1;
        snprintf(rec.tag, sizeof rec.tag, "%.15s", r->save_tag);
        tm_fs_busy = true; srec_put(&rec); tm_fs_busy = false;
    }
    if (sram_patch && r->save_found && !strncmp(r->save_tag, "EEPROM", 6)) {
        r->save_type = "SRAM"; r->save_bytes = 32768;
        snprintf(r->save_tag, sizeof(r->save_tag), "SRAM_PATCH");
    }
    free(buf);
    fclose(f);
    r->scan_ms = tm_ms() - t_scan;
    TRAPLOG("GBA_SAVE", "rtc=%d type=%s tag=%s tag_off=%08lx bytes=%lu scan_ms=%lu known=%d",
            r->rtc, r->save_type, r->save_found ? r->save_tag : "none",
            (unsigned long)r->save_tag_off, (unsigned long)r->save_bytes,
            (unsigned long)r->scan_ms, known);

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
