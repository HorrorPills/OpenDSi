// OpenDSi GBA core: ARM7TDMI interpreter (ARMv4T, ARM + Thumb). Clean-room.
// Instruction encodings from the public GBATEK "ARM CPU Reference".
#include <stdio.h>
#include <string.h>
#include "gba.h"
#include "gba_timing.h"

static u16 cond_lut[16];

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
GBA_HOTREL void gba_set_mode(gba_t *g, u32 mode)
{
    g->brk = 1;
    u32 old = g->cpsr & 0x1F;
    int ob = bank_of(old), nb = bank_of(mode);
    if (ob != nb) {
        g->bank_r13[ob] = g->r[13];
        g->bank_r14[ob] = g->r[14];
        g->bank_spsr[ob] = g->spsr;
        if (ob == 1 || nb == 1) {                       // FIQ r8-r12
            for (int i = 0; i < 5; i++) {
                if (ob == 1) { g->fiq_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->usr_r8_12[i]; }
                if (nb == 1) { g->usr_r8_12[i] = g->r[8 + i]; g->r[8 + i] = g->fiq_r8_12[i]; }
            }
        }
        g->r[13] = g->bank_r13[nb];
        g->r[14] = g->bank_r14[nb];
        g->spsr = g->bank_spsr[nb];
    }
    g->cpsr = (g->cpsr & ~0x1Fu) | (mode & 0x1F);
}

static inline u32 cpsr_full(const gba_t *g) { return (g->cpsr & 0x0FFFFFFFu) | (g->nzcv & 0xF0000000u); }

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
static void enter_irq(gba_t *g, u32 next_pc)
{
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
        return pc;
    return g->r[15];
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

GBA_HOTREL static void fwin_fill(gba_t *g, fwin_t *w, u32 pc)   // release ITCM; DEV main RAM (the DEV ITCM is full, v28)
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
static u32 spin_cpc, spin_cC;
GBA_NWTAIL void *gba_spin_state(u32 i, u32 *n) { *n = 4; return i ? &spin_cC : &spin_cpc; }   // savestate (gba_state.c)
// No IRQ pending: an event at the loop branch (loop_sync before the check)
// can raise one; it is taken at the next break, so no skip may come first.
static inline bool spin_clean(gba_t *g, u32 npc, u32 C)
{
    return !gba_spin_noclean && C && npc == spin_cpc && C == spin_cC && !(IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
}
u32 gba_spin_notimer;                   // A/B: 1 = timer delay loops run every pass

static bool spin_timer(gba_t *g, u32 npc, u64 max_instructions)
{
    if (!(g->cpsr & F_T) || gba_spin_notimer) return false;
    u32 op = rd16(g, npc, npc);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    u32 cmp = rd16(g, npc, npc + 2), br = rd16(g, npc, npc + 4);
    if (rd == rb || (cmp & 0xFF00) != (0x2800 | rd << 8) || (br != 0xD9FC && br != 0xD3FC)) return false;
    u32 a = g->r[rb] + ((op >> 6) & 31) * 2;
    if ((a & ~0xCu) != 0x04000100) return false;            // TM0..TM3 counter
    u32 n = (a >> 2) & 3;
    u16 ctl = IO16(g, 0x102 + 4 * n);
    if (!(ctl & 0x80) || (n > 0 && (ctl & 4))) return false;
    bool one = g->spin_pc == npc && g->instructions - g->spin_ins == 3 &&
               g->epoch - g->spin_epoch == 1 && g->mem_writes == g->spin_writes;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->spin_writes = g->mem_writes;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    u32 limit = (cmp & 0xFF) + (br == 0xD9FC);               // loop ends when counter >= limit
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
    if (g->on_trace) g->on_trace(g->ctx, 2, npc, k, C);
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
u32 gba_spin_novbl2;                    // A/B (v111): the adds/ands/cmp form uses the general skip only
u32 gba_vbl_dist(gba_t *g, bool set);   // gba_mem.c
static bool spin_vblank(gba_t *g, u32 npc, u64 max_instructions)
{
    if (!(g->cpsr & F_T) || gba_spin_novbl) return false;
    u32 op = rd16(g, npc, npc);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    if (g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000004) return false;   // v116: not DISPSTAT: no more reads (Virtual Kasparov 08000932 polls IF)
    u32 ts = rd16(g, npc, npc + 2), br = rd16(g, npc, npc + 4), rm, n = 3;
    if ((ts & 0xFFC0) == 0x4200 && (br == 0xD0FC || br == 0xD1FC)) {   // TST; BEQ/BNE to the LDRH
        u32 t1 = ts & 7, t2 = (ts >> 3) & 7;
        if (t1 == rd && t2 != rd) rm = t2;
        else if (t2 == rd && t1 != rd) rm = t1;
        else return false;
    } else if (!gba_spin_novbl2 && (ts & 0xFFC0) == 0x1C00 && br == (0x4000u | rd << 3 | (ts & 7))) {   // v116: cheap tests first (Kasparov: 2 reads per check)
        // v111: ldrh rd, [rb]; adds rx, rm, #0; ands rx, rd; cmp rx, #0;
        // beq/bne to the LDRH (agbcc "while (!(REG_DISPSTAT & mask))";
        // Iridion 3D 08004e8e / 08004e9c): rx is set again each pass.
        u32 c = rd16(g, npc, npc + 6), b2 = rd16(g, npc, npc + 8), rx = ts & 7;
        rm = (ts >> 3) & 7;
        if ((ts & 0xFFC0) != 0x1C00 || br != (0x4000 | rd << 3 | rx) || c != (0x2800 | rx << 8) ||
            (b2 != 0xD0FA && b2 != 0xD1FA) || rx == rd || rx == rb || rx == rm) return false;
        br = b2 == 0xD0FA ? 0xD0FC : 0xD1FC;                 // the same loop condition as the TST form
        n = 5;
    } else return false;
    if (rd == rb || rm == rb || rm == rd) return false;
    if (g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000004 || g->r[rm] != 1) return false;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && g->instructions - g->spin_ins == n &&
               (n == 3 ? g->epoch - g->spin_epoch == 1 : g->epoch - g->spin_epoch <= 1 ||   // v111 form: its pass may change nothing
                spin_clean(g, npc, C)) &&
               g->mem_writes == g->spin_writes;
    if (one && !gba_spin_noclean) { spin_cpc = npc; spin_cC = C; }
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->spin_writes = g->mem_writes;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    u32 t_exit = gba_vbl_dist(g, br == 0xD0FC);              // BEQ: loops while the flag is 0
#ifdef GBA_IORHIST
    { extern u32 gba_svb[8], gba_sck_on; if (gba_sck_on) gba_svb[!one ? 0 : !C ? 1 : !t_exit ? 2 : (g->tick_pending + 1 >= t_exit) ? 3 : (g->tick_pending + C >= g->next_event) ? 4 : 5]++; }
#endif
    if (!one || !C || !t_exit) return true;
    u32 p = g->tick_pending;
    if (p + 1 >= t_exit || p + (gba_spin_noclean ? 2 * C : C) >= g->next_event) return true;
    u32 k = (t_exit - 1 - p) / C;                            // pass k reads before p + k*C < t_exit
    u32 ke = (g->next_event - 1 - p) / C - gba_spin_noclean;   // v139: up to the event (exact; was one real pass left before it)
    if (ke < k) k = ke;
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * n >= room) k = room > 2 * n ? (u32)((room - 1) / n) - 1 : 0;
    if (!k) return true;
    if (g->on_trace) g->on_trace(g->ctx, 2, npc, k, C);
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
u32 gba_vcnt_dist(gba_t *g, u32 k, u32 c);   // gba_mem.c
GBA_NWS(spin_vcount) __attribute__((noinline)) static bool spin_vcount(gba_t *g, u32 npc, u64 max_instructions)
{
    if (!(g->cpsr & F_T) || gba_spin_novcnt) return false;
    u32 op = rd16(g, npc, npc);
    if ((op & 0xF800) != 0x8800) return false;              // LDRH rd, [rb, #imm]
    u32 rd = op & 7, rb = (op >> 3) & 7;
    if (rd == rb || g->r[rb] + ((op >> 6) & 31) * 2 != 0x04000006) return false;   // VCOUNT
    u32 cmp = rd16(g, npc, npc + 2), br = rd16(g, npc, npc + 4), c = (br >> 8) & 15;
    if ((cmp & 0xFF00) != (0x2800 | rd << 8) || (br & 0xF0FF) != 0xD0FC || c == 6 || c == 7 || c >= 0xE) return false;
    const u32 n = 3;
    u32 C = (u32)(g->cycles - g->spin_cycles);
    bool one = g->spin_pc == npc && g->instructions - g->spin_ins == n &&
               (g->epoch - g->spin_epoch <= 1 || spin_clean(g, npc, C)) &&   // a VCOUNT read may not count an epoch
               g->mem_writes == g->spin_writes;
    if (one && !gba_spin_noclean) { spin_cpc = npc; spin_cC = C; }
    g->spin_pc = npc;                                        // next pass: measured from here
    g->spin_epoch = g->epoch;
    g->spin_writes = g->mem_writes;
    g->spin_cycles = g->cycles;
    g->spin_ins = g->instructions;
    if (!one || !C) return true;
    u32 t_exit = gba_vcnt_dist(g, cmp & 0xFF, c);           // v143: only when a skip can follow (was every pass: MKDA 4.5 %)
    if (!t_exit) return true;
    u32 p = g->tick_pending;
    if (p + 1 >= t_exit || p + (gba_spin_noclean ? 2 * C : C) >= g->next_event) return true;
    u32 k = (t_exit - 1 - p) / C;                            // pass k reads before p + k*C < t_exit
    u32 ke = (g->next_event - 1 - p) / C - gba_spin_noclean;   // v139: up to the event (exact; was one real pass left before it)
    if (ke < k) k = ke;
    u64 room = max_instructions - g->instructions;
    if ((u64)(k + 1) * n >= room) k = room > 2 * n ? (u32)((room - 1) / n) - 1 : 0;
    if (!k) return true;
    if (g->on_trace) g->on_trace(g->ctx, 2, npc, k, C);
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

// Spin-loop skip (called on a short backward branch). A loop that came back
// to the same target with the same registers and flags, no write and no
// event in between, repeats identically until the next event: add whole
// iterations (cycles + instructions) up to just before it. Identical state.
#ifdef GBA_IORHIST
u32 gba_sck_pc[64], gba_sck_n[64], gba_sck_on;  // Mac probe: spin_check calls per loop address
u32 gba_svb[8];                         // Mac probe: spin_vblank outcomes
#endif
u32 gba_spin_io8;                       // A/B SPINIO8: an I/O poll whose registers changed (a new VCOUNT value) keeps the old snapshot up to 8 passes (before v125)
u32 gba_spin_old8;                      // A/B: a mismatch keeps the old snapshot up to 8 passes also when only memory changed (old)
GBA_NWS(spin_check) GBA_WARM static void spin_check(gba_t *g, u32 npc, u64 max_instructions)
{
#ifdef GBA_IORHIST
    if (gba_sck_on) for (int i = 0; i < 64; i++) if (gba_sck_pc[i] == npc || !gba_sck_n[i]) { gba_sck_pc[i] = npc; gba_sck_n[i]++; break; }
#endif
    gba_fold(g);
    if (spin_timer(g, npc, max_instructions)) return;
    if (spin_vblank(g, npc, max_instructions)) return;
    if (spin_vcount(g, npc, max_instructions)) return;
    bool regs = npc == g->spin_pc && cpsr_full(g) == g->spin_cpsr;
    for (int i = 0; i < 15 && regs; i++)
        regs = g->r[i] == g->spin_r[i];
    bool same = regs && g->epoch == g->spin_epoch && g->mem_writes == g->spin_writes;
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
            u32 k = (lim - g->tick_pending - 1) / C;
            u64 room = max_instructions - g->instructions;
            if ((u64)k * n >= room) k = room > n ? (u32)((room - 1) / n) : 0;
            if (k) {
                if (g->on_trace) g->on_trace(g->ctx, 2, npc, k, C);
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
    if (!same && npc == g->spin_pc && gba_spin_old8 && ++g->spin_miss < 8)
        return;
    g->spin_miss = 0;
    g->spin_pc = npc;
    g->spin_epoch = g->epoch;
    g->spin_writes = g->mem_writes;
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
GBA_HOT static void loop_sync(gba_t *g)
{
    u32 t0 = g->prof_ticks ? g->prof_ticks() : 0;
    g->in_loop_sync = 1;
    gba_sync(g);
    g->in_loop_sync = 0;
    if (g->prof_ticks) { g->prof_sync += g->prof_ticks() - t0; g->prof_events++; }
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
// M4AFAST builds: the lean mixer path needs ~2.5 KB of ITCM; run_thumb at a
// smaller optimisation level gives it (Thumb interpreter: ~1.8 % of DSi time).
#if defined(ODSI_M4AFAST) && !defined(ODSI_DEV) && defined(ARM9)
#ifndef ODSI_RT_OPT
#define ODSI_RT_OPT "O2"
#endif
__attribute__((optimize(ODSI_RT_OPT)))
#endif
GBA_HOT static void run_thumb(gba_t *g, rstate_t *st)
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
            static const void *const thumb_tab[256] = {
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
            if (__builtin_expect(npc < pc && pc - npc <= 32 && !trace, 0))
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
            if (__builtin_expect(jit, 0) && npc != pc + 4 && (((npc >> 24) - 2) <= 1 || ((npc >> 24) - 8) <= 1) && !g->brk && xl_want(g, npc)) {
                u32 jn, jx;
                u32 jpc = g->jit_arm(g, npc, g->next_event - g->tick_pending - g->ins_pending, left, &jn, &jx);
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

u32 gba_jit_noresume;                   // A/B: 1 = native code only after a taken branch (old)
u32 gba_dbg_breaks;                     // outer-loop passes (breaks): GBA_BREAKS, batch column
u32 gba_irq_count;                      // v132: IRQs taken (batch column)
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
GBA_HOTREL static u32 jit_resume(gba_t *g, u32 *pc, bool thumb, u32 left)
{
    u32 a = *pc, key = thumb ? a | 1 : a;
    if (gba_jit_noresume || g->pipe_n || g->tick_pending >= g->next_event) return 0;
    if (!thumb && ((a >> 24) - 2) > 1 && ((a >> 24) - 8) > 1) return 0;   // ARM: RAM or Game Pak WS0
    if (!xl_want(g, key) || (thumb && (rd16(g, a, a) & 0xF800) == 0xF800)) return 0;
    u32 jn, jx;
    u32 jpc = g->jit_arm(g, key, g->next_event - g->tick_pending, left, &jn, &jx);
    if (!jn) return 0;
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
u32 gba_noirqhle;                        // A/B: the interpreter runs the stub (before v93)
// v133: in ITCM (release), ARM, -Os: the IRQ path ran it cold from NWRAM (I-cache
// misses after the game's native code: DSi DEV Jimmy Neutron ~450 cycles per BIOS step).
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(ODSI_RIRQNW)
__attribute__((section(".itcm.text.irqhle"), target("arm"), noinline, optimize("Os"))) static u32 bios_irq_hle(gba_t *g, u32 *ppc, u32 left)
#else
GBA_NWS(bios_irq_hle) __attribute__((noinline)) static u32 bios_irq_hle(gba_t *g, u32 *ppc, u32 left)
#endif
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
            for (int i = 0; i < 6; i++) { pipe_guard(g, pc, a, 4, false); wr32(g, a, g->r[rl[i]]); a += 4; }
            GBA_CYC(g, t_data(g, start, 6, true, 0, pc));
            break;
        }
        case 0x12C: g->r[0] = 0x04000000; break;
        case 0x130: g->r[14] = 0x138; break;
        case 0x134: {
            u32 a = 0x03FFFFFC, v = *(const u32a *)&g->iwram[0x7FFC];   // v134: = rot_read32 (IWRAM, aligned)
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

GBA_HOT void gba_run(gba_t *g, u32 max_frames, u64 max_instructions)
{
    u32 pc = g->r[15];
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
        if (g->halted && gba_irq_pending(g)) { g->halted = false; woke = true; }   // v123: IE & IF already set: no sleep
        if (g->halted) {
            if (IO16(g, 0x200) == 0) {
                stop(g, STOP_HALT_FOREVER, pc, 0, "halt with IE=0: no IRQ can wake the CPU");
                break;
            }
            // Halt runs in 16-cycle steps. No IRQ flag can change before the
            // next event, so skip the steps up to the event in one call.
            u32 t0 = g->prof_ticks ? g->prof_ticks() : 0;
            g->phase = GBA_PH_HALT;
            g->in_loop_sync = 1;
            gba_sync(g);
            u32 k = (g->next_event + 15) / 16;
            gba_tick(g, 16 * k);
            g->in_loop_sync = 0;
            g->cycles += 16 * k;
            g->next_event = gba_event_dist(g);
            if (g->prof_ticks) { g->prof_halt += g->prof_ticks() - t0; g->prof_halts++; }
            if (gba_irq_pending(g)) { g->halted = false; woke = true; }
            else continue;
        }
        if (!(g->cpsr & F_I) && (IO16(g, 0x208) & 1) &&
            (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) {
            enter_irq(g, pc);
            pc = 0x18;
        }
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
        const bool thumb = g->cpsr & F_T;               // only BX changes it here (sets brk)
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
        if (!thumb && !trace && pc < 0x140 && pc >= 0x18 && !g->pipe_n && !gba_noirqhle &&
            (pc == 0x18 || (pc >= 0x128 && !(pc & 3))) && (g->cpsr & 0x1F) == M_IRQ) {
#ifdef ODSI_DEV
            u32 ht0 = g->prof_ticks ? g->prof_ticks() : 0;
            u32 hn = bios_irq_hle(g, &pc, left);
            if (g->prof_ticks) { extern u32 gba_hle_ticks, gba_hle_calls, gba_hle_steps; gba_hle_ticks += g->prof_ticks() - ht0; gba_hle_calls++; gba_hle_steps += hn; }
            if (!hn) gba_hle_zero++;
            if (ptr) ptr[2] = pc | (g->brk ? 0x80000000u : 0);
#else
            u32 hn = bios_irq_hle(g, &pc, left);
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
                if (!left) { gba_fold(g); continue; }
            }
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
