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

#include "report.h"
#include "nds_patch.h"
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
#include "../../cardeng/card.h"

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
    uint32_t clr7;                 // card game: end of the ARM7 binary at its place
    uint32_t card_id;              // a card game: DS mode registers and the firmware's data for it (0: no)
} boot9_params_t;

static inline ARM_CODE __attribute__((always_inline)) void wcopy(uint32_t dst, uint32_t src, uint32_t len)
{
    volatile uint32_t *d = (volatile uint32_t *)dst;
    const volatile uint32_t *s = (const volatile uint32_t *)src;
    for (uint32_t k = 0; k < (len + 3) / 4; k++)
        d[k] = s[k];
}

// Runs from ITCM. It must not call code in main RAM.
// v152e: linked in main RAM (section .boot9, no calls, no absolute code addresses: it can
// run at any address) and copied into the free ITCM after __itcm_end before the call (the
// translator's stub area: not in use at NDS boot). Its 460 bytes of ITCM go to the
// translator (stubs and hot blocks).
static ARM_CODE __attribute__((section(".boot9"), noreturn, noinline, noclone, used))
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
    if (p.card_id) {                                         // new shared WRAM bank C0 to the ARM7, for its card engine (only the ARM9 can give it)
        *(volatile uint32_t *)0x0400405Cu = 0;
        *(volatile uint8_t *)0x0400404Cu = 0x81;
    }
    *state = BOOT9_IN_STUB;

    wcopy(p.dst9, p.src9, p.len9);
    if (p.len9i)
        wcopy(p.dst9i, p.src9i, p.len9i);
    // The DS firmware leaves cleared RAM: some games use words that they never set.
    if (p.card_id) SH->p0[2] = 1;                            // the program is in its place: the ARM7 may decrypt its secure area
    if (p.card_id) for (uint32_t a = (p.dst9 + p.len9 + 3) & ~3u; a < 0x02380000u; a += 4) *(volatile uint32_t *)a = 0;
    wcopy(0x02FFFE00u, p.hdr_src, 0x170);
    if (p.write_ntr_mirror)
        wcopy(0x027FFE00u, p.hdr_src, 0x170);
    if (p.write_twl_hdr)
        wcopy(0x02FFE000u, p.hdr_src, 0x1000);

    if (p.card_id) {
        // What the DS firmware leaves for a card game (GBATEK "DS Cartridge/firmware boot"): card ID, header CRCs, boot indicator, user settings.
        for (uint32_t a = 0x027FF000u; a < 0x027FFC80u; a += 4) *(volatile uint32_t *)a = 0;
        *(volatile uint32_t *)0x027FF800u = p.card_id; *(volatile uint32_t *)0x027FF804u = p.card_id;
        *(volatile uint32_t *)0x027FFC00u = p.card_id; *(volatile uint32_t *)0x027FFC04u = p.card_id;
        uint32_t crc = (*(volatile uint32_t *)(p.hdr_src + 0x15C) >> 16) | (*(volatile uint32_t *)(p.hdr_src + 0x6C) << 16);
        *(volatile uint32_t *)0x027FF808u = crc; *(volatile uint32_t *)0x027FFC08u = crc;
        *(volatile uint32_t *)0x027FF850u = 0x5835; *(volatile uint32_t *)0x027FFC10u = 0x5835;
        *(volatile uint32_t *)0x027FFC30u = 0xFFFF; *(volatile uint32_t *)0x027FFC40u = 1;
        wcopy(0x027FFC80u, 0x02FFFC80u, 0x70);
        // SDK 5 can read all this 8 MB higher (seen in games also for the DSi, unit code 2). On a DS that is the same memory for every
        // game; here 16 MB are open: always a copy (T243).
        wcopy(0x02FFF000u, 0x027FF000u, 0xE00);
        // DS clock (67 MHz), DS hardware; 16 MB of RAM stay open. No new shared WRAM in the DS memory map.
        *(volatile uint32_t *)0x04004054u = 0; *(volatile uint32_t *)0x04004058u = 0; *(volatile uint32_t *)0x0400405Cu = 0;
        // The clock change: this code runs in ITCM, and no other memory or register may be used for some cycles after the write (GBATEK, SCFG_CLK).
        asm volatile("mcr p15, 0, %1, c7, c10, 4\n strh %1, [%0]\n mov r3, #64\n1: subs r3, r3, #1\n bne 1b\n" :: "r"(0x04004004u), "r"(0) : "r3", "cc", "memory");
        *(volatile uint32_t *)0x04004008u = (*(volatile uint32_t *)0x04004008u & ~0x00003EFFu) | 0x8000u;      // still open (bits 8, 16): the new DMA with its interrupts, for the card engine
        asm volatile("nop");                                                    // the size of this code stays (addresses behind it)
    }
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
    if (p.card_id) for (uint32_t a = p.clr7; a < 0x02400000u; a += 4) *(volatile uint32_t *)a = 0;
    REG_IPC_SYNC = 0;
    REG_IPC_FIFO_CR = IPC_FIFO_SEND_CLEAR | IPC_FIFO_ERROR;
    if (p.card_id) {
        // Display, keys, timers and FIFOs as after a reset. Above all no VBlank interrupt of ours: a request that waits in IF goes to the
        // game's handler before the game has set up its data (Shrek Super Slam, Tank Battles). Start right after the start of a VBlank.
        *(volatile uint16_t *)0x04000004u = 0; *(volatile uint16_t *)0x04000132u = 0;
        *(volatile uint16_t *)0x04000304u = 0x820F;     // screens, both 2D engines and the 3D engine on: some games never turn the 3D engine on (Golden Compass)
        for (uint32_t e = 0x04000000u; e <= 0x04001000u; e += 0x1000) {
            *(volatile uint32_t *)e = 0; *(volatile uint32_t *)(e + 0x6C) = 0;
            for (uint32_t a = 8; a < 0x58; a += 4) *(volatile uint32_t *)(e + a) = 0;
        }
        *(volatile uint32_t *)0x04000064u = 0;
        // Empty video memory: palettes, sprites, all banks but C (the ARM7 is in it). Then all banks off.
        for (uint32_t a = 0; a < 0x800; a += 4) { *(volatile uint32_t *)(0x05000000u + a) = 0; *(volatile uint32_t *)(0x07000000u + a) = 0; }
        for (uint32_t k = 0; k < 10; k++) if (k != 2 && k != 7) *(volatile uint8_t *)(0x04000240u + k) = 0x80;     // 7 is WRAMCNT
        for (uint32_t a = 0x06800000u; a < 0x068A4000u; a += 4) { if (a == 0x06840000u) a = 0x06860000u; *(volatile uint32_t *)a = 0; }
        for (uint32_t k = 0; k < 10; k++) if (k != 2 && k != 7) *(volatile uint8_t *)(0x04000240u + k) = 0;
        while (*(volatile uint16_t *)0x04000006u == 193) ;
        while (*(volatile uint16_t *)0x04000006u != 193) ;
        REG_IF = ~0u;
    }
    *state = BOOT9_GO;
    if (p.card_id) {
        while (*state != BOOT7_LEFT) ;
        for (uint32_t n = 0; n < 1000; n++) asm volatile("nop");                                                  // its last instructions in bank C
        *(volatile uint8_t *)0x04000242u = 0x80;
        for (uint32_t a = 0x06840000u; a < 0x06840400u; a += 4) *(volatile uint32_t *)a = 0;                      // where its start code was
        *(volatile uint8_t *)0x04000242u = 0;
    }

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

// After a GBA run the heap top stays high (the ROM cache, translator and
// audio memory are kept; free() does not lower sbrk): no NDS can be staged
// until the next boot. The menu then restarts into the NDS (launch.txt).
bool nds_heap_blocks_stage(void)
{
    uint32_t slo, shi;
    stage_window(&slo, &shi);
    return (uint32_t)sbrk(0) >= slo;
}

// A DS card game from the SD card (DSi mode). The game gets its 4 MB; the RAM above holds two small engines (cardeng/), a cache of the
// ROM file (344 blocks of 32 KB) and the save chip's content. The game's own card functions are changed in RAM (nds_patch.c): the ARM9
// takes pages from the cache, the ARM7 reads missing blocks from the SD card and writes the .sav. The files on the card stay as they are.
#include <nds/disc_io.h>
#include <sys/stat.h>
#define CARD_ID   0x00003FC2u
#define CARD_S7   0x023C0000u              // ARM7 binary (its place 02380000h.. stays free)
#define CARD_HDR  0x023FE000u              // header, argv
#define CARD_S9   0x02800000u              // ARM9 binary: read, unpacked and patched here (a cache area: empty at the start)
#define CARD_ROOM 0x00380000u
static uint32_t card_n9;

// Where the sectors of a file are on the card: own walk through the FAT (read only).
static uint32_t fat_vol, fat_start, fat_data, fat_spc, fat_at = ~0u; static bool fat_16; static uint8_t fat_buf[512] __attribute__((aligned(32)));
static bool sd_sector(uint32_t s) { if (fat_at == s) return true; fat_at = ~0u; if (!get_io_dsisd()->readSectors(s, 1, fat_buf)) return false; fat_at = s; return true; }
static bool fat_open(void)
{
    fat_vol = 0; fat_at = ~0u;
    if (!sd_sector(0) || rd16(fat_buf + 510) != 0xAA55) return false;
    if (!((fat_buf[0] == 0xEB || fat_buf[0] == 0xE9) && rd16(fat_buf + 11) == 512 && fat_buf[13])) {
        fat_vol = rd32(fat_buf + 0x1C6);
        if (!sd_sector(fat_vol) || rd16(fat_buf + 510) != 0xAA55 || rd16(fat_buf + 11) != 512 || !fat_buf[13]) return false;
    }
    uint32_t n = rd16(fat_buf + 22); fat_16 = n != 0;
    if (!n) n = rd32(fat_buf + 36);
    fat_spc = fat_buf[13]; fat_start = fat_vol + rd16(fat_buf + 14);
    fat_data = fat_start + fat_buf[16] * n + (rd16(fat_buf + 17) * 32u + 511) / 512;
    return n != 0;
}
static bool card_extents(FILE *f, uint32_t bytes, cardext_t *x, uint32_t max, uint32_t *nx)
{
    struct stat st; uint32_t n = 0, sec = 0, total = (bytes + 511) / 512;
    if (fstat(fileno(f), &st)) return false;
    for (uint32_t c = st.st_ino; sec < total;) {
        if (c < 2 || c >= (fat_16 ? 0xFFF8u : 0x0FFFFFF8u)) return false;
        uint32_t d = fat_data + (c - 2) * fat_spc, k = total - sec < fat_spc ? total - sec : fat_spc;
        if (n && x[n - 1].disk + x[n - 1].n == d) x[n - 1].n += k;
        else { if (n == max) return false; x[n] = (cardext_t){ sec, d, k }; n++; }
        sec += k;
        if (!sd_sector(fat_start + (fat_16 ? c / 256 : c / 128))) return false;
        c = fat_16 ? rd16(fat_buf + (c % 256) * 2) : rd32(fat_buf + (c % 128) * 4) & 0x0FFFFFFFu;
    }
    *nx = n;
    return true;
}
// T209: the first sector of a file on the card (0: not known).
__attribute__((noinline, section(".late9"))) uint32_t file_sector0(FILE *f)
{
    struct stat st;                                              // (not card_extents: a second caller would change nds_boot_run's layout)
    return !fstat(fileno(f), &st) && st.st_ino >= 2 && fat_open() ? fat_data + ((uint32_t)st.st_ino - 2) * fat_spc : 0;
}
// T255: other loaders keep the save in the folder "saves" next to the game. If the game has no save of its own here (no file, or an empty
// chip), it starts with a copy of that one. The original is never changed.
__attribute__((noinline, section(".latez"))) static bool sav_empty(FILE *f, uint8_t *b, uint32_t bs)
{
    size_t n;
    while ((n = fread(b, 1, bs, f)) != 0) for (size_t i = 0; i < n; i++) if (b[i] != 0xFF) return false;
    return !ferror(f);
}
__attribute__((noinline, section(".latez"))) bool save_adopt(const char *sav)
{
    enum { BS = 16384, PN = 400 };
    const char *sl = strrchr(sav, '/');
    uint8_t *b = sl && strlen(sav) + 8 < PN ? malloc(BS + 2 * PN) : NULL;
    if (!b) return false;
    char *src = (char *)b + BS, *tmp = src + PN; bool ok = false; struct stat st; FILE *f = NULL, *o = NULL;
    snprintf(src, PN, "%.*s/saves%s", (int)(sl - sav), sav, sl); snprintf(tmp, PN, "%s.imp", sav);
    if (stat(src, &st) || !S_ISREG(st.st_mode) || st.st_size < 512 || st.st_size > 0x100000) goto out;
    if ((f = fopen(sav, "rb"))) { ok = sav_empty(f, b, BS); fclose(f); f = NULL; if (!ok) goto out; ok = false; }   // its own save wins
    if (!(f = fopen(src, "rb")) || sav_empty(f, b, BS) || ferror(f) || fseek(f, 0, SEEK_SET) || !(o = fopen(tmp, "wb"))) goto out;
    uint32_t done = 0; size_t n;
    while ((n = fread(b, 1, BS, f)) != 0 && fwrite(b, 1, n, o) == n) done += n;
    ok = !ferror(f) && done == (uint32_t)st.st_size;
    if (fclose(o)) ok = false;
    o = NULL;
    if (ok) { remove(sav); ok = rename(tmp, sav) == 0; }                 // (stopped in between: the next start copies again)
    if (!ok) remove(tmp);
    BOOTLOG("SAVE_ADOPT", "ok=%d bytes=%lu", ok, (unsigned long)done);
out:
    if (f) fclose(f);
    if (o) fclose(o);
    free(b);
    return ok;
}
// T269: the size of the chip. A game gives the SDK the type of its chip (device | log2 of the size << 8), so this number is a constant in its
// program: in 591 of 602 games with a known chip. With the one of the 1 MB chip, or without any of them, the image gets 1 MB.
__attribute__((noinline, section(".latez"))) static bool chip_1mb(void)
{
    static const uint16_t type[] = { 0x901, 0xD01, 0x1001, 0x1101, 0x1202, 0x1302, 0xF03 };
    bool any = false;
    for (const uint32_t *w = (const uint32_t *)CARD_S9, *e = w + card_n9 / 4; w < e; w++) {
        uint32_t v = *w;
        if (v - 0x901u > 0x1402u - 0x901u) continue;
        if (v == 0x1402) return true;
        for (uint32_t i = 0; i < sizeof type / sizeof *type; i++) if (v == type[i]) any = true;
    }
    return !any;
}
// <rom>.sav: the content of the save chip. A missing file is made (512 KB or 1 MB, FFh = an empty chip); one that is there keeps its size, but
// one of 512 KB of a game with a 1 MB chip (made by an earlier version) gets its second half.
__attribute__((noinline, long_call, section(".latez"))) static bool card_save(const char *path, nds_result_t *r)
{
    static char sp[300]; const char *dot = strrchr(path, '.'), *sl = strrchr(path, '/');
    int stem = dot && (!sl || dot > sl) ? (int)(dot - path) : (int)strlen(path);
    snprintf(sp, sizeof sp, "%.*s.sav", stem, path);
    tm_fs_busy = true;
    save_adopt(sp);
    FILE *f = fopen(sp, "rb"); uint32_t n = 0; bool made = false;
    if (f) { fseek(f, 0, SEEK_END); n = (uint32_t)ftell(f); if (!n) { fclose(f); f = NULL; } }
    bool big = n > 0x80000 || ((!n || n == 0x80000) && chip_1mb());
    uint32_t room = big ? 0x100000 : 0x80000; uint8_t *s = (uint8_t *)(big ? CARD_SAVE_1M : CARD_SAVE);
    memset(s, 0xFF, room);
    if (!f || (big && n == 0x80000)) {
        made = !f;
        if (f) fclose(f);
        f = fopen(sp, made ? "wb" : "ab"); bool ok = f && fwrite(s, 1, room - n, f) == room - n;
        if (f && fclose(f)) ok = false;
        f = ok || !made ? fopen(sp, "rb") : NULL;                         // (no room for the second half: the first one is still good)
        if (ok) n = room;
    }
    if (n > room) n = room;
    if (big) { SH->sv_at = CARD_SAVE_1M; SH->sv_mask = 0xFFFFF; SH->slots = CARD_SLOTS_1M; }
    bool ok = f && fseek(f, 0, SEEK_SET) == 0 && fread(s, 1, n, f) == n && card_extents(f, n, SH->sav, 64, (uint32_t *)&SH->sav_exts);
    if (f) fclose(f);
    tm_fs_busy = false;
    SH->sav_sectors = n / 512;
    BOOTLOG("NDS_SAVE", "ok=%d new=%d bytes=%lu pieces=%lu", ok, made, (unsigned long)n, (unsigned long)SH->sav_exts);
    if (!ok) fail(r, "card", "save_file_not_ready");
    return ok;
}
// A test run (autorun NDSTEST n): the player's save files are not touched; the engine writes its picture into this file and restarts.
uint32_t nds_test_frames; char nds_test_name[24];                    // name: a result file of its own (many games in one chain)
#define TEST_FILE "/OpenDSi/test/ndsshot.bin"
static bool card_test_file(nds_result_t *r)
{
    memset((void *)CARD_SAVE, 0xFF, 0x80000);
    tm_fs_busy = true;
    char name[64]; snprintf(name, sizeof name, nds_test_name[0] ? "sd:/OpenDSi/test/nds_%s.bin" : "%s", nds_test_name[0] ? nds_test_name : TEST_FILE);
    FILE *f = fopen(name, "rb+"); uint32_t n = 0;
    if (f) { fseek(f, 0, SEEK_END); n = (uint32_t)ftell(f); }
    if (n < CARD_TEST_FILE) {
        if (f) fclose(f);
        f = fopen(name, "wb"); bool ok = f && fwrite((void *)CARD_SAVE, 1, CARD_TEST_FILE, f) == CARD_TEST_FILE;
        if (f && fclose(f)) ok = false;
        f = ok ? fopen(name, "rb") : NULL;
    } else {                                                           // no result of an earlier run may stay
        memset((void *)CARD_SAVE, 0, 512); fseek(f, 0, SEEK_SET); fwrite((void *)CARD_SAVE, 1, 512, f); fflush(f); memset((void *)CARD_SAVE, 0xFF, 512);
    }
    bool ok = f && card_extents(f, CARD_TEST_FILE, SH->sav, 64, (uint32_t *)&SH->sav_exts);
    if (f) fclose(f);
    tm_fs_busy = false;
    SH->test = nds_test_frames; SH->sav_sectors = 0; memset((void *)CARD_TRACE, 0, 0x8000);
    if (!ok) fail(r, "card", "test_file_not_ready");
    return ok;
}
// A player's run is recorded if this file is on the card (it is never made here): the last 34 s before the game is left (eng9.c, eng7.c).
#define REC_FILE "/OpenDSi/test/ndsplay.bin"
static void card_rec_file(void)
{
    tm_fs_busy = true;
    FILE *f = fopen(REC_FILE, "rb"); uint32_t n = 0;
    if (f) { fseek(f, 0, SEEK_END); if ((uint32_t)ftell(f) >= CARD_REC_FILE && card_extents(f, CARD_REC_FILE, SH->log, 8, &n)) SH->log_exts = n; fclose(f); }
    tm_fs_busy = false;
    if (SH->log_exts) { memset((void *)CARD_TRACE, 0, 0x10000); BOOTLOG("NDS_RECORD", "file=%s pieces=%lu", REC_FILE, (unsigned long)n); }
}
// T253: the note about a crash or a freeze of the game (card.h cardbox_t).
#define BOX_FILE "/OpenDSi/logs/NDSBOX.BIN"
#define TWS(s) ({ static const char x_[] __attribute__((section(".twl.rodata"))) = s; (const char *)x_; })
__attribute__((used, naked, noinline, target("thumb"), section(".latez"))) static void box_pad(void) { asm(".space 844"); }      // card_box and nds_box_read went to the cold area: the code behind stays
__attribute__((noinline, section(".twl.text"))) static void card_box(const char *path, uint32_t found)
{
    extern void ui_restart_block(uint16_t *b); void nds_box_read(void);
    *(uint32_t *)CARD_BOOT = 0; ui_restart_block((uint16_t *)CARD_BOOT);
    nds_box_read();                                                    // a note that nobody has read yet
    memset(BOX, 0, 512); BOX->magic = BOX_MAGIC; BOX->state = 1; BOX->found = found; BOX->free7[8] = (uint32_t)rep_info;
    snprintf(BOX->ver, sizeof BOX->ver, "%s", ODSI_VERSION);
    tm_fs_busy = true;
    FILE *f = fopen(BOX_FILE, "rb+");
    if (!f) f = fopen(BOX_FILE, "wb+");
    static char p[512]; snprintf(p, sizeof p, "%s", path);               // the second sector: the path (only OpenDSi writes it)
    bool ok = f && fwrite(BOX, 1, 512, f) == 512 && fwrite(p, 1, 512, f) == 512 && !fflush(f) && !fsync(fileno(f));
    if (f && fclose(f)) ok = false;
    f = ok ? fopen(BOX_FILE, "rb") : NULL;
    SH->box = f ? file_sector0(f) : 0;
    if (f) fclose(f);
    tm_fs_busy = false;
}
// At the start of OpenDSi: a note of the last DS game becomes lines of CRASH.LOG as after a crash of a GBA game (report.c reads them).
__attribute__((noinline, section(".twl.text"))) void nds_box_read(void)
{
    static cardbox_t b; static char p[512]; FILE *f = fopen(BOX_FILE, "rb+");
    if (!f) return;
    if (fread(&b, 1, 512, f) == 512 && fread(p, 1, 512, f) == 512 && b.magic == BOX_MAGIC && b.state == 2) {
        b.ver[15] = 0; p[255] = 0; b.state = 0;
        unsigned long s = b.vbl7 / 60; const uint32_t *q = b.bios, *r = (const uint32_t *)b.r; bool regs = b.kind == BOX_ARM9;
        CRASHLOG("CONTEXT", "build=- ver=%s rom=%s", b.ver, p);
        if (b.kind >= BOX_STILL) CRASHLOG("HANG", "cpu=ARM9 pc=%08lx stage=%s ran=%lu vbl9=%lu req=%lu cur=%lu errs=%lu info=%08lx", (unsigned long)b.pc, b.kind == BOX_CARD ? "ds_card" : b.kind == BOX_BLANK ? "ds_blank" : "ds_game", s, (unsigned long)b.vbl9, (unsigned long)b.req, (unsigned long)b.cur, (unsigned long)b.errs, (unsigned long)b.found);
        else CRASHLOG("EXCEPTION", "cpu=%s kind=DS_GAME pc=%08lx stage=ds_game ran=%lu vbl9=%lu req=%lu cur=%lu errs=%lu info=%08lx", regs ? "ARM9" : "ARM7", (unsigned long)b.pc, s, (unsigned long)b.vbl9, (unsigned long)b.req, (unsigned long)b.cur, (unsigned long)b.errs, (unsigned long)b.found);
        if (!regs) {                                                       // T302, order: tools_night/p302.py
            const uint32_t v[16] = { b.free7[8], r[0], r[1], r[2], r[3], r[4], r[5], r[6], b.ie7, b.free7[0], b.free7[1], (r[7] & 0xFFFF) | b.free7[3] << 16, b.free7[2], b.sp, b.lr, b.req << 16 | (b.cur & 0xFFFF) };
            char w[16 * 13 + 1]; int n = 0;
            for (int i = 0; i < 16; i++) n += i == 13 ? snprintf(w + n, 14, TWS(" sp=%08lx"), (unsigned long)v[i]) : i == 14 ? snprintf(w + n, 14, TWS(" lr=%08lx"), (unsigned long)v[i]) : snprintf(w + n, 14, TWS(" r%d=%08lx"), i, (unsigned long)v[i]);
            CRASHLOG(TWS("REGS"), TWS("cpu=STATE%s"), w);
        }
        if (regs) CRASHLOG("REGS", "cpu=ARM9 r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx r6=%08lx r7=%08lx r8=%08lx r9=%08lx r10=%08lx r11=%08lx r12=%08lx sp=%08lx lr=%08lx r15=%08lx cpsr=%08lx",
            (unsigned long)r[0], (unsigned long)r[1], (unsigned long)r[2], (unsigned long)r[3], (unsigned long)r[4], (unsigned long)r[5], (unsigned long)r[6], (unsigned long)r[7], (unsigned long)r[8], (unsigned long)r[9],
            (unsigned long)r[10], (unsigned long)r[11], (unsigned long)q[2], (unsigned long)b.sp, (unsigned long)b.lr, (unsigned long)q[3], (unsigned long)q[1]);
        if (regs || b.kind == BOX_BLANK) {
            char w[24 * 9 + 1]; int n = 0; w[0] = 0;
            for (int i = 0; i < 24; i++) n += snprintf(w + n, sizeof(w) - (size_t)n, "%08lx ", (unsigned long)b.stack[i]);
            CRASHLOG("STACK", "cpu=ARM9 words=%s", w);
        }
        fseek(f, 0, SEEK_SET); fwrite(&b, 1, 512, f);
    }
    fclose(f);
}
static bool card_enc;                                                  // the ROM's secure area is encrypted: the ARM7 engine decrypts it at the start (secure())
static bool card_stage(FILE *f, const char *path, uint32_t fsize, const ndsinfo_t *h, nds_result_t *r)
{
    extern const uint32_t nds_eng9[], nds_eng9_end[], nds_raw9[], nds_raw9_end[]; extern const uint8_t nds_blob9[], nds_blob7[], nds_blob9b[], nds_blob7b[]; extern const uint32_t nds_blob9b_size, nds_blob7b_size; extern const uint32_t nds_blob9_size, nds_blob7_size;
    uint32_t t0 = tm_ms(), n9 = (h->arm9_size + 3) & ~3u, room = CARD_ROOM + 32;
    uint8_t *a9 = (uint8_t *)CARD_S9;
    if (h->arm7_size > CARD_HDR - CARD_S7) { fail(r, "card", "arm7_too_large"); return false; }
    if (n9 > CARD_ROOM || !read_at(f, h->arm9_off, a9, h->arm9_size)) { fail(r, "card", "arm9_read_failed"); return false; }
    if (!read_at(f, h->arm7_off, (void *)CARD_S7, h->arm7_size)) { fail(r, "card", "arm7_read_failed"); return false; }
    card_n9 = n9;
    if (!nds_unpack9(a9, &card_n9, room, h->arm9_ram)) { fail(r, "card", "arm9_unpack_failed"); return false; }
    ndspatch_t np = { .a9 = a9, .a7 = (uint8_t *)CARD_S7, .a9_len = card_n9, .a7_len = h->arm7_size, .a9_ram = h->arm9_ram,
                      .a7_ram = h->arm7_ram, .chip_id = CARD_ID, .eng9 = nds_eng9, .eng9_words = (uint32_t)(nds_eng9_end - nds_eng9), .eng7 = CARD_ENG7, .eng9_ram = CARD_ENG9,
                      .raw9 = nds_raw9, .raw9_words = (uint32_t)(nds_raw9_end - nds_raw9) };
    nds_patch(&np);
    BOOTLOG("NDS_PATCH", "found=%03lx read=%08lx dma=%08lx arm9_unpacked=%lu ms=%lu", (unsigned long)np.found, (unsigned long)np.pio_at,
            (unsigned long)np.dma_at, (unsigned long)card_n9, (unsigned long)(tm_ms() - t0));
    if (!(np.found & NP_PIO)) { fail(r, "card", "card_read_function_not_found"); return false; }
    if (!(np.found & NP_IDLE)) { fail(r, "card", "arm7_idle_not_found"); return false; }
    t0 = tm_ms();
    memset(SH, 0, sizeof *SH); memset((void *)CARD_MAP, 0, 2 * CARD_BLKS); memset((void *)CARD_W9, 0, 0x8000);
    SH->sv_at = CARD_SAVE; SH->sv_mask = 0x7FFFF; SH->slots = CARD_SLOTS; SH->pad[0] = CARD_ID;
    card_box(path, np.found);
    if (!fat_open()) { fail(r, "card", "sd_format_not_known"); return false; }
    if (nds_test_frames ? !card_test_file(r) : !card_save(path, r)) return false;
    if (!nds_test_frames || !strcmp(nds_test_name, "rec")) card_rec_file();   // "NDSTEST n rec": a test run with the record, without the picture
    if (!card_extents(f, fsize, SH->rom, CARD_EXT_MAX, (uint32_t *)&SH->rom_exts)) { fail(r, "card", "rom_file_in_too_many_pieces"); return false; }
    if (np.found & NP_RAW) {                                           // the direct reader: this game can reset itself (language choice, L+R+START+SELECT)
        uint32_t s7 = (CARD_S9 + card_n9 + 31) & ~31u, e = s7 + h->arm7_size;
        SH->k9 = CARD_S9; SH->k9_off = h->arm9_off; SH->k9_size = h->arm9_size; SH->k9_n = card_n9;
        memcpy((void *)s7, (void *)CARD_S7, h->arm7_size);
        SH->k7 = s7; SH->k7_off = h->arm7_off; SH->k7_size = h->arm7_size; SH->kslots = (e - 0x02800000u + CARD_BLK - 1) / CARD_BLK;
    }
    if (card_enc) { SH->p2[0] = rd32(h->gamecode); SH->p2[1] = h->arm9_ram; }
    memcpy((void *)CARD_ENG9, nds_blob9, nds_blob9_size); memcpy((void *)(CARD_ENG9 + nds_blob9_size), nds_blob9b, nds_blob9b_size); memcpy((void *)CARD_ENG7_LD, nds_blob7, nds_blob7_size); memcpy((uint8_t *)CARD_ENG7_LD + nds_blob7_size, nds_blob7b, nds_blob7b_size);
    if (nds_blob7_size + nds_blob7b_size > CARD_ENG7_N) { fail(r, "card", "arm7_engine_too_large"); return false; }
    BOOTLOG("NDS_ROM", "bytes=%lu pieces=%lu first=%lu ms=%lu", (unsigned long)fsize, (unsigned long)SH->rom_exts, (unsigned long)SH->rom[0].disk, (unsigned long)(tm_ms() - t0));
    return true;
}

// T272: a homebrew file with a game code of its own. true: the ARM9 program does not hold the module parameters of the SDK: two marker words, and
// 28 bytes before them the start and end of a list in the program (607 of 608 card games; the other one never comes here). OpenDSi has the words alone. Asked only when the card way has failed (why: its reason) or cannot be taken.
static bool nds_hb __attribute__((section(".bzz,\"aw\",%nobits@")));
__attribute__((noinline, section(".latez"))) static bool nds_no_sdk(const char *path, const ndsinfo_t *h, const char *why)
{
    if (nds_hb || (strncmp(why, "arm", 3) && strcmp(why, "card_read_function_not_found"))) return false;
    FILE *f = fopen(path, "rb"); uint32_t *b = malloc(0x2000); bool none = f && b;
    for (uint32_t o = 0; none && o + 36 <= h->arm9_size; o += 0x2000 - 36) {
        uint32_t n = h->arm9_size - o < 0x2000 ? h->arm9_size - o : 0x2000;
        if (!read_at(f, h->arm9_off + o, b, n)) { none = false; break; }
        for (uint32_t i = 7; i + 2 <= n / 4; i++) if (b[i] == 0xDEC00621u && b[i + 1] == 0x2106C0DEu && b[i - 7] >= h->arm9_ram && b[i - 7] <= b[i - 6] && b[i - 6] < 0x02400000u) { none = false; break; }
    }
    free(b); if (f) fclose(f);
    BOOTLOG("NDS_HB", "sdk_marker=%d why=%s", !none, why);
    return none;
}
const char dw_s[5][32] __attribute__((section(".twl.rodata"))) = { "dsiware_title", "This is a DSiWare title", "Start it from the DSi menu.", "secure_area_encrypted", "gba_file_over_32_mb" };   // T277
static bool nds_boot_run(const char *path, bool dry_run, nds_result_t *r)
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
    uint8_t unit = 0, off9[4] = { 0 }, code[4] = { 0 };
    // T207: not homebrew ("####"): the current tools give it the offset and unit code of a card game, and T203 sent it through card_stage.
    bool card = isDSiMode() && read_at(f, 0x12, &unit, 1) && (unit == 0 || unit == 2) && read_at(f, 0x20, off9, 4) && rd32(off9) >= 0x4000
                && read_at(f, 0x0C, code, 4) && memcmp(code, "####", 4) && !nds_hb;
    if (card) { slo = CARD_HDR; shi = CARD_HDR + 0x2000; }       // header and argv above the ARM7 binary's place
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

    bool ok_card = false;
    // Classify.
    bool homebrew = !memcmp(h.gamecode, "####", 4) || h.arm9_off < 0x4000 || nds_hb;
    bool secure_encrypted = false;
    if (!homebrew) {
        uint8_t sa[8];
        if (read_at(f, 0x4000, sa, 8))
            secure_encrypted = rd32(sa) != 0xE7FFDEFFu;        // the first word: some decrypted dumps have another second one (New Rainbow Islands (J))
    }
    r->retail = !homebrew;
    BOOTLOG("NDS_CLASS", "kind=%s unit=%s secure_area=%s modcrypt=%d",
            homebrew ? "homebrew" : "retail",
            h.unitcode == 0 ? "NTR" : h.unitcode == 2 ? "hybrid" : h.unitcode == 3 ? "TWL" : "other",
            homebrew ? "none" : (secure_encrypted ? "encrypted" : "decrypted"),
            (h.flags_1c >> 1) & 1);

    card_enc = secure_encrypted;
    if (secure_encrypted && (h.arm9_off != 0x4000 || h.arm9_size < 0x800 || (h.unitcode & 1))) {
        fclose(f);
        if (nds_no_sdk(path, &h, "arm9_not_a_card_program")) goto again;
        fail(r, "classify", (h.unitcode & 1) && (h.gamecode[0] == 'H' || h.gamecode[0] == 'K') ? dw_s[0] : "secure_area_encrypted_not_supported"); return false;   // T277
    }
    bool twl = (h.unitcode & 0x02) && isDSiMode() && !card;      // a DSi-enhanced card game (Pokemon Black) runs as on a DS: without its DSi parts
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

    if (card && !dry_run) {
        ok_card = card_stage(f, path, fsize, &h, r);
        fclose(f);
        if (!ok_card) {
            if (!nds_no_sdk(path, &h, r->reason)) return false;
        again:;
            nds_hb = true; bool ok = nds_boot_run(path, dry_run, r); nds_hb = false;
            return ok;
        }
    }
    // Lay out the staging window.
    uint32_t p = slo + 0x1000;
    uint32_t argv_at = p; p += 0x100;
    uint32_t s9 = p;  p += (h.arm9_size + 31) & ~31u;
    uint32_t s9i = p; p += twl ? ((h.arm9i_size + 31) & ~31u) : 0;
    uint32_t s7 = p;  p += (h.arm7_size + 31) & ~31u;
    uint32_t s7i = p; p += twl ? ((h.arm7i_size + 31) & ~31u) : 0;
    if (ok_card) { s9 = CARD_S9; s7 = CARD_S7; h.arm9_size = card_n9; p = slo; }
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
    bool ok = ok_card || (read_at(f, h.arm9_off, (void *)s9, h.arm9_size) &&
              read_at(f, h.arm7_off, (void *)s7, h.arm7_size));
    if (ok && twl && h.arm9i_size)
        ok = read_at(f, h.arm9i_off, (void *)s9i, h.arm9i_size);
    if (ok && twl && h.arm7i_size)
        ok = read_at(f, h.arm7i_off, (void *)s7i, h.arm7i_size);
    if (!ok_card) fclose(f);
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

    if (r->retail && !ok_card) {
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
    m->apply_mbk = ok_card ? 2 : 0;
    m->boot_state = BOOT7_IDLE;

    static boot9_params_t bp;
    bp.src9 = s9; bp.dst9 = h.arm9_ram; bp.len9 = h.arm9_size;
    bp.src9i = s9i; bp.dst9i = twl ? h.arm9i_ram : 0; bp.len9i = twl ? h.arm9i_size : 0;
    bp.entry9 = h.arm9_entry;
    bp.hdr_src = (uint32_t)hdr;
    bp.write_twl_hdr = twl;
    bp.card_id = ok_card ? CARD_ID : 0; bp.clr7 = (h.arm7_ram + h.arm7_size + 3) & ~3u;
    bp.write_ntr_mirror = ok_card || (isDSiMode() && h.unitcode == 0);
    bp.argv_str = argv_at;
    bp.argv_len = ok_card ? 0 : alen;
    bp.mbox = (uint32_t)m;

    DC_FlushAll();

    // A card game must find empty video memory (as after a reset; our file list stayed in it).
    // Bank C here, before the ARM7 gets it; the others in boot9_stub.
    if (ok_card) {
        VRAM_C_CR = VRAM_ENABLE;                             // LCDC: 0x06840000
        for (uint32_t a = 0x06840000u; a < 0x06860000u; a += 4) *(volatile uint32_t *)a = 0;
    }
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
    {   // v152e: copy the stub into ITCM and run it there
        extern char __boot9_lo[], __boot9_hi[], __itcm_end[];
        uint32_t dst = ((uint32_t)(uintptr_t)__itcm_end + 31) & ~31u;
        uint32_t n = (uint32_t)(__boot9_hi - __boot9_lo);
        uint32_t off = (uint32_t)(uintptr_t)boot9_stub - (uint32_t)(uintptr_t)__boot9_lo;
        if (dst + n > 0x01008000u || off >= n) {
            fail(r, "handoff", "boot9_stub_no_itcm_room");
            crash_init();
            return false;
        }
        memcpy((void *)(uintptr_t)dst, __boot9_lo, n);
        CP15_DrainWriteBuffer();
        ((void (*)(const boot9_params_t *))(uintptr_t)(dst + off))(&bp);
    }
    __builtin_unreachable();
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

// T145: radio off before the first SD read when there is no link. DSi 2026-12-23 02:28 (photo): RUN of a test NDS after the
// 60 s wait for the link ("assoc_timeout, retry 3"), ARM7 STOP at nds_stage, SD in=167 out=166: the 1-2 MB read ran next to
// the connection attempts (ARM7 freeze class, TEST_LOG 1k). net_shutdown came only after the read. With a link the read
// is done as before (no failure seen there).
bool nds_boot(const char *path, bool dry_run, nds_result_t *r)
{
    bool off = !dry_run && !net_linked();
    if (off) net_pause();
    bool ok = nds_boot_run(path, dry_run, r);
    if (off) net_resume();                                   // only after a failure: a started program does not return
    return ok;
}
