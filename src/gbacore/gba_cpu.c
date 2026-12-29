// OpenDSi GBA core: ARM7TDMI interpreter (ARMv4T, ARM + Thumb). Clean-room.
// Instruction encodings from the public GBATEK "ARM CPU Reference".
#include <stdio.h>
#include <string.h>
#include "gba.h"
#include "gba_timing.h"
#ifdef __NDS__
#define GBA_L9 section(".late9"),
#else
#define GBA_L9
#endif

static u16 cond_lut[16] GBA_DTCMB;        // v150g: DTCM

// 16-bit population count in registers (libgcc __popcountsi2 is a slow
// call into main RAM on the DS).
static inline u32 pop16(u32 v)
{
    v = v - ((v >> 1) & 0x5555);
    v = (v & 0x3333) + ((v >> 2) & 0x3333);
    v = (v + (v >> 4)) & 0x0F0F;
    return (v + (v >> 8)) & 0x1F;
}
static void cond_lut_init(void);

#if defined(ARM9) && defined(__NDS__)
#pragma GCC optimize("O3", "no-tree-loop-distribute-patterns")  // no memcpy/memset calls
#endif

// ------------------------------------------------------------- modes ----
static int bank_of(u32 mode)
{
    switch (mode & 0x1F) {
    case M_FIQ: return 1;
    case M_IRQ: return 2;
    case M_SVC: return 3;
    case M_ABT: return 4;
    case M_UND: return 5;
    default: return 0;   // USR, SYS
    }
}

// v51: NWRAM (was ITCM): the ITCM space goes to the translator stubs and the shared
// Thumb entry/exit (v47-v50: stubs in main RAM, Lazarus 58.1 fps). Mode changes only.
// v135: ITCM again (release): 2 calls per IRQ (entry, exit); cold in NWRAM after the
// game's native code (library samples: up to 3.6 %).
#if defined(ARM9) && !defined(ODSI_DEV)
// T214: main RAM: cpsr_sw / gba_irq_go do the IRQ mode changes in line; some 5 calls per frame are left.
__attribute__((GBA_L9 target("arm"), noinline)) void gba_set_mode(gba_t *g, u32 mode)
#else
GBA_HOTREL void gba_set_mode(gba_t *g, u32 mode)
#endif
{
    g->brk = 1;
    u32 old = g->cpsr & 0x1F;
    int ob = bank_of(old), nb = bank_of(mode);
    if (ob != nb) {
        g->bank_r13[ob] = g->r[13];
        g->bank_r14[ob] = g->r[14];
        g->bank_spsr[ob] = g->spsr;
        if (ob == 1 || nb == 1) {                       // FIQ r8-r12
#ifdef __NDS__
            // T81: FIQ copy out of ITCM (Astra #1562, from astra_t63/firstgen2.py): gba_video.c's
            // gba_fiq_bank_call keeps r0-r3 and ip, so the callers' register use stays as before.
            register gba_t *a0 asm("r0") = g; register u32 a1 asm("r1") = mode;
            __asm__ volatile("bl gba_fiq_bank_call" : : "r"(a0), "r"(a1) : "lr", "cc", "memory");
#else
            for (int i = 0; i < 5; i++) {
                if (ob == 1) { g->fiq_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->usr_r8_12[i]; }
                if (nb == 1) { g->usr_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->fiq_r8_12[i]; }
            }
#endif
        }
        g->r[13] = g->bank_r13[nb];
        g->r[14] = g->bank_r14[nb];
        g->spsr = g->bank_spsr[nb];
    }
    g->cpsr = (g->cpsr & ~0x1Fu) | (mode & 0x1F);
}

static inline __attribute__((always_inline)) u32 cpsr_full(const gba_t *g) { return (g->cpsr & 0x0FFFFFFFu) | (g->nzcv & 0xF0000000u); }

static void set_cpsr(gba_t *g, u32 v)
{
    g->nzcv = v;
    gba_set_mode(g, v & 0x1F);
    g->cpsr = v;
}

// v68: MSR CPSR from translated code (xlate.c), exactly as the
// interpreter's MSR: field mask, user-mode limit, set_cpsr (banks, brk).
// The caller stored the GBA registers and flags in g first.
GBA_NWS(gba_msr_cpsr) GBA_ARMFN __attribute__((noinline)) void gba_msr_cpsr(gba_t *g, u32 v, u32 op)
{
    u32 mask = 0;
    if (op & (1 << 16)) mask |= 0x000000FF;
    if (op & (1 << 17)) mask |= 0x0000FF00;
    if (op & (1 << 18)) mask |= 0x00FF0000;
    if (op & (1 << 19)) mask |= 0xFF000000;
    if ((g->cpsr & 0x1F) == M_USR) mask &= 0xFF000000;
    set_cpsr(g, (cpsr_full(g) & ~mask) | (v & mask));
}

void gba_reset(gba_t *g)
{
    gba_spin_late_reset(g);
    if (!cond_lut[0xE]) cond_lut_init();
    memset(g->r, 0, sizeof(g->r));
    g->ev_ok = 0;
    memset(g->bank_r13, 0, sizeof(g->bank_r13));
    g->cpsr = M_SYS;
    g->nzcv = 0;
    g->keys = 0x03FF;
    g->bus_site = 0;
    g->xl_wsink[1] = 0xFF;              // translator: 0x0E byte loads of EEPROM / no-save cartridges read it
    g->bios_last = 0xE129F000;          // BIOS read value after start-up
    // State after the BIOS boot sequence (GBATEK: "BIOS ... initial SP").
    g->bank_r13[bank_of(M_SVC)] = 0x03007FE0;
    g->bank_r13[bank_of(M_IRQ)] = 0x03007FA0;
    g->r[13] = 0x03007F00;
    g->r[15] = 0x08000000;
    IO16(g, 0x130) = 0x03FF;
    IO16(g, 0x000) = 0x0080;   // DISPCNT after BIOS boot: forced blank on (GBATEK)
    // T136: as our RegisterRamReset(0xFF), which the BIOS runs at power-on (GBATEK SWI 01h): the link port in general purpose
    // mode, neutral background scaling. Sonic Advance 1/2 test RCNT first: 0 = started over a link cable, and the
    // game waited for ever in its 4-player lobby.
    IO16(g, 0x134) = 0x8000;
    IO16(g, 0x088) = 0x0200; g->io[0x300] = 1;      // T376: SOUNDBIAS, POSTFLG after the BIOS
    g->sio_on = 0;
    // T137: the cartridge starts in the middle of a frame, not at line 0 (the BIOS ends when its own frame work ends). The exact
    // line is not documented; 126 was the only one of 0, 1, 126, 160, 200 with which all 412 test games start (Daredevil hangs
    // with 0 and 1: its first VBlank interrupt came before its sound set-up was done).
    g->vcount = 126;
    IO16(g, 0x006) = 126;
    IO16(g, 0x020) = IO16(g, 0x026) = IO16(g, 0x030) = IO16(g, 0x036) = 0x0100;
    g->halted = false;
    gba_timing_update(g);
    g->pf_c = 0; g->t_nseq = 0;
    gba_bios_init(g);
    if (g->rtc) gba_rtc_reset(g);
    gba_eeprom_reset();
    gba_dma_reset();
}

// SWI 0x00 SoftReset (GBATEK): stacks, r0-r12 and the SVC/IRQ link and saved
// state registers cleared, system mode, ARM state, jump to entry. The caller
// cleared 0x03007E00-0x03007FFF.
void gba_soft_reset(gba_t *g, u32 entry)
{
    gba_set_mode(g, M_SYS);
    g->bank_r13[bank_of(M_SVC)] = 0x03007FE0;
    g->bank_r13[bank_of(M_IRQ)] = 0x03007FA0;
    g->bank_r14[bank_of(M_SVC)] = g->bank_r14[bank_of(M_IRQ)] = 0;
    g->bank_spsr[bank_of(M_SVC)] = g->bank_spsr[bank_of(M_IRQ)] = 0;
    memset(g->r, 0, 13 * sizeof(u32));
    g->r[13] = 0x03007F00;
    g->r[14] = entry;
    g->r[15] = entry;
    g->cpsr = M_SYS;                    // ARM state (as at boot)
    g->nzcv = 0;
    g->halted = false;
    g->intrwait_active = false;
    g->pipe_n = 0;
    g->pf_c = 0; g->t_nseq = 0;
}

// ------------------------------------------------------------- flags ----
// cond_lut[c] bit f = condition c passes with flags NZCV = f (bits 3..0).
static void cond_lut_init(void)
{
    for (int c = 0; c < 16; c++)
        for (int f = 0; f < 16; f++) {
            bool n = f & 8, z = f & 4, cf = f & 2, v = f & 1, ok;
            switch (c) {
            case 0x0: ok = z; break;            case 0x1: ok = !z; break;
            case 0x2: ok = cf; break;           case 0x3: ok = !cf; break;
            case 0x4: ok = n; break;            case 0x5: ok = !n; break;
            case 0x6: ok = v; break;            case 0x7: ok = !v; break;
            case 0x8: ok = cf && !z; break;     case 0x9: ok = !cf || z; break;
            case 0xA: ok = n == v; break;       case 0xB: ok = n != v; break;
            case 0xC: ok = !z && n == v; break; case 0xD: ok = z || n != v; break;
            case 0xE: ok = true; break;         default: ok = false; break;
            }
            if (ok) cond_lut[c] |= (u16)(1u << f);
        }
}

GBA_NWS(cond_ok) static inline u32 cond_ok(u32 cpsr, u32 c) { return (cond_lut[c] >> (cpsr >> 28)) & 1; }

__attribute__((unused)) static inline u32 cond_ok_slow(u32 cpsr, u32 c)
{
    bool n = cpsr & F_N, z = cpsr & F_Z, cf = cpsr & F_C, v = cpsr & F_V;
    switch (c) {
    case 0x0: return z;           case 0x1: return !z;
    case 0x2: return cf;          case 0x3: return !cf;
    case 0x4: return n;           case 0x5: return !n;
    case 0x6: return v;           case 0x7: return !v;
    case 0x8: return cf && !z;    case 0x9: return !cf || z;
    case 0xA: return n == v;      case 0xB: return n != v;
    case 0xC: return !z && n == v; case 0xD: return z || n != v;
    case 0xE: return 1;           default: return 0;
    }
}

GBA_NWS(set_nz) static inline void set_nz(gba_t *g, u32 r)
{
    g->nzcv = (g->nzcv & ~(F_N | F_Z)) | (r & F_N) | (r ? 0 : F_Z);
}

static inline __attribute__((always_inline)) u32 op_add(gba_t *g, u32 a, u32 b, u32 cin, bool s)
{
#if defined(ARM9) && defined(__NDS__)
    // The ARM9 computes NZCV like the ARM7TDMI: let the hardware do it.
    if (s && __builtin_constant_p(cin) && cin == 0) {   // ADDS: no carry-in to set
        u32 r, f;
        asm("adds %[r], %[a], %[b]\n\t"
            "mrs %[f], cpsr"
            : [r] "=&r"(r), [f] "=&r"(f) : [a] "r"(a), [b] "r"(b) : "cc");
        g->nzcv = f;                            // flags in bits 31-28
        return r;
    }
    if (s) {
        u32 r, f;
        asm("msr cpsr_f, %[c]\n\t"
            "adcs %[r], %[a], %[b]\n\t"
            "mrs %[f], cpsr"
            : [r] "=&r"(r), [f] "=&r"(f)
            : [a] "r"(a), [b] "r"(b), [c] "r"(cin << 29)
            : "cc");
        g->nzcv = f;                            // flags in bits 31-28
        return r;
    }
    return a + b + cin;
#else
    u64 r64 = (u64)a + b + cin;
    u32 r = (u32)r64;
    if (s) {
        set_nz(g, r);
        g->nzcv = (g->nzcv & ~(F_C | F_V)) | ((r64 >> 32) ? F_C : 0) |
                  ((~(a ^ b) & (a ^ r) & 0x80000000u) ? F_V : 0);
    }
    return r;
#endif
}

static inline __attribute__((always_inline)) u32 op_sub(gba_t *g, u32 a, u32 b, u32 cin, bool s)
{
#if defined(ARM9) && defined(__NDS__)
    // a + ~b + 1 == a - b with the same NZCV (ARM C = NOT borrow): SUBS.
    if (s && __builtin_constant_p(cin) && cin == 1) {
        u32 r, f;
        asm("subs %[r], %[a], %[b]\n\t"
            "mrs %[f], cpsr"
            : [r] "=&r"(r), [f] "=&r"(f) : [a] "r"(a), [b] "r"(b) : "cc");
        g->nzcv = f;                            // flags in bits 31-28
        return r;
    }
#endif
    // a - b - !cin  ==  a + ~b + cin
    return op_add(g, a, ~b, cin, s);
}


// ------------------------------------------------ fast memory paths -----
// Inline paths for ROM pages, EWRAM and IWRAM. All other regions use the
// full bus functions (I/O sync, flash, VRAM mirror, open bus).
static inline const u8 *rom_fast(gba_t *g, u32 a, u32 n)
{
    u32 o = a & 0x01FFFFFF;
    if (o + n > g->rom_size) return NULL;
    // 32 MB ROM with EEPROM: 0x0DFFFF00-0x0DFFFFFF is the EEPROM (gba_read16
    // cart_read16), not ROM data, even when that page is loaded (Harry Potter IV:
    // the flat core read ROM data there, the paged DSi the EEPROM).
    if (__builtin_expect(o >= 0x1FFFF00, 0) && (a >> 24) == 0x0D && g->save_type == GBA_SAVE_EEPROM) return NULL;
    if (g->rom) return g->rom + o;
    const u8 *p = g->rom_pages[o >> 16];
    return p ? p + (o & 0xFFFF) : NULL;
}

#ifdef GBA_CACHESIM
void gba_cachesim(u32 a, int w);        // Mac probe only: DSi D-cache model (tools/gbaprobe/cachesim.c)
#define CSIM(a, w) gba_cachesim((a), (w))
#else
#define CSIM(a, w) ((void)0)
#endif

GBA_NWS(rd32) static inline u32 rd32(gba_t *g, u32 pc, u32 a)
{
    CSIM(a, 0);
    u32 ua = a;                         // unaligned: save bus byte lane
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: return *(const u32a *)&g->ewram[a & 0x3FFFC];
    case 0x03: return *(const u32a *)&g->iwram[a & 0x7FFC];
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        const u8 *p = rom_fast(g, a, 4);
        if (p) return *(const u32a *)p;
        break;
    }
    }
    g->bus_pc = pc; g->bus_site = 0;    // open bus: the instruction doing the read
    return gba_read32(g, ua);
}

GBA_NWS(rd16) static inline u32 rd16(gba_t *g, u32 pc, u32 a)
{
    CSIM(a, 0);
    u32 ua = a;                         // unaligned: save bus byte lane
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: return *(const u16a *)&g->ewram[a & 0x3FFFE];
    case 0x03: return *(const u16a *)&g->iwram[a & 0x7FFE];
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        const u8 *p = rom_fast(g, a, 2);
        if (p) return *(const u16a *)p;
        break;
    }
    }
    g->bus_pc = pc; g->bus_site = 0;
    return gba_read16(g, ua);
}

GBA_NWS(rd8) static inline u32 rd8(gba_t *g, u32 pc, u32 a)
{
    CSIM(a, 0);
    switch (a >> 24) {
    case 0x02: return g->ewram[a & 0x3FFFF];
    case 0x03: return g->iwram[a & 0x7FFF];
    }
    g->bus_pc = pc; g->bus_site = 0;
    return gba_read8(g, a);
}

GBA_NWS(wr32) static inline void wr32(gba_t *g, u32 a, u32 v)
{
    CSIM(a, 1);
    g->mem_writes++;
    u32 ua = a;                         // unaligned: save bus byte lane
    a &= ~3u;
    switch (a >> 24) {
    case 0x02: *(u32a *)&g->ewram[a & 0x3FFFC] = v; gba_rmark(a); return;
    case 0x03: *(u32a *)&g->iwram[a & 0x7FFC] = v; gba_rmark(a); return;
    }
    gba_write32(g, ua, v);
}

GBA_NWS(wr16) static inline void wr16(gba_t *g, u32 a, u32 v)
{
    CSIM(a, 1);
    g->mem_writes++;
    u32 ua = a;                         // unaligned: save bus byte lane
    a &= ~1u;
    switch (a >> 24) {
    case 0x02: *(u16a *)&g->ewram[a & 0x3FFFE] = (u16)v; gba_rmark(a); return;
    case 0x03: *(u16a *)&g->iwram[a & 0x7FFE] = (u16)v; gba_rmark(a); return;
    }
    gba_write16(g, ua, (u16)v);
}

GBA_NWS(wr8) static inline void wr8(gba_t *g, u32 a, u32 v)
{
    CSIM(a, 1);
    g->mem_writes++;
    switch (a >> 24) {
    case 0x02: g->ewram[a & 0x3FFFF] = (u8)v; gba_rmark(a); return;
    case 0x03: g->iwram[a & 0x7FFF] = (u8)v; gba_rmark(a); return;
    }
    gba_write8(g, a, (u8)v);
}

// --------------------------------------------------------- barrel shift --
static inline __attribute__((always_inline)) u32 shift(u32 v, int type, u32 amt, bool imm, u32 *carry)
{
    switch (type) {
    case 0:   // LSL
        if (amt == 0) return v;
        if (amt < 32) { *carry = (v >> (32 - amt)) & 1; return v << amt; }
        *carry = amt == 32 ? v & 1 : 0;
        return 0;
    case 1:   // LSR
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return v;
        if (amt < 32) { *carry = (v >> (amt - 1)) & 1; return v >> amt; }
        *carry = amt == 32 ? v >> 31 : 0;
        return 0;
    case 2:   // ASR
        if (imm && amt == 0) amt = 32;
        if (amt == 0) return v;
        if (amt < 32) { *carry = ((s32)v >> (amt - 1)) & 1; return (u32)((s32)v >> amt); }
        *carry = v >> 31;
        return (v >> 31) ? 0xFFFFFFFFu : 0;
    default:  // ROR / RRX
        if (imm && amt == 0) {                      // RRX
            u32 r = (*carry << 31) | (v >> 1);
            *carry = v & 1;
            return r;
        }
        if (amt == 0) return v;
        amt &= 31;
        if (amt == 0) { *carry = v >> 31; return v; }
        *carry = (v >> (amt - 1)) & 1;
        return (v >> amt) | (v << (32 - amt));
    }
}

static inline u32 rot_read32(gba_t *g, u32 pc, u32 a)
{
    u32 v = rd32(g, pc, a);
    u32 r = (a & 3) * 8;
    return r ? (v >> r) | (v << (32 - r)) : v;
}

// ------------------------------------------------------------ helpers ----
static void stop(gba_t *g, stop_t why, u32 pc, u32 op, const char *text)
{
    g->brk = 1;
    g->stop = why;
    g->stop_pc = pc;
    g->stop_opcode = op;
    snprintf(g->stop_text, sizeof(g->stop_text), "%s", text);
}

GBA_NWS(pc_valid) static bool pc_valid(u32 pc)
{
    u32 r = pc >> 24;
    // Code may run from BIOS, EWRAM, IWRAM, PAL, VRAM, OAM and ROM.
    return (r == 0 && pc < 0x4000) || (r >= 2 && r <= 3) || (r >= 5 && r <= 7) || (r >= 8 && r <= 0xD);
}

extern u32 gba_irq_count;
#if defined(ARM9) && defined(__NDS__)
// T245: enter_irq is rare (gba_irq_go takes nearly all) and in main RAM now; this space keeps the code after it at its place.
__attribute__((section(".nwtail3"), used, naked, noinline, target("arm"))) static void enter_irq_pad(void) { __asm__ volatile(".space 0xe0"); }
__attribute__((noinline, long_call, optimize("Os"), section(".latez")))
#endif
static void enter_irq(gba_t *g, u32 next_pc)
{
    if (GBA_IRQ_LINE(g)) gba_irq_poll(g, &next_pc);          // T245
    if (g->on_trace) { gba_fold(g); g->on_trace(g->ctx, 1, next_pc, (u32)g->cycles, g->r[13]); }
    g->epoch++;
    gba_irq_count++;
    g->bios_last = 0xE25EF004;          // BIOS read value during an IRQ
    u32 old = cpsr_full(g);
    gba_set_mode(g, M_IRQ);
    g->spsr = old;
    g->r[14] = next_pc + 4;
    g->cpsr = (g->cpsr & ~F_T) | F_I;
    g->r[15] = 0x18;
}

// HLE BIOS call. Returns the next PC.
static u32 do_swi(gba_t *g, u32 num, u32 pc, u32 next, u32 op)
{

    g->phase = GBA_PH_OTHER;                                   // DEV phase profiler: BIOS calls (HLE)
    g->epoch++;
    g->brk = 1;
    if (g->on_swi)
        g->on_swi(g->ctx, num, pc);
    g->r[15] = next;
    int rc = gba_hle_swi(g, num) ? 1 : 0;
    g->bios_last = 0xE3A02004;          // BIOS read value after a SWI
    if (!rc) {
        char t[64];
        snprintf(t, sizeof(t), "BIOS call 0x%02X not in HLE BIOS", (unsigned)num);
        stop(g, STOP_UNKNOWN_SWI, pc, op, t);
        return pc;
    }
    // IntrWait/VBlankIntrWait run again after the next IRQ until the flag
    // arrives. Only these two: an IRQ handler may call other SWIs while the
    // main thread waits (found with Seaglass: CpuSet looped forever).
    if ((num == 0x04 || num == 0x05) && g->intrwait_active)
        return GBA_WAIT_PC(g) = pc;                          // T245
    return g->r[15];
}

// v153a: a Thumb IntrWait / VBlankIntrWait (swi 4 / 5) from the translator's chain
// (xlate_enter: no block starts at a SWI, each IRQ wake went back to the interpreter
// for this one instruction). The interpreter's T_df + thumb_done: do_swi, then the
// branch refill. The caller counts 1 instruction and *x cycles, and stops (brk).
// Returns the next pc.
// T110: every Thumb SWI that no block starts at goes this way (Advance GTA: ~100 trips per frame to the interpreter for Div and
// CpuSet). The time of the instructions before it is added first: a BIOS call can read or write I/O. 0: not now.
// T214: the same for MOVS pc, lr in ARM state (the return of an old division routine: Colin McRae, 26 per frame).
__attribute__((GBA_L9 noinline, long_call)) u32 xl_movs_op(gba_t *g, u32 pc, u32 *tn, u32 *tx)
{
    if (g->pipe_n || g->on_trace || ((pc >> 24) - 2 > 1 && (pc >> 24) - 8 > 1) || rd32(g, pc, pc) != 0xE1B0F00E) return 0;
    g->ins_pending += *tn;
    if (*tx) GBA_CYC(g, *tx);
    gba_fold(g);
    *tn = *tx = 0;
    return 0xE1B0F00E;
}
#ifdef ARM9
#define XL_ARMFN __attribute__((noinline, long_call, used, section(".twl.text"), target("arm"), optimize("O2")))
#else
#define XL_ARMFN __attribute__((noinline))
#endif
u32 xl_arm_op(gba_t *g, u32 pc, u32 *tn, u32 *tx) XL_ARMFN;      // T306
u32 xl_arm_go(gba_t *g, u32 pc, u32 op, u32 *x) XL_ARMFN;
GBA_NWT3 u32 gba_xl_swi(gba_t *g, u32 pc, u32 *tn, u32 *tx)
{
    if (!(g->cpsr & F_T)) return xl_arm_op(g, pc, tn, tx);
    if (g->pipe_n || g->on_trace || ((pc >> 24) - 2 > 1 && (pc >> 24) - 8 > 1)) return 0;
    u32 op = rd16(g, pc, pc);
    if ((op >> 8) != 0xDF) return 0;
    g->ins_pending += *tn;
    if (*tx) GBA_CYC(g, *tx);
    gba_fold(g);
    *tn = *tx = 0;
    return op;
}
#if defined(ARM9) && !defined(ODSI_DEV)
// T212: STMIA of three words to the registers of one DMA channel (source, destination, count + control) that starts it at once
// (Super Monkey Ball Jr: 230 per frame, video memory -> IWRAM, 4 words). Native code leaves at such a store; the interpreter then
// did 3 gba_write32 with a gba_sync each, 6 io_write16 and dma_quick. Here: the two addresses as plain registers and xl_dma_one,
// under the rules of the DMA register leaf (xl_io.s: no hbl_lazy, no prefetch, no event due in the cycles not yet ticked).
// n, x: counts not yet in g. Returns the cycles above 1, plus 1; 0: nothing done (the interpreter does it).
u32 xl_dma_one(gba_t *g, u32 a, u32 val, u32 r10);
// T214: a load or store of an I/O register with an event due (gba_xl_io left xl_iodue = the cycles not yet ticked there): xl_due, below.
u32 xl_iodue GBA_DTCMB;
__attribute__((naked, used, noinline, section(".late9"), target("arm"))) static void gba_xl_stm_place(void) { __asm__ volatile(".space 660"); }      // T351: the old place
__attribute__((section(".nwx"), noinline, long_call, target("arm"), optimize("Os"))) u32 gba_xl_stm(gba_t *g, u32 pc, u32 t, u32 n, u32 x)
{
    if (((pc >> 24) - 2 > 1 && (pc >> 24) - 8 > 1) || g->pipe_n || g->on_trace || g->hbl_lazy || g->pf_live) return 0;
    if (g->tick_pending + g->ins_pending + n + x >= g->next_event) return 0;
    u32 op, rn, l;
    if (t) { op = rd16(g, pc, pc); if ((op & 0xF800) != 0xC000) return 0; rn = op >> 8 & 7; l = op & 0xFF; }
    else { op = rd32(g, pc, pc); if ((op & 0xFFD00000) != 0xE8800000) return 0; rn = op >> 16 & 15; l = op & 0xFFFF; }
    u32 base = g->r[rn], o = base - 0x040000B0;
    if (o > 36 || !(0x1001001u >> (o & 31) & 1 || o == 36) || (l >> rn & 1)) return 0;
    u32 l2 = l & (l - 1), l3 = l2 & (l2 - 1);
    if (!l3 || (l3 & (l3 - 1)) || l3 >= 0x8000) return 0;
    u32a *io = (u32a *)&g->io[0xB0 + o];
    u32 s0 = io[0], d0 = io[1], ep = g->epoch, mw = g->mem_writes;
    io[0] = g->r[__builtin_ctz(l)];
    io[1] = g->r[__builtin_ctz(l2)];
    g->epoch = ep + 4;
    g->mem_writes = mw + 4;
    u32 c = xl_dma_one(g, 0x040000B8 + o, g->r[__builtin_ctz(l3)], 0);
    if (!c) { io[0] = s0; io[1] = d0; g->epoch = ep; g->mem_writes = mw; return 0; }
    if (t || (op & (1u << 21))) g->r[rn] = base + 12;
    c = c - g->tn32[4] + t_data(g, base, 3, true, 0, pc);        // the store's own time instead of a single one's
    u32 fc = t ? t_fetch(g, pc + 4, false) : t_fetch(g, pc + 8, true);
    return c + (fc > 1 ? fc : 1);
}
#endif
// T214: MOVS pc, lr (the return of an old division routine: Colin McRae, 26 per frame) as exec_arm and run_arm do it, without leaving xlate_enter.
__attribute__((GBA_L9 noinline)) static u32 xl_movs(gba_t *g, u32 pc, u32 *x)
{
    u32 r = g->r[15] = g->r[14];
    set_cpsr(g, g->spsr);
    u32 npc = (g->cpsr & F_T) ? r & ~1u : r & ~3u, fc = t_fetch(g, pc + 8, true);
    fc += t_branch(g, npc, g->cpsr & F_T);
    *x = fc > 1 ? fc - 1 : 0;
    return npc;
}
GBA_NWTAIL GBA_ARMFN __attribute__((noinline)) u32 gba_xl_swiwait(gba_t *g, u32 pc, u32 op, u32 *x)   // cold: NWRAM tail (no shift of hot code)
{
    if (__builtin_expect(op >> 31, 0)) return xl_arm_go(g, pc, op, x);   // T306
    g->r[15] = pc + 4;
    u32 npc;
    if ((op & 0xFF) == 6 && g->r[1] && !g->on_swi) {        // T211: Div (FIFA 126 per frame, Cruis'n 97): do_swi + gba_hle_swi, both in main RAM
        u32 a = g->r[0], b = g->r[1], sg = a ^ b, sa = a, q = 0;
        if ((s32)a < 0) a = 0u - a;
        if ((s32)b < 0) b = 0u - b;
        if (a >= b) {
            u32 k = (u32)__builtin_clz(b) - (u32)__builtin_clz(a);
            b <<= k;
            do { q <<= 1; if (a >= b) { a -= b; q |= 1; } b >>= 1; } while (k--);
        }
        g->phase = GBA_PH_OTHER;
        g->epoch++;
        g->brk = 1;
        g->r[3] = q;
        g->r[0] = (s32)sg < 0 ? 0u - q : q;
        g->r[1] = (s32)sa < 0 ? 0u - a : a;
#ifdef ARM9
        __asm__ volatile("nop\n nop\n nop\n nop");          // T266: the size of T264: the code behind it stays
#endif
        GBA_CYC(g, 40);
        g->bios_last = 0xE3A02004;
        npc = g->r[15] = pc + 2;
    } else npc = do_swi(g, op & 0xFF, pc, pc + 2, op);
    u32 fc = t_fetch(g, pc + 4, false) + t_branch(g, npc, g->cpsr & F_T);
    *x = fc > 1 ? fc - 1 : 0;
    return npc;
}
// T306: BIOS calls 6-10 (Div, DivArm, Sqrt, ArcTan, ArcTan2) in ARM state: they only change registers. An ARM call that goes on with the next
// instruction is no taken branch (run_arm): no refill, and an event that comes due in it waits for the next taken branch; then the interpreter does it.
u32 xl_arm_op(gba_t *g, u32 pc, u32 *tn, u32 *tx)
{
    if (g->pipe_n || g->on_trace || ((pc >> 24) - 2 > 1 && (pc >> 24) - 8 > 1)) return 0;
    u32 op = rd32(g, pc, pc);
    if ((op >> 24) != 0xEF) return op == 0xE1B0F00E ? xl_movs_op(g, pc, tn, tx) : 0;
    if ((op >> 16 & 0xFF) - 6 > 4 || g->on_swi || g->tick_pending + g->ins_pending + *tn + *tx + 128 >= g->next_event) return 0;
    g->ins_pending += *tn;
    if (*tx) GBA_CYC(g, *tx);
    gba_fold(g);
    *tn = *tx = 0;
    return op;
}
u32 xl_arm_go(gba_t *g, u32 pc, u32 op, u32 *x)
{
    if ((op >> 24) != 0xEF) return xl_movs(g, pc, x);
    u32 num = op >> 16 & 0xFF, next = pc + 4;
    if (num == 6 && g->r[1]) {                               // Div, as in gba_xl_swiwait
        u32 a = g->r[0], b = g->r[1], sg = a ^ b, sa = a, q = 0;
        if ((s32)a < 0) a = 0u - a;
        if ((s32)b < 0) b = 0u - b;
        if (a >= b) {
            u32 k = (u32)__builtin_clz(b) - (u32)__builtin_clz(a);
            b <<= k;
            do { q <<= 1; if (a >= b) { a -= b; q |= 1; } b >>= 1; } while (k--);
        }
        g->phase = GBA_PH_OTHER;
        g->epoch++;
        g->brk = 1;
        g->r[3] = q;
        g->r[0] = (s32)sg < 0 ? 0u - q : q;
        g->r[1] = (s32)sa < 0 ? 0u - a : a;
        GBA_CYC(g, 40);
        g->bios_last = 0xE3A02004;
        g->r[15] = next;
    } else do_swi(g, num, pc, next, op);
    u32 fc = t_fetch(g, pc + 8, true);
    *x = fc > 1 ? fc - 1 : 0;
    return next;
}

// ------------------------------------------------------------------ ARM ---
// ARM7 pipeline: when an instruction executes, the next two opcodes are
// already fetched. A store into them changes memory but not what runs
// (GBATEK; Monomyth's "Inst Prefetch" check). Save the old opcodes; the
// fetch uses them (g->brk routes the next fetches through the slow path).
__attribute__((noinline, cold)) static void pipe_save(gba_t *g, u32 lo, bool thumb)
{
    if (g->pipe_n) return;
    for (int k = 0; k < 2; k++)
        g->pipe_op[k] = thumb ? gba_read16(g, lo + 2 * k) : gba_read32(g, lo + 4 * k);
    g->pipe_pc = lo; g->pipe_n = 2; g->brk = 1;
}
static inline void pipe_guard(gba_t *g, u32 pc, u32 a, u32 len, bool thumb)
{
    u32 unit = thumb ? 2 : 4, lo = pc + unit;
    if (__builtin_expect(a - lo + len - 1 < 2 * unit + len - 1, 0)) pipe_save(g, lo, thumb);
}
// T245: for bios_irq_hle (-Os there would make a call of it in main RAM and move the code after it)
__attribute__((always_inline)) static inline void pipe_guard_i(gba_t *g, u32 pc, u32 a, u32 len, bool thumb)
{
    u32 unit = thumb ? 2 : 4, lo = pc + unit;
    if (__builtin_expect(a - lo + len - 1 < 2 * unit + len - 1, 0)) pipe_save(g, lo, thumb);
}
static inline u32 pipe_fetch(gba_t *g, u32 pc, u32 op, bool thumb)
{
    u32 unit = thumb ? 2 : 4, d = pc - g->pipe_pc;
    if (d == 0) { g->brk = 1; return g->pipe_op[0]; }
    if (d == unit) { g->pipe_n = 0; return g->pipe_op[1]; }
    g->pipe_n = 0;
    return op;
}

static inline __attribute__((always_inline)) u32 exec_arm(gba_t *g, u32 pc, u32 op)
{
    u32 next = pc + 4;
    g->r[15] = pc + 8;
    u32 cc = op >> 28;
    if (cc != 0xE && !((cond_lut[cc] >> (g->nzcv >> 28)) & 1))
        return next;
    // Fast dispatch: data processing skips the rare-form checks below;
    // other groups skip the data-processing block.
    {
        u32 t = (op >> 25) & 7;
        if (t >= 2) goto not_dp;
        if (t == 0 && (op & 0x90) == 0x90 && (op & 0x60)) goto arm_half;   // LDRH/STRH/LDRSB/LDRSH
        if ((op & 0x01900000) != 0x01000000 && (t == 1 || (op & 0x90) != 0x90)) goto dp;
    }

    // BX
    if ((op & 0x0FFFFFF0) == 0x012FFF10) {
        u32 t = g->r[op & 15];
        if (t & 1) { g->cpsr |= F_T; g->brk = 1; return t & ~1u; }
        g->cpsr &= ~F_T;
        return t & ~3u;
    }
    // MUL / MLA
    if ((op & 0x0FC000F0) == 0x00000090) {
        int rd = (op >> 16) & 15, rn = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u32 m = t_mul_m(g->r[rs], true);                      // from the operand (Rs may be Rd)
        u32 r = g->r[rm] * g->r[rs];
        if (op & (1 << 21)) r += g->r[rn];
        g->r[rd] = r;
        if (op & (1 << 20)) set_nz(g, r);
        GBA_CYC(g, t_icyc(g, pc, m + ((op >> 21) & 1)));
        return next;
    }
    // UMULL / UMLAL / SMULL / SMLAL
    if ((op & 0x0F8000F0) == 0x00800090) {
        int hi = (op >> 16) & 15, lo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
        u64 r;
        u32 m = t_mul_m(g->r[rs], op & (1 << 22));            // from the operand (Rs may be RdLo/RdHi)
        if (op & (1 << 22)) r = (u64)((int64_t)(s32)g->r[rm] * (s32)g->r[rs]);
        else r = (u64)g->r[rm] * g->r[rs];
        if (op & (1 << 21)) r += ((u64)g->r[hi] << 32) | g->r[lo];
        g->r[lo] = (u32)r;
        g->r[hi] = (u32)(r >> 32);
        if (op & (1 << 20))
            g->nzcv = (g->nzcv & ~(F_N | F_Z)) | ((r >> 63) ? F_N : 0) | (r ? 0 : F_Z);
        GBA_CYC(g, t_icyc(g, pc, m + 1 + ((op >> 21) & 1)));
        return next;
    }
    // SWP / SWPB
    if ((op & 0x0FB00FF0) == 0x01000090) {
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
        u32 a = g->r[rn], src = g->r[rm];
        pipe_guard(g, pc, a, (op & (1 << 22)) ? 1 : 4, false);
        if (op & (1 << 22)) { u32 t = rd8(g, pc, a); wr8(g, a, (u8)src); g->r[rd] = t; }
        else { u32 t = rot_read32(g, pc, a); wr32(g, a, src); g->r[rd] = t; }
        { bool w = !(op & (1 << 22)); u32 c = t_data(g, a, 1, w, 0, pc); c += t_data(g, a, 1, w, 1, pc); GBA_CYC(g, c); }
        return next;
    }
    // Halfword / signed transfers
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {
    arm_half:;
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), I = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u32 off = I ? (((op >> 4) & 0xF0) | (op & 0xF)) : g->r[op & 15];
        u32 base = g->r[rn];
        u32 a = P ? (U ? base + off : base - off) : base;
        int sh = (op >> 5) & 3;
        if (L) {
            u32 v;
            if (sh == 1) {                                      // LDRH
                v = rd16(g, pc, a);
                if (a & 1) v = (v >> 8) | (v << 24);
            } else if (sh == 2) {                               // LDRSB
                v = (u32)(s32)(int8_t)rd8(g, pc, a);
            } else {                                            // LDRSH
                v = (a & 1) ? (u32)(s32)(int8_t)rd8(g, pc, a)
                            : (u32)(s32)(int16_t)rd16(g, pc, a);
            }
            GBA_CYC(g, t_data(g, a, 1, false, 1, pc));
            if (!P) a = U ? base + off : base - off;
            if ((W || !P) && rn != rd) g->r[rn] = a;
            g->r[rd] = v;
            if (rd == 15) return v & ~3u;
        } else {
            u32 v = rd == 15 ? pc + 12 : g->r[rd];
            if (sh == 1) { pipe_guard(g, pc, a, 2, false); wr16(g, a, (u16)v); }
            GBA_CYC(g, t_data(g, a, 1, false, 0, pc));
            if (!P) a = U ? base + off : base - off;
            if (W || !P) g->r[rn] = a;
        }
        return next;
    }
    // MRS
    if ((op & 0x0FBF0FFF) == 0x010F0000) {
        g->r[(op >> 12) & 15] = (op & (1 << 22)) ? g->spsr : cpsr_full(g);
        return next;
    }
    // MSR (register or immediate)
    if ((op & 0x0FB0FFF0) == 0x0120F000 || (op & 0x0FB0F000) == 0x0320F000) {
        u32 v;
        if (op & (1 << 25)) {
            u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
            v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        } else {
            v = g->r[op & 15];
        }
        u32 mask = 0;
        if (op & (1 << 16)) mask |= 0x000000FF;
        if (op & (1 << 17)) mask |= 0x0000FF00;
        if (op & (1 << 18)) mask |= 0x00FF0000;
        if (op & (1 << 19)) mask |= 0xFF000000;
        if (op & (1 << 22)) {
            g->spsr = (g->spsr & ~mask) | (v & mask);
        } else {
            if ((g->cpsr & 0x1F) == M_USR) mask &= 0xFF000000;
            set_cpsr(g, (cpsr_full(g) & ~mask) | (v & mask));
        }
        return next;
    }
    // Data processing
    if ((op & 0x0C000000) == 0) {
    dp:;
        // Fast path: no S bit, operand 2 = immediate or shift by immediate.
        // No flags and no shifter carry are needed (the most common forms).
        if (!(op & ((1 << 20) | (1 << 4))) || ((op & (1 << 25)) && !(op & (1 << 20)))) {
            u32 a = g->r[(op >> 16) & 15], op2;
            u32 cin = (g->nzcv >> 29) & 1;
            if (op & (1 << 25)) {
                u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
                op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
            } else {
                u32 v = g->r[op & 15], amt = (op >> 7) & 31;
                switch ((op >> 5) & 3) {
                case 0: op2 = v << amt; break;
                case 1: op2 = amt ? v >> amt : 0; break;
                case 2: op2 = (u32)((s32)v >> (amt ? amt : 31)); break;
                default: op2 = amt ? (v >> amt) | (v << (32 - amt)) : (cin << 31) | (v >> 1); break;
                }
            }
            u32 r;
            switch ((op >> 21) & 15) {
            case 0x0: r = a & op2; break;
            case 0x1: r = a ^ op2; break;
            case 0x2: r = a - op2; break;
            case 0x3: r = op2 - a; break;
            case 0x4: r = a + op2; break;
            case 0x5: r = a + op2 + cin; break;
            case 0x6: r = a + ~op2 + cin; break;
            case 0x7: r = op2 + ~a + cin; break;
            case 0xC: r = a | op2; break;
            case 0xD: r = op2; break;
            case 0xE: r = a & ~op2; break;
            case 0xF: r = ~op2; break;
            default: goto dp_full;              // TST/TEQ/CMP/CMN need S
            }
            u32 rd = (op >> 12) & 15;
            g->r[rd] = r;
            if (rd == 15)
                return (g->cpsr & F_T) ? r & ~1u : r & ~3u;
            return next;
        }
    dp_full:;
        int opc = (op >> 21) & 15, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool S = op & (1 << 20);
        u32 carry = (g->nzcv >> 29) & 1;
        u32 op2;
        u32 a = g->r[rn];
        if (op & (1 << 25)) {
            u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
            op2 = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
            if (rot) carry = op2 >> 31;
        } else {
            int rm = op & 15, type = (op >> 5) & 3;
            u32 v = g->r[rm];
            if (op & (1 << 4)) {                                 // shift by register
                if (rm == 15) v += 4;
                if (rn == 15) a += 4;
                op2 = shift(v, type, g->r[(op >> 8) & 15] & 0xFF, false, &carry);
                GBA_CYC(g, t_icyc(g, pc, 1));
            } else {
                op2 = shift(v, type, (op >> 7) & 31, true, &carry);
            }
        }
        u32 r = 0;
        bool logic = false, write = true;
        u32 cin = (g->nzcv >> 29) & 1;
        switch (opc) {
        case 0x0: r = a & op2; logic = true; break;
        case 0x1: r = a ^ op2; logic = true; break;
        case 0x2: r = op_sub(g, a, op2, 1, S && rd != 15); break;
        case 0x3: r = op_sub(g, op2, a, 1, S && rd != 15); break;
        case 0x4: r = op_add(g, a, op2, 0, S && rd != 15); break;
        case 0x5: r = op_add(g, a, op2, cin, S && rd != 15); break;
        case 0x6: r = op_sub(g, a, op2, cin, S && rd != 15); break;
        case 0x7: r = op_sub(g, op2, a, cin, S && rd != 15); break;
        case 0x8: r = a & op2; logic = true; write = false; break;
        case 0x9: r = a ^ op2; logic = true; write = false; break;
        case 0xA: r = op_sub(g, a, op2, 1, true); write = false; break;
        case 0xB: r = op_add(g, a, op2, 0, true); write = false; break;
        case 0xC: r = a | op2; logic = true; break;
        case 0xD: r = op2; logic = true; break;
        case 0xE: r = a & ~op2; logic = true; break;
        case 0xF: r = ~op2; logic = true; break;
        }
        if (!write && rd == 15 && S) {
            // TSTP/TEQP/CMPP/CMNP (Rd = 15, S): CPSR = SPSR, flags of the
            // result not used, no pipeline flush (hardware test arm 234/235).
            set_cpsr(g, g->spsr);
            return next;
        }
        if (logic && S && (rd != 15 || !write)) {
            set_nz(g, r);
            g->nzcv = (g->nzcv & ~F_C) | (carry ? F_C : 0);
        }
        if (write) {
            g->r[rd] = r;
            if (rd == 15) {
                if (S) {
                    set_cpsr(g, g->spsr);                    // exception return
                    if (pc < 0x4000) g->bios_last = 0xE55EC002;   // after the BIOS IRQ stub
                }
                return (g->cpsr & F_T) ? r & ~1u : r & ~3u;
            }
        }
        return next;
    }
not_dp:
    switch ((op >> 25) & 7) {                   // direct jump per group
    case 2: case 3: goto arm_ldr;
    case 4: goto arm_ldm;
    case 5: goto arm_b;
    default: break;
    }
    // LDR / STR
    if ((op & 0x0C000000) == 0x04000000) {
    arm_ldr:;
        if ((op & 0x02000010) == 0x02000010) {
            stop(g, STOP_UNDEFINED, pc, op, "undefined ARM instruction");
            return pc;
        }
        int rn = (op >> 16) & 15, rd = (op >> 12) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), B = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u32 off;
        if (op & (1 << 25)) {
            u32 c = (g->nzcv >> 29) & 1;
            off = shift(g->r[op & 15], (op >> 5) & 3, (op >> 7) & 31, true, &c);
        } else {
            off = op & 0xFFF;
        }
        u32 base = g->r[rn];
        u32 a = P ? (U ? base + off : base - off) : base;
        u32 wb = P ? a : (U ? base + off : base - off);
        if (L) {
            u32 v = B ? rd8(g, pc, a) : rot_read32(g, pc, a);
            if (W || !P) g->r[rn] = wb;
            g->r[rd] = v;
            GBA_CYC(g, t_data(g, a, 1, !B, 1, pc));
            if (rd == 15) return v & ~3u;
        } else {
            u32 v = rd == 15 ? pc + 12 : g->r[rd];
            pipe_guard(g, pc, a, B ? 1 : 4, false);
            if (B) wr8(g, a, (u8)v); else wr32(g, a, v);
            if (W || !P) g->r[rn] = wb;
            GBA_CYC(g, t_data(g, a, 1, !B, 0, pc));
        }
        return next;
    }
    // LDM / STM
    if ((op & 0x0E000000) == 0x08000000) {
    arm_ldm:;
        int rn = (op >> 16) & 15;
        bool P = op & (1 << 24), U = op & (1 << 23), S = op & (1 << 22),
             W = op & (1 << 21), L = op & (1 << 20);
        u16 list = op & 0xFFFF;
        // ARM7TDMI: an empty list transfers only r15, but the address and
        // the writeback move as for 16 registers (hardware test arm 513/515).
        bool empty = !list;
        if (empty) list = 0x8000;
        int n = empty ? 16 : pop16(list);
        u32 base = g->r[rn];
        u32 start = U ? (P ? base + 4 : base) : (P ? base - 4 * n : base - 4 * n + 4);
        u32 newbase = U ? base + 4 * n : base - 4 * n;
        bool user_bank = S && !(L && (list & 0x8000));
        u32 saved_mode = g->cpsr & 0x1F;
        if (user_bank) gba_set_mode(g, M_SYS);
        u32 a = start;
        u32 ret = next;
        bool base_in_list = list & (1 << rn);
        if (W && !(L && base_in_list)) g->r[rn] = newbase;
        for (int i = 0; i < 16; i++) {
            if (!(list & (1 << i))) continue;
            if (L) {
                u32 v = rd32(g, pc, a);
                if (i == 15) {
                    if (S) set_cpsr(g, g->spsr);
                    ret = (g->cpsr & F_T) ? v & ~1u : v & ~3u;
                } else {
                    g->r[i] = v;
                }
            } else {
                // v123: STM^ (user bank): Rn is the user register (g->r after the mode switch).
                u32 v = (i == 15) ? pc + 12 : (i == rn && !user_bank ? (W && (list & ((1 << rn) - 1)) ? newbase : base) : g->r[i]);
                pipe_guard(g, pc, a, 4, false);
                wr32(g, a, v);
            }
            a += 4;
        }
        if (user_bank) gba_set_mode(g, saved_mode);
        GBA_CYC(g, t_data(g, start, empty ? 1 : n, true, L ? 1 : 0, pc));
        return ret;
    }
    // B / BL
    if ((op & 0x0E000000) == 0x0A000000) {
    arm_b:;
        s32 off = (s32)(op << 8) >> 6;
        if (op & (1 << 24)) g->r[14] = next;
        return pc + 8 + off;
    }
    // SWI
    if ((op & 0x0F000000) == 0x0F000000)
        return do_swi(g, (op >> 16) & 0xFF, pc, next, op);

    stop(g, STOP_UNDEFINED, pc, op, "undefined ARM instruction");
    return pc;
}

// ---------------------------------------------------------------- Thumb ---
// Thumb decoder. One 256-way jump table on the top opcode byte (all Thumb
// formats split on byte boundaries): no nested decode for the hot formats.

// ------------------------------------------------------------ fetch window ---
// Code fetch without the region decode: for lo <= pc < lo + lim, the opcode
// is at base + (pc - lo). A ROM page load (rom_gen) invalidates the window.
typedef struct { const u8 *base; u32 lo, lim, gen; } fwin_t;

GBA_NWT3 static void fwin_fill(gba_t *g, fwin_t *w, u32 pc)   // release ITCM; DEV main RAM (the DEV ITCM is full, v28)
{
    w->lim = 0;                                         // no window
    w->gen = g->rom_gen;
    switch (pc >> 24) {
    case 0x00:
        if (pc < GBA_BIOS_SIZE) { w->lo = 0; w->base = g->bios; w->lim = GBA_BIOS_SIZE - 3; }
        return;
    case 0x02: w->lo = pc & ~0x3FFFFu; w->base = g->ewram; w->lim = 0x40000 - 3; return;
    case 0x06:
        if ((pc & 0x1FFFF) < 0x18000) { w->lo = pc & ~0x1FFFFu; w->base = g->vram; w->lim = 0x18000 - 3; }
        return;
    case 0x03: w->lo = pc & ~0x7FFFu; w->base = g->iwram; w->lim = 0x8000 - 3; return;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: {
        u32 o = pc & 0x01FFFFFF, po = o & ~0xFFFFu;
        if (po >= g->rom_size) return;
        u32 len = g->rom_size - po < 0x10000 ? g->rom_size - po : 0x10000;
        if (len < 4) return;
        const u8 *p;
        if (g->rom) p = g->rom + po;
        else {
            p = g->rom_pages[po >> 16];
            if (!p) return;                             // slow path loads it
        }
        w->lo = pc & ~0xFFFFu; w->base = p; w->lim = len - 3;
        return;
    }
    }
}

// ------------------------------------------------------------------ run ---
// Timer delay loop (Thumb): ldrh rd,[rb,#i]; cmp rd,#k; bls/blo back to the
// ldrh, rb + i = a running timer counter (not cascade). The general spin skip
// cannot handle it (the value read changes). Skip every pass whose read comes
// before the counter passes k, computed from the timer state. Exact: the
// measured pass changed nothing but its one timer read (epoch + 1), so it is
// the true cost of each skipped pass, and one real pass always remains before
// the next event: it overwrites rd and the flags before anything can see them.
// Returns true when the loop has this shape (the general skip does not apply).
// v139: the DISPSTAT / VCOUNT wait forms read only their register (registers
// otherwise). A pass that an event came into (other epoch) is still a
// clean measure when it took the same instructions and the same cycles as
// the last clean pass of this loop: the next passes are the same again, so
// the skip can start after it (was: one more measured pass per event).
// Both forms also skip up to the event now (was: one real pass left before it).
u32 gba_spin_noclean;                   // A/B: 1 = old rules (DSi autorun SPINNOCLEAN, probe env NOSPINCLEAN)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_noclean 0
#endif
static u32 spin_cpc, spin_cC;
GBA_NWTAIL void *gba_spin_state(u32 i, u32 *n) { *n = 4; return i ? &spin_cC : &spin_cpc; }   // savestate (gba_state.c)
// No IRQ pending: an event at the loop branch (loop_sync before the check)
// can raise one; it is taken at the next break, so no skip may come first.
static inline bool spin_clean(gba_t *g, u32 npc, u32 C)
{
    return !gba_spin_noclean && C && npc == spin_cpc && C == spin_cC && !(IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
}
u8 xl_moved GBA_DTCMB;                  // T100: xlate_enter committed its counts and went on after an event: the returned pc counts
#if defined(ARM9) && !defined(ODSI_DEV)
#define W_TRACE(...) ((void)0)                          // T189: Mac tools and DEV only
#else
#define W_TRACE(...) do { if (g->on_trace) g->on_trace(g->ctx, 2, __VA_ARGS__); } while (0)
#endif
u32 gba_wait_pc GBA_DTCMB;                        // T93 (in the place of a T57 switch): head of the known wait loop (wait_go); gba_reset sets 1 = none
// T57: the loop code for the spin detectors (they read up to npc + 8). One
// pointer per check instead of up to 7 rd16 ROM reads (rom_fast: ~40 ARM9
// instructions each; Iridion 3D: 273 of 506 instructions per spin_check).
// Only plain memory: EWRAM, IWRAM, ROM 0x08-0x0C inside one ROM page; NULL
// otherwise (the detectors then read through rd16 as before).
#define SPIN_WIN 12                     // T66: the idle form reads up to npc + 10
static inline __attribute__((always_inline)) const u16a *spin_code(gba_t *g, u32 npc)
{
    if (!(g->cpsr & F_T)) return NULL;                       // the detectors are Thumb only
    switch (npc >> 24) {
    case 0x02: return (npc & 0x3FFFE) + SPIN_WIN <= 0x40000 ? (const u16a *)&g->ewram[npc & 0x3FFFE] : NULL;
    case 0x03: return (npc & 0x7FFE) + SPIN_WIN <= 0x8000 ? (const u16a *)&g->iwram[npc & 0x7FFE] : NULL;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: {
        u32 o = npc & 0x01FFFFFE;
        if (o + SPIN_WIN > g->rom_size) return NULL;
        if (g->rom) return (const u16a *)(g->rom + o);
        if ((o & 0xFFFF) + SPIN_WIN > 0x10000) return NULL;
        const u8 *pg = g->rom_pages[o >> 16];
        return pg ? (const u16a *)(pg + (o & 0xFFFF)) : NULL;
    }
    }
    return NULL;
}
// rare: one copy, main RAM (keeps the NWRAM layout). pc = npc as before (an open-bus
// read records the loop pc as bus_pc, not the opcode address; Astra #921).
__attribute__((noinline)) static u32 spin_rd16(gba_t *g, u32 pc, u32 a) { return rd16(g, pc, a); }
#define SOP(k) (sop ? (u32)sop[(k) >> 1] : spin_rd16(g, npc, npc + (k)))

#if defined(ARM9) && defined(__NDS__)
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os")))   // T93: rare; its NWRAM space is wait_go's
#endif
static bool spin_is(gba_t *g, u32 npc, u32 n, u32 data, u32 C)
{   // T99: C is the cost of one pass of the n-instruction loop at npc (one load or more: data cycles). A pass runs the loop,
    // and every other instruction costs 1 cycle or more: the same cost = nothing else ran. (Was: the instruction count;
    // translated code no longer counts instructions.)
    bool t = g->cpsr & F_T;
    u32 c = n * t_fetch(g, npc, !t) + t_branch(g, npc, t) + data;
#ifdef SPINCK
    extern u32 spin_ck[64]; static u32 k;
    u64 i = g->instructions - g->spin_ins;
    if (n == 6) return C == c;
    if ((i == n) != (C == c)) { if (k < 15) { spin_ck[4 + 4 * k] = npc; spin_ck[5 + 4 * k] = (u32)i; spin_ck[6 + 4 * k] = C; spin_ck[7 + 4 * k] = c; k++; } spin_ck[1]++; } else if (i == n) spin_ck[0]++;
#endif
    return C == c;
}
#ifdef SPINCK
u32 spin_ck[64];
#endif
#if defined(ARM9) && defined(__NDS__)
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os")))
#endif
static bool spin_timer(gba_t *g, u32 npc, u64 max_instructions, const u16a *sop)
{
    if (!(g->cpsr & F_T) ) return false;
    u32 op = SOP(0);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    u32 cmp = SOP(2), br = SOP(4);
    if (rd == rb || (cmp & 0xFF00) != (0x2800 | rd << 8) || (br != 0xD9FC && br != 0xD3FC)) return false;
    u32 a = g->r[rb] + ((op >> 6) & 31) * 2;
    if ((a & ~0xCu) != 0x04000100) return false;            // TM0..TM3 counter
    u32 n = (a >> 2) & 3;
    u16 ctl = IO16(g, 0x102 + 4 * n);
    if (!(ctl & 0x80) || (n > 0 && (ctl & 4))) return false;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && spin_is(g, npc, 3, t_data(g, 0x04000000, 1, false, 1, npc), C) &&
               g->epoch - g->spin_epoch == 1 && g->mem_writes == npc;
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->mem_writes = npc;   // T115: a write since the record makes it differ
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    u32 limit = (cmp & 0xFF) + (br == 0xD9FC);               // loop ends when counter >= limit
    gba_tm_flush(g);
    u32 cnt = (u16)g->tm_counter[n];                         // as of the last sync (what a read returns)
    if (!one || !C || cnt >= limit) return true;
    static const u8 shift[4] = { 0, 6, 8, 10 };
    u32 t_exit = g->tm_delay[n] + ((limit - cnt) << shift[ctl & 3]) - (u32)g->tm_last[n];   // cycles after the last sync
    u32 p = g->tick_pending;
    if (p + 1 >= t_exit || p + 2 * C >= g->next_event) return true;
    u32 k = (t_exit - 1 - p) / C;                            // pass k reads before p + k*C < t_exit
    u32 ke = (g->next_event - 1 - p) / C - 1;                // one real pass left before the event
    if (ke < k) k = ke;
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * 3 >= room) k = room > 6 ? (u32)((room - 1) / 3) - 1 : 0;
    if (!k) return true;
    W_TRACE(npc, k, C);
    g->cycles += (u64)k * C;
    g->instructions += (u64)k * 3;
    g->tick_pending += k * C;
    g->spin_skipped += (u64)k * 3;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    g->brk = 1;                                              // 'left' is stale now
    return true;
}

// VBlank wait by polling (Thumb): ldrh rd,[rb,#i]; tst rd,rm (or rm,rd);
// beq/bne back to the ldrh, rb + i = DISPSTAT, rm = 1 (the VBlank flag).
// The general skip stops at every HBlank bit change (two per line, the
// read value changes); here each pass sees the same flag until the flag
// flips at line 160 / 227. Same rule as spin_timer: the measured pass
// changed nothing but its one read (epoch + 1), every skipped pass costs
// the same, one real pass remains before the flip and before the next
// event (it overwrites rd and the flags). Attack on Voxelburg: 60 % of its
// instructions are this wait.
u32 gba_spin_novbl;                     // A/B: VBlank polling loops use the general skip only (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_novbl 0
#endif
u32 gba_spin_novbl2;                    // A/B (v111): the adds/ands/cmp form uses the general skip only
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_novbl2 0
#endif
u32 gba_vbl_dist(gba_t *g, bool set);   // gba_mem.c
static bool spin_vblank(gba_t *g, u32 npc, u64 max_instructions, const u16a *sop)
{
    if (!(g->cpsr & F_T) || gba_spin_novbl) return false;
    u32 op = SOP(0);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    if (g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000004) return false;   // v116: not DISPSTAT: no more reads (Virtual Kasparov 08000932 polls IF)
    u32 ts = SOP(2), br = SOP(4), rm, n = 3;
    if ((ts & 0xFFC0) == 0x4200 && (br == 0xD0FC || br == 0xD1FC)) {   // TST; BEQ/BNE to the LDRH
        u32 t1 = ts & 7, t2 = (ts >> 3) & 7;
        if (t1 == rd && t2 != rd) rm = t2;
        else if (t2 == rd && t1 != rd) rm = t1;
        else return false;
    } else if (!gba_spin_novbl2 && (ts & 0xFFC0) == 0x1C00 && br == (0x4000u | rd << 3 | (ts & 7))) {   // v116: cheap tests first (Kasparov: 2 reads per check)
        // v111: ldrh rd, [rb]; adds rx, rm, #0; ands rx, rd; cmp rx, #0;
        // beq/bne to the LDRH (agbcc "while (!(REG_DISPSTAT & mask))";
        // Iridion 3D 08004e8e / 08004e9c): rx is set again each pass.
        u32 c = SOP(6), b2 = SOP(8), rx = ts & 7;
        rm = (ts >> 3) & 7;
        if ((ts & 0xFFC0) != 0x1C00 || br != (0x4000 | rd << 3 | rx) || c != (0x2800 | rx << 8) ||
            (b2 != 0xD0FA && b2 != 0xD1FA) || rx == rd || rx == rb || rx == rm) return false;
        br = b2 == 0xD0FA ? 0xD0FC : 0xD1FC;                 // the same loop condition as the TST form
        n = 5;
    } else return false;
    if (rd == rb || rm == rb || rm == rd) return false;
    if (g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000004 || g->r[rm] != 1) return false;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && spin_is(g, npc, n, t_data(g, 0x04000000, 1, false, 1, npc), C) &&
               (n == 3 ? g->epoch - g->spin_epoch == 1 : g->epoch - g->spin_epoch <= 1 ||   // v111 form: its pass may change nothing
                spin_clean(g, npc, C)) &&
               g->mem_writes == npc;
    if (one && !gba_spin_noclean) { spin_cpc = npc; spin_cC = C; }
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->mem_writes = npc;   // T115: a write since the record makes it differ
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    u32 t_exit = gba_vbl_dist(g, br == 0xD0FC);              // BEQ: loops while the flag is 0
#ifdef GBA_IORHIST
    { extern u32 gba_svb[8], gba_sck_on; if (gba_sck_on) gba_svb[!one ? 0 : !C ? 1 : !t_exit ? 2 : (g->tick_pending + 1 >= t_exit) ? 3 : (g->tick_pending + C >= g->next_event) ? 4 : 5]++; }
#endif
    if (!one || !C || !t_exit) return true;
    u32 p = g->tick_pending;
    if (p + 1 >= t_exit || p + (gba_spin_noclean ? 2 * C : C) >= g->next_event) return true;
    // pass k reads before p + k*C < t_exit; v139: up to the event (exact). One division:
    // min(floor(a/C), floor(b/C)) = floor(min(a, b)/C).
    u32 k = ((t_exit < g->next_event ? t_exit : g->next_event) - 1 - p) / C;
    if (gba_spin_noclean) { u32 ke = (g->next_event - 1 - p) / C - 1; if (ke < k) k = ke; }   // old rule (A/B)
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * n >= room) k = room > 2 * n ? (u32)((room - 1) / n) - 1 : 0;
    if (!k) return true;
    W_TRACE(npc, k, C);
    g->cycles += (u64)k * C;
    g->instructions += (u64)k * n;
    g->tick_pending += k * C;
    g->spin_skipped += (u64)k * n;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    g->brk = 1;                                              // 'left' is stale now
    return true;
}

// v137: VCOUNT wait by polling (Thumb): ldrh rd,[rb,#i]; cmp rd,#k; b<cond> back to
// the ldrh, rb + i = VCOUNT. The general skip stops at every line end (the read
// value changes: ~2.5 checks per line, Tang Tang 08022972: 579 per frame, 14 % of
// the DSi time); here each pass gives the same branch until VCOUNT reaches a line
// that ends the loop. Same rule as spin_vblank: the measured pass changed nothing
// but its one read (epoch + 1), every skipped pass costs the same, one real pass
// remains before the exit line and before the next event.
u32 gba_vcnt_skips;                     // passes skipped by spin_vcount (probe statistic)
u32 gba_spin_novcnt;                    // A/B: VCOUNT compare loops use the general skip only (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_novcnt 0
#endif
u32 gba_vcnt_dist(gba_t *g, u32 k, u32 c);   // gba_mem.c
GBA_NWS(spin_vcount) __attribute__((noinline)) static bool spin_vcount(gba_t *g, u32 npc, u64 max_instructions, const u16a *sop)
{
    if (!(g->cpsr & F_T) || gba_spin_novcnt) return false;
    u32 op = SOP(0);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    if (rd == rb || g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000006) return false;   // VCOUNT
    u32 cmp = SOP(2), br = SOP(4), c = (br >> 8) & 15;
    if ((cmp & 0xFF00) != (0x2800 | rd << 8) || (br & 0xF0FF) != 0xD0FC || c == 6 || c == 7 || c >= 0xE) return false;
    const u32 n = 3;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && spin_is(g, npc, n, t_data(g, 0x04000000, 1, false, 1, npc), C) &&
               (g->epoch - g->spin_epoch <= 1 || spin_clean(g, npc, C)) &&   // a VCOUNT read may not count an epoch
               g->mem_writes == npc;
    if (one && !gba_spin_noclean) { spin_cpc = npc; spin_cC = C; }
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->mem_writes = npc;   // T115: a write since the record makes it differ
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    if (!one || !C) return true;
    u32 t_exit = gba_vcnt_dist(g, cmp & 0xFF, c);           // v143: only when a skip can follow (was every pass: MKDA 4.5 %)
    if (!t_exit) return true;
    u32 p = g->tick_pending;
    if (p + 1 >= t_exit || p + (gba_spin_noclean ? 2 * C : C) >= g->next_event) return true;
    // pass k reads before p + k*C < t_exit; v139: up to the event (exact). One division:
    // min(floor(a/C), floor(b/C)) = floor(min(a, b)/C).
    u32 k = ((t_exit < g->next_event ? t_exit : g->next_event) - 1 - p) / C;
    if (gba_spin_noclean) { u32 ke = (g->next_event - 1 - p) / C - 1; if (ke < k) k = ke; }   // old rule (A/B)
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * n >= room) k = room > 2 * n ? (u32)((room - 1) / n) - 1 : 0;
    if (!k) return true;
    W_TRACE(npc, k, C);
    g->cycles += (u64)k * C;
    g->instructions += (u64)k * n;
    g->tick_pending += k * C;
    gba_vcnt_skips += k;
    g->spin_skipped += (u64)k * n;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    g->brk = 1;                                              // 'left' is stale now
    return true;
}

// T62: VBlank wait by polling (ARM): ldrh rd,[rb,#4]; ands rx,rd,#1 (or tst rd,#1);
// beq/bne back to the ldrh, with rb = 0x04000000 (the ldrh reads DISPSTAT at 0x04000004).
// The ARM twin of spin_vblank. Spyro Fusion 02000514 (EWRAM, user mode): 64 % of its GBA
// instructions. The three words must be inside EWRAM or IWRAM (12-byte guard).
// Skip rule (as the v111 Thumb form): since the last pass at this address, 3 instructions ran,
// no memory write, and g->epoch grew by at most 1 (or spin_clean's rule: the same cycle
// count, no IRQ pending). The DISPSTAT read updates g->io_mask, not epoch; epoch grows on
// a timer counter read (io_read16), on irq_raise and on other events. Then every skipped
// pass costs the same; one real pass remains before the flag flips and before the next
// event (the loop overwrites rd, rx and the flags before anything can see them).
// Main RAM (.late9, before the cold pad; .coldtail is full): only ARM loops in RAM call it; NWRAM and the arena
// start stay where they were (NWS: __nwfree +1 KB, 59-gate est +0.84 %).
#if defined(ODSI_DEV) || !defined(ARM9)
u32 gba_spin_novbla;                    // A/B: ARM VBlank polling loops use the general skip only (old; DEV autorun XLNOVBLA, probe NOVBLASKIP)
#else
#define gba_spin_novbla 0               // release: no new variable (the BSS after it keeps its place)
#endif
// The last loop address whose code is not the form: spin_check calls again only for another
// loop (an ARM counting loop paid a far call + 3 code reads per pass; Prehistorik +3.45 %).
// In .late9 (data next to the code): no BSS variable moves.
#if defined(ARM9) && defined(__NDS__)
#define LATE9_DATA __attribute__((section(".late9.d")))
#define LATE9_FN __attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os")))
#else
#define LATE9_DATA
#define LATE9_FN __attribute__((noinline))   // host (Mach-O: no such sections)
#endif
#define late_nope g->h_late
                                             // T66: the last loop address that is neither late form (one far call per loop change)
LATE9_FN static bool spin_vblank_arm(gba_t *g, u32 npc, u64 max_instructions)
{
    if (gba_spin_novbla || gba_spin_noclean) return false;   // (old-rule A/B: the general skip only)
    const u32 *w = (npc >> 24) == 2 ? (const u32 *)&g->ewram[npc & 0x3FFFC] : (const u32 *)&g->iwram[npc & 0x7FFC];
    if ((npc >> 24) == 2 ? (npc & 0x3FFFF) > 0x40000 - 12 : (npc & 0x7FFF) > 0x8000 - 12) return false;   // three words inside the region
    u32 op = w[0], ts = w[1], br = w[2];
    if ((op & 0xFFF00FFF) != 0xE1D000B4 ||                   // LDRH rd, [rb, #4] (AL, pre-index, no writeback)
        ((ts & 0xFFF00FFF) != 0xE2100001 && (ts & 0xFFF0FFFF) != 0xE3100001) ||   // ANDS rx, rd, #1 / TST rd, #1
        (br != 0x0AFFFFFC && br != 0x1AFFFFFC)) {            // BEQ / BNE to the LDRH
        late_nope = npc;                                     // not the form: no more calls for this loop
        return false;
    }
    u32 rd = (op >> 12) & 15, rb = (op >> 16) & 15, rx = (ts >> 12) & 15;
    if (rd == rb || rd == 15 || rb == 15 || g->r[rb] != 0x04000000 || ((ts >> 16) & 15) != rd) return false;
    if ((ts & 0x0FF00000) == 0x02100000 && (rx == rb || rx == 15)) return false;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && spin_is(g, npc, 3, t_data(g, 0x04000000, 1, false, 1, npc), C) &&
               (g->epoch - g->spin_epoch <= 1 ||             // or spin_clean (written out: Thumb code)
                (C && npc == spin_cpc && C == spin_cC && !(IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF))) &&
               g->mem_writes == npc;
    if (one) { spin_cpc = npc; spin_cC = C; }
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->mem_writes = npc;   // T115: a write since the record makes it differ
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    if (!one || !C) return true;
    u32 (*volatile vd)(gba_t *, bool) = gba_vbl_dist;        // through a register: no new linker veneer (layout)
    u32 t_exit = vd(g, br == 0x0AFFFFFC);                    // BEQ: loops while the flag is 0
    u32 p = g->tick_pending, e = g->next_event;
    if (!t_exit || p + 1 >= t_exit || p + C >= e) return true;
    u32 k = ((t_exit < e ? t_exit : e) - 1 - p) / C;
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * 3 >= room) k = room > 6 ? (u32)((room - 1) / 3) - 1 : 0;
    if (!k) return true;
    W_TRACE(npc, k, C);
    g->cycles += (u64)k * C;
    g->instructions += (u64)k * 3;
    g->tick_pending += k * C;
    g->spin_skipped += (u64)k * 3;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    g->brk = 1;                                              // 'left' is stale now
    return true;
}

// T66: idle counter (Thumb, 6 instructions): ldr rd,[ra,#i]; adds rd,#1; str rd,[ra,#i];
// ldr rd,[rb,#j]; cmp rd,rc (or #imm); b<cond> back to the first ldr. The word at ra+i counts
// the passes (a CPU meter); the loop waits for the word at rb+j, which only an event (IRQ
// handler, DMA) can change. The general skip cannot take it (one write per pass). Magi Nation
// 0800036c: 12337 passes per frame, ~25 % of the DSi time (stub_ldf/stf[3]).
// Exact: the measured pass had no event in it (tick_pending grew by its own cycles C, epoch
// unchanged), took the same C as the pass before it (steady prefetch state), and no IRQ is
// pending. Skip k passes up to the next event (v139 rule: a clean pass of the same C after an event
// pass is enough; the next real pass meets the event): the word += k (one store,
// marked as a real store), cycles k*C, instructions 6k, writes k. rd and the flags hold the
// same values after every pass (the flag word does not change), so they stay as they are.
#if defined(ODSI_DEV) || !defined(ARM9)
u32 gba_spin_noidle;                    // A/B: idle counter loops use the general skip only (before T66; DEV autorun XLNOIDLE, probe NOIDLESKIP)
#else
#define gba_spin_noidle 0
#endif
// T92: known wait loop (wait_go below): address, refused address.
#define wait_nope g->h_nope
#define wait_pc gba_wait_pc
static u32 idle_pc LATE9_DATA = 1, idle_C LATE9_DATA, idle_tp LATE9_DATA, idle_ep LATE9_DATA;
static u64 idle_cyc LATE9_DATA, idle_ins LATE9_DATA;

// The idle detector has no valid history after a reset or a state load.
// An odd address cannot be the target of an aligned ARM or Thumb branch.
static u32 w2_nope[16] LATE9_DATA;                           // T148: heads that are not a wait loop (w2_learn)
LATE9_FN void gba_spin_late_reset(gba_t *g)
{
    g->tm_owed = 0;
    late_nope = idle_pc = wait_pc = wait_nope[0] = wait_nope[1] = 1;
    for (int i = 0; i < 16; i++) w2_nope[i] = 1;
    idle_C = 0;
}

static void wait_idle_set(gba_t *g, u32 head, const u16a *w, u32 C);
LATE9_FN static bool spin_idlecnt(gba_t *g, u32 npc, u64 max_instructions, const u16a *sop)
{
    if (gba_spin_noidle) return false;
    u32 o0 = sop[0], o1 = sop[1], o2 = sop[2], o3 = sop[3], o4 = sop[4], o5 = sop[5];
    u32 rd = o0 & 7, ra = (o0 >> 3) & 7, rb = (o3 >> 3) & 7, rc = (o4 >> 3) & 7;
    if ((o0 & 0xF800) != 0x6800 || o1 != (0x3001 | rd << 8) || o2 != (o0 & ~0x0800u) ||   // LDR; ADDS rd,#1; STR (same address)
        (o3 & 0xF807) != (0x6800 | rd) ||                                                 // LDR rd, [rb, #j]
        ((o4 & 0xFFC7) != (0x4280 | rd) && (o4 & 0xFF00) != (0x2800 | rd << 8)) ||         // CMP rd, rc / CMP rd, #imm
        (o5 & 0xF0FF) != 0xD0F9 || (o5 & 0x0F00) >= 0x0E00 ||                              // B<cond> to the first LDR
        rd == ra || rd == rb || ((o4 & 0xFF00) == 0x4200 && rc == rd)) {
        late_nope = npc;
        return false;
    }
    u32 A = g->r[ra] + ((o0 >> 6) & 31) * 4, F = g->r[rb] + ((o3 >> 6) & 31) * 4;
    u32 mA = (A >> 24) == 2 ? 0x3FFFF : 0x7FFF;
    if ((A >> 24) - 2 > 1 || (F >> 24) - 2 > 1 || ((A | F) & 3) || ((A >> 24) == (F >> 24) && !((A ^ F) & mA)))
        return true;                                         // the form, but not two plain RAM words: run it
    // A counter store must not change any instruction we are about to skip.
    // Include a word starting two bytes before the first Thumb halfword.
    // spin_code already checked that the 12-byte loop stays in one bank.
    if ((A >> 24) == (npc >> 24)) {
        u32 a = A & mA, pc = npc & mA;
        if (a < pc + 12 && pc < a + 4) return true;
    }
    u32 C = (u32)(g->cycles - idle_cyc), tp = g->tick_pending;
    bool clean = idle_pc == npc && spin_is(g, npc, 6, t_data(g, A, 1, true, 1, npc) + t_data(g, A, 1, true, 0, npc) + t_data(g, F, 1, true, 1, npc), C) && g->epoch == idle_ep && tp - idle_tp == C && C;
    bool one = clean && C == idle_C && !(IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
    if (idle_pc != npc) idle_C = 0;
    else if (clean) idle_C = C;                              // the last clean pass of this loop (an event pass does not reset it: v139 rule)
    idle_pc = npc; idle_cyc = g->cycles; idle_ins = g->instructions; idle_tp = tp; idle_ep = g->epoch;
    if (one && (npc >> 24) - 8 <= 4) wait_idle_set(g, npc, sop, C);   // T236: from now on wait_go skips it, across the events
    if (!one || tp + C >= g->next_event) return true;
    u32 k = (g->next_event - 1 - tp) / C;                    // up to the event: pass k ends before it (the next real pass meets it)
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * 6 >= room) k = room > 12 ? (u32)((room - 1) / 6) - 1 : 0;
    if (!k) return true;
    W_TRACE(npc, k, C);
    u8 *m = (A >> 24) == 2 ? g->ewram : g->iwram;
    *(u32a *)&m[A & mA] += k;
    gba_rmark(A);
    g->mem_writes += k;
    g->cycles += (u64)k * C;
    g->instructions += (u64)k * 6;
    g->tick_pending += k * C;
    g->spin_skipped += (u64)k * 6;
    idle_cyc = g->cycles; idle_ins = g->instructions; idle_tp = g->tick_pending;
    g->brk = 1;                                              // 'left' is stale now
    return true;
}

// T66: one far call for both late forms (spin_check pays one compare: its NWRAM code does not grow)
LATE9_FN static bool spin_late(gba_t *g, u32 npc, u64 max_instructions, const u16a *sop)
{
    if (!(g->cpsr & F_T)) {
        if ((npc >> 24) - 2 <= 1) return spin_vblank_arm(g, npc, max_instructions);   // T62: ARM in RAM
    } else if (sop && (sop[1] & 0xF8FF) == 0x3001) return spin_idlecnt(g, npc, max_instructions, sop);
    late_nope = npc;
    return false;
}

// Spin-loop skip (called on a short backward branch). A loop that came back
// to the same target with the same registers and flags, no write and no
// event in between, repeats identically until the next event: add whole
// iterations (cycles + instructions) up to just before it. Identical state.
#ifdef GBA_IORHIST
u32 gba_sck_pc[64], gba_sck_n[64], gba_sck_on;  // Mac probe: spin_check calls per loop address
u32 gba_svb[8];                         // Mac probe: spin_vblank outcomes
#endif
u32 gba_spin_io8;                       // A/B SPINIO8: an I/O poll whose registers changed (a new VCOUNT value) keeps the old snapshot up to 8 passes (before v125)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_io8 0
#endif
u32 gba_spin_old8;                      // A/B: a mismatch keeps the old snapshot up to 8 passes also when only memory changed (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_spin_old8 0
#endif
// T74 D1: x / C for the general skip by a reciprocal of the loop period. m = ceil(2^32 / C),
// e = m * C - 2^32 (0 <= e < C). (x * m) >> 32 = floor(x / C + x * e / (C * 2^32)); the
// added part is below 1 / C when x * e < 2^32, and frac(x / C) <= (C - 1) / C, so then the
// result is exact. Otherwise the plain division. C changes rarely (one loop at a time).
static u32 sd_C GBA_DTCMB, sd_m GBA_DTCMB, sd_e GBA_DTCMB;
static inline __attribute__((always_inline)) u32 spin_div(u32 x, u32 C)
{
    if (C != sd_C) { sd_C = C; sd_m = C > 1 ? 0xFFFFFFFFu / C + 1 : 0; sd_e = sd_m * C; }
    if (C == 1) return x;
    if (!(((u64)x * sd_e) >> 32)) return (u32)(((u64)x * sd_m) >> 32);
    return x / C;
}
GBA_NWS(spin_check) GBA_WARM static void spin_check(gba_t *g, u32 npc, u64 max_instructions)
{
#ifdef GBA_IORHIST
    if (gba_sck_on) for (int i = 0; i < 64; i++) if (gba_sck_pc[i] == npc || !gba_sck_n[i]) { gba_sck_pc[i] = npc; gba_sck_n[i]++; break; }
#endif
    if (npc == wait_pc) {                                    // T92: known wait loop: the outer pass (wait_go) skips
        g->spin_pc = npc;
        g->spin_epoch = g->epoch - 1;                        // no snapshot
        g->brk = 1;
        return;
    }
    gba_fold(g);
    const u16a *sop = spin_code(g, npc);
    // T74 D1: one exact pre-test for the special forms. sop != NULL means Thumb in plain memory.
    // spin_timer, spin_vblank and spin_vcount all need LDRH rd, [rb, #i] first, with rb + i =
    // a timer counter, DISPSTAT or VCOUNT (and return false with no state change otherwise);
    // spin_late's Thumb form (spin_idlecnt) needs ADDS rd, #1 second. A loop with neither
    // (RAM flag waits: DKC2, Prehistorik, MMZ, Chessmaster) goes to the general skip at once.
    bool forms = true;
    if (sop) {
        u32 op = sop[0], a = g->r[(op >> 3) & 7] + ((op >> 6) & 31) * 2;
        forms = ((op & 0xF800) == 0x8800 && ((a & ~0xCu) == 0x04000100 || a == 0x04000004 || a == 0x04000006)) ||
                (sop[1] & 0xF8FF) == 0x3001;
    }
    if (!forms) late_nope = npc;                             // what spin_late does for a Thumb loop of neither form
    if (forms) {
        // T93: spin_timer is in main RAM: call it only for its own form (a timer counter), or when the code is not readable here
        if ((!sop || (sop[0] & 0xF800) == 0x8800) && ((g->r[(sop ? sop[0] >> 3 : 0) & 7] + (sop ? ((sop[0] >> 6) & 31) * 2 : 0)) & ~0xCu) == 0x04000100 &&
            spin_timer(g, npc, max_instructions, sop)) return;
        if (spin_vblank(g, npc, max_instructions, sop)) return;
        if (spin_vcount(g, npc, max_instructions, sop)) return;
        if (npc != late_nope && spin_late(g, npc, max_instructions, sop)) return;   // T62 ARM VBlank wait, T66 Thumb idle counter (main RAM)
    }
    bool regs = npc == g->spin_pc && cpsr_full(g) == g->spin_cpsr;
    for (int i = 0; i < 15 && regs; i++)
        regs = g->r[i] == g->spin_r[i];
    bool same = regs && g->epoch == g->spin_epoch && g->mem_writes == npc;
    if (same) {
        u32 C = (u32)(g->cycles - g->spin_cycles), n = (u32)(g->instructions - g->spin_ins);
        // A loop that reads I/O can see line/timer changes: stop
        // at the next one. A loop without I/O reads can only be
        // woken by an event (IRQ, DMA, frame): skip to it.
        u32 lim = g->next_event;
        u32 obs = 0xFFFFFFFFu;
        if (g->io_reads != g->spin_ioreads) {
            // What the loop read decides what it can see change.
            u32 m = g->io_mask;
            if (m & 4) obs = gba_obs_dist(g);            // other I/O: all changes
            else if (m & 1) obs = gba_line_dist(g, true); // DISPSTAT: HBlank + line
            else if (m & 2) obs = gba_line_dist(g, false);// VCOUNT only: line ends
        }
        if (obs < lim) lim = obs;
        if (g->tick_pending >= obs) {
            // An observable change is due (no event there now):
            // make it real; detection starts again after it.
            g->in_loop_sync = 1;
            gba_sync(g);
            g->in_loop_sync = 0;
        } else if (C && n && g->tick_pending < lim) {
            u32 k = spin_div(lim - g->tick_pending - 1, C);
            u64 room = max_instructions - g->instructions;
            if ((u64)k * n >= room) k = room > n ? (u32)((room - 1) / n) : 0;
            if (k) {
                W_TRACE(npc, k, C);
                g->cycles += (u64)k * C;
                g->instructions += (u64)k * n;
                g->tick_pending += k * C;
                g->spin_skipped += (u64)k * n;
                g->brk = 1;             // 'left' is stale now
            }
        }
    }
    // No match: keep the older snapshot (a loop that repeats with a period of
    // m passes still matches it, and skipping whole periods is exact). New
    // snapshot for a new loop or every 8th miss. Saves the 15-register copy
    // on most passes of counted loops.
    // The same registers and flags but other memory/I/O state (an event or
    // DMA came between the passes, e.g. a sound FIFO refill): a new
    // snapshot now, so the next pass can skip again (was: up to 8 more
    // passes; Golden Sun 2: 632 checks per frame in its VBlank wait).
    // v125: other registers after I/O reads (a VCOUNT poll at a new line): the
    // old snapshot cannot match again; a new one now (was: up to 8 more
    // interpreted passes with an I/O break each, per line: MK Deadly Alliance,
    // Tang Tang VBlank waits).
    if (!same && !regs && npc == g->spin_pc && ++g->spin_miss < 8 && !gba_spin_old8 &&
        (gba_spin_io8 || g->io_reads == g->spin_ioreads))
        return;
    g->spin_miss = 0;
    g->spin_pc = npc;
    g->spin_epoch = g->epoch;
    g->mem_writes = npc;   // T115: a write since the record makes it differ
    g->spin_ioreads = g->io_reads;
    g->io_mask = 0;
    g->spin_cpsr = cpsr_full(g);
    for (int i = 0; i < 15; i++)
        g->spin_r[i] = g->r[i];
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
}

// Event sync after an instruction (outside the instruction: DMA cycles of
// this sync are not ticked, as before).
#if !defined(ARM9) || defined(ODSI_DEV)
#define PROF_ON 1                       // T100: release: no timer reads per event (1 % on the DSi, for one log line)
#define PROF_T0 u32 t0 = g->prof_ticks ? g->prof_ticks() : 0
#else
#define PROF_T0
#endif
GBA_HOT static void loop_sync(gba_t *g)
{
    PROF_T0;
    g->in_loop_sync = 1;
    gba_sync(g);
    g->in_loop_sync = 0;
#ifdef PROF_ON
    if (g->prof_ticks) { g->prof_sync += g->prof_ticks() - t0; g->prof_events++; }
#endif
}

// Threaded tail for Thumb handlers that continue at pc + 2 (no backward
// branch, so no spin check): count, event test, break/budget test, window
// fetch and dispatch without the shared tail. Rare cases take the full path.
// bud = cycles left to the next event (next_event - tick_pending -
// ins_pending), kept in a register: reloaded at thumb_head (after branches,
// syncs, fetch-window misses); GBA_CYC in Thumb handlers subtracts too.
// Anything else that moves the timing (I/O access: gba_sync) sets g->brk.
// One shared sequential tail (thumb_seq): the fetch timing is inlined once
// (a copy per handler did not fit ITCM; a call per instruction was slow).
#define THUMB_NEXT_SEQ() goto thumb_seq

// Inner loops (Thumb / ARM) as separate functions: each gets its own
// register allocation (measured: one big function spills more).
typedef struct {
    u32 pc, left, valid_block;
    fwin_t fw;
    u64 max_instructions;
    bool trace, jit;
} rstate_t;

// T92: known wait loop. A Thumb loop in ROM, straight code with one taken branch at its end, that
// only reads RAM words, and that reads no register or flag before it writes it if it writes it
// at all: one pass from any state with the same input registers (in: read, never written) gives
// the same output registers and flags, as long as the RAM words hold the same values. Each pass:
// n instructions, C cycles (the timing model has no state). Until an event changes a word the
// loop goes on. The general skip measured such a loop again after each event (2-3 interpreted
// passes, 2-3 checks, 2 outer passes; 240 events per frame: 15-25 % of the time in games that
// wait for a RAM flag). Here one pass is run instruction by instruction and analysed; after that
// an event costs one compare of the words, a change of a word costs one real pass.
// gba_run calls this at its top (limits, halt and IRQ just tested, no IRQ to take) with pc = the
// head. Exact: an event is processed at the first taken branch at or after its time: after
// ceil(d / C) passes.
#if defined(ARM9) && defined(__NDS__)
// In spin_check's NWRAM slot (spin_timer went to .late9 for it): 240 calls per frame in wait games.
#define WAIT_FN __attribute__((noinline, long_call, section(".nwram.text.spin_check"), target("thumb"), optimize("Os")))
#else
#define WAIT_FN __attribute__((noinline))
#endif
static struct {
    u32 C, n, t_ep, in, out, nl, nzcv, keep, stale, path;
    struct { const u32 *p; u32 m, v; } l[4];
    u32 vr, vk, vc, vt, vx, vok;                             // T110 (path 3): VCOUNT's register, cmp #vk, b<vc>; cycles before the read; the exit line end (absolute), known
    u32 r[15];                                               // in: values at the head; out: values after a pass
} wt GBA_DTCMB;
static void run_thumb(gba_t *g, rstate_t *st);

// T94: the VCOUNT wait (spin_vcount's form: ldrh rd, [rb, #i]; cmp rd, #k; b<cond> to the ldrh). The
// value read is a function of the time: line = (time since the last sync + line_cycle) / 1232. The
// loop goes on until the first line end whose VCOUNT stops it (gba_vcnt_dist, kept as an absolute
// time). Pass j reads at p + j * C (the ldrh is the first instruction). An event costs this
// call only; the last pass and the exit run normally.
LATE9_FN static bool wait_vc_learn(gba_t *g, u32 head, const u16a *w)
{
    u32 op = w[0], rd = op & 7, rb = (op >> 3) & 7, c = (w[2] >> 8) & 15;
    if ((op & 0xF800) != 0x8800 || rd == rb || (w[1] & 0xFF00) != (0x2800 | rd << 8) || (w[2] & 0xF0FF) != 0xD0FC ||
        c == 6 || c == 7 || c >= 0xE || g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000006) return false;
    wait_pc = 1;
    if (spin_cpc == head && spin_cC) {                       // spin_vcount measured a clean pass
        wt.C = spin_cC; wt.n = 3; wt.t_ep = g->t_epoch; wt.path = 2;
        wt.in = 1u << rb; wt.out = rd; wt.keep = w[1] & 0xFF; wt.nl = c; wt.stale = 0;
        for (int i = 0; i < 8; i++) wt.r[i] = g->r[i];
        wait_pc = head;
    }
    return true;
}

WAIT_FN static bool wait_vc(gba_t *g, u32 pc, u64 room)
{
    u32 (*volatile vd)(gba_t *, u32, u32) = gba_vcnt_dist;   // through a register: no new veneer
    u32 p = g->tick_pending, e = g->next_event, C = wt.C, base = (u32)g->cycles - p;   // base: time of the last sync
    u32 X = wt.nzcv - base;                                  // to the exit line end
    if (!wt.stale || X - 1 >= 228u * 1232u) {                // none, or it has passed
        X = vd(g, wt.keep, wt.nl);
        if (!X) return false;                                // it stops at the current value
        wt.stale = X != 0xFFFFFFFFu;
        wt.nzcv = base + X;
    }
    u32 k = p < e ? spin_div(e - p - 1, C) + 1 : 1;          // passes up to the one that meets the event
    bool ev = true;
    if (p >= X) return false;
    if (p + (k - 1) * C >= X) { k = spin_div(X - p - 1, C) + 1; ev = false; }   // passes that read before the exit line
    if ((u64)k * 3 + 64 >= room) return false;
    W_TRACE(pc, k, C);
    u32 lc = g->line_cycle + p + (k - 1) * C, v = g->vcount;   // the last pass's read
    while (lc >= 16 * 1232) { lc -= 16 * 1232; v += 16; }
    while (lc >= 1232) { lc -= 1232; v++; }
    if (v >= 228) v -= 228;
    g->r[wt.out] = v;
    g->nzcv = (g->nzcv & 0x0FFFFFFF) | (v < wt.keep ? F_N : F_C) | (v == wt.keep ? F_Z : 0);
    g->cycles += k * C;
    g->instructions += k * 3;
    g->tick_pending = p + k * C;
    g->spin_skipped += k * 3;
    if (!ev) return true;                                    // the next pass stops the loop
    void (*volatile ls)(gba_t *) = loop_sync;
    ls(g);
    return true;
}

// T110: a wait loop that tests RAM words first and VCOUNT last (ldrh rd = VCOUNT; cmp rd, #k; b<cond> head; Megaman Zero 2 / 3
// 08000652: 285 real passes per frame). With the same RAM words each pass is straight code: C cycles, VCOUNT read vt cycles after
// its start. Skipped: the passes whose read comes before the next event and before the line end that stops the loop; the next
// pass runs normally (its read processes the event, as before).
#if defined(ARM9) && defined(__NDS__)
__attribute__((noinline, long_call, section(".nwtail3"), target("thumb"), optimize("Os")))
#else
__attribute__((noinline))
#endif
static bool wait_vm(gba_t *g, u32 *ppc, u64 max_instructions, u64 room)
{
    u32 (*volatile vd)(gba_t *, u32, u32) = gba_vcnt_dist;
    u32 p = g->tick_pending, lim = g->next_event, C = wt.C, base = (u32)g->cycles - p, X = wt.vx - base, k = 0;
    if (!wt.vok || X - 1 >= 228u * 1232u) {
        X = vd(g, wt.vk, wt.vc);
        wt.vok = X && X != 0xFFFFFFFFu;
        wt.vx = base + X;
    }
    if (X < lim) lim = X;
    if (p + wt.vt < lim) k = spin_div(lim - p - wt.vt - 1, C) + 1;
    if ((u64)k * wt.n + 64 >= room) return false;
    if (!k) {
        void (*volatile rt)(gba_t *, rstate_t *) = run_thumb;
        fwin_t fw = { NULL, 0, 0, 0 };
        rstate_t st = { *ppc, wt.n, *ppc, fw, max_instructions, true, false };
        g->brk = 0;
        rt(g, &st);
        gba_fold(g);
        *ppc = st.pc;
        return true;
    }
    W_TRACE(*ppc, k, C);
    for (u32 i = 0, m = wt.out; m; i++, m >>= 1) if (m & 1) g->r[i] = wt.r[i];
    u32 lc = g->line_cycle + p + (k - 1) * C + wt.vt, v = g->vcount;   // the last pass's read
    while (lc >= 16 * 1232) { lc -= 16 * 1232; v += 16; }
    while (lc >= 1232) { lc -= 1232; v++; }
    if (v >= 228) v -= 228;
    g->r[wt.vr] = v;
    g->nzcv = (g->nzcv & 0x0FFFFFFF) | (v < wt.vk ? F_N : F_C) | (v == wt.vk ? F_Z : 0);
    g->cycles += k * C;
    g->instructions += k * wt.n;
    g->tick_pending = p + k * C;
    g->spin_skipped += k * wt.n;
    if (g->tick_pending >= g->next_event) {                  // the last pass's branch meets the event
        void (*volatile ls)(gba_t *) = loop_sync;
        ls(g);
    }
    return true;
}

static void run_arm(gba_t *g, rstate_t *st);
// T148: wait loops in general (wait_go's path 4). wait_learn knows Thumb loops in ROM that test RAM words, and one VCOUNT form.
// The library (src/tools/tas/waits.py) has many more: ARM code, code in RAM, VCOUNT or DISPSTAT with a mask, a byte read, VCOUNT
// first and a RAM flag after it. Here the loop is decoded (no instruction runs): straight code, 2-10 instructions, the last one a
// branch to the head, inner branches only as exits; loads only from fixed addresses: RAM words and at most one VCOUNT / DISPSTAT
// read; no register is read before the pass writes it (else it is a counter). So a pass is a pure function of the registers it
// only reads, the RAM words (they change only at events) and the line. w2_eval computes it: "goes on" and the register results.
// A pass costs w2.C cycles (the timing has no state), its I/O read comes w2.vt cycles after its start. Skipped: all passes whose
// read comes before the next event and before the line end that stops the loop (as wait_vm); without an I/O read: up to the pass
// whose taken branch meets the event (as wait_go).
enum { W2_RAM, W2_IO, W2_MOV, W2_MVN, W2_AND, W2_EOR, W2_ORR, W2_BIC, W2_ADD, W2_SUB, W2_LSL, W2_LSR, W2_ASR, W2_EXIT, W2_STAY, W2_LOOP, W2_IF, W2_S = 0x20, W2_CI = 0x40 };
typedef struct { u8 k, d, n, m; u32 i; } w2op_t;             // d 15: no result; m 15: the operand is i; loads: n = shift, i = mask, m = word
static struct {
    u32 C, vt, n, in, out, thumb, io, stat, X, ok, nl, nc, mid, ad, alt;     // alt: T193: another branch to the head: two forms
            // ad: registers that give an address (or chose the way): a new value = learn again
    struct { const u32 *p; u32 v; } l[4];
    const u16 *cp;
    u16 code[20];                                            // loops in RAM: the code they were decoded from
    u32 r[15];
    struct { const u32 *p; u32 v; } k[2]; u32 nk;            // T166: address constants in RAM (literals of code in RAM): changed = learn again
    w2op_t op[12];
} w2 GBA_NWB;

GBA_NWT4 static bool w2_eval(u32 *r, u32 *fp, u32 io)
{
    u32 f = *fp;
    for (const w2op_t *o = w2.op;; o++) {
        u32 b = o->m < 15 ? r[o->m] : o->i, a = r[o->n], v;
        switch (o->k & 31) {
        case W2_RAM: v = (*w2.l[o->m].p >> o->n) & o->i; break;
        case W2_IO: v = (io >> o->n) & o->i; break;
        case W2_MOV: v = b; break;
        case W2_MVN: v = ~b; break;
        case W2_AND: v = a & b; break;
        case W2_EOR: v = a ^ b; break;
        case W2_ORR: v = a | b; break;
        case W2_BIC: v = a & ~b; break;
        case W2_ADD: v = a + b;
            if (o->k & W2_S) f = (f & ~(F_C | F_V)) | (v < a ? F_C : 0) | ((~(a ^ b) & (a ^ v)) >> 31 ? F_V : 0);
            break;
        case W2_SUB: v = a - b;
            if (o->k & W2_S) f = (f & ~(F_C | F_V)) | (a >= b ? F_C : 0) | (((a ^ b) & (a ^ v)) >> 31 ? F_V : 0);
            break;
        case W2_LSL: v = a << o->i; f = (f & ~F_C) | ((a >> (32 - o->i)) & 1 ? F_C : 0); break;       // 1..31
        case W2_LSR: v = a >> o->i; f = (f & ~F_C) | ((a >> (o->i - 1)) & 1 ? F_C : 0); break;
        case W2_ASR: v = (u32)((s32)a >> o->i); f = (f & ~F_C) | ((a >> (o->i - 1)) & 1 ? F_C : 0); break;
        case W2_EXIT: if (cond_ok(f, o->d)) return false; continue;
        case W2_STAY: if (!cond_ok(f, o->d)) return false; continue;
        case W2_IF: if (!cond_ok(f, o->d)) o++; continue;                                            // T166: ARM: a conditional MOV, ADD, ..
        default: *fp = f; return cond_ok(f, o->d);
        }
        if (o->k & W2_CI) f = (f & ~F_C) | (o->i >> 31 ? F_C : 0);       // ARM logic, turned constant
        if (o->k & W2_S) f = (f & ~(F_N | F_Z)) | (v & F_N) | (v ? 0 : F_Z);
        if (o->d < 15) r[o->d] = v;
    }
}

LATE9_FN static bool w2_learn(gba_t *g, u32 head)
{
    u32 slot = (head >> 1) & 15, rg = head >> 24;
    bool t = g->cpsr & F_T, soft, lng = true;
    if (w2_nope[slot] == head) return false;
    wait_pc = 1;
    const u8 *cp = 0;                                        // the code: one plain piece; 0: no such piece, "soft" has no value yet (T367)
    u32 len = t ? 20 : 40;
    if (rg == 2 && (head & 0x3FFFF) + len <= 0x40000) cp = &g->ewram[head & 0x3FFFF];
    else if (rg == 3 && (head & 0x7FFF) + len <= 0x8000) cp = &g->iwram[head & 0x7FFF];
    else if (rg - 8 <= 4) {
        u32 o = head & 0x01FFFFFF;
        if (o + len > g->rom_size) goto nope;
        if (g->rom) cp = g->rom + o;
        else {
            if ((o & 0xFFFF) + len > 0x10000) goto nope;
            const u8 *pg = g->rom_pages[o >> 16];
            if (!pg) return false;
            cp = pg + (o & 0xFFFF);
        }
    } else goto nope;
restart:
    soft = false;
    u32 rdm = 0, wrm = 0, kn = 0, fl = 0, n = 0, no = 0, pc = head, data = 0, fe = t_fetch(g, head, !t), cv[16], cpy = 0; u8 src[16];   // cpy: known as a copy of register src[]   // kn: written registers with a known constant (cv)
    memset(&w2, 0, offsetof(__typeof__(w2), op));
    for (bool end = false; !end; n++, pc += t ? 2 : 4) {
        if (n == 10 || no >= 11 || pc - head >= len) goto nope;
        w2op_t *o = &w2.op[no++];
        u32 op = t ? *(const u16 *)(const void *)(cp + (pc - head)) : *(const u32a *)(const void *)(cp + (pc - head));
        u32 k = 99, d = 15, rn = 16, m = 15, im = 0, sz = 0, a = 0, s = 0, tgt = 1, cond = 14;   // rn 16: not read
        if (t) {
            u32 r0 = op & 7, r3 = (op >> 3) & 7, r8 = (op >> 8) & 7, i5 = (op >> 6) & 31;
            s = W2_S;
            if (op < 0x1800) {
                k = i5 ? W2_LSL + (op >> 11) : op < 0x800 ? W2_MOV : 99; d = r0; im = i5;
                if (k == W2_MOV) m = r3; else rn = r3;
            } else if (op < 0x2000) { k = op & 0x200 ? W2_SUB : W2_ADD; d = r0; rn = r3; if (op & 0x400) im = i5 & 7; else m = i5 & 7; }
            else if (op < 0x4000) {
                u32 q = (op >> 11) & 3;
                im = op & 0xFF; k = q == 0 ? W2_MOV : q == 2 ? W2_ADD : W2_SUB; if (q) rn = r8; if (q != 1) d = r8;
            } else if (op < 0x4400) {
                m = r3; rn = d = r0;
                switch ((op >> 6) & 15) {
                case 0: k = W2_AND; break; case 1: k = W2_EOR; break; case 8: k = W2_AND; d = 15; break; case 10: k = W2_SUB; d = 15; break; case 11: k = W2_ADD; d = 15; break;
                case 12: k = W2_ORR; break; case 14: k = W2_BIC; break; case 15: k = W2_MVN; rn = 16; break;
                }
            } else if ((op & 0xFF00) == 0x4500) { k = W2_SUB; d = 15; m = (op >> 3) & 15; rn = r0 | ((op >> 4) & 8); if (m == 15 || rn == 15) k = 99; }   // T166: CMP, high registers
            else if ((op & 0xFF00) == 0x4600) { k = W2_MOV; s = 0; m = (op >> 3) & 15; d = r0 | ((op >> 4) & 8); if (m == 15 || d == 15) k = 99; }
            else if ((op & 0xF800) == 0x4800) { sz = 4; a = ((pc + 4) & ~3u) + (op & 0xFF) * 4; d = r8; }
            else if ((op & 0xE800) == 0x6800) { sz = op & 0x1000 ? 1 : 4; rn = r3; d = r0; im = i5 * sz; }
            else if ((op & 0xF800) == 0x8800) { sz = 2; rn = r3; d = r0; im = i5 * 2; }
            else if ((op & 0xF800) == 0x9800) { sz = 4; rn = 13; d = r8; im = (op & 0xFF) * 4; }
            else if ((op >> 12) == 0xD && (cond = (op >> 8) & 15) < 14) tgt = pc + 4 + 2 * (s32)(s8)(op & 0xFF);
            else if ((op >> 11) == 0x1C) { cond = 14; tgt = pc + 4 + (u32)((s32)(op << 21) >> 20); }
        } else {
            u32 hi = (op >> 25) & 7, q = (op >> 21) & 15;
            cond = op >> 28;
            d = (op >> 12) & 15; rn = (op >> 16) & 15;
            if (hi == 5 && !(op & (1u << 24)) && cond < 15) { tgt = pc + 8 + (u32)((s32)(op << 8) >> 6); d = 15; rn = 16; }
            else if (cond != 14 && (cond == 15 || (op & 0x0C100000))) goto nope;     // T166: conditional data processing without flags: W2_IF
            else if ((op & 0x0F300000) == 0x05100000) { sz = op & (1u << 22) ? 1 : 4; im = op & 0xFFF; }
            else if ((op & 0x0F7000F0) == 0x015000B0) { sz = 2; im = ((op >> 4) & 0xF0) | (op & 15); }
            else if (hi == 1 || (hi == 0 && !(op & 0xFF0))) {
                s = op & (1u << 20) ? W2_S : 0;
                if (hi) { u32 ro = (op >> 7) & 30; im = op & 0xFF; if (ro) { im = im >> ro | im << (32 - ro); if (s && (q < 2 || q == 8 || q == 9 || q >= 12)) s |= W2_CI; } }
                else if ((m = op & 15) == 15) goto nope;
                if ((q & 12) == 8 && !s) goto nope;           // MRS / MSR / BX
                if (d == 15 && (q & 12) != 8) goto nope;
                switch (q) {
                case 0: k = W2_AND; break; case 1: k = W2_EOR; break; case 2: k = W2_SUB; break; case 4: k = W2_ADD; break;
                case 8: k = W2_AND; d = 15; break; case 9: k = W2_EOR; d = 15; break; case 10: k = W2_SUB; d = 15; break; case 11: k = W2_ADD; d = 15; break; case 12: k = W2_ORR; break;
                case 13: k = W2_MOV; rn = 16; break; case 14: k = W2_BIC; break; case 15: k = W2_MVN; rn = 16; break;
                }
                if (rn == 15) goto nope;
            }
            if (sz) {
                if (d == 15 || cond != 14) goto nope;
                if (!(op & (1u << 23))) im = 0u - im;
                if (rn == 15) { a = pc + 8 + im; rn = 16; }
            }
        }
        if (tgt != 1) {                                      // b<cond>: its flags must come from this pass
            if (cond != 14 && (!(fl & 1) || (cond != 0 && cond != 1 && cond != 4 && cond != 5 && fl != 7))) goto nope;
            end = tgt == head;
            if (!end && tgt > head && tgt <= pc) goto nope;   // an inner loop
            *o = (w2op_t){ W2_LOOP, (u8)cond, 0, 15, 0 };
            // T193: a conditional branch to the head that is not taken with the values of now: the loop can go on behind it (Megaman Zero 4: two
            // bytes in RAM, then VCOUNT, both branch to the head: 250 real passes per frame). Nothing there: learned up to the branch, as before.
            if (end && cond != 14 && !w2.io && !w2.mid && lng) {
                u32 r[16], f = g->nzcv;
                for (int i = 0; i < 15; i++) r[i] = g->r[i];
                if (!w2_eval(r, &f, 0)) { end = false; soft = true; w2.ad = 0xFFFF; o->k = W2_EXIT; continue; }
                if (t) for (u32 q = pc + 2 - head; q < len; q += 2) {   // taken now: a second branch to the head behind it?
                    u32 x = *(const u16 *)(const void *)(cp + q);
                    if ((x >> 12) == 0xD && ((x >> 8) & 15) < 14 && head + q + 4 + 2 * (s32)(s8)(x & 0xFF) == head) w2.alt = 1;
                }
            }
            if (end) { if (soft) w2.alt = 1; continue; }
            // T159: b<cond> forward to a 'b head' (compilers without optimization: Sports Illustrated Baseball waits for line 160
            // this way): the two branches together are the end of the loop
            if (t && cond != 14 && tgt > pc && rg >= 8 && ((tgt ^ head) >> 16) == 0 && (tgt & 0x01FFFFFF) + 2 <= g->rom_size) {
                u32 q = *(const u16 *)(const void *)(cp + (tgt - head));
                if ((q >> 11) == 0x1C && tgt + 4 + (u32)((s32)(q << 21) >> 20) == head) {
                    data += t_branch(g, tgt, t);
                    n++;
                    w2.mid = 1;
                    end = true;
                    continue;
                }
            }
            w2.ad = 0xFFFF;                                  // the way through the loop was taken with the values of now
            if (cond != 14) {
                bool tk = false;
                if (!w2.io) {                                // which way with the values of now?
                    u32 r[16], f = g->nzcv;
                    for (int i = 0; i < 15; i++) r[i] = g->r[i];
                    tk = w2_eval(r, &f, 0);
                }
                o->k = tk ? W2_STAY : W2_EXIT;
                if (!tk) continue;
            } else no--;
            if (tgt < pc || w2.io) goto nope;                // a branch inside the loop: also an event point
            w2.mid = 1;
            data += t_branch(g, tgt, t);
            pc = tgt - (t ? 2 : 4);
            continue;
        }
        if (sz) {
            if (rn < 15) {
                if (!(wrm >> rn & 1)) a = g->r[rn] + im;
                else if (kn >> rn & 1) { a = cv[rn] + im; if (cpy >> rn & 1) w2.ad |= 1u << src[rn]; }     // T166: a copy of a register: that one gives the address
                else goto nope;                              // the address comes from a loaded value
                if (!(wrm >> rn & 1)) { rdm |= 1u << rn; w2.ad |= 1u << rn; }
            }
            if (a & (sz - 1)) goto nope;
            u32 ar = a >> 24, mask = sz == 4 ? 0xFFFFFFFFu : sz == 2 ? 0xFFFF : 0xFF;
            kn &= ~(1u << d);
            if ((ar == 2 || ar == 3) && rn == 16 && sz == 4 && rg < 8) {           // T166: a literal of code in RAM: constant while w2.k has the same value
                if (w2.nk == 2) goto nope;
                const u32 *p = ar == 2 ? (const u32 *)(const void *)&g->ewram[a & 0x3FFFC] : (const u32 *)(const void *)&g->iwram[a & 0x7FFC];
                w2.k[w2.nk].p = p; w2.k[w2.nk++].v = *p;
                *o = (w2op_t){ W2_MOV, (u8)d, 0, 15, *p };
                kn |= 1u << d; cv[d] = *p; cpy &= ~(1u << d);
            } else if (ar == 2 || ar == 3) {
                if (w2.nl == 4) goto nope;
                w2.l[w2.nl].p = ar == 2 ? (const u32 *)(const void *)&g->ewram[a & 0x3FFFC] : (const u32 *)(const void *)&g->iwram[a & 0x7FFC];
                *o = (w2op_t){ W2_RAM, (u8)d, (u8)(8 * (a & 3)), (u8)w2.nl++, mask };
            } else if ((a & ~1u) == 0x04000006 || (a & ~1u) == 0x04000004) {
                if (sz == 4 || w2.io) goto nope;
                w2.io = a & 2 ? 1 : 2;
                w2.vt = n * fe + data;
                *o = (w2op_t){ W2_IO, (u8)d, (u8)(8 * (a & 1)), 15, mask };
            } else if (rn == 16 && ar - 8 <= 4 && sz == 4 && rg - 8 <= 4) {         // a literal in ROM
                u32 v = rd32(g, pc, a);
                *o = (w2op_t){ W2_MOV, (u8)d, 0, 15, v };
                kn |= 1u << d; cv[d] = v;
            } else goto nope;
            data += t_data(g, a, 1, sz == 4, 1, pc);
            wrm |= 1u << d;
            continue;
        }
        if (k == 99) goto nope;
        if (!t && cond != 14) {
            if (d == 15 || !(fl & 1) || (cond != 0 && cond != 1 && cond != 4 && cond != 5 && fl != 7)) goto nope;
            *o = (w2op_t){ W2_IF, (u8)cond, 0, 15, 0 };
            o = &w2.op[no++];
            if (!(wrm >> d & 1)) rdm |= 1u << d;             // else it keeps its value (then: read and written = a counter = nope)
        }
        bool mk = false; u32 mv = im;                        // MOV: the result is a constant of the loop
        if (k == W2_MOV && cond == 14) {
            if (m == 15) mk = true;
            else if (!(wrm >> m & 1)) { mk = true; mv = g->r[m]; cpy |= 1u << d; src[d] = m; }
            else if (kn >> m & 1) { mk = true; mv = cv[m]; if (cpy >> m & 1) { cpy |= 1u << d; src[d] = src[m]; } }
        }
        if (rn < 15 && !(wrm >> rn & 1)) rdm |= 1u << rn;
        if (m < 15 && !(wrm >> m & 1)) rdm |= 1u << m;
        *o = (w2op_t){ (u8)(k | s), (u8)d, (u8)(rn & 15), (u8)m, im };
        if (rn == 16) o->n = 0;
        if (s) fl |= k == W2_ADD || k == W2_SUB ? 7 : (k >= W2_LSL || (s & W2_CI)) ? 3 : 1;
        if (d < 15) {
            wrm |= 1u << d; kn &= ~(1u << d);
            if (mk) { kn |= 1u << d; cv[d] = mv; }
        }
    }
    if ((rdm & wrm) || !(w2.nl | w2.io)) goto nope;
    w2.C = n * fe + t_branch(g, head, t) + data;
    w2.n = n; w2.in = rdm; w2.out = wrm; w2.thumb = t; w2.ok = 0;
    for (int i = 0; i < 15; i++) w2.r[i] = g->r[i];
    if (rg < 8) { w2.nc = (pc - head) >> 1; w2.cp = (const u16 *)(const void *)cp; for (u32 i = 0; i < w2.nc; i++) w2.code[i] = w2.cp[i]; }
    wt.path = 4; wt.t_ep = g->t_epoch;
    wait_pc = head;
    return true;
nope:
    if (soft && cp) { lng = false; goto restart; }
    w2_nope[slot] = head;
    return false;
}

// Goes on with line v? DISPSTAT: 2 = it depends on the HBlank flag.
GBA_NWT4 static u32 w2_line(gba_t *g, u32 v)
{
    u32 r[16], f = g->nzcv;
    for (u32 i = 0, m = w2.in; m; i++, m >>= 1) r[i] = w2.r[i];
    if (w2.io == 1) return w2_eval(r, &f, v);
    u32 s = w2.stat | (v - 160 < 67) | (v == w2.stat >> 8) << 2;
    bool a = w2_eval(r, &f, s);
    f = g->nzcv;
    return a == w2_eval(r, &f, s | 2) ? a : 2;
}

GBA_NWT4 static bool w2_go(gba_t *g, u32 *ppc, u64 max_instructions, u64 room)
{
    const u32 pc = *ppc, p = g->tick_pending, e = g->next_event, C = w2.C;
    if (!!(g->cpsr & F_T) != w2.thumb) return false;
    bool same = true;
    u32 ch = 0;                                              // T161: a new value in a register that is only data (line n, then n + 1, ..): the same loop
    for (u32 i = 0, m = w2.in; m; i++, m >>= 1) if ((m & 1) && g->r[i] != w2.r[i]) ch |= 1u << i;
    same = !(ch & w2.ad);
    for (u32 i = 0; i < w2.nc; i++) same &= w2.cp[i] == w2.code[i];
    for (u32 i = 0; i < w2.nk; i++) same &= *w2.k[i].p == w2.k[i].v;
    if (!same) {
        bool (*volatile le)(gba_t *, u32) = w2_learn;
        if (!le(g, pc)) return false;
    } else if (ch) {
        for (u32 i = 0; ch; i++, ch >>= 1) if (ch & 1) w2.r[i] = g->r[i];
        w2.ok = 0;
    }
    u32 k, r[16], f = g->nzcv, base = (u32)g->cycles - p;
    bool real = false;
    for (u32 i = 0, m = w2.in; m; i++, m >>= 1) r[i] = g->r[i];
    if (!w2.io) {
        if (!w2_eval(r, &f, 0)) { if (w2.alt) wait_pc = 1; return false; }     // T193: the other form next time
        k = p < e ? spin_div(e - p - 1, C) + 1 : 1;
        if (w2.mid) { k--; real = true; }                    // the pass that meets the event runs: it can stop inside
    } else {
        u32 t = p + w2.vt, st = w2.io == 2 ? IO16(g, 0x004) & 0xFFF8u : 0, X = w2.X - base;
        if (st != w2.stat) { w2.stat = st; w2.ok = 0; }
        for (u32 i = 0; i < w2.nl; i++) { u32 v = *w2.l[i].p; if (v != w2.l[i].v) { w2.l[i].v = v; w2.ok = 0; } }
        if (!w2.ok || X - 1 >= 228u * 1232u) {               // the first line end after which the loop stops
            u32 lc = g->line_cycle + t, v = g->vcount, n = 0, a, memo = 0;
            while (lc >= 1232) { lc -= 1232; n++; if (++v == 228) v = 0; }
            for (u32 j = 0;; j++) {
                if (w2.io == 2) {                            // four values: VBlank flag, match flag
                    u32 q = 4 * ((v - 160 < 67) | (v == st >> 8) << 1);
                    a = memo >> q & 15;
                    if (!a) { a = 4 | w2_line(g, v); memo |= a << q; }
                    a &= 3;
                } else a = w2_line(g, v);
                if (a == 2) { w2_nope[(pc >> 1) & 15] = pc; wait_pc = 1; return false; }
                if (!a) { if (!j) { if (w2.alt) wait_pc = 1; return false; } X = n * 1232 - g->line_cycle; break; }
                if (j == 228) { X = 0; break; }              // never: looked at again after each event
                n++;
                if (++v == 228) v = 0;
            }
            w2.ok = X != 0; w2.X = base + X;
            if (!X) X = 0xFFFFFFFFu;
        }
        // T189: the loop ends in this pass: it runs here, then native code goes on behind the loop (was: the interpreter, up to its next
        // taken branch or I/O store: Go! Go! Beckham, 160 waits per frame, one for each line's scroll value)
        u32 lim = X < e ? X : e;
        k = t < lim ? spin_div(lim - t - 1, C) + 1 : 0;
        if ((w2.io == 2 || w2.mid) && k) k--;                // DISPSTAT: the last pass runs (its value has the HBlank flag); T159: an inner branch: it can stop there
        real = w2.io == 2 || w2.mid || !k;
        if (k && !real) {                                    // the last pass's read
            u32 lc = g->line_cycle + t + (k - 1) * C, v = g->vcount;
            while (lc >= 16 * 1232) { lc -= 16 * 1232; v += 16; }
            while (lc >= 1232) { lc -= 1232; v++; }
            if (v >= 228) v -= 228;
            w2_eval(r, &f, v);
        }
    }
    if ((u64)(k + 1) * w2.n + 64 >= room) return false;
    W_TRACE(pc, k, C);
    if (k) {
        g->cycles += k * C;
        g->instructions += k * w2.n;
        g->tick_pending = p + k * C;
        g->spin_skipped += k * w2.n;
    }
    if (real) {
        void (*volatile rt)(gba_t *, rstate_t *) = w2.thumb ? run_thumb : run_arm;
        // T189: the read of VCOUNT stops the interpreter (brk): it goes on to the end of the pass when gba_run would do nothing between
        u32 fr = g->frames, n = w2.n, q = pc;
        do {
            fwin_t fw = { NULL, 0, 0, 0 };
            rstate_t rs = { q, n, q, fw, max_instructions, true, false };
            u32 i0 = (u32)g->instructions;
            g->brk = 0;
            rt(g, &rs);
            gba_fold(g);
            q = rs.pc; n -= (u32)g->instructions - i0;
        } while ((s32)n > 0 && q - pc - 1 < 64 && g->stop == STOP_NONE && !g->halted && g->frames == fr && !g->pipe_n && !gba_irq_pending(g));
        *ppc = q;
        return true;
    }
    for (u32 i = 0, m = w2.out; m; i++, m >>= 1) if (m & 1) g->r[i] = r[i];
    g->nzcv = f;
    if (g->tick_pending >= g->next_event) {
        void (*volatile ls)(gba_t *) = loop_sync;
        ls(g);
    }
    return true;
}

// T236 (path 5): the idle counter loop of spin_idlecnt (ldr rd, [ra, #i]; adds rd, #1; str rd, [ra, #i]; ldr rd, [rb, #j]; cmp rd, rc / #k; b<cond> head)
// as a known wait loop: the word it tests changes only at events, so an event costs this call (Magi Nation: 370 interpreted passes with their checks per
// frame, one or two after each event, 40 % of the time). t_ep never matches: wait_go calls wait_learn, which
// comes here (the NWRAM code of wait_go has no room for one more test); vt: the timing epoch. l[0] the counter, l[1] the tested word; keep: rc or 16 + #k; nl: the condition; out: rd.
LATE9_FN static void wait_idle_set(gba_t *g, u32 head, const u16a *w, u32 C)
{
    u32 o0 = w[0], o3 = w[3], o4 = w[4], ra = (o0 >> 3) & 7, rb = (o3 >> 3) & 7, rc = (o4 >> 3) & 7;
    u32 A = g->r[ra] + ((o0 >> 6) & 31) * 4, F = g->r[rb] + ((o3 >> 6) & 31) * 4;
    bool im = (o4 >> 12) == 2;
    wt.C = C; wt.n = 6; wt.t_ep = 0x100; wt.vt = g->t_epoch; wt.path = 5; wt.stale = 0;
    wt.in = 1u << ra | 1u << rb | (im ? 0 : 1u << rc); wt.out = o0 & 7; wt.keep = im ? 16 + (o4 & 0xFF) : rc; wt.nl = (w[5] >> 8) & 15; wt.vk = A;
    wt.l[0].p = (const u32 *)(const void *)((A >> 24) == 2 ? &g->ewram[A & 0x3FFFC] : &g->iwram[A & 0x7FFC]);
    wt.l[1].p = (const u32 *)(const void *)((F >> 24) == 2 ? &g->ewram[F & 0x3FFFC] : &g->iwram[F & 0x7FFC]);
    for (int i = 0; i < 8; i++) wt.r[i] = g->r[i];
    for (int i = 0; i < 2; i++) if (wait_nope[i] == head) wait_nope[i] = 1;
    wait_pc = head;
}
LATE9_FN static bool wait_idle(gba_t *g, u64 room)
{
    u32 a = *wt.l[1].p, b = wt.keep < 16 ? g->r[wt.keep] : wt.keep - 16, v = a - b, p = g->tick_pending, e = g->next_event, C = wt.C;
    u32 f = (g->nzcv & 0x0FFFFFFF) | (v & F_N) | (v ? 0 : F_Z) | (a >= b ? F_C : 0) | (((a ^ b) & (a ^ v)) >> 31 ? F_V : 0);
    if (!cond_ok(f, wt.nl)) return false;                    // the loop ends in this pass: it runs
    u32 k = (p < e ? (e - p - 1) / C : 0) + 1;               // passes up to the taken branch that meets the event
    if ((u64)k * 6 + 64 >= room) return false;
    W_TRACE(wait_pc, k, C);
    *(u32 *)(uintptr_t)wt.l[0].p += k;
    gba_rmark(wt.vk);
    g->mem_writes += k;
    g->r[wt.out] = a;
    g->nzcv = f;
    g->cycles += k * C;
    g->instructions += k * 6;
    g->tick_pending = p + k * C;
    g->spin_skipped += k * 6;
    if (g->tick_pending >= e) loop_sync(g);
    return true;
}

static u32 wait_again LATE9_DATA;                            // wait_learn: interrupted tries (T353: gba_spin_again sets it back)
#if defined(ARM9) && defined(__NDS__)
__attribute__((noinline, long_call, section(".twlz.text"), target("thumb"), optimize("Os")))
#endif
void gba_spin_again(gba_t *g)
{   // T353: once per 60 pictures: "in a row" ends here (it went on for ever, also in the next game). Given up: forget the refused loops
    if (wait_again >= 32) {
        wait_nope[0] = wait_nope[1] = 1;
        for (int i = 0; i < 16; i++) w2_nope[i] = 1;
    }
    wait_again = 0;
}

LATE9_FN static bool wait_learn(gba_t *g, u32 *ppc, u64 max_instructions)
{
    if (*ppc == wait_pc && wt.path == 5 && wt.vt == g->t_epoch) {
        u32 d = 0;
        for (int i = 0; i < 8; i++) if (wt.in >> i & 1) d |= g->r[i] ^ wt.r[i];
        if (!d) return wait_idle(g, max_instructions - g->instructions);
    }
    { const u16a *w = spin_code(g, *ppc); if (w && wait_vc_learn(g, *ppc, w)) return false; }
    void (*volatile rt)(gba_t *, rstate_t *) = run_thumb;    // through a register: no new veneer
    const u32 head = *ppc, ep = g->epoch;
    const u64 c0 = g->cycles;
    u32 pc = head, n = 0, nl = 0, rdm = 0, wrm = 0, fl = 0, dep = 0, path = 0;   // fl: flags the pass wrote (1: N Z, 2: C, 4: V); dep: registers that come from a RAM word
    bool pure = true, back = false, tk = false;
    u32 vs = 0;                                              // T110: 1: the last instruction read VCOUNT, 2: then cmp, 3: then b<cond> to the head
    wait_pc = 1;
    for (int i = 0; i < 15; i++) wt.r[i] = g->r[i];
    fwin_t fw = { NULL, 0, 0, 0 };
    rstate_t st = { pc, 1, pc, fw, max_instructions, true, false };   // trace: no spin check; no native code
    while (n < 16) {
        const u16a *w = spin_code(g, pc);
        if (!w) { pure = false; break; }
        u32 op = w[0], t = op >> 12, a = 0, sz = 0;          // sz: bytes of a load
        u32 r0 = 1u << (op & 7), r3 = 1u << ((op >> 3) & 7), r6 = 1u << ((op >> 6) & 7), r8 = 1u << ((op >> 8) & 7);
        u32 R = 0, W = 0;                                    // registers read / written
        if (t < 2) {                                         // shift #imm, add / sub (3 bits)
            R = r3; W = r0; fl |= op >= 0x40 ? 3 : 1;
            if (op >= 0x1800) { fl = 7; if (op < 0x1C00) R |= r6; }
        } else if (t < 4) {                                  // MOV CMP ADD SUB #imm8
            u32 k = (op >> 11) & 3;
            if (k) R = r8;
            if (k != 1) W = r8;
            fl |= k ? 7 : 1;
        } else if ((op >> 10) == 0x10) {                     // ALU: AND EOR TST NEG CMP CMN ORR BIC MVN
            u32 k = (op >> 6) & 15;
            if (!((0xDF03u >> k) & 1)) pure = false;
            R = r3 | (k == 9 || k == 15 ? 0 : r0);
            if (k != 8 && k != 10 && k != 11) W = r0;
            fl |= k >= 9 && k <= 11 ? 7 : 1;
        } else if ((op >> 10) == 0x11) {                     // high registers
            u32 k = (op >> 8) & 3, d = (op & 7) | ((op >> 4) & 8), m = (op >> 3) & 15;
            if (k == 3 || d == 15 || m == 15) pure = false;
            R = 1u << m | (k == 2 ? 0 : 1u << d);
            if (k != 1) W = 1u << d; else fl = 7;
        } else if ((op >> 11) == 9) W = r8;                  // LDR rd, [pc, #]: constant
        else if (t == 5) {
            sz = (0x21241000u >> (4 * ((op >> 9) & 7))) & 15; a = g->r[(op >> 3) & 7] + g->r[(op >> 6) & 7];
            R = r3 | r6; W = r0; pure = sz != 0;
        } else if ((t == 6 || t == 7 || t == 8) && (op & 0x800)) {
            sz = t == 6 ? 4 : t == 7 ? 1 : 2; a = g->r[(op >> 3) & 7] + ((op >> 6) & 31) * sz;
            R = r3; W = r0;
        } else if (t == 9 && (op & 0x800)) { sz = 4; a = g->r[13] + (op & 0xFF) * 4; R = 1u << 13; W = r8; }
        else if (t == 0xA) { W = r8; if (op & 0x800) R = 1u << 13; }
        else if (t == 0xD && ((op >> 8) & 15) < 14) { if (fl != 7 && !(fl && (op & 0x0E00) == 0)) pure = false; }   // EQ / NE: Z only
        else if ((op >> 11) != 0x1C) pure = false;           // B is good
        if (sz && pure) {
            a &= ~(sz - 1);                                  // the bus address (LDR turns the word after the read)
            u32 rg = a >> 24;
            if (a == 0x04000006 && t == 8 && !vs && !tk) {   // T110: VCOUNT; only cmp + b<cond> to the head may follow
                vs = 1; wt.vr = op & 7; wt.vt = (u32)(g->cycles + g->ins_pending - c0);
            } else if (rg == 2 || rg == 3) {
                const u32 *p = rg == 2 ? (const u32 *)(const void *)&g->ewram[a & 0x3FFFC] : (const u32 *)(const void *)&g->iwram[a & 0x7FFC];
                if (nl == 4) pure = false;
                else { wt.l[nl].p = p; wt.l[nl].m = (sz == 4 ? 0xFFFFFFFFu : sz == 2 ? 0xFFFFu : 0xFFu) << (8 * (a & 3)); wt.l[nl].v = *p & wt.l[nl].m; nl++; }
            } else pure = false;
            if (R & dep) pure = false;                       // the address must not come from a loaded value
        }
        if (vs == 1 && !sz) {
            if ((op & 0xFF00) == (0x2800 | wt.vr << 8)) { vs = 2; wt.vk = op & 0xFF; } else pure = false;
        } else if (vs == 2) {
            u32 c = (op >> 8) & 15;
            if (t == 0xD && c < 14 && c != 6 && c != 7 && pc + 4 + 2 * (s32)(s8)(op & 0xFF) == head) { vs = 3; wt.vc = c; } else pure = false;
        } else if (vs == 1 && a != 0x04000006) pure = false;
        if (sz || (R & dep)) dep |= W; else dep &= ~W;
        rdm |= R & ~wrm;
        wrm |= W;
        if (!pure) break;
        g->brk = 0;
        st.pc = pc; st.left = 1; st.valid_block = pc;
        rt(g, &st);
        n++;
        if (st.pc != pc + 2 && st.pc == head) { pc = head; back = true; break; }
        if (vs == 1 && g->epoch == ep && g->stop == STOP_NONE && !(IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) g->brk = 0;   // T110: the read's sync, no event in it
        if (st.pc != pc + 2) tk = true;
        if (t >= 0xD) path = 1;                              // an inner branch: the path depends on the words, an event can come there
        pc = st.pc;
        if (g->brk) break;
    }
    gba_fold(g);
    *ppc = pc;
    if (rdm & wrm) pure = false;                             // an input that the pass changes (a counter)
    if (vs) {
        if (vs == 3 && !tk) { path = 3; wt.vok = 0; wait_again = 0; }
        else if (pure && !back && ++wait_again < 32) return true;   // an event in the VCOUNT read ended the pass: learn again (at most 32 times in a row)
        else pure = false;
    }
    if (pure && back && nl) {
        if (g->epoch != ep || g->brk) return true;           // an event in the pass: C not known; again
        wt.C = (u32)(g->cycles - c0); wt.n = n; wt.nl = nl; wt.t_ep = g->t_epoch;
        wt.in = rdm; wt.out = wrm; wt.nzcv = g->nzcv; wt.keep = fl & 4 ? 0 : fl & 2 ? F_V : F_C | F_V; wt.stale = 0; wt.path = path;
        for (int i = 0; i < 15; i++) if (wrm >> i & 1) wt.r[i] = g->r[i];
        wait_pc = head;
    } else if ((!pure || (back && !nl)) && !w2_learn(g, head)) {      // T166: a pure VCOUNT loop without a RAM word too (it was learned at every pass: Cartoon Network)
        wait_nope[1] = wait_nope[0]; wait_nope[0] = head; }   // T148
    return n != 0;
}

WAIT_FN static bool wait_go(gba_t *g, u32 *ppc, u64 max_instructions)
{
    const u32 pc = *ppc;
    if (pc == wait_nope[0] || pc == wait_nope[1] || g->pipe_n) return false;
    u64 room = max_instructions - g->instructions;
    if (room < 64) return false;
    if (pc == wait_pc && wt.path == 4 && g->t_epoch == wt.t_ep) return w2_go(g, ppc, max_instructions, room);   // T148
    if ((pc >> 24) - 8 > 4 || !(g->cpsr & F_T)) {
        bool (*volatile le)(gba_t *, u32) = w2_learn;
        return le(g, pc) && w2_go(g, ppc, max_instructions, room);
    }
    if (pc != wait_pc || g->t_epoch != wt.t_ep) return wait_learn(g, ppc, max_instructions);
    for (u32 i = 0, m = wt.in; m; i++, m >>= 1)
        if ((m & 1) && g->r[i] != wt.r[i]) return wait_learn(g, ppc, max_instructions);
    if (wt.path == 2) return wait_vc(g, pc, room);
    u32 ch = wt.stale;
    for (u32 i = 0; i < wt.nl; i++) {
        u32 v = *wt.l[i].p & wt.l[i].m;
        ch |= v ^ wt.l[i].v; wt.l[i].v = v;
    }
    if (ch && wt.path) return wait_learn(g, ppc, max_instructions);
    if (wt.path == 3) return wait_vm(g, ppc, max_instructions, room);   // T110
    if (ch) {                                                // changed: one real pass gives the new outputs (or ends the loop)
        void (*volatile rt)(gba_t *, rstate_t *) = run_thumb;
        fwin_t fw = { NULL, 0, 0, 0 };
        rstate_t st = { pc, wt.n, pc, fw, max_instructions, true, false };
        g->brk = 0;
        rt(g, &st);
        gba_fold(g);
        *ppc = st.pc;
        wt.stale = st.pc != pc;                              // left the loop: no outputs for these values
        if (!wt.stale) {
            wt.nzcv = g->nzcv;
            for (u32 i = 0, m = wt.out; m; i++, m >>= 1) if (m & 1) wt.r[i] = g->r[i];
        }
        return true;
    }
    u32 p = g->tick_pending, e = g->next_event;
    u32 k = (p < e ? spin_div(e - p - 1, wt.C) : 0) + (wt.path ^ 1);   // passes up to the taken branch that meets the event
    if ((u64)k * wt.n + 64 >= room) return false;
    W_TRACE(pc, k, wt.C);
    if (k) {
        for (u32 i = 0, m = wt.out; m; i++, m >>= 1) if (m & 1) g->r[i] = wt.r[i];
        g->nzcv = (g->nzcv & wt.keep) | (wt.nzcv & ~wt.keep);
    }
    g->cycles += k * wt.C;
    g->instructions += k * wt.n;
    g->tick_pending = p + k * wt.C;
    g->spin_skipped += k * wt.n;
    if (wt.path) {                                           // inner branches: the pass that meets the event runs (it stops there)
        void (*volatile rt)(gba_t *, rstate_t *) = run_thumb;
        fwin_t fw = { NULL, 0, 0, 0 };
        rstate_t st = { pc, wt.n, pc, fw, max_instructions, true, false };
        g->brk = 0;
        rt(g, &st);
        gba_fold(g);
        *ppc = st.pc;
        return true;
    }
    void (*volatile ls)(gba_t *) = loop_sync;
    ls(g);
    return true;
}

#if defined(ODSI_IPROF) && defined(ARM9)   // build with CFLAGS+=-DODSI_IPROF (costs a check per instruction)
// Interpreted-instruction profile (diagnostics): 64-byte buckets of pc,
// only while g->iprof is set by the frontend.
static inline u32 iprof_idx(u32 p)
{
    switch ((p >> 24) & 0xEF) {                                // bit 28: branch-target cause, same buckets
    case 8: case 9: return (p & 0x1FFFFFF) >> 8;              // ROM: 0 .. 0x1FFFF
    case 3: return 0x20000 + ((p & 0x7FFF) >> 8);             // IWRAM
    case 2: return 0x20080 + ((p & 0x3FFFF) >> 8);            // EWRAM
    default: return 0x20480;
    }
}
extern u32 gba_iprof_win;                                     // IPROF window base (gba_run.c): exits at 2-byte resolution
static inline u32 iprof_cidx(u32 c)
{
    u32 o = c - gba_iprof_win;
    if (gba_iprof_win && o < 0x10000) return 0x20481 + (o >> 1);
    return iprof_idx(c);
}
u64 gba_iprof_cls[4];                                         // interpreted: 0 after a break, 1 after a native exit, 2 other
u32 gba_iprof_pcmode;                                         // IPROFPC: only instructions after a break, bucket = their pc
#define IPROF(p) do { gba_iprof_cls[g->iprof_cause == 0 ? 0 : (g->iprof_cause >> 28) == 1 ? 2 : 1]++;                \
                      if (__builtin_expect(g->iprof != NULL, 0)) {                                                     \
                          if (!gba_iprof_pcmode) g->iprof[iprof_cidx(g->iprof_cause)]++;                              \
                          else if (!g->iprof_cause) g->iprof[iprof_cidx(p)]++; } } while (0)
#define IPCAUSE(v) (g->iprof_cause = (v))
#else
#define IPROF(p) do { } while (0)
#define IPCAUSE(v) do { } while (0)
#endif
#define TCYC(n) do { u32 tc_ = (n); GBA_CYC(g, tc_); bud -= (s32)tc_; } while (0)   // n once (timing calls)
u32 (*gba_xl_has)(u32 key) GBA_DTCMB;           // T24c (xlate.c sets it): code for key exists
u8 gba_xl_bm[2048] __attribute__((aligned(32)));   // T24c (gba.h xl_bm_ix)

// M4AFAST builds: the lean mixer path needs ~2.5 KB of ITCM; run_thumb at a
// smaller optimisation level gives it (Thumb interpreter: ~1.8 % of DSi time).
#if defined(ODSI_M4AFAST) && !defined(ODSI_DEV) && defined(ARM9)
#ifndef ODSI_RT_OPT
#define ODSI_RT_OPT "O2"
#endif
__attribute__((optimize(ODSI_RT_OPT)))
#endif
GBA_NWT3 static void run_thumb(gba_t *g, rstate_t *st)
{
    u32 pc = st->pc, left = st->left, valid_block = st->valid_block;
    fwin_t fw = st->fw;
    const u64 max_instructions = st->max_instructions;
    const bool trace = st->trace, jit = st->jit;
    (void)trace; (void)jit;
        s32 bud;
        do {
        thumb_head:;
            bud = (s32)(g->next_event - g->tick_pending - g->ins_pending);
            // Base cycle: ins_pending (folded at sync). Extra cycles: GBA_CYC.
            u32 npc;
            // Fetch window. Its regions (BIOS, EWRAM, IWRAM, ROM) are the valid
            // PC regions, so a window hit also proves the PC is valid.
            u32 woff = pc - fw.lo;
            if (__builtin_expect(woff >= fw.lim, 0)) {
                if ((pc ^ valid_block) >> 14) {
                    if (!pc_valid(pc)) {
                        stop(g, STOP_BAD_PC, pc, 0, "PC outside BIOS, EWRAM, IWRAM, ROM");
                        goto fn_out;
                    }
                    valid_block = pc;
                }
                fwin_fill(g, &fw, pc);
                woff = pc - fw.lo;
            }
#ifdef GBA_CACHESIM
                { void gba_icsim(u32 pc, int thumb); gba_icsim(pc, 1); }
#endif
                u32 op = __builtin_expect(woff < fw.lim, 1) ? *(const u16a *)(fw.base + woff) : rd16(g, pc, pc);
                if (__builtin_expect(g->pipe_n, 0)) op = pipe_fetch(g, pc, op, true);
            {   // Thumb decode: computed goto (no table bounds check)
            u32 next = pc + 2;
            g->r[15] = pc + 4;
            u32 *r = g->r;
            static const void *const thumb_tab[256] GBA_NWR = {   // v150g: NWRAM (3 % of main-RAM D-fills)
                    &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00,
                    &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00,
                    &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00, &&T_00,
                    &&T_18, &&T_18, &&T_1a, &&T_1a, &&T_1c, &&T_1c, &&T_1e, &&T_1e,
                    &&T_20, &&T_20, &&T_20, &&T_20, &&T_20, &&T_20, &&T_20, &&T_20,
                    &&T_28, &&T_28, &&T_28, &&T_28, &&T_28, &&T_28, &&T_28, &&T_28,
                    &&T_30, &&T_30, &&T_30, &&T_30, &&T_30, &&T_30, &&T_30, &&T_30,
                    &&T_38, &&T_38, &&T_38, &&T_38, &&T_38, &&T_38, &&T_38, &&T_38,
                    &&T_40, &&T_40, &&T_40, &&T_40, &&T_44, &&T_45, &&T_46, &&T_47,
                    &&T_48, &&T_48, &&T_48, &&T_48, &&T_48, &&T_48, &&T_48, &&T_48,
                    &&T_50, &&T_50, &&T_52, &&T_52, &&T_54, &&T_54, &&T_56, &&T_56,
                    &&T_58, &&T_58, &&T_5a, &&T_5a, &&T_5c, &&T_5c, &&T_5e, &&T_5e,
                    &&T_60, &&T_60, &&T_60, &&T_60, &&T_60, &&T_60, &&T_60, &&T_60,
                    &&T_68, &&T_68, &&T_68, &&T_68, &&T_68, &&T_68, &&T_68, &&T_68,
                    &&T_70, &&T_70, &&T_70, &&T_70, &&T_70, &&T_70, &&T_70, &&T_70,
                    &&T_78, &&T_78, &&T_78, &&T_78, &&T_78, &&T_78, &&T_78, &&T_78,
                    &&T_80, &&T_80, &&T_80, &&T_80, &&T_80, &&T_80, &&T_80, &&T_80,
                    &&T_88, &&T_88, &&T_88, &&T_88, &&T_88, &&T_88, &&T_88, &&T_88,
                    &&T_90, &&T_90, &&T_90, &&T_90, &&T_90, &&T_90, &&T_90, &&T_90,
                    &&T_98, &&T_98, &&T_98, &&T_98, &&T_98, &&T_98, &&T_98, &&T_98,
                    &&T_a0, &&T_a0, &&T_a0, &&T_a0, &&T_a0, &&T_a0, &&T_a0, &&T_a0,
                    &&T_a8, &&T_a8, &&T_a8, &&T_a8, &&T_a8, &&T_a8, &&T_a8, &&T_a8,
                    &&T_b0, &&T_b1, &&T_b1, &&T_b1, &&T_b4, &&T_b4, &&T_b1, &&T_b1,
                    &&T_b1, &&T_b1, &&T_b1, &&T_b1, &&T_bc, &&T_bc, &&T_b1, &&T_b1,
                    &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0,
                    &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0, &&T_c0,
                    &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0,
                    &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_d0, &&T_de, &&T_df,
                    &&T_e0, &&T_e0, &&T_e0, &&T_e0, &&T_e0, &&T_e0, &&T_e0, &&T_e0,
                    &&T_de, &&T_de, &&T_de, &&T_de, &&T_de, &&T_de, &&T_de, &&T_de,
                    &&T_f0, &&T_f0, &&T_f0, &&T_f0, &&T_f0, &&T_f0, &&T_f0, &&T_f0,
                    &&T_f8, &&T_f8, &&T_f8, &&T_f8, &&T_f8, &&T_f8, &&T_f8, &&T_f8
                };
            
            goto *thumb_tab[op >> 8];
            // ---- format 1: shift by immediate
        T_00: {
                int rd = op & 7, rs = (op >> 3) & 7, amt = (op >> 6) & 31, type = (op >> 11) & 3;
                u32 c = (g->nzcv >> 29) & 1;
                r[rd] = shift(r[rs], type, amt, true, &c);
                set_nz(g, r[rd]);
                g->nzcv = (g->nzcv & ~F_C) | (c ? F_C : 0);
                THUMB_NEXT_SEQ();
            }
            // ---- format 2: add/sub register or 3-bit immediate
        T_18: { int rd = op & 7, rs = (op >> 3) & 7; r[rd] = op_add(g, r[rs], r[(op >> 6) & 7], 0, true); THUMB_NEXT_SEQ(); }
        T_1a: { int rd = op & 7, rs = (op >> 3) & 7; r[rd] = op_sub(g, r[rs], r[(op >> 6) & 7], 1, true); THUMB_NEXT_SEQ(); }
        T_1c: { int rd = op & 7, rs = (op >> 3) & 7; r[rd] = op_add(g, r[rs], (op >> 6) & 7, 0, true); THUMB_NEXT_SEQ(); }
        T_1e: { int rd = op & 7, rs = (op >> 3) & 7; r[rd] = op_sub(g, r[rs], (op >> 6) & 7, 1, true); THUMB_NEXT_SEQ(); }
            // ---- format 3: MOV/CMP/ADD/SUB 8-bit immediate
        T_20: { u32 imm = op & 0xFF; r[(op >> 8) & 7] = imm; set_nz(g, imm); THUMB_NEXT_SEQ(); }
        T_28: { op_sub(g, r[(op >> 8) & 7], op & 0xFF, 1, true); THUMB_NEXT_SEQ(); }
        T_30: { int rd = (op >> 8) & 7; r[rd] = op_add(g, r[rd], op & 0xFF, 0, true); THUMB_NEXT_SEQ(); }
        T_38: { int rd = (op >> 8) & 7; r[rd] = op_sub(g, r[rd], op & 0xFF, 1, true); THUMB_NEXT_SEQ(); }
            // ---- format 4: ALU
        T_40: {
                int rd = op & 7, rs = (op >> 3) & 7;
                u32 a = r[rd], b = r[rs], c = (g->nzcv >> 29) & 1;
                switch ((op >> 6) & 15) {
                case 0x0: r[rd] = a & b; set_nz(g, r[rd]); break;
                case 0x1: r[rd] = a ^ b; set_nz(g, r[rd]); break;
                case 0x2: r[rd] = shift(a, 0, b & 0xFF, false, &c); set_nz(g, r[rd]); TCYC(t_icyc(g, pc, 1)); goto T_setc;
                case 0x3: r[rd] = shift(a, 1, b & 0xFF, false, &c); set_nz(g, r[rd]); TCYC(t_icyc(g, pc, 1)); goto T_setc;
                case 0x4: r[rd] = shift(a, 2, b & 0xFF, false, &c); set_nz(g, r[rd]); TCYC(t_icyc(g, pc, 1)); goto T_setc;
                case 0x5: r[rd] = op_add(g, a, b, c, true); break;
                case 0x6: r[rd] = op_sub(g, a, b, c, true); break;
                case 0x7: r[rd] = shift(a, 3, b & 0xFF, false, &c); set_nz(g, r[rd]); TCYC(t_icyc(g, pc, 1)); goto T_setc;
                case 0x8: set_nz(g, a & b); break;
                case 0x9: r[rd] = op_sub(g, 0, b, 1, true); break;
                case 0xA: op_sub(g, a, b, 1, true); break;
                case 0xB: op_add(g, a, b, 0, true); break;
                case 0xC: r[rd] = a | b; set_nz(g, r[rd]); break;
                case 0xD: r[rd] = a * b; set_nz(g, r[rd]); TCYC(t_icyc(g, pc, t_mul_m(a, true))); break;
                case 0xE: r[rd] = a & ~b; set_nz(g, r[rd]); break;
                case 0xF: r[rd] = ~b; set_nz(g, r[rd]); break;
                }
                THUMB_NEXT_SEQ();
            T_setc:
                g->nzcv = (g->nzcv & ~F_C) | (c ? F_C : 0);
                THUMB_NEXT_SEQ();
            }
            // ---- format 5: hi registers / BX
        T_44: { r[15] = pc + 4; int rd = (op & 7) | ((op >> 4) & 8); r[rd] += r[(op >> 3) & 15]; if (rd == 15) { npc = (r[15] & ~1u); goto thumb_done; } THUMB_NEXT_SEQ(); }
        T_45: { r[15] = pc + 4; int rd = (op & 7) | ((op >> 4) & 8); op_sub(g, r[rd], r[(op >> 3) & 15], 1, true); THUMB_NEXT_SEQ(); }
        T_46: { r[15] = pc + 4; int rd = (op & 7) | ((op >> 4) & 8); u32 v = r[(op >> 3) & 15]; r[rd] = v; if (rd == 15) { npc = (v & ~1u); goto thumb_done; } THUMB_NEXT_SEQ(); }
        T_47: {
                r[15] = pc + 4;
                u32 v = r[(op >> 3) & 15];
                if (v & 1) { npc = (v & ~1u); goto thumb_done; }
                g->cpsr &= ~F_T;
                g->brk = 1;                                      // state change: leave the inner loop
                { npc = (v & ~3u); goto thumb_done; }
            }
            // ---- format 6: PC-relative load
        T_48: {
                u32 a = ((pc + 4) & ~3u) + (op & 0xFF) * 4;
                r[(op >> 8) & 7] = rd32(g, pc, a);
                TCYC(t_data(g, a, 1, true, 1, pc));
                THUMB_NEXT_SEQ();
            }
            // ---- formats 7/8: register offset
        #define RO_A (r[(op >> 3) & 7] + r[(op >> 6) & 7])
        T_50: { u32 a = RO_A; pipe_guard(g, pc, a, 4, true); wr32(g, a, r[op & 7]); TCYC(t_data(g, a, 1, true, 0, pc)); THUMB_NEXT_SEQ(); }
        T_52: { u32 a = RO_A; pipe_guard(g, pc, a, 2, true); wr16(g, a, (u16)r[op & 7]); TCYC(t_data(g, a, 1, false, 0, pc)); THUMB_NEXT_SEQ(); }
        T_54: { u32 a = RO_A; pipe_guard(g, pc, a, 1, true); wr8(g, a, (u8)r[op & 7]); TCYC(t_data(g, a, 1, false, 0, pc)); THUMB_NEXT_SEQ(); }
        T_56: { u32 a = RO_A; r[op & 7] = (u32)(s32)(int8_t)rd8(g, pc, a); TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
        T_58: { u32 a = RO_A; r[op & 7] = rot_read32(g, pc, a); TCYC(t_data(g, a, 1, true, 1, pc)); THUMB_NEXT_SEQ(); }
        T_5a: { u32 a = RO_A, v = rd16(g, pc, a); r[op & 7] = (a & 1) ? (v >> 8) | (v << 24) : v; TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
        T_5c: { u32 a = RO_A; r[op & 7] = rd8(g, pc, a); TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
        T_5e: { u32 a = RO_A; r[op & 7] = (a & 1) ? (u32)(s32)(int8_t)rd8(g, pc, a) : (u32)(s32)(int16_t)rd16(g, pc, a); TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
        #undef RO_A
            // ---- format 9: immediate offset
        T_60: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; pipe_guard(g, pc, a, 4, true); wr32(g, a, r[op & 7]); TCYC(t_data(g, a, 1, true, 0, pc)); THUMB_NEXT_SEQ(); }
        T_68: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31) * 4; r[op & 7] = rot_read32(g, pc, a); TCYC(t_data(g, a, 1, true, 1, pc)); THUMB_NEXT_SEQ(); }
        T_70: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31); pipe_guard(g, pc, a, 1, true); wr8(g, a, (u8)r[op & 7]); TCYC(t_data(g, a, 1, false, 0, pc)); THUMB_NEXT_SEQ(); }
        T_78: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31); r[op & 7] = rd8(g, pc, a); TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
            // ---- format 10: halfword
        T_80: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31) * 2; pipe_guard(g, pc, a, 2, true); wr16(g, a, (u16)r[op & 7]); TCYC(t_data(g, a, 1, false, 0, pc)); THUMB_NEXT_SEQ(); }
        T_88: { u32 a = r[(op >> 3) & 7] + ((op >> 6) & 31) * 2, v = rd16(g, pc, a); r[op & 7] = (a & 1) ? (v >> 8) | (v << 24) : v; TCYC(t_data(g, a, 1, false, 1, pc)); THUMB_NEXT_SEQ(); }
            // ---- format 11: SP-relative
        T_90: { u32 a = r[13] + (op & 0xFF) * 4; pipe_guard(g, pc, a, 4, true); wr32(g, a, r[(op >> 8) & 7]); TCYC(t_data(g, a, 1, true, 0, pc)); THUMB_NEXT_SEQ(); }
        T_98: { u32 a = r[13] + (op & 0xFF) * 4; r[(op >> 8) & 7] = rot_read32(g, pc, a); TCYC(t_data(g, a, 1, true, 1, pc)); THUMB_NEXT_SEQ(); }
            // ---- format 12: load address
        T_a0: r[(op >> 8) & 7] = ((pc + 4) & ~3u) + (op & 0xFF) * 4; THUMB_NEXT_SEQ();
        T_a8: r[(op >> 8) & 7] = r[13] + (op & 0xFF) * 4; THUMB_NEXT_SEQ();
            // ---- format 13: add offset to SP
        T_b0: { u32 imm = (op & 0x7F) * 4; r[13] = (op & 0x80) ? r[13] - imm : r[13] + imm; THUMB_NEXT_SEQ(); }
            // ---- format 14: push / pop
        T_b4: {
                bool R = op & (1 << 8);
                u8 list = op & 0xFF;
                int n = pop16(list) + R;
                u32 a = r[13] - 4 * n;
                r[13] = a;
                pipe_guard(g, pc, a, 4 * n, true);
                for (int i = 0; i < 8; i++)
                    if (list & (1 << i)) { wr32(g, a, r[i]); a += 4; }
                if (R) wr32(g, a, r[14]);
                TCYC(t_data(g, r[13], n, true, 0, pc));
                THUMB_NEXT_SEQ();
            }
        T_bc: {
                bool R = op & (1 << 8);
                u8 list = op & 0xFF;
                u32 a = r[13], a0 = a;
                u32 ret = next;
                for (int i = 0; i < 8; i++)
                    if (list & (1 << i)) { r[i] = rd32(g, pc, a); a += 4; }
                if (R) { ret = rd32(g, pc, a) & ~1u; a += 4; }
                r[13] = a;
                TCYC(t_data(g, a0, pop16(list) + R, true, 1, pc));
                if (!R) THUMB_NEXT_SEQ();                        // no pc: not a branch
                { npc = (ret); goto thumb_done; }
            }
            // ---- format 15: STMIA / LDMIA
        T_c0: {
                int rb = (op >> 8) & 7;
                u8 list = op & 0xFF;
                u32 a = r[rb], a0 = a;
                bool L = op & (1 << 11);
                for (int i = 0; i < 8; i++) {
                    if (!(list & (1 << i))) continue;
                    // v123: STMIA with Rb in the list, not the lowest: the written-back base (ARM7TDMI).
                    u32 sv = (i == rb && (list & ((1 << rb) - 1))) ? a0 + 4u * pop16(list) : r[i];
                    if (L) r[i] = rd32(g, pc, a); else { pipe_guard(g, pc, a, 4, true); wr32(g, a, sv); }
                    a += 4;
                }
                if (!(L && (list & (1 << rb)))) r[rb] = a;
                TCYC(t_data(g, a0, pop16(list) ? pop16(list) : 1, true, L ? 1 : 0, pc));
                THUMB_NEXT_SEQ();
            }
            // ---- format 16: conditional branch, format 17: SWI
        T_d0:
                if (cond_ok(g->nzcv, (op >> 8) & 15))
                    { npc = (pc + 4 + ((s32)(int8_t)(op & 0xFF) << 1)); goto thumb_done; }
                THUMB_NEXT_SEQ();
        T_df:
                { npc = (do_swi(g, op & 0xFF, pc, next, op)); goto thumb_done; }
            // ---- format 18: B; format 19: BL
        T_e0:
                { npc = (pc + 4 + (((s32)(op << 21)) >> 20)); goto thumb_done; }
        T_f0:
                r[14] = pc + 4 + (((s32)(op << 21)) >> 9);
                THUMB_NEXT_SEQ();
        T_f8: {
                u32 target = r[14] + ((op & 0x7FF) << 1);
                r[14] = next | 1;
                { npc = (target & ~1u); goto thumb_done; }
            }
            thumb_seq:
                g->ins_pending++;
                { u32 fc_ = t_fetch16_inl(g, next); if (fc_ > 1) TCYC(fc_ - 1); }
                IPROF(pc);
                (void)bud;                      // M3 rule: no event check after a sequential instruction
                pc = next;
                if (__builtin_expect(g->brk, 0) || __builtin_expect(!--left, 0))
                    goto thumb_exit;
                {
                    u32 wo_ = pc - fw.lo;
                    if (__builtin_expect(wo_ >= fw.lim, 0)) goto thumb_head;
                    op = *(const u16a *)(fw.base + wo_);
                }
#ifdef GBA_CACHESIM
                { void gba_icsim(u32 pc, int thumb); gba_icsim(pc, 1); }
#endif
                next = pc + 2;
                goto *thumb_tab[op >> 8];
        T_b1:
        T_de:
                goto T_undef;

            T_undef:
                stop(g, STOP_UNDEFINED, pc, op, "undefined Thumb instruction");
                npc = pc;
            }
            thumb_done:;
            IPROF(pc);
            g->ins_pending++;
            {   // branch: pipeline refill (POP without pc and not-taken paths: plain fetch)
                // Every way into thumb_done is a branch (B to the next instruction
                // too: the pipeline refills).
                u32 fc = t_fetch(g, pc + 4, false) + t_branch(g, npc, g->cpsr & F_T);
                if (fc > 1) GBA_CYC(g, fc - 1);
            }
            if (__builtin_expect(g->tick_pending + g->ins_pending >= g->next_event, 0))
                loop_sync(g);
            // Spin-loop skip. A short backward branch came back to the same
            // target with the same registers and flags, no write and no event
            // in between: each next iteration is identical until the next
            // event. Add whole iterations (cycles + instructions) up to just
            // before the event; the last part runs normally. Identical state.
            if (__builtin_expect(npc < pc && pc - npc <= 64 && !trace, 0))
                spin_check(g, npc, max_instructions);
            // Native blocks (Thumb) after a taken branch. They run only if
            // they end before the next event: same state as interpreting.
            // Short backward branches too: a counting loop cut by the budget
            // (exit at its head, Lazarus: an event every scanline) must get back
            // into native code. Polling loops: their branch stays interpreted
            // (not translated), so the spin skip still sees it.
            IPCAUSE(npc | 0x10000000);                      // IPROF: after a taken branch (bucket: its target)
            if (__builtin_expect(jit, 0) && !g->brk && xl_want(g, npc | 1)) {
                u32 jn, jx;
                u32 jpc = g->jit_arm(g, npc | 1, g->next_event - g->tick_pending - g->ins_pending, left, &jn, &jx);
                if (xl_moved) { xl_moved = 0; g->brk = 1; npc = jpc; }   // T100: events done inside: back to gba_run
                if (jn) {
                    g->ins_pending += jn;
                    if (jx) TCYC(jx);
                    npc = jpc;
                    left -= jn;
                    IPCAUSE(jpc);
                    if (g->xl_due) { g->xl_due = 0; loop_sync(g); }   // M3: event point after a native taken branch
                }
            }
            pc = npc;
#ifdef GBA_BRK_DEBUG
            if (!g->brk && !g->halted && !(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
                (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
                static int shown;
                if (shown++ < 5) printf("BRK_MISS pc=%08x ins=%llu cpsr=%08x IE=%04x IF=%04x\n", pc,
                                        (unsigned long long)g->instructions, g->cpsr, IO16(g, 0x200), IO16(g, 0x202));
            }
            if (!g->brk && g->halted) {
                static int shown2;
                if (shown2++ < 5) printf("HALT_MISS pc=%08x ins=%llu\n", pc, (unsigned long long)g->instructions);
            }
#endif
        } while (__builtin_expect(!g->brk, 1) && --left);
        thumb_exit:;
fn_out:
    st->pc = pc;
    st->valid_block = valid_block;
    st->fw = fw;
}

#undef TCYC
// Main RAM (not ITCM): ARM code is mostly translated (IWRAM mixer, LDM/STM);
// the timing model made both interpreter loops too big for ITCM together.
#ifdef ARM9
__attribute__((target("arm"), noinline))
#endif
GBA_NWS(run_arm) static void run_arm(gba_t *g, rstate_t *st)
{
    u32 pc = st->pc, left = st->left, valid_block = st->valid_block;
    fwin_t fw = st->fw;
    const u64 max_instructions = st->max_instructions;
    const bool trace = st->trace, jit = st->jit;
    (void)trace;
        do {
            // Base cycle: ins_pending (folded at sync). Extra cycles: GBA_CYC.
            u32 npc;
            // Fetch window. Its regions (BIOS, EWRAM, IWRAM, ROM) are the valid
            // PC regions, so a window hit also proves the PC is valid.
            u32 woff = pc - fw.lo;
            if (__builtin_expect(woff >= fw.lim, 0)) {
                if ((pc ^ valid_block) >> 14) {
                    if (!pc_valid(pc)) {
                        stop(g, STOP_BAD_PC, pc, 0, "PC outside BIOS, EWRAM, IWRAM, ROM");
                        goto fn_out;
                    }
                    valid_block = pc;
                }
                fwin_fill(g, &fw, pc);
                woff = pc - fw.lo;
            }
#ifdef GBA_CACHESIM
                { void gba_icsim(u32 pc, int thumb); gba_icsim(pc, 0); }
#endif
                u32 op = __builtin_expect(woff < fw.lim, 1) ? *(const u32a *)(fw.base + woff) : rd32(g, pc, pc);
                if (__builtin_expect(g->pipe_n, 0)) op = pipe_fetch(g, pc, op, false);
                npc = exec_arm(g, pc, op);
                IPROF(pc);
            g->ins_pending++;
            // M3 rule: due events are processed only after a taken branch / pc
            // write (the refill condition below), at syncing I/O accesses, and
            // in halt / SWI; not after every sequential instruction.
            bool taken_ = !(npc == pc + 4 && !(g->cpsr & F_T));
            {   // opcode fetch of the next instruction (sequential) or pipeline refill
                u32 fc = t_fetch(g, pc + 8, true);                 // own pipeline fetch (S)
                if (taken_) fc += t_branch(g, npc, g->cpsr & F_T);
                if (fc > 1) GBA_CYC(g, fc - 1);
            }
            if (__builtin_expect(taken_ && g->tick_pending + g->ins_pending >= g->next_event, 0))
                loop_sync(g);
            // Spin-loop skip. A short backward branch came back to the same
            // target with the same registers and flags, no write and no event
            // in between: each next iteration is identical until the next
            // event. Add whole iterations (cycles + instructions) up to just
            // before the event; the last part runs normally. Identical state.
            if (__builtin_expect(npc < pc && pc - npc <= 32 && !trace, 0))
                spin_check(g, npc, max_instructions);
            // Native block (ARM, IWRAM/EWRAM) after a taken branch. It runs
            // only if it ends before the next event: same state as interpreting.
            if (__builtin_expect(jit, 0) && npc != pc + 4 && (((npc >> 24) - 2) <= 1 || ((npc >> 24) - 8) <= 1) && !g->brk &&
                (xl_want(g, npc) || (__builtin_expect((op & 0x0FFFF010) == 0x008FF000, 0) && xl_apc(g, npc)))) {   // T14: add pc, pc, Rm
                u32 jn, jx;
                u32 jpc = g->jit_arm(g, npc, g->next_event - g->tick_pending - g->ins_pending, left, &jn, &jx);
                if (xl_moved) { xl_moved = 0; g->brk = 1; npc = jpc; }   // T100
                if (jn) {
                    g->ins_pending += jn;
                    if (jx) GBA_CYC(g, jx);
                    npc = jpc;
                    left -= jn;
                    IPCAUSE(jpc);
                    if (g->xl_due) { g->xl_due = 0; loop_sync(g); }   // M3: event point after a native taken branch
                }
            }
            pc = npc;
#ifdef GBA_BRK_DEBUG
            if (!g->brk && !g->halted && !(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
                (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
                static int shown;
                if (shown++ < 5) printf("BRK_MISS pc=%08x ins=%llu cpsr=%08x IE=%04x IF=%04x\n", pc,
                                        (unsigned long long)g->instructions, g->cpsr, IO16(g, 0x200), IO16(g, 0x202));
            }
            if (!g->brk && g->halted) {
                static int shown2;
                if (shown2++ < 5) printf("HALT_MISS pc=%08x ins=%llu\n", pc, (unsigned long long)g->instructions);
            }
#endif
        } while (__builtin_expect(!g->brk, 1) && --left);
fn_out:
    st->pc = pc;
    st->valid_block = valid_block;
    st->fw = fw;
}

#ifdef ODSI_DEV
// DEV (XLVERIFY): interpret exactly n instructions from pc (no translator,
// no spin skip) and return the cycles they took; *end_pc = next pc.
u32 gba_verify_steps(gba_t *g, u32 pc, bool thumb, u32 n, u32 *end_pc)
{
    gba_fold(g);
    u64 c0 = g->cycles, i0 = g->instructions;
    fwin_t fw = { 0 };
    rstate_t st = { pc, 0, 0, fw, ~0ull, true, false };
    // M3: the native run may pass a due event (it is processed right after
    // the run's last taken branch); the replay must not process it inside.
    u32 ne_saved = g->next_event;
    g->next_event = 0xFFFFFFFFu;
    for (int guard = 0; guard < 64 && g->instructions - i0 < n; guard++) {
        g->brk = 0;
        st.left = n - (u32)(g->instructions - i0);
        if (thumb) run_thumb(g, &st); else run_arm(g, &st);
        gba_fold(g);
        thumb = (g->cpsr & F_T) != 0;
    }
    g->next_event = ne_saved;
    *end_pc = st.pc;
    return (u32)(g->cycles - c0);
}
#endif

#if defined(ARM9) && !defined(ODSI_DEV)
// T214: the interpreter syncs in the access: the same sync here, then the access runs in native code (Super Monkey Ball Jr: the read
// of the control after a DMA start, 23 per frame). n, x: counts not yet in g. 0: nothing done, ~0: synced, go on at *ppc.
// An IRQ that can be taken now, a frame end or a stop comes after this instruction, not before it: the instruction is done here by
// the interpreter; 1: then the caller's event point, 2: then gba_run (a frame ended or the run stops).
static u64 run_max;
__attribute__((naked, used, noinline, section(".late9"), target("arm"))) static void xl_due_place(void) { __asm__ volatile(".space 472"); }      // T351: the old place
__attribute__((section(".nwx"), noinline, long_call, target("arm"), optimize("Os"))) u32 xl_due(gba_t *g, u32 *ppc, u32 n, u32 x)
{
    u32 fr = g->frames, due = xl_iodue;
    xl_iodue = 0;
    if (due != g->tick_pending + g->ins_pending + n + x || g->brk || g->pipe_n || g->on_trace || g->hbl_lazy || g->halted || g->stop != STOP_NONE) return 0;
    g->ins_pending += n;
    if (x) GBA_CYC(g, x);
    gba_sync(g);
    if (g->frames == fr && g->stop == STOP_NONE && !(!(g->cpsr & F_I) && (IO16(g, 0x208) & 1) && gba_irq_pending(g))) { g->brk = 0; return ~0u; }
    rstate_t st = { *ppc, 1, *ppc, { NULL, 0, 0, 0 }, run_max, false, false };
    if (g->cpsr & F_T) run_thumb(g, &st); else run_arm(g, &st);
    *ppc = st.pc;
    g->brk = 1;
    return g->frames == fr && g->stop == STOP_NONE ? 1 : 2;
}
#endif

u32 gba_xlnoapc GBA_DTCMB, gba_xl_apck GBA_DTCMB;       // T14 (gba.h xl_apc)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlnoapc 0
#endif
u32 gba_xlnohas GBA_DTCMB;                       // A/B T24c: 1 = only tagged pcs (before)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlnohas 0
#endif
u32 gba_jit_noresume GBA_DTCMB;                   // A/B: 1 = native code only after a taken branch (old)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_jit_noresume 0
#endif
u32 gba_dbg_breaks;           // outer-loop passes (breaks): GBA_BREAKS, batch column
u32 gba_irq_count GBA_DTCMB;                      // v132: IRQs taken (batch column)
#ifdef ODSI_DEV
u32 gba_hle_ticks, gba_hle_calls, gba_hle_steps;   // DEV: bios_irq_hle time (prof_ticks units), calls, steps
u32 gba_hle_sync, gba_hle_zero, gba_pass_cat[8], gba_interp_bios;   // DEV: IRQ path breakdown
u32 gba_ptr[64][4], gba_ptr_n;
u32 gba_pass_ticks[8], gba_pass_t0, gba_pass_last = 8;   // DEV: time per pass by its start category (to the next pass start)          // DEV: pass trace at frame 1200: start pc, cpsr, pc after HLE, pc after jit_resume
#endif

// Resume in native code at *pc after a break (I/O access, sync, BIOS call),
// not only after the next taken branch. The interpreter's state here equals a
// block entry (no pending refill, no N flag); not with stale pipeline opcodes
// (pipe_n) or between the two halves of a Thumb BL. Same budget rule as the
// taken-branch hook. Returns the instructions run (*pc: where it stopped).
// Once per break: ITCM in release (GBA_HOTREL), main RAM in DEV.
static u32 bios_irq_fast(gba_t *g, u32 *ppc, u32 left);
#ifdef ODSI_DEV
u32 gba_xlnoev;                         // A/B: every event goes through gba_run (before T100)
#else
#define gba_xlnoev 0
#endif
// T100: an event point inside xlate_enter's loop: what loop_sync / gba_run's loop top / bios_irq_fast do between two native
// runs, without the way out and back (about 1000 cycles, 250 times per frame). n, x: the counts not yet in g; due: the last
// exit was a taken branch (event point). Returns the cycles to the next event (*ppc: where to go on, native), 0: leave to
// gba_run (brk set) for everything rare: frame end, stop, wait loops, a stack outside IWRAM.
static u64 run_max;                                          // T107: gba_run's instruction limit
u32 gba_hbi(gba_t *g, u32 p, u32 adv), gba_irq_go(gba_t *g, u32 *ppc);
// T245: a GBA takes an IRQ some cycles after its cause, and the instruction at work ends first. Here an IRQ comes at once, always before the
// next instruction. A loop that waits for one line (VCOUNT = 160) with a VBlank handler longer than this line then never saw it (James Pond
// Codename Robocod: black after the language choice). So: a load of VCOUNT that is next still runs before a VBlank or VCOUNT IRQ.
#if defined(ARM9)
#define IRQ_COLD __attribute__((noinline, long_call, optimize("Os"), section(".latez")))
#else
#define IRQ_COLD __attribute__((noinline))
#endif
IRQ_COLD static void irq_r12(gba_t *g) { if (gba_in_wait(g, g->r[14] - 4)) g->r[12] = 0x04000000; }   // in the stub, before its lr is set
#ifdef __NDS__
void gba_irq_poll2(gba_t *g, u32 *ppc) __attribute__((long_call));
__attribute__((naked, noinline, long_call, section(".latez"), target("thumb"))) void gba_irq_poll(gba_t *g, u32 *ppc) { __asm__ volatile("ldr r3, 1f\n bx r3\n .align 2\n1: .word gba_irq_poll2\n .space 208"); }      // T351: the old place and size
__attribute__((noinline, long_call, section(".nwx"), target("arm"), optimize("Os"))) void gba_irq_poll2(gba_t *g, u32 *ppc)
#else
IRQ_COLD void gba_irq_poll(gba_t *g, u32 *ppc)
#define gba_irq_poll2 gba_irq_poll
#endif
{
    u32 pc = *ppc, rd, a, n, hr = (pc >> 24) & 15;
    if (g->pipe_n || (hr != 3 && hr != 2 && hr < 8)) return;
    if (g->cpsr & F_T) {
        u32 op = rd16(g, pc, pc);
        if ((op & 0xF800) != 0x8800) return;                 // ldrh rd, [rb, #n]
        rd = op & 7; a = g->r[op >> 3 & 7] + (op >> 5 & 62); n = 2;
    } else {
        u32 op = rd32(g, pc, pc);
        if ((op & 0xFF7000F0) != 0xE15000B0) return;         // ldrh rd, [rn, #+-n]
        u32 o = (op >> 4 & 0xF0) | (op & 15), rn = op >> 16 & 15;
        rd = op >> 12 & 15; if (rd == 15 || rn == 15) return;
        a = g->r[rn] + (op >> 23 & 1 ? o : 0u - o); n = 4;
    }
    if (a != 0x04000006) return;
    g->r[rd] = g->vcount;
    g->instructions++;                                       // no time: it is part of the delay
    *ppc = pc + n; g->r[15] = pc + 3 * n;
}
// gba_irq_go, for a VBlank or VCOUNT IRQ or in a wait: the load above, then r12 as the handler sees it.
#ifdef __NDS__
__attribute__((naked, used, noinline, section(".latez"), target("thumb"))) static void gba_irq_pre_place(void) { __asm__ volatile(".space 68"); }      // T351: the old place
__attribute__((noinline, long_call, section(".nwx"), target("arm"), optimize("Os")))
#endif
u32 gba_irq_pre(gba_t *g, u32 *ppc)
{
    if (GBA_IRQ_LINE(g)) gba_irq_poll2(g, ppc);
    return gba_in_wait(g, *ppc) ? 0x04000000 : g->r[12];
}
GBA_HOTREL __attribute__((noinline)) u32 gba_xl_event(gba_t *g, u32 *ppc, u32 n, u32 x, bool due)
{
    u32 fr = g->frames;
    g->ins_pending += n;
    GBA_CYC(g, x);
    gba_fold(g);
    if (due && g->tick_pending >= g->next_event) {
        if (gba_hbi(g, g->tick_pending, 0) != 1) gba_sync(g);  // T125
    }
again:                                                       // T107: also gba_run's wait loop skip (wait_go), then its checks again
    g->brk = 1;
    if (g->stop != STOP_NONE || g->frames != fr) return 0;
    while (g->halted) {                                      // as gba_run: 16-cycle steps up to the event
        if (!gba_irq_pending(g)) {
            if (!IO16(g, 0x200)) return 0;
            gba_sync(g);
            if (g->stop != STOP_NONE || g->frames != fr) return 0;
            if (gba_irq_pending(g)) break;                   // T141: as gba_run
            u32 c = (g->next_event + 15) & ~15u, v = g->vcount;
            v = v < 160 ? 160 - v : 160 + 228 - v;
            if (g->line_cycle + c >= v * 1232) return 0;     // the step to VBlank: gba_run (its rule at the frame limit)
            if (g->tick_pending || !gba_hbi(g, c, c)) {
                gba_tick(g, c);
                g->cycles += c;
                g->next_event = gba_event_dist(g);
            }
            if (g->stop != STOP_NONE || g->frames != fr) return 0;
            if (!gba_irq_pending(g)) continue;
        }
        break;
    }
    g->halted = false;
    if (!(g->cpsr & F_I) && (IO16(g, 0x208) & 1) && gba_irq_pending(g)) {
        u32 d = gba_irq_go(g, ppc);
        if (d) return d;
        enter_irq(g, *ppc);
        *ppc = 0x18;
        g->brk = 0;
        if (!bios_irq_fast(g, ppc, 0x7FFFFFFF)) { g->brk = 1; return 0; }
        gba_fold(g);
    } else if (*ppc == g->spin_pc || *ppc == wait_pc) {
        if (!wait_go(g, ppc, run_max)) return 0;
        goto again;
    }
    if (g->tick_pending >= g->next_event) return 0;
    g->brk = 0;
    gba_dbg_breaks++;
    return g->next_event - g->tick_pending;
}

#if defined(ARM9) && !defined(ODSI_DEV)
#define JR_FN __attribute__((section(".itcm.text.gbarel"), target("thumb"), noinline, optimize("Os")))   // T142: rare since T100: ITCM (keeps the NWRAM layout), but small
#else
#define JR_FN
#endif
JR_FN static u32 jit_resume(gba_t *g, u32 *pc, bool thumb, u32 left)
{
    u32 a = *pc, key = thumb ? a | 1 : a;
    if (gba_jit_noresume || g->pipe_n || g->tick_pending >= g->next_event) return 0;
    if (!thumb && ((a >> 24) - 2) > 1 && ((a >> 24) - 8) > 1) return 0;   // ARM: RAM or Game Pak WS0
    // A block reached only by links can have code without a hot tag.
    // The full entry below still checks the source and the cycle budget.
    if (!xl_want(g, key) && (!gba_xl_has || !gba_xl_has(key))) return 0;
    if (thumb && (rd16(g, a, a) & 0xF800) == 0xF800) return 0;   // second half of a Thumb BL
    u32 jn, jx;
    u32 jpc = g->jit_arm(g, key, g->next_event - g->tick_pending, left, &jn, &jx);
    if (xl_moved) *pc = jpc;                                 // T100 (the caller reads the state again)
    if (!jn) return xl_moved && g->brk ? left : 0;
    g->ins_pending += jn;
    if (jx) GBA_CYC(g, jx);
    *pc = jpc;
    IPCAUSE(jpc);
    if (g->xl_due) { g->xl_due = 0; loop_sync(g); }   // M3: event point after a native taken branch
    if (g->brk) return left;   // v68: native code switched state or mode (brk): the outer loop restarts (IRQ check, new state)
    return jn;
}

// v93: the BIOS IRQ stub (gba_bios.c: 0x18 b 0x128; 0x128 stmfd sp!, {r0-r3, r12, lr};
// mov r0, #0x04000000; add lr, pc, #0; ldr pc, [r0, #-4]; 0x138 ldmfd sp!, {r0-r3, r12, lr};
// subs pc, lr, #4) in C, one instruction per step: the same state, counts and event points
// as exec_arm + the ARM loop tail (r15, ins_pending, fetch / refill costs, the event check
// after a taken branch, stop at brk or the instruction limit). Scenes with an IRQ per
// scanline spent most interpreter time here (FE8: 424 k of 553 k interpreted instructions).
u32 gba_noirqhle GBA_DTCMB;                        // A/B: the interpreter runs the stub (before v93)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_noirqhle 0
#endif
#if defined(ARM9) && defined(__NDS__)
// T245: bios_irq_hle is small now (-Os): this space (free) keeps the code after it at its place (cache sets).
__attribute__((section(".nwram.text.bios_irq_hle"), used, naked, noinline, target("arm"))) static void irq_hle_pad(void) { __asm__ volatile(".space 4"); }
#endif
// v133: in ITCM (release), ARM, -Os: the IRQ path ran it cold from NWRAM (I-cache
// misses after the game's native code: DSi DEV Jimmy Neutron ~450 cycles per BIOS step).
// v149k: the step-by-step stub is the rare path now (bios_irq_fast takes ~all IRQs): NWRAM;
// bios_irq_fast has its ITCM place (DSi A/B v149i: the fast path from NWRAM gained nothing).
GBA_NWS(bios_irq_hle) __attribute__((noinline, optimize("Os"))) static u32 bios_irq_hle(gba_t *g, u32 *ppc, u32 left)
{
    static const u8 rl[6] = { 0, 1, 2, 3, 12, 14 };
    u32 pc = *ppc, n = 0;
    for (;;) {
        u32 npc = pc + 4;
        g->r[15] = pc + 8;
        switch (pc) {
        case 0x18: npc = 0x128; break;
        case 0x128: {
            u32 start = g->r[13] - 24, a = start;
            g->r[13] = start;
            if ((start >> 24) == 3 && ((start + 20) >> 24) == 3) {   // v134: IWRAM stack (pipe_guard: never near 0x12C)
                for (int i = 0; i < 6; i++) {
                    CSIM(a, 1); g->mem_writes++;
                    *(u32a *)&g->iwram[a & 0x7FFC] = g->r[rl[i]]; gba_rmark(a); a += 4;
                }
            } else
            for (int i = 0; i < 6; i++) { pipe_guard_i(g, pc, a, 4, false); wr32(g, a, g->r[rl[i]]); a += 4; }
            GBA_CYC(g, t_data(g, start, 6, true, 0, pc));
            break;
        }
        case 0x12C: g->r[0] = 0x04000000; if (g->intrwait_active) irq_r12(g); break;
        case 0x130: g->r[14] = 0x138; break;
        case 0x134: {
            u32 a = 0x03FFFFFC, v = *(const u32a *)&g->iwram[0x7FFC];   // v134: = rot_read32 (IWRAM, aligned); r0 = 0x04000000 (gba_run's entry check)
            CSIM(a, 0);
            g->r[15] = v;
            GBA_CYC(g, t_data(g, a, 1, true, 1, pc));
            npc = v & ~3u;
            break;
        }
        case 0x138: {
            u32 start = g->r[13], a = start;
            g->r[13] = start + 24;
            if ((start >> 24) == 3 && ((start + 20) >> 24) == 3) {   // v134: IWRAM stack
                for (int i = 0; i < 6; i++) { CSIM(a, 0); g->r[rl[i]] = *(const u32a *)&g->iwram[a & 0x7FFC]; a += 4; }
            } else
            for (int i = 0; i < 6; i++) { g->r[rl[i]] = rd32(g, pc, a); a += 4; }
            GBA_CYC(g, t_data(g, start, 6, true, 1, pc));
            break;
        }
        case 0x13C: {
            u32 r = g->r[14] - 4;
            g->r[15] = r;
            { u32 v = g->spsr; g->nzcv = v; gba_set_mode(g, v & 0x1F); g->cpsr = v; }   // exception return (= set_cpsr, inline)
            g->bios_last = 0xE55EC002;
            npc = (g->cpsr & F_T) ? r & ~1u : r & ~3u;
            break;
        }
        default: *ppc = pc; return n;
        }
        g->ins_pending++;
        bool taken = !(npc == pc + 4 && !(g->cpsr & F_T));
        u32 fc = t_fetch(g, pc + 8, true);
        if (taken) fc += t_branch(g, npc, g->cpsr & F_T);
        if (fc > 1) GBA_CYC(g, fc - 1);
#ifdef ODSI_DEV
        if (taken && g->tick_pending + g->ins_pending >= g->next_event) {
            extern u32 gba_hle_sync; u32 t0 = g->prof_ticks ? g->prof_ticks() : 0;
            loop_sync(g);
            if (g->prof_ticks) gba_hle_sync += g->prof_ticks() - t0;
        }
#else
        if (taken && g->tick_pending + g->ins_pending >= g->next_event) loop_sync(g);
#endif
        pc = npc; n++;
        if (g->brk || !--left) break;
    }
    *ppc = pc;
    return n;
}

// v149i: the BIOS IRQ stub's entry (0x18 or 0x128 .. 0x134) or return (0x138, 0x13C) in one
// step: the costs of bios_irq_hle's steps added first (the same t_fetch / t_branch / t_data
// values), then the state changes in the same order. Only when bios_irq_hle would run all the
// steps without a stop: brk clear, left covers them, the stack in IWRAM, and no event check
// fires (bios_irq_hle checks after each taken branch; tick + ins only grow, so an end before
// next_event means no check fired). Else 0: bios_irq_hle (Jimmy Neutron: ~650 ARM9
// instructions per IRQ there, 7 % of the run). DEV A/B XLNOIRQFAST.
#ifdef ODSI_DEV
u32 gba_noirqfast;
#else
#define gba_noirqfast 0
#endif
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(ODSI_RIRQNW)
GBA_NWT3 GBA_ARMFN __attribute__((noinline, optimize("O2")))   // T125: rare now (gba_hbi); its ITCM room is gba_hbi's
#else
GBA_NWS(bios_irq_fast) GBA_ARMFN __attribute__((noinline, optimize("O2")))
#endif
static u32 bios_irq_fast(gba_t *g, u32 *ppc, u32 left)
{
    u32 pc = *ppc;
    if (gba_noirqfast || g->brk) return 0;
    const u32 s32 = g->ts32[0], fx = s32 > 1 ? s32 - 1 : 0;      // BIOS opcode fetch, no branch: fc - 1
    if (pc == 0x18 && left == 1) {                                // after a halt wake: only 0x18 b 0x128
        u32 c = s32 + g->tn32[0] + g->ts32[0] - 1;
        if (g->tick_pending + g->ins_pending + 1 + c >= g->next_event) return 0;
        g->r[15] = 0x20;
        g->ins_pending++;
        GBA_CYC(g, c);
        *ppc = 0x128;
        return 1;
    }
    if (pc == 0x18 || pc == 0x128) {
        u32 n = pc == 0x18 ? 5 : 4;
        u32 start = g->r[13] - 24;
        if (left < n || (start >> 24) != 3 || (start & 0x7FFF) > 0x7FE0) return 0;   // IWRAM, no wrap, not over 0x03007FFC (read after)
        u32 v = *(const u32a *)&g->iwram[0x7FFC], h = v & ~3u, hr = (h >> 24) & 15;
        if (h < 0x4000) return 0;                                 // handler in the BIOS area: slow path
        u32 c = g->tn32[3] + 5 * g->ts32[3] + 3 * fx              // 0x128 stmfd (6 words), 0x12C, 0x130
              + g->tn32[3] + 1 + s32 + g->tn32[hr] + g->ts32[hr] - 1;   // 0x134 ldr pc: load + refill at h
        if (pc == 0x18) c += s32 + g->tn32[0] + g->ts32[0] - 1;   // 0x18 b 0x128: refill
        if (g->tick_pending + g->ins_pending + n + c >= g->next_event) return 0;
        g->r[13] = start;
        u32 o = start & 0x7FFC;                                   // no wrap inside (checked above)
        u32 *w = (u32 *)(void *)&g->iwram[o];
        w[0] = g->r[0]; w[1] = g->r[1]; w[2] = g->r[2]; w[3] = g->r[3]; w[4] = g->r[12]; w[5] = g->r[14];
        g->mem_writes += 6;
        gba_rdirty_iw[o >> 8] = 0;                                 // = gba_rmark of the 6 words (1 or 2 pages)
        gba_rdirty_iw[(o + 20) >> 8] = 0;
#ifdef GBA_CACHESIM
        for (u32 i = 0; i < 6; i++) CSIM(start + 4 * i, 1);
#endif
        g->r[0] = 0x04000000;
        if (__builtin_expect(g->intrwait_active, 0)) irq_r12(g);  // T245
        g->r[14] = 0x138;
        CSIM(0x03FFFFFC, 0);
        g->r[15] = left > n ? h + 8 : v;                          // bios_irq_hle: the loop top at h, or the stop
        g->ins_pending += n;
        GBA_CYC(g, c);
        *ppc = h;
        return n;
    }
    if (pc == 0x138) {
        u32 start = g->r[13];
        if (left < 2 || (start >> 24) != 3 || (start & 0x7FFF) > 0x7FE8) return 0;   // IWRAM, no 32 KB wrap
        u32 sp = g->spsr, t = sp & F_T, ret = *(const u32a *)&g->iwram[(start + 20) & 0x7FFC] - 4;
        u32 npc = t ? ret & ~1u : ret & ~3u, hr = (npc >> 24) & 15;
        if (!t && npc == 0x140) return 0;                         // no branch: slow path
        u32 c = g->tn32[3] + 5 * g->ts32[3] + 1 + fx              // 0x138 ldmfd (6 words)
              + s32 + (t ? g->tn16[hr] + g->ts16[hr] : g->tn32[hr] + g->ts32[hr]) - 1;   // 0x13C subs pc: refill
        if (g->tick_pending + g->ins_pending + 2 + c >= g->next_event) return 0;
        g->r[13] = start + 24;
        const u32 *w = (const u32 *)(const void *)&g->iwram[start & 0x7FFC];
        g->r[0] = w[0]; g->r[1] = w[1]; g->r[2] = w[2]; g->r[3] = w[3]; g->r[12] = w[4]; g->r[14] = w[5];
#ifdef GBA_CACHESIM
        for (u32 i = 0; i < 6; i++) CSIM(start + 4 * i, 0);
#endif
        g->r[15] = ret;
        g->nzcv = sp; gba_set_mode(g, sp & 0x1F); g->cpsr = sp;  // sets brk: bios_irq_hle stops here too
        g->bios_last = 0xE55EC002;
        g->ins_pending += 2;
        GBA_CYC(g, c);
        *ppc = npc;
        return 2;
    }
    return 0;
}

#if defined(ODSI_IPROF) || defined(ODSI_DEV)
GBA_WARM            // v152c (review D1): the profiler build needs the ITCM room. DEV too: its run-time knobs
                    // filled ITCM, so the load/store stubs went to main RAM (DEV fps far too low; T57)
#else
GBA_NWT4
#endif
void gba_run(gba_t *g, u32 max_frames, u64 max_instructions)
{
    u32 pc = g->r[15];
    run_max = max_instructions;
    g->nzcv = g->cpsr;                  // flags live in nzcv during the run
    u32 valid_block = ~pc;          // forces a check on the first instruction
    const bool trace = g->on_insn != NULL;
    const bool jit = g->jit_arm != NULL && !trace;   // block translator
    fwin_t fw = { NULL, 0, 0, 0 };
    gba_sync(g);
    while (g->stop == STOP_NONE) {
        bool woke = false;
        if (g->frames >= max_frames || g->instructions >= max_instructions) {
            stop(g, STOP_FRAMES, pc, 0, "frame or instruction limit reached");
            break;
        }
        if (g->halted && gba_irq_pending(g)) { g->halted = false; }   // T81: limits just checked, no extra pass; v123: IE & IF already set: no sleep
        if (g->halted) {
            if (IO16(g, 0x200) == 0) {
                stop(g, STOP_HALT_FOREVER, pc, 0, "halt with IE=0: no IRQ can wake the CPU");
                break;
            }
            // Halt runs in 16-cycle steps. No IRQ flag can change before the
            // next event, so skip the steps up to the event in one call.
            PROF_T0;
            g->phase = GBA_PH_HALT;
            g->in_loop_sync = 1;
            gba_sync(g);
            if (gba_irq_pending(g)) { g->in_loop_sync = 0; continue; }   // T141: the sync (cycles of a sound DMA in the halt) reached an IRQ: awake now, not at the next event
            u32 k = (g->next_event + 15) / 16;
            gba_tick(g, 16 * k);
            g->in_loop_sync = 0;
            g->cycles += 16 * k;
            g->next_event = gba_event_dist(g);
#ifdef PROF_ON
            if (g->prof_ticks) { g->prof_halt += g->prof_ticks() - t0; g->prof_halts++; }
#endif
            if (gba_irq_pending(g)) { g->halted = false; woke = g->frames >= max_frames; }   // T81: one-instruction pass only at the frame limit
            else continue;
        }
        if (!(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
            (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
            if (trace || woke || g->pipe_n || gba_noirqhle || max_instructions - g->instructions < 0x10000 || !gba_irq_go(g, &pc)) {   // T126
                enter_irq(g, pc);
                pc = 0x18;
            }
        }
        if ((pc == g->spin_pc || pc == wait_pc) && !woke && !trace && wait_go(g, &pc, max_instructions)) continue;   // T92: a wait loop up to its next event
        // Inner loop. IRQ, halt and limit state change only at an event,
        // an I/O access, a CPSR/mode change, a BIOS call or a stop; each of
        // these sets g->brk. So the checks above run once per break, not
        // once per instruction (identical result, see check.sh).
        g->brk = 0;
        gba_dbg_breaks++;                               // v132: release too (batch column: passes per frame)
        g->phase = GBA_PH_INTERP;                       // sampled by the DEV phase profiler
        IPCAUSE(0);                                     // IPROF: re-entry after a break (I/O, IRQ, halt, sync)
        // After a halt step (its tick may reach the frame limit) the old
        // loop checked the limits again after one instruction: keep that.
        u64 room = max_instructions - g->instructions;
        u32 left = woke ? 1 : (room > 0x7FFFFFFFu ? 0x7FFFFFFFu : (u32)room);
        bool thumb = g->cpsr & F_T;                     // only BX changes it here (sets brk)
#ifdef ODSI_DEV
        u32 *ptr = NULL;
        if (g->frames == 1200 && gba_ptr_n < 64) { ptr = gba_ptr[gba_ptr_n++]; ptr[0] = pc; ptr[1] = cpsr_full(g); ptr[2] = ptr[3] = 0xEEEEEEEE; }
{
        u32 cat = pc == 0x18 ? 0 : (pc >= 0x128 && pc < 0x140) ? (pc >= 0x138 ? 2 : 1) : pc < 0x4000 ? 7 :
                  (pc >> 24) == 3 ? (thumb ? 4 : 3) : (pc >> 24) >= 8 ? (thumb ? 6 : 5) : 7;
        gba_pass_cat[cat]++;
        if (g->prof_ticks) { u32 t = g->prof_ticks(); if (gba_pass_last < 8) gba_pass_ticks[gba_pass_last] += t - gba_pass_t0; gba_pass_t0 = t; gba_pass_last = cat; }
        }
#endif
        if (trace) {                                    // trace: one instruction per inner run
            g->on_insn(g->ctx, pc, thumb ? rd16(g, pc, pc) : rd32(g, pc, pc), cpsr_full(g));
            left = 1;
        }
        // Resume in native code at the pc after a break (I/O access, sync,
        // BIOS call), not only after the next taken branch. The interpreter's
        // state here equals a block entry (no pending refill, no N flag);
        // not with stale pipeline opcodes (pipe_n) or between the two halves
        // of a Thumb BL. Same budget rule as the taken-branch hook.
        // v93: the BIOS IRQ stub without the interpreter (entry: 0x18..0x134, return: 0x138, 0x13c).
        // v152a (review E6): the HLE's 0x134 (ldr pc, [r0, #-4]) uses r0 = 0x04000000 from 0x12C: an
        // entry at 0x130 / 0x134 with another r0 runs the BIOS stub in the interpreter.
        if (!thumb && !trace && pc < 0x140 && pc >= 0x18 && !g->pipe_n && !gba_noirqhle &&
            (pc == 0x18 || (pc >= 0x128 && !(pc & 3) && (pc - 0x130 > 4 || g->r[0] == 0x04000000))) && (g->cpsr & 0x1F) == M_IRQ) {
#ifdef ODSI_DEV
            u32 ht0 = g->prof_ticks ? g->prof_ticks() : 0;
            u32 hn = bios_irq_fast(g, &pc, left); if (!hn) hn = bios_irq_hle(g, &pc, left);
            if (g->prof_ticks) { extern u32 gba_hle_ticks, gba_hle_calls, gba_hle_steps; gba_hle_ticks += g->prof_ticks() - ht0; gba_hle_calls++; gba_hle_steps += hn; }
            if (!hn) gba_hle_zero++;
            if (ptr) ptr[2] = pc | (g->brk ? 0x80000000u : 0);
#else
            u32 hn = bios_irq_fast(g, &pc, left); if (!hn) hn = bios_irq_hle(g, &pc, left);
#endif
            if (hn) {
                gba_fold(g);
                if (g->brk || hn >= left || (g->cpsr & F_T)) continue;   // loop top: limits, IRQ, new state
                left -= hn;
            }
        }
        if (jit && !woke) {
            u32 jn = jit_resume(g, &pc, thumb, left);
#ifdef ODSI_DEV
            if (ptr) ptr[3] = pc | (g->brk ? 0x80000000u : 0) | (jn ? 0 : 0x40000000u);
#endif
            if (jn) {
                left -= jn;
                if (!left || (pc == wait_pc && !gba_xl_has(thumb ? pc | 1 : pc))) { gba_fold(g); continue; }   // T189: native code came to a known wait loop that is not native: skip it now, not after a pass
            }
            if (xl_moved) { xl_moved = 0; thumb = g->cpsr & F_T; }   // T100: another place, maybe another state
        }
        if (fw.gen != g->rom_gen) fw.lim = 0;           // a ROM page load (sets brk) may evict
        {
            rstate_t st = { pc, left, valid_block, fw, max_instructions, trace, jit };
#ifdef ODSI_DEV
            if (pc < 0x4000) gba_interp_bios++;
#endif
            if (thumb) run_thumb(g, &st); else run_arm(g, &st);
            pc = st.pc;
            valid_block = st.valid_block;
            fw = st.fw;
        }
        gba_fold(g);
    }
    // end of run
    gba_fold(g);
    gba_sync(g);
    g->cpsr = cpsr_full(g);             // publish the flags
    g->r[15] = pc;
}
