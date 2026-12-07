// Hot code in DSi NWRAM (GBA_NW, gba.h): the linker script
// (arm9/ld/odsi_arm9.ld) links section .nwram at 0x03700000 (WRAM-C) with
// its load copy after .data. nwcode_init copies it there at the start of
// main, before any of it runs. Main-RAM code that misses the I-cache costs
// ~93 cycles per 32-byte line on the DSi, cached NWRAM ~40 (BENCH3: 9.78 vs
// 4.37 cycles per instruction for 16 KB of code).
#include <nds.h>
#include <nds/nwram.h>
#include <string.h>

#include "telemetry.h"

extern char __nwram_start[], __nwram_end[], __nwram_lma[];
bool nwcode_ok;                         // false: the GBA core must not run (its code is not there)
static const char *nwcode_why = "not_run";

#define XMBK(n) (*(vu32 *)(0x04004040 + 4 * ((n) - 1)))

// MPU region 3 (0x03000000, 8 MB: shared WRAM and NWRAM) cachable for code
// and data (write-through). The ARM9 uses nothing else there (shared WRAM
// belongs to the ARM7). Same bits as the translator's tier (xlate.c).
__attribute__((target("arm"), noinline)) void nwcode_mpu(void)
{
    int old = enterCriticalSection();
    DC_FlushAll();
    u32 c2, c2i;
    asm volatile("mrc p15,0,%0,c2,c0,0" : "=r"(c2));
    asm volatile("mrc p15,0,%0,c2,c0,1" : "=r"(c2i));
    c2 |= 8; c2i |= 8;
    asm volatile("mcr p15,0,%0,c2,c0,0" :: "r"(c2));
    asm volatile("mcr p15,0,%0,c2,c0,1" :: "r"(c2i));
    IC_InvalidateAll();
    DC_InvalidateAll();
    leaveCriticalSection(old);
}

void nwcode_init(void)
{
    u32 n = (u32)(__nwram_end - __nwram_start);
    if (!n) { nwcode_ok = true; nwcode_why = "empty"; return; }
    if (!isDSiMode() || !nwramIsAvailable()) { nwcode_why = "no_nwram"; return; }
    for (int i = 0; i < 8; i++) {                       // never take a slot the ARM7 owns
        u32 b = (XMBK(4 + i / 4) >> (8 * (i & 3))) & 0xFF;
        if ((b & 0x80) && (b & 3) == 1) { nwcode_why = "arm7_slot"; return; }
    }
    for (int i = 0; i < 8; i++)
        if (nwramMapWramCSlot(i, NWRAM_C_SLOT_MASTER_ARM9, i, true) != 0) { nwcode_why = "map"; return; }
    nwramSetBlockMapping(NWRAM_BLOCK_C, 0x03700000, 0x40000, NWRAM_BLOCK_IMAGE_SIZE_256K);
    vu32 *nw = (vu32 *)0x03700000;
    nw[0] = 0x12345678; nw[0xFFFF] = 0x9ABCDEF0;
    if (nw[0] != 0x12345678 || nw[0xFFFF] != 0x9ABCDEF0) { nwcode_why = "rw"; return; }
    nwcode_mpu();
    memcpy(__nwram_start, __nwram_lma, n);
    DC_FlushRange(__nwram_start, n);
    IC_InvalidateAll();
    if (memcmp(__nwram_start, __nwram_lma, n)) { nwcode_why = "copy"; return; }
    nwcode_ok = true;
    nwcode_why = "ok";
}

void nwcode_log(void)
{
    TRAPLOG("GBA_NWCODE", "ok=%d why=%s bytes=%lu at=%08lx", (int)nwcode_ok, nwcode_why,
            (unsigned long)(__nwram_end - __nwram_start), (unsigned long)(uintptr_t)__nwram_start);
}
