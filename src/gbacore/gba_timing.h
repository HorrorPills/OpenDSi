// OpenDSi GBA core: memory and instruction timing. Clean-room, from GBATEK
// ("GBA Memory Map: Waitstates", "GBA System Control: WAITCNT", "ARM CPU
// Instruction Cycle Times").
//
// Model (all costs in GBA cycles):
//  - Access cost per region and bus width: N (non-sequential) and S
//    (sequential). 16-bit bus regions (EWRAM, palette, VRAM, Game Pak) need
//    two accesses for 32 bits: N32 = N16 + S16, S32 = 2 * S16.
//  - Opcode fetch: S; N after a branch or (prefetch off) after a data access.
//  - Branch / pipeline refill: N + S of the target region.
//  - Data: one N access (+ S for each further word of LDM/STM/PUSH/POP);
//    loads +1 internal cycle.
//  - Game Pak prefetch (WAITCNT bit 14): while the CPU does not use the Game
//    Pak bus (internal cycles, data access to other regions, opcode reads
//    from the buffer), the buffer reads the next opcode halfwords from the
//    Game Pak, one per S16, up to 8. An opcode in the buffer costs 1 cycle.
//    A half-read halfword costs the rest of its S16. A Game Pak data access
//    or a branch empties the buffer.
#ifndef ODSI_GBA_TIMING_H
#define ODSI_GBA_TIMING_H

#include "gba.h"

// Out of line on the DS (one copy in ITCM; inlined into every interpreter
// handler they overflowed ITCM by 13.7 KB).
#if defined(ARM9)
#define GBA_TIMING_FN static GBA_HOT __attribute__((noinline))
#else
#define GBA_TIMING_FN static inline
#endif

static inline bool t_cart(u32 a) { return ((a >> 24) - 8) < 6; }   // Game Pak ROM WS0-WS2

// Recompute the cost tables from WAITCNT (reset and WAITCNT writes).
static inline void gba_timing_update(gba_t *g)
{
    static const u8 first[4] = { 4, 3, 2, 8 };
    u16 w = IO16(g, 0x204);
    for (int r = 0; r < 16; r++) {
        u8 n = 1, s = 1, w16 = 0;                 // w16: 16-bit bus
        switch (r) {
        case 0x2: n = s = 3; w16 = 1; break;      // EWRAM: 2 wait states (WAITCNT2 default)
        case 0x5: case 0x6: w16 = 1; break;       // palette, VRAM
        case 0x8: case 0x9: n = 1 + first[(w >> 2) & 3]; s = (w & 0x10) ? 2 : 3; w16 = 1; break;
        case 0xA: case 0xB: n = 1 + first[(w >> 5) & 3]; s = (w & 0x80) ? 2 : 5; w16 = 1; break;
        case 0xC: case 0xD: n = 1 + first[(w >> 8) & 3]; s = (w & 0x400) ? 2 : 9; w16 = 1; break;
        case 0xE: case 0xF: n = s = 1 + first[w & 3]; break;   // SRAM (8-bit bus)
        }
        g->tn16[r] = n; g->ts16[r] = s; g->tns16[r] = (u8)(n + s);
        g->tn32[r] = w16 ? n + s : n;
        g->ts32[r] = w16 ? 2 * s : s;
    }
    g->pf_en = (w >> 14) & 1;
    g->pf_cap0 = (u8)(8 * g->ts16[8]);
    g->pf_nx0 = (u8)(g->tn16[8] - g->ts16[8]);
    g->t_epoch++;
    for (int z = 0; z <= 32; z++) g->mtab[z] = (u8)(z >= 24 ? 1 : z >= 16 ? 2 : z >= 8 ? 3 : 4);   // = t_mul_m
}

// FAST MODEL (magic branch, PLAN_MAGIC.md): no prefetch buffer state.
//  - Opcode fetch (always sequential): Game Pak code with prefetch enabled
//    (WAITCNT bit 14): 1 cycle per halfword (Thumb 1, ARM 2). Otherwise S of
//    the code region (ts16 / ts32). No N fetch after a data access or DMA.
//  - Branch refill: N + S of the target (unchanged).
//  - Data: N of the region, S for further words, + internal cycles; no side
//    effects (no buffer, no t_nseq).
// pf_c / t_nseq stay in gba_t (unused). The translator (xlate.c) charges the
// same cycles: T_SM1 = fetch cost - 1 per instruction.
static inline void t_pf_run(gba_t *g, u32 code, u32 n) { (void)g; (void)code; (void)n; }

// Opcode fetch at pc (sequential flow). Returns its cost.
GBA_TIMING_FN u32 t_fetch(gba_t *g, u32 pc, bool w32)
{
    u32 r = (pc >> 24) & 15;
    if (g->pf_en && t_cart(pc)) return w32 ? 2 : 1;
    return w32 ? g->ts32[r] : g->ts16[r];
}

// Inline form of t_fetch for one Thumb opcode (the interpreter's hot path).
static inline __attribute__((always_inline)) u32 t_fetch16_inl(gba_t *g, u32 pc)
{
    u32 r = (pc >> 24) & 15;
    return (g->pf_en && r - 8 < 6) ? 1 : g->ts16[r];
}

// Pipeline refill at a branch target: N + S.
GBA_TIMING_FN u32 t_branch(gba_t *g, u32 target, bool thumb)
{
    u32 r = (target >> 24) & 15;
    return thumb ? g->tn16[r] + g->ts16[r] : g->tn32[r] + g->ts32[r];
}

// Data access: cnt accesses at a (first N, then S), width 32 or 16/8 bits,
// plus icyc internal cycles. code = pc of the instruction. Returns the cost.
GBA_TIMING_FN u32 t_data(gba_t *g, u32 a, u32 cnt, bool w32, u32 icyc, u32 code)
{
    (void)code;
    u32 r = (a >> 24) & 15;
    return (w32 ? g->tn32[r] : g->tn16[r]) + (cnt - 1) * (w32 ? g->ts32[r] : g->ts16[r]) + icyc;
}

// Internal cycles only (MUL, register shift).
GBA_TIMING_FN u32 t_icyc(gba_t *g, u32 code, u32 n)
{
    (void)g; (void)code;
    return n;
}

// Multiplier cycles m (1..4) from the operand (signed: leading 0s or 1s).
static inline u32 t_mul_m(u32 v, bool sgn)
{
    if (sgn && (v >> 31)) v = ~v;
    return (v >> 8) == 0 ? 1 : (v >> 16) == 0 ? 2 : (v >> 24) == 0 ? 3 : 4;
}

#endif
