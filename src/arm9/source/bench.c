// Development tool: built only with make DEV=1 (ODSI_DEV).
#ifdef ODSI_DEV
// OpenDSi memory benchmark (DSi): cost of loads/stores per memory type.
// Clean-room code. Results go to TRAP.LOG as BENCH lines.
#include <nds.h>
#include <stdlib.h>
#include "telemetry.h"

#define N (1u << 20)

static u32 dtcm_buf[64] DTCM_DATA __attribute__((aligned(32)));

// 8 stores + 8 loads per step, like the interpreter's state traffic.
__attribute__((section(".itcm.text.bench"), target("arm"), noinline))
static u32 state_mix(volatile u32 *b, u32 n)
{
    u32 acc = 0;
    for (u32 i = 0; i < n; i++) {
        b[0] = i; b[1] = acc; b[2] = i + 1; b[3] = acc ^ i;
        b[4] = i; b[5] = acc; b[6] = i + 2; b[7] = acc + 1;
        acc += b[8] + b[9] + b[10] + b[11] + b[12] + b[13] + b[14] + b[15];
    }
    return acc;
}

__attribute__((section(".itcm.text.bench"), target("arm"), noinline))
static u32 loads_only(volatile u32 *b, u32 n, u32 mask)
{
    u32 acc = 0;
    for (u32 i = 0; i < n; i++)
        acc += b[(i * 8) & mask];
    return acc;
}

static void run(const char *name, volatile u32 *b)
{
    u32 t = tm_ms();
    u32 r = state_mix(b, N / 8);
    u32 ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=state_mix mem=%s steps=%lu ms=%lu ns_per_step=%lu chk=%lu", name,
            (unsigned long)(N / 8), (unsigned long)ms, (unsigned long)(ms * 1000000ull / (N / 8)),
            (unsigned long)r);
}

void bench_run(void)
{
    u32 *main_small = aligned_alloc(32, 256);
    u32 *main_big = aligned_alloc(32, 1 << 20);
    TRAPLOG("BENCH", "begin arm9_mhz=%d dtcm=%08lx main=%08lx",
            (REG_SCFG_CLK & SCFG_CLK_ARM9_TWL) ? 134 : 67,
            (unsigned long)(uintptr_t)dtcm_buf, (unsigned long)(uintptr_t)main_small);
    run("dtcm", dtcm_buf);
    run("main", main_small);
    u32 t = tm_ms();
    u32 r = loads_only(main_small, N, 63);
    u32 ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_hit mem=main n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    t = tm_ms();
    r = loads_only(main_big, N, (1u << 18) - 1);    // stride 32 B over 1 MB: misses
    ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_miss mem=main n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    t = tm_ms();
    r = loads_only(dtcm_buf, N, 63);
    ms = tm_ms() - t;
    TRAPLOG("BENCH", "test=loads_hit mem=dtcm n=%lu ms=%lu chk=%lu", (unsigned long)N, (unsigned long)ms, (unsigned long)r);
    free(main_small);
    free(main_big);
}

// ---- MPU / cache policy experiment (BENCH2) ----
#define ARMFN __attribute__((target("arm"), noinline))
ARMFN static u32 cp15_c1(void) { u32 v; asm volatile("mrc p15,0,%0,c1,c0,0" : "=r"(v)); return v; }
ARMFN static u32 cp15_c2(void) { u32 v; asm volatile("mrc p15,0,%0,c2,c0,0" : "=r"(v)); return v; }
ARMFN static void cp15_set_c2(u32 v) { asm volatile("mcr p15,0,%0,c2,c0,0" :: "r"(v)); }
ARMFN static u32 cp15_c3(void) { u32 v; asm volatile("mrc p15,0,%0,c3,c0,0" : "=r"(v)); return v; }
ARMFN static void cp15_set_c3(u32 v) { asm volatile("mcr p15,0,%0,c3,c0,0" :: "r"(v)); }
ARMFN static u32 cp15_c5d(void) { u32 v; asm volatile("mrc p15,0,%0,c5,c0,2" : "=r"(v)); return v; }
ARMFN static void cp15_set_c5d(u32 v) { asm volatile("mcr p15,0,%0,c5,c0,2" :: "r"(v)); }
// Region register access for a run-time region number.
ARMFN static void cp15_set_region(u32 n, u32 v)
{
    switch (n) {
    case 0: asm volatile("mcr p15,0,%0,c6,c0,0" :: "r"(v)); break;
    case 1: asm volatile("mcr p15,0,%0,c6,c1,0" :: "r"(v)); break;
    case 2: asm volatile("mcr p15,0,%0,c6,c2,0" :: "r"(v)); break;
    case 3: asm volatile("mcr p15,0,%0,c6,c3,0" :: "r"(v)); break;
    case 4: asm volatile("mcr p15,0,%0,c6,c4,0" :: "r"(v)); break;
    case 5: asm volatile("mcr p15,0,%0,c6,c5,0" :: "r"(v)); break;
    case 6: asm volatile("mcr p15,0,%0,c6,c6,0" :: "r"(v)); break;
    default: asm volatile("mcr p15,0,%0,c6,c7,0" :: "r"(v)); break;
    }
}

void bench2_run(void)
{
    TRAPLOG("BENCH2", "cp15_control=%08lx dcache_bits=%02lx wbuf_bits=%02lx dperm=%08lx",
            (unsigned long)cp15_c1(), (unsigned long)cp15_c2(), (unsigned long)cp15_c3(),
            (unsigned long)cp15_c5d());
    for (u32 i = 0; i < 8; i++)
        TRAPLOG("BENCH2", "region=%lu value=%08lx", (unsigned long)i, (unsigned long)CP15_GetRegion(i));

    u32 *buf = aligned_alloc(65536, 65536);
    if (!buf) { TRAPLOG("BENCH2", "alloc_failed=1"); return; }
    run("main_default", buf);

    // Use only a disabled region: a used one may cover DTCM, I/O or code.
    int rn = -1;
    for (int i = 7; i >= 0; i--)
        if (!(CP15_GetRegion(i) & 1)) { rn = i; break; }
    TRAPLOG("BENCH2", "free_region=%d", rn);
    if (rn < 0) { free(buf); return; }
    u32 bit = 1u << rn;
    u32 o2 = cp15_c2(), o3 = cp15_c3(), o5 = cp15_c5d();
    int old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c5d((o5 & ~(0xFu << (rn * 4))) | (3u << (rn * 4)));
    cp15_set_region(rn, ((u32)(uintptr_t)buf & 0xFFFFF000) | CP15_REGION_SIZE_64KB | 1);
    cp15_set_c2(o2 | bit);
    cp15_set_c3(o3 | bit);                  // cachable + bufferable = write-back
    leaveCriticalSection(old);
    run("main_writeback", buf);

    old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c3(o3 & ~bit);               // cachable, not bufferable = write-through
    leaveCriticalSection(old);
    run("main_writethrough", buf);

    old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_region(rn, 0); cp15_set_c2(o2); cp15_set_c3(o3); cp15_set_c5d(o5);
    leaveCriticalSection(old);
    TRAPLOG("BENCH2", "restored region=%d value=%08lx", rn, (unsigned long)CP15_GetRegion(rn));
    free(buf);
}

// ---- DSi NWRAM + instruction-fetch experiment (BENCH3) ----
// Is code (and data) in the DSi's on-chip NWRAM faster than in main RAM when
// it does not fit the caches? Logs the NWRAM registers, maps WRAM-B to the
// ARM9 if allowed, then times a 16 KB straight-line routine (larger than the
// 8 KB I-cache) and 32-byte-stride loads from main RAM, NWRAM and ITCM.
#include <nds/nwram.h>
#define MBK(n) (*(vu32 *)(0x04004040 + 4 * ((n) - 1)))
ARMFN static u32 cp15_c2i(void) { u32 v; asm volatile("mrc p15,0,%0,c2,c0,1" : "=r"(v)); return v; }
ARMFN static void cp15_set_c2i(u32 v) { asm volatile("mcr p15,0,%0,c2,c0,1" :: "r"(v)); }
typedef u32 (*code_fn)(u32);
#define CODE_WORDS 4096                 // 16 KB: 4095 x "add r0, r0, #1", bx lr
static void fill_code(u32 *w)
{
    for (u32 i = 0; i < CODE_WORDS - 1; i++) w[i] = 0xE2800001u;     // add r0, r0, #1
    w[CODE_WORDS - 1] = 0xE12FFF1Eu;                                 // bx lr
    DC_FlushRange(w, CODE_WORDS * 4);
    IC_InvalidateAll();
}
static void time_code(const char *mem, u32 *w)
{
    code_fn f = (code_fn)(uintptr_t)w;
    u32 r = f(0);                                                    // warm (and check)
    u32 t = cpuGetTiming();
    for (int k = 0; k < 64; k++) r += f(0);
    u32 dt = cpuGetTiming() - t;
    // cpuGetTiming counts at BUS_CLOCK (33.5 MHz): ARM9 cycles = x4 at 134 MHz
    TRAPLOG("BENCH3", "test=code16k mem=%s at=%08lx ok=%lu arm9_cyc_per_insn_x100=%lu", mem, (unsigned long)(uintptr_t)w,
            (unsigned long)(r == 65u * (CODE_WORDS - 1)), (unsigned long)(dt * 4ull * 100 / (64u * CODE_WORDS)));
}
static void time_loads(const char *mem, volatile u32 *b, u32 bytes)
{
    u32 n = 1u << 16, mask = bytes / 4 - 1, acc = 0;
    (void)loads_only(b, n, mask);
    u32 t = cpuGetTiming();
    acc = loads_only(b, n, mask);
    u32 dt = cpuGetTiming() - t;
    TRAPLOG("BENCH3", "test=loads_stride32 mem=%s bytes=%lu arm9_cyc_per_load_x100=%lu chk=%lu", mem, (unsigned long)bytes,
            (unsigned long)(dt * 4ull * 100 / n), (unsigned long)acc);
}
void bench3_run(void)
{
    TRAPLOG("BENCH3", "scfg_ext=%08lx nwram_ok=%d mbk1=%08lx mbk2=%08lx mbk3=%08lx mbk4=%08lx mbk5=%08lx mbk6=%08lx mbk7=%08lx mbk8=%08lx mbk9=%08lx dcache=%02lx icache=%02lx",
            (unsigned long)REG_SCFG_EXT, nwramIsAvailable(), (unsigned long)MBK(1), (unsigned long)MBK(2), (unsigned long)MBK(3),
            (unsigned long)MBK(4), (unsigned long)MBK(5), (unsigned long)MBK(6), (unsigned long)MBK(7), (unsigned long)MBK(8),
            (unsigned long)MBK(9), (unsigned long)cp15_c2(), (unsigned long)cp15_c2i());
    u32 *mc = aligned_alloc(32, CODE_WORDS * 4), *md = aligned_alloc(32, 1 << 18);
    if (!mc || !md) { TRAPLOG("BENCH3", "alloc_failed=1"); return; }
    fill_code(mc);
    time_code("main", mc);
    time_loads("main", md, 1 << 18);
    time_loads("main_hit", md, 2048);
    if (!nwramIsAvailable()) { TRAPLOG("BENCH3", "no_nwram=1"); free(mc); free(md); return; }
    // An ARM7 crash cannot be fixed remotely: no remap if the ARM7 owns any
    // enabled WRAM-B slot (MBK2/MBK3 byte: bit 7 enable, bits 0-1 master, 1 = ARM7).
    for (int i = 0; i < 8; i++) {
        u32 b = (MBK(2 + i / 4) >> (8 * (i & 3))) & 0xFF;
        if ((b & 0x80) && (b & 3) == 1) {
            TRAPLOG("BENCH3", "skip=arm7_owns_wram_b slot=%d mbk=%02lx", i, (unsigned long)b);
            free(mc); free(md); return;
        }
    }
    // WRAM-B (8 x 32 KB) to the ARM9 at 0x03100000 (256 KB).
    int bad = 0;
    for (int i = 0; i < 8; i++) bad |= nwramMapWramBSlot(i, NWRAM_B_SLOT_MASTER_ARM9, i, true) != 0;
    nwramSetBlockMapping(NWRAM_BLOCK_B, 0x03100000, 0x40000, NWRAM_BLOCK_IMAGE_SIZE_256K);
    vu32 *nw = (vu32 *)0x03100000;
    nw[0] = 0x12345678; nw[0x3FFFF / 4] = 0x9ABCDEF0;
    bool ok = nw[0] == 0x12345678 && nw[0x3FFFF / 4] == 0x9ABCDEF0;
    TRAPLOG("BENCH3", "map_b_bad=%d rw_ok=%d mbk3=%08lx mbk7=%08lx addr=%08lx", bad, ok, (unsigned long)MBK(3), (unsigned long)MBK(7),
            (unsigned long)nwramGetBlockAddress(NWRAM_BLOCK_B));
    if (!ok) { free(mc); free(md); return; }
    u32 *nc = (u32 *)0x03100000;
    fill_code(nc);
    time_code("nwram_uncached", nc);
    time_loads("nwram_uncached", (volatile u32 *)0x03110000, 1 << 16);
    // Region 3 (0x03000000, 8 MB) cachable for code and data, write-through
    // (the ARM7 owns the other NWRAM/WRAM there: the ARM9 never touches it).
    u32 o2 = cp15_c2(), o2i = cp15_c2i();
    int old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c2(o2 | 8);
    cp15_set_c2i(o2i | 8);
    IC_InvalidateAll();
    DC_InvalidateAll();
    leaveCriticalSection(old);
    time_code("nwram_cached", nc);
    time_loads("nwram_cached", (volatile u32 *)0x03110000, 1 << 16);
    old = enterCriticalSection();
    DC_FlushAll();
    cp15_set_c2(o2);
    cp15_set_c2i(o2i);
    IC_InvalidateAll();
    leaveCriticalSection(old);
    // ITCM reference: the same routine at the free ITCM tail is too small;
    // use 1 KB there.
    TRAPLOG("BENCH3", "done=1");
    free(mc); free(md);
}

#endif // ODSI_DEV
