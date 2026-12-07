// OpenDSi .nds loader. Clean-room code.
// Sources of facts: the public GBATEK hardware documentation.
//
// Flow: read header -> check -> classify -> stage binaries in a free RAM
// window -> hand ARM7 to a VRAM stub -> ARM9 ITCM stub copies and jumps.
#include <nds.h>
#include <fat.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../../common/odsi_shared.h"
#include "crash.h"
#include "nds_loader.h"
#include "net.h"
#include "telemetry.h"

// ------------------------------------------------------------ header --

typedef struct {
    char     title[12];
    char     gamecode[4];
    char     maker[2];
    uint8_t  unitcode;
    uint32_t arm9_off, arm9_entry, arm9_ram, arm9_size;
    uint32_t arm7_off, arm7_entry, arm7_ram, arm7_size;
    uint8_t  flags_1c;          // DSi: bit1 = modcrypt
    uint16_t logo_crc, header_crc, header_crc_calc;
    // DSi extended header
    uint32_t arm9i_off, arm9i_ram, arm9i_size;
    uint32_t arm7i_off, arm7i_ram, arm7i_size;
    uint32_t mbk[5];            // 0x180 MBK1..MBK5
    uint32_t mbk9_arm9[3];      // 0x194 ARM9 MBK6..MBK8
    uint32_t mbk9_arm7[3];      // 0x1A0 ARM7 MBK6..MBK8
    uint32_t mbk9;              // 0x1AC
} ndsinfo_t;

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return p[0] | p[1] << 8; }

// CRC-16 (poly 0xA001 reflected, init 0xFFFF). GBATEK: header CRC 0x15E.
static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (c >> 1) ^ 0xA001 : c >> 1;
    }
    return c;
}

static void parse_header(const uint8_t *h, ndsinfo_t *i)
{
    memset(i, 0, sizeof(*i));
    memcpy(i->title, h, 12);
    memcpy(i->gamecode, h + 0x0C, 4);
    memcpy(i->maker, h + 0x10, 2);
    i->unitcode = h[0x12];
    i->flags_1c = h[0x1C];
    i->arm9_off = rd32(h + 0x20); i->arm9_entry = rd32(h + 0x24);
    i->arm9_ram = rd32(h + 0x28); i->arm9_size = rd32(h + 0x2C);
    i->arm7_off = rd32(h + 0x30); i->arm7_entry = rd32(h + 0x34);
    i->arm7_ram = rd32(h + 0x38); i->arm7_size = rd32(h + 0x3C);
    i->logo_crc = rd16(h + 0x15C);
    i->header_crc = rd16(h + 0x15E);
    i->header_crc_calc = crc16(h, 0x15E);
    if (i->unitcode & 0x02) {
        for (int k = 0; k < 5; k++) i->mbk[k] = rd32(h + 0x180 + 4 * k);
        for (int k = 0; k < 3; k++) i->mbk9_arm9[k] = rd32(h + 0x194 + 4 * k);
        for (int k = 0; k < 3; k++) i->mbk9_arm7[k] = rd32(h + 0x1A0 + 4 * k);
        i->mbk9 = rd32(h + 0x1AC);
        i->arm9i_off = rd32(h + 0x1C0); i->arm9i_ram = rd32(h + 0x1C8);
        i->arm9i_size = rd32(h + 0x1CC);
        i->arm7i_off = rd32(h + 0x1D0); i->arm7i_ram = rd32(h + 0x1D8);
        i->arm7i_size = rd32(h + 0x1DC);
    }
}

// --------------------------------------------------------- memory map --

typedef struct { uint32_t lo, hi; const char *name; } range_t;

static bool overlap(uint32_t a0, uint32_t a1, uint32_t b0, uint32_t b1)
{
    return a0 < b1 && b0 < a1;
}

static uint32_t ram_end(void) { return isDSiMode() ? 0x03000000u : 0x02400000u; }

// Staging window: free RAM that the OpenDSi heap does not reach.
static void stage_window(uint32_t *lo, uint32_t *hi)
{
    if (isDSiMode()) { *lo = 0x02A00000u; *hi = 0x02E80000u; }
    else             { *lo = 0x02200000u; *hi = 0x02380000u; }
}

static bool dest_ok(uint32_t ram, uint32_t size, bool arm7, const char **why)
{
    uint32_t end = ram + size;
    if (size == 0) { *why = "size_zero"; return false; }
    if (end < ram) { *why = "size_overflow"; return false; }
    if (ram >= 0x02000000u && end <= ram_end()) {
        // DTCM of OpenDSi overlays 0x02FF4000-0x02FF8000 on ARM9.
        if (!arm7 && overlap(ram, end, 0x02FF4000u, 0x02FF8000u)) {
            *why = "overlaps_opendsi_dtcm"; return false;
        }
        return true;
    }
    if (arm7 && ram >= 0x037F8000u && end <= 0x03810000u)
        return true;   // ARM7 WRAM + shared WRAM
    if (arm7 && ram >= 0x03000000u && end <= 0x03040000u && isDSiMode())
        return true;   // DSi NWRAM (TWL ARM7 code)
    *why = "outside_ram";
    return false;
}

// -------------------------------------------------------------- DLDI --
// DS mode only. The target app gets a copy of the OpenDSi SD driver.
// DLDI header (public spec): +0x00 magic 0xBF8DA5ED, +0x04 " Chishm\0",
// +0x0D driver size log2, +0x0E fix flags, +0x0F allocated size log2,
// +0x40..+0x5F section pointers, +0x60 io type, +0x64 features,
// +0x68..+0x7F function pointers.
#include <nds/arm9/dldi.h>

static const char *dldi_patch(uint8_t *bin, uint32_t ram, uint32_t size)
{
    const uint8_t *drv = (const uint8_t *)io_dldi_data;
    if (!drv || rd32(drv) != 0xBF8DA5EDu)
        return "no_driver_in_opendsi";
    uint32_t at = 0;
    bool found = false;
    for (uint32_t o = 0; o + 0x80 <= size; o += 4) {
        if (rd32(bin + o) == 0xBF8DA5EDu && !memcmp(bin + o + 4, " Chishm", 8)) {
            at = o; found = true; break;
        }
    }
    if (!found)
        return "target_has_no_dldi_stub";
    uint8_t *dst = bin + at;
    uint8_t alloc = dst[0x0F];
    if (drv[0x0D] > alloc)
        return "driver_larger_than_stub";

    uint32_t old_start = rd32(drv + 0x40), old_end = rd32(drv + 0x44);
    uint32_t len = old_end - old_start;
    if (len > (1u << alloc) || at + len > size)
        return "driver_does_not_fit";
    uint32_t new_start = ram + at;
    int32_t delta = (int32_t)(new_start - old_start);
    memcpy(dst, drv, len);
    dst[0x0F] = alloc;   // keep the target's allocated size

    #define FIXW(ptr) do { uint32_t v_ = rd32(ptr); \
        if (v_ >= old_start && v_ < old_end + 0x8000u) { v_ += delta; \
        (ptr)[0] = v_; (ptr)[1] = v_ >> 8; (ptr)[2] = v_ >> 16; (ptr)[3] = v_ >> 24; } } while (0)
    for (uint32_t o = 0x40; o < 0x60; o += 4)
        FIXW(dst + o);
    for (uint32_t o = 0x68; o < 0x80; o += 4)
        FIXW(dst + o);

    uint8_t flags = drv[0x0E];
    uint32_t g0 = rd32(drv + 0x48), g1 = rd32(drv + 0x4C);
    uint32_t t0 = rd32(drv + 0x50), t1 = rd32(drv + 0x54);
    uint32_t b0 = rd32(drv + 0x58), b1 = rd32(drv + 0x5C);
    if (flags & FIX_ALL)
        for (uint32_t o = 0x80; o + 4 <= len; o += 4)
            FIXW(dst + o);
    if (flags & FIX_GLUE)
        for (uint32_t a = g0; a + 4 <= g1; a += 4)
            FIXW(dst + (a - old_start));
    if (flags & FIX_GOT)
        for (uint32_t a = t0; a + 4 <= t1; a += 4)
            FIXW(dst + (a - old_start));
    if ((flags & FIX_BSS) && b1 > b0 && (b1 - old_start) <= (1u << alloc))
        memset(dst + (b0 - old_start), 0, b1 - b0);
    #undef FIXW
    BOOTLOG("NDS_DLDI", "result=patched name=\"%.48s\" at=%08lx size=%lu flags=%02x",
            (const char *)drv + 0x10, (unsigned long)new_start, (unsigned long)len, flags);
    return NULL;
}

// ---------------------------------------------------------- the stub --

typedef struct {
    uint32_t src9, dst9, len9;
    uint32_t src9i, dst9i, len9i;
    uint32_t entry9;
    uint32_t hdr_src;          // 0x1000 bytes of the ROM header (staged)
    uint32_t write_twl_hdr;    // 1 = copy DSi header to 0x02FFE000
    uint32_t write_ntr_mirror; // 1 = copy header to 0x027FFE00 too
    uint32_t argv_str;         // staged command line
    uint32_t argv_len;
    uint32_t mbox;
} boot9_params_t;

static inline ARM_CODE ITCM_CODE void wcopy(uint32_t dst, uint32_t src, uint32_t len)
{
    volatile uint32_t *d = (volatile uint32_t *)dst;
    const volatile uint32_t *s = (const volatile uint32_t *)src;
    for (uint32_t k = 0; k < (len + 3) / 4; k++)
        d[k] = s[k];
}

// Runs from ITCM. It must not call code in main RAM.
static ARM_CODE ITCM_CODE __attribute__((noreturn, noinline))
void boot9_stub(const boot9_params_t *pp)
{
    boot9_params_t p = *pp;   // copy to the DTCM stack

    REG_IME = 0;
    REG_IE = 0;
    REG_IF = ~0u;
    for (int k = 0; k < 4; k++) {
        *(volatile uint32_t *)(0x040000B8 + 12 * k) = 0;   // DMAxCNT
        *(volatile uint16_t *)(0x04000102 + 4 * k) = 0;    // TMxCNT_H
    }

    // Clean and invalidate the 4 KB data cache (4 ways x 32 lines x 32 B).
    for (uint32_t way = 0; way < 4; way++)
        for (uint32_t line = 0; line < 32; line++) {
            uint32_t idx = (way << 30) | (line << 5);
            asm volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(idx));
        }
    asm volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0));   // drain write buffer
    asm volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0));    // invalidate I-cache
    // Disable MPU (bit 0), D-cache (bit 2), I-cache (bit 12). TCMs stay on.
    uint32_t c1;
    asm volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(c1));
    c1 &= ~((1u << 0) | (1u << 2) | (1u << 12));
    asm volatile("mcr p15, 0, %0, c1, c0, 0" :: "r"(c1));

    volatile uint32_t *state = (volatile uint32_t *)(p.mbox + 84);
    *state = BOOT9_IN_STUB;

    wcopy(p.dst9, p.src9, p.len9);
    if (p.len9i)
        wcopy(p.dst9i, p.src9i, p.len9i);
    wcopy(0x02FFFE00u, p.hdr_src, 0x170);
    if (p.write_ntr_mirror)
        wcopy(0x027FFE00u, p.hdr_src, 0x170);
    if (p.write_twl_hdr)
        wcopy(0x02FFE000u, p.hdr_src, 0x1000);

    // argv block (homebrew convention): magic, pointer, length.
    volatile uint32_t *argv = (volatile uint32_t *)0x02FFFE70u;
    for (int k = 0; k < 8; k++)
        argv[k] = 0;
    if (p.argv_len) {
        argv[0] = 0x5F617267u;   // "_arg"
        argv[1] = p.argv_str;
        argv[2] = p.argv_len;
    }

    while (*state != BOOT7_COPIED)
        ;
    REG_IPC_SYNC = 0;
    REG_IPC_FIFO_CR = IPC_FIFO_SEND_CLEAR | IPC_FIFO_ERROR;
    *state = BOOT9_GO;

    asm volatile(
        "mov r0, #0\n"
        "mov r1, #0\n"
        "mov r2, #0\n"
        "mov r3, #0\n"
        "bx  %0\n" :: "r"(p.entry9) : "r0", "r1", "r2", "r3");
    __builtin_unreachable();
}

// ------------------------------------------------------- public API --

static bool read_at(FILE *f, uint32_t off, void *dst, uint32_t len)
{
    tm_fs_busy = true;
    bool ok = fseek(f, off, SEEK_SET) == 0 && fread(dst, 1, len, f) == len;
    tm_fs_busy = false;
    return ok;
}

static void fail(nds_result_t *r, const char *stage, const char *reason)
{
    snprintf(r->stage, sizeof(r->stage), "%s", stage);
    snprintf(r->reason, sizeof(r->reason), "%s", reason);
    BOOTLOG("NDS_FAIL", "stage=%s reason=%s", stage, reason);
}

bool nds_boot(const char *path, bool dry_run, nds_result_t *r)
{
    memset(r, 0, sizeof(*r));
    uint32_t t_start = tm_ms();
    crash_stage = "nds_header";
    BOOTLOG("NDS_BEGIN", "path=%s dry_run=%d dsi_mode=%d", path, dry_run, isDSiMode());

    FILE *f = fopen(path, "rb");
    if (!f) { fail(r, "open", "file_open_failed"); return false; }
    fseek(f, 0, SEEK_END);
    uint32_t fsize = ftell(f);

    uint32_t slo, shi;
    stage_window(&slo, &shi);
    uint32_t heap_top = (uint32_t)sbrk(0);
    if (heap_top >= slo) {
        fclose(f);
        fail(r, "stage", "opendsi_heap_reaches_stage_window");
        return false;
    }

    // Stage layout: [header 4 KB][argv 256 B][arm9][arm9i][arm7][arm7i]
    uint8_t *hdr = (uint8_t *)slo;
    if (!read_at(f, 0, hdr, fsize < 0x1000 ? fsize : 0x1000)) {
        fclose(f); fail(r, "header", "read_failed"); return false;
    }
    ndsinfo_t h;
    parse_header(hdr, &h);
    memcpy(r->gamecode, h.gamecode, 4);
    r->unitcode = h.unitcode;
    BOOTLOG("NDS_HEADER", "title=%.12s code=%.4s unit=%02x arm9=%08lx@%08lx+%lx "
            "arm7=%08lx@%08lx+%lx hdr_crc=%04x/%04x logo_crc=%04x file_size=%lu",
            h.title, h.gamecode, h.unitcode,
            (unsigned long)h.arm9_entry, (unsigned long)h.arm9_ram, (unsigned long)h.arm9_size,
            (unsigned long)h.arm7_entry, (unsigned long)h.arm7_ram, (unsigned long)h.arm7_size,
            h.header_crc, h.header_crc_calc, h.logo_crc, (unsigned long)fsize);

    if (h.header_crc != h.header_crc_calc) {
        fclose(f); fail(r, "header", "header_crc_mismatch"); return false;
    }

    // Classify.
    bool homebrew = !memcmp(h.gamecode, "####", 4) || h.arm9_off < 0x4000;
    bool secure_encrypted = false;
    if (!homebrew) {
        uint8_t sa[8];
        if (read_at(f, 0x4000, sa, 8))
            secure_encrypted = !(rd32(sa) == 0xE7FFDEFFu && rd32(sa + 4) == 0xE7FFDEFFu);
    }
    r->retail = !homebrew;
    BOOTLOG("NDS_CLASS", "kind=%s unit=%s secure_area=%s modcrypt=%d",
            homebrew ? "homebrew" : "retail",
            h.unitcode == 0 ? "NTR" : h.unitcode == 2 ? "hybrid" : h.unitcode == 3 ? "TWL" : "other",
            homebrew ? "none" : (secure_encrypted ? "encrypted" : "decrypted"),
            (h.flags_1c >> 1) & 1);

    if (secure_encrypted) {
        fclose(f); fail(r, "classify", "secure_area_encrypted_no_decryptor"); return false;
    }
    bool twl = (h.unitcode & 0x02) && isDSiMode();
    if (twl && (h.flags_1c & 0x02)) {
        fclose(f); fail(r, "classify", "modcrypt_area_not_supported"); return false;
    }
    if ((h.unitcode & 0x03) == 0x03 && !isDSiMode()) {
        fclose(f); fail(r, "classify", "dsi_only_rom_in_ds_mode"); return false;
    }

    // Check destinations.
    const char *why = "";
    if (!dest_ok(h.arm9_ram, h.arm9_size, false, &why)) {
        fclose(f); fail(r, "arm9_dest", why); return false;
    }
    if (!dest_ok(h.arm7_ram, h.arm7_size, true, &why)) {
        fclose(f); fail(r, "arm7_dest", why); return false;
    }
    if (twl && h.arm9i_size && !dest_ok(h.arm9i_ram, h.arm9i_size, false, &why)) {
        fclose(f); fail(r, "arm9i_dest", why); return false;
    }
    if (twl && h.arm7i_size && !dest_ok(h.arm7i_ram, h.arm7i_size, true, &why)) {
        fclose(f); fail(r, "arm7i_dest", why); return false;
    }

    // Lay out the staging window.
    uint32_t p = slo + 0x1000;
    uint32_t argv_at = p; p += 0x100;
    uint32_t s9 = p;  p += (h.arm9_size + 31) & ~31u;
    uint32_t s9i = p; p += twl ? ((h.arm9i_size + 31) & ~31u) : 0;
    uint32_t s7 = p;  p += (h.arm7_size + 31) & ~31u;
    uint32_t s7i = p; p += twl ? ((h.arm7i_size + 31) & ~31u) : 0;
    if (p > shi) { fclose(f); fail(r, "stage", "binaries_larger_than_stage_window"); return false; }

    struct { uint32_t lo, hi; const char *n; } dst[4] = {
        { h.arm9_ram, h.arm9_ram + h.arm9_size, "arm9" },
        { h.arm7_ram, h.arm7_ram + h.arm7_size, "arm7" },
        { twl ? h.arm9i_ram : 0, twl ? h.arm9i_ram + h.arm9i_size : 0, "arm9i" },
        { twl ? h.arm7i_ram : 0, twl ? h.arm7i_ram + h.arm7i_size : 0, "arm7i" },
    };
    for (int k = 0; k < 4; k++) {
        if (dst[k].hi == dst[k].lo)
            continue;
        if (overlap(dst[k].lo, dst[k].hi, slo, p)) {
            fclose(f);
            char msg[64];
            snprintf(msg, sizeof(msg), "%s_overlaps_stage_window", dst[k].n);
            fail(r, "stage", msg);
            return false;
        }
        if (overlap(dst[k].lo, dst[k].hi, ODSI_MBOX_ADDR, ODSI_MBOX_ADDR + 0x1000)) {
            fclose(f); fail(r, "stage", "binary_overlaps_mailbox"); return false;
        }
    }

    // Read the binaries.
    crash_stage = "nds_stage";
    uint32_t t_read = tm_ms();
    bool ok = read_at(f, h.arm9_off, (void *)s9, h.arm9_size) &&
              read_at(f, h.arm7_off, (void *)s7, h.arm7_size);
    if (ok && twl && h.arm9i_size)
        ok = read_at(f, h.arm9i_off, (void *)s9i, h.arm9i_size);
    if (ok && twl && h.arm7i_size)
        ok = read_at(f, h.arm7i_off, (void *)s7i, h.arm7i_size);
    fclose(f);
    if (!ok) { fail(r, "stage", "binary_read_failed"); return false; }
    uint32_t bytes = h.arm9_size + h.arm7_size + (twl ? h.arm9i_size + h.arm7i_size : 0);
    uint32_t read_ms = tm_ms() - t_read;
    r->stage_ms = read_ms;
    r->bytes = bytes;
    BOOTLOG("NDS_STAGED", "bytes=%lu read_ms=%lu kbps=%lu", (unsigned long)bytes,
            (unsigned long)read_ms,
            (unsigned long)(read_ms ? bytes / read_ms : 0));

    if (!isDSiMode() && homebrew) {
        const char *e = dldi_patch((uint8_t *)s9, h.arm9_ram, h.arm9_size);
        if (e)
            BOOTLOG("NDS_DLDI", "result=skipped reason=%s", e);
    }

    // Command line: "<drive>/<path>\0".
    char *argv = (char *)argv_at;
    const char *drive = fatGetDefaultDrive();
    int alen = snprintf(argv, 0x100, "%s%s", strncmp(path, drive, strlen(drive)) ? drive : "",
                        path[0] == '/' && drive[strlen(drive) - 1] == '/' ? path + 1 : path);
    alen += 1;

    if (r->retail) {
        // OpenDSi does not patch card reads (yet). The game reads its own
        // ROM through the slot-1 card bus. The slot is empty or another
        // card. Record this before the jump.
        BOOTLOG("NDS_WARN", "retail=1 card_read_patch=absent save_redirect=absent "
                "expect=hang_at_first_card_read");
    }

    r->total_ms = tm_ms() - t_start;
    if (dry_run) {
        BOOTLOG("NDS_DRYRUN", "result=ok total_ms=%lu", (unsigned long)r->total_ms);
        return true;
    }

    // ---- point of no return ----
    // Stop Wi-Fi: the next program must find the radio in a clean state.
    // Before NDS_JUMP: that line must stay the last one (PREV_SESSION check).
    net_shutdown();
    BOOTLOG("NDS_JUMP", "entry9=%08lx entry7=%08lx total_ms=%lu argv=%s",
            (unsigned long)h.arm9_entry, (unsigned long)h.arm7_entry,
            (unsigned long)r->total_ms, argv);
    crash_stage = "nds_handoff";
    crash_stop();

    odsi_mbox_t *m = ODSI_MBOX;
    m->arm7_src = s7; m->arm7_dst = h.arm7_ram; m->arm7_len = h.arm7_size;
    m->arm7_entry = h.arm7_entry;
    m->arm7i_src = s7i; m->arm7i_dst = twl ? h.arm7i_ram : 0;
    m->arm7i_len = twl ? h.arm7i_size : 0;
    m->boot_state = BOOT7_IDLE;

    static boot9_params_t bp;
    bp.src9 = s9; bp.dst9 = h.arm9_ram; bp.len9 = h.arm9_size;
    bp.src9i = s9i; bp.dst9i = twl ? h.arm9i_ram : 0; bp.len9i = twl ? h.arm9i_size : 0;
    bp.entry9 = h.arm9_entry;
    bp.hdr_src = (uint32_t)hdr;
    bp.write_twl_hdr = twl;
    bp.write_ntr_mirror = isDSiMode() && h.unitcode == 0;
    bp.argv_str = argv_at;
    bp.argv_len = alen;
    bp.mbox = (uint32_t)m;

    DC_FlushAll();

    // VRAM C becomes ARM7 WRAM at 0x06000000 for the ARM7 stub.
    VRAM_C_CR = VRAM_ENABLE | VRAM_C_ARM7_0x06000000;
    // All shared WRAM to ARM7 (the DS boot state).
    *(volatile uint8_t *)0x04000247 = 3;   // WRAMCNT

    fifoSendValue32(ODSI_FIFO, ODSI_CMD_BOOT);
    uint32_t t_wait = tm_ms();
    while (1) {
        DC_InvalidateRange(m, 128);
        if (m->boot_state == BOOT7_IN_STUB)
            break;
        if (tm_ms() - t_wait > 2000) {
            fail(r, "handoff", "arm7_did_not_enter_stub");
            crash_init();
            return false;
        }
    }
    boot9_stub(&bp);
}

void nds_check_last_session(void)
{
    // If BOOT.LOG ends with NDS_JUMP, the last launch never came back.
    // Only the last 512 bytes are read (the log was read whole: boot time
    // grew with the log).
    FILE *f = fopen(LOG_BOOT, "r");
    if (!f)
        return;
    char tail[513];
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long from = size > 512 ? size - 512 : 0;
    fseek(f, from, SEEK_SET);
    size_t n = fread(tail, 1, 512, f);
    fclose(f);
    tail[n] = 0;
    while (n && (tail[n - 1] == '\n' || tail[n - 1] == '\r'))
        tail[--n] = 0;
    char *last = strrchr(tail, '\n');
    last = last ? last + 1 : tail;
    if (last[0] == 'T' && strstr(last, " NDS_JUMP ")) {
        BOOTLOG("PREV_SESSION", "result=no_return_after_jump note=target_ran_or_hung "
                "last=\"%s\"", last);
    }
}
