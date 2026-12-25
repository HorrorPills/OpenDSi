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

extern char __nwram_start[], __nwram_end[], __nwram_lma[], __nwbss_start[], __nwbss_end[];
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

__attribute__((target("arm")))
void nwcode_init(void)
{
    u32 n = (u32)(__nwram_end - __nwram_start);
    if (!n) { nwcode_ok = true; nwcode_why = "empty"; return; }
    if (!isDSiMode() || !nwramIsAvailable()) { nwcode_why = "no_nwram"; return; }
    // T97: WRAM-C/B/A are at 0x03000000 (was 0x03700000): MPU region 3 = 16 MB (SDK: 8 MB). The distance to the GBA
    // addresses keeps a wrong-region access of translated code out of the user windows (xlate.c fm_begin).
    asm volatile("mcr p15,0,%0,c6,c3,0" :: "r"(0x0300002F));
    for (int i = 0; i < 8; i++) {                       // never take a slot the ARM7 owns
        u32 b = (XMBK(4 + i / 4) >> (8 * (i & 3))) & 0xFF;
        if ((b & 0x80) && (b & 3) == 1) { nwcode_why = "arm7_slot"; return; }
    }
    for (int i = 0; i < 8; i++)
        if (nwramMapWramCSlot(i, NWRAM_C_SLOT_MASTER_ARM9, i, true) != 0) { nwcode_why = "map"; return; }
    nwramSetBlockMapping(NWRAM_BLOCK_C, 0x03000000, 0x40000, NWRAM_BLOCK_IMAGE_SIZE_256K);
    vu32 *nw = (vu32 *)0x03000000;
    nw[0] = 0x12345678; nw[0xFFFF] = 0x9ABCDEF0;
    if (nw[0] != 0x12345678 || nw[0xFFFF] != 0x9ABCDEF0) { nwcode_why = "rw"; return; }
    nwcode_mpu();
    memcpy(__nwram_start, __nwram_lma, n);
    DC_FlushRange(__nwram_start, n);
    IC_InvalidateAll();
    if (memcmp(__nwram_start, __nwram_lma, n)) { nwcode_why = "copy"; return; }
    memset(__nwbss_start, 0, (size_t)(__nwbss_end - __nwbss_start));   // v150g: hot tables (GBA_NWB)
    nwcode_ok = true;
    nwcode_why = "ok";
}

void nwcode_log(void)
{
    TRAPLOG("GBA_NWCODE", "ok=%d why=%s bytes=%lu at=%08lx data=%lu", (int)nwcode_ok, nwcode_why,
            (unsigned long)(__nwram_end - __nwram_start), (unsigned long)(uintptr_t)__nwram_start,
            (unsigned long)(__nwbss_end - __nwbss_start));
}

#if defined(ARM9) && !defined(ODSI_DEV)
// T109: the C library's memcmp compares byte by byte from main RAM (ln_build_old's line logs: Advance GTA 136 k,
// Sword of Mana 118 k cycles per frame). Aligned words here, 4 per step; the byte loop finds the first difference.
__attribute__((section(".nwtail2"), noinline, used, target("arm"), optimize("O2")))
int odsi_memcmp(const void *pa, const void *pb, size_t n)   // not the global memcmp: nwcode_init checks this NWRAM copy with that one
{
    const unsigned char *a = pa, *b = pb;
    if (!(((uintptr_t)a | (uintptr_t)b) & 3)) {
        size_t w = n >> 4;
        if (w) {
            const unsigned char *a0 = pa;
            __asm__ volatile(
                "1:  ldmia   %0!, {r3, r4, r5, r12}\n"
                "    ldmia   %1!, {r6, r7, r8, lr}\n"
                "    cmp     r3, r6\n"
                "    cmpeq   r4, r7\n"
                "    cmpeq   r5, r8\n"
                "    cmpeq   r12, lr\n"
                "    bne     2f\n"
                "    subs    %2, %2, #1\n"
                "    bne     1b\n"
                "    b       3f\n"
                "2:  sub     %0, %0, #16\n"            // the bytes below find it
                "    sub     %1, %1, #16\n"
                "3:\n"
                : "+r"(a), "+r"(b), "+r"(w) : : "r3", "r4", "r5", "r6", "r7", "r8", "r12", "lr", "cc", "memory");
            n -= (size_t)(a - a0);
        }
    }
    for (; n; n--, a++, b++) if (*a != *b) return *a - *b;
    return 0;
}
#endif
