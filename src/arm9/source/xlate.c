// OpenDSi GBA block translator: ARM and Thumb code -> ARM9 code.
// Clean-room code.
//
// Why: the interpreter needs about 115 ARM9 cycles per GBA instruction. GBA
// ARM code maps almost 1:1 to ARM9 code, and each Thumb instruction is an
// ARM instruction in a short form (TEST_LOG 1i, 1j). Both front ends make one
// record per GBA instruction (an equivalent ARM instruction, or a special
// kind); one back end emits the code. The result must be identical to the
// interpreter (state CRC checks):
//  - The 10 most used GBA registers of a block live in host r0-r9; the
//    others stay in g->r[] and go through the scratch registers r11 / lr.
//    r10 = counts (instructions in bits 0-15, extra cycles in bits 16-31),
//    r12 = g. GBA NZCV live in the host CPSR: the ARM9 computes the same
//    flags for every translated instruction (MUL/MLA: C unchanged on both).
//  - Extra cycles follow the interpreter (exec_arm / run_thumb).
//  - Loads/stores go through stubs that map IWRAM, EWRAM and loaded ROM
//    pages without changing the flags. Any other address, or a misaligned
//    one, leaves the block before the instruction (the interpreter runs it).
//  - Loops run natively. Every backward branch checks the cycle budget
//    without changing the flags (computed jump). Between two checks a run
//    executes each instruction at most once, so it ends before the next
//    event. Short Thumb polling loops stay in the interpreter (spin skip).
//  - Code in RAM can change: at each entry the source is compared with the
//    copy taken at translation. ROM code never changes (no check).
//  - Blocks never change the CPU state (ARM/Thumb); a block ends before BX.
#include <nds.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../gbacore/gba.h"
#include "telemetry.h"
#ifdef ODSI_DEV
extern u32 gba_xldump;
u32 gba_xlcareful, gba_xltseginl, gba_xlnocareful, gba_xlnowg, gba_xlwgcheck, xl_wg_bad;
u32 gba_xltxarena;                      // A/B XLTXARENA: the shared Thumb entry/exit in the arena (old)
u32 gba_xlnoiox;                        // A/B XLNOIOX: VCOUNT loads and DMA address stores leave native code (old)
u32 gba_xlnodt;                         // A/B XLNODT: no shared table for dynamic exits (old)
u32 gba_xlnoastate;                     // A/B XLNOASTATE: ARM BX / MOV pc / MSR CPSR leave native code (old)
u32 gba_xlnoromarm;                     // A/B XLNOROMARM: ARM code in ROM stays interpreted (before M1)
u32 gba_xlnokio;                        // A/B XLNOKIO: KEYINPUT loads through the C I/O helper (before M2b)
u32 gba_xlnoldpc;                       // A/B XLNOLDPC: ARM LDR pc ends the block untranslated (before v95)
u32 gba_xlnostmpc;                       // A/B XLNOSTMPC: ARM STM with pc ends the block untranslated (before v107)
u32 gba_xlnodppc;                        // A/B XLNODPPC: add/sub pc, pc, #imm untranslated (before v112)
u32 gba_xlnodpipc;                       // A/B XLNODPIPC: op pc, Rn, #imm untranslated (before v121)
u32 gba_xlnoapoll;                       // A/B XLNOAPOLL: short ARM polling loops of RAM flags translated (before v115)
u32 gba_xlapollio;                       // A/B XLAPOLLIO: I/O polling loops also interpreted (v110-v113)
u32 gba_xlnoaregc;                       // A/B XLNOAREGC: polling loops with a register compare also interpreted (v110-v112)
u32 gba_xlnosavest;                      // A/B XLNOSAVEST: 8-bit stores to 0x0E through the C I/O helper (before v108)
u32 gba_xlnovid;                         // A/B XLNOVID: palette/VRAM/OAM accesses through the C I/O helper (before v106)
u32 gba_xlnodisps;                      // A/B XLNODISPS: DISPCNT stores leave native code (before v148v)
u32 gba_xlnoirqd;                       // A/B XLNOIRQD: IE/IF/IME stores through gba_write16 (sync, brk; before v148v)
u32 gba_xlnodmald;                      // A/B XLNODMALD: DMA count/control loads and DISPCNT stores leave native code (before v148v)
u32 gba_xlnodmax;                       // A/B XLNODMAX: a DMA start (immediate) leaves native code (before v146c)
u32 gba_xlnohigh;                        // A/B XLNOHIGH: loads above 0x0FFFFFFF leave native code (before v140)
u32 gba_xlnoopen;                        // A/B XLNOOPEN: wide SRAM loads and BIOS/unmapped loads leave native code (before v105)
u32 gba_xlnobuspc;                      // A/B XLNOBUSPC: native slow reads leave g->bus_pc stale (before v103)
u32 gba_xlnoldmpc;                      // A/B XLNOLDMPC: ARM LDM with pc ends the block untranslated (before v102)
u32 gba_xlnobxpc;                       // A/B XLNOBXPC: Thumb BX pc ends the block untranslated (before v94)
u32 gba_xlbadkeep;                      // A/B XLBADKEEP: a refusal of RAM code is permanent (before v92)
u32 gba_xlnodyna;                       // A/B XLNODYNA: ARM dynamic exits always return to xlate_enter (before v100)
u32 gba_xlnofill4;                      // DEV A/B XLNOFILL4: no dtab fill after an ARM->Thumb link miss
u32 xl_hit_t, xl_hit_a;                 // DEV ring: last cross-state link hit (Thumb / ARM target) in the run
u32 gba_xlnoxgate;                      // A/B XLNOXGATE: cross-state links without the v148u IRQ gate
u32 gba_xlnoxlink;                      // A/B XLNOXLINK: ARM<->Thumb BX exits always return to xlate_enter (before v146b)
u32 gba_xlnoxla, gba_xlnoxlt;           // A/B: only Thumb->ARM (ttx_link) / only ARM->Thumb (atx_dyn dtab) links off
u32 gba_xlnocabx;                       // A/B XLNOCABX: conditional ARM BX / MOV pc end the block untranslated (before v91)
u32 gba_xlmissretry;                    // A/B XLMISSRETRY: after a miss exit the dispatcher enters a block at the missed instruction (before v90)
u32 gba_xlnoblsuf;                      // A/B XLNOBLSUF: a lone BL low half ends the block untranslated (before v89)
u32 gba_xlnoromldm;                     // A/B XLNOROMLDM: range loads (LDM/POP) from ROM miss (before v88)
u32 gba_xlnoinpp;                       // A/B XLNOINPP: SP PUSH/POP in ROM blocks call the range stub (before M2c)
u32 gba_xlnocondm;                      // A/B XLNOCONDM: conditional ARM LDM/STM leave native code (old)
u32 gba_xlnomsrs;                       // A/B XLNOMSRS: MSR SPSR leaves native code (old)
u32 gba_xlnoalink;                      // A/B XLNOALINK: ARM RAM blocks are not linked (old)
u32 gba_xlnoloopstop;                   // A/B XLNOLOOPSTOP: ARM RAM store loops do not end the block (old)
u32 gba_xlnoselfc;                      // A/B XLNOSELFC: self-updating registers are not loop counters (old)
u32 gba_xlnomovpc;                      // A/B XLNOMOVPC: Thumb MOV/ADD pc, Rm leave native code (old)
u32 gba_xlnofwdstop;                    // A/B XLNOFWDSTOP: an unconditional forward branch's own target keeps the scan going (old)
u32 gba_xlnovar;                        // A/B XLNOVAR: no saved translations of changing blocks (old)
u32 gba_xlsmcnative;                    // A/B XLSMCNATIVE: always translate changed code again (old)
u32 gba_xlnotkn;                        // A/B XLNOTKN: no per-K credit helpers in the tier (old: mov + bl tseg_k)
u32 gba_xlnomrs = 0;                    // XLMRS: MRS inside ARM blocks (DEV default = release since v145f)
u32 gba_xlnopend;                       // A/B XLNOPEND: chain lookups never displace (old)
u32 gba_xlramchain = 1;                 // DEV default = release (v145f)
u32 gba_xlnolink, gba_xlnotime, gba_xlnodyn, gba_xlnoloopw, gba_xlmtab, gba_xlnoldf, gba_xltseg1, gba_xlnofe2, gba_xlstubmain, gba_xlsegall, gba_xloldchk, gba_xlnoio, gba_xlnom4a, gba_xlnomulpair, gba_xlnotirq;
u32 gba_xlm4a = 1;                      // DEV default = release (M4AFAST=1, v145f)
#else
#define gba_xlcareful 0
#define gba_xltseginl 0
#define gba_xlnocareful 0
#define gba_xlnowg 0
#define gba_xlwgcheck 0
#define gba_xlnolink 0
#define gba_xlnodyn 0
#define gba_xlnoloopw 0
#define gba_xlmtab 0
#define gba_xlnoldf 0
#define gba_xltseg1 0
#define gba_xlnofe2 0
#define gba_xlstubmain 0
#define gba_xlsegall 0
#define gba_xloldchk 0
#define gba_xlnoio 0
#define gba_xlnom4a 0
#ifdef ODSI_M4AFAST
#define gba_xlm4a 1                     // v11 A/B build (M4AFAST=1): the lean mixer path in ITCM
#else
#define gba_xlm4a 0
#endif
#define gba_xlnomulpair 0
#define gba_xlnotirq 0
#define gba_xlramchain 1                 // v33: short RAM Thumb blocks that end in a branch (Flash read thunks)
#define gba_xltxarena 0
#define gba_xlnoiox 0
#define gba_xlnodt 0
#define gba_xlnotkn 0
#define gba_xlsmcnative 0
#define gba_xlnovar 0
#define gba_xlnofwdstop 0
#define gba_xlnomovpc 0
#define gba_xlnoselfc 0
#define gba_xlnoloopstop 0
#define gba_xlnoalink 0
#define gba_xlnomsrs 0
#define gba_xlnocondm 0
#define gba_xlnoastate 0
#define gba_xlnoromarm 0
#define gba_xlnokio 0
#define gba_xlnoinpp 0
#define gba_xlnoromldm 0
#define gba_xlnoblsuf 0
#define gba_xlmissretry 0
#define gba_xlnocabx 0
#define gba_xlnodyna 0
#ifdef ODSI_XLINK                       // speed probe only (not exact): make XDEF=ODSI_XLINK
#define gba_xlnoxlink 0
#else
#define gba_xlnoxlink 1                 // v147c: off until the v146d melonDS DIFF (jlc, fe8, unbound, lazarus) is found
#endif
#define gba_xlnoxgate 0
#define gba_xlnofill4 0
#define gba_xlnoxla 0
#define gba_xlnoxlt 0
#define gba_xlbadkeep 0
#define gba_xlnobxpc 0
#define gba_xlnoldpc 0
#define gba_xlnoldmpc 0
#define gba_xlnobuspc 0
#define gba_xlnoopen 0
#define gba_xlnohigh 0
#define gba_xlnodmax 0
#define gba_xlnodmald 0
#define gba_xlnoirqd 0
#define gba_xlnodisps 0
#define gba_xlnovid 0
#define gba_xlnosavest 0
#define gba_xlnoapoll 0
#define gba_xlapollio 0                // v115: I/O polls native (DSi v109 -> v110: Millonario 56.0 -> 46.9, Int. Karate 48.5 -> 40.6, M-Type 47.5 -> 40.9)
#define gba_xlnoaregc 0
#define gba_xlnodppc 0
#define gba_xlnodpipc 0
#define gba_xlnostmpc 0
#define gba_xlnomrs 0                  // v59: on (IRQ-heavy games: BlindJump 73 IRQs per frame, libgba IntrMain: 3 MRS per IRQ); v35 DSi Lazarus (2 IRQs per frame): no gain
#define gba_xlnopend 1                  // release: off (DSi with the tier: 56.1 fps with it, 56.9 without; TEST_LOG "DSi results 2026-11-29")
#endif
#define XL_CYC_LINE 1232u                // gba_mem.c CYC_LINE

#define OFF_NZCV ((u32)offsetof(gba_t, nzcv))
#define OFF_CPSR ((u32)offsetof(gba_t, cpsr))
#define OFF_SPSR ((u32)offsetof(gba_t, spsr))
#define OFF_DN ((u32)offsetof(gba_t, jit_dyn_n))
#define OFF_DL ((u32)offsetof(gba_t, jit_dyn_lim))
#define OFF_PAGES ((u32)offsetof(gba_t, rom_pages))
#define OFF_ROMSIZE ((u32)offsetof(gba_t, rom_size))
#define OFF_EWRAM ((u32)offsetof(gba_t, ewram))
#define OFF_IWRAM ((u32)offsetof(gba_t, iwram))
#define OFF_PAL ((u32)offsetof(gba_t, pal))
#define OFF_OAM ((u32)offsetof(gba_t, oam))
#define OFF_VRAMP ((u32)offsetof(gba_t, vram))
#define OFF_VDIRTY ((u32)offsetof(gba_t, vram_dirty))
#define OFF_SAVET ((u32)offsetof(gba_t, save_type))
#define OFF_BUSSITE ((u32)offsetof(gba_t, bus_site))
_Static_assert(offsetof(gba_t, bus_site) < 4096, "v109: bus_site");
#define OFF_SAVED ((u32)offsetof(gba_t, save_dirty))
#define OFF_SRAMP ((u32)offsetof(gba_t, sram))
#define OFF_EPOCH ((u32)offsetof(gba_t, epoch))
#define OFF_WSINK ((u32)offsetof(gba_t, xl_wsink))
_Static_assert(offsetof(gba_t, save_type) >= 4096 && offsetof(gba_t, save_dirty) >= 4096 && offsetof(gba_t, sram) >= 4096
               && offsetof(gba_t, xl_wsink) >= 4096 && offsetof(gba_t, xl_wsink) < 8192 && offsetof(gba_t, sram) < 8192
               && offsetof(gba_t, save_type) < 8192 && offsetof(gba_t, epoch) < 4096 && offsetof(gba_t, mem_writes) < 4096, "v108: save store offsets (base + 4096)");
_Static_assert(GBA_SAVE_FLASH128 == 0 && GBA_SAVE_FLASH64 == 1 && GBA_SAVE_SRAM == 2 && GBA_SAVE_NONE == 3 && GBA_SAVE_EEPROM == 4, "v108: save types");
#define OFF_KEYS ((u32)offsetof(gba_t, keys))
#define OFF_XLSEQ ((u32)offsetof(gba_t, xl_seq))
#define OFF_IOREADS ((u32)offsetof(gba_t, io_reads))
#define OFF_IOMASK ((u32)offsetof(gba_t, io_mask))
#define OFF_TICKP ((u32)offsetof(gba_t, tick_pending))
#define OFF_INSP ((u32)offsetof(gba_t, ins_pending))
#define OFF_XLUSED ((u32)offsetof(gba_t, xl_used))
#define OFF_NEXTEV ((u32)offsetof(gba_t, next_event))
#define OFF_LINECYC ((u32)offsetof(gba_t, line_cycle))
#define OFF_VCOUNT ((u32)offsetof(gba_t, vcount))
#define OFF_PFC ((u32)offsetof(gba_t, pf_c))
#define OFF_BRK ((u32)offsetof(gba_t, brk))
#define OFF_PFLIVE ((u32)offsetof(gba_t, pf_live))
#define OFF_PFCAP ((u32)offsetof(gba_t, pf_cap0))
#define OFF_PFNX ((u32)offsetof(gba_t, pf_nx0))
#define OFF_XLIO ((u32)offsetof(gba_t, xl_io))
#define OFF_TN16 ((u32)offsetof(gba_t, tn16))
#define OFF_TN32 ((u32)offsetof(gba_t, tn32))
#define OFF_TNS16 ((u32)offsetof(gba_t, tns16))
#define OFF_XVJ ((u32)offsetof(gba_t, xvj_ptr))
#define OFF_XLLO ((u32)offsetof(gba_t, xl_lo))
#define OFF_XLSLOT ((u32)offsetof(gba_t, xl_slot))
#define OFF_MW ((u32)offsetof(gba_t, mem_writes))
#define OFF_MTAB ((u32)offsetof(gba_t, mtab))
#define OFF_XLHI ((u32)offsetof(gba_t, xl_hi))
#define OFF_XVJEND ((u32)offsetof(gba_t, xvj_end))
#define OFF_TS32 ((u32)offsetof(gba_t, ts32))
_Static_assert(offsetof(gba_t, xl_seq) < 4096, "M3: xl_seq strb");
_Static_assert(offsetof(gba_t, io_reads) < 4096 && offsetof(gba_t, io_mask) < 4096 && offsetof(gba_t, keys) < 0x10000, "M2b: KEYINPUT routine");
_Static_assert(offsetof(gba_t, tn32) + 16 < 4096 && offsetof(gba_t, ts32) + 16 < 4096 && offsetof(gba_t, cpsr) < 4096 && offsetof(gba_t, jit_dyn_n) < 4096, "v68: ARM 12-bit immediates");
_Static_assert(offsetof(gba_t, tns16) + 16 < 4096 && offsetof(gba_t, pf_c) < 4096, "timing offsets");
_Static_assert(offsetof(gba_t, r) == 0, "r");
#define HI4K(f) (offsetof(gba_t, f) >= 4096 && offsetof(gba_t, f) < 8192)
_Static_assert(HI4K(tick_pending) && HI4K(ins_pending) && HI4K(next_event) && HI4K(line_cycle) && HI4K(vcount) &&
               offsetof(gba_t, xl_used) < 4096 && offsetof(gba_t, pf_live) < 4096, "v118: VCOUNT routine (base + 4096)");
_Static_assert(offsetof(gba_t, rom_pages) < 4096 - 2048, "pages");
_Static_assert(offsetof(gba_t, jit_dyn_lim) < 4096 && offsetof(gba_t, nzcv) < 4096 && offsetof(gba_t, xl_io) < 4096, "off");
_Static_assert(offsetof(gba_t, rom_size) < 4096 && offsetof(gba_t, iwram) < 4096 && offsetof(gba_t, ewram) < 4096, "off");
_Static_assert(offsetof(gba_t, vram) >= 4096 && offsetof(gba_t, vram) < 8192 && offsetof(gba_t, vram_dirty) >= 4096 && offsetof(gba_t, vram_dirty) < 8192 - 8, "video offsets (base + 4096)");

#define SA 11                          // scratch A (address)
#define SB 14                          // scratch B (lr)
#define RC 10                          // counts
#define RG 12                          // g
#define NOMAP 0xFF
#define AMAX 64                        // GBA instructions per block (v43 A/B: 128 made Unbound slower)
#define A_ARENA_WORDS (512 * 1024)     // 2 MB: timing code + budget checks made blocks bigger (1 MB: 2,345 evictions on Lazarus)
#define A_HASH_BITS 13                  // 8K blocks (2K: collisions -> 102k retranslations)
// XL_PROF: per-run timing and exit histogram (costs ~150 cycles per run; off).
#ifndef XL_THUMB_STRAIGHT
#define XL_THUMB_STRAIGHT 1             // straight-line Thumb blocks (fixed mapping, 8K table: TEST_LOG 1n)
#endif
#define XL_THUMB_MIN 8                  // ... if at least this many instructions
#define CAP 30000                      // cycles per run (16-bit counts)
#define XL_CAREFUL_N 32                 // careful copy: at most this many instructions (melonDS: 32 = +5.8 %, whole blocks = -38 %)
#ifdef ODSI_DEV
u32 gba_xlcarefuln = XL_CAREFUL_N;      // DEV XLCAREFULN n
#else
#define gba_xlcarefuln XL_CAREFUL_N
#endif
#define XL_CAREFUL 0x10000000u          // key flag: the careful copy of a block (GBA code is below 0x0E000000)
static bool xl_careful;                 // xtranslate: emit a check point at every record
// Written-page generations (gba.h gba_rdirty): a RAM block keeps the
// generation of each of its pages (up to 3, words after its source copy); it
// is unchanged while no page was written since (no source compare needed).
static u32 rpgen[GBA_RPAGES];
// Their out-of-line copies (get_block's page checks) were hot in main RAM
// (DSi release pc samples, 1.6 %): ITCM in release (the DEV ITCM is full).
#ifdef ODSI_DEV
#define XL_ITCM_SMALL
#else
#define XL_ITCM_SMALL __attribute__((section(".itcm.text.xlsmall")))
#endif
static bool rm_ok;                      // translated stores mark pages (stubs emitted with marks)
XL_ITCM_SMALL static inline u32 rpage(u32 a) { return (a >> 24) == 2 ? (a & 0x3FFFF) >> 8 : (GBA_EWRAM_SIZE >> 8) + ((a & 0x7FFF) >> 8); }
XL_ITCM_SMALL static inline u32 rpage_gen(u32 p)
{
    if (!gba_rdirty[p]) { gba_rdirty[p] = 1; rpgen[p]++; }
    return rpgen[p];
}

typedef struct {
    u32 key;                           // pc | 1 for Thumb; 0 = empty
    u32 *code;                         // NULL: not translated (yet)
    u32 *src;                          // copy of the source (RAM code)
    u16 nsrc, maxc;                    // source words (0 = ROM, no check), max cycles between checks
    u16 hits;                          // entries before translation, then runs (ITCM promotion)
    u8 bad, store, itcm;               // itcm: 1 = in ITCM, 2 = no room
    u8 fixed;                          // Thumb: fixed mapping, entered via tx_entry
    u8 pflive;                         // Game Pak code with prefetch: stubs keep the credit
    u8 careful;                        // careful copy (key | XL_CAREFUL): a budget check before every instruction
    u32 *lent;                         // linked entry (budget check for the first segment), NULL: not linkable
    u8 mru;                            // set[0] only: way used last
    u8 smc;                            // translations again after a source change (self-modifying code)
    u16 nwords;                        // arena words (code, literals, source copy): FIFO eviction
#ifdef ODSI_DEV
    u32 runs, insns, natc;             // XL_PROF: runs, GBA instructions, native bus ticks (chain start block)
#endif
} ablock_t;
#ifndef ODSI_DEV
_Static_assert(sizeof(ablock_t) == 32, "ablock_t: one D-cache line (release)");
#endif

typedef struct { u32 blocks, runs, declined, retrans, flushes, words; u64 insns; u32 xl_us, checks; u64 nat_t, all_t, tinsns; u32 itcm, itcm_free; u32 t_scan, t_emit, t_cache, recs; u32 coll, evicted; u64 decl_cyc; u32 decl0; u32 io_hit, io_miss; u64 m4a; u32 careful; } jita_stats_t;
jita_stats_t jita_stats;

static u32 *arena;
static gba_t *xg;                       // core (for the hotness filter reset)
static u32 aused;
// Code ring (FIFO): [ring_lo, RING_END). Blocks are written at aused; the
// region [aused, evict_pos) holds no live block. When room runs out, the
// oldest 64 KB chunk is evicted (its blocks forgotten), not the whole arena:
// hot blocks survive (full flushes re-translated everything: stutter).
#define RING_END (A_ARENA_WORDS - 64)
#define EVICT_CHUNK (16 * 1024)          // words (64 KB)
#define BLOCK_MAX_WORDS 1300             // largest block incl. literals and source copy
static u32 ring_lo, evict_pos;
static ablock_t *atab;
// Saved translations of RAM blocks whose source keeps changing (self-
// modifying code: Unbound's mixer cycles its loop through a few patch
// states). On a source mismatch get_block swaps in a saved translation made
// from the same source instead of translating again. Arena code only (tier
// code is never saved); ring eviction and arena resets drop entries whose
// code goes. RAM and ARM blocks are no link targets (always entered through
// get_block's source check), so a swap needs no unlinking.
#define XV_N 128
static ablock_t xvar[XV_N];
static u32 xvar_rr, xvar_hits, xvar_saves;
static const gba_t *tg;                 // core during translation (ROM literals, timing tables)
static u32 *stub_ld[2][4], *stub_st[2][4], *rstub[2], *rstub_ld[2], *tseg_stub, *tseg_k, *tseg_a;   // [prefetch variant]
static u32 *vr_lit[2], vr_help[2], vr_miss[2];      // v121: [load] the range stub's helper literal, the helper (arena; 0: none)
static u32 *stub_ldf[3][4];             // fast load front-ends (no prefetch): [guess IW, EW, ROM][amask], NULL: none
static u32 *stub_stf[2][4];             // fast ROM-block store front-ends [guess IW, EW][amask]: 1 reg, no SMC check
static u32 *stub_ldp[2][4], *stub_stp[2][4], *stub_st0[4];   // fast RAM front-ends: prefetch loads/stores [IW, EW], no-prefetch IWRAM stores
#ifdef ODSI_DEV
extern u32 gba_xlverify;
static bool xv_journal;                 // stubs emitted with the XLVERIFY store journal
#define XV_JR xv_journal                // store front-ends bypass the journal: not used under XLVERIFY
#else
#define XV_JR false
#endif            // in ITCM when it fits
// Free ITCM tail (after the linked ITCM code; no bytes in the .nds): the
// stubs run there (called on every native load/store). Hot blocks were
// also tried there: no measurable gain (TEST_LOG 1j), so blocks stay in RAM.
extern char __itcm_end[];
static u32 *itcm_base, itcm_words, itcm_used, itcm_stub_end;
static u32 climit;                                       // words available at cb

// Hot-code tier in DSi NWRAM (WRAM-C after the C code + WRAM-B, to 0x03780000, cached): a block
// that keeps being entered is translated again there (same code). Main-RAM
// code costs ~93 cycles per I-cache line fill; the Mac cache model gives ~2500
// line misses per Lazarus frame. Off unless TIER=1 (release) or DEV XLTIER.
// The tier is reset with the arena; ring eviction never touches it.
#ifdef ODSI_TIER
#define gba_xltier 1
#elif defined(ODSI_DEV)
u32 gba_xltier = 1;                     // DEV default = release (TIER=1, v145f)
#else
#define gba_xltier 0
#endif
static u32 *tier_base, tier_words, tier_used;
#define TIER_END 0x03780000u          // WRAM-C 0x03700000 + WRAM-B 0x03740000 (256 KB each)
u32 jita_tier_lo, jita_tier_hi;         // PC sampler (gba_video.c)
// v128: tier moves from PC samples. The sampler (gba_video.c, 3 per DS frame)
// puts arena pcs in a ring; the dispatcher maps them to blocks (amap: the
// atab index + 1 of the last block that starts in each 256-byte bucket) and
// adds SAMP_W hits. Linked blocks are never entered through the dispatcher:
// before, their hits stayed 0 and their code stayed in main RAM.
#ifndef ODSI_RNOSAMP
#define SAMP_ON 1
#else
#define SAMP_ON 0
#endif
#ifndef SAMP_W
#define SAMP_W 16
#endif
volatile u32 jita_samp[8], jita_samp_w;
static u32 jita_samp_r;
static u16 amap[A_ARENA_WORDS / 64];
#ifdef ODSI_RNOSTRPC
#define XL_NOSTRPC 1
#else
#define XL_NOSTRPC 0
#endif
#ifndef TIER_HITS
#define TIER_HITS 64                    // entries after translation before the move (24: 15,164 moves, 45 resets per Lazarus bench)
#endif
#define TIER_RESET_FRAMES 1800          // at most one tier reset per 30 s (else: no more moves until then)
#define TIER_VEN 128                    // veneers at the tier start (2 words each)
// "Use credit" helpers per K (tseg with add = 0), after the veneer pool, made
// once at tier_init (they depend on nothing that changes). 7 words, no
// flags, no stack, K in the code: the call site is one bl (was mov + bl to
// tseg_k: 9 words with a push/pop of r0). DSi pc samples, gameplay: the
// prefetch-credit helpers were 5.7 % of the time.
#define TK_MAX 31
#define TK_WORDS (7 * TK_MAX)
#define TIER_FIRST (2 * TIER_VEN + TK_WORDS)   // first word for tier blocks
static u32 *tk_n[TK_MAX + 1];
static u32 tier_nven, tier_moved, tier_resets, tier_reset_frame;
#define XL_SMC_MAX 8                    // translations after source changes before a block is interpreted
// v142: patched immediates. Sound mixers rewrite the immediate of an
// instruction in their IWRAM loop for each call (CT Special Forces 03000990:
// mov lr, #volume): every call a new source, after XL_SMC_MAX translations
// the interpreter (40 % of its DSi time). Words that change only in the
// immediate of a data-processing instruction (S = 0, no pc) are marked per
// key; the translation reads that immediate from GBA memory at run time, and
// the source compare ignores those 12 bits. Same result as interpreting it.
u32 gba_xlnovimm;                        // A/B XLNOVIMM: patched immediates count as code changes (before v142)
#define XV_IMM_N 16
static struct { u32 key; u32 m[2]; } ximm[XV_IMM_N];   // word mask per block key (first 64 words)
static u32 ximm_next;
static u32 xl_vm[2], xl_vstart;          // during translation: the block's mask, its first word
static inline __attribute__((always_inline)) void ximm_get(u32 key, u32 *m)
{
    m[0] = m[1] = 0;
    for (u32 i = 0; i < XV_IMM_N; i++) if (ximm[i].key == key) { m[0] = ximm[i].m[0]; m[1] = ximm[i].m[1]; return; }
}
static void ximm_put(u32 key, const u32 *m)
{
    for (u32 i = 0; i < XV_IMM_N; i++) if (ximm[i].key == key) { ximm[i].m[0] = m[0]; ximm[i].m[1] = m[1]; return; }
    u32 i = ximm_next++ % XV_IMM_N;
    ximm[i].key = key; ximm[i].m[0] = m[0]; ximm[i].m[1] = m[1];
}
static inline __attribute__((always_inline)) bool vbit(const u32 *m, u32 i) { return i < 64 && ((m[i >> 5] >> (i & 31)) & 1); }
// An ARM data-processing immediate that may change only in bits 0-11.
static inline bool vimm_ok(u32 w) { u32 opc = (w >> 21) & 15; return (w & 0x0E100000) == 0x02000000 && (w >> 28) != 0xF && !(opc >= 8 && opc <= 11) && ((w >> 12) & 15) != 15 && ((w >> 16) & 15) != 15; }
#define XL_SMC_FRAMES 600               // sweep period: counts and marks cleared (code that changes once per scene comes back)
static u32 smc_marked;
#ifndef XLB_HOST
#include <nds/nwram.h>
#define XMBK(n) (*(vu32 *)(0x04004040 + 4 * ((n) - 1)))
__attribute__((target("arm"), noinline)) static void tier_mpu(void)
{
    // MPU region 3 (0x03000000, 8 MB) cachable for code and data (write-through);
    // the ARM9 uses nothing else there (shared WRAM belongs to the ARM7).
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
static bool tier_init(void)
{
    if (tier_base) return true;
    if (!isDSiMode() || !nwramIsAvailable()) { TRAPLOG("GBA_TIER", "off=no_nwram dsi=%d", (int)isDSiMode()); return false; }
    for (int i = 0; i < 8; i++) {                       // never take a slot the ARM7 owns
        u32 b = (XMBK(2 + i / 4) >> (8 * (i & 3))) & 0xFF;
        if ((b & 0x80) && (b & 3) == 1) { TRAPLOG("GBA_TIER", "off=arm7_slot slot=%d mbk=%02lx", i, (unsigned long)b); return false; }
    }
    for (int i = 0; i < 8; i++)
        if (nwramMapWramBSlot(i, NWRAM_B_SLOT_MASTER_ARM9, i, true) != 0) { TRAPLOG("GBA_TIER", "off=map slot=%d", i); return false; }
    // WRAM-B right after WRAM-C (0x03700000, nwcode.c): one tier from the end
    // of the NWRAM C code to 0x03780000 (448 KB with 34 KB of code; was
    // WRAM-B alone at 0x03100000, 256 KB: ~7 resets per Lazarus bench).
    extern bool nwcode_ok;
    extern char __nwram_end[];
    if (!nwcode_ok) { TRAPLOG("GBA_TIER", "off=no_nwcode"); return false; }
    nwramSetBlockMapping(NWRAM_BLOCK_B, TIER_END - 0x40000, 0x40000, NWRAM_BLOCK_IMAGE_SIZE_256K);
    vu32 *nw = (vu32 *)(TIER_END - 0x40000);
    nw[0] = 0x12345678; nw[0xFFFF] = 0x9ABCDEF0;
    if (nw[0] != 0x12345678 || nw[0xFFFF] != 0x9ABCDEF0) { TRAPLOG("GBA_TIER", "off=rw"); return false; }
    tier_mpu();
    u32 base = ((u32)(uintptr_t)__nwram_end + 0xFFF) & ~0xFFFu;
    tier_base = (u32 *)(uintptr_t)base; tier_words = (TIER_END - base) / 4; tier_used = TIER_FIRST; tier_nven = 0;
    if (!gba_xlnotkn) {
        u32 *w = tier_base + 2 * TIER_VEN;
        for (u32 K = 1; K <= TK_MAX; K++, w += 7) {   // s = min(c, K): x -= s, c -= s (as tseg_k)
            w[0] = 0xE5DCB000 | OFF_PFC;           // ldrb r11, [r12, #pf_c]          (c)
            w[1] = 0xE04AA80B;                     // sub r10, r10, r11, lsl #16       (x -= c)
            w[2] = 0xE24BB000 | K;                 // sub r11, r11, #K
            w[3] = 0xE1CBBFCB;                     // bic r11, r11, r11, asr #31       (c' = max(c - K, 0))
            w[4] = 0xE08AA80B;                     // add r10, r10, r11, lsl #16       (x += c': x -= c - c')
            w[5] = 0xE5CCB000 | OFF_PFC;           // strb r11, [r12, #pf_c]
            w[6] = 0xE12FFF1E;                     // bx lr
            tk_n[K] = w;
        }
        DC_FlushRange(tier_base + 2 * TIER_VEN, TK_WORDS * 4);
        IC_InvalidateRange(tier_base + 2 * TIER_VEN, TK_WORDS * 4);
    }
    jita_tier_lo = base; jita_tier_hi = TIER_END;
    TRAPLOG("GBA_TIER", "on=1 base=%08lx words=%lu", (unsigned long)base, (unsigned long)tier_words);
    return true;
}
#endif

// Drain the write buffer (code written to ITCM: not cached, but buffered).
__attribute__((target("arm"), noinline)) static void drain_wb(void)
{
    asm volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory");
}

// ------------------------------------------------------------ emitter ---
static u32 *cb;
static u32 cn;
static bool ovf;
static struct { u32 at, val; } lit[128];
static int nlit;

static u32 e_cap = 1100;                // words per block (stubs: more, see emit_stubs)
static bool ovf_cap;                    // the overflow came from the per-block caps (e_cap, literals, misses), not the room
static int xl_nmax = AMAX;              // records per block now (halved for a retry after a cap overflow)
static void E(u32 w)
{
    if (cn >= climit || cn >= e_cap) { ovf = true; if (cn < climit) ovf_cap = true; return; }
    cb[cn++] = w;
}

static void ldr_const(u32 cond, u32 rd, u32 val)
{
    if (nlit >= 128) { ovf = true; ovf_cap = true; return; }
    lit[nlit].at = cn; lit[nlit].val = val; nlit++;
    E((cond << 28) | 0x059F0000 | (rd << 12));
}

static void ldr_g(u32 rd, u32 off) { E(0xE59C0000 | (rd << 12) | off); }
static void str_g(u32 cond, u32 rd, u32 off) { E((cond << 28) | 0x058C0000 | (rd << 12) | off); }

static u32 b_word(u32 cond, u32 from, u32 to) { return (cond << 28) | 0x0A000000 | (((s32)to - (s32)(from + 2)) & 0x00FFFFFF); }
// A B/BL reaches +-32 MB. The NWRAM tier (0x0371xxxx-0x0377xxxx) is ~39 MB from the
// ITCM stubs: there an out-of-range target goes through a veneer
// (ldr pc, [pc, #-4]; .word target) from a pool at the tier start.
static const u32 *reach(const u32 *to)
{
    s32 d = (s32)(to - (cb + cn + 2));
    if (d >= -0x800000 && d < 0x800000) return to;
    u32 *v = tier_base;                                  // only tier code can be this far
    if (!v || (u32)(cb - tier_base) >= tier_words) { ovf = true; return to; }
    for (u32 i = 0; i < tier_nven; i++) if (v[2 * i + 1] == (u32)(uintptr_t)to) return v + 2 * i;
    if (tier_nven >= TIER_VEN) { ovf = true; return to; }   // pool full: this translation fails (ring copy stays)
    u32 *w = v + 2 * tier_nven++;
    w[0] = 0xE51FF004;                                   // ldr pc, [pc, #-4]
    w[1] = (u32)(uintptr_t)to;
    DC_FlushRange(w, 8);
    IC_InvalidateRange(w, 8);
    return w;
}
static u32 bl_abs(const u32 *to) { to = reach(to); return 0xEB000000 | (((s32)(to - (cb + cn + 2))) & 0x00FFFFFF); }

// -------------------------------------------------- other accesses -------
// A load or store that is not RAM or Game Pak ROM (a stub jumps to
// odsi_xl_io, which calls this). Done with the core's own functions, so the
// state is the interpreter's, but only when it cannot change what the running
// block assumed: palette, VRAM, OAM, SRAM/flash bytes, IE/IF/IME reads and
// writes (not when an IRQ would become pending), reload writes of a stopped
// TM2/TM3. IE/IF/IME change only at events, which end the block first.
// saved: r1-r12, lr, CPSR, r0 as pushed. site: the miss word; the block's
// ldr/str follows it (an unmapped store loads lr from g->r[] first).
// Returns the host address that ldr/str then uses (0: leave the block) in the
// low half, the data cost in the high half.
static u32 xl_sink;                      // loads read it, stores write it away
#define XL_IO_MARGIN 200                 // cycles: over a segment's worst case (XL_SEG) plus SRAM extras

// Cycles not yet ticked before the current instruction: the interpreter's
// pending ones, the blocks already run (g->xl_used), the running block's
// counts (r10) and the counts its miss exit would add (not yet flushed).
GBA_NWS(xl_pending) __attribute__((target("arm"), optimize("O2"))) static u32 xl_pending(const gba_t *g, const u32 *saved, const u32 *site)
{
    u32 r10 = saved[9], p = (r10 & 0xFFFF) + (r10 >> 16), b = site[0];
    if ((b & 0xFF000000u) != 0xEA000000u) return ~0u;
    const u32 *t = site + 2 + ((s32)(b << 8) >> 8);
    if ((t[0] & 0xFFFFFF00u) == 0xE28AA000u) { p += t[0] & 0xFF; t++; }
    if ((t[0] & 0xFFFFFF00u) == 0xE28AA800u) p += t[0] & 0xFF;
    return p + g->tick_pending + g->ins_pending + g->xl_used;
}

// v103: the GBA pc of the access from its miss exit ([add r10 n] [add r10 x]
// mov lr, #2; strb lr, [r12, #xl_seq]; ldr r11, =pc): reads set g->bus_pc as
// the interpreter's rd8/16/32 do (open bus of a later write-only register
// read, also by DMA: Kuru Kuru Kururin copies 0x04000000-0x04000056 by DMA3).
// v109: the helper stores only the site (g->bus_site); gba_bus_fix decodes it
// when open bus is read or before translated code goes (v103 decoded it at
// every read: -2.5 to -4.3 fps in helper-heavy games).
GBA_NWS(xl_site_pc) __attribute__((target("arm"), optimize("O2"))) static u32 xl_site_pc(const u32 *site)
{
    u32 b = site[0];
    if ((b & 0xFF000000u) != 0xEA000000u) return 0;
    const u32 *t = site + 2 + ((s32)(b << 8) >> 8);
    if ((t[0] & 0xFFFFFF00u) == 0xE28AA000u) t++;
    if ((t[0] & 0xFFFFFF00u) == 0xE28AA800u) t++;
    if (t[0] != 0xE3A0E002u) return 0;
    t += 2;
    u32 w = t[0];
    if ((w & 0xFF7FF000u) != 0xE51FB000u) return 0;          // ldr r11, [pc, #+-imm]
    const u8 *l = (const u8 *)(t + 2) + ((w & (1u << 23)) ? (s32)(w & 0xFFF) : -(s32)(w & 0xFFF));
    return *(const u32 *)l;
}

#ifdef ODSI_DEV
u32 xl_sgw[5];                          // DEV: v108 save gate: unknown exit, event due, other form, near event, ok
#define SGW(i) (xl_sgw[i]++)
#else
#define SGW(i) ((void)0)
#endif
// v108: the checks of xl_io_do for a stub's native 0x0E byte access (no
// event due at it, far from the next event); loads also set g->bus_pc (as
// rd8). Returns 0 = the helper / interpreter. r10 = the block's counts.
GBA_NWS(xl_save_gate) __attribute__((used, target("arm"), optimize("O2"))) static u32 xl_save_gate(gba_t *g, u32 r10, const u32 *site, bool load)
{
#ifdef ODSI_DEV
    if (g->xvj_ptr) return 0;           // XLVERIFY: as xl_io_do
#endif
    u32 sv[10]; sv[9] = r10;
    u32 p = xl_pending(g, sv, site);
    if (p == ~0u) { SGW(0); return 0; }
    if (p >= g->next_event) { SGW(1); return 0; }
    u32 insn = site[1];                 // the helper's instruction forms (xl_io_do)
    bool unmapped = (insn & 0xFFFFF000) == 0xE59CE000;
    if (unmapped) insn = site[2];
    u32 f = insn & 0xFFFF0FFF;
    if (load ? (unmapped || (f != 0xE5DB0000 && f != 0xE1DB00D0)) : (f != 0xE5CB0000 || (!unmapped && ((insn >> 12) & 15) > 9))) { SGW(2); return 0; }
    u32 used = (r10 + (r10 << 16)) >> 16;
    if ((s32)g->jit_dyn_lim >> 16 < (s32)(used + XL_IO_MARGIN)) { SGW(3); return 0; }
    SGW(4);
    if (load && !gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;
    return 1;
}
GBA_NWS(xl_save_gate_ld) __attribute__((used, target("arm"), optimize("O2"))) static u32 xl_save_gate_ld(gba_t *g, u32 r10, const u32 *site) { return xl_save_gate(g, r10, site, true); }
GBA_NWS(xl_save_gate_st) __attribute__((used, target("arm"), optimize("O2"))) static u32 xl_save_gate_st(gba_t *g, u32 r10, const u32 *site) { return xl_save_gate(g, r10, site, false); }

// TM2CNT_H / TM3CNT_H (16-bit), enable changing (start or stop), no
// cascade (in it or in TM3 counting TM2). Stop: the timer first advances by
// the cycles up to now (the later tick skips a stopped timer; an IRQ timer's
// overflow is an event, so none happens in them). Start: those cycles are
// added to its start delay (the later tick includes them). A start with IRQ
// creates an event: only when it comes at or after the planned next event
// (the running native code stops before that one; the next sync recomputes).
// Same state as the interpreter's sync.
#ifdef ODSI_DEV
static u32 tmr_why[10];                 // DEV: why a TM2/TM3 write left native code (GBA_JITA_TMR)
static u32 xl_io_brk;                   // DEV: native I/O hits that set g->brk (GBA_BREAKS)
#define TMR_MISS(k) do { tmr_why[k]++; return 0; } while (0)
#else
#define TMR_MISS(k) return 0
#endif
static const u8 xl_tsh[4] = { 0, 6, 8, 10 };
static u64 xl_timer_ctl(gba_t *g, u32 off, u16 v, const u32 *saved, const u32 *site)
{
    int n = (int)(off - 0x102) >> 2;
    u16 old = IO16(g, off);
    bool on0 = old & 0x80, on1 = v & 0x80;
    if (!on0 && !on1) {
        // Stopped and stays stopped: only the register changes (as io_write16:
        // no counter effect). Seen: the Flash save loop's stop before reload
        // (Lazarus: ~57,000 per save).
    } else {
        if (((old | v) & 0x04) || on0 == on1 || (gba_xlnotirq && ((old | v) & 0x40))) TMR_MISS(1);
        if (n == 2 && (IO16(g, 0x10E) & 0x84) == 0x84) TMR_MISS(2);
        u32 p = xl_pending(g, saved, site);
        if (p == ~0u) TMR_MISS(3);
        if (on1 && (v & 0x40)) {            // start with IRQ: its first overflow
            u64 ev = (u64)p + 2 + ((u64)(0x10000u - g->tm_reload[n]) << xl_tsh[v & 3]);
            if (ev < g->next_event) TMR_MISS(4);
        }
        if (on0) gba_timer_advance(g, n, p);
        else {
            g->tm_counter[n] = g->tm_reload[n];
            g->tm_last[n] = 0;
            g->tm_delay[n] = 2 + p;
        }
    }
    if ((old | v) & 0x80) g->ev_ok = 0;  // as io_write16 (stays stopped: the next event cannot move)
    IO16(g, off) = v;
    g->epoch++;
    g->mem_writes += 2;                  // wr16 + gba_write16
    u32 d = g->tn16[4];
    if (g->pf_live) {
        u32 c = g->pf_c + d;
        g->pf_c = (u8)(c > g->pf_cap0 ? g->pf_cap0 : c);
    }
    return (u64)d << 32 | (u32)(uintptr_t)&xl_sink;
}

// v140: a load from unmapped 0x10-0xFF (open bus): rotated as the
// interpreter's LDR, the time of region r & 15 (t_data). Out of line (rare).
GBA_NWS(xl_io_high) __attribute__((noinline)) static u64 xl_io_high(gba_t *g, u32 a, u32 size, const u32 *site)
{
    if (!gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;
    u32 v = size == 4 ? gba_read32(g, a) : size == 2 ? gba_read16(g, a) : gba_read8(g, a);
    if (size == 4 && (a & 3)) { u32 sh = (a & 3) * 8; v = (v >> sh) | (v << (32 - sh)); }   // as rot_read32
    xl_sink = v;
    u32 r = (a >> 24) & 15;
    u32 d = (size == 4 ? g->tn32[r] : g->tn16[r]) + 1;     // t_data: loads + 1 internal cycle
    if (g->pf_live) {
        u32 c = g->pf_c + d;
        g->pf_c = (u8)(c > g->pf_cap0 ? g->pf_cap0 : c);
    }
    return (u64)d << 32 | (u32)(uintptr_t)&xl_sink;
}

// v146c: CNT_H (16-bit, or CNT_L + CNT_H as a word) that starts an
// immediate DMA (enable edge, timing 0, no end IRQ) from plain memory into
// palette / VRAM / OAM: xl_io_do runs it (gba_write: the same copy, latch and
// time) and moves its cycles into the store's cost (the block's budget sees
// them) instead of g->cycles. Returns the channel, or -1: the interpreter.
extern bool gba_fast;                   // fast mode (gba_run.c)
#ifdef ODSI_DEV
static u32 xl_dmr[8];                                // v148v DEV: DMA start refusals: 0 no enable 1 was on 2 timing/IRQ 3 dest 4 src 5 count 6 budget
#endif
__attribute__((noinline, cold)) static int xl_dma_ok(gba_t *g, u32 off, u32 size, u32 val, u32 saved9)
{
    int n = (int)(off - 0xB0) / 12;
    u16 v = (u16)(size == 4 ? val >> 16 : val), old = IO16(g, 0xBA + 12 * n);
#ifdef ODSI_DEV
#define DMR(k) do { xl_dmr[k]++; return -1; } while (0)
#else
#define DMR(k) return -1
#endif
    if (!(v & 0x8000)) DMR(0);
    if (old & 0x8000) DMR(1);
    if (v & 0x7000) DMR(2);                                  // not immediate, or IRQ
    u32 sad = *(const u32 *)&g->io[0xB0 + 12 * n] & (n == 0 ? 0x07FFFFFFu : 0x0FFFFFFFu);
    u32 dad = *(const u32 *)&g->io[0xB4 + 12 * n] & (n == 3 ? 0x0FFFFFFFu : 0x07FFFFFFu);
    u32 sr = sad >> 24, dr = dad >> 24;
    if (dr < 5 || dr > 7) DMR(3);                           // palette, VRAM, OAM only
    if (sr < 2 || sr == 4 || sr >= 0xD) DMR(4);             // EWRAM, IWRAM, video, Game Pak (no EEPROM)
    u32 cntl = (size == 4 ? val : IO16(g, 0xB8 + 12 * n)) & (n == 3 ? 0xFFFFu : 0x3FFFu);
    if (!cntl || cntl > 1024) DMR(5);                       // r10 keeps extra cycles in 16 bits
    // Its time (gba_mem.c dma_time; bound: + a ROM page step per 128 KB) must
    // fit in this block's budget: the interpreter takes an event that comes
    // inside the DMA right after the store, native code would run on.
    bool w = v & 0x400;
    u32 c = (w ? g->tn32[sr] + g->tn32[dr] : g->tn16[sr] + g->tn16[dr]) + 4 +
            (cntl - 1) * (w ? g->ts32[sr] + g->ts32[dr] : g->ts16[sr] + g->ts16[dr]);
    if (sr >= 8) c += ((cntl << (w ? 2 : 1)) / 0x20000 + 1) * (w ? g->tn32[sr] : g->tn16[sr]);
    u32 used = (saved9 + (saved9 << 16)) >> 16;
    if ((s32)g->jit_dyn_lim >> 16 < (s32)(used + c + XL_IO_MARGIN)) DMR(6);
#undef DMR
    return n;
}
// v146c: the store that starts it; returns the DMA's cycles (taken out of g).
__attribute__((noinline, cold)) static u32 xl_dma_store(gba_t *g, u32 a, u32 size, u32 val)
{
    g->mem_writes++;                     // as the interpreter's wr16/32
    u64 c0 = g->cycles;
    if (size == 4) gba_write32(g, a, val);
    else gba_write16(g, a, (u16)val);
    u32 c = (u32)(g->cycles - c0);
    g->cycles = c0;
    g->tick_pending -= c;
    return c;
}
static inline __attribute__((always_inline)) u64 xl_io_do(gba_t *g, u32 a, const u32 *saved, const u32 *site)
{
    if (gba_xlnoio) return 0;
#ifdef ODSI_DEV
    if (g->xvj_ptr) return 0;           // XLVERIFY: keep these in the interpreter (not undoable)
#endif
    {   // M3: an event can be due inside a block now; the interpreter's I/O
        // access syncs (processes it) there. Due at this access: miss.
        u32 p = xl_pending(g, saved, site);
        if (p == ~0u || p >= g->next_event) return 0;
    }
    u32 insn = site[1], val = 0;
    s32 vc_val = -1;                     // VCOUNT load answered here
    bool unmapped = (insn & 0xFFFFF000) == 0xE59CE000;     // ldr lr, [r12, #reg]: stored value
    if (unmapped) { val = g->r[(insn >> 2) & 15]; insn = site[2]; }
    u32 size, rt = (insn >> 12) & 15;
    bool store;
    switch (insn & 0xFFFF0FFF) {         // the translator's load/store forms, base r11
    case 0xE59B0000: size = 4; store = false; break;
    case 0xE58B0000: size = 4; store = true; break;
    case 0xE5DB0000: size = 1; store = false; break;
    case 0xE5CB0000: size = 1; store = true; break;
    case 0xE1DB00B0: size = 2; store = false; break;
    case 0xE1CB00B0: size = 2; store = true; break;
    case 0xE1DB00D0: size = 1; store = false; break;
    case 0xE1DB00F0: size = 2; store = false; break;
    default: return 0;
    }
    if (unmapped && !store) return 0;
    // v105: unaligned: only SRAM loads here; v140: and 32-bit loads above 0x0FFFFFFF
    // (open bus, rotated below as the interpreter's LDR does).
    if ((a & (size - 1)) && (store || ((a >> 24) < 0x0E || ((a >> 24) >= 0x10 && (size != 4 || gba_xlnohigh))))) return 0;
    if (store && !unmapped) {
        if (rt > 9) {
#ifdef ODSI_DEV
            if ((a & 0xFFFFFFF0u) == 0x04000100u) tmr_why[8]++;
#endif
            return 0;
        }
        val = rt ? saved[rt - 1] : saved[14];
    }
    u32 r = a >> 24;
    u32 dma_c = 0;                       // v146c: cycles of a DMA this store ran
    bool irq_direct = false;             // v148v: IE/IF/IME store done here
    bool io_ns = false;                  // v148w: load without sync (gba_io_read_ns)
    s32 dma_n = -1;
    if (r == 4) {
        u32 off = a & 0x00FFFFFF, end = off + size - 1;
        bool irq_regs = (off >= 0x200 && end <= 0x203) || (off >= 0x208 && end <= 0x20B);
        if (!store) {
            if (((off == 0x006 && size == 2) || ((off == 0x006 || off == 0x007) && size == 1)) && !gba_xlnoiox) {
                // VCOUNT at this access: the line after the cycles not yet
                // ticked. Only non-event line ends can lie in them (the
                // native run stops before every event), and those change
                // only VCOUNT/DISPSTAT. Near a line end: the interpreter.
                u32 p = xl_pending(g, saved, site);
                if (p == ~0u) return 0;
                u32 lc = g->line_cycle + p, v = g->vcount;
                while (lc >= XL_CYC_LINE) { lc -= XL_CYC_LINE; v = v + 1 == 228 ? 0 : v + 1; }
                if (lc < 16 || lc > XL_CYC_LINE - 16) return 0;
                vc_val = off == 0x007 ? 0 : (s32)v;   // 8-bit high byte: 0 (VCOUNT < 228)
                g->io_mask |= 2;                 // as io_read16: the spin skip sees a VCOUNT reader
            } else if (!gba_xlnoiox && size == 2 && (off == 0x130 || off == 0x000)) {
                // KEYINPUT (changes only at a frame start, an event) and
                // DISPCNT (only CPU writes change it): no time in them.
                vc_val = off == 0x130 ? (s32)g->keys : (s32)IO16(g, 0x000);
                g->io_mask |= 4;                 // as io_read16
            } else if (!gba_xlnodmald && !gba_fast && !gba_xlnoiox && off >= 0xB8 && end < 0xE0 && (off - 0xB0) % 12 >= 8 &&
                       (off - 0xB0) / 12 == (end - 0xB0) / 12) {
                // v148v: DMA count/control (busy polls: DBZ 87 k exits per 300 frames). Only CPU
                // stores and DMA ends change them; no DMA end lies in the cycles not yet ticked
                // (xl_pending above: no event due), immediate DMAs end inside their store.
                // Exact mode only: in fast mode a native DMA poll loop runs away (Batman Begins:
                // 16,674 frames of line ends in one tick span, fast_line why[5]; open, v148y).
                io_ns = !gba_xlnoirqd;
            } else if (!irq_regs) return 0;   // others change with time (timers) or are rare
            else io_ns = !gba_xlnoirqd;      // v148w: IE/IF/IME change at events and CPU stores only
        } else if (irq_regs) {           // no IRQ may become pending in the block
            u32 ie = IO16(g, 0x200), iff = IO16(g, 0x202), ime = IO16(g, 0x208);
            for (u32 k = 0; k < size; k++) {
                u32 b = off + k, v = (val >> (8 * k)) & 0xFF, sh = (b & 1) * 8;
                if ((b & ~1u) == 0x200) ie = (ie & ~(0xFFu << sh)) | (v << sh);
                else if ((b & ~1u) == 0x202) iff &= ~(v << sh);
                else if ((b & ~1u) == 0x208) ime = (ime & ~(0xFFu << sh)) | (v << sh);
            }
            if ((ime & 1) && (ie & iff & 0x3FFF) && !(g->cpsr & 0x80)) return 0;
            if (!gba_xlnoirqd && ((size == 2 && off != 0x20A) || (size == 4 && off == 0x200))) {
                // v148v: the store as io_write16 does it, without gba_write16's sync, brk and
                // next-event pass: no event is due in the cycles not yet ticked (xl_pending
                // above), IE/IF/IME do not move the next event (io_write16), and no IRQ becomes
                // pending (checked above). io_notify: nothing for these (on_io: DISPCNT only).
                IO16(g, 0x200) = (u16)ie; IO16(g, 0x202) = (u16)iff; IO16(g, 0x208) = (u16)ime;
                g->mem_writes++; g->epoch++;
                irq_direct = true;
            }
        } else if (size == 2 && (off == 0x10A || off == 0x10E)) {
            return xl_timer_ctl(g, off, (u16)val, saved, site);
        } else if (!gba_xlnoiox && off >= 0xB0 && end < 0xE0 && (off - 0xB0) / 12 == (end - 0xB0) / 12
                   && (end - 0xB0) % 12 <= 9) {      // SAD, DAD, CNT_L of one channel, not CNT_H
        } else if (!gba_xlnodmax && !gba_xlnoiox && off >= 0xB8 && end < 0xE0 && (end - 0xB0) % 12 == 11 &&
                   ((size == 2 && (off - 0xB0) % 12 == 10) || (size == 4 && (off - 0xB0) % 12 == 8))) {
            dma_n = xl_dma_ok(g, off, size, val, saved[9]);    // v146c: an immediate DMA start (cold check)
            if (dma_n < 0) return 0;
        } else if (!gba_xlnoiox && size >= 2 && off >= 0x008 && end < 0x056) {
            // BG control / scroll / affine, window, mosaic, blend: plain stores
            // in the core (io_write16 default; no event input; the DS frame
            // is drawn from them at VBlank).
            // DMA source / destination (and the 16-bit count): stored only;
            // the channel latches them when its control enables it.
        } else if (!gba_xlnodmald && !gba_xlnodisps && !gba_fast && !gba_xlnoiox && size == 2 && off == 0x000) {
            // (exact mode only: fast-mode runaway in Digimon Battle Spirit 2, v148z)
            // v148v: DISPCNT: a plain store in the core; read only at VBlank (gba_render, an event)
            // and by VRAM byte stores (the C helper, at run time). Colin McRae: 64 k exits / 300 frames.
        } else if (size == 2 && (off == 0x108 || off == 0x10C)) {
            // TM2/TM3 reload. A running timer could overflow in the cycles
            // not yet ticked, with the old value: only when its next overflow
            // comes after this write (then the later tick sees only overflows
            // after it, which use the new value, as in the interpreter).
            u16 ctl = IO16(g, off + 2);
            if (ctl & 0x80) {
                int n = (int)(off - 0x100) >> 2;
                if ((ctl & 4) || (n == 2 && (IO16(g, 0x10E) & 0x84) == 0x84)) TMR_MISS(5);   // cascades
                u32 p = xl_pending(g, saved, site);
                if (p == ~0u) TMR_MISS(6);
                u64 rem = ((u64)(0x10000u - g->tm_counter[n]) << xl_tsh[ctl & 3]) - g->tm_last[n] + g->tm_delay[n];
                if ((u64)p + 4 >= rem) TMR_MISS(7);
            }
        } else {
            return 0;
        }
    } else if (r == 0x0E || r == 0x0F) {
        // 8-bit bus: 16/32-bit stores stay with the interpreter; v105: wider loads
        // read the byte repeated (gba_read16/32, as the interpreter).
        if (size != 1 && (store || gba_xlnoopen)) return 0;
        // SRAM can cost more than the block's budget assumed per access: only
        // far from the next event (used: r10 = instructions + extra << 16).
        u32 used = (saved[9] + (saved[9] << 16)) >> 16;
        if ((s32)g->jit_dyn_lim >> 16 < (s32)(used + XL_IO_MARGIN)) return 0;   // (M3: lim may be negative)
    } else if ((r == 0 || r == 1 || (r >= 0x10 && !gba_xlnohigh)) && !store && !gba_xlnoopen) {
        // v105: BIOS (protected: last BIOS fetch) and unmapped 0x01 (open bus
        // from bus_pc, set below): plain reads with no time in them (Justice
        // League Chronicles walks a list through such addresses, ~4,000 per frame).
        // v140: unmapped 0x10-0xFF too (the same list walk runs on past the save
        // region: 2.4 M interpreted passes in 600 frames). Their time is the
        // region (r & 15) one, as t_data: the save-region margin check too.
        if (r >= 0x10) {                 // (own path: the common one stays as before v140)
            u32 used = (saved[9] + (saved[9] << 16)) >> 16;
            if ((s32)g->jit_dyn_lim >> 16 < (s32)(used + XL_IO_MARGIN)) return 0;
            return xl_io_high(g, a, size, site);
        }
    } else if (r < 5 || r > 7) {
        return 0;
    }
    if (!store && !gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;   // v109: bus_pc resolved when used (gba_bus_fix)
    if (store) {
        if (irq_direct) { }
        else if (__builtin_expect(dma_n >= 0, 0)) dma_c = xl_dma_store(g, a, size, val);   // v146c
        else {
        g->mem_writes++;                 // as the interpreter's wr8/16/32
        if (size == 4) gba_write32(g, a, val);
        else if (size == 2) gba_write16(g, a, (u16)val);
        else gba_write8(g, a, (u8)val);
        }
    } else if (vc_val >= 0) {
        xl_sink = (u32)vc_val;                                       // VCOUNT (computed above)
        g->io_reads++;                                               // as gba_read16
    } else {
        if (io_ns) xl_sink = gba_io_read_ns(g, a, size);
        else xl_sink = size == 4 ? gba_read32(g, a) : size == 2 ? gba_read16(g, a) : gba_read8(g, a);
    }
    u32 d = (size == 4 ? g->tn32[r] : g->tn16[r]) + (store ? 0 : 1) + dma_c;   // t_data: loads + 1 internal cycle (+ v146c DMA)
    if (g->pf_live) {                    // Game Pak code with prefetch: it reads on meanwhile
        u32 c = g->pf_c + d;
        g->pf_c = (u8)(c > g->pf_cap0 ? g->pf_cap0 : c);
    }
    return (u64)d << 32 | (u32)(uintptr_t)&xl_sink;
}

#ifdef ODSI_DEV
// DEV: which accesses leave native code (key: bit 31 store, bits 30-28 size,
// bits 27-24 region, low bits the I/O offset). Small open table.
static struct { u32 key, n; } iom[128], iomh[128];   // misses, hits (W3 step 1)
static u32 xio_ticks, xio_calls;                     // v148v DEV: time inside gba_xl_io (BUS_CLOCK ticks), calls
static __attribute__((noinline)) void iom_note(u32 a, const u32 *site, int hit)
{
    u32 insn = site[1];
    if ((insn & 0xFFFFF000) == 0xE59CE000) insn = site[2];
    u32 st = !((insn >> 20) & 1);
    u32 sz = (insn & 0x0C000000) == 0x04000000 ? ((insn >> 22) & 1 ? 1 : 4) : ((insn & 0xF0) == 0xD0 ? 1 : 2);
    u32 key = st << 31 | sz << 28 | (a & 0x0F000000) | ((a >> 24) == 4 ? (a & 0x3FF) : 0);
    u32 h = (key * 2654435761u) >> 25;
    for (u32 k = 0; k < 16; k++) {
        u32 i = (h + k) & 127;
        if (hit) { if (iomh[i].key == key || !iomh[i].n) { iomh[i].key = key; iomh[i].n++; return; } }
        else if (iom[i].key == key || !iom[i].n) { iom[i].key = key; iom[i].n++; return; }
    }
}
#endif

u64 gba_xl_io(gba_t *g, u32 a, const u32 *saved, const u32 *site);
GBA_NWS(gba_xl_io) __attribute__((used, noinline, target("arm"), optimize("O2"))) u64 gba_xl_io(gba_t *g, u32 a, const u32 *saved, const u32 *site)
{
#ifdef ODSI_DEV
    u8 brk0 = g->brk;
#endif
#ifdef ODSI_DEV
    u32 xio_t0 = cpuGetTiming();
#endif
    u64 r = xl_io_do(g, a, saved, site);
#ifdef ODSI_DEV
    xio_ticks += cpuGetTiming() - xio_t0; xio_calls++;
    if (r) { jita_stats.io_hit++; iom_note(a, site, 1); } else { jita_stats.io_miss++; iom_note(a, site, 0); }
    if (r && !brk0 && g->brk) xl_io_brk++;          // a native hit that set brk (one more outer-loop pass)
#endif
    return r;
}

// v117/v118: VCOUNT loads (0x04000006, 8/16-bit) are served in the KEYINPUT
// routine (kio, emitted: the same checks and result as xl_io_do's VCOUNT path,
// no call into NWRAM). Polling loops read it thousands of times per frame
// (Rampage Puzzle Attack: 4,150 per frame, 64 % of the DSi samples in the helper).
#ifdef ODSI_DEV
u32 gba_xlnovcf;                        // A/B XLNOVCF: VCOUNT loads through the full helper (before v117)
static u32 xl_vcf_n;                    // DEV: served here (GBA_JITA_IO)
#else
#define gba_xlnovcf 0
#endif
// v121: range accesses (LDM/STM/PUSH/POP) to palette, VRAM and OAM in the
// range stub (were: a miss per instruction). NFS Most Wanted / Carbon copy
// tiles with an IWRAM ldmia/stmia loop into VRAM: 2.2k misses per frame.
#ifdef ODSI_DEV
u32 gba_xlnoseqlink;                    // A/B XLNOSEQLINK: sequential block ends not linked (before v124)
#elif defined(ODSI_RNOSEQ)
#define gba_xlnoseqlink 1                // XDEF A/B release build
#else
#define gba_xlnoseqlink 0
#endif
#ifdef ODSI_DEV
u32 gba_xlnotrlink;                     // A/B XLNOTRLINK: Thumb RAM blocks not linked (before v124)
#elif defined(ODSI_RNOTR)
#define gba_xlnotrlink 1                 // XDEF A/B release build
#else
#define gba_xlnotrlink 0
#endif
#ifdef ODSI_DEV
u32 gba_xlnovrng;                       // A/B XLNOVRNG: video range accesses miss (before v121)
#else
#define gba_xlnovrng 0
#endif
// ------------------------------------------------------------- stubs ----
// Single access. in: r11 = GBA address, lr = return. Hit: r11 = host
// address, return to lr + 4. Miss: return to lr (a branch to the miss
// exit). Flags kept.
// Timing tail of a stub path: data cost D into the counts; prefetch variant
// (Game Pak code, pf = 1): RAM data adds D to the credit (capped), Game Pak
// data clears it and the next fetch is N (+ N16 - S16). r0 free, flags saved.
static void stub_time(u32 D, bool pf, bool cart)
{
    (void)pf; (void)cart;
    E(0xE28AA800 | D);                                    // fast model: no prefetch state, both variants equal
    return;               // add r10, r10, #D << 16
    if (cart) {
        E(0xE28AA800 | (D + tg->pf_nx0));                 // add r10, r10, #(D + N-S) << 16
        E(0xE3A00000);                                    // mov r0, #0
        E(0xE5CC0000 | OFF_PFC);                          // strb r0, [r12, #pf_c]
        return;
    }
    E(0xE28AA800 | D);                                    // add r10, r10, #D << 16
    E(0xE5DC0000 | OFF_PFC);                              // ldrb r0, [r12, #pf_c]
    E(0xE2800000 | D);                                    // add r0, r0, #D
    E(0xE3500000 | tg->pf_cap0);                          // cmp r0, #cap
    E(0x83A00000 | tg->pf_cap0);                          // movhi r0, #cap
    E(0xE5CC0000 | OFF_PFC);                              // strb r0, [r12, #pf_c]
}

// Written-page mark in a store stub: gba_rdirty[(host - EWRAM) >> 8] = 0,
// as strb r12, [r12, rX] with rX = lit + (host >> 8) (r12 = g, whose low
// byte is 0; EWRAM is 256-aligned). lit: a word just before the stub entry.
static u32 rm_lit_at;
static void rm_lit(void)
{
    rm_lit_at = cn;
    E((u32)(uintptr_t)gba_rdirty - (u32)(uintptr_t)tg - ((u32)(uintptr_t)tg->ewram >> 8));
}
static void emit_mark(u32 x, u32 h)
{
    if (!rm_ok) return;
    E(0xE51F0000 | (x << 12) | ((cn + 2 - rm_lit_at) * 4));    // ldr rX, [pc, #-off]  (lit)
    E(0xE0800420 | (x << 16) | (x << 12) | h);                  // add rX, rX, rH, lsr #8
    E(0xE7CCC000 | x);                                          // strb r12, [r12, rX]
}

// add rd, rn, #off for any off (8-bit chunks at even shifts).
static void add_big(u32 rd, u32 rn, u32 off)
{
    if (!off && rd != rn) E(0xE1A00000 | (rd << 12) | rn);
    while (off) {
        u32 sh = (u32)__builtin_ctz(off) & ~1u, chunk = off & (0xFFu << sh);
        off &= ~chunk;
        E(0xE2800000 | (rn << 16) | (rd << 12) | ((((32 - sh) & 31) / 2) << 8) | (chunk >> sh));
        rn = rd;
    }
}

// Cost of a 0x0E byte access from g->tn16[14] now: a WAITCNT write of only
// the SRAM bits does not change t_epoch (no stub rebuild). r0 free.
static void save_time(bool load)
{
    E(0xE5DC0000 | (OFF_TN16 + 14));    // ldrb r0, [r12, #tn16 + 14]
    if (load) E(0xE2800001);            // add r0, r0, #1
    E(0xE08AA800);                      // add r10, r10, r0, lsl #16
}

// v108: 8-bit load / store at 0x0E (save region) in the stub, as xl_io_do +
// save_read8 / save_write8, with the helper's checks (xl_save_gate: no event
// due at the access, the helper's instruction forms, far from the next event;
// loads set bus_pc). Cost g->tn16[14] (+ 1 for loads); stores: mem_writes += 2
// (as wr8 + gba_write8). SRAM: g->sram[a & 0x7FFF] (stores: save_dirty,
// epoch++). EEPROM / no save: loads read 0xFF (xl_wsink[1]), stores have no
// effect (xl_wsink[0]). Flash: the helper. Go! Go! Beckham [E] (EEPROM) reads
// and writes 0x0E000000 ~3,000 times per frame each.
// Entered from the dispatch (r11 >> 24 == 0x0E); out: branch to ret / jr
// (r11 = host), or the helper jump (r0 free: odsi_xl_io reads r11).
static void emit_save_access(bool load, u32 jr_at, u32 ret_at)
{
    E(0xE52D1004);                      // str r1, [sp, #-4]!
    E(0xE92D500E);                      // stmfd sp!, {r1-r3, r12, lr}
    E(0xE1A0000C);                      // mov r0, r12       (g)
    E(0xE1A0100A);                      // mov r1, r10       (counts)
    E(0xE1A0200E);                      // mov r2, lr        (site)
    E(0xE59F3000);                      // ldr r3, [pc]
    E(0xEA000000);                      // b over
    E((u32)(uintptr_t)(load ? xl_save_gate_ld : xl_save_gate_st));
    E(0xE12FFF33);                      // blx r3
    E(0xE8BD500E);                      // ldmfd sp!, {r1-r3, r12, lr}
    E(0xE3500000);                      // cmp r0, #0
    u32 b1 = cn; E(0);                  // beq helper
    E(0xE28C1A01);                      // add r1, r12, #4096
    E(0xE5D10000 | (OFF_SAVET - 4096)); // ldrb r0, [r1, #save_type - 4096]
    E(0xE3500002);                      // cmp r0, #GBA_SAVE_SRAM
    u32 b2 = cn; E(0);                  // bcc helper (flash)
    if (!load) {
        E(0xE59C0000 | OFF_MW);         // ldr r0, [r12, #mem_writes]
        E(0xE2800002);                  // add r0, r0, #2   (wr8 and gba_write8 each count it)
        E(0xE58C0000 | OFF_MW);         // str r0, [r12, #mem_writes]   (flags of cmp kept)
    }
    u32 b3 = cn; E(0);                  // beq sram
    add_big(11, 1, OFF_WSINK + (load ? 1 : 0) - 4096);   // r11 = &g->xl_wsink[0] (stores) / [1] (loads: 0xFF)
    E(0xE49D1004);                      // ldr r1, [sp], #4
    save_time(load);
    E(b_word(0xE, cn, ret_at));         // (no XLVERIFY journal: the sink is not GBA memory)
    cb[b3] = b_word(0x0, b3, cn);       // sram:
    if (!load) {
        E(0xE3A00001);                  // mov r0, #1
        E(0xE5C10000 | (OFF_SAVED - 4096));   // strb r0, [r1, #save_dirty - 4096]
    }
    E(0xE5911000 | (OFF_SRAMP - 4096)); // ldr r1, [r1, #sram - 4096]
    if (!load) {
        E(0xE59C0000 | OFF_EPOCH);      // ldr r0, [r12, #epoch]
        E(0xE2800001);                  // add r0, r0, #1
        E(0xE58C0000 | OFF_EPOCH);      // str r0, [r12, #epoch]
    }
    E(0xE1A0B88B);                      // mov r11, r11, lsl #17
    E(0xE081B8AB);                      // add r11, r1, r11, lsr #17   (a & 0x7FFF)
    E(0xE49D1004);                      // ldr r1, [sp], #4
    save_time(load);
    E(b_word(0xE, cn, jr_at));
    cb[b1] = b_word(0x0, b1, cn);
    cb[b2] = b_word(0x3, b2, cn);
    E(0xE49D1004);                      // ldr r1, [sp], #4
    E(0xE59CF000 | OFF_XLIO);           // ldr pc, [r12, #xl_io]
}

static void emit_stub(bool load, u32 amask, bool pf)
{
    u32 fx[8]; int nf = 0;              // miss branches (cond in top bits)
    u32 I = load ? 1 : 0;
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE10F0000);                      // mrs r0, cpsr
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    // v105: word loads: no alignment check. RAM and ROM pages: the DSi's ARM9
    // (ARMv5, legacy mode) rotates an unaligned LDR like the GBA's ARM7TDMI;
    // the I/O helper serves only SRAM ones (the byte repeated: rotation-free).
    if (amask && !(load && amask == 3 && !gba_xlnoopen)) { E(0xE31B0000 | amask); fx[nf++] = 0x10000000 | cn; E(0); }   // tst r11, #m ; bne miss
    if (!load) {                        // store into the running block's own code: leave before it
        E(0xE59C0000 | OFF_XLLO);       // ldr r0, [r12, #xl_lo]
        E(0xE15B0000);                  // cmp r11, r0
        u32 bok = cn; E(0);             // bcc ok
        E(0xE59C0000 | OFF_XLHI);       // ldr r0, [r12, #xl_hi]
        E(0xE15B0000);                  // cmp r11, r0
        fx[nf++] = 0x30000000 | cn; E(0);                // bcc miss
        cb[bok] = b_word(0x3, bok, cn);
    }
    E(0xE1A00C2B);                      // mov r0, r11, lsr #24
    E(0xE3500003);                      // cmp r0, #3
    u32 biw = cn; E(0);                 // beq iw
    E(0xE3500002);                      // cmp r0, #2
    u32 bew = cn; E(0);                 // beq ew
    // v106: palette, VRAM, OAM in the stub (were: the C I/O helper per access).
    // All loads; 16/32-bit stores (8-bit stores: duplicated or ignored by the
    // hardware: the helper). VRAM stores set the core's 1 KB dirty bit.
    bool vid = !gba_xlnovid && (load || amask);
    u32 bvid[3] = { 0, 0, 0 };
    if (vid) {
        for (int k = 0; k < 3; k++) { E(0xE3500005 + (u32)k); bvid[k] = cn; E(0); }   // cmp r0, #5/6/7 ; beq pal/vram/oam
    }
    u32 bhit = 0;
    bool sav = !amask && !gba_xlnosavest && !gba_xlnoio;
    u32 bsav = 0;
    if (load) {                         // Game Pak WS0 (0x08/0x09) only: other wait states: interpreter
        if (sav) { E(0xE350000E); bsav = cn; E(0); }   // cmp r0, #0x0E ; beq save (v108)
        E(0xE2400008);                  // sub r0, r0, #8
        E(0xE3500001);                  // cmp r0, #1
        if (gba_xlnoio) { fx[nf++] = 0x80000000 | cn; E(0); }    // bhi miss
        else E(0x859CF000 | OFF_XLIO);  // ldrhi pc, [r12, #xl_io]  (I/O, VRAM, save: odsi_xl_io)
        E(0xE3CBB4FE);                  // bic r11, r11, #0xFE000000
        ldr_g(0, OFF_ROMSIZE);          // ldr r0, [r12, #rom_size]
        E(0xE15B0000);                  // cmp r11, r0
        fx[nf++] = 0x20000000 | cn; E(0);                // bhs miss
        E(0xE1A0082B);                  // mov r0, r11, lsr #16
        E(0xE08C0100);                  // add r0, r12, r0, lsl #2
        E(0xE5900000 | OFF_PAGES);      // ldr r0, [r0, #rom_pages]
        E(0xE3500000);                  // cmp r0, #0
        fx[nf++] = 0x00000000 | cn; E(0);                // beq miss
        E(0xE1A0B80B);                  // mov r11, r11, lsl #16
        E(0xE080B82B);                  // add r11, r0, r11, lsr #16
        stub_time((amask == 3 ? tg->tn32[8] : tg->tn16[8]) + I, pf, true);
        bhit = cn; E(0);                // b hit
    } else if (gba_xlnoio) {
        fx[nf++] = 0xE0000000 | cn; E(0);                // b miss
    } else {
        if (sav) { E(0xE350000E); bsav = cn; E(0); }   // cmp r0, #0x0E ; beq save (v108)
        E(0xE59CF000 | OFF_XLIO);       // ldr pc, [r12, #xl_io]
    }
    u32 iw = cn;
    ldr_g(0, OFF_IWRAM);
    E(0xE1A0B88B);                      // mov r11, r11, lsl #17
    E(0xE080B8AB);                      // add r11, r0, r11, lsr #17
    stub_time(1 + I, pf, false);
    u32 biwhit = cn; E(0);              // b hit
    u32 ew = cn;
    ldr_g(0, OFF_EWRAM);
    E(0xE1A0B70B);                      // mov r11, r11, lsl #14
    E(0xE080B72B);                      // add r11, r0, r11, lsr #14
    stub_time((amask == 3 ? 6 : 3) + I, pf, false);
    u32 hit = cn;
    if (!load) emit_mark(0, 11);        // written-page mark (r0 is free here)
    u32 jr = cn;                        // v106: video stores join here (XLVERIFY journal, then return)
#ifdef ODSI_DEV
    if (!load && xv_journal) {          // XLVERIFY: journal the store (host address, old value, width)
        E(0xE52D1004);                  // str r1, [sp, #-4]!
        E(0xE59C0000 | OFF_XVJ);        // ldr r0, [r12, #xvj_ptr]
        E(0xE3500000);                  // cmp r0, #0
        u32 bj0 = cn; E(0);             // beq skip
        E(0xE59C1000 | OFF_XVJEND);     // ldr r1, [r12, #xvj_end]
        E(0xE1500001);                  // cmp r0, r1
        u32 bj1 = cn; E(0);             // bhs skip
        E(0xE480B004);                  // str r11, [r0], #4
        E(amask == 3 ? 0xE59B1000 : amask == 1 ? 0xE1DB10B0 : 0xE5DB1000);   // ldr/ldrh/ldrb r1, [r11]
        E(0xE4801004);                  // str r1, [r0], #4
        E(0xE3A01000 | (amask == 3 ? 4 : amask == 1 ? 2 : 1));   // mov r1, #width
        E(0xE4801004);                  // str r1, [r0], #4
        E(0xE58C0000 | OFF_XVJ);        // str r0, [r12, #xvj_ptr]
        cb[bj0] = b_word(0x0, bj0, cn);
        cb[bj1] = b_word(0x2, bj1, cn);
        E(0xE49D1004);                  // ldr r1, [sp], #4
    }
#endif
    u32 ret = cn;
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF004);                      // add pc, lr, #4
    u32 vat[3] = { 0, 0, 0 };
    if (vid) {
        for (int k = 0; k < 3; k++) {
            u32 r = 5 + (u32)k;
            vat[k] = cn;
            if (r == 6) {
                E(0xE1A0078B);          // mov r0, r11, lsl #15
                E(0xE1A007A0);          // mov r0, r0, lsr #15     (o = a & 0x1FFFF)
                E(0xE3500B60);          // cmp r0, #0x18000
                E(0x22400902);          // subhs r0, r0, #0x8000   (mirror of 0x10000-0x17FFF)
                if (!load) {
                    E(0xE92D0006);      // stmfd sp!, {r1, r2}
                    E(0xE1A01520);      // mov r1, r0, lsr #10     (1 KB block)
                }
                E(0xE28CBA01);          // add r11, r12, #4096
                E(0xE59BB000 | (OFF_VRAMP - 4096));   // ldr r11, [r11, #vram - 4096]
                E(0xE08BB000);          // add r11, r11, r0
                if (!load) {
                    E(0xE201001F);      // and r0, r1, #31
                    E(0xE1A012A1);      // mov r1, r1, lsr #5
                    E(0xE08C1101);      // add r1, r12, r1, lsl #2
                    E(0xE2811A01);      // add r1, r1, #4096
                    E(0xE3A02001);      // mov r2, #1
                    E(0xE1A00012);      // mov r0, r2, lsl r0
                    E(0xE5912000 | (OFF_VDIRTY - 4096));  // ldr r2, [r1, #vram_dirty - 4096]
                    E(0xE1822000);      // orr r2, r2, r0
                    E(0xE5812000 | (OFF_VDIRTY - 4096));  // str r2, [r1, #vram_dirty - 4096]
                    E(0xE8BD0006);      // ldmfd sp!, {r1, r2}
                }
            } else {
                E(0xE1A00B0B);          // mov r0, r11, lsl #22
                E(0xE1A00B20);          // mov r0, r0, lsr #22     (a & 0x3FF)
                E(0xE08CB000);          // add r11, r12, r0
                add_big(11, 11, r == 5 ? OFF_PAL : OFF_OAM);
            }
            stub_time((amask == 3 ? tg->tn32[r] : tg->tn16[r]) + I, pf, false);
            E(b_word(0xE, cn, load ? ret : jr));
        }
    }
    if (sav) { cb[bsav] = b_word(0x0, bsav, cn); emit_save_access(load, load ? ret : jr, ret); }
    u32 miss = cn;
    E(0xE49D0004);
    E(0xE128F000);
    E(0xE49D0004);
    E(0xE1A0F00E);                      // mov pc, lr
    cb[biw] = b_word(0x0, biw, iw);
    cb[bew] = b_word(0x0, bew, ew);
    if (vid) for (int k = 0; k < 3; k++) cb[bvid[k]] = b_word(0x0, bvid[k], vat[k]);
    if (load) cb[bhit] = b_word(0xE, bhit, hit);
    cb[biwhit] = b_word(0xE, biwhit, hit);
    for (int i = 0; i < nf; i++) {
        u32 at = fx[i] & 0xFFFFFF;
        cb[at] = b_word(fx[i] >> 28, at, miss);
    }
}

// Fast load front-end (code without prefetch): flag-free check of one guessed
// region (exact range, no mirrors) and the alignment; the hit costs what the
// full stub charges there. Any other address: the full stub (after its push).
// reg: 0 IWRAM, 1 EWRAM, 2 Game Pak WS0 (rom_size a multiple of 64 KB: pages
// past the end stay NULL, so a non-NULL page is in range).
// Shared region + alignment prefix for 1-register fast stubs (emit_ldf / emit_stf).
// Pushes r0; on miss jumps to full + 1 (r0 already on stack).
static void emit_fast_prefix(u32 reg, u32 amask, const u32 *full)
{
    static const u32 eor_r[3] = { 0xE22B0403, 0xE22B0402, 0xE22B0302 };   // eor r0, r11, #0x03/0x02/0x08000000
    static const u32 lsr_r[3] = { 0xE1A007A0, 0xE1A00920, 0xE1A00CA0 };   // mov r0, r0, lsr #15/18/25
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(eor_r[reg]);
    E(lsr_r[reg]);                      // 0: inside the region
    if (amask == 1) E(0xE1800F8B);      // orr r0, r0, r11, lsl #31
    if (amask == 3) E(0xE1800F0B);      // orr r0, r0, r11, lsl #30
    E(0xE16F0F10);                      // clz r0, r0
    E(0xE1A002A0);                      // mov r0, r0, lsr #5   (1: hit)
    E(0xE08FF100);                      // add pc, pc, r0, lsl #2
    E(0xE1A00000);                      // nop
    E(0xEA000000 | (((s32)((full + 1) - (cb + cn + 2))) & 0x00FFFFFF));   // b full stub (r0 pushed)
}

static void emit_ldf(u32 reg, u32 amask, const u32 *full)
{
    emit_fast_prefix(reg, amask, full);
    u32 D, jat = 0;
    if (reg == 0) {
        ldr_g(0, OFF_IWRAM);
        E(0xE1A0B88B);                  // mov r11, r11, lsl #17
        E(0xE080B8AB);                  // add r11, r0, r11, lsr #17
        D = 2;
    } else if (reg == 1) {
        ldr_g(0, OFF_EWRAM);
        E(0xE1A0B70B);                  // mov r11, r11, lsl #14
        E(0xE080B72B);                  // add r11, r0, r11, lsr #14
        D = (amask == 3 ? 6 : 3) + 1;
    } else {
        E(0xE1A0038B);                  // mov r0, r11, lsl #7
        E(0xE1A00BA0);                  // mov r0, r0, lsr #23   (page)
        E(0xE08C0100);                  // add r0, r12, r0, lsl #2
        E(0xE5900000 | OFF_PAGES);      // ldr r0, [r0, #rom_pages]
        E(0xE1A0B80B);                  // mov r11, r11, lsl #16
        E(0xE080B82B);                  // add r11, r0, r11, lsr #16
        E(0xE16F0F10);                  // clz r0, r0
        E(0xE1A002A0);                  // mov r0, r0, lsr #5   (1: page not loaded)
        jat = cn;
        E(0xE08FF200);                  // add pc, pc, r0, lsl #4
        E(0xE1A00000);                  // nop
        D = (amask == 3 ? tg->tn32[8] : tg->tn16[8]) + 1;
    }
    E(0xE28AA800 | D);                  // add r10, r10, #D << 16
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF004);                      // add pc, lr, #4
    if (reg == 2) {
        u32 miss_at = jat + 2 + 4;                   // pc + 8 + 16
        if (cn > miss_at) ovf = true;                // hit path too long for the jump
        while (cn < miss_at && !ovf) E(0xE1A00000);  // nop (E stops at overflow)
        E(0xE49D0004);                  // miss: ldr r0, [sp], #4
        E(0xE1A0F00E);                  // mov pc, lr
    }
}

// Fast ROM-block store front-end (1 saved register r0, no CPSR save, no SMC check:
// ROM blocks cannot modify themselves). reg: 0 IWRAM, 1 EWRAM. Exactness: same host
// address, data cost, and written-page mark as stub_st[0][amask]; misses go to full + 1.
static void emit_stf(u32 reg, u32 amask, const u32 *full)
{
    emit_fast_prefix(reg, amask, full);
    u32 D;
    if (reg == 0) {
        ldr_g(0, OFF_IWRAM);
        E(0xE1A0B88B);                  // mov r11, r11, lsl #17
        E(0xE080B8AB);                  // add r11, r0, r11, lsr #17
        D = 1;
    } else {
        ldr_g(0, OFF_EWRAM);
        E(0xE1A0B70B);                  // mov r11, r11, lsl #14
        E(0xE080B72B);                  // add r11, r0, r11, lsr #14
        D = amask == 3 ? 6 : 3;
    }
    E(0xE28AA800 | D);                  // add r10, r10, #D << 16
    emit_mark(0, 11);                   // written-page mark (r0 free, flags untouched)
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF004);                      // add pc, lr, #4
}

// Fast RAM front-end, two saved registers, flag-free: one guessed region
// (exact range), alignment, and for stores of code without prefetch the
// running block's own range (xl_lo..xl_hi: self-modifying code). Prefetch
// code (Game Pak blocks: no own-range check needed) adds the data cost to the
// prefetch credit: c = min(c + D, cap). Otherwise: the full stub.
// reg: 0 IWRAM, 1 EWRAM. load: I = 1.
static void emit_fe(u32 reg, u32 amask, bool load, bool pf, const u32 *full)
{
    static const u32 eor_r[2] = { 0xE22B0403, 0xE22B0402 };   // eor r0, r11, #0x03/0x02000000
    static const u32 lsr_r[2] = { 0xE1A007A0, 0xE1A00920 };   // mov r0, r0, lsr #15/18
    bool smc = !load && !pf;
    E(0xE92D0003);                      // stmfd sp!, {r0, r1}
    if (smc) {
        E(0xE59C0000 | OFF_XLLO);       // ldr r0, [r12, #xl_lo]
        E(0xE59C1000 | OFF_XLHI);       // ldr r1, [r12, #xl_hi]
        E(0xE0411000);                  // sub r1, r1, r0          (size)
        E(0xE04B0000);                  // sub r0, r11, r0         (t = a - lo)
        E(0xE0401001);                  // sub r1, r0, r1          (t - size)
        E(0xE1C11000);                  // bic r1, r1, r0          (bit 31: inside the block)
    }
    E(eor_r[reg]);
    E(lsr_r[reg]);                      // 0: inside the region
    if (smc) E(0xE1800FA1);             // orr r0, r0, r1, lsr #31
    if (amask == 1) E(0xE1800F8B);      // orr r0, r0, r11, lsl #31
    if (amask == 3) E(0xE1800F0B);      // orr r0, r0, r11, lsl #30
    E(0xE16F0F10);                      // clz r0, r0
    E(0xE1A002A0);                      // mov r0, r0, lsr #5   (1: hit)
    E(0xE08FF100);                      // add pc, pc, r0, lsl #2
    E(0xE1A00000);                      // nop
    u32 bfb = cn; E(0);                 // b fallback
    u32 I = load ? 1 : 0, D;
    if (reg == 0) {
        ldr_g(0, OFF_IWRAM);
        E(0xE1A0B88B);                  // mov r11, r11, lsl #17
        E(0xE080B8AB);                  // add r11, r0, r11, lsr #17
        D = 1 + I;
    } else {
        ldr_g(0, OFF_EWRAM);
        E(0xE1A0B70B);                  // mov r11, r11, lsl #14
        E(0xE080B72B);                  // add r11, r0, r11, lsr #14
        D = (amask == 3 ? 6 : 3) + I;
    }
    E(0xE28AA800 | D);                  // add r10, r10, #D << 16
    if (pf) {
        E(0xE5DC0000 | OFF_PFC);        // ldrb r0, [r12, #pf_c]
        E(0xE2800000 | D);              // add r0, r0, #D
        E(0xE2401000 | tg->pf_cap0);    // sub r1, r0, #cap
        E(0xE0011FC1);                  // and r1, r1, r1, asr #31
        E(0xE2810000 | tg->pf_cap0);    // add r0, r1, #cap       (min(c + D, cap))
        E(0xE5CC0000 | OFF_PFC);        // strb r0, [r12, #pf_c]
    }
    if (!load) emit_mark(0, 11);        // written-page mark
    E(0xE8BD0003);                      // ldmfd sp!, {r0, r1}
    E(0xE28EF004);                      // add pc, lr, #4
    cb[bfb] = b_word(0xE, bfb, cn);
    E(0xE8BD0003);                      // fallback: ldmfd sp!, {r0, r1}
    E(0xEA000000 | (((s32)(full - (cb + cn + 2))) & 0x00FFFFFF));   // b full stub
}

// Range access (PUSH/POP/LDMIA/STMIA): in: r11 = GBA address (aligned),
// the word at [lr] = byte count. Hit (whole range in IWRAM or EWRAM, no
// mirror wrap): r11 = host address, return to lr + 8. Miss: return to
// lr + 4. Flags kept. Loads and stores use the same regions.
static void emit_rstub(bool load, bool pf)
{
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE10F0000);                      // mrs r0, cpsr
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE31B0003);                      // tst r11, #3
    u32 bal = cn; E(0);                 // bne miss
    E(0xE52D1004);                      // str r1, [sp, #-4]!
    u32 bsmc = 0;
    if (!load) {                        // stores overlapping the running block's code: leave before them
        E(0xE59C0000 | OFF_XLHI);       // ldr r0, [r12, #xl_hi]
        E(0xE15B0000);                  // cmp r11, r0
        u32 bok = cn; E(0);             // bcs ok   (starts at/after the code end)
        E(0xE59E1000);                  // ldr r1, [lr]  (bytes)
        E(0xE08B1001);                  // add r1, r11, r1
        E(0xE59C0000 | OFF_XLLO);       // ldr r0, [r12, #xl_lo]
        E(0xE1510000);                  // cmp r1, r0
        bsmc = cn; E(0);                // bhi miss1 (ends after the code start)
        cb[bok] = b_word(0x2, bok, cn);
    }
    E(0xE1A00C2B);                      // mov r0, r11, lsr #24
    E(0xE3500003);                      // cmp r0, #3
    u32 biw = cn; E(0);                 // beq iw
    E(0xE3500002);                      // cmp r0, #2
    u32 bew = cn; E(0);                 // beq ew
    // v88: range loads from the Game Pak ROM (LDM/POP with a ROM base: sample
    // and table readers in IWRAM code, e.g. Golden Sun's mixer ldm r3!, {r10}):
    // WS0 (0x08/0x09), the whole range in one loaded 64 KB page; cost as
    // t_data: N + (words - 1) * S + 1. Else miss (the interpreter loads pages).
    u32 brom = 0, bm4 = 0, bm5 = 0, bm6 = 0, brh = 0;
    bool romld = load && !gba_xlnoromldm && tg->tn32[8] == tg->tn32[9] && tg->ts32[8] == tg->ts32[9]
                 && tg->ts32[8] < 256 && tg->tn32[8] >= tg->ts32[8] && tg->tn32[8] - tg->ts32[8] + 1 < 256;
    if (romld) {
        E(0xE3500008);                  // cmp r0, #8
        E(0x13500009);                  // cmpne r0, #9
        brom = cn; E(0);                // beq rom
    }
    // v121: palette, VRAM, OAM ranges: the helper in the arena (vr_help: the
    // ITCM stubs have no room). The literal: the helper, else miss1.
    bool vrng = !gba_xlnovid && !(gba_xlnovrng & (load ? 1u : 2u));
    u32 vlit = 0;
    if (vrng) {
        E(0xE2400005);                  // sub r0, r0, #5
        E(0xE3500002);                  // cmp r0, #2
        E(0x959FF000);                  // ldrls pc, [pc]   (the literal after the b miss1)
    }
    u32 bm1 = cn; E(0);                 // b miss1
    if (vrng) { vlit = cn; vr_lit[load] = cb + cn; E(vr_help[load]); }
    if (romld) {
        cb[brom] = b_word(0x0, brom, cn);
        E(0xE1A0080B);                  // mov r0, r11, lsl #16
        E(0xE1A00820);                  // mov r0, r0, lsr #16      (offset in the page)
        E(0xE59E1000);                  // ldr r1, [lr]             (bytes)
        E(0xE0800001);                  // add r0, r0, r1
        E(0xE3500801);                  // cmp r0, #0x10000
        bm4 = cn; E(0);                 // bhi miss1                (crosses the page end)
        if (tg->rom_size & 0xFFFF) {    // last page partly filled: past the ROM end = open bus (interpreter)
            E(0xE1A0038B);              // mov r0, r11, lsl #7
            E(0xE08103A0);              // add r0, r1, r0, lsr #7   (end offset in the ROM)
            ldr_g(1, OFF_ROMSIZE);      // ldr r1, [r12, #rom_size]
            E(0xE1500001);              // cmp r0, r1
            bm6 = cn; E(0);             // bhi miss1
            E(0xE59E1000);              // ldr r1, [lr]             (bytes)
        }
        E(0xE1A0038B);                  // mov r0, r11, lsl #7
        E(0xE1A00BA0);                  // mov r0, r0, lsr #23      (page)
        E(0xE08C0100);                  // add r0, r12, r0, lsl #2
        E(0xE5900000 | OFF_PAGES);      // ldr r0, [r0, #rom_pages]
        E(0xE3500000);                  // cmp r0, #0
        bm5 = cn; E(0);                 // beq miss1                (page not loaded)
        E(0xE1A0B80B);                  // mov r11, r11, lsl #16
        E(0xE080B82B);                  // add r11, r0, r11, lsr #16 (host address)
        E(0xE1A00121);                  // mov r0, r1, lsr #2       (words)
        E(0xE3A01000 | tg->ts32[8]);    // mov r1, #S
        E(0xE0000091);                  // mul r0, r1, r0
        E(0xE2800000 | (tg->tn32[8] - tg->ts32[8] + 1));   // add r0, r0, #(N - S + 1)
        E(0xE08AA800);                  // add r10, r10, r0, lsl #16
        brh = cn; E(0);                 // b hit
    }
    u32 iw = cn;
    E(0xE1A0088B);                      // mov r0, r11, lsl #17
    E(0xE1A008A0);                      // mov r0, r0, lsr #17
    E(0xE59E1000);                      // ldr r1, [lr]
    E(0xE0800001);                      // add r0, r0, r1
    E(0xE3500902);                      // cmp r0, #0x8000
    u32 bm2 = cn; E(0);                 // bhi miss1
    E(0xE1A00121);                      // mov r0, r1, lsr #2       (words: 1 cycle each)
    u32 biwt = cn; E(0);                // b timing
    u32 ewt = cn;
    E(0xE1A00121);                      // mov r0, r1, lsr #2
    E(0xE0800080);                      // add r0, r0, r0, lsl #1   (x3)
    E(0xE1A00080);                      // mov r0, r0, lsl #1       (x6: EWRAM 32-bit)
    u32 tim = cn;
    if (load) E(0xE2800001);            // add r0, r0, #1
    E(0xE08AA800);                      // add r10, r10, r0, lsl #16
    if (pf) {                           // Game Pak code with prefetch: credit += cost (capped)
        E(0xE5DC1000 | OFF_PFC);        // ldrb r1, [r12, #pf_c]
        E(0xE0800001);                  // add r0, r0, r1
        E(0xE3500000 | tg->pf_cap0);    // cmp r0, #cap
        E(0x83A00000 | tg->pf_cap0);    // movhi r0, #cap
        E(0xE5CC0000 | OFF_PFC);        // strb r0, [r12, #pf_c]
    }
    E(0xE1A00C2B);                      // mov r0, r11, lsr #24
    E(0xE3500003);                      // cmp r0, #3
    u32 btoew = cn; E(0);               // bne ew base
    ldr_g(0, OFF_IWRAM);
    E(0xE1A0B88B);                      // mov r11, r11, lsl #17
    E(0xE080B8AB);                      // add r11, r0, r11, lsr #17
    u32 bh = cn; E(0);                  // b hit
    u32 ew = cn;
    E(0xE1A0070B);                      // mov r0, r11, lsl #14
    E(0xE1A00720);                      // mov r0, r0, lsr #14
    E(0xE59E1000);                      // ldr r1, [lr]
    E(0xE0800001);                      // add r0, r0, r1
    E(0xE3500701);                      // cmp r0, #0x40000
    u32 bm3 = cn; E(0);                 // bhi miss1
    u32 bewt = cn; E(0);                // b ew timing
    u32 ewbase = cn;
    ldr_g(0, OFF_EWRAM);
    E(0xE1A0B70B);                      // mov r11, r11, lsl #14
    E(0xE080B72B);                      // add r11, r0, r11, lsr #14
    u32 hit = cn;
    if (!load && rm_ok) {               // written-page marks: first and last byte of the range
        emit_mark(0, 11);
        E(0xE59E1000);                  // ldr r1, [lr]   (bytes)
        E(0xE08B1001);                  // add r1, r11, r1
        E(0xE2411001);                  // sub r1, r1, #1
        emit_mark(0, 1);
    }
    cb[biwt] = b_word(0xE, biwt, tim);
    cb[bewt] = b_word(0xE, bewt, ewt);
    cb[btoew] = b_word(0x1, btoew, ewbase);
#ifdef ODSI_DEV
    if (!load && xv_journal) {          // XLVERIFY: journal every stored word
        E(0xE59C0000 | OFF_XVJ);        // ldr r0, [r12, #xvj_ptr]
        E(0xE3500000);                  // cmp r0, #0
        u32 bj0 = cn; E(0);             // beq skip
        E(0xE92D000C);                  // push {r2, r3}
        E(0xE59E2000);                  // ldr r2, [lr]   (bytes)
        E(0xE3A03000);                  // mov r3, #0
        u32 loop = cn;
        E(0xE59C1000 | OFF_XVJEND);     // ldr r1, [r12, #xvj_end]
        E(0xE1500001);                  // cmp r0, r1
        u32 bj1 = cn; E(0);             // bhs done
        E(0xE08B1003);                  // add r1, r11, r3
        E(0xE4801004);                  // str r1, [r0], #4
        E(0xE79B1003);                  // ldr r1, [r11, r3]
        E(0xE4801004);                  // str r1, [r0], #4
        E(0xE3A01004);                  // mov r1, #4
        E(0xE4801004);                  // str r1, [r0], #4
        E(0xE2833004);                  // add r3, r3, #4
        E(0xE1530002);                  // cmp r3, r2
        E(b_word(0x3, cn, loop));       // blo loop
        cb[bj1] = b_word(0x2, bj1, cn);
        E(0xE58C0000 | OFF_XVJ);        // str r0, [r12, #xvj_ptr]
        E(0xE8BD000C);                  // pop {r2, r3}
        cb[bj0] = b_word(0x0, bj0, cn);
    }
#endif
    E(0xE49D1004);                      // ldr r1, [sp], #4
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF008);                      // add pc, lr, #8
    u32 miss1 = cn;
    E(0xE49D1004);                      // ldr r1, [sp], #4
    u32 miss = cn;
    E(0xE49D0004);
    E(0xE128F000);
    E(0xE49D0004);
    E(0xE28EF004);                      // add pc, lr, #4
    cb[bal] = b_word(0x1, bal, miss);
    cb[biw] = b_word(0x0, biw, iw);
    cb[bew] = b_word(0x0, bew, ew);
    cb[bm1] = b_word(0xE, bm1, miss1);
    if (bsmc) cb[bsmc] = b_word(0x8, bsmc, miss1);
    cb[bm2] = b_word(0x8, bm2, miss1);
    if (romld) { cb[bm4] = b_word(0x8, bm4, miss1); cb[bm5] = b_word(0x0, bm5, miss1); if (bm6) cb[bm6] = b_word(0x8, bm6, miss1); cb[brh] = b_word(0xE, brh, hit); }
    cb[bm3] = b_word(0x8, bm3, miss1);
    cb[bh] = b_word(0xE, bh, hit);
    if (vrng) { vr_miss[load] = (u32)(uintptr_t)(cb + miss1); if (!vr_help[load]) cb[vlit] = vr_miss[load]; }
}

// v121: range accesses (LDM/STM/PUSH/POP) to palette, VRAM, OAM, in the
// arena (reached from the range stub: r0 = region - 5, r1/cpsr/r0 on the
// stack, r11 = GBA address, [lr] = bytes). Hit: return to lr + 8; miss:
// lr + 4 (as the stub).
static void emit_vrhelp(bool load)
{
    // v121: palette (5), VRAM (6), OAM (7): the whole range in one mirror
    // (VRAM: 0x18000-0x1FFFF = 0x10000-0x17FFF; no wrap). Cost as t_data:
    // N + (words - 1) * S (+ 1 load). VRAM stores mark the 1 KB dirty blocks
    // of the first and last byte (a range is at most 256 bytes).
    u32 bvm[3] = { 0, 0, 0 }, bvh[3] = { 0, 0, 0 }, bvr[2];
    E(0xE3500001);                      // cmp r0, #1
    bvr[0] = cn; E(0);                  // beq vram
    E(0xE3500002);                      // cmp r0, #2
    bvr[1] = cn; E(0);                  // beq oam   (else palette)
    for (int k = 0; k < 3; k++) {
        u32 r = 5 + (u32)k;
        if (k) cb[bvr[k - 1]] = b_word(0x0, bvr[k - 1], cn);
        if (r == 6) {
            E(0xE1A0078B);              // mov r0, r11, lsl #15
            E(0xE1A007A0);              // mov r0, r0, lsr #15     (o = a & 0x1FFFF)
            E(0xE3500B60);              // cmp r0, #0x18000
            E(0x22400902);              // subhs r0, r0, #0x8000
            E(0xE59E1000);              // ldr r1, [lr]            (bytes)
            E(0xE0801001);              // add r1, r0, r1
            E(0xE3510B60);              // cmp r1, #0x18000
            bvm[k] = cn; E(0);          // bhi miss1
            E(0xE28CBA01);              // add r11, r12, #4096
            E(0xE59BB000 | (OFF_VRAMP - 4096));   // ldr r11, [r11, #vram - 4096]
            E(0xE08BB000);              // add r11, r11, r0
            if (!load) {
                E(0xE92D000C);          // stmfd sp!, {r2, r3}
                E(0xE2411001);          // sub r1, r1, #1          (last byte)
                for (int m = 0; m < 2; m++) {
                    u32 rb = m ? 1u : 0u;
                    E(0xE1A00520 | rb << 12 | rb);          // mov rb, rb, lsr #10   (1 KB block)
                    E(0xE200201F | rb << 16);               // and r2, rb, #31  (v123: was Rn = 2/3)
                    E(0xE1A002A0 | rb << 12 | rb);          // mov rb, rb, lsr #5
                    E(0xE08C0100 | rb << 12 | rb);          // add rb, r12, rb, lsl #2
                    E(0xE2800A01 | rb << 16 | rb << 12);    // add rb, rb, #4096
                    E(0xE3A03001);                          // mov r3, #1
                    E(0xE1A02213);                          // mov r2, r3, lsl r2
                    E(0xE5903000 | rb << 16 | (OFF_VDIRTY - 4096));   // ldr r3, [rb, #vram_dirty - 4096]
                    E(0xE1833002);                          // orr r3, r3, r2
                    E(0xE5803000 | rb << 16 | (OFF_VDIRTY - 4096));   // str r3, [rb, #vram_dirty - 4096]
                }
                E(0xE8BD000C);          // ldmfd sp!, {r2, r3}
            }
        } else {
            E(0xE1A00B0B);              // mov r0, r11, lsl #22
            E(0xE1A00B20);              // mov r0, r0, lsr #22     (o = a & 0x3FF)
            E(0xE59E1000);              // ldr r1, [lr]            (bytes)
            E(0xE0801001);              // add r1, r0, r1
            E(0xE3510B01);              // cmp r1, #0x400
            bvm[k] = cn; E(0);          // bhi miss1
            E(0xE08CB000);              // add r11, r12, r0
            add_big(11, 11, r == 5 ? OFF_PAL : OFF_OAM);
        }
        E(0xE59E1000);                  // ldr r1, [lr]            (bytes)
        E(0xE1A00121);                  // mov r0, r1, lsr #2      (words)
        E(0xE3A01000 | tg->ts32[r]);    // mov r1, #S
        E(0xE0000091);                  // mul r0, r1, r0
        E(0xE2800000 | (tg->tn32[r] - tg->ts32[r] + (load ? 1u : 0u)));   // add r0, r0, #(N - S + I)
        E(0xE08AA800);                  // add r10, r10, r0, lsl #16
        bvh[k] = cn; E(0);              // b hit / vhit
    }
    u32 hit = cn;
    E(0xE49D1004);                      // ldr r1, [sp], #4
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE28EF008);                      // add pc, lr, #8
    u32 miss = cn;
    E(0xE49D1004);
    E(0xE49D0004);
    E(0xE128F000);
    E(0xE49D0004);
    E(0xE28EF004);                      // add pc, lr, #4
    for (int k = 0; k < 3; k++) { cb[bvm[k]] = b_word(0x8, bvm[k], miss); cb[bvh[k]] = b_word(0xE, bvh[k], hit); }
}

// ------------------------------------------------------------ records ---
enum { K_NO, K_DP, K_MUL, K_MULL, K_LDST, K_HALF, K_B, K_BL, K_CONST, K_PUSH, K_POP, K_LDM, K_STM, K_AMULTI, K_BX, K_MRS, K_MSRS, K_ABX, K_AMSR };

typedef struct {
    u32 pc;                             // GBA pc of the (first) instruction
    u32 op;                             // ARM-equivalent op; PUSH/POP/LDM/STM: list | rb << 16 | R << 24
    u32 aux;                            // branch target, constant, BL: lr value
    u32 pcv;                            // value of r15 as an operand
    u8 kind, extra, n, rd;              // rd: K_CONST destination
} rec_t;

// v95: ARM LDR pc (word load; v99: conditional and writeback forms too): a
// dynamic exit (a block end when unconditional). One test for scan(), the
// epilogue choice and the emitter.
// v102: ARM LDM with pc in the list (pop {.., pc} returns) the same way.
static inline bool is_ldr_pc(const rec_t *r)
{
    if (r->kind == K_AMULTI) return (r->op & (1 << 20)) && (r->op & 0x8000);
    return r->kind == K_LDST && ((r->op >> 12) & 15) == 15 && (r->op & (1 << 20));
}

static rec_t rec[AMAX];
static u8 hmap[16];                     // GBA reg -> host reg or NOMAP

static bool mapped(u32 r) { return r != 15 && hmap[r] != NOMAP; }

static int scratch_need(const u32 *src, int n)
{
    int k = 0;
    for (int i = 0; i < n; i++) {
        if (mapped(src[i])) continue;
        bool dup = false;
        for (int j = 0; j < i; j++) if (src[j] == src[i]) dup = true;
        if (!dup) k++;
    }
    return k;
}

static bool is_dp(u32 op)
{
    return (op & 0x0C000000) == 0 && (op & 0x02000090) != 0x90 && (op & 0x01900000) != 0x01000000;
}

// Kind of an ARM(-equivalent) instruction, or K_NO. With map = true also
// checks that the register mapping leaves enough scratch registers.
// v121: AND/EOR/SUB/RSB/ADD/ORR/BIC pc, Rn, Rm{, shift #n} (no S, Rm not pc).
static bool dp_pc_reg(u32 op)
{
    u32 o = (op >> 21) & 15;
    return (op & 0x0E10F010) == 0x0000F000 && (op & 15) != 15 && (o <= 4 || o == 12 || o == 14);
}

// v121: the same with an immediate (Rn not pc).
static bool dp_pc_imm(u32 op)
{
    u32 o = (op >> 21) & 15;
    return (op & 0x0E10F000) == 0x0200F000 && ((op >> 16) & 15) != 15 && (o <= 4 || o == 12 || o == 14);
}

static int classify(u32 op, bool map)
{
    u32 cond = op >> 28;
    if (cond == 0xF) return K_NO;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    // MRS rd, CPSR / SPSR (unconditional): the IRQ handler (Lazarus 03001944,
    // 03001a38, 03001a64) was interpreted from each MRS on. MSR changes the
    // mode (banked registers): it stays an exit (K_NO below).
    if ((op & 0x0FBF0FFF) == 0x010F0000) return (cond == 0xE && rd != 15 && !gba_xlnomrs) ? K_MRS : K_NO;
    // v62: MSR SPSR_<fields>, Rm (IRQ handlers end with msr spsr_fc, r0): a
    // store into g->spsr, as the interpreter (every mode). MSR CPSR: K_NO.
    if ((op & 0x0FF0FFF0) == 0x0160F000 && (op & 0x000F0000)) return (cond == 0xE && (op & 15) != 15 && !gba_xlnomsrs) ? K_MSRS : K_NO;
    // v68: BX Rm, MOV pc, Rm and MSR CPSR end the block natively (state or
    // mode switch: the dispatcher goes on in the new state when no IRQ can be
    // taken; IRQ handlers: libgba / decomp IntrMain, MP2K's bx to Thumb).
    // v91: conditional forms too (Golden Sun's decompressor bit reader: subs r2, r2, #n; movpl pc, lr).
    if ((op & 0x0FFFFFF0) == 0x012FFF10) return ((cond == 0xE || !gba_xlnocabx) && rm != 15 && !gba_xlnoastate) ? K_ABX : K_NO;
    if (((op & 0x0FF0FFF0) == 0x0120F000 || (op & 0x0FF0F000) == 0x0320F000) && (op & 0x000F0000))
        return (cond == 0xE && ((op & (1 << 25)) || rm != 15) && !gba_xlnoastate) ? K_AMSR : K_NO;
    if ((op & 0x0FFFFFF0) == 0x01A0F000) return ((cond == 0xE || !gba_xlnocabx) && rm != 15 && !gba_xlnoastate) ? K_ABX : K_NO;   // MOV pc, Rm
    // v121: AND/EOR/SUB/RSB/ADD/ORR/BIC pc, Rn, #imm (no S): computed jumps
    // (Madden 2002's IWRAM bytecode dispatch orr pc, r3, #0x03000000: 1.4k
    // exits per frame): as MOV pc, Rm (the value & ~3, ARM state).
    // Register forms with an immediate shift too (add pc, r0, r12; add pc, pc, r11, lsl #2:
    // Corvette 030030d0, DKC3 03002d5c jump tables).
    if (dp_pc_imm(op) || dp_pc_reg(op)) {
        if (!gba_xlnodpipc) return ((cond == 0xE || !gba_xlnocabx) && !gba_xlnoastate) ? K_ABX : K_NO;
    }
    if (is_dp(op)) {
        u32 opc = (op >> 21) & 15;
        bool test = opc >= 8 && opc <= 11, I = op & (1 << 25), regsh = !I && (op & 0x10);
        if (rd == 15) return K_NO;                   // writes pc (or TSTP and similar)
        if (regsh && rs == 15) return K_NO;          // r15 as shift amount (rare)
        if (test && !(op & (1 << 20))) return K_NO;
        if (map) {
            u32 s[3]; int n = 0;
            if (opc != 13 && opc != 15) s[n++] = rn;
            if (!I) s[n++] = rm;
            if (regsh) s[n++] = rs;
            if (scratch_need(s, n) > 2) return K_NO;
        }
        return K_DP;
    }
    if ((op & 0x0FC000F0) == 0x00000090) {          // MUL / MLA (rn field = Rd)
        if (rn == 15 || rs == 15 || rm == 15 || ((op & (1 << 21)) && rd == 15)) return K_NO;
        if (map) {
            u32 s[3]; int n = 0;
            s[n++] = rm; s[n++] = rs;
            if (op & (1 << 21)) s[n++] = rd;
            if (scratch_need(s, n) > 2) return K_NO;
            if (mapped(rn) && rm == rn && rs == rn) return K_NO;
        }
        return K_MUL;
    }
    if ((op & 0x0F8000F0) == 0x00800090) {          // UMULL / UMLAL / SMULL / SMLAL
        u32 hi = rn, lo = rd;
        if (hi == 15 || lo == 15 || rs == 15 || rm == 15 || hi == lo || rm == hi || rm == lo) return K_NO;
        if (map && (!mapped(hi) || !mapped(lo))) return K_NO;
        return K_MULL;
    }
    if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {   // halfword / signed
        u32 sh = (op >> 5) & 3;
        bool P = op & (1 << 24), I = op & (1 << 22), W = op & (1 << 21), L = op & (1 << 20);
        bool wb = W || !P;
        if (!L && sh != 1) return K_NO;             // LDRD/STRD (ARMv5 only)
        if (rd == 15 || (rn == 15 && wb) || (!I && rm == 15)) return K_NO;
        if (L && wb && (rn == rd || (!I && rm == rd))) return K_NO;
        return K_HALF;
    }
    if ((op & 0x0C000000) == 0x04000000) {          // LDR / STR
        if ((op & 0x02000010) == 0x02000010) return K_NO;   // undefined
        bool P = op & (1 << 24), I = op & (1 << 25), W = op & (1 << 21), L = op & (1 << 20);
        bool wb = W || !P;
        if (!P && W) return K_NO;                   // LDRT/STRT
        // v95: LDR pc, [..] (word load, no writeback, unconditional): long-call veneers
        // (bx pc; ldr pc, [pc, #-4]; .word f) and ARM jump tables (ldr pc, [pc, rX, lsl #2]).
        // v99: conditional forms (1942: ldrpl pc, [r10, r0, lsl #2], 157 sites) and
        // writeback with a base other than pc (ldr pc, [sp], #4: a 1-register pop).
        if (rd == 15 && L && !(op & (1 << 22)) && !(wb && rn == 15) && cond != 0xF && (cond == 0xE || !gba_xlnocabx) &&
            !(I && rm == 15) && !gba_xlnoldpc && !gba_xlnoastate)
            return K_LDST;
        // v129: STR / STRB pc stores the instruction + 12 (ARM7TDMI). Block Party's
        // IWRAM mixer: strge pc, [r1, #-76] (threaded dispatch, 556k refusals / 1800 frames).
        if ((rd == 15 && (L || XL_NOSTRPC)) || (rn == 15 && wb) || (I && rm == 15)) return K_NO;
        if (L && wb && (rn == rd || (I && rm == rd))) return K_NO;
        return K_LDST;
    }
    if ((op & 0x0E000000) == 0x0A000000)
        return (op & (1 << 24)) ? K_BL : K_B;
    if ((op & 0x0E000000) == 0x08000000) {          // LDM / STM (ARM): plain forms only
        u32 list = op & 0xFFFF;
        bool S = op & (1 << 22), W = op & (1 << 21);
        // v63: conditional forms too (tonc-style memcpy32/memset32 loops:
        // ldmge/stmiage, stmiacs, poplt), wrapped in a branch like emit_mem.
        // v102: LDM with pc (ldmfd sp!, {.., pc}; ldmlefd sp!, {pc}): pc goes to g->r[15], then the
        // LDR pc tail (ARMv4: no Thumb switch, pc = value & ~3). STM with pc stays refused.
        bool pcl = (list & 0x8000) && (op & (1 << 20)) && (cond == 0xE || !gba_xlnocabx) && !gba_xlnoldmpc && !gba_xlnoastate;
        // v107: STM with pc (APCS prologue stmfd sp!, {fp, ip, lr, pc}): stores pc + 12 (ARM7TDMI).
        bool pcs = (list & 0x8000) && !(op & (1 << 20)) && !gba_xlnostmpc;
        if ((cond != 0xE && (cond == 0xF || gba_xlnocondm)) || S || !list || ((list & 0x8000) && !pcl && !pcs) || rn == 15 || (W && (list & (1u << rn)))) return K_NO;
        return K_AMULTI;
    }
    return K_NO;
}

static void count_uses(const rec_t *r, u8 *use)
{
    u32 op = r->op;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    switch (r->kind) {
    case K_DP: {
        u32 opc = (op >> 21) & 15;
        if (opc != 13 && opc != 15) use[rn]++;
        if (opc < 8 || opc > 11) use[rd]++;
        if (!(op & (1 << 25))) { use[rm]++; if (op & 0x10) use[rs]++; }
        break;
    }
    case K_MUL: use[rn]++; use[rd]++; use[rs]++; use[rm]++; break;
    case K_MULL: use[rn] += 4; use[rd] += 4; use[rs]++; use[rm]++; break;   // hi/lo must be mapped
    case K_LDST: use[rn]++; use[rd]++; if (op & (1 << 25)) use[rm]++; break;
    case K_HALF: use[rn]++; use[rd]++; if (!(op & (1 << 22))) use[rm]++; break;
    case K_BL: use[14]++; break;
    case K_CONST: use[r->rd]++; break;
    case K_MRS: use[rd]++; break;
    case K_MSRS: use[rm]++; break;
    case K_ABX:
        if (dp_pc_imm(op)) use[rn]++;
        else { use[rm]++; if (dp_pc_reg(op) && rn != 15) use[rn]++; }
        break;
    case K_AMSR: if (!(op & (1 << 25))) use[rm]++; break;
    case K_AMULTI:
        use[rn] += 2;
        for (int i = 0; i < 15; i++) if (op & (1u << i)) use[i]++;
        break;
    case K_PUSH: case K_POP: case K_LDM: case K_STM: {
        u32 rb = (op >> 16) & 15;
        use[rb] += 2;
        for (int i = 0; i < 8; i++) if (op & (1 << i)) use[i]++;
        if ((op >> 24) & 1 && r->kind == K_PUSH) use[14]++;
        break;
    }
    default: break;
    }
}

// ------------------------------------------------------- ARM front end --
static int arm_rec(u32 op, u32 pc, rec_t *r, bool map)
{
    // v112: add/sub pc, pc, #imm (no S): a pc-relative branch with a known
    // target (the interpreter: the same taken-branch path as B). DKC3 [E]
    // jump tables in IWRAM and ROM (03002f14 sub pc, pc, #0x1e0; 080af4c8 ...).
    if (!gba_xlnodppc && ((op & 0x0FFFF000) == 0x028FF000 || (op & 0x0FFFF000) == 0x024FF000) && (op >> 28) != 0xF) {
        u32 rot = ((op >> 8) & 15) * 2, imm = op & 0xFF;
        imm = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        r->pc = pc; r->op = op; r->kind = K_B; r->n = 1; r->pcv = pc + 8; r->extra = 0;
        r->aux = ((op >> 21) & 15) == 4 ? (pc + 8 + imm) & ~3u : (pc + 8 - imm) & ~3u;
        return K_B;
    }
    int k = classify(op, map);
    if (k == K_NO) return K_NO;
    r->pc = pc; r->op = op; r->kind = (u8)k; r->n = 1; r->pcv = pc + 8; r->extra = 0;
    switch (k) {
    // extra = static internal cycles (gba_timing.h). Data access costs come
    // from the stubs (region), MUL m cycles are computed at run time.
    case K_DP: if (!(op & (1 << 25)) && (op & 0x10)) { r->extra = 1; r->pcv = pc + 12; } break;
    case K_MUL: r->extra = (op >> 21) & 1; break;             // MLA: +1
    case K_MULL: r->extra = 1 + ((op >> 21) & 1); break;      // +1, accumulate +1
    case K_B: case K_BL: r->aux = pc + 8 + (u32)(((s32)(op << 8)) >> 6); break;
    }
    if (k == K_BL) r->rd = 0;           // lr value = pc + 4 (see emission)
    return k;
}

// ----------------------------------------------------- Thumb front end --
#define DPI(opc, S, rn, rd, imm) (0xE2000000 | ((opc) << 21) | ((S) << 20) | ((rn) << 16) | ((rd) << 12) | (imm))
#define DPR(opc, S, rn, rd, rm, type, amt) (0xE0000000 | ((opc) << 21) | ((S) << 20) | ((rn) << 16) | ((rd) << 12) | ((amt) << 7) | ((type) << 5) | (rm))
#define DPRS(opc, S, rn, rd, rs, type, rm) (0xE0000010 | ((opc) << 21) | ((S) << 20) | ((rn) << 16) | ((rd) << 12) | ((rs) << 8) | ((type) << 5) | (rm))
enum { AND, EOR, SUB, RSB, ADD, ADC, SBC, RSC, TST, TEQ, CMP, CMN, ORR, MOV, BIC, MVN };
#define LDST_I(L, B, rn, rd, imm) (0xE5800000 | ((B) << 22) | ((L) << 20) | ((rn) << 16) | ((rd) << 12) | (imm))
#define LDST_R(L, B, rn, rd, rm) (0xE7800000 | ((B) << 22) | ((L) << 20) | ((rn) << 16) | ((rd) << 12) | (rm))
#define HALF_I(L, sh, rn, rd, imm) (0xE1C00090 | ((L) << 20) | ((rn) << 16) | ((rd) << 12) | (((imm) & 0xF0) << 4) | ((sh) << 5) | ((imm) & 0xF))
#define HALF_R(L, sh, rn, rd, rm) (0xE1800090 | ((L) << 20) | ((rn) << 16) | ((rd) << 12) | ((sh) << 5) | (rm))

#ifdef ODSI_DEV
u32 xl_mask;   // XLMASK bisect: 1 no ARM, 2 no Thumb, 4 no ROM literal const, 8 no PUSH/POP/LDM/STM, 16 no BL, 32 no hi-reg ops
#define XM(b) (xl_mask & (b))
#else
#define XM(b) 0
#endif

static bool rom_word(const gba_t *g, u32 a, u32 *out)
{
    u32 o = a & 0x01FFFFFF;
    if ((a >> 24) < 8 || (a >> 24) > 0xD || (a & 3) || o + 4 > g->rom_size) return false;
    const u8 *p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
    if (!p) return false;
    *out = *(const u32 *)p;
    return true;
}

// Short backward Thumb loop: counter or store inside = real work (run it
// natively); else a polling loop (leave it to the interpreter's spin skip).
#ifdef ODSI_RLOOPALL
#define XL_LOOPALL 1                    // A/B (upper bound for S1): every short backward loop native
#else
#define XL_LOOPALL 0
#endif
#ifdef ODSI_RNOCHASE
#define XL_NOCHASE 1
#else
#define XL_NOCHASE 0
#endif
static int src_pre;                     // valid units before src[0] (Thumb: halfwords, ARM: words; loop checks)
static bool tloop_has_counter(const u16 *src, int from, int to)
{
    if (XL_LOOPALL) return true;
    for (int i = from; i < to; i++) {
        u16 op = src[i];
        u32 top = op >> 8;
        if (top >= 0x30 && top <= 0x3F && (op & 0xFF)) return true;          // ADD/SUB imm8 != 0
        if (top >= 0x1C && top <= 0x1F && ((op >> 6) & 7)) return true;     // ADD/SUB imm3 != 0
        if (top >= 0x50 && top <= 0x55) return true;                         // STR/STRH/STRB reg
        if ((top >= 0x60 && top <= 0x67) || (top >= 0x70 && top <= 0x77) ||
            (top >= 0x80 && top <= 0x87) || (top >= 0x90 && top <= 0x97) ||
            (top >= 0xC0 && top <= 0xC7)) return true;                       // stores
        // A call or a push is not a polling loop either (spin_check wants
        // no writes; a callee can do anything). Lazarus' task loop
        // 0821d92a-0821d93c (bl, then a state compare): 41 k exits.
        if (top >= 0xF0 || top == 0xB4 || top == 0xB5 || top == 0x47) return true;
    }
    if (gba_xlnoselfc) return false;
    // v50/v52: a register that updates itself (rd = rd op x: shifts, add/sub
    // register, ALU ops) and that nothing else in the loop sets is progress
    // too (the shift-and-subtract division of agbcc-style libgcc, checksum
    // and bit loops). A register the loop also sets otherwise (a load, a
    // copy, mov #imm) is not: FireRed's IF wait 080008aa (ldrh r1, [r2, #28];
    // adds r0, r3, #0; ands r0, r1; cmp; b) is a polling loop for the spin
    // skip (v50 made it native: DSi FireRed DIFF, cycles split at frame 14).
    u32 defd = 0, self = 0;
    for (int i = from; i < to; i++) {
        u16 op = src[i];
        u32 rd = op & 7, rs = (op >> 3) & 7, r8 = (op >> 8) & 7;
        switch (op >> 11) {
        case 0x00: case 0x01: case 0x02:                     // LSL/LSR/ASR #imm
            if (rd == rs && ((op >> 6) & 31)) self |= 1u << rd; else defd |= 1u << rd;
            break;
        case 0x03:                                            // ADD/SUB register / imm3
            if (!(op & (1 << 10)) && (rd == rs || rd == ((op >> 6) & 7))) self |= 1u << rd;
            else if (rd != rs) defd |= 1u << rd;
            break;
        case 0x04: defd |= 1u << r8; break;                   // MOV #imm8
        case 0x08:
            if ((op >> 10) == 0x10) {                         // ALU
                u32 alu = (op >> 6) & 15;
                if (alu == 8 || alu == 10 || alu == 11) break;            // TST CMP CMN: no write
                if ((alu == 9 || alu == 15) && rd != rs) defd |= 1u << rd;  // NEG MVN: rd = f(rs)
                else self |= 1u << rd;
            } else {
                u32 hd = (op & 7) | ((op >> 4) & 8);
                if ((op >> 8) == 0x44 && hd < 8) self |= 1u << hd;         // ADD hi: rd += rm
                if ((op >> 8) == 0x46 && hd < 8) defd |= 1u << hd;         // MOV hi
            }
            break;
        case 0x09: defd |= 1u << r8; break;                   // LDR pc-relative
        case 0x0A: case 0x0B:
            if (((op >> 9) & 7) >= 3) defd |= 1u << rd;       // loads (register offset)
            break;
        case 0x0D:
            // v131: ldr rd, [rd, #imm] = a pointer chase (list walk) when
            // nothing else in the loop sets rd: progress. MMZ3 080e9ad0
            // (ldrh; cmp; beq; ldr r2, [r2]; cmp r2, #0; bne): 11 k
            // interpreted instructions per frame. A poll that reloads the
            // address (ldr r0, =flag; ldr r0, [r0]) keeps rd in defd.
            if (rd == rs && !XL_NOCHASE) self |= 1u << rd; else defd |= 1u << rd;
            break;
        case 0x0F: case 0x11: defd |= 1u << rd; break;        // LDRB / LDRH immediate
        case 0x13: case 0x14: case 0x15: defd |= 1u << r8; break;   // LDR sp-relative, ADD rd, pc / sp
        case 0x19: defd |= op & 0xFF; break;                  // LDMIA
        case 0x17: if ((op >> 8) == 0xBC || (op >> 8) == 0xBD) defd |= op & 0xFF; break;   // POP
        }
    }
    return (self & ~defd & 0xFF) != 0;
}

// One Thumb instruction (or a BL pair) -> record. i = index in src.
static int thumb_rec(const u16 *src, int i, int nsrc, u32 base, bool rom, rec_t *r, bool map)
{
    u16 op = src[i];
    u32 pc = base + 2 * (u32)i;
    u32 rd = op & 7, rs = (op >> 3) & 7, ro = (op >> 6) & 7, r8 = (op >> 8) & 7;
    u32 a = 0;
    int k = K_DP;
    r->pc = pc; r->n = 1; r->extra = 0; r->pcv = pc + 4; r->aux = 0;
    switch (op >> 11) {
    case 0x00: case 0x01: case 0x02:                          // LSL/LSR/ASR #imm
        a = DPR(MOV, 1, 0, rd, rs, (op >> 11) & 3, (op >> 6) & 31); break;
    case 0x03: {                                              // ADD/SUB reg / imm3
        bool imm = op & (1 << 10), sub = op & (1 << 9);
        a = imm ? DPI(sub ? SUB : ADD, 1, rs, rd, ro) : DPR(sub ? SUB : ADD, 1, rs, rd, ro, 0, 0);
        break;
    }
    case 0x04: a = DPI(MOV, 1, 0, r8, op & 0xFF); break;
    case 0x05: a = DPI(CMP, 1, r8, 0, op & 0xFF); break;
    case 0x06: a = DPI(ADD, 1, r8, r8, op & 0xFF); break;
    case 0x07: a = DPI(SUB, 1, r8, r8, op & 0xFF); break;
    case 0x08:
        if (!(op & 0x400)) {                                  // ALU
            switch ((op >> 6) & 15) {
            case 0x0: a = DPR(AND, 1, rd, rd, rs, 0, 0); break;
            case 0x1: a = DPR(EOR, 1, rd, rd, rs, 0, 0); break;
            case 0x2: a = DPRS(MOV, 1, 0, rd, rs, 0, rd); break;
            case 0x3: a = DPRS(MOV, 1, 0, rd, rs, 1, rd); break;
            case 0x4: a = DPRS(MOV, 1, 0, rd, rs, 2, rd); break;
            case 0x5: a = DPR(ADC, 1, rd, rd, rs, 0, 0); break;
            case 0x6: a = DPR(SBC, 1, rd, rd, rs, 0, 0); break;
            case 0x7: a = DPRS(MOV, 1, 0, rd, rs, 3, rd); break;
            case 0x8: a = DPR(TST, 1, rd, 0, rs, 0, 0); break;
            case 0x9: a = DPI(RSB, 1, rs, rd, 0); break;
            case 0xA: a = DPR(CMP, 1, rd, 0, rs, 0, 0); break;
            case 0xB: a = DPR(CMN, 1, rd, 0, rs, 0, 0); break;
            case 0xC: a = DPR(ORR, 1, rd, rd, rs, 0, 0); break;
            case 0xD: a = 0xE0100090 | (rd << 16) | (rd << 8) | rs; k = K_MUL; r->extra = 0; break;   // MULS rd, rs, rd (m cycles: run time)
            case 0xE: a = DPR(BIC, 1, rd, rd, rs, 0, 0); break;
            case 0xF: a = DPR(MVN, 1, 0, rd, rs, 0, 0); break;
            }
        } else {                                              // hi registers / BX
            if (XM(32)) return K_NO;
            u32 hd = (op & 7) | ((op >> 4) & 8), hs = (op >> 3) & 15;
            switch ((op >> 8) & 3) {
            // MOV pc, Rm / ADD pc, Rm: a computed jump that stays Thumb (the
            // switch tables of modern GCC and agbcc: ldr r3, [r2, r3]; mov
            // pc, r3). Emitted as a Thumb BX without the state test (aux 1:
            // MOV, 2: ADD with pc + 4); the interpreter takes the same
            // refill path (thumb_done).
            case 0: if (hd == 15) { if (hs == 15 || gba_xlnomovpc) return K_NO; k = K_BX; r->rd = (u8)hs; r->aux = 2; a = 0xE0000000; break; }
                    a = DPR(ADD, 0, hd, hd, hs, 0, 0); break;
            case 1: a = DPR(CMP, 1, hd, 0, hs, 0, 0); break;
            case 2: if (hd == 15) { if (hs == 15 || gba_xlnomovpc) return K_NO; k = K_BX; r->rd = (u8)hs; r->aux = 1; a = 0xE0000000; break; }
                    a = DPR(MOV, 0, 0, hd, hs, 0, 0); break;
            default:                                          // BX rm (BLX: ARMv5 only)
                if (op & 0x80) return K_NO;
                if (hs == 15) {                               // v94: BX pc (Thumb -> ARM veneer: bx pc; nop; ARM code):
                    if (gba_xlnobxpc || gba_xlnoastate) return K_NO;   // a jump to the known ARM address (pc + 4) & ~3
                    k = K_BX; r->rd = 14; r->aux = 4; a = 0xE0000000;
                    break;
                }
                k = K_BX; r->rd = (u8)hs; r->aux = 0; a = 0xE0000000;
                break;
            }
        }
        break;
    case 0x09: {                                              // LDR rd, [pc, #imm]
        u32 addr = ((pc + 4) & ~3u) + (op & 0xFF) * 4, v;
        if (rom && !XM(4) && rom_word(tg, addr, &v)) { k = K_CONST; r->rd = (u8)r8; r->aux = v; r->extra = 1; }   // extra 1: a Game Pak literal load (timing)
        else { a = LDST_I(1, 0, 15, r8, (op & 0xFF) * 4); r->pcv = (pc + 4) & ~3u; k = K_LDST; r->extra = 0; }
        break;
    }
    case 0x0A: case 0x0B: {                                   // register offset
        switch ((op >> 9) & 7) {
        case 0: a = LDST_R(0, 0, rs, rd, ro); k = K_LDST; break;     // STR
        case 1: a = HALF_R(0, 1, rs, rd, ro); k = K_HALF; break;     // STRH
        case 2: a = LDST_R(0, 1, rs, rd, ro); k = K_LDST; break;     // STRB
        case 3: a = HALF_R(1, 2, rs, rd, ro); k = K_HALF; break;     // LDRSB
        case 4: a = LDST_R(1, 0, rs, rd, ro); k = K_LDST; break;     // LDR
        case 5: a = HALF_R(1, 1, rs, rd, ro); k = K_HALF; break;     // LDRH
        case 6: a = LDST_R(1, 1, rs, rd, ro); k = K_LDST; break;     // LDRB
        default: a = HALF_R(1, 3, rs, rd, ro); k = K_HALF; break;    // LDRSH
        }
        break;
    }
    case 0x0C: a = LDST_I(0, 0, rs, rd, ((op >> 6) & 31) * 4); k = K_LDST; r->extra = 0; break;
    case 0x0D: a = LDST_I(1, 0, rs, rd, ((op >> 6) & 31) * 4); k = K_LDST; r->extra = 0; break;
    case 0x0E: a = LDST_I(0, 1, rs, rd, (op >> 6) & 31); k = K_LDST; r->extra = 0; break;
    case 0x0F: a = LDST_I(1, 1, rs, rd, (op >> 6) & 31); k = K_LDST; r->extra = 0; break;
    case 0x10: a = HALF_I(0, 1, rs, rd, ((op >> 6) & 31) * 2); k = K_HALF; r->extra = 0; break;
    case 0x11: a = HALF_I(1, 1, rs, rd, ((op >> 6) & 31) * 2); k = K_HALF; r->extra = 0; break;
    case 0x12: a = LDST_I(0, 0, 13, r8, (op & 0xFF) * 4); k = K_LDST; r->extra = 0; break;
    case 0x13: a = LDST_I(1, 0, 13, r8, (op & 0xFF) * 4); k = K_LDST; r->extra = 0; break;
    case 0x14: k = K_CONST; r->rd = (u8)r8; r->aux = ((pc + 4) & ~3u) + (op & 0xFF) * 4; break;   // ADD rd, pc
    case 0x15: a = DPI(ADD, 0, 13, r8, (15 << 8) | (op & 0xFF)); break;                          // ADD rd, sp (imm ror 30)
    case 0x16: case 0x17:
        if ((op & 0xFF00) == 0xB000) {                        // ADD/SUB sp, #imm
            a = DPI((op & 0x80) ? SUB : ADD, 0, 13, 13, (15 << 8) | (op & 0x7F));
        } else if ((op & 0xF600) == 0xB400) {                 // PUSH / POP
            if (XM(8)) return K_NO;
            u32 list = op & 0xFF, R = (op >> 8) & 1;
            if (!list && !R) return K_NO;
            k = (op & 0x800) ? K_POP : K_PUSH;
            a = list | (13u << 16) | (R << 24);
            u32 n = (u32)__builtin_popcount(list) + R;
            (void)n;
        } else return K_NO;
        break;
    case 0x18: case 0x19: {                                   // STMIA / LDMIA
        if (XM(8)) return K_NO;
        u32 list = op & 0xFF;
        if (!list) return K_NO;
        // v123: STMIA with Rb in the list, not the lowest: the interpreter stores the new base.
        if (!(op & 0x800) && (list & (1u << ((op >> 8) & 7))) && (list & ((1u << ((op >> 8) & 7)) - 1))) return K_NO;
        k = (op & 0x800) ? K_LDM : K_STM;
        a = list | (r8 << 16);
        break;
    }
    case 0x1A: case 0x1B: {                                   // B<cond> / SWI
        u32 c = (op >> 8) & 15;
        if (c >= 0xE) return K_NO;
        u32 t = pc + 4 + (u32)((s32)(int8_t)(op & 0xFF) << 1);
        if (t < pc && pc - t <= 32) {                         // polling loop: spin skip
            int from = (int)((s32)(t - base) / 2);                // < 0: loop head before the block (exit)
            if (from < -src_pre || !tloop_has_counter(src, from, i)) return K_NO;
        }
        a = (c << 28) | 0x0A000000; k = K_B; r->aux = t;
        break;
    }
    case 0x1C: {                                              // B
        u32 t = pc + 4 + (u32)(((s32)(op << 21)) >> 20);
        if (t < pc && pc - t <= 32) {
            int from = (int)((s32)(t - base) / 2);
            if (from < -src_pre || !tloop_has_counter(src, from, i)) return K_NO;
        }
        a = 0xEA000000; k = K_B; r->aux = t;
        break;
    }
    case 0x1E: {                                              // BL pair
        if (XM(16)) return K_NO;
        if (i + 1 >= nsrc || (src[i + 1] >> 11) != 0x1F) return K_NO;
        u32 hi = pc + 4 + (u32)(((s32)(op << 21)) >> 9);
        u32 t = (hi + ((src[i + 1] & 0x7FF) << 1)) & ~1u;
        k = K_BL; a = 0xEB000000; r->aux = t; r->n = 2; r->rd = 1;   // lr = (pc + 4) | 1
        break;
    }
    case 0x1F:                                                // v89: BL low half alone: pc = lr + off, lr = next | 1
        // (Golden Sun's indirect calls: mov lr, rX; .hword 0xF800). The interpreter runs it as
        // one instruction with a branch refill (T_f8), as MOV pc, Rm: a Thumb BX without the state test.
        if (gba_xlnoblsuf) return K_NO;
        k = K_BX; r->rd = 14; r->aux = 3 | ((op & 0x7FF) << 9); a = 0xE0000000;
        break;
    default: return K_NO;                                     // undefined
    }
    if (k == K_DP || k == K_MUL || k == K_LDST || k == K_HALF) {
        int c = classify(a, map);
        if (c != k) return K_NO;
    }
    r->op = a; r->kind = (u8)k;
    if (k == K_DP && !(a & (1 << 25)) && (a & 0x10)) r->extra = 1;   // shift by register: +1 internal cycle
    return k;
}

// --------------------------------------------------------- emission -----
static u32 pn, px;                      // pending counts (since the last flush)
static struct { u32 at, pc, n, x; } miss[3 * AMAX];   // memory misses (sequential exits)
// M3: taken-branch exits with the event due (branch-edge checks, linked-entry
// checks): exit to the target, no xl_seq.
static struct { u32 at, pc; } tex[3 * AMAX];
static int ntex;
// M2c: inline SP PUSH/POP of ROM blocks: the out-of-line slow part per site
// (bl range stub; byte count; miss word with the site's counts; b back).
static struct { u32 at, cont, pc, n, x, bytes; const u32 *stub; } pool[AMAX];
static int npool;
static bool T_ROMBLK;                   // the block's code is in the Game Pak (no own-range store check needed)
static int nmiss;
static struct { u32 at, cond, idx; } fwd[AMAX];
static int nfwd;
static s32 label_at[AMAX];
static u32 epi_at;
static u32 *epi_abs;                    // shared exit (fixed-mapping Thumb blocks), else NULL
// Thumb blocks use a fixed mapping: GBA r0-r7 -> host r0-r7, SP -> r8,
// LR -> r9. One shared entry/exit loads/stores them, so a block holds only
// its body (TEST_LOG 1n: per-block prologue/epilogue made blocks ~170 words).
static u32 *tx_entry, *tx_exit;
u32 *jita_arena_lo, *jita_arena_hi;      // for the DEV pc sampler
u32 jita_stub_lo, jita_stub_hi;
// Link slots in use (to unlink on eviction).
#define XL_SLOTS 8192
static u32 *slot_list[XL_SLOTS];
static u32 nslots;


static void flush(void)
{
    if (pn) E(0xE28AA000 | pn);         // add r10, r10, #n
    if (px) E(0xE28AA800 | px);         // add r10, r10, #x << 16
    pn = px = 0;
}

static void add_extra(u32 cond, u32 x) { if (x) E((cond << 28) | 0x028AA800 | x); }

static u32 epi_branch(u32 cond)         // branch to the block's epilogue
{
    if (epi_abs) return (cond << 28) | 0x0A000000 | (((s32)(reach(epi_abs) - (cb + cn + 2))) & 0x00FFFFFF);
    return b_word(cond, cn, epi_at);
}

static void exit_to(u32 cond, u32 pc)   // counts must be flushed
{
    ldr_const(cond, SA, pc);
    E(epi_branch(cond));
}

static void add_miss(u32 pc)            // the next word: branch to the miss exit
{
    if (nmiss >= 3 * AMAX) { ovf = true; ovf_cap = true; return; }
    miss[nmiss].at = cn; miss[nmiss].pc = pc; miss[nmiss].n = pn; miss[nmiss].x = px; nmiss++;
    E(0);
}
static void add_tex(u32 pc)             // M3: the next word: branch to a taken-branch exit to pc (counts flushed)
{
    if (ntex >= 3 * AMAX) { ovf = true; ovf_cap = true; return; }
    tex[ntex].at = cn; tex[ntex].pc = pc; ntex++;
    E(0);
}
// M3: the event is due after this taken branch (used > lim): leave to target.
// r10 must hold all counts (flush() first). Flags kept.
static void due_check(u32 target)
{
    ldr_g(SB, OFF_DL);                  // ldr lr, [r12, #jit_dyn_lim]   (lim << 16)
    E(0xE08AB80A);                      // add r11, r10, r10, lsl #16    (n + x in the top half)
    E(0xE04EB00B);                      // sub r11, lr, r11
    E(0xE1A0BFCB);                      // mov r11, r11, asr #31   (0: not due, -1: due)
    E(0xE08FF10B);                      // add pc, pc, r11, lsl #2 (0: skip the next word, -1: run it)
    add_tex(target);                    // b <exit to target> (out of line)
}
static void set_seq(void)               // M3: this exit is sequential (no event point)
{
    E(0xE3A0E001);                      // mov lr, #1
    E(0xE5CCE000 | OFF_XLSEQ);          // strb lr, [r12, #xl_seq]
}

// ---- timing (gba_timing.h, same model as the interpreter) ----
// Each record pays the opcode fetch that follows it (S of the code region;
// static). Game Pak code with prefetch (T_PF): a run of k fetches saves
// min(credit, k * (S - 1)) cycles; tseg() applies that at every point where
// the credit changes or is needed (data access, internal cycles, branch,
// exit, label). The credit lives in g->pf_c (DTCM).
static bool T_PF, T_ROMNP, T_THUMB, T_CZERO;
static u32 T_SM1, T_K, T_CAP, T_NX, T_DW, T_RMAX;   // T_DW / T_RMAX: worst data access / refill (budget)

static void tseg(u32 add)
{
    if (!T_PF) return;
    flush();
    u32 K = T_K * T_SM1;
    if (K > T_CAP) K = T_CAP;                    // credit <= cap: all of it can be used
    T_K = 0;
    if (T_CZERO) {
        if (!add) return;
        u32 v = add < T_CAP ? add : T_CAP;
        E(0xE3A0E000 | v);                       // mov lr, #v
        E(0xE5CCE000 | OFF_PFC);                 // strb lr, [r12, #pf_c]
        T_CZERO = false;
        return;
    }
    if (!K && !add) return;
    if (gba_xltseginl && !add) {                 // A/B: use credit only, inline (flag-free)
        E(0xE5DCB000 | OFF_PFC);                 // ldrb r11, [r12, #pf_c]
        E(0xE24BE000 | K);                       // sub lr, r11, #K
        E(0xE1CEEFCE);                           // bic lr, lr, lr, asr #31   (c' = max(c - K, 0))
        E(0xE5CCE000 | OFF_PFC);                 // strb lr, [r12, #pf_c]
        E(0xE04BB00E);                           // sub r11, r11, lr          (s)
        E(0xE04AA80B);                           // sub r10, r10, r11, lsl #16
        T_CZERO = false;
        return;
    }
    if (gba_xltseginl && !K && add < 256) {      // A/B: add credit only, inline
        E(0xE5DCB000 | OFF_PFC);                 // ldrb r11, [r12, #pf_c]
        E(0xE28BB000 | add);                     // add r11, r11, #add
        E(0xE24BE000 | T_CAP);                   // sub lr, r11, #cap
        E(0xE00EEFCE);                           // and lr, lr, lr, asr #31
        E(0xE28EB000 | T_CAP);                   // add r11, lr, #cap
        E(0xE5CCB000 | OFF_PFC);                 // strb r11, [r12, #pf_c]
        T_CZERO = false;
        return;
    }
    if (!add && K <= TK_MAX && tk_n[K]) {        // use credit only: per-K helper in the tier
        E(bl_abs(tk_n[K]));
        T_CZERO = false;
        return;
    }
    if (tseg_k && !add) {                        // use credit only: short helper
        E(0xE3A0B000 | K);                       // mov r11, #K
        E(bl_abs(tseg_k));
        T_CZERO = false;
        return;
    }
    if (tseg_a && !K && add < 256) {             // add credit only: short helper
        E(0xE3A0B000 | add);                     // mov r11, #add
        E(bl_abs(tseg_a));
        T_CZERO = false;
        return;
    }
    if (tseg_stub && add < 256) {                // 2-3 words: helper in ITCM (code density: I-cache)
        E(0xE3A0B000 | K);                       // mov r11, #K
        if (add) E(0xE38BBC00 | add);            // orr r11, r11, #add << 8
        E(bl_abs(tseg_stub));
        T_CZERO = false;
        return;
    }
    E(0xE5DCB000 | OFF_PFC);                     // ldrb r11, [r12, #pf_c]
    if (K) {
        E(0xE24BE000 | K);                       // sub lr, r11, #K
        E(0xE00EEFCE);                           // and lr, lr, lr, asr #31
        E(0xE28EE000 | K);                       // add lr, lr, #K        (lr = min(c, K))
        E(0xE04BB00E);                           // sub r11, r11, lr
        E(0xE04AA80E);                           // sub r10, r10, lr, lsl #16
    }
    if (add) {
        E(0xE28BB000 | add);                     // add r11, r11, #add
        E(0xE24BE000 | T_CAP);                   // sub lr, r11, #cap
        E(0xE00EEFCE);                           // and lr, lr, lr, asr #31
        E(0xE28EB000 | T_CAP);                   // add r11, lr, #cap      (min(c, cap))
    }
    E(0xE5CCB000 | OFF_PFC);                     // strb r11, [r12, #pf_c]
}

// Pipeline refill of a taken branch to a known target (+ credit = 0).
static void trefill_k(u32 cond, u32 t, bool keep_credit)
{
    u32 rr = (t >> 24) & 15;
    u32 ref = T_THUMB ? tg->tns16[rr] : (u32)tg->tn32[rr] + tg->ts32[rr];
    add_extra(cond, ref);
    if (!keep_credit) return;
    E(0xE3A0E000);                               // mov lr, #0
    E((cond << 28) | 0x05CCE000 | OFF_PFC);      // strb<cond> lr, [r12, #pf_c]
}
static void trefill(u32 cond, u32 t) { trefill_k(cond, t, false); }   // fast model: no credit
// Branch inside the block: the credit matters only in Game Pak code.
static void trefill_in(u32 cond, u32 t) { trefill_k(cond, t, T_PF); }
// Exit to a known target through a link slot (Thumb Game Pak blocks): the
// slot holds the shared exit until the runtime links it to the target's
// linked entry. The exit stores the address of its 'ldr pc' in g->xl_slot.
static bool T_LINK;
static bool xl_link_on = true;          // emit link slots and linked entries (Thumb Game Pak blocks)
// v61: ARM RAM block links. An exit to a known target stores the GBA
// registers and flags (the block's link epilogue), tags g->xl_slot with its
// slot word (bit 0 set) and jumps through it: first to atx_exit (counts,
// return to xlate_enter, which links the slot), then straight to the next
// block's linked entry (budget, source pages, then its own register loads).
static bool A_LINK;
static u32 *atx_exit;                   // shared ARM exit: str r10 -> jit_dyn_n; r0 = r11; return
static u32 epi_link_at;                 // the block's link epilogue (word index)
// v68: dynamic ARM exits (BX, MOV pc) store the registers and flags (the
// block's epi_dyn) and go to atx_dyn (shared): pipeline refill at the target,
// to Thumb: CPSR T, brk, the next pc tagged with bit 0 (xlate_enter).
static u32 *atx_dyn;
static u32 epi_dyn_at;
#ifndef XLB_HOST
void odsi_xl_io(void);                  // xl_io.s (M2b: the KEYINPUT routine falls back to it)
#endif
// v69: Thumb BX to ARM: bl ttx_arm (r11 = raw target; refill N32 + S32 at the
// target, CPSR T clear, brk, r11 = target | 1 as the tag), then the epilogue.
static u32 *ttx_arm;
static u32 *ttx_link_w;                 // v146b: tx_exit's word that holds ttx_link (the Thumb -> ARM link stub)
static void exit_link(u32 t)
{
    if (A_LINK) {
        ldr_const(0xE, SA, t);                   // r11 = target
        E(0xE28FE000);                           // add lr, pc, #0   (lr = the slot word below)
        E(b_word(0xE, cn, epi_link_at));         // b epi_link
        E((u32)(uintptr_t)atx_exit);             // slot: atx_exit until linked
        return;
    }
    if (!T_LINK) { exit_to(0xE, t); return; }
    ldr_const(0xE, SA, t);                       // r11 = target (for the shared exit)
    E(0xE1A0E00F);                               // mov lr, pc        (= address of the ldr pc below)
    E(0xE58CE000 | OFF_XLSLOT);                  // str lr, [r12, #xl_slot]
    ldr_const(0xE, 15, (u32)(uintptr_t)tx_exit); // ldr pc, [pc, #slot]
}
// Dynamic exit (BX, POP {pc}; r11 = Thumb target, bit 0 clear) with a
// one-entry inline cache: word X3 = cached target pc (1: none), X12 = its
// linked entry (tx_exit: none). Hit: as a static link (the linked entry does
// the budget check). Miss: xl_slot = X11, normal exit; the dispatcher fills
// both words (an 'ldr pc, [pc, #-4]' slot = dynamic). No flags changed.
// Shared table for dynamic exits (returns that alternate between call
// sites miss the one-entry inline cache: Lazarus 906,302 re-links per bench).
// Entry: Thumb target pc, its linked entry. xlate_enter fills it; every
// eviction (slots_evict) and arena_reset clears what it removes.
static u32 dtab[2 * 256] __attribute__((aligned(32)));
// v123: empty entries hold pc 1 (never a Thumb r11: bit 0 clear); 0 is a real target (bx to 0).
static void dtab_clear(void) { for (u32 i = 0; i < 256; i++) { dtab[2 * i] = 1; dtab[2 * i + 1] = 0; } }
// v148u: own table for the ARM->Thumb cross-state link (filled after its misses, read only by it).
// Sharing dtab with the Thumb dynamic exits crashed (lazarus frame 16, IRQ stack); see TEST_LOG v148u.
static u32 dtab_x[2 * 256] __attribute__((aligned(32)));
static void dtab_x_clear(void) { for (u32 i = 0; i < 256; i++) { dtab_x[2 * i] = 1; dtab_x[2 * i + 1] = 0; } }
static inline void dtab_x_put(u32 pc, const u32 *lent) { u32 *e = &dtab_x[(pc >> 1) & 0x1FE]; e[0] = pc; e[1] = (u32)(uintptr_t)lent; }
static inline void dtab_put(u32 pc, const u32 *lent) { u32 *e = &dtab[(pc >> 1) & 0x1FE]; e[0] = pc; e[1] = (u32)(uintptr_t)lent; }
// v100: the same for ARM dynamic exits (atx_dyn: BX, MOV pc, LDR pc to ARM
// code): target pc -> the ARM block's linked entry (budget, due, source
// pages). 1942's bytecode engine (IWRAM: ldrpl pc, [r10, r0, lsl #2] per
// opcode) went through xlate_enter on every opcode: dispatcher 51 % of DSi
// time. Empty entry: pc 1 (never an ARM target). xlate_enter fills it after
// an ARM dynamic exit (xl_slot = 2); evictions and arena_reset clear it.
static u32 dtab_a[2 * 256] __attribute__((aligned(32)));
static inline void dtab_a_put(u32 pc, const u32 *lent) { u32 *e = &dtab_a[2 * ((pc >> 2) & 255)]; e[0] = pc; e[1] = (u32)(uintptr_t)lent; }
static void dtab_a_clear(void) { for (u32 i = 0; i < 256; i++) { dtab_a[2 * i] = 1; dtab_a[2 * i + 1] = 0; } }
static void exit_dyn(void)
{
    if (!T_LINK || gba_xlnodyn) { E(epi_branch(0xE)); return; }
    E(0xE59FE004);                               // X0  ldr lr, [pc, #4]      (X3)
    E(0xE04BE00E);                               // X1  sub lr, r11, lr
    E(0xEA000000);                               // X2  b X4
    E(1);                                        // X3  cached pc
    E(0xE16FEF1E);                               // X4  clz lr, lr
    E(0xE1A0E2AE);                               // X5  lsr lr, lr, #5        (1: hit)
    E(0xE08FF10E);                               // X6  add pc, pc, lr, lsl #2
    E(0xE1A00000);                               // X7  nop
    E(0xEA000003);                               // X8  b X13                 (miss)
    E(0xE1A0E00F);                               // X9  mov lr, pc            (X11)
    E(0xE58CE000 | OFF_XLSLOT);                  // X10 str lr, [r12, #xl_slot]
    E(0xE51FF004);                               // X11 ldr pc, [pc, #-4]     (X12)
    E((u32)(uintptr_t)tx_exit);                  // X12 linked entry
    u32 x11 = cn - 2;
    if (!gba_xlnodt) {
        // Per-site miss: the shared table dtab (target pc -> linked entry,
        // filled by xlate_enter) before leaving. Flags kept (no compare
        // instruction); r0 lent through the stack (DTCM).
        E(0xE52D0004);                           // str r0, [sp, #-4]!
        ldr_const(0xE, 0, (u32)(uintptr_t)dtab); // ldr r0, =dtab
        E(0xE20BEFFF);                           // and lr, r11, #0x3FC     (index (pc >> 2) & 255, x4)
        E(0xE080008E);                           // add r0, r0, lr, lsl #1  (8-byte entries)
        E(0xE590E000);                           // ldr lr, [r0]            (entry pc)
        E(0xE04EE00B);                           // sub lr, lr, r11
        E(0xE16FEF1E);                           // clz lr, lr
        E(0xE1A0E2AE);                           // lsr lr, lr, #5          (1: hit)
        E(0xE08FF10E);                           // add pc, pc, lr, lsl #2
        E(0xE1A00000);                           // nop
        u32 bmiss = cn; E(0);                    // b miss
        E(0xE590E004);                           // ldr lr, [r0, #4]        (linked entry)
        E(0xE49D0004);                           // ldr r0, [sp], #4
        E(0xE24FB000 | ((cn + 2 - x11) * 4));    // sub r11, pc, #(X11)     (xl_slot as for the site's own cache)
        E(0xE58CB000 | OFF_XLSLOT);              // str r11, [r12, #xl_slot]
        E(0xE1A0F00E);                           // mov pc, lr
        cb[bmiss] = b_word(0xE, bmiss, cn);
        E(0xE49D0004);                           // miss: ldr r0, [sp], #4
    }
    E(0xE24FE000 | ((cn + 2 - x11) * 4));        // sub lr, pc, #(X11)
    E(0xE58CE000 | OFF_XLSLOT);                  // str lr, [r12, #xl_slot]
    E(epi_branch(0xE));
}
static void exit_branch(u32 cond, u32 t)
{
    trefill(cond, t);
    if (cond == 0xE && (T_LINK || A_LINK)) exit_link(t); else exit_to(cond, t);
}

// Refill to the Thumb target in r11 (BX, POP {pc}): table lookup.
static void trefill_dyn(void)
{
    E(0xE1A0EC2B);                               // mov lr, r11, lsr #24
    E(0xE20EE00F);                               // and lr, lr, #15
    E(0xE08CE00E);                               // add lr, r12, lr
    E(0xE5DEE000 | OFF_TNS16);                   // ldrb lr, [lr, #tns16]
    E(0xE08AA80E);                               // add r10, r10, lr, lsl #16
}

// Opcode fetch(es) after a record. data: it accessed memory (prefetch off:
// the next fetch is N).
static void tpost(u32 n, bool data)
{
    pn += n;
    px += n * T_SM1;
    if (T_PF) T_K += n;
    if (T_ROMNP && data) px += T_NX;
}

// MUL internal cycles m (1..4) from the multiplier operand, + static extra,
// at run time; Game Pak code with prefetch: credit += them. cond: as the op.
// A later MUL by the same operand (no write to it, no label, check or exit
// between): its m is the same, so this MUL charges both. extra of that MUL,
// or ~0 for none; the later MUL then emits no timing (tmul_skip).
static u32 tmul_twice = ~0u;
static bool tmul_skip;

static void tmul(u32 cond, u32 hs, bool sgn, u32 extra, bool always)
{
    u32 c = cond << 28;
    if (tmul_skip) { tmul_skip = false; return; }
    if (!T_PF && !gba_xlmtab) {
        // m = 4 - clz(x | 0xFF) / 8 (clz 0..24), without a table load:
        // r10 += (4 + extra) << 16, then -= (clz & 0x18) << 13
        if (sgn) {
            E(c | 0x0020BFC0 | (hs << 16) | hs);    // eor r11, hs, hs, asr #31
            E(c | 0x038BB0FF);                      // orr r11, r11, #0xFF
        } else E(c | 0x0380B0FF | (hs << 16));      // orr r11, hs, #0xFF
        E(c | 0x016FBF1B);                          // clz r11, r11
        E(c | 0x020BB018);                          // and r11, r11, #0x18
        if (always) px += 4 + extra;                // unconditional: static part in the pending count
        else E(c | 0x028AA800 | (4 + extra));       // add r10, r10, #(4+extra) << 16
        if (tmul_twice != ~0u && always) {          // and the later MUL by the same operand
            px += 4 + tmul_twice;
            E(c | 0x004AA70B);                      // sub r10, r10, r11, lsl #14   (twice the m reduction)
            tmul_twice = ~0u;
            return;
        }
        E(c | 0x004AA68B);                          // sub r10, r10, r11, lsl #13
        return;
    }
    if (sgn) E(c | 0x0020BFC0 | (hs << 16) | hs);   // eor r11, hs, hs, asr #31
    else E(c | 0x01A0B000 | hs);                    // mov r11, hs
    E(c | 0x016FBF1B);                              // clz r11, r11
    E(c | 0x008CB00B);                              // add r11, r12, r11
    E(c | 0x05DBB000 | OFF_MTAB);                   // ldrb r11, [r11, #mtab]   (m: 1..4)
    if (extra) E(c | 0x028BB000 | extra);           // add r11, r11, #extra
    E(c | 0x008AA80B);                              // add r10, r10, r11, lsl #16
    if (T_PF) {
        E(c | 0x05DCE000 | OFF_PFC);                // ldrb lr, [r12, #pf_c]
        E(c | 0x008EE00B);                          // add lr, lr, r11
        E(c | 0x024EB000 | T_CAP);                  // sub r11, lr, #cap
        E(c | 0x000BBFCB);                          // and r11, r11, r11, asr #31
        E(c | 0x028BE000 | T_CAP);                  // add lr, r11, #cap
        E(c | 0x05CCE000 | OFF_PFC);                // strb lr, [r12, #pf_c]
    }
}

static u32 src_reg(u32 r, u32 pcval, u32 *used, u32 *cache_r, u32 *cache_h)
{
    if (mapped(r)) return hmap[r];
    for (int i = 0; i < 2; i++) if (cache_r[i] == r) return cache_h[i];
    u32 s = !(*used & 1) ? SA : SB;
    *used |= s == SA ? 1 : 2;
    if (r == 15) ldr_const(0xE, s, pcval);
    else ldr_g(s, r * 4);
    int slot = cache_r[0] == 0xFF ? 0 : 1;
    cache_r[slot] = r; cache_h[slot] = s;
    return s;
}

static u32 inv(u32 cond) { return cond ^ 1; }

static void emit_dp(const rec_t *rc)
{
    u32 op = rc->op, cond = op >> 28, opc = (op >> 21) & 15;
    bool I = op & (1 << 25), regsh = !I && (op & 0x10);
    bool test = opc >= 8 && opc <= 11, nrn = opc == 13 || opc == 15;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool simple = (nrn || mapped(rn)) && (I || mapped(rm)) && (!regsh || mapped(rs)) && (test || mapped(rd));
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;
    if (wrap) { skip = cn; E(0); }
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hn = nrn ? 0 : src_reg(rn, rc->pcv, &used, cr, ch);
    u32 hm = I ? 0 : src_reg(rm, rc->pcv, &used, cr, ch);
    u32 hs = regsh ? src_reg(rs, rc->pcv, &used, cr, ch) : 0;
    u32 hd = 0;
    if (!test) hd = mapped(rd) ? hmap[rd] : (!(used & 1) ? SA : (!(used & 2) ? SB : SA));
    if (cond != 0xE) add_extra(ic, rc->extra);              // before the op: flags not yet changed
    u32 w = (ic << 28) | (op & 0x0FF00000) | (hn << 16) | (hd << 12);
    if (I) w |= op & 0xFFF;
    else if (regsh) w |= (hs << 8) | (op & 0xF0) | hm;
    else w |= (op & 0xFF0) | hm;
    E(w);
    if (!test && !mapped(rd)) str_g(ic, hd, rd * 4);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

// v142: a patched data-processing immediate: the instruction word is read
// from GBA memory (host copy) at run time, imm = imm8 ror (2 * rot), then the
// register form. S = 0 (no flags); rn mapped or none (MOV/MVN).
static void emit_dp_vimm(const rec_t *rc)
{
    u32 op = rc->op, cond = op >> 28, opc = (op >> 21) & 15;
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    bool nrn = opc == 13 || opc == 15;
    u32 skip = 0;
    if (cond != 0xE) { skip = cn; E(0); }
    u32 pc = rc->pc;
    const u8 *host = (pc >> 24) == 3 ? tg->iwram + (pc & 0x7FFC) : tg->ewram + (pc & 0x3FFFC);
    ldr_const(0xE, SA, (u32)(uintptr_t)host);
    E(0xE59BB000);                                  // ldr r11, [r11]          (the instruction now)
    E(0xE20BEC0F);                                  // and lr, r11, #0xF00
    E(0xE1A0E3AE);                                  // mov lr, lr, lsr #7      (2 * rot)
    E(0xE20BB0FF);                                  // and r11, r11, #0xFF
    E(0xE1A0BE7B);                                  // mov r11, r11, ror lr    (the immediate)
    u32 hn = nrn ? 0 : mapped(rn) ? hmap[rn] : (ldr_g(SB, rn * 4), SB);
    u32 hd = mapped(rd) ? hmap[rd] : SB;
    E(0xE0000000 | (0xEu << 28) | (op & 0x01F00000) | (hn << 16) | (hd << 12) | SA);
    if (!mapped(rd)) str_g(0xE, SB, rd * 4);
    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
}

static void emit_mul(const rec_t *rc)
{
    u32 op = rc->op, cond = op >> 28;
    u32 d = (op >> 16) & 15, acc = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool A = op & (1 << 21);
    bool simple = mapped(d) && mapped(rs) && mapped(rm) && (!A || mapped(acc));
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;
    if (wrap) { skip = cn; E(0); }
    // m cycles first: tmul uses r11/lr, where unmapped operands are loaded below
    tmul(ic, mapped(rs) ? hmap[rs] : (ldr_g(SA, rs * 4), SA), true, rc->extra, cond == 0xE);
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hm = src_reg(rm, rc->pcv, &used, cr, ch);
    u32 hs = src_reg(rs, rc->pcv, &used, cr, ch);
    u32 hn = A ? src_reg(acc, rc->pcv, &used, cr, ch) : 0;
    u32 hd = mapped(d) ? hmap[d] : (hm == SA ? SB : SA);
    if (hd == hm) { u32 t = hm; hm = hs; hs = t; }        // ARM9: Rd != Rm
    E((ic << 28) | (op & 0x0FF00000) | (hd << 16) | (hn << 12) | (hs << 8) | 0x90 | hm);
    if (!mapped(d)) str_g(ic, hd, d * 4);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

static void emit_mull(const rec_t *rc)
{
    u32 op = rc->op, cond = op >> 28;
    u32 hi = (op >> 16) & 15, lo = (op >> 12) & 15, rs = (op >> 8) & 15, rm = op & 15;
    bool simple = mapped(rs) && mapped(rm);
    u32 skip = 0;
    bool wrap = cond != 0xE && !simple;
    u32 ic = wrap ? 0xE : cond;
    if (wrap) { skip = cn; E(0); }
    tmul(ic, mapped(rs) ? hmap[rs] : (ldr_g(SA, rs * 4), SA), op & (1 << 22), rc->extra, cond == 0xE);   // before the operand loads
    u32 used = 0, cr[2] = { 0xFF, 0xFF }, ch[2] = { 0, 0 };
    u32 hm = src_reg(rm, rc->pcv, &used, cr, ch);
    u32 hs = src_reg(rs, rc->pcv, &used, cr, ch);
    E((ic << 28) | (op & 0x0FF00000) | (hmap[hi] << 16) | (hmap[lo] << 12) | (hs << 8) | 0x90 | hm);
    if (wrap) cb[skip] = b_word(inv(cond), skip, cn);
}

static void addsub_imm(u32 rd, u32 rn, u32 off, bool up)
{
    u32 base = up ? 0xE2800000 : 0xE2400000;
    u32 lo = off & 0xFF, hi = off & 0xF00;
    if (!lo && !hi) { if (rd != rn) E(0xE1A00000 | (rd << 12) | rn); return; }
    if (lo) { E(base | (rn << 16) | (rd << 12) | lo); rn = rd; }
    if (hi) E(base | (rn << 16) | (rd << 12) | 0xC00 | (hi >> 8));
}

static void addsub_reg(u32 rd, u32 rn, u32 hm, u32 shiftbits, bool up)
{
    E((up ? 0xE0800000 : 0xE0400000) | (rn << 16) | (rd << 12) | (shiftbits & 0xFE0) | hm);
}

static int mem_kind(u32 op, bool half)
{
    bool L = op & (1 << 20);
    if (!half) return (op & (1 << 22)) ? (L ? 2 : 3) : (L ? 0 : 1);
    switch ((op >> 5) & 3) {
    case 1: return L ? 4 : 5;
    case 2: return 6;
    default: return 7;
    }
}

// kind: 0 ldr, 1 str, 2 ldrb, 3 strb, 4 ldrh, 5 strh, 6 ldrsb, 7 ldrsh
static void emit_mem(const rec_t *rc, bool half)
{
    static const u32 host_op[8] = { 0xE59B0000, 0xE58B0000, 0xE5DB0000, 0xE5CB0000,
                                    0xE1DB00B0, 0xE1CB00B0, 0xE1DB00D0, 0xE1DB00F0 };
    static const u32 amask[8] = { 3, 3, 0, 0, 1, 1, 0, 1 };
    u32 op = rc->op, cond = op >> 28, pc = rc->pc;
    int kind = mem_kind(op, half);
    u32 rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15;
    bool P = op & (1 << 24), U = op & (1 << 23), W = op & (1 << 21);
    bool wb = W || !P;
    bool regoff = half ? !(op & (1 << 22)) : (op & (1 << 25));
    u32 imm = half ? (((op >> 4) & 0xF0) | (op & 0xF)) : (op & 0xFFF);
    u32 shbits = half ? 0 : (op & 0xFF0);
    u32 skip = 0;
    flush();                                                     // M3: exact counts in r10 at the call (I/O paths check
                                                                 // "due"); before the condition skip (both paths)
    if (cond != 0xE) { skip = cn; E(0); }
    u32 hb;
    if (rn == 15) { ldr_const(0xE, SA, rc->pcv); hb = SA; }
    else if (mapped(rn)) hb = hmap[rn];
    else { ldr_g(SA, rn * 4); hb = SA; }
    u32 hm = 0;
    if (regoff) { if (mapped(rm)) hm = hmap[rm]; else { ldr_g(SB, rm * 4); hm = SB; } }
    if (P) { if (regoff) addsub_reg(SA, hb, hm, shbits, U); else addsub_imm(SA, hb, imm, U); }
    else if (hb != SA) E(0xE1A0B000 | hb);                       // mov r11, Rb
    bool store = kind == 1 || kind == 3 || kind == 5;
    const u32 *stub = store ? stub_st[T_PF][amask[kind]] : stub_ld[T_PF][amask[kind]];
    if (rn != 15) {                                              // guess the region from the base at block entry
        u32 v = tg->r[rn], gr = v >> 24, am = amask[kind];
        int reg = gr == 3 ? 0 : gr == 2 ? 1 : (gr == 8 || gr == 9) ? 2 : -1;
        const u32 *f = NULL;
        if (!store && !T_PF && reg >= 0) f = stub_ldf[reg][am];
        else if (!store && T_PF && reg >= 0 && reg < 2) f = stub_ldp[reg][am];
        else if (store && !XV_JR && T_PF && reg >= 0 && reg < 2) f = stub_stp[reg][am];
        else if (store && !XV_JR && !T_PF && T_ROMBLK && reg >= 0 && reg < 2) f = stub_stf[reg][am];
        else if (store && !XV_JR && !T_PF && reg == 0) f = stub_st0[am];
        if (f) stub = f;
    }
    E(bl_abs(stub));
    add_miss(pc);
    if (!store) {
        if (mapped(rd)) E(host_op[kind] | (hmap[rd] << 12));
        else { E(host_op[kind] | (SB << 12)); str_g(0xE, SB, rd * 4); }
    } else {
        if (mapped(rd)) E(host_op[kind] | (hmap[rd] << 12));
        else if (rd == 15) { ldr_const(0xE, SB, pc + 12); E(host_op[kind] | (SB << 12)); }   // v129: STR pc
        else { ldr_g(SB, rd * 4); E(host_op[kind] | (SB << 12)); }
    }
    if (wb) {
        u32 hb2 = mapped(rn) ? hmap[rn] : (ldr_g(SA, rn * 4), SA);
        if (regoff) { if (mapped(rm)) hm = hmap[rm]; else { ldr_g(SB, rm * 4); hm = SB; } }
        if (regoff) addsub_reg(hb2, hb2, hm, shbits, U); else addsub_imm(hb2, hb2, imm, U);
        if (!mapped(rn)) str_g(0xE, SA, rn * 4);
    }
    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
}

static void emit_const(u32 rd, u32 v)
{
    if (mapped(rd)) ldr_const(0xE, hmap[rd], v);
    else { ldr_const(0xE, SA, v); str_g(0xE, SA, rd * 4); }
}

// GBA register value -> host register (spilled: into 'scratch').
static u32 get_reg(u32 r, u32 scratch)
{
    if (mapped(r)) return hmap[r];
    ldr_g(scratch, r * 4);
    return scratch;
}

// PUSH / POP / LDMIA / STMIA (Thumb). Returns true if the block ends
// (POP {pc}: dynamic exit).
static bool emit_multi(const rec_t *rc)
{
    u32 list = rc->op & 0xFF, rb = (rc->op >> 16) & 15, R = (rc->op >> 24) & 1;
    u32 n = (u32)__builtin_popcount(list) + R, bytes = 4 * n;
    int kind = rc->kind;
    // r11 = lowest GBA address
    u32 hb = get_reg(rb, SA);
    if (kind == K_PUSH) E(0xE240B000 | (hb << 16) | bytes);       // sub r11, Rb, #bytes
    else if (hb != SA) E(0xE1A0B000 | hb);                       // mov r11, Rb
    bool load = kind == K_POP || kind == K_LDM;
    const u32 *rs = load ? rstub_ld[T_PF] : rstub[T_PF];
    if (rb == 13 && T_ROMBLK && !T_PF && rm_ok && !XV_JR && !gba_xlnoinpp && npool < AMAX && bytes >= 4 && bytes <= 256) {
        // M2c: the range stub's IWRAM hit inline (ROM block: no own-range
        // store check): whole range in canonical IWRAM and aligned (flag-free),
        // host address, cost (words, + 1 for loads), for stores the page
        // marks of the first and the last byte (as the stub). Else the stub
        // out of line (mirrors, EWRAM stacks, misses: as before).
        E(0xE22BE403);                                           // eor lr, r11, #0x03000000
        E(0xE28EE000 | (bytes - 1));                             // add lr, lr, #(bytes - 1)
        E(0xE1A0E7AE);                                           // mov lr, lr, lsr #15     (0: in IWRAM)
        E(0xE18EEF0B);                                           // orr lr, lr, r11, lsl #30 (alignment)
        E(0xE16FEF1E);                                           // clz lr, lr
        E(0xE1A0E2AE);                                           // mov lr, lr, lsr #5      (1: hit)
        E(0xE08FF10E);                                           // add pc, pc, lr, lsl #2  (pc reads + 8)
        E(0xE1A00000);                                           // nop (always skipped)
        pool[npool].at = cn; pool[npool].pc = rc->pc; pool[npool].n = pn; pool[npool].x = px;
        pool[npool].bytes = bytes; pool[npool].stub = rs;
        E(0);                                                    // lr = 0: b out-of-line (patched)
        ldr_g(14, OFF_IWRAM);                                    // ldr lr, [r12, #iwram]
        E(0xE1A0B88B);                                           // mov r11, r11, lsl #17
        E(0xE08EB8AB);                                           // add r11, lr, r11, lsr #17
        E(0xE28AA800 | (bytes / 4 + (load ? 1 : 0)));            // add r10, r10, #D << 16 (IWRAM: 1 per word)
        if (!load) {
            u32 lit = (u32)(uintptr_t)gba_rdirty - (u32)(uintptr_t)tg - ((u32)(uintptr_t)tg->ewram >> 8);
            ldr_const(0xE, 14, lit);
            E(0xE08EE42B);                                       // add lr, lr, r11, lsr #8
            E(0xE7CCC00E);                                       // strb r12, [r12, lr]     (first byte's page)
            E(0xE28BB000 | (bytes - 1));                         // add r11, r11, #(bytes - 1)
            ldr_const(0xE, 14, lit);
            E(0xE08EE42B);                                       // add lr, lr, r11, lsr #8
            E(0xE7CCC00E);                                       // strb r12, [r12, lr]     (last byte's page)
            E(0xE24BB000 | (bytes - 1));                         // sub r11, r11, #(bytes - 1)
        }
        pool[npool].cont = cn; npool++;
    } else {
        E(bl_abs(rs));
        E(bytes);                                                // data word for the stub
        add_miss(rc->pc);
    }
    u32 k = 0;
    for (u32 i = 0; i < 8; i++) {
        if (!(list & (1u << i))) continue;
        if (load) {
            if (mapped(i)) E(0xE59B0000 | (hmap[i] << 12) | (4 * k));                  // ldr Hi, [r11, #4k]
            else { E(0xE59B0000 | (SB << 12) | (4 * k)); str_g(0xE, SB, i * 4); }
        } else {
            u32 h = get_reg(i, SB);
            E(0xE58B0000 | (h << 12) | (4 * k));                                       // str Hi, [r11, #4k]
        }
        k++;
    }
    if (kind == K_PUSH && R) { u32 h = get_reg(14, SB); E(0xE58B0000 | (h << 12) | (4 * k)); }
    if (kind == K_POP && R) E(0xE59B0000 | (SB << 12) | (4 * k));                    // lr = new pc
    // base writeback
    bool wb = !(kind == K_LDM && (list & (1u << rb)));
    if (wb) {
        if (mapped(rb)) {
            u32 h = hmap[rb];
            E((kind == K_PUSH ? 0xE2400000 : 0xE2800000) | (h << 16) | (h << 12) | bytes);
        } else {
            ldr_g(SA, rb * 4);
            E((kind == K_PUSH ? 0xE2400000 : 0xE2800000) | (SA << 16) | (SA << 12) | bytes);
            str_g(0xE, SA, rb * 4);
        }
    }
    if (kind == K_POP && R) {
        E(0xE3CEB001);                                           // bic r11, lr, #1   (new pc)
        E(0xE52DB004);                                           // str r11, [sp, #-4]!  (tseg uses r11/lr)
        tpost(rc->n, true);
        tseg(0);
        flush();
        E(0xE49DB004);                                           // ldr r11, [sp], #4
        trefill_dyn();
        exit_dyn();
        return true;
    }
    return false;
}

// ARM LDM/STM (no S, no r15 except LDM pc (v102: to g->r[15]), base not in the list when written back):
// one range check, then plain host loads/stores. Same order and addresses
// as exec_arm: registers ascending at ascending addresses.
static void emit_arm_multi(const rec_t *rc)
{
    u32 op = rc->op, rn = (op >> 16) & 15, list = op & 0xFFFF, cond = op >> 28, skip = 0;
    bool P = op & (1 << 24), U = op & (1 << 23), W = op & (1 << 21), L = op & (1 << 20);
    u32 n = (u32)__builtin_popcount(list), bytes = 4 * n;
    if (cond != 0xE) { skip = cn; E(0); }                        // not taken: only the fetch (data cost is in the stub)
    u32 hb = get_reg(rn, SA);
    if (U) addsub_imm(SA, hb, P ? 4 : 0, true);                  // r11 = lowest address
    else addsub_imm(SA, hb, P ? bytes : bytes - 4, false);
    E(bl_abs(L ? rstub_ld[T_PF] : rstub[T_PF]));
    E(bytes);                                                    // data word for the stub
    add_miss(rc->pc);
    u32 k = 0;
    for (u32 i = 0; i < 16; i++) {
        if (!(list & (1u << i))) continue;
        if (L) {
            if (mapped(i)) E(0xE59B0000 | (hmap[i] << 12) | (4 * k));
            else { E(0xE59B0000 | (SB << 12) | (4 * k)); str_g(0xE, SB, i * 4); }
        } else if (i == 15) {                                    // v107: STM pc: the instruction + 12
            ldr_const(0xE, SB, rc->pc + 12);
            E(0xE58B0000 | (SB << 12) | (4 * k));
        } else {
            u32 h = get_reg(i, SB);
            E(0xE58B0000 | (h << 12) | (4 * k));
        }
        k++;
    }
    if (W) {
        if (mapped(rn)) {
            u32 h = hmap[rn];
            E((U ? 0xE2800000 : 0xE2400000) | (h << 16) | (h << 12) | bytes);
        } else {
            ldr_g(SA, rn * 4);
            E((U ? 0xE2800000 : 0xE2400000) | (SA << 16) | (SA << 12) | bytes);
            str_g(0xE, SA, rn * 4);
        }
    }
    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
}

// --------------------------------------------------------- translate ----
static u8 target[AMAX];
static s8 rec_at[2 * AMAX + 2];        // record index by (pc - start) / unit, -1 = none
#define XL_PRE 16                       // halfwords kept before a ROM block start (loop check)
static u16 tsrc_buf[XL_PRE + AMAX + 1];
static u16 *const tsrc = tsrc_buf + XL_PRE;

static const void *src_ptr(const gba_t *g, u32 pc, u32 *maxb)
{
    if ((pc >> 24) == 3) { u32 o = pc & 0x7FFF; *maxb = 0x8000 - o; return g->iwram + o; }
    if ((pc >> 24) == 2) { u32 o = pc & 0x3FFFF; *maxb = 0x40000 - o; return g->ewram + o; }
    *maxb = 0;
    return NULL;
}

// Thumb source from ROM pages (stops at a page that is not loaded).
static int rom_thumb(const gba_t *g, u32 pc, u16 *out, int max)
{
    int n = 0;
    for (; n < max; n++) {
        u32 o = (pc + 2 * (u32)n) & 0x01FFFFFF;
        if (o + 2 > g->rom_size) break;
        const u8 *p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
        if (!p) break;
        out[n] = *(const u16 *)p;
    }
    return n;
}

static u32 asrc_buf[8 + AMAX + 2];     // v110: 8 words before the start (ARM polling-loop check)
#define asrc (asrc_buf + 8)
// ARM source from ROM pages (stops at a page that is not loaded).
static int rom_arm(const gba_t *g, u32 pc, u32 *out, int max)
{
    int n = 0;
    for (; n < max; n++) {
        u32 o = (pc + 4 * (u32)n) & 0x01FFFFFF;
        if (o + 4 > g->rom_size) break;
        const u8 *p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
        if (!p) break;
        out[n] = *(const u32 *)p;
    }
    return n;
}

// Records for the block: number of records (0 = first not translatable).
// Is a one of the two entry points of the native mixer loop (gba_m4a.c)?
// 0: no, 1: a is the outer head O, 2: a is L (O + 8).
// The loop found last (outer head) and the generations of its two IWRAM
// pages then: no page written since = the same code, no 108-byte compare
// (v6 DSi samples: gba_m4a_at 1.1 %). jita_init forgets it.
static u32 m4a_o, m4a_gen0, m4a_gen1;
// v47: the MP2K checks (two per ARM IWRAM block entry) stop after the first
// 600 frames of a run that found no MP2K mixer loop (Unbound, Monomyth: own
// mixers; HBlank IRQ stress: 8 % of samples). The native loop gives the same
// result as the interpreter, so a late mixer only loses speed. DEV XLM4AKEEP:
// keep checking (old).
u32 jita_m4a_on = 1, jita_m4a_found;
#ifdef ODSI_DEV
u32 gba_xlm4akeep;
#else
#define gba_xlm4akeep 0
#endif
#ifdef ODSI_DEV
u32 gba_m4aold;                         // DEV M4AOLD: the old wrapper m4a_exec (C loop after the assembly)
#endif
__attribute__((optimize("Os"))) GBA_M4AFAST static int m4a_head(const gba_t *g, u32 a)
{
    // v6 (on by default): DSi slower (DEV 44.9 on vs 45.2 off): the main-RAM
    // wrapper cost more than the mixing. v11: lean path in the release ITCM
    // (build M4AFAST=1); DEV XLM4A turns it on (main RAM there).
    if (!gba_xlm4a || gba_xlnom4a) return 0;
    u32 o = a == m4a_o ? a : a - 8 == m4a_o ? a - 8 : 0;
    if (o && rm_ok && !gba_xlnowg) {
        bool same = rpage_gen(rpage(o)) == m4a_gen0 && rpage_gen(rpage(o + 107)) == m4a_gen1;
#ifdef ODSI_DEV
        if (same && gba_xlwgcheck && !gba_m4a_at(g, o)) { xl_wg_bad++; same = false; }   // a write path without a mark
#endif
        if (same) return o == a ? 1 : 2;
    }
    int at = gba_m4a_at(g, a) ? 1 : gba_m4a_at(g, a - 8) ? 2 : 0;
    if (at && rm_ok) {
        m4a_o = at == 1 ? a : a - 8;
        m4a_gen0 = rpage_gen(rpage(m4a_o));
        m4a_gen1 = rpage_gen(rpage(m4a_o + 107));
    } else if (!at && o) m4a_o = 0;
    return at;
}

// v110: short backward ARM loop: a store, a self-updating register (counter),
// a writeback, a call or a PSR write inside = real work (run it natively);
// else a polling loop, left to the interpreter's spin skip as the Thumb ones
// (tloop_has_counter). Quieres Ser Millonario [E] 08000204 (ldrh r1, [r0];
// cmp r1, #159; bne): 7.5 M VCOUNT reads through the C helper in 1800 frames.
static bool aloop_has_work(const u32 *src, int from, int to)
{
    if (XL_LOOPALL) return true;
    for (int i = from; i < to; i++) {
        u32 op = src[i], rd = (op >> 12) & 15, rn = (op >> 16) & 15;
        if ((op >> 28) == 0xF) return true;
        if ((op & 0x0F000000) == 0x0F000000 || (op & 0x0E000000) == 0x0A000000) return true;   // SWI, B/BL
        if ((op & 0x0FFFFFF0) == 0x012FFF10 || (op & 0x0FB0F000) == 0x0120F000 || (op & 0x0FB0F000) == 0x0320F000) return true;   // BX, MSR
        if ((op & 0x0E000000) == 0x08000000) return true;                  // LDM / STM
        if ((op & 0x0FC000F0) == 0x00000090 || (op & 0x0F8000F0) == 0x00800090 || (op & 0x0FB00FF0) == 0x01000090) return true;   // MUL, MULL, SWP
        if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {                // halfword / signed
            if (!(op & (1 << 20)) || (op & (1 << 21)) || !(op & (1 << 24))) return true;   // store, writeback
            continue;
        }
        if ((op & 0x0C000000) == 0x04000000) {                               // LDR / STR
            if (!(op & (1 << 20)) || (op & (1 << 21)) || !(op & (1 << 24))) return true;
            continue;
        }
        if ((op & 0x0C000000) == 0x00000000) {                               // data processing
            u32 opc = (op >> 21) & 15;
            if (opc >= 8 && opc <= 11) {                                      // TST TEQ CMP CMN
                // v113: a register operand = a moving target (Colin McRae Rally 2.0
                // 02000cb0: cmp r8 (VCOUNT), r7 (line - 1), entered once per line,
                // ~29 passes): a short wait, cheaper native than an interpreter entry
                // per line. An immediate (cmp r1, #159: the frame wait) stays here.
                if (!(op & (1 << 25)) && !gba_xlnoaregc) return true;
                continue;
            }
            if (opc == 13 || opc == 15) {                                     // MOV MVN: rd = f(rm)
                if (!(op & (1 << 25)) && (op & 15) == rd && (op & 0xFF0)) return true;   // shifts itself
                continue;
            }
            if (rn == rd) return true;                                        // rd = rd op x
            if (!(op & (1 << 25)) && (op & 15) == rd) return true;            // rd = x op rd
            continue;
        }
        return true;                                                          // anything else: work
    }
    return false;
}

// v115: the word at a code address (ROM or RAM), for literal pools; false if unknown.
static bool code_word(const gba_t *g, u32 a, u32 *v)
{
    if (a & 3) return false;
    if ((a >> 24) >= 8) return rom_arm(g, a, v, 1) == 1;
    u32 maxb;
    const void *p = src_ptr(g, a, &maxb);
    if (!p || maxb < 4) return false;
    *v = *(const u32 *)p;
    return true;
}

// v115: the value of register rb at word index 'at' from the code before it
// (src[from..at), straight-line walk; false = unknown). Forms: mov rb, #imm;
// ldr rb, [pc, #±imm]; add/sub/orr rb, rb, #imm. Any other write: unknown.
static bool areg_value(const gba_t *g, const u32 *src, u32 start, int from, int at, u32 rb, u32 *out)
{
    bool known = false;
    u32 v = 0;
    for (int j = from; j < at; j++) {
        u32 op = src[j], rd = (op >> 12) & 15, rn = (op >> 16) & 15;
        if ((op >> 28) == 0xF) { known = false; continue; }
        bool al = (op >> 28) == 0xE;
        if ((op & 0x0E000000) == 0x0A000000) {                      // B / BL
            if ((op & (1 << 24)) && (rb <= 3 || rb == 12 || rb == 14)) known = false;
            continue;
        }
        if ((op & 0x0E000000) == 0x08000000) {                      // LDM / STM
            if (((op & (1 << 20)) && (op & (1 << rb))) || ((op & (1 << 21)) && rn == rb)) known = false;
            continue;
        }
        if ((op & 0x0C000000) == 0x04000000) {                      // LDR / STR
            if ((op & (1 << 20)) && rd == rb) {
                u32 lit;
                if (al && rn == 15 && !(op & (1 << 25)) && (op & (1 << 24)) && !(op & (1 << 22)) && !(op & (1 << 21)) &&
                    code_word(g, start + 4 * (u32)j + 8 + ((op & (1 << 23)) ? (op & 0xFFF) : -(op & 0xFFF)), &lit)) { v = lit; known = true; }
                else known = false;
            } else if (((op & (1 << 21)) || !(op & (1 << 24))) && rn == rb) known = false;
            continue;
        }
        if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {       // halfword / signed
            if (((op & (1 << 20)) && rd == rb) || (((op & (1 << 21)) || !(op & (1 << 24))) && rn == rb)) known = false;
            continue;
        }
        if ((op & 0x0F0000F0) == 0x00000090 || (op & 0x0F8000F0) == 0x00800090) {   // MUL / MLA / MULL
            if (((op >> 16) & 15) == rb || rd == rb) known = false;
            continue;
        }
        if ((op & 0x0C000000) == 0x00000000) {                      // data processing
            u32 opc = (op >> 21) & 15;
            if (opc >= 8 && opc <= 11) continue;                     // compares
            if (rd != rb) continue;
            u32 imm = (op & 0xFF), rot = ((op >> 8) & 15) * 2;
            imm = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
            if (!al || !(op & (1 << 25))) known = false;
            else if (opc == 13) { v = imm; known = true; }           // MOV
            else if (rn == rb && known && opc == 4) v += imm;        // ADD
            else if (rn == rb && known && opc == 2) v -= imm;        // SUB
            else if (rn == rb && known && opc == 12) v |= imm;       // ORR
            else known = false;
            continue;
        }
        known = false;                                              // anything else
    }
    *out = v;
    return known;
}

// v115: does the polling loop src[h..i) read I/O (or memory not known)? A
// VCOUNT / DISPSTAT poll stays native (the interpreter stops at each line:
// DSi v110 Millonario 56.0 -> 46.9 fps); a poll of a RAM flag (set by the
// IRQ handler) goes to the interpreter, which skips to the next event
// (Digimon Battle Spirit 08011224 ldrb r9, [r8]: DSi v110 58.8 -> 73.2 fps).
static bool aloop_reads_io(const gba_t *g, const u32 *src, u32 start, int pre, int h, int i)
{
    for (int j = h; j < i; j++) {
        u32 op = src[j], rn = (op >> 16) & 15;
        bool ld = ((op & 0x0C000000) == 0x04000000 && (op & (1 << 20))) ||
                  ((op & 0x0E000090) == 0x00000090 && (op & 0x60) && (op & (1 << 20)));
        if (!ld || rn == 15) continue;
        u32 v;
        if (!areg_value(g, src, start, -pre, h, rn, &v) || (v >> 24) == 4 || (v >> 24) >= 8 || (v >> 24) < 2) return true;
    }
    return false;
}

GBA_NWS(scan) static int scan(const gba_t *g, u32 start, bool thumb, bool rom, const void *src, u32 nunits, bool map)
{
    int nr = 0;
    u32 maxfwd = start;
    u32 i = 0;
    while (i < nunits && nr < xl_nmax) {
        rec_t *r = &rec[nr];
        int k;
        if (!thumb && !rom && i && m4a_head(g, start + 4 * i)) break;   // the native mixer loop starts here
        if (thumb) k = thumb_rec((const u16 *)src, (int)i, (int)nunits, start, rom, r, map);
        else k = arm_rec(((const u32 *)src)[i], start + 4 * i, r, map);
        // (the loop head may lie before the block: src_pre words there)
        if (k == K_B && !thumb && !gba_xlnoapoll && r->aux < r->pc && r->pc - r->aux <= 32
            && (s32)(r->aux - start) / 4 >= -src_pre
            && !aloop_has_work((const u32 *)src, (int)((s32)(r->aux - start) / 4), (int)i)
            && (gba_xlapollio || !aloop_reads_io(g, (const u32 *)src, start, src_pre, (int)((s32)(r->aux - start) / 4), (int)i))) {   // v110: polling loop; v115: of RAM only
#ifdef ODSI_DEV
            static int shownp; if (map && shownp++ < 20) TRAPLOG("XL_APOLL", "start=%08lx b=%08lx head=%08lx nr=%d", (unsigned long)start, (unsigned long)r->pc, (unsigned long)r->aux, nr);
#endif
            if (r->aux <= start) return 0;   // the block starts in the loop: all of it interpreted (no native entry per pass)
            break;
        }
        if (k == K_NO) break;
        nr++;
        i += r->n;
        bool term = (k == K_B && (r->op >> 28) == 0xE) || k == K_BL || k == K_BX || (k == K_ABX && (r->op >> 28) == 0xE) || k == K_AMSR ||
                    (!thumb && is_ldr_pc(r) && (r->op >> 28) == 0xE) ||
                    (k == K_POP && ((r->op >> 24) & 1));
        // Past a block end only to reach code an EARLIER branch jumps to: an
        // unconditional branch's own target does not count (the words after
        // it may be data: Unbound's mixer has a counter there that changes
        // every frame, so its block kept changing and went to the interpreter).
        if (term && (maxfwd <= r->pc || gba_xlnofwdstop)) {
            if (k == K_B && r->aux > r->pc && r->aux > maxfwd && gba_xlnofwdstop) maxfwd = r->aux;
            if (maxfwd <= r->pc) break;
        }
        if (k == K_B && r->aux > r->pc && r->aux > maxfwd && !(term && !gba_xlnofwdstop)) maxfwd = r->aux;
        // v55: an ARM RAM loop that stores ends the block at its back edge.
        // Self-patching mixers (Monomyth 03001b8c, Unbound 030061e4: ipatix-
        // style) store new instruction words into the code just after their
        // patch loop; in one block with it, every store left the block, the
        // interpreter ran the loop, and each half-patched state was a new
        // source (retranslations, then the interpreter for good). Alone, the
        // loop runs natively and the mixer block sees only finished patches.
        if (!thumb && !rom && k == K_B && r->aux <= r->pc && r->aux >= start && !gba_xlnoloopstop) {
            bool st = false;
            for (int q = (int)((r->aux - start) / 4); q < nr && !st; q++) {
                u32 o = rec[q].op;
                u8 kq = rec[q].kind;                          // as has_store (xtranslate)
                if (((kq == K_LDST || kq == K_HALF) && !(o & (1u << 20))) || kq == K_PUSH || kq == K_STM ||
                    (kq == K_AMULTI && !(o & (1u << 20)))) st = true;
            }
            if (st) break;
        }
    }
    return nr;
}

#define XL_SEG 128                      // worst-case cycles between budget checks (max)
#ifdef ODSI_DEV
u32 gba_xlseg = XL_SEG;                 // DEV XLSEG n: A/B (smaller: fewer declined entries near events, more checks)
#else
#define gba_xlseg XL_SEG
#endif
// Upper bound of one record's cycles (worst region, no prefetch savings).
static u32 rec_w(const rec_t *rc)
{
    u32 op = rc->op;
    u32 w = rc->n * (T_SM1 + 1) + rc->extra;                     // fetch S (N after data: in T_DW)
    switch (rc->kind) {
    case K_LDST: case K_HALF: w += T_DW; break;
    case K_CONST: if (rc->extra) w += T_DW + (u32)tg->tn16[8]; break;   // literal + N fetch
    case K_PUSH: case K_POP: case K_LDM: case K_STM: case K_AMULTI:
        w += 6 * (u32)__builtin_popcount(rc->kind == K_AMULTI ? (op & 0xFFFF) : (op & 0x1FF)) + 1;
        if (rc->kind == K_POP && ((op >> 24) & 1)) w += T_RMAX;  // POP {pc}: refill
        if (rc->kind == K_AMULTI && (op & 0x8000)) w += T_RMAX;  // v102: LDM with pc: refill
        break;
    case K_MUL: case K_MULL: w += 4; break;
    case K_B: case K_BL: {                                      // known target: its own refill
        u32 rr = (rc->aux >> 24) & 15;
        w += T_THUMB ? tg->tns16[rr] : (u32)tg->tn32[rr] + tg->ts32[rr];
        break;
    }
    case K_BX: case K_ABX: w += T_RMAX; break;
    }
    return w;
}

GBA_NWS(xtranslate) __attribute__((long_call, noinline)) static bool xtranslate(gba_t *g, u32 key, ablock_t *b, bool to_itcm)
{
    bool thumb = key & 1;
    u32 start = key & ~1u;
    u32 unit = thumb ? 2 : 4;
    if ((thumb && XM(2)) || (!thumb && XM(1))) { b->bad = 2; return true; }
    bool rom = (start >> 24) >= 8;
    const void *src;
    u32 nunits;
    b->code = NULL;
    tg = g;
    if (rom) {
        if (!thumb) {                                        // ARM in ROM (fast model: no per-halfword prefetch state)
            if (gba_xlnoromarm) { b->bad = 3; return true; }  // A/B: interpreted, as before M1
            if (start & 3) { b->bad = 4; return true; }
            nunits = (u32)rom_arm(g, start, asrc, AMAX + 1);
            if (!nunits) return true;                        // page not loaded: try later
            src = asrc; src_pre = 0;
            while (src_pre < 8 && ((start - 4 * (u32)(src_pre + 1)) >> 24) == (start >> 24) &&
                   rom_arm(g, start - 4 * (u32)(src_pre + 1), &asrc[-(src_pre + 1)], 1) == 1) src_pre++;
            goto src_done;
        }
        nunits = (u32)rom_thumb(g, start, tsrc, AMAX + 1);
        if (!nunits) return true;                            // page not loaded: try later
        src = tsrc;
        src_pre = 0;                                         // code before the start: loop checks of exits
        while (src_pre < XL_PRE && ((start - 2 * (u32)(src_pre + 1)) >> 24) == (start >> 24) &&
               rom_thumb(g, start - 2 * (u32)(src_pre + 1), &tsrc[-(src_pre + 1)], 1) == 1) src_pre++;
    } else {
        u32 maxb;
        src = src_ptr(g, start, &maxb);
        src_pre = 0;
        if (!src || (start & (unit - 1))) { b->bad = 4; return true; }
        // Code before the start (same RAM): the polling-loop check of a short
        // backward branch out of the block reads it (it only decides native
        // or interpreter; the translation never uses it). Lazarus 030056d5:
        // beq 28 bytes back to a loop with a store, 63 k exits per bench.
        u32 off = (start >> 24) == 3 ? (start & 0x7FFF) : (start & 0x3FFFF);
        if (thumb) src_pre = (int)(off / 2 < XL_PRE ? off / 2 : XL_PRE);
        else src_pre = (int)(off / 4 < 8 ? off / 4 : 8);
        nunits = maxb / unit;
        if (nunits > AMAX + 1) nunits = AMAX + 1;
    }
    src_done:
    xl_vm[0] = xl_vm[1] = 0; xl_vstart = start;
    if (!thumb && !rom && !gba_xlnovimm) ximm_get(start, xl_vm);   // v142: patched immediates of this key
    // A careful copy only has to reach the event, which is inside the first
    // segment of the normal block: a short prefix (less arena, less eviction).
    if (xl_careful && nunits > gba_xlcarefuln) nunits = gba_xlcarefuln;
#ifdef ODSI_DEV
    u32 tp0 = cpuGetTiming();
#endif
    int nr;
    if (thumb) {                                             // fixed mapping: one scan
        memset(hmap, NOMAP, sizeof(hmap));
        for (int i = 0; i < 8; i++) hmap[i] = (u8)i;
        hmap[13] = 8; hmap[14] = 9;
        nr = scan(g, start, thumb, rom, src, nunits, true);
    } else {
        nr = scan(g, start, thumb, rom, src, nunits, false);
#ifdef ODSI_DEV
        if (!nr) { static int shown; if (shown++ < 40) TRAPLOG("XL_BAD5", "key=%08lx op=%08lx nunits=%lu frame=%lu", (unsigned long)start, (unsigned long)((const u32 *)src)[0], (unsigned long)nunits, (unsigned long)g->frames); }
#endif
        if (!nr) { b->bad = 5; return true; }
        // uses weighted by loop depth: x8 per backward branch in the block
        static u16 wt[AMAX];
        for (int i = 0; i < nr; i++) wt[i] = 1;
        if (!gba_xlnoloopw)
            for (int i = 0; i < nr; i++) {
                if (rec[i].kind != K_B || rec[i].aux < start || rec[i].aux > rec[i].pc) continue;
                for (int j = 0; j <= i; j++)
                    if (rec[j].pc >= rec[i].aux && wt[j] < 512) wt[j] *= 8;
            }
        u32 use[16] = { 0 };
        for (int i = 0; i < nr; i++) {
            u8 u1[16] = { 0 };
            count_uses(&rec[i], u1);
            for (int r = 0; r < 16; r++) use[r] += u1[r] * wt[i];
        }
        memset(hmap, NOMAP, sizeof(hmap));
        for (u32 h = 0; h < 10; h++) {
            int best = -1;
            for (int r = 0; r < 15; r++)
                if (use[r] && hmap[r] == NOMAP && (best < 0 || use[r] > use[best])) best = r;
            if (best < 0) break;
            hmap[best] = (u8)h;
        }
        u32 last = rec[nr - 1].pc + unit * rec[nr - 1].n;
        nr = scan(g, start, thumb, rom, src, (last - start) / unit, true);
    }
#ifdef ODSI_DEV
    if (!nr && thumb) { static int shown6; if (shown6++ < 60) TRAPLOG("XL_BAD6", "key=%08lx op=%04x op2=%04x frame=%lu", (unsigned long)(start | 1), ((const u16 *)src)[0], ((const u16 *)src)[1], (unsigned long)g->frames); }
#endif
    if (!nr) { b->bad = 6; return true; }
    u32 end = rec[nr - 1].pc + unit * rec[nr - 1].n;
    {   // timing context (gba_timing.h): code region costs
        u32 creg = (start >> 24) & 15;
        bool cart = creg >= 8 && creg <= 13;
        if (cart && creg > 9) { b->bad = 7; return true; }        // Game Pak code outside WS0: interpreter
        T_ROMBLK = cart;
        T_THUMB = thumb;
        // FAST MODEL (gba_timing.h): no credit code, no N after data.
        // Fetch cost per instruction: Game Pak + prefetch 1 (Thumb) / 2 (ARM),
        // else S of the region; T_SM1 = fetch cost - 1.
        T_PF = false;
        T_ROMNP = false;
        T_SM1 = (cart && g->pf_en) ? (thumb ? 0u : 1u) : (thumb ? g->ts16[creg] : g->ts32[creg]) - 1u;
        T_CAP = g->pf_cap0; T_NX = 0;
        T_K = 0; T_CZERO = false;
        b->pflive = T_PF;
        // Bounds only over what native code can reach: the stubs accept
        // EWRAM, IWRAM and Game Pak WS0 data (odsi_xl_io's I/O and video
        // memory are cheaper; it checks the budget itself for SRAM); code
        // runs from BIOS (via exits only), EWRAM, IWRAM and WS0.
        static const u8 dregs[4] = { 2, 3, 8, 9 };
        static const u8 cregs[5] = { 0, 2, 3, 8, 9 };
        T_DW = 0; T_RMAX = 0;
        for (int k = 0; k < 4; k++) if (g->tn32[dregs[k]] > T_DW) T_DW = g->tn32[dregs[k]];
        T_DW += 1 + T_NX;
        for (int k = 0; k < 5; k++) {
            u32 a = g->tns16[cregs[k]], c = (u32)g->tn32[cregs[k]] + g->ts32[cregs[k]];
            if (a > T_RMAX) T_RMAX = a;
            if (c > T_RMAX) T_RMAX = c;
        }
    }
    if (thumb) {
        // Thumb: only blocks with a loop. Straight-line code pays the entry
        // cost and I-cache misses (main RAM) for little gain; the interpreter
        // runs from ITCM (measured: TEST_LOG 1j).
        bool loop = false;
        for (int i = 0; i < nr; i++)
            if (rec[i].kind == K_B && rec[i].aux >= start && rec[i].aux <= rec[i].pc) loop = true;
        // Short blocks too when they end in a branch: with block linking the
        // chain goes on natively (call-via-register stubs, returns).
        const rec_t *lr_ = &rec[nr - 1];
        bool chains = lr_->kind == K_BX || lr_->kind == K_BL || (lr_->kind == K_POP && ((lr_->op >> 24) & 1)) ||
                      (lr_->kind == K_B && (lr_->op >> 28) == 0xE);
        if (!loop && (!XL_THUMB_STRAIGHT || (nr < XL_THUMB_MIN && !(chains && (rom || gba_xlramchain))))) { b->bad = 8; return true; }
    }
#ifdef ODSI_DEV
    u32 tp1 = cpuGetTiming();
    jita_stats.t_scan += tp1 - tp0;
    jita_stats.recs += nr;
#endif
    memset(target, 0, sizeof(target));
    memset(rec_at, -1, sizeof(rec_at));
    for (int i = 0; i < nr; i++) rec_at[(rec[i].pc - start) / unit] = (s8)i;
    for (int i = 0; i < nr; i++)
        if (rec[i].kind == K_B && rec[i].aux >= start && rec[i].aux < end && rec_at[(rec[i].aux - start) / unit] >= 0)
            target[rec_at[(rec[i].aux - start) / unit]] = 1;

    // 8 words of slack: after an overflow, fix-ups still patch cb[cn] (one
    // word past the last one written). At the end of ITCM that is no memory
    // (data abort, found with melonDS + GDB).
    if (to_itcm) { cb = tier_base + tier_used; climit = tier_used + 8 < tier_words ? tier_words - tier_used - 8 : 0; }   // the NWRAM tier
    else { cb = arena + aused; climit = evict_pos - aused - 8; }   // 8 words slack: live code behind evict_pos
    cn = 0; nlit = 0; ovf = false; ovf_cap = false; nmiss = 0; nfwd = 0; pn = px = 0; ntex = 0; npool = 0;
    // Budget segments: a check point at the block start, at labels that need
    // one and whenever the worst case since the last one would pass XL_SEG
    // cycles. A check exits (before the record, exact) if used + segment
    // bound > lim. A label needs one if something branches back to it (loop
    // head) or into it from before the current segment. A label reached only
    // by forward branches from the current segment (and fall-through) is
    // covered: the segment bound sums the records in order, which is at least
    // any forward path through them.
    static u8 seg_cp[AMAX];
    static u16 seg_b[AMAX];
    static u8 back_t[AMAX];
    static s16 src_min[AMAX];
    for (int i = 0; i < nr; i++) { back_t[i] = 0; src_min[i] = AMAX; }
    for (int j = 0; j < nr; j++) {
        if (rec[j].kind != K_B || rec[j].aux < start || rec[j].aux >= end) continue;
        int t = rec_at[(rec[j].aux - start) / unit];
        if (t < 0) continue;
        if (j >= t) back_t[t] = 1;
        else if (j < src_min[t]) src_min[t] = (s16)j;
    }
    {
        u32 run = 0; int last = 0;
        for (int i = 0; i < nr; i++) {
            u32 w = rec_w(&rec[i]);
            bool label = target[i] && (back_t[i] || src_min[i] < last || gba_xlsegall);
            bool cp = i == 0 || label || run + w > gba_xlseg || xl_careful;
            seg_cp[i] = cp;
            if (cp) { if (i) seg_b[last] = (u16)run; last = i; run = 0; }
            run += w;
        }
        seg_b[last] = (u16)run;
    }
    bool has_store = false;
    for (int i = 0; i < nr; i++) {
        const rec_t *q = &rec[i];
        if (((q->kind == K_LDST || q->kind == K_HALF) && !(q->op & (1 << 20))) || q->kind == K_PUSH || q->kind == K_STM ||
            (q->kind == K_AMULTI && !(q->op & (1 << 20)))) has_store = true;
    }
    u32 seg_b0 = seg_b[0], body_at = 0;
    int gw_lit[3] = { -1, -1, -1 };
    T_LINK = false;
    b->lent = NULL;
    u32 ap0 = 0, anp = 0, abody = 0;                         // ARM link: first page, pages, body start
    A_LINK = false;
    if (!thumb && !rom && rm_ok && !xl_careful && !gba_xlnoalink && atx_exit
#ifdef ODSI_DEV
        && !gba_xlverify
#endif
       ) {
        ap0 = rpage(start); anp = rpage(end - 1) - ap0 + 1;
        A_LINK = anp <= 3;
    }
    // v124: Thumb RAM blocks link too (were: every exit back to xlate_enter;
    // DKC2 IWRAM Thumb: ~470 k returns in 900 frames). Their linked entry also
    // checks the source pages as the ARM one, flag-free (the guest flags stay
    // in the host CPSR across Thumb links).
    bool tram = thumb && !rom && rm_ok && !xl_careful && !gba_xlnotrlink
#ifdef ODSI_DEV
        && !gba_xlverify
#endif
        ;
    if (tram) { ap0 = rpage(start); anp = rpage(end - 1) - ap0 + 1; tram = anp <= 3; }
    if (thumb) {
        epi_abs = tx_exit;                                   // body only (shared entry/exit)
        if ((rom || tram) && xl_link_on) {
            // Linked entry: budget for the first segment, else leave before the block.
            b->lent = cb + cn;
            ldr_g(SB, OFF_DL);                               // ldr lr, [r12, #jit_dyn_lim]  (first: no load interlock)
            E(0xE08AB80A);                                   // add r11, r10, r10, lsl #16
            (void)seg_b0;                                    // M3: due check only (no segment bound)
            E(0xE04EB00B);                                   // sub r11, lr, r11
            if (gba_xloldchk) {                              // DEV A/B: the two-branch form
                E(0xE1A0BFAB); E(0xE08FF10B); E(0xE1A00000);
                u32 bfit = cn; E(0);
                exit_to(0xE, start);
                cb[bfit] = b_word(0xE, bfit, cn);
            } else {
                E(0xE1A0BFCB);                               // mov r11, r11, asr #31   (0: fits, -1: not)
                E(0xE08FF10B);                               // add pc, pc, r11, lsl #2 (0: on, -1: next word)
                add_tex(start);                              // M3: b <leave: taken-branch exit to the block> (out of line)
            }
            if (!rom) {                                      // v124: source pages unchanged (as the ARM linked entry)
                for (u32 k = 0; k < anp; k++) {
                    ldr_const(0xE, SB, (u32)(uintptr_t)&gba_rdirty[ap0 + k]);
                    E(0xE5DEE000);                           // ldrb lr, [lr]           (0: written since)
                    E(0xE16FEF1E);                           // clz lr, lr
                    E(0xE1A0E2AE);                           // lsr lr, lr, #5          (1: written)
                    E(0xE08FF10E);                           // add pc, pc, lr, lsl #2
                    E(0xE1A00000);                           // nop
                    E(0xEA000000);                           // b over the next word    (0: unchanged)
                    add_tex(start);                          // b <leave to the block start>
                    ldr_const(0xE, SB, (u32)(uintptr_t)&rpgen[ap0 + k]);
                    E(0xE59EE000);                           // ldr lr, [lr]
                    gw_lit[k] = nlit;
                    ldr_const(0xE, SA, 0);                   // r11 = &gw[k] (patched below)
                    E(0xE59BB000);                           // ldr r11, [r11]
                    E(0xE04EE00B);                           // sub lr, lr, r11
                    E(0xE16FEF1E);                           // clz lr, lr
                    E(0xE1A0E2AE);                           // lsr lr, lr, #5          (1: same generation)
                    E(0xE08FF10E);                           // add pc, pc, lr, lsl #2
                    E(0xE1A00000);                           // nop
                    add_tex(start);                          // b <leave> (0: changed)
                }
                ldr_const(0xE, SA, start & ~3u);
                str_g(0xE, SA, OFF_XLLO);
                ldr_const(0xE, SA, end);
                str_g(0xE, SA, OFF_XLHI);
            }
            E(0xE3A0E000);                                   // mov lr, #0
            str_g(0xE, SB, OFF_XLSLOT);                      // xl_slot = 0: the slot that led here is used up
            E(0xE5CCE000 | OFF_XLSEQ);                       // strb lr, [r12, #xl_seq]   (v124: a sequential link set it)
            if (has_store) {                                 // spin-skip guard (xlate_enter does it for unlinked runs)
                ldr_g(SB, OFF_MW);
                E(0xE28EE001);                               // add lr, lr, #1
                str_g(0xE, SB, OFF_MW);
            }
            body_at = cn;
            T_LINK = true;
        }
    } else {
        epi_abs = NULL;
        E(0xE92D4FF0);                  // push {r4-r11, lr}
        E(0xE1A0C000);                  // mov r12, r0
        ldr_g(SB, OFF_NZCV);
        E(0xE128F00E);                  // msr cpsr_f, lr
        for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) ldr_g(hmap[r], r * 4);
        E(0xE3A0A000);                  // mov r10, #0
        u32 bbody = cn; E(0);
        epi_at = cn;                    // epilogue: r11 = next pc
        for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) str_g(0xE, hmap[r], r * 4);
        str_g(0xE, RC, OFF_DN);
        E(0xE10F0000);                  // mrs r0, cpsr
        str_g(0xE, 0, OFF_NZCV);
        E(0xE1A0000B);                  // mov r0, r11
        E(0xE8BD8FF0);                  // pop {r4-r11, pc}
        if (A_LINK) {                   // link epilogue: lr = slot word, r11 = target
            epi_link_at = cn;
            for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) str_g(0xE, hmap[r], r * 4);
            E(0xE10F0000);              // mrs r0, cpsr
            str_g(0xE, 0, OFF_NZCV);
            E(0xE38E0001);              // orr r0, lr, #1       (tag: an ARM slot)
            str_g(0xE, 0, OFF_XLSLOT);
            E(0xE59EF000);              // ldr pc, [lr]         (through the slot)
        }
        bool dyn = false;
        for (int i = 0; i < nr; i++)
            if (rec[i].kind == K_ABX || (!thumb && is_ldr_pc(&rec[i]))) dyn = true;   // v95: LDR pc
        if (dyn) {                      // dynamic exit epilogue: r11 = target (raw), then atx_dyn
            epi_dyn_at = cn;
            for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) str_g(0xE, hmap[r], r * 4);
            E(0xE10F0000);              // mrs r0, cpsr
            str_g(0xE, 0, OFF_NZCV);
            E(0xEA000000 | (((s32)(reach(atx_dyn) - (cb + cn + 2))) & 0x00FFFFFF));   // b atx_dyn
        }
        cb[bbody] = b_word(0xE, bbody, cn);
        abody = cn;
    }

    // MUL pairs by the same operand (see tmul): ARM, unconditional, no
    // prefetch credit, only data processing between (nothing can exit or
    // check the budget there), the operand and the first MUL's result apart.
    static s8 mul_pair[AMAX];
    memset(mul_pair, 0, sizeof(mul_pair));
    if (!T_PF && !gba_xlmtab && !gba_xlnomulpair) {
        for (int i = 0; i < nr; i++) {
            const rec_t *a = &rec[i];
            if (a->kind != K_MUL || (a->op >> 28) != 0xE || mul_pair[i]) continue;
            u32 rs = (a->op >> 8) & 15;
            if (rs == ((a->op >> 16) & 15)) continue;           // the MUL writes its operand
            for (int k = i + 1; k < nr && k < i + 8; k++) {
                const rec_t *b = &rec[k];
                if (target[k] || seg_cp[k]) break;
                if (b->kind == K_MUL && (b->op >> 28) == 0xE && ((b->op >> 8) & 15) == rs) {
                    if (b->extra == a->extra) { mul_pair[i] = (s8)k; mul_pair[k] = -1; }
                    break;
                }
                if (b->kind != K_DP || ((b->op >> 12) & 15) == rs || ((b->op >> 12) & 15) == 15) break;
            }
        }
    }
    u32 maxc = seg_b[0];                                         // admission: the first segment
    bool store = false, fall = true;
    for (int i = 0; i < nr && !ovf; i++) {
        const rec_t *rc = &rec[i];
        u32 op = rc->op, cond = op >> 28, pc = rc->pc;
        if (target[i] || (seg_cp[i] && i)) { flush(); tseg(0); }  // label / check point: counts and credit settled
        bool chk = false;                                        // M3: no straight-line / label checks (branch edges check)
        if (target[i]) T_CZERO = false;
        label_at[i] = (s32)cn;
        if (chk) {                                               // budget check (every path into a label runs it)
            ldr_g(SB, OFF_DL);          // ldr lr, [r12, #jit_dyn_lim]  (lim << 16; first: no load interlock)
            E(0xE08AB80A);              // add r11, r10, r10, lsl #16   (n + x in the top half)
            if (seg_b[i]) E(0xE28BB800 | seg_b[i]);              // add r11, r11, #bound << 16
            E(0xE04EB00B);              // sub r11, lr, r11
            if (gba_xloldchk) {         // DEV A/B: the two-branch form
                E(0xE1A0BFAB); E(0xE08FF10B); E(0xE1A00000);
                u32 bfit = cn; E(0);
                exit_to(0xE, pc);
                cb[bfit] = b_word(0xE, bfit, cn);
            } else {
                E(0xE1A0BFCB);          // mov r11, r11, asr #31   (0: fits, -1: budget used)
                E(0xE08FF10B);          // add pc, pc, r11, lsl #2 (0: go on, -1: the next word)
                add_miss(pc);           // b <leave before this record> (out of line, one jump when it fits)
            }
        }
        fall = true;
        bool data = false;
        switch (rc->kind) {
        case K_MRS: {                   // 1S, flags kept. CPSR: NZCV from the host flags (the guest's in a block)
            u32 rd = (op >> 12) & 15, h = mapped(rd) ? hmap[rd] : SA;
            if (op & (1 << 22)) ldr_g(h, OFF_SPSR);
            else {
                E(0xE10FE000);                              // mrs lr, cpsr
                E(0xE20EE20F);                              // and lr, lr, #0xF0000000
                ldr_g(h, OFF_CPSR);                         // ldr h, [r12, #cpsr]
                E(0xE3C0020F | (h << 16) | (h << 12));      // bic h, h, #0xF0000000
                E(0xE180000E | (h << 16) | (h << 12));      // orr h, h, lr
            }
            if (h == SA) str_g(0xE, SA, rd * 4);
            break;
        }
        case K_ABX: {                   // v68: BX Rm / MOV pc, Rm: dynamic exit (atx_dyn: refill, state)
            tpost(rc->n, false);
            tseg(0);
            flush();
            u32 cskip = 0;
            if (cond != 0xE) { cskip = cn; E(0); }          // v91: not taken: only the fetch (as a conditional B)
            if (dp_pc_imm(op)) {                            // v121: op pc, Rn, #imm: r11 = Rn op imm, & ~3
                u32 h = get_reg((op >> 16) & 15, SA);
                E(0xE000B000 | (op & 0x0FE00FFF) | (h << 16));   // op r11, h, #imm
                E(0xE3CBB003);                              // bic r11, r11, #3
            } else if (dp_pc_reg(op)) {                     // v121: op pc, Rn, Rm{, shift}: Rn = pc: pc + 8
                u32 rn = (op >> 16) & 15, hn;
                if (rn == 15) { ldr_const(0xE, 14, pc + 8); hn = 14; }
                else hn = get_reg(rn, 14);
                u32 hm = get_reg(op & 15, SA);
                E(0xE000B000 | (op & 0x0FE00FF0) | (hn << 16) | hm);   // op r11, hn, hm{, shift}
                E(0xE3CBB003);                              // bic r11, r11, #3
            } else {
            u32 h = get_reg(op & 15, SA);                   // after the timing code (tseg can use r11)
            if (h != SA) E(0xE1A0B000 | h);                 // mov r11, h
            if ((op & 0x0FFFFFF0) == 0x01A0F000) E(0xE3CBB003);   // MOV pc: bic r11, r11, #3 (ARM)
            }
            // ARM target = the next instruction (jump tables, index 0): the
            // interpreter sees sequential flow (npc == pc + 4 in ARM state):
            // no refill. Flag-free compare of (r11 with bit 1 cleared) and pc + 4.
            ldr_const(0xE, 14, pc + 4);                     // ldr lr, =pc + 4
            E(0xE02EE00B);                                  // eor lr, lr, r11
            E(0xE3CEE002);                                  // bic lr, lr, #2   (ARM BX ignores bit 1)
            E(0xE16FEF1E);                                  // clz lr, lr
            E(0xE1A0E2AE);                                  // lsr lr, lr, #5   (1: equal)
            E(0xE08FF10E);                                  // add pc, pc, lr, lsl #2  (pc reads + 8)
            E(0xE1A00000);                                  // nop (always skipped)
            E(b_word(0xE, cn, epi_dyn_at));                 // b epi_dyn        (lr = 0: other target: refill, state)
            E(0xE3CBB003);                                  // bic r11, r11, #3 (equal: the next pc)
            set_seq();                                      // M3: sequential flow: no event point
            E(epi_branch(0xE));                             // plain exit, no refill
            if (cond != 0xE) cb[cskip] = b_word(inv(cond), cskip, cn);
            else fall = false;
            continue;
        }
        case K_AMSR: {                  // v68: MSR CPSR: registers and flags into g, gba_msr_cpsr, exit to pc + 4 (tagged)
            tpost(rc->n, false);
            tseg(0);
            flush();
            if (op & (1 << 25)) {
                u32 imm = op & 0xFF, rot = ((op >> 8) & 15) * 2;
                ldr_const(0xE, SA, rot ? (imm >> rot) | (imm << (32 - rot)) : imm);
            } else {
                u32 h = get_reg(op & 15, SA);
                if (h != SA) E(0xE1A0B000 | h);             // mov r11, h
            }
            for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) str_g(0xE, hmap[r], r * 4);
            E(0xE10F0000);                                  // mrs r0, cpsr
            str_g(0xE, 0, OFF_NZCV);
            E(0xE1A0400C);                                  // mov r4, r12
            E(0xE1A0000C);                                  // mov r0, r12
            E(0xE1A0100B);                                  // mov r1, r11
            ldr_const(0xE, 2, op);
            ldr_const(0xE, 3, (u32)(uintptr_t)gba_msr_cpsr);
            E(0xE12FFF33);                                  // blx r3
            E(0xE1A0C004);                                  // mov r12, r4
            ldr_const(0xE, SA, (pc + 4) | 1);               // next pc, tagged: CPSR changed
            set_seq();                                      // M3: MSR is no branch: no event point
            str_g(0xE, RC, OFF_DN);
            E(0xE1A0000B);                                  // mov r0, r11
            E(0xE8BD8FF0);                                  // pop {r4-r11, pc}
            fall = false;
            continue;
        }
        case K_MSRS: {                  // 1S, flags kept: spsr = spsr ^ ((v ^ spsr) & fields)
            u32 h = get_reg(op & 15, SA);
            ldr_g(SB, OFF_SPSR);
            E(0xE020B00E | (h << 16));                      // eor r11, h, lr
            for (u32 k = 0; k < 4; k++)
                if (!(op & (1u << (16 + k)))) E(0xE3CBB0FF | (((16 - 4 * k) & 15) << 8));   // bic r11, r11, #0xFF << 8k
            E(0xE02EE00B);                                  // eor lr, lr, r11
            str_g(0xE, SB, OFF_SPSR);
            break;
        }
        case K_DP:
            if (!thumb && (xl_vm[0] | xl_vm[1]) && vbit(xl_vm, (rc->pc - xl_vstart) >> 2)) { emit_dp_vimm(rc); break; }
            emit_dp(rc);
            if (rc->extra && cond == 0xE) tseg(rc->extra);   // shift by register: internal cycle (Thumb only in T_PF)
            break;
        case K_MUL: {
            tseg(0);
            tmul_twice = ~0u;
            if (mul_pair[i] > 0) tmul_twice = rec[mul_pair[i]].extra;
            if (mul_pair[i] < 0) tmul_skip = true;       // charged by the earlier MUL
            emit_mul(rc);
            tmul_twice = ~0u; tmul_skip = false;
            break;
        }
        case K_MULL: tseg(0); emit_mull(rc); break;
        case K_LDST: case K_HALF: {
            int k = mem_kind(op, rc->kind == K_HALF);
            if (k == 1 || k == 3 || k == 5) store = true;
            tseg(0);
            emit_mem(rc, rc->kind == K_HALF);
            if (!thumb && is_ldr_pc(rc)) {
            pc_tail:
                // v95: LDR pc: the word went to g->r[15] (rd 15 is never mapped); then as MOV pc, Rm
                // (K_ABX): own fetch, refill by the dynamic exit, ARM state, pc + 4 = sequential.
                tpost(rc->n, false);
                tseg(0);
                flush();
                u32 cskip = 0;
                if (cond != 0xE) { cskip = cn; E(0); }          // v99: not taken: the fetch only (load skipped in emit_mem)
                ldr_g(SA, 15 * 4);                              // ldr r11, [r12, #r15]
                E(0xE3CBB003);                                  // bic r11, r11, #3
                ldr_const(0xE, 14, pc + 4);                     // ldr lr, =pc + 4
                E(0xE02EE00B);                                  // eor lr, lr, r11
                E(0xE16FEF1E);                                  // clz lr, lr
                E(0xE1A0E2AE);                                  // lsr lr, lr, #5   (1: equal)
                E(0xE08FF10E);                                  // add pc, pc, lr, lsl #2  (pc reads + 8)
                E(0xE1A00000);                                  // nop (always skipped)
                E(b_word(0xE, cn, epi_dyn_at));                 // b epi_dyn        (other target: refill, state)
                set_seq();                                      // equal: sequential flow, no event point
                E(epi_branch(0xE));                             // plain exit, no refill
                if (cond != 0xE) cb[cskip] = b_word(inv(cond), cskip, cn);
                else fall = false;
                continue;
            }
            data = true;
            break;
        }
        case K_CONST:
            if (!rc->extra) {                           // ADD rd, pc: no memory access
                emit_const(rc->rd, rc->aux);
                tpost(rc->n, false);
                continue;
            }
            // Game Pak literal: N32 + 1I (fast model: the next fetch is a normal one, T_SM1)
            tseg(0);
            emit_const(rc->rd, rc->aux);
            px += tg->tn32[8] + 1u;
            pn += rc->n;
            px += rc->n * T_SM1;
            continue;
        case K_AMULTI:
            if (!(op & (1 << 20))) store = true;
            emit_arm_multi(rc);
            if (is_ldr_pc(rc)) goto pc_tail;            // v102: LDM with pc: as LDR pc
            data = true;
            break;
        case K_BX: {
            // Thumb BX rm: target stays Thumb (bit 0 set) -> exit to rm & ~1;
            // ARM target -> leave before the BX (the interpreter switches
            // state). Flags kept: computed jump on (rm & 1), no TST.
            if (rc->aux == 4) {                 // v94: BX pc: ARM state at (pc + 4) & ~3: the ARM path of a BX, constant target
                if (!ttx_arm) { ovf = true; continue; }
                tpost(rc->n, false);
                tseg(0);
                flush();
                ldr_const(0xE, SA, (rc->pc + 4) & ~3u);
                E(bl_abs(ttx_arm));
                E(epi_branch(0xE));
                fall = false;
                continue;
            }
            tseg(0);
            u32 h = get_reg(rc->rd, SA);
            u32 armj = ~0u;
            if (!rc->aux) {                     // BX: state test (MOV/ADD pc stay Thumb)
                E(0xE200E001 | (h << 16));      // and lr, h, #1
                E(0xE08FF10E);                  // add pc, pc, lr, lsl #2
                E(0xE1A00000);                  // nop (skipped)
                if (ttx_arm && !gba_xlnoastate) { armj = cn; E(0); }   // v69: lr = 0: the ARM path (after this one)
                else add_miss(pc);              // lr = 0: ARM state
            }
            u32 s_pn = pn, s_px = px, s_tk = T_K, h0 = h; bool s_cz = T_CZERO;   // state for the ARM path
            if (h == SA) { E(0xE52DB004); }     // str r11, [sp, #-4]!  (tseg uses r11)
            tpost(rc->n, false);
            tseg(0);
            flush();
            if (h == SA) { E(0xE49DB004); h = SA; }              // ldr r11, [sp], #4
            if (rc->aux == 2) {                 // ADD pc, Rm: (pc + 4) + Rm
                ldr_const(0xE, 14, rc->pc + 4);
                E(0xE080B00E | (h << 16));      // add r11, h, lr
                h = SA;
            }
            if ((rc->aux & 0xFF) == 3 && (rc->aux >> 8)) {       // BL low half: lr + off
                ldr_const(0xE, 14, rc->aux >> 8);
                E(0xE080B00E | (h << 16));      // add r11, h, lr
                h = SA;
            }
            E(0xE3C0B001 | (h << 16));          // bic r11, h, #1
            if ((rc->aux & 0xFF) == 3) {        // BL low half: lr = next | 1 (after the target was taken from it)
                if (mapped(14)) ldr_const(0xE, hmap[14], (rc->pc + 2) | 1);
                else { ldr_const(0xE, 14, (rc->pc + 2) | 1); str_g(0xE, 14, 14 * 4); }
            }
            trefill_dyn();
            exit_dyn();
            if (armj != ~0u) {                  // v69: ARM target: same counts, then ttx_arm and the epilogue
                cb[armj] = b_word(0xE, armj, cn);
                pn = s_pn; px = s_px; T_K = s_tk; T_CZERO = s_cz;
                u32 ha = h0;                    // r11 not changed on the way here
                if (ha == SA) E(0xE52DB004);    // str r11, [sp, #-4]!
                tpost(rc->n, false);
                tseg(0);
                flush();
                if (ha == SA) E(0xE49DB004);    // ldr r11, [sp], #4
                else E(0xE1A0B000 | ha);        // mov r11, ha
                E(bl_abs(ttx_arm));
                E(epi_branch(0xE));
            }
            fall = false;
            continue;
        }
        case K_PUSH: case K_POP: case K_LDM: case K_STM:
            if (rc->kind == K_PUSH || rc->kind == K_STM) store = true;
            tseg(0);
            if (emit_multi(rc)) { fall = false; continue; }      // POP {pc}: counts done
            data = true;
            break;
        case K_BL: case K_B: {
            u32 t = rc->aux;
            tpost(rc->n, false);                // own fetch(es); the refill only when taken
            tseg(0);
            flush();
            u32 skip = 0;
            if (!thumb && t == pc + 4) {        // ARM B/BL to the next instruction: the interpreter sees
                if (rc->kind == K_BL) {         // sequential flow (npc == pc + 4): no refill, go on
                    if (cond != 0xE) { skip = cn; E(0); }
                    if (mapped(14)) ldr_const(0xE, hmap[14], pc + 4);
                    else { ldr_const(0xE, SA, pc + 4); str_g(0xE, SA, 14 * 4); }
                    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
                }
                continue;                       // (blindjmp 08047b90: b to pc + 4 charged N32 + S32)
            }
            if (rc->kind == K_BL) {
                u32 lrv = thumb ? ((pc + 4) | 1) : pc + 4;
                if (cond != 0xE) { skip = cn; E(0); }
                if (mapped(14)) ldr_const(0xE, hmap[14], lrv);
                else { ldr_const(0xE, SA, lrv); str_g(0xE, SA, 14 * 4); }
                exit_branch(0xE, t);
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
                else fall = false;
                continue;
            }
            int ti = (t >= start && t < end && !((t - start) % unit)) ? rec_at[(t - start) / unit] : -1;
            if (ti >= 0) {              // M3: internal taken branch: refill, due check (event point), jump
                if (cond != 0xE) { skip = cn; E(0); }
                trefill_in(0xE, t);
                flush();
                due_check(t);
                if (t > pc) { fwd[nfwd].at = cn; fwd[nfwd].cond = 0xE; fwd[nfwd].idx = (u32)ti; nfwd++; E(0); }
                else E(b_word(0xE, cn, (u32)label_at[ti]));
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
            } else {
                if (cond != 0xE) { skip = cn; E(0); }
                exit_branch(0xE, t);
                if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
            }
            if (cond == 0xE) fall = false;
            continue;
        }
        }
        if ((cond == 0xE || rc->kind >= K_CONST) && rc->kind != K_MUL && rc->kind != K_MULL)
            px += rc->extra;                    // conditional: added inside; MUL: in tmul
        if (data || rc->kind == K_MUL || rc->kind == K_MULL) T_CZERO = false;   // the stub / tmul added to the credit
        tpost(rc->n, data);
    }
    // M3: sequential exit (no event point). v124: linked past the target's
    // due check (linked entry + LENT_SEQ words; the entry clears xl_seq).
    if (fall) {
        tseg(0); flush(); set_seq();
        if ((T_LINK || A_LINK) && !gba_xlnoseqlink && !gba_xloldchk) exit_link(end); else exit_to(0xE, end);
    }
    for (int i = 0; i < npool && !ovf; i++) {                    // M2c: out-of-line range stub calls
        cb[pool[i].at] = b_word(0xE, pool[i].at, cn);
        E(bl_abs(pool[i].stub));                                 // hit: returns to lr + 8, miss: to lr + 4
        E(pool[i].bytes);
        if (nmiss >= 3 * AMAX) { ovf = true; ovf_cap = true; break; }
        miss[nmiss].at = cn; miss[nmiss].pc = pool[i].pc; miss[nmiss].n = pool[i].n; miss[nmiss].x = pool[i].x; nmiss++;
        E(0);                                                    // miss: the miss exit (patched below)
        E(b_word(0xE, cn, pool[i].cont));                        // hit: back to the register transfers
    }
    for (int i = 0; i < nmiss && !ovf; i++) {                    // miss exits (M3: sequential)
        cb[miss[i].at] = b_word(0xE, miss[i].at, cn);
        if (miss[i].n) E(0xE28AA000 | miss[i].n);
        if (miss[i].x) E(0xE28AA800 | miss[i].x);
        E(0xE3A0E002);                      // mov lr, #2   (v90: sequential + "missed": the dispatcher
        E(0xE5CCE000 | OFF_XLSEQ);          // strb lr, [r12, #xl_seq]   goes to the interpreter at once)
        exit_to(0xE, miss[i].pc);
    }
    for (int i = 0; i < ntex && !ovf; i++) {                     // M3: taken-branch exits with the event due
        cb[tex[i].at] = b_word(0xE, tex[i].at, cn);
        exit_to(0xE, tex[i].pc);
    }
    for (int i = 0; i < nfwd; i++)
        cb[fwd[i].at] = b_word(fwd[i].cond, fwd[i].at, (u32)label_at[fwd[i].idx]);
    if (A_LINK && !ovf) {
        // Linked entry (at the end: its literals stay near the pool). In: r12 =
        // g, r10 = counts of the chain, GBA registers and flags in g (the
        // link epilogue before). Budget for the first segment, then each
        // source page: not written since its last check and the generation
        // the block saw; else back to xlate_enter at the block start.
        b->lent = cb + cn;
        u32 nleave = 0, leave_b[8];
        ldr_g(SB, OFF_DL);                               // ldr lr, [r12, #jit_dyn_lim]
        E(0xE08AB80A);                                   // add r11, r10, r10, lsl #16
        E(0xE04EB00B);                                   // sub r11, lr, r11  (M3: due check only)
        E(0xE1A0BFCB);                                   // mov r11, r11, asr #31   (0: not due, -1: due)
        E(0xE08FF10B);                                   // add pc, pc, r11, lsl #2
        leave_b[nleave++] = cn; E(0);                    // b leave
        for (u32 k = 0; k < anp; k++) {
            ldr_const(0xE, SB, (u32)(uintptr_t)&gba_rdirty[ap0 + k]);
            E(0xE5DEE000);                               // ldrb lr, [lr]
            E(0xE35E0000);                               // cmp lr, #0       (0: written since)
            leave_b[nleave++] = cn; E(0);                // beq leave
            ldr_const(0xE, SB, (u32)(uintptr_t)&rpgen[ap0 + k]);
            E(0xE59EE000);                               // ldr lr, [lr]
            gw_lit[k] = nlit;
            ldr_const(0xE, SA, 0);                       // r11 = &gw[k] (patched below)
            E(0xE59BB000);                               // ldr r11, [r11]
            E(0xE15E000B);                               // cmp lr, r11
            leave_b[nleave++] = cn | 0x80000000u; E(0);  // bne leave
        }
        ldr_const(0xE, SA, start & ~3u);                // v123: word-aligned (a word store at start - 2 overlaps)
        str_g(0xE, SA, OFF_XLLO);
        ldr_const(0xE, SA, end);
        str_g(0xE, SA, OFF_XLHI);
        E(0xE3A0B000);                                   // mov r11, #0
        E(0xE5CCB000 | OFF_PFLIVE);                      // strb r11, [r12, #pf_live]
        str_g(0xE, SA, OFF_XLSLOT);                      // xl_slot = 0
        E(0xE5CCB000 | OFF_XLSEQ);                       // strb r11, [r12, #xl_seq]   (v124: a sequential link set it)
        if (has_store) {                                 // spin-skip guard (as the Thumb linked entry)
            ldr_g(SB, OFF_MW);
            E(0xE28EE001);                               // add lr, lr, #1
            str_g(0xE, SB, OFF_MW);
        }
        ldr_g(SB, OFF_NZCV);
        E(0xE128F00E);                                   // msr cpsr_f, lr
        for (int r = 0; r < 15; r++) if (hmap[r] != NOMAP) ldr_g(hmap[r], r * 4);
        E(b_word(0xE, cn, abody));                       // b body
        u32 leave = cn;
        ldr_const(0xE, SA, start);
        E(0xEA000000 | (((s32)(reach(atx_exit) - (cb + cn + 2))) & 0x00FFFFFF));   // b atx_exit
        for (u32 i = 0; i < nleave; i++) {
            u32 at = leave_b[i] & 0x7FFFFFFF;
            cb[at] = b_word(i == 0 ? 0xE : (leave_b[i] >> 31) ? 0x1 : 0x0, at, leave);   // b / bne / beq
        }
    }
    if ((A_LINK || (T_LINK && !rom)) && !ovf) {          // &gw[k]: after the pool and the source copy
        u32 cw = cn + (u32)nlit, nsw = (end - start + (start & 2) + 3) / 4;
        for (u32 k = 0; k < anp; k++) lit[gw_lit[k]].val = (u32)(uintptr_t)(cb + cw + nsw + k);
    }
    for (int i = 0; i < nlit && !ovf; i++) {
        u32 at = lit[i].at, pos = cn;
        E(lit[i].val);
        if ((pos - (at + 2)) * 4 > 4095) { ovf = true; ovf_cap = true; }   // v123: a size problem (halve, no reset)
        cb[at] |= (pos - (at + 2)) * 4;
    }
    u32 code_words = cn, nsrc = 0;
    if (!rom) {                                                  // RAM source copy (aligned words)
        const u32 *s = (const u32 *)((uintptr_t)src & ~(uintptr_t)3);
        nsrc = (end - start + (start & 2) + 3) / 4;
        for (u32 i = 0; i < nsrc; i++) E((!thumb && vbit(xl_vm, i)) ? s[i] & ~0xFFFu : s[i]);   // v142: masked immediates
        u32 p0 = rpage(start), p1 = rpage(end - 1);
        for (u32 k = 0; k < 3; k++) E(p0 + k <= p1 ? rpage_gen(p0 + k) : 0);   // page generations
        if (!thumb) { E(xl_vm[0]); E(xl_vm[1]); }              // v142: the immediates masked in this copy (vimm_cmp)
    }
    if (ovf && ovf_cap && nr > 16) {             // too big for one block: half the records (else: arena reset, then refused)
        int keep = xl_nmax;
        xl_nmax = nr / 2;
        bool r = xtranslate(g, key, b, to_itcm);
        xl_nmax = keep;
        return r;
    }
    if (ovf || maxc >= CAP) return false;
#ifdef ODSI_DEV
    static int xld_n;
    if (gba_xldump && key == gba_xldump && xld_n++ < 12) {
        TRAPLOG("XLDUMP", "key=%08lx words=%lu code_at=%08lx src0=%08lx", (unsigned long)key, (unsigned long)cn, (unsigned long)(uintptr_t)cb,
                (unsigned long)(thumb ? ((const u16 *)src)[0] : ((const u32 *)src)[0]));
        for (u32 w = 0; w < cn; w += 8) {
            char line[100]; int o = 0;
            for (u32 k = w; k < w + 8 && k < cn; k++) o += snprintf(line + o, sizeof(line) - o, "%08lx ", (unsigned long)cb[k]);
            TRAPLOG("XLD", "%04lx %s", (unsigned long)w, line);
        }
    }
#endif
    b->code = cb + body_at;
    b->src = cb + code_words;
    b->nsrc = (u16)(rom ? 0 : (end - start));                    // bytes to compare
    b->maxc = (u16)maxc;
    b->store = store;
    b->nwords = (u16)cn;
    b->itcm = to_itcm;
    b->fixed = thumb;
    b->hits = 0;
    jita_stats.blocks++;
    if (to_itcm) {                                           // the NWRAM tier (cached, like the arena)
        tier_used += cn;
        DC_FlushRange(cb, cn * 4);
        IC_InvalidateRange(cb, code_words * 4);
    } else {
        if (SAMP_ON && (u32)(b - atab) < (1u << A_HASH_BITS)) amap[(u32)(cb - arena) >> 6] = (u16)(b - atab + 1);
        aused += cn;
        jita_stats.words = aused;
#ifdef ODSI_DEV
        u32 tp2 = cpuGetTiming();
        jita_stats.t_emit += tp2 - tp1;
#endif
        DC_FlushRange(cb, cn * 4);
        IC_InvalidateRange(cb, code_words * 4);
#ifdef ODSI_DEV
        jita_stats.t_cache += cpuGetTiming() - tp2;
#endif
    }
    return true;
}

static void emit_stubs_body(void);
static void emit_stubs(void)
{
    u32 cap = e_cap;
    if (e_cap < 4096) e_cap = 4096;     // all stubs in one emission
#ifdef XLB_HOST
    rm_ok = false;                      // host harness: 64-bit pointers
#else
    // Marks need g's low byte 0 (the stored value) and a 256-aligned EWRAM.
    rm_ok = gba_rdirty && !((u32)(uintptr_t)tg & 0xFF) && !((u32)(uintptr_t)tg->ewram & 0xFF);
#endif
    emit_stubs_body();
    e_cap = cap;
}
static void emit_stubs_body(void)
{
#ifdef ODSI_DEV
    xv_journal = gba_xlverify != 0;
#endif
    static const u32 am[3] = { 0, 1, 3 };
    // Fast model (M1): T_PF is always false, so pf=1 stubs and tseg_* are unused.
    tseg_stub = tseg_k = tseg_a = NULL;
    memset(stub_ld, 0, sizeof(stub_ld)); memset(stub_st, 0, sizeof(stub_st));
    memset(rstub, 0, sizeof(rstub)); memset(rstub_ld, 0, sizeof(rstub_ld));
    for (int i = 0; i < 3; i++) {
        stub_ld[0][am[i]] = cb + cn; emit_stub(true, am[i], 0);
        rm_lit(); stub_st[0][am[i]] = cb + cn; emit_stub(false, am[i], 0);
    }
    rm_lit(); rstub[0] = cb + cn; emit_rstub(false, 0);
    rstub_ld[0] = cb + cn; emit_rstub(true, 0);
    memset(stub_ldf, 0, sizeof(stub_ldf));
    if (gba_xlnoldf) return;
    for (u32 reg = 0; reg < 3; reg++) {
        if (reg == 2 && (tg->rom_size & 0xFFFF)) continue;
        for (int i = 0; i < 3; i++) { stub_ldf[reg][am[i]] = cb + cn; emit_ldf(reg, am[i], stub_ld[0][am[i]]); }
    }
    memset(stub_ldp, 0, sizeof(stub_ldp)); memset(stub_stp, 0, sizeof(stub_stp));
    memset(stub_st0, 0, sizeof(stub_st0)); memset(stub_stf, 0, sizeof(stub_stf));
    if (gba_xlnofe2) return;
    for (int i = 0; i < 3; i++) { rm_lit(); stub_st0[am[i]] = cb + cn; emit_fe(0, am[i], false, false, stub_st[0][am[i]]); }
    for (u32 reg = 0; reg < 2; reg++)
        for (int i = 0; i < 3; i++) { rm_lit(); stub_stf[reg][am[i]] = cb + cn; emit_stf(reg, am[i], stub_st[0][am[i]]); }
}

// v148u: IRQ gate for the cross-state links (v146b). A normal exit with the
// CPSR tag runs xl_cpsr_changed, which stops the chain when an IRQ is pending
// and enabled (CPSR I clear, IME bit 0, IE & IF & 0x3FFF): the interpreter
// takes it at once. The links skipped that check (v146d melonDS DIFF: lazarus,
// jlc, fe8, unbound). Registers are in g here (r0-r2 free). Emits the check;
// returns the index of the 'bne miss' word for the caller to patch.
static u32 emit_link_irq_gate(void)
{
    E(0xE59C0000 | OFF_CPSR);                                // ldr r0, [r12, #cpsr]
    E(0xE3100080);                                           // tst r0, #0x80        (I set: no IRQ)
    u32 ok1 = cn; E(0);                                      // bne ok
    E(0xE59F1000);                                           // ldr r1, [pc, #0]
    E(0xEA000000);                                           // b over the word
    E((u32)offsetof(gba_t, io) + 0x200);                     // .word &io[0x200] - g
    E(0xE08C1001);                                           // add r1, r12, r1
    E(0xE1D100B8);                                           // ldrh r0, [r1, #8]    (IME)
    E(0xE3100001);                                           // tst r0, #1
    u32 ok2 = cn; E(0);                                      // beq ok
    E(0xE1D100B0);                                           // ldrh r0, [r1]        (IE)
    E(0xE1D110B2);                                           // ldrh r1, [r1, #2]    (IF)
    E(0xE0000001);                                           // and r0, r0, r1
    E(0xE1B00900);                                           // movs r0, r0, lsl #18 (bits 0-13)
    u32 miss = cn; E(0);                                     // bne miss (caller patches)
    cb[ok1] = b_word(0x1, ok1, cn);
    cb[ok2] = b_word(0x0, ok2, cn);
    return miss;
}

// Shared Thumb entry and exit (every Thumb run passes both). In ITCM after
// the stubs when there is room (no I-cache line fills), else in the arena.
static bool tx_itcm;
static void emit_tx(void)
{
    // Shared Thumb entry: r0 = g, r1 = block. Loads the fixed mapping.
    tx_entry = cb + cn;
    E(0xE92D4FF0);                      // push {r4-r11, lr}
    E(0xE52D1004);                      // str r1, [sp, #-4]!  (block address)
    E(0xE1A0C000);                      // mov r12, r0
    ldr_g(SB, OFF_NZCV);
    E(0xE128F00E);                      // msr cpsr_f, lr
    E(0xE89C00FF);                      // ldmia r12, {r0-r7}
    ldr_g(8, 13 * 4);                   // SP
    ldr_g(9, 14 * 4);                   // LR
    E(0xE3A0A000);                      // mov r10, #0
    E(0xE49DF004);                      // ldr pc, [sp], #4  (into the block)
    // Shared Thumb exit: r11 = next pc.
    tx_exit = cb + cn;
    E(0xE88C00FF);                      // stmia r12, {r0-r7}
    str_g(0xE, 8, 13 * 4);
    str_g(0xE, 9, 14 * 4);
    str_g(0xE, RC, OFF_DN);
    E(0xE10F0000);                      // mrs r0, cpsr
    str_g(0xE, 0, OFF_NZCV);
    if (!gba_xlnoxlink && !gba_xlnoxla && !gba_xlnodyna && !gba_xlnoalink) {
        // v146b: Thumb BX to ARM (ttx_arm tagged r11): to ttx_link (arena).
        E(0xE31B0001);                  // tst r11, #1
        E(0x159FF000);                  // ldrne pc, [pc, #0]
        E(0xEA000000);                  // b over the word
        ttx_link_w = cb + cn;
        E(0);                           // .word ttx_link (arena_reset fills it)
    } else ttx_link_w = NULL;
    E(0xE1A0000B);                      // mov r0, r11
    E(0xE8BD8FF0);                      // pop {r4-r11, pc}
}

__attribute__((long_call, noinline)) static void arena_reset(void)
{
    if (xg) gba_bus_fix(xg);                                 // v109: before the code of a pending bus_site goes
    nslots = 0;                                              // all code goes: no links
    dtab_clear();
    dtab_a_clear();
    if (!gba_xlnoxlink) dtab_x_clear();                     // release: links off (compiled out)
    aused = 0;
    memset(atab, 0, sizeof(ablock_t) << A_HASH_BITS);
    memset(xvar, 0, sizeof(xvar));
    if (xg) memset(xg->xl_hot, 0, sizeof(xg->xl_hot));
    itcm_used = itcm_stub_end;
    tier_used = TIER_FIRST; tier_nven = 0;                   // tier blocks go too (veneer pool and credit helpers stay)
    cb = arena; cn = 0; nlit = 0; ovf = false; climit = A_ARENA_WORDS;
    u32 cap = e_cap;
    e_cap = 4096;                                            // stubs (maybe) + shared entry/exit, one emission
    if (!itcm_stub_end) emit_stubs();                        // stubs in the main arena
    if (!tx_itcm) emit_tx();                                 // else in ITCM after the stubs (stubs_rebuild)
    atx_exit = cb + cn;                                      // v61: shared ARM exit (unlinked ARM slots)
    str_g(0xE, RC, OFF_DN);                                  // str r10, [r12, #jit_dyn_n]
    E(0xE1A0000B);                                           // mov r0, r11
    E(0xE8BD8FF0);                                           // pop {r4-r11, pc}
    ttx_arm = cb + cn;                                       // v69: Thumb BX to ARM (lr = return; r0, r1 kept; flags kept)
    E(0xE92D0003);                                           // stmfd sp!, {r0, r1}
    E(0xE3CBB003);                                           // bic r11, r11, #3
    E(0xE1A00C2B);                                           // mov r0, r11, lsr #24
    E(0xE200000F);                                           // and r0, r0, #15
    E(0xE08C0000);                                           // add r0, r12, r0
    E(0xE5D01000 | OFF_TN32);                                // ldrb r1, [r0, #tn32]
    E(0xE5D00000 | OFF_TS32);                                // ldrb r0, [r0, #ts32]
    E(0xE0800001);                                           // add r0, r0, r1      (N32 + S32 at the target)
    E(0xE08AA800);                                           // add r10, r10, r0, lsl #16
    E(0xE3A00000);                                           // mov r0, #0
    E(0xE5CC0000 | OFF_PFC);                                 // strb r0, [r12, #pf_c]
    E(0xE59C0000 | OFF_CPSR);                                // ldr r0, [r12, #cpsr]
    E(0xE3C00020);                                           // bic r0, r0, #0x20   (T)
    E(0xE58C0000 | OFF_CPSR);                                // str r0, [r12, #cpsr]   (brk: xl_cpsr_changed)
    E(0xE38BB001);                                           // orr r11, r11, #1    (tag: CPSR changed)
    E(0xE8BD0003);                                           // ldmfd sp!, {r0, r1}
    E(0xE12FFF1E);                                           // bx lr
    if (ttx_link_w) {
        // v146b: Thumb BX to ARM at tx_exit (registers and flags in g, r11 =
        // target | 1, CPSR T clear, refill counted): dtab_a hit -> the ARM
        // block's linked entry. xl_slot = 6 either way (xlate_enter fills
        // dtab_a after a miss).
        *ttx_link_w = (u32)(uintptr_t)(cb + cn);
        u32 gmiss = gba_xlnoxgate ? 0 : emit_link_irq_gate(); // v148u: IRQ pending -> normal tagged exit
        E(0xE3A00001);                                       // mov r0, #1
        E(0xE5CC0000 | OFF_BRK);                             // strb r0, [r12, #brk]   (as xl_cpsr_changed)
        E(0xE3A00002);                                       // mov r0, #2   (as atx_dyn: fill dtab_a)
        str_g(0xE, 0, OFF_XLSLOT);
        E(0xE3CB1001);                                       // bic r1, r11, #1
        E(0xE59F0000);                                       // ldr r0, [pc, #0]
        E(0xEA000000);                                       // b over the word
        E((u32)(uintptr_t)dtab_a);                           // .word dtab_a
        E(0xE2012FFF);                                       // and r2, r1, #0x3FC
        E(0xE0800082);                                       // add r0, r0, r2, lsl #1
        E(0xE5902000);                                       // ldr r2, [r0]
        E(0xE1520001);                                       // cmp r2, r1
#ifdef ODSI_DEV
        E(0xE59F2000); E(0xEA000000); E((u32)(uintptr_t)&xl_hit_a);   // ldr r2, =xl_hit_a (DEV ring; flags kept)
        E(0x05821000);                                       // streq r1, [r2]
#endif
        E(0x0590F004);                                       // ldreq pc, [r0, #4]   (hit: linked entry)
        if (gmiss) cb[gmiss] = b_word(0x1, gmiss, cn);
        E(0xE1A0000B);                                       // mov r0, r11
        E(0xE8BD8FF0);                                       // pop {r4-r11, pc}
    }
    u32 kgen = 0, kbvc = 0;                                  // v120: kio generic jump, its VCOUNT branch
#ifndef XLB_HOST
    {   // M2b: KEYINPUT fast path in front of odsi_xl_io (same entry state:
        // r11 = GBA address, r12 = g, lr = the miss word, the access after it,
        // [sp] = saved CPSR, [sp, #4] = saved r0). A 16-bit load of 0x04000130
        // gets what xl_io_do gives it (g->keys, io_reads++, io_mask |= 4, data
        // cost tn16[4] + 1, no sync: the keys change only at a frame start,
        // an event, which a native run never crosses). Everything else:
        // odsi_xl_io as before.
        u32 *kio = cb + cn;
        // v119: the address tests first (other I/O: 5 instructions, then the
        // generic helper, which has its own checks); then the budget test.
        E(0xE24B0301);                                       // sub r0, r11, #0x04000000
        if (!gba_xlnovcf) { E(0xE3500006); kbvc = cn; E(0); } // cmp r0, #6 ; beq vcount (v120: emitted at the end)
        E(0xE3500E13);                                       // cmp r0, #0x130
        u32 bg1 = cn; E(0);                                  // bne generic
        E(0xE59C0000 | OFF_DL);                              // ldr r0, [r12, #jit_dyn_lim]  (M3: near the event -> C path)
        E(0xE040000A);                                       // sub r0, r0, r10
        E(0xE040080A);                                       // sub r0, r0, r10, lsl #16    (lim - used in the top half)
        E(0xE3500000);                                       // cmp r0, #0   (exact counts: emit_mem flushes before the call)
        u32 bg0 = cn; E(0);                                  // blt generic
        E(0xE59E0004);                                       // ldr r0, [lr, #4]       (the access)
        E(0xE3C00A0F);                                       // bic r0, r0, #0xF000   (any rd)
        E(0xE22004E1);                                       // eor r0, r0, #0xE1000000
        E(0xE22008DB);                                       // eor r0, r0, #0x00DB0000
        E(0xE22000B0);                                       // eor r0, r0, #0xB0     (0: ldrh rd, [r11])
        E(0xE3500000);                                       // cmp r0, #0
        u32 bg2 = cn; E(0);                                  // bne generic
        E(0xE28CBC00 | (OFF_KEYS >> 8));                     // add r11, r12, #(keys & 0xFF00)
        E(0xE28BB000 | (OFF_KEYS & 0xFF));                   // add r11, r11, #(keys & 0xFF)
        E(0xE59C0000 | OFF_IOREADS);                         // ldr r0, [r12, #io_reads]
        E(0xE2800001);                                       // add r0, r0, #1
        E(0xE58C0000 | OFF_IOREADS);                         // str r0, [r12, #io_reads]
        E(0xE59C0000 | OFF_IOMASK);                          // ldr r0, [r12, #io_mask]
        E(0xE3800004);                                       // orr r0, r0, #4
        E(0xE58C0000 | OFF_IOMASK);                          // str r0, [r12, #io_mask]
        if (!gba_xlnobuspc) E(0xE58CE000 | OFF_BUSSITE);     // str lr, [r12, #bus_site]   (v109: bus_pc, as the helper)
        E(0xE28AA800 | ((u32)tg->tn16[4] + 1u));             // add r10, r10, #(tn16[4] + 1) << 16
        E(0xE49D0004);                                       // ldr r0, [sp], #4      (saved CPSR)
        E(0xE128F000);                                       // msr cpsr_f, r0
        E(0xE49D0004);                                       // ldr r0, [sp], #4      (saved r0)
        E(0xE28EF004);                                       // add pc, lr, #4        (hit)
        cb[bg0] = b_word(0xB, bg0, cn);
        cb[bg1] = b_word(0x1, bg1, cn);
        cb[bg2] = b_word(0x1, bg2, cn);
        kgen = cn;
        E(0xE51FF004);                                       // ldr pc, [pc, #-4]     (generic)
        E((u32)(uintptr_t)odsi_xl_io);
        bool kio_on = !gba_xlnokio && !gba_xlnoio && !gba_xlnoiox;
#ifdef ODSI_DEV
        if (gba_xlverify) kio_on = false;                    // XLVERIFY keeps I/O in the interpreter (xl_io_do)
#endif
        if (xg) xg->xl_io = (u32)(uintptr_t)(kio_on ? kio : (u32 *)odsi_xl_io);
    }
#endif
    atx_dyn = cb + cn;                                       // v68: dynamic ARM exit (registers and flags in g)
    E(0xE31B0001);                                           // tst r11, #1
    u32 bth = cn; E(0);                                      // bne thumb
    E(0xE3CBB003);                                           // bic r11, r11, #3
    E(0xE1A00C2B);                                           // mov r0, r11, lsr #24
    E(0xE200000F);                                           // and r0, r0, #15
    E(0xE08C0000);                                           // add r0, r12, r0
    E(0xE5D01000 | OFF_TN32);                                // ldrb r1, [r0, #tn32]
    E(0xE5D02000 | OFF_TS32);                                // ldrb r2, [r0, #ts32]
    E(0xE0811002);                                           // add r1, r1, r2      (N32 + S32 at the target)
    E(0xE08AA801);                                           // add r10, r10, r1, lsl #16
    E(0xE3A01000);                                           // mov r1, #0
    E(0xE5CC1000 | OFF_PFC);                                 // strb r1, [r12, #pf_c]
    if (!gba_xlnodyna && !gba_xlnoalink) {
        // v100: dtab_a hit: straight to the target's linked entry (r10 kept;
        // flags are in g, the entry loads them). xl_slot = 2 either way: a
        // run that leaves (or this miss) lets xlate_enter fill the entry.
        E(0xE3A00002);                                       // mov r0, #2
        str_g(0xE, 0, OFF_XLSLOT);                           // str r0, [r12, #xl_slot]
        E(0xE59F0000);                                       // ldr r0, [pc, #0]  (the word below; no pool here)
        E(0xEA000000);                                       // b over it
        E((u32)(uintptr_t)dtab_a);                           // .word dtab_a
        E(0xE20B1FFF);                                       // and r1, r11, #0x3FC   ((pc >> 2) & 255, x4)
        E(0xE0800081);                                       // add r0, r0, r1, lsl #1 (8-byte entries)
        E(0xE5901000);                                       // ldr r1, [r0]           (entry pc)
        E(0xE151000B);                                       // cmp r1, r11
        E(0x0590F004);                                       // ldreq pc, [r0, #4]     (hit: linked entry)
    }
    str_g(0xE, RC, OFF_DN);
    E(0xE1A0000B);                                           // mov r0, r11
    E(0xE8BD8FF0);                                           // pop {r4-r11, pc}
    cb[bth] = b_word(0x1, bth, cn);                          // thumb:
    E(0xE3CBB001);                                           // bic r11, r11, #1
    E(0xE1A00C2B);                                           // mov r0, r11, lsr #24
    E(0xE200000F);                                           // and r0, r0, #15
    E(0xE08C0000);                                           // add r0, r12, r0
    E(0xE5D01000 | OFF_TNS16);                               // ldrb r1, [r0, #tns16]  (N16 + S16)
    E(0xE08AA801);                                           // add r10, r10, r1, lsl #16
    E(0xE3A01000);                                           // mov r1, #0
    E(0xE5CC1000 | OFF_PFC);                                 // strb r1, [r12, #pf_c]
    E(0xE59C0000 | OFF_CPSR);                                // ldr r0, [r12, #cpsr]
    E(0xE3800020);                                           // orr r0, r0, #0x20   (T)
    E(0xE58C0000 | OFF_CPSR);                                // str r0, [r12, #cpsr]   (brk: xl_cpsr_changed)
    if (!gba_xlnoxlink && !gba_xlnoxlt && !gba_xlnodt) {
        // v146b: dtab hit (Thumb target -> linked entry): load the Thumb
        // mapping (r0-r7, SP r8, LR r9, flags in the host CPSR) as tx_entry
        // and go in (r10 kept). xl_slot = 4 either way: xlate_enter fills
        // dtab after a miss.
        E(0xE3A00004);                                       // mov r0, #4
        str_g(0xE, 0, OFF_XLSLOT);
        u32 gmiss = gba_xlnoxgate ? 0 : emit_link_irq_gate(); // v148u: IRQ pending -> normal tagged exit
        E(0xE59F0000);                                       // ldr r0, [pc, #0]
        E(0xEA000000);                                       // b over the word
        E((u32)(uintptr_t)dtab_x);                           // .word dtab_x (v148u: own table)
        E(0xE20B1FFF);                                       // and r1, r11, #0x3FC
        E(0xE0800081);                                       // add r0, r0, r1, lsl #1
        E(0xE5901000);                                       // ldr r1, [r0]
        E(0xE151000B);                                       // cmp r1, r11
        u32 bmiss = cn; E(0);                                // bne miss
        E(0xE590E004);                                       // ldr lr, [r0, #4]   (linked entry)
#ifdef ODSI_DEV
        E(0xE59F0000); E(0xEA000000); E((u32)(uintptr_t)&xl_hit_t);   // ldr r0, =xl_hit_t (DEV ring)
        E(0xE580B000);                                       // str r11, [r0]
#endif
        E(0xE3A0B001);                                       // mov r11, #1
        E(0xE5CCB000 | OFF_BRK);                             // strb r11, [r12, #brk]   (state changed: the interpreter's loop)
        ldr_g(SA, OFF_NZCV);                                 // ldr r11, [r12, #nzcv]
        E(0xE128F00B);                                       // msr cpsr_f, r11
        ldr_g(8, 13 * 4);                                    // SP
        ldr_g(9, 14 * 4);                                    // LR
        E(0xE89C00FF);                                       // ldmia r12, {r0-r7}
        E(0xE1A0F00E);                                       // mov pc, lr
        cb[bmiss] = b_word(0x1, bmiss, cn);
        if (gmiss) cb[gmiss] = b_word(0x1, gmiss, cn);
    }
    str_g(0xE, RC, OFF_DN);
    E(0xE38B0001);                                           // orr r0, r11, #1      (tag: CPSR changed)
    E(0xE8BD8FF0);                                           // pop {r4-r11, pc}
#ifndef XLB_HOST
    {
        // v118: VCOUNT (0x04000006) loads (v120: after the fixed routines, so
        // the kio routine and the code after it keep their v116 places), 8/16-bit: xl_io_do's VCOUNT path
        // inline (the same checks and result; no call into NWRAM). Prefetch
        // state live: the generic path (xl_io_do keeps its credit).
        u32 bv[8]; int nv = 0, nlit_sink = -1, nlit_cnt = -1; (void)nlit_cnt;
        u32 vout[8]; int nvo = 0;
        if (kbvc) {
            cb[kbvc] = b_word(0x0, kbvc, cn);                // vcount:
            E(0xE59C0000 | OFF_DL);                          // ldr r0, [r12, #jit_dyn_lim]  (as above)
            E(0xE040000A);                                   // sub r0, r0, r10
            E(0xE040080A);                                   // sub r0, r0, r10, lsl #16
            E(0xE3500000);                                   // cmp r0, #0
            bv[nv++] = 0xB0000000 | cn; E(0);                // blt generic
            E(0xE5DC0000 | OFF_PFLIVE);                      // ldrb r0, [r12, #pf_live]
            E(0xE3500000);                                   // cmp r0, #0
            bv[nv++] = cn; E(0);                             // bne generic
            E(0xE92D000E);                                   // stmfd sp!, {r1-r3}
            E(0xE59E1004);                                   // ldr r1, [lr, #4]      (the access)
            E(0xE3C11A0F);                                   // bic r1, r1, #0xF000   (any rd)
            E(0xE3C12060);                                   // bic r2, r1, #0x60     (ldrh/ldrsb/ldrsh -> 0x90)
            E(0xE22224E1);                                   // eor r2, r2, #0xE1000000
            E(0xE22228DB);                                   // eor r2, r2, #0x00DB0000
            E(0xE2322090);                                   // eors r2, r2, #0x90
            u32 bfok = cn; E(0);                             // beq form ok
            E(0xE22114E5);                                   // eor r1, r1, #0xE5000000
            E(0xE22118DB);                                   // eor r1, r1, #0x00DB0000   (ldrb rd, [r11])
            E(0xE3510000);                                   // cmp r1, #0
            vout[nvo++] = cn; E(0);                          // bne out
            cb[bfok] = b_word(0x0, bfok, cn);
            E(0xE59E1000);                                   // ldr r1, [lr]          (the miss word: b exit)
            E(0xE1A02C21);                                   // mov r2, r1, lsr #24
            E(0xE35200EA);                                   // cmp r2, #0xEA
            vout[nvo++] = cn; E(0);                          // bne out
            E(0xE1A01401);                                   // mov r1, r1, lsl #8
            E(0xE08E1341);                                   // add r1, lr, r1, asr #6
            E(0xE2811008);                                   // add r1, r1, #8        (t: the exit code)
            E(0xE1A0280A);                                   // mov r2, r10, lsl #16
            E(0xE1A02822);                                   // mov r2, r2, lsr #16
            E(0xE082282A);                                   // add r2, r2, r10, lsr #16   (p = the block's counts)
            E(0xE5913000);                                   // ldr r3, [r1]
            E(0xE3C300FF);                                   // bic r0, r3, #0xFF
            E(0xE22004E2);                                   // eor r0, r0, #0xE2000000
            E(0xE220088A);                                   // eor r0, r0, #0x008A0000
            E(0xE2300A0A);                                   // eors r0, r0, #0xA000   (add r10, r10, #n)
            E(0x020300FF);                                   // andeq r0, r3, #0xFF
            E(0x00822000);                                   // addeq r2, r2, r0
            E(0x05B13004);                                   // ldreq r3, [r1, #4]!
            E(0xE3C300FF);                                   // bic r0, r3, #0xFF
            E(0xE22004E2);                                   // eor r0, r0, #0xE2000000
            E(0xE220088A);                                   // eor r0, r0, #0x008A0000
            E(0xE2300B2A);                                   // eors r0, r0, #0xA800   (add r10, r10, #x << 16)
            E(0x020300FF);                                   // andeq r0, r3, #0xFF
            E(0x00822000);                                   // addeq r2, r2, r0
            E(0xE28C1A01);                                   // add r1, r12, #4096    (the timing fields)
            E(0xE5910000 | (OFF_TICKP - 4096)); E(0xE0822000);   // ldr r0, [r1, #tick_pending - 4096] ; add r2, r2, r0
            E(0xE5910000 | (OFF_INSP - 4096));  E(0xE0822000);   // + ins_pending
            ldr_g(0, OFF_XLUSED); E(0xE0822000);             // + xl_used
            E(0xE5910000 | (OFF_NEXTEV - 4096)); E(0xE1520000);  // ldr r0, [r1, #next_event - 4096] ; cmp r2, r0
            vout[nvo++] = 0x20000000 | cn; E(0);             // bhs out   (event due: the helper misses too)
            E(0xE5910000 | (OFF_LINECYC - 4096)); E(0xE0822000); // lc = line_cycle + p
            E(0xE5913000 | (OFF_VCOUNT - 4096));             // ldr r3, [r1, #vcount - 4096]
            u32 wrap = cn;
            E(0xE3520E4D);                                   // cmp r2, #1232
            u32 bnw = cn; E(0);                              // blo nowrap
            E(0xE2422E4D);                                   // sub r2, r2, #1232
            E(0xE2833001);                                   // add r3, r3, #1
            E(0xE35300E4);                                   // cmp r3, #228
            E(0x03A03000);                                   // moveq r3, #0
            E(b_word(0xE, cn, wrap));                        // b wrap
            cb[bnw] = b_word(0x3, bnw, cn);
            E(0xE3520010);                                   // cmp r2, #16
            vout[nvo++] = 0x30000000 | cn; E(0);             // blo out
            E(0xE3520E4C);                                   // cmp r2, #1216
            vout[nvo++] = 0x80000000 | cn; E(0);             // bhi out
            nlit_sink = (int)cn; E(0xE59FB000);              // ldr r11, =&xl_sink  (patched below)
            E(0xE58B3000);                                   // str r3, [r11]
            E(0xE59C0000 | OFF_IOMASK);                      // ldr r0, [r12, #io_mask]
            E(0xE3800002);                                   // orr r0, r0, #2
            E(0xE58C0000 | OFF_IOMASK);                      // str r0, [r12, #io_mask]
            E(0xE59C0000 | OFF_IOREADS);                     // ldr r0, [r12, #io_reads]
            E(0xE2800001);                                   // add r0, r0, #1
            E(0xE58C0000 | OFF_IOREADS);                     // str r0, [r12, #io_reads]
            if (!gba_xlnobuspc) E(0xE58CE000 | OFF_BUSSITE); // str lr, [r12, #bus_site]
#ifdef ODSI_DEV
            nlit_cnt = (int)cn; E(0xE59F0000);               // ldr r0, =&xl_vcf_n  (patched below)
            E(0xE5901000); E(0xE2811001); E(0xE5801000);     // xl_vcf_n++
#endif
            E(0xE28AA800 | ((u32)tg->tn16[4] + 1u));         // add r10, r10, #(tn16[4] + 1) << 16
            E(0xE8BD000E);                                   // ldmfd sp!, {r1-r3}
            E(0xE49D0004);                                   // ldr r0, [sp], #4      (saved CPSR)
            E(0xE128F000);                                   // msr cpsr_f, r0
            E(0xE49D0004);                                   // ldr r0, [sp], #4      (saved r0)
            E(0xE28EF004);                                   // add pc, lr, #4        (hit)
            for (int k = 0; k < nvo; k++) { u32 c = vout[k] & 0xF0000000u, at = vout[k] & 0x0FFFFFFFu; cb[at] = b_word(c ? c >> 28 : 0x1, at, cn); }
            E(0xE8BD000E);                                   // out: ldmfd sp!, {r1-r3}
            E(b_word(0xE, cn, kgen));                        // b generic
            for (int k = 0; k < nv; k++) { u32 c = bv[k] >> 28, at = bv[k] & 0x0FFFFFFFu; cb[at] = b_word(c ? c : 0x1, at, kgen); }
            cb[nlit_sink] |= (cn - (u32)nlit_sink - 2) * 4; E((u32)(uintptr_t)&xl_sink);
#ifdef ODSI_DEV
            cb[nlit_cnt] |= (cn - (u32)nlit_cnt - 2) * 4; E((u32)(uintptr_t)&xl_vcf_n);
#endif
        }
    }
#endif
    {   // v121: video range helpers (after the fixed routines: their places stay)
        for (int l = 0; l < 2; l++) {
            vr_help[l] = 0;
            if (vr_lit[l]) { *vr_lit[l] = vr_miss[l]; DC_FlushRange(vr_lit[l], 4); }
            if (gba_xlnovid || (gba_xlnovrng & (l ? 1u : 2u)) || !vr_lit[l]) continue;
            u32 at = cn;
            emit_vrhelp(l != 0);
            if (ovf) break;
            vr_help[l] = (u32)(uintptr_t)(cb + at);
            *vr_lit[l] = vr_help[l];
            DC_FlushRange(vr_lit[l], 4);
            IC_InvalidateRange(vr_lit[l], 4);
        }
    }
    e_cap = cap;                                             // v121: after all fixed code (v120-v121 put the VCOUNT
                                                             // block and the video helpers past the per-block cap)
    aused = cn;
    ring_lo = aused;
    evict_pos = RING_END;
    DC_FlushRange(arena, aused * 4);
    IC_InvalidateRange(arena, aused * 4);
    jita_stats.flushes++;
}

// Link an exit slot to block b (once per slot: NWRAM, out of the ITCM).
#define LENT_SEQ 6                      // v124: words of the due check at the start of every linked entry
GBA_NWS(xl_link) __attribute__((noinline)) static void xl_link(ablock_t *b, u32 pc, u32 t, u32 *link_slot, u32 *link_pcw, bool link_arm, bool seq)
{
    const u32 *lent = b->lent + (seq ? LENT_SEQ : 0);  // v124: a sequential exit skips the due check
    if (link_arm) {                                         // v61: ARM slot -> ARM block (not the MP2K mixer head)
        if (!t && !b->fixed && pc != m4a_o && pc != m4a_o + 8) {
            bool fresh = *link_slot == (u32)(uintptr_t)atx_exit;
            *link_slot = (u32)(uintptr_t)lent;
            if (fresh) slot_list[nslots++] = (u32 *)((uintptr_t)link_slot | 1);
        }
    } else if (!link_pcw || t) {                            // dynamic slot: Thumb targets only
        bool fresh = *link_slot == (u32)(uintptr_t)tx_exit;   // not in the list yet
        *link_slot = (u32)(uintptr_t)lent;
        if (link_pcw) { *link_pcw = pc; dtab_put(pc, b->lent); }   // dynamic: the site's cache and the shared table
        if (fresh) slot_list[nslots++] = link_slot;
    }
}

// v68: a block left with CPSR changed (next pc tagged with bit 0; it set brk):
// the new state, and true when an IRQ can be taken now (the chain stops; the
// interpreter's outer loop takes it, as after an interpreted CPSR write).
GBA_NWS(xl_cpsr_changed) __attribute__((noinline)) static bool xl_cpsr_changed(gba_t *g, u32 *t)
{
    g->brk = 1;                                             // as the interpreter's BX / MSR: leave its inner loop
    *t = (g->cpsr >> 5) & 1;
    return !(g->cpsr & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
}

typedef u32 (*ablock_fn)(gba_t *g);
typedef u32 (*tentry_fn)(gba_t *g, u32 *code);
static u32 exit_pc[16], exit_n[16];
static u8 xl_epoch;
static void stubs_rebuild(gba_t *g);
#ifdef ODSI_DEV
u32 gba_xlverify;                       // XLVERIFY: re-run every native block in the interpreter, compare
u32 gba_xldump;                         // XLDUMP key: log the native code of that block (first translation)
u32 gba_verify_steps(gba_t *g, u32 pc, bool thumb, u32 n, u32 *end_pc);
static u32 xv_bad;
// DEV: why a hook did not run native code, per key (small open table).
#define XW_N 512
static struct { u32 key, decl, none, bad; u8 why; } xw[XW_N];
static inline __attribute__((always_inline)) void xw_note(u32 key, int kind)
{
    u32 h = (key * 2654435761u) >> 23;
    for (u32 k = 0; k < 8; k++) {
        u32 i = (h + k) & (XW_N - 1);
        if (xw[i].key == key || !xw[i].key) {
            xw[i].key = key;
            if (kind == 0) xw[i].decl++; else if (kind == 1) xw[i].none++; else { xw[i].bad++; xw[i].why = (u8)(kind - 2); }
            return;
        }
    }
}
// DEV: chain ends at "no block", by key and reason (0 new/counting, 1 bad, 2 set full).
static struct { u32 key, n; u8 why; } nbw[4096];
static u32 nb_calls;
static void nb_note(u32 key, u8 why)
{
    nb_calls++;
    u32 h = (key * 2654435761u) >> 20;
    for (u32 k = 0; k < 16; k++) {
        u32 i = (h + k) & 4095;
        if (nbw[i].key == key || !nbw[i].key) { nbw[i].key = key; nbw[i].n++; nbw[i].why = why; return; }
    }
}
// DEV: which blocks are translated again because their source changed.
static struct { u32 key, n, words; } rtw[256];
static void rt_note(u32 key, u32 nw)
{
    u32 h = (key * 2654435761u) >> 24;
    for (u32 k = 0; k < 8; k++) {
        u32 i = (h + k) & 255;
        if (rtw[i].key == key || !rtw[i].key) { rtw[i].key = key; rtw[i].n++; rtw[i].words = nw; return; }
    }
}
static bool jr_on;                                                // DEV: batch window counters own nbw / xw (jita_rates)
void jita_why_log(void)
{
    if (jr_on) return;
    for (int t = 0; t < 10; t++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < 256; i++) if (rtw[i].n > best) { best = rtw[i].n; bi = i; }
        if (!best) break;
        TRAPLOG("XL_RETRANS", "key=%08lx n=%lu src_words=%lu", (unsigned long)rtw[bi].key, (unsigned long)rtw[bi].n, (unsigned long)rtw[bi].words);
        rtw[bi].n = 0;
    }
    memset(rtw, 0, sizeof(rtw));
    for (int t2 = 0; t2 < 12; t2++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < 4096; i++) if (nbw[i].n > best) { best = nbw[i].n; bi = i; }
        if (!best) break;
        TRAPLOG("XL_NOBLOCK", "key=%08lx n=%lu why=%u", (unsigned long)nbw[bi].key, (unsigned long)nbw[bi].n, nbw[bi].why);
        nbw[bi].n = 0;
    }
    memset(nbw, 0, sizeof(nbw));
    for (int t = 0; t < 30; t++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < XW_N; i++) { u32 v = xw[i].decl + xw[i].none + xw[i].bad; if (v > best) { best = v; bi = i; } }
        if (!best) break;
        TRAPLOG("XL_WHY", "key=%08lx why=%u declined=%lu no_block=%lu bad=%lu", (unsigned long)xw[bi].key, xw[bi].why,
                (unsigned long)xw[bi].decl, (unsigned long)xw[bi].none, (unsigned long)xw[bi].bad);
        xw[bi].decl = xw[bi].none = xw[bi].bad = 0;
    }
    memset(xw, 0, sizeof(xw));
}
#define XVJ_N 4096
static u32 xvj_buf[3 * XVJ_N], xvj_fin[XVJ_N];
static u32 xv_rd(u32 a, u32 w) { return w == 4 ? *(u32 *)a : w == 2 ? *(u16 *)a : *(u8 *)a; }
static void xv_wr(u32 a, u32 w, u32 v) { if (w == 4) *(u32 *)a = v; else if (w == 2) *(u16 *)a = (u16)v; else *(u8 *)a = (u8)v; }
#endif                             // g->t_epoch the translations were made for

static inline u32 hslot(u32 key) { return ((key >> 1) ^ (key >> 13)) & ((1u << A_HASH_BITS) - 1); }
// 2-way sets (adjacent entries). Way 0 = most recently used. Measured on
// Lazarus with the direct-mapped table: 34,713 translated blocks lost to
// collisions (mostly chain lookups of pcs that were only being counted)
// against 8,210 lost to ring eviction.
static inline __attribute__((always_inline)) ablock_t *aset(u32 key) { return &atab[(((key >> 1) ^ (key >> 12)) << 1) & ((1u << A_HASH_BITS) - 2)]; }
static inline __attribute__((always_inline)) ablock_t *afind(u32 key)
{
    ablock_t *b = aset(key);
    return b[0].key == key ? &b[0] : b[1].key == key ? &b[1] : NULL;
}

static void slots_evict(const u32 *lo, const u32 *hi)
{
    if (xg) gba_bus_fix(xg);                                 // v109: before the code of a pending bus_site goes
    for (u32 i = 0; i < 256; i++) {                                 // shared dynamic-exit table: entries into the range go
        const u32 *t = (const u32 *)(uintptr_t)dtab[2 * i + 1];
        if (t >= lo && t < hi) { dtab[2 * i] = 1; dtab[2 * i + 1] = 0; }
        const u32 *ta = (const u32 *)(uintptr_t)dtab_a[2 * i + 1];
        if (ta >= lo && ta < hi) { dtab_a[2 * i] = 1; dtab_a[2 * i + 1] = 0; }
        if (!gba_xlnoxlink) {                                       // release: links off (compiled out)
            const u32 *tx = (const u32 *)(uintptr_t)dtab_x[2 * i + 1];
            if (tx >= lo && tx < hi) { dtab_x[2 * i] = 1; dtab_x[2 * i + 1] = 0; }
        }
    }
    u32 k = 0;
    for (u32 i = 0; i < nslots; i++) {
        bool arm = (uintptr_t)slot_list[i] & 1;                     // v61: an ARM slot (unlinked: atx_exit)
        u32 *sl = (u32 *)((uintptr_t)slot_list[i] & ~(uintptr_t)1);
        if (sl >= lo && sl < hi) continue;                          // the slot itself goes
        const u32 *t = (const u32 *)(uintptr_t)*sl;
        if (t >= lo && t < hi) { *sl = (u32)(uintptr_t)(arm ? atx_exit : tx_exit); continue; }   // its target goes: unlink
        slot_list[k++] = slot_list[i];
    }
    nslots = k;
}

// Room for one more block at aused: evict the oldest chunk(s) ahead.
static void ensure_room(void)
{
    while (evict_pos - aused < BLOCK_MAX_WORDS) {
        if (evict_pos >= RING_END) { aused = ring_lo; evict_pos = ring_lo; }   // wrap
        u32 lo = evict_pos, hi = lo + EVICT_CHUNK;
        if (hi > RING_END) hi = RING_END;
        const u32 *clo = arena + lo, *chi = arena + hi;
        // Every block that overlaps the chunk (a block that starts before it
        // and ends inside it would run overwritten code: DSi crash, 1q).
        for (u32 i = 0; i < (1u << A_HASH_BITS); i++) {
            const u32 *c = (atab[i].lent && atab[i].lent < atab[i].code) ? atab[i].lent : atab[i].code;   // block start (Thumb: linked entry first; ARM: it is at the end)
            if (atab[i].code && c < chi && c + atab[i].nwords > clo && c >= arena + ring_lo) {
                atab[i].code = NULL; atab[i].lent = NULL; atab[i].hits = 0; jita_stats.evicted++;
            }
        }
        for (u32 v = 0; v < XV_N; v++)                                // saved translations in the chunk go too
            if (xvar[v].code && xvar[v].code < chi && xvar[v].code + xvar[v].nwords > clo) { xvar[v].code = NULL; xvar[v].key = 0; }
        slots_evict(clo, chi);
        evict_pos = hi;
        jita_stats.flushes++;
    }
}

static u32 pend_key[256];                                        // chain-lookup counts for keys in full sets
static u8 pend_n[256];
// Main RAM (rare path; the ITCM is full in the plain build).
__attribute__((long_call, noinline)) static bool pend_hot(u32 key)
{
    if (gba_xlnopend) return false;
    u32 i = (key * 2654435761u) >> 24;
    if (pend_key[i] != key) { pend_key[i] = key; pend_n[i] = 0; }
    if (++pend_n[i] < XL_HOT) return false;
    pend_n[i] = 0;
    return true;
}
#ifdef ODSI_DEV
static u32 smc_full, smc_words, smc_nowg;                        // DEV: full source compares in get_block
static u32 n0k[64], n0c[64];                                     // DEV: keys of miss exits (GBA_XL_N0)
static void n0_note(u32 key) { u32 h = (key >> 1) & 63; if (n0k[h] != key && n0c[h] < 4) { n0k[h] = key; n0c[h] = 0; } if (n0k[h] == key) n0c[h]++; }
static u32 xe_n[10];                                             // DEV: xlate_enter calls, why the chain ended, runs (GBA_JITA_ENTER)
#ifdef ODSI_DEV
// v148u DEV: the last 32 native runs (start key, returned pc, CPSR after, xl_slot after, frame),
// logged when a run stops with an error (cross-state link crash hunt: links stay on, unlike TRACEW).
static struct { u32 key, npc, cpsr, slot, f, ht, ha; } xring[32];
static u32 xring_i;
void jita_ring_dump(void)
{
    for (u32 k = 0; k < 32; k++) {
        u32 i = (xring_i + k) & 31;
        TRAPLOG("XL_RING", "n=%lu f=%lu key=%08lx npc=%08lx cpsr=%08lx slot=%08lx hit_t=%08lx hit_a=%08lx", (unsigned long)k, (unsigned long)xring[i].f,
                (unsigned long)xring[i].key, (unsigned long)xring[i].npc, (unsigned long)xring[i].cpsr, (unsigned long)xring[i].slot,
                (unsigned long)xring[i].ht, (unsigned long)xring[i].ha);
    }
}
#endif
static u32 lk_n[6];
static u32 rk_n[8], rk_pc[32], rk_c[32];                         // DEV: run exits by kind (GBA_JITA_RUNK) and top exit pcs of slot-less runs                                              // DEV: slot exits: no target entry, list full, ARM dyn, dyn new, dyn retarget, static
#endif
// Translate a hot ring block again into the NWRAM tier (same code). Failure
// or no room: the ring copy stays (itcm = 2: no more tries). Links to and in
// the old copy are undone (they link again to the new one).
// Tier full: forget its blocks (they come back through the ring, and the hot
// ones move again), so a finished phase (title screen) does not hold it.
// As a ring eviction: links into and in it undone, flushes++ tells
// xlate_enter that a pending link slot may be gone. Veneers stay.
static void tier_reset(void)
{
    for (u32 i = 0; i < (1u << A_HASH_BITS); i++) {
        ablock_t *t = &atab[i];
        if (t->itcm == 1 && t->code) { t->code = NULL; t->lent = NULL; t->hits = 0; }
        t->itcm = 0;
    }
    slots_evict(tier_base, tier_base + tier_words);
    tier_used = TIER_FIRST;
    tier_resets++;
    jita_stats.flushes++;
}

__attribute__((long_call, noinline)) static void tier_move(gba_t *g, u32 key, ablock_t *b)
{
    if (tier_words - tier_used < BLOCK_MAX_WORDS) {
#ifdef ODSI_TNORESET
        b->itcm = 2; return;
#endif
        if (g->frames - tier_reset_frame < TIER_RESET_FRAMES && tier_resets) { b->itcm = 2; return; }
        tier_reset();
        tier_reset_frame = g->frames;
    }
    ablock_t old = *b;
    const u32 *olo = (old.lent && old.lent < old.code) ? old.lent : old.code;   // block start (ARM linked entry: at the end)
    xl_careful = (key & XL_CAREFUL) != 0;
    u8 ph = g->phase;
    g->phase = GBA_PH_TRANSL;
    bool ok = xtranslate(g, key & ~XL_CAREFUL, b, true);
    g->phase = ph;
    xl_careful = false;
    if (!ok || !b->code) { *b = old; b->itcm = 2; return; }
    if (old.careful) { b->careful = 1; b->lent = NULL; }   // never a link target
    b->mru = old.mru;                                        // set[0]: the way-use bit
    b->key = old.key;
    slots_evict(olo, olo + old.nwords);
    tier_moved++;
}
#ifdef ODSI_DEV
// DEV: the block whose code covers host address h (key, 0: none); *start = its first word.
u32 jita_block_at(u32 h, u32 *start)
{
    *start = 0;
    if (!atab) return 0;
    for (u32 i = 0; i < (1u << A_HASH_BITS); i++) {
        const ablock_t *b = &atab[i];
        if (!b->code) continue;
        u32 lo = (u32)(uintptr_t)((b->lent && b->lent < b->code) ? b->lent : b->code), hi = lo + 4u * b->nwords;
        if (h >= lo && h < hi) { *start = lo; return b->key; }
    }
    return 0;
}
#endif
// Every XL_SMC_FRAMES frames (gba_run.c on_frame): self-modifying-code counts
// and marks cleared; a marked block counts up to XL_HOT again, then is
// translated (and marked again if it still changes).
GBA_NWS(jita_smc_sweep) void jita_smc_sweep(gba_t *g)
{
    if (!jita_m4a_found && !gba_xlm4akeep && jita_m4a_on) {   // v47: no MP2K mixer loop in this run
        jita_m4a_on = 0;
        TRAPLOG("GBA_M4A_OFF", "frame=%lu", (unsigned long)g->frames);
    }
    if (!atab || !smc_marked) return;
    for (u32 i = 0; i < (1u << A_HASH_BITS); i++) {
        ablock_t *b = &atab[i];
        b->smc = 0;
        if (b->bad == 9) { b->bad = 0; b->hits = 0; g->xl_hot[xl_slot(b->key)] = 0; }
    }
    smc_marked = 0;
}

void jita_tier_log(void)
{
    if (gba_xltier) TRAPLOG("GBA_TIER", "on=%d used_words=%lu of=%lu moved=%lu resets=%lu veneers=%lu", tier_base != NULL,
                            (unsigned long)tier_used, (unsigned long)tier_words, (unsigned long)tier_moved, (unsigned long)tier_resets,
                            (unsigned long)tier_nven);
}
// The translation fields of an entry (not key, hits, bad, mru, smc).
static inline void xv_take(ablock_t *to, const ablock_t *from)
{
    to->code = from->code; to->src = from->src; to->nsrc = from->nsrc; to->maxc = from->maxc;
    to->store = from->store; to->itcm = from->itcm; to->fixed = from->fixed; to->pflive = from->pflive;
    to->careful = from->careful; to->lent = from->lent; to->nwords = from->nwords;
}
// Keep b's current translation (before it is replaced or dropped).
GBA_NWS(xv_save) __attribute__((noinline)) static void xv_save(const ablock_t *b)
{
    // v65: ARM RAM blocks with a linked entry too (v61-v64 refused them: every
    // patch of a self-modifying mixer was a new translation, then the
    // interpreter; DSi Unbound 44.2 -> 26.5). Their linked entry checks the
    // source pages first, and evictions unlink slots into any evicted code.
    if (!b->code || b->itcm || (b->lent && b->lent < b->code) || !b->nsrc || gba_xlnovar) return;
    u32 s = XV_N;
    for (u32 v = 0; v < XV_N; v++) if (!xvar[v].code) { s = v; break; }
    if (s == XV_N) { s = xvar_rr; xvar_rr = (xvar_rr + 1) & (XV_N - 1); }
    xvar[s].key = b->key; xv_take(&xvar[s], b);
    xvar_saves++;
}
// v142: source compare with the immediates masked that THIS copy masked
// (its mask follows the page generations): a copy made before a word was
// marked has that immediate as a constant in its code, so it must compare whole.
static u32 vimm_cmp(const u32 *src, const u32 *cp, u32 nw)
{
    const u32 *m = cp + nw + 3;
    u32 d = 0;
    for (u32 i = 0; i < nw; i++) d |= (vbit(m, i) ? src[i] & ~0xFFFu : src[i]) ^ cp[i];
    return d;
}
// A saved translation of b->key made from the current source: swapped with
// b's (b then holds it). src: the current source (word aligned).
GBA_NWS(xv_find) __attribute__((noinline)) static bool xv_find(ablock_t *b, const u32 *src)
{
    if (gba_xlnovar) return false;
    u32 key = b->key;
    for (u32 v = 0; v < XV_N; v++) {
        ablock_t *x = &xvar[v];
        if (x->key != key || !x->code) continue;
        u32 nw = (x->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, d = 0;
        for (u32 i = 0; i < nw; i++) d |= src[i] ^ x->src[i];
        if (d) continue;
        ablock_t tmp = *b;
        xv_take(b, x);
        if (tmp.code && !tmp.itcm && !(tmp.lent && tmp.lent < tmp.code)) xv_take(x, &tmp); else { x->key = 0; x->code = NULL; }
        xvar_hits++;
        return true;
    }
    return false;
}

// get_block found b's source changed (src: the current source, word
// aligned). 1: b now holds a saved translation of this source (page
// generations refreshed); -1: self-modifying code (Unbound's mixer patches
// its own loop for each channel: 49 translations per frame, ~1 ms each):
// after XL_SMC_MAX new translations in a sweep period the interpreter runs
// it (RAM and ARM blocks are no link targets: always entered through
// get_block); 0: translate again (the old translation is saved).
GBA_NWS(xv_miss) __attribute__((noinline)) static int xv_miss(ablock_t *b, const u32 *src, u32 pc0, u32 p0)
{
    u32 key = b->key;
    u32 nwa = (b->nsrc + 3) / 4;                                 // (ARM)
    bool vm = !(key & 1) && b->src && (b->src[nwa + 3] | b->src[nwa + 4]);
    if ((vm && !vimm_cmp(src, b->src, nwa)) || xv_find(b, src)) {   // v142: equal but for this copy's masked immediates
        u32 nw2 = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, np2 = rpage(pc0 + b->nsrc - 1) - p0 + 1;
        if (rm_ok && !gba_xlnowg && np2 <= 3) for (u32 k = 0; k < np2; k++) b->src[nw2 + k] = rpage_gen(p0 + k);
        return 1;
    }
    if (b->smc + 1 >= XL_SMC_MAX && !(key & 1) && !gba_xlnovimm && b->src && (key >> 24) >= 2 && (key >> 24) <= 3) {
        // v142: only patched immediates changed: mark them, translate again (once).
        // Only when the saved variants fail (else: the interpreter): a few
        // values (FE6) run faster as variants with constant immediates.
        u32 nw = nwa, m[2], add = 0, other = 0;
        const u32 *bm = b->src + nw + 3;                         // masked in this copy
        ximm_get(key & ~XL_CAREFUL, m);
        m[0] |= bm[0]; m[1] |= bm[1];
        for (u32 i = 0; i < nw; i++) {
            u32 old = b->src[i], now = vbit(bm, i) ? src[i] & ~0xFFFu : src[i];
            if (old == now) continue;
            if (i < 64 && ((old ^ src[i]) & ~0xFFFu) == 0 && vimm_ok(src[i])) { m[i >> 5] |= 1u << (i & 31); add++; }
            else other++;
        }
        if (add && !other) {
#ifdef ODSI_DEV
            TRAPLOG("XL_VIMM", "key=%08lx m=%08lx%08lx nw=%lu smc=%u", (unsigned long)key, (unsigned long)m[1], (unsigned long)m[0], (unsigned long)nw, b->smc);
#endif
            ximm_put(key & ~XL_CAREFUL, m); jita_stats.retrans++; return 0;
        }
    }
    jita_stats.retrans++;                                        // code changed: translate again
    xv_save(b);
    if (++b->smc >= XL_SMC_MAX && !gba_xlsmcnative) {
        b->bad = 9; b->code = NULL; b->lent = NULL; smc_marked++;
        return -1;
    }
    return 0;
}

// v92: generations of the first two pages of a RAM key (a refusal is valid for them).
static u16 bad_gen(u32 key)
{
    u32 p = rpage(key & ~3u), q = p + 1 < GBA_RPAGES ? p + 1 : p;
    return (u16)(rpage_gen(p) + rpage_gen(q));
}

GBA_NWS(samp_promote) __attribute__((noinline)) static void samp_promote(gba_t *g)
{
    u32 w = jita_samp_w;
    if (w - jita_samp_r > 8) jita_samp_r = w - 8;
    while (jita_samp_r != w) {
        u32 off = jita_samp[jita_samp_r++ & 7] - (u32)(uintptr_t)arena;
        if (off >= A_ARENA_WORDS * 4) continue;
        for (u32 k = 0; k < 4 && k <= (off >> 8); k++) {
            u32 i = amap[(off >> 8) - k];
            if (!i) continue;
            ablock_t *b = &atab[i - 1];
            if (!b->code || b->itcm) continue;
            const u32 *lo = (b->lent && b->lent < b->code) ? b->lent : b->code;
            u32 a = (u32)(uintptr_t)lo - (u32)(uintptr_t)arena;
            if (off < a || off >= a + 4u * b->nwords) continue;
            if (!b->smc && b->hits < TIER_HITS && (b->hits += SAMP_W) >= TIER_HITS) tier_move(g, b->key, b);
            break;
        }
    }
}
// Block for key (pc | thumb), translated when hot; NULL if none can run.
__attribute__((section(".itcm.text.jita"), target("arm"), noinline))
static ablock_t *get_block(gba_t *g, u32 key, bool hot)
{
    if (SAMP_ON && gba_xltier && tier_base && jita_samp_w != jita_samp_r) samp_promote(g);
    ablock_t *set = aset(key), *b;
    // 2-way set; set[0].mru = way used last (no entry copies: the table is
    // far larger than the D-cache, a swap cost two 44-byte moves).
    if (set[0].key == key) { b = &set[0]; set[0].mru = 0; }
    else if (set[1].key == key) { b = &set[1]; set[0].mru = 1; }
    else {
        // New key. A key that is only counted (not hot) never displaces a
        // translated block; a hot key displaces the least recently used way.
        if (set[0].code && set[1].code && !hot) {
            // A chain lookup (not hot by itself): counted in a small side
            // table; at XL_HOT it may displace the LRU way like a hot key
            // (Lazarus 080045f9: 26.8 k chain ends at "no block" before).
            if (gba_xlnopend || !pend_hot(key)) return NULL;
        }
        u32 w;
        if (!set[0].code) w = 0;
        else if (!set[1].code) w = 1;
        else w = set[0].mru ? 0 : 1;                             // LRU way
#ifdef ODSI_DEV
        if (set[w].code) jita_stats.coll++;                      // translated block lost to a collision
#endif
        b = &set[w];
        memset(b, 0, sizeof(*b));
        set[0].mru = (u8)w;                                      // the new key is the most recent
        b->key = key; b->code = NULL; b->hits = 0; b->bad = 0;
#ifdef ODSI_DEV
        b->runs = 0; b->insns = 0; b->natc = 0;
#endif
    }
    bool retry = false;
    if (!b->code) {
        // v92: a refusal of RAM code expires when its pages were written
        // since (code overlays: Golden Sun swaps IWRAM routines; 0300285c
        // stayed "bad" from an earlier overlay, 38 chain ends per frame).
        if (b->bad && b->bad != 9 && rm_ok && !gba_xlbadkeep && ((key >> 24) == 2 || (key >> 24) == 3) &&
            b->smc < 8 && bad_gen(key) != b->nwords) {           // at most 8 retries per key (data in the same page)
            b->bad = 0; b->hits = 0; b->smc++; retry = true;
            g->xl_hot[xl_slot(key)] = 0;
        }
        if (b->bad || (!hot && ++b->hits < XL_HOT)) return NULL;
    } else {
        if (gba_xltier && tier_base && !b->itcm && !b->smc && ++b->hits >= TIER_HITS) tier_move(g, key, b);
        if (!b->nsrc) return b;                                  // ROM: never changes
#ifdef ODSI_DEV
        jita_stats.checks++;
#endif
        u32 maxb, pc0 = key & ~(1u | XL_CAREFUL);
        u32 nw = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, d = 0;
        u32 *gw = b->src + nw, p0 = rpage(pc0), np = rpage(pc0 + b->nsrc - 1) - p0 + 1;
        bool wg = rm_ok && !gba_xlnowg && np <= 3, same = wg;
        if (wg)
            for (u32 k = 0; k < np; k++) if (rpage_gen(p0 + k) != gw[k]) same = false;
        if (same && !gba_xlwgcheck) return b;                    // no page written since: unchanged
#ifdef ODSI_DEV
        smc_full++; smc_words += nw; if (!wg) smc_nowg++;        // full source compare (cost: nw words, both copies)
#endif
        const u32 *src = (const u32 *)((uintptr_t)src_ptr(g, pc0, &maxb) & ~(uintptr_t)3);
        const u32 *cp = b->src;
        u32 i = 0;
        for (; i + 4 <= nw; i += 4)                              // 4 words per step (ldm pairs)
            d |= (src[i] ^ cp[i]) | (src[i + 1] ^ cp[i + 1]) | (src[i + 2] ^ cp[i + 2]) | (src[i + 3] ^ cp[i + 3]);
        for (; i < nw; i++) d |= src[i] ^ cp[i];
#ifdef ODSI_DEV
        if (same && d) xl_wg_bad++;                              // XLWGCHECK: a write path without a mark
#endif
        if (!d) {
            if (wg) for (u32 k = 0; k < np; k++) gw[k] = rpgen[p0 + k];   // checked now: current generations
            return b;
        }
        int m = xv_miss(b, src, pc0, p0);                        // source changed (NWRAM: rare path)
        if (m > 0) return b;                                     // a saved translation of this source
        if (m < 0) return NULL;                                  // keeps changing: the interpreter
#ifdef ODSI_DEV
        rt_note(key, nw);
#endif
    }
#ifdef ODSI_DEV
    u32 t0 = cpuGetTiming();
#endif
    ensure_room();
    g->phase = GBA_PH_TRANSL;
    xl_careful = (key & XL_CAREFUL) != 0;
    bool ok = xtranslate(g, key & ~XL_CAREFUL, b, false);
    g->phase = GBA_PH_XL;
#ifdef ODSI_DEV
    u32 cold = cpuGetTiming() - t0;
    jita_stats.xl_us += cold / (BUS_CLOCK / 1000000);
#endif
    if (!ok && retry) {
        // A retried refusal that still fails: refused again, no arena reset
        // (a reset clears smc, the retry cap, and flushes every block).
        b->bad = 1; b->code = NULL;
    } else if (!ok && ovf_cap) {
        // v123: too big even halved (caps, literal reach): a reset cannot help.
        b->bad = 1; b->code = NULL;
    } else if (!ok) {
        arena_reset();
        b = aset(key);
        b->key = key; b->hits = XL_HOT;
        if (!xtranslate(g, key & ~XL_CAREFUL, b, false)) { b->bad = 1; b->code = NULL; }
    }
    xl_careful = false;
    if (retry && b->code) b->smc = 0;                            // smc counts real code changes only
    if (b->code && (key & XL_CAREFUL)) { b->careful = 1; b->lent = NULL; }   // never a link target
    if (!b->code && b->bad && b->bad != 9 && rm_ok && ((key >> 24) == 2 || (key >> 24) == 3))
        b->nwords = bad_gen(key);                                // v92: the page generations of this refusal
    return b->code ? b : NULL;
}

// After a dynamic exit that missed its table (cold: once per new target).
// v100: ARM target (atx_dyn; v146b: also a Thumb BX to ARM) -> dtab_a;
// v146b: ARM BX to Thumb -> dtab.
__attribute__((noinline, cold)) static void xl_dyn_fill(gba_t *g, u32 pc, u32 t, ablock_t *b, u32 dyn)
{
    if (!b->lent || g->on_trace || gba_xlnolink) return;
#ifdef ODSI_DEV
    if (gba_xlverify) return;
#endif
    if (dyn == 2 && !t && !b->fixed && pc != m4a_o && pc != m4a_o + 8) dtab_a_put(pc, b->lent);
    else if (dyn == 4 && t && !gba_xlnoxlink && !gba_xlnofill4) dtab_x_put(pc, b->lent);   // v148u: own table
}

// Called by the interpreter after a taken branch (key = pc | 1 in Thumb).
// Runs blocks back to back while each one fits the remaining budget.
// Returns the next pc; *n = instructions run natively, *x = extra cycles.
// The sound mixer loop (gba_m4a.c): run natively while a whole pass fits.
// false: not that loop, or too close to the next event (then the translated
// block: it stops exactly at the event). Main RAM (ITCM is full).
#ifdef ODSI_DEV
extern u32 gba_m4a_verify, gba_m4a_c;
#endif
__attribute__((optimize("Os"))) GBA_M4AFAST static bool m4a_try(gba_t *g, u32 *pc, u32 key, int chain, u32 *tn, u32 *tx, u32 avail, u32 left)
{
    u32 used = *tn + *tx;
    if (avail <= used + 1 || left <= *tn + 1) return false;
    int at = m4a_head(g, *pc);
    if (!at) return false;
    jita_m4a_found = 1;
#ifdef ODSI_DEV
    if (gba_xlverify) return false;
#endif
    u32 hn, hx, npc;
#ifdef ODSI_DEV
    if (gba_m4aold || gba_m4a_verify || gba_m4a_c) npc = gba_m4a_run_at(g, *pc, at, avail - used, left - *tn, &hn, &hx);
    else
#endif
    npc = gba_m4a_fast(g, *pc, at, avail - used, left - *tn, &hn, &hx);
    if (!hn) return false;
    if (chain == 0) g->xl_hot[xl_slot(key)] = (u8)(xl_tag(key) << 4 | XL_RUN);
    *tn += hn;
    *tx += hx;
#ifdef ODSI_DEV
    jita_stats.m4a += hn;
#endif
    *pc = npc;
    return true;
}

__attribute__((section(".itcm.text.jita"), target("arm"), noinline))
static u32 xlate_enter(gba_t *g, u32 key, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    u32 tn = 0, tx = 0, t = key & 1, pc = key & ~1u;
    u8 ph_in = g->phase;
    if (__builtin_expect(g->t_epoch != xl_epoch, 0)) {          // WAITCNT changed: costs are in the code
        xl_epoch = g->t_epoch;
        stubs_rebuild(g);
        arena_reset();
    }
    g->phase = GBA_PH_XL;
#ifdef XL_PROF
    u32 ta = cpuGetTiming();
#endif
    u32 *link_slot = NULL, *link_pcw = NULL;
    bool link_arm = false;                                        // v61: link_slot is an ARM slot word
    bool link_seq = false;                                        // v124: link_slot is a sequential exit
    u32 dyn = 0;                                                  // v100: the last run left through atx_dyn (2: ARM target; v146b: or Thumb BX to ARM; 4: ARM BX to Thumb)
#ifdef ODSI_DEV
    xe_n[0]++;                                                    // calls
#define XE(k) xe_n[k]++
#define N0(k) n0_note(k)
#else
#define XE(k) ((void)0)
#define N0(k) ((void)0)
#endif
    int chain;
    for (chain = 0; chain < 64; chain++) {
        u32 r = pc >> 24;
        if (r < 2 || r == 4 || r > 0xD || (r >= 5 && r <= 7)) { XE(1); break; }
        if (__builtin_expect(gba_xlm4a && jita_m4a_on && r == 3 && !t, 0) && m4a_try(g, &pc, key, chain, &tn, &tx, avail, left)) {
            link_slot = NULL;
            continue;
        }
        u32 ev0 = jita_stats.flushes;
        ablock_t *b = get_block(g, pc | t, chain == 0);
        if (jita_stats.flushes != ev0) link_slot = NULL;           // code was evicted: the slot may be gone
#ifdef ODSI_DEV
        if (!b) { ablock_t *e = afind(pc | t); xw_note(pc | t, (e && e->bad) ? 2 + e->bad : 1); }
#endif
        if (chain == 0) {                                        // filter state for the hook
            u8 *c = &g->xl_hot[xl_slot(key)];
            u32 tg = xl_tag(key) << 4;
            if (b) *c = (u8)(tg | XL_RUN);
            else {
                ablock_t *e = afind(key);
                *c = (u8)(tg | ((e && e->bad) ? XL_NEVER : 1));   // 1: count again (page not loaded)
            }
        }
        if (!b) {
#ifdef ODSI_DEV
            { ablock_t *s = aset(pc | t), *e = afind(pc | t); nb_note(pc | t, e ? e->bad : (s[0].code && s[1].code ? 100 : 0)); }
#endif
            XE(2); break;
        }
        u32 used = tn + tx;
        // M3: events are processed only after taken branches. After a taken
        // exit with the event due: stop (the caller processes it: xl_due);
        // after a sequential exit: go on (its first taken branch checks).
        if (left < tn + 2) { XE(3); break; }
        if (chain && !g->xl_seq && used >= avail) { XE(3); break; }
        s32 slim = (s32)avail - (s32)used - 1;
        if ((s32)(left - tn - 1) < slim) slim = (s32)(left - tn - 1);
        if (slim > (s32)CAP) slim = (s32)CAP;
        if (slim < -16384) slim = -16384;
        u32 lim = (u32)slim;
        if (0) {
            // Too close to the next event for the first segment: the same
            // code with a budget check before every instruction, which stops
            // exactly where the interpreter would (instead of interpreting
            // up to the event).
            u32 ev1 = jita_stats.flushes;
            ablock_t *c = get_block(g, (pc | t) | XL_CAREFUL, false);
            if (jita_stats.flushes != ev1) link_slot = NULL;    // code was evicted
            if (c && c->maxc <= lim) { b = c; link_slot = NULL; jita_stats.careful++; }
            else if (!b->code || b->key != (pc | t)) {             // b itself was evicted or replaced by that lookup
                jita_stats.declined++;
                XE(4);
                break;
            }
        }
        if (0) {                                                 // M3: no worst-case refusal
            jita_stats.declined++;
            XE(4);
#ifdef ODSI_DEV
            xw_note(pc | t, 0);
#endif
#ifdef ODSI_DEV
            jita_stats.decl_cyc += lim;                          // cycles the interpreter runs instead (to the event)
            if (chain == 0) jita_stats.decl0++;
#endif
            break;
        }
        g->jit_dyn_lim = lim << 16;                         // M3: due checks (lim - used < 0: due); lim may be < 0
        g->xl_seq = 0;
        u32 npc;
#ifdef XL_PROF
        u32 tb = cpuGetTiming();
#endif
#ifdef ODSI_DEV
        if (link_slot) {                                         // why a slot exit is not linked (GBA_JITA_LINK)
            if (!b->lent) lk_n[0]++;
            else if (nslots >= XL_SLOTS) lk_n[1]++;
            else if (link_pcw && !t) lk_n[2]++;
            else if (link_pcw) { if (*link_slot == (u32)(uintptr_t)tx_exit) lk_n[3]++; else lk_n[4]++; }   // dynamic: new / retarget
            else lk_n[5]++;                                       // static slot linked
        }
#endif
        if (link_slot && b->lent && !g->on_trace && nslots < XL_SLOTS && !gba_xlnolink
#ifdef ODSI_DEV
            && !gba_xlverify
#endif
           ) {                                                       // link the previous exit to this block
            // v126: an exit of a tier block links only to a tier block (or one
            // that cannot move). Hit counts come only from dispatcher entries:
            // a linked arena successor never reached TIER_HITS and stayed in
            // main RAM (DSi THPS3 with v124 sequential links: 35.1 -> 29.8 fps).
            // Until the target moves, this exit goes through the dispatcher.
#ifndef ODSI_RNOTDEF
            if (gba_xltier && tier_base && !b->itcm && !b->smc &&
#ifdef ODSI_TDEFSEQ
                link_seq &&
#endif
                (u32)((const u32 *)link_slot - tier_base) < tier_words) { }
            else
#endif
            xl_link(b, pc, t, link_slot, link_pcw, link_arm, link_seq);
        }
        if (__builtin_expect(dyn, 0)) xl_dyn_fill(g, pc, t, b, dyn);   // v100 / v146b: dtab_a / dtab (cold)
        dyn = 0;
        link_slot = NULL; link_pcw = NULL; link_arm = false; link_seq = false;
        g->xl_slot = 0;
        g->phase = GBA_PH_NATIVE;
        g->pf_live = b->pflive;
        g->xl_lo = pc & ~3u; g->xl_hi = b->nsrc ? pc + b->nsrc : pc;     // RAM block: its source range (ROM: empty)
        if (g->on_trace) g->on_trace(g->ctx, 5, pc | t, (u32)(g->cycles + g->ins_pending + tn + tx), 0);   // start cycle
#ifdef ODSI_DEV
        u32 xv_r[16], xv_nzcv = g->nzcv, xv_cpsr = g->cpsr; u8 xv_pfc = g->pf_c, xv_ns = g->t_nseq;
        if (gba_xlverify && g->frames >= gba_xlverify) {
            memcpy(xv_r, g->r, sizeof(xv_r));
            g->xvj_ptr = (u32)(uintptr_t)xvj_buf;
            g->xvj_end = (u32)(uintptr_t)(xvj_buf + 3 * XVJ_N - 3);
        }
#endif
        g->xl_used = tn + tx;
        if (b->fixed) {
            tentry_fn te = (tentry_fn)(uintptr_t)tx_entry;
            asm volatile("" : "+r"(te));                         // indirect call (ARM)
            npc = te(g, b->code);
        } else {
            ablock_fn f = (ablock_fn)(uintptr_t)b->code;
            asm volatile("" : "+r"(f));
            npc = f(g);
        }
        g->phase = GBA_PH_XL;
#ifdef ODSI_DEV
        { u32 i = xring_i++ & 31; xring[i].key = pc | t; xring[i].npc = npc; xring[i].cpsr = g->cpsr; xring[i].slot = g->xl_slot; xring[i].f = g->frames; xring[i].ht = xl_hit_t; xring[i].ha = xl_hit_a; xl_hit_t = xl_hit_a = 0; }
#endif
#ifdef XL_PROF
        { u32 dt = cpuGetTiming() - tb; jita_stats.nat_t += dt; b->natc += dt; }
#endif
        bool cstop = false;
#ifdef ODSI_DEV
        u32 t_run = t;                                            // the state the block ran in (XLVERIFY replays it)
#endif
#ifdef ODSI_DEV
        u32 npc_tag = npc & 1;                                    // DEV run kind: CPSR changed
#endif
        if (!gba_xlnoxlink) t = (g->cpsr >> 5) & 1;               // v146b: a cross-state link inside the run (it set brk)
        if (__builtin_expect(npc & 1, 0)) { npc &= ~1u; cstop = xl_cpsr_changed(g, &t); }   // v68: state / mode switched
        if (g->xl_slot && g->xl_seq == 1 && !(npc & 1)) link_seq = true;   // v124: sequential exit through a slot
        if (g->xl_slot == 2 || g->xl_slot == 4) dyn = g->xl_slot;     // v100: atx_dyn (ARM target): fill dtab_a; v146b 4: ARM BX to Thumb: dtab
        else if (g->xl_slot & 1) {                                    // v61: an ARM slot word (tagged)
            link_slot = (u32 *)(uintptr_t)(g->xl_slot & ~1u);
            link_arm = true;
        } else if (g->xl_slot) {                                      // left through a link slot: its literal
            u32 ins = *(const u32 *)(uintptr_t)g->xl_slot;            // ldr pc, [pc, #off]
            if (ins & (1u << 23)) link_slot = (u32 *)(uintptr_t)(g->xl_slot + 8 + (ins & 0xFFF));
            else { link_slot = (u32 *)(uintptr_t)(g->xl_slot + 4); link_pcw = (u32 *)(uintptr_t)(g->xl_slot - 32); }   // exit_dyn
        }
        u32 v = g->jit_dyn_n, n = v & 0xFFFF;
#ifdef ODSI_DEV
        if (gba_xlverify && n && g->frames >= gba_xlverify) {
            u32 pr[16], p_nzcv = g->nzcv, p_cpsr = g->cpsr; u8 p_pfc = g->pf_c, p_ns = g->t_nseq;
            memcpy(pr, g->r, sizeof(pr));
            u64 c_cyc = g->cycles, c_ins = g->instructions; u32 c_tp = g->tick_pending, c_ip = g->ins_pending;
            u32 c_brk = g->brk, c_mw = g->mem_writes, c_ep = g->epoch, c_ne = g->next_event;
            // Undo the native stores (journal, reverse order), keep their final values.
            u32 *je = (u32 *)(uintptr_t)g->xvj_ptr, nj = je ? (u32)(je - xvj_buf) / 3 : 0;
            bool jfull = !je || nj >= XVJ_N - 1;
            g->xvj_ptr = 0;
            for (u32 k = 0; k < nj; k++) xvj_fin[k] = xv_rd(xvj_buf[3 * k], xvj_buf[3 * k + 2]);
            for (u32 k = nj; k-- > 0; ) xv_wr(xvj_buf[3 * k], xvj_buf[3 * k + 2], xvj_buf[3 * k + 1]);
            memcpy(g->r, xv_r, sizeof(xv_r)); g->nzcv = xv_nzcv; g->cpsr = xv_cpsr; g->pf_c = xv_pfc; g->t_nseq = xv_ns;
            u32 epc = 0;
            u32 cyc = gba_verify_steps(g, pc, t_run, n, &epc);
            int mbad = -1;
            for (u32 k = 0; k < nj && mbad < 0; k++)
                if (xv_rd(xvj_buf[3 * k], xvj_buf[3 * k + 2]) != xvj_fin[k]) mbad = (int)k;
            for (u32 k = 0; k < nj; k++) xv_wr(xvj_buf[3 * k], xvj_buf[3 * k + 2], xvj_fin[k]);   // native result back
            bool bad = cyc != n + (v >> 16) || epc != npc || g->pf_c != p_pfc;
            int rbad = -1;
            for (int k = 0; k < 15 && rbad < 0; k++) if (g->r[k] != pr[k]) rbad = k;
            if (rbad >= 0 || mbad >= 0) bad = true;
            if (jfull) bad = false;                                // journal overflow: cannot undo
            if (bad && mbad >= 0 && xv_bad < 40)
                TRAPLOG("XL_VMEM", "key=%08lx host_addr=%08lx native=%08lx interp=%08lx w=%lu", (unsigned long)(pc | t_run),
                        (unsigned long)xvj_buf[3 * mbad], (unsigned long)xvj_fin[mbad],
                        (unsigned long)xv_rd(xvj_buf[3 * mbad], xvj_buf[3 * mbad + 2]), (unsigned long)xvj_buf[3 * mbad + 2]);
            if ((pc | t_run) == gba_xldump && xv_bad < 400) {
                xv_bad++;
                TRAPLOG("XL_VK", "key=%08lx n=%lu native=%lu interp=%lu npc=%08lx ipc=%08lx store=%d", (unsigned long)(pc | t_run), (unsigned long)n,
                        (unsigned long)(n + (v >> 16)), (unsigned long)cyc, (unsigned long)npc, (unsigned long)epc, b->store);
            }
            if (bad && xv_bad++ < 40)
                TRAPLOG("XL_VERIFY", "key=%08lx n=%lu native_cyc=%lu interp_cyc=%lu npc=%08lx ipc=%08lx pfc=%u/%u reg=%d nat=%08lx int=%08lx store=%d chain=%d",
                        (unsigned long)(pc | t_run), (unsigned long)n, (unsigned long)(n + (v >> 16)), (unsigned long)cyc,
                        (unsigned long)npc, (unsigned long)epc, p_pfc, g->pf_c, rbad, (unsigned long)(rbad >= 0 ? pr[rbad] : 0), (unsigned long)(rbad >= 0 ? g->r[rbad] : 0), b->store, chain);
            memcpy(g->r, pr, sizeof(pr)); g->nzcv = p_nzcv; g->cpsr = p_cpsr; g->pf_c = p_pfc; g->t_nseq = p_ns;
            g->cycles = c_cyc; g->instructions = c_ins; g->tick_pending = c_tp; g->ins_pending = c_ip;
            g->brk = c_brk; g->mem_writes = c_mw; g->epoch = c_ep; g->next_event = c_ne;
        }
#endif
#ifdef ODSI_DEV
        xe_n[7]++;                                               // native runs
        if (g->xl_slot) xe_n[8]++;                               // left through a link slot (target not linked yet)
        {   // run exit kind: 0 none, 1 cpsr change, 2 ARM dyn, 3 ARM slot, 4 Thumb dyn slot, 5 Thumb static slot, 6 n=0, 7 miss (xl_seq 2)
            u32 s = g->xl_slot, k = (npc_tag || s == 4) ? 1 : s == 2 ? 2 : (s & 1) ? 3 : s ? (((*(const u32 *)(uintptr_t)s) & (1u << 23)) ? 5 : 4) : 0;
            if (!(g->jit_dyn_n & 0xFFFF)) k = 6; else if (g->xl_seq == 2) k = 7;
            rk_n[k]++;
            if (k == 0 || k == 7) {
                u32 key = (npc & ~1u) | t | (k == 7 ? 0x80000000u : 0), i, lo = 0;
                for (i = 0; i < 32 && rk_pc[i] != key; i++) if (rk_c[i] < rk_c[lo]) lo = i;
                if (i == 32) { i = lo; rk_pc[i] = key; rk_c[i] = 0; }
                rk_c[i]++;
            }
        }
#endif
        if (!n) { XE(5); N0(pc | t); break; }                    // first instruction missed
        tn += n; tx += v >> 16;
        if (g->on_trace) g->on_trace(g->ctx, 3, pc | t, n, v >> 16);
#ifdef ODSI_DEV
        if (tn > left - 1) {                                 // instruction limit overshoot: must never happen (M3: cycles may pass the event)
            static int shown;
            if (shown++ < 20)
                TRAPLOG("XL_OVERSHOOT", "key=%08lx n=%lu x=%lu run_cyc=%lu avail=%lu left=%lu maxc=%u lim_was=%lu chain=%d",
                        (unsigned long)(pc | t), (unsigned long)n, (unsigned long)(v >> 16), (unsigned long)(tn + tx),
                        (unsigned long)avail, (unsigned long)left, b->maxc, (unsigned long)(g->jit_dyn_lim >> 16), chain);
        }
#endif
        if (b->store) g->mem_writes++;
#ifdef XL_PROF
        jita_stats.runs++;
        b->runs++; b->insns += n;
#endif
        pc = npc;
        if (cstop) { XE(9); chain++; break; }                     // DEV xe_n[9]: chain ends at a CPSR change
        // v90: the block left at an instruction that missed (memory / I/O the
        // native path refused). A block entered there would miss again at
        // its first instruction (n = 0): go to the interpreter now.
#ifdef ODSI_DEV
        if (g->xl_seq == 2 && !gba_xlmissretry) { static int shown; if (xe_n[5] > 100000 && shown++ < 12) TRAPLOG("GBA_XL_MISSAT", "pc=%08lx r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx", (unsigned long)pc, (unsigned long)g->r[0], (unsigned long)g->r[1], (unsigned long)g->r[2], (unsigned long)g->r[3], (unsigned long)g->r[4]); }
#endif
        if (g->xl_seq == 2 && !gba_xlmissretry) { XE(5); N0(pc | 0x80000000u); chain++; break; }
    }
#ifdef ODSI_DEV
    if (chain == 64) xe_n[6]++;
#endif
#undef XE
#undef N0
#ifdef XL_PROF
    if (tn) {
        int k, lo = 0;                                           // exit pc histogram
        for (k = 0; k < 16 && exit_pc[k] != (pc | t); k++) if (exit_n[k] < exit_n[lo]) lo = k;
        if (k == 16) { k = lo; exit_pc[k] = pc | t; exit_n[k] = 0; }
        exit_n[k]++;
    }
    jita_stats.insns += tn;
    if (t) jita_stats.tinsns += tn;
    jita_stats.all_t += cpuGetTiming() - ta;
#endif
    // M3: the last exit was a taken branch with the event due: the caller
    // processes it now (as the interpreter does after a taken branch).
    if (tn && !g->xl_seq && tn + tx >= avail) g->xl_due = 1;
    *n_out = tn;
    *x_out = tx;
    g->phase = ph_in;
    return pc;
}

#ifdef ODSI_DEV
// DEV batch: dispatcher counters of one ROM's measure window (batchpcs.txt
// GBA_XLRATES; reset = 1 at the measure start, 0 prints them).
void jita_rates(void *fp, int reset)
{
    static u32 b0[5];
    u32 now[5] = { jita_stats.blocks, jita_stats.evicted, jita_stats.flushes, tier_moved, tier_resets };
    if (reset) {
        jr_on = true;
        memset(xe_n, 0, sizeof(xe_n)); memset(rk_n, 0, sizeof(rk_n)); memset(lk_n, 0, sizeof(lk_n));
        memset(nbw, 0, sizeof(nbw)); memset(xw, 0, sizeof(xw)); nb_calls = 0; memset(rk_pc, 0, sizeof(rk_pc)); memset(rk_c, 0, sizeof(rk_c));
        memcpy(b0, now, sizeof(b0));
        memset(iom, 0, sizeof(iom)); memset(iomh, 0, sizeof(iomh));   // v148v: I/O access counts of the window
        xio_ticks = xio_calls = 0; memset(xl_dmr, 0, sizeof(xl_dmr));
        return;
    }
    FILE *f = fp;
    fprintf(f, "GBA_XLIOTIME calls=%lu ticks=%lu\n", (unsigned long)xio_calls, (unsigned long)xio_ticks);
    fprintf(f, "GBA_XLDMAREF noen=%lu wason=%lu timing=%lu dest=%lu src=%lu count=%lu budget=%lu\n", (unsigned long)xl_dmr[0], (unsigned long)xl_dmr[1],
            (unsigned long)xl_dmr[2], (unsigned long)xl_dmr[3], (unsigned long)xl_dmr[4], (unsigned long)xl_dmr[5], (unsigned long)xl_dmr[6]);
    for (int pass = 0; pass < 2; pass++) {                        // v148v: top I/O addresses from native code (hits: gba_xl_io served; misses: left native)
        fprintf(f, pass ? "GBA_IOMISS" : "GBA_IOHIT");
        for (int k = 0; k < 12; k++) {
            int b = -1;
            for (int i = 0; i < 128; i++) { u32 n = pass ? iom[i].n : iomh[i].n; if (n && (b < 0 || n > (pass ? iom[b].n : iomh[b].n))) b = i; }
            if (b < 0) break;
            u32 key = pass ? iom[b].key : iomh[b].key, n = pass ? iom[b].n : iomh[b].n;
            fprintf(f, " %s%lu:%07lx:%lu", key >> 31 ? "st" : "ld", (unsigned long)((key >> 28) & 7), (unsigned long)(key & 0x0F0003FF), (unsigned long)n);
            if (pass) iom[b].n = 0; else iomh[b].n = 0;
        }
        fprintf(f, "\n");
    }
    fprintf(f, "GBA_XLRATES enter=%lu end_region=%lu end_noblock=%lu end_budget=%lu end_declined=%lu end_n0=%lu end_chain64=%lu runs=%lu slot_exits=%lu end_cpsr=%lu"
            " | rk_none=%lu rk_cpsr=%lu rk_arm_dyn=%lu rk_arm_slot=%lu rk_t_dyn=%lu rk_t_static=%lu rk_n0=%lu rk_miss=%lu"
            " | lk_no_lent=%lu lk_full=%lu lk_dyn_arm=%lu lk_dyn_new=%lu lk_dyn_retarget=%lu lk_static=%lu"
            " | blocks=%lu evicted=%lu flushes=%lu tier_moved=%lu tier_resets=%lu slots=%lu\n",
            (unsigned long)xe_n[0], (unsigned long)xe_n[1], (unsigned long)xe_n[2], (unsigned long)xe_n[3], (unsigned long)xe_n[4],
            (unsigned long)xe_n[5], (unsigned long)xe_n[6], (unsigned long)xe_n[7], (unsigned long)xe_n[8], (unsigned long)xe_n[9],
            (unsigned long)rk_n[0], (unsigned long)rk_n[1], (unsigned long)rk_n[2], (unsigned long)rk_n[3], (unsigned long)rk_n[4],
            (unsigned long)rk_n[5], (unsigned long)rk_n[6], (unsigned long)rk_n[7],
            (unsigned long)lk_n[0], (unsigned long)lk_n[1], (unsigned long)lk_n[2], (unsigned long)lk_n[3], (unsigned long)lk_n[4], (unsigned long)lk_n[5],
            (unsigned long)(now[0] - b0[0]), (unsigned long)(now[1] - b0[1]), (unsigned long)(now[2] - b0[2]), (unsigned long)(now[3] - b0[3]),
            (unsigned long)(now[4] - b0[4]), (unsigned long)nslots);
    {
        u32 nz = 0, nk = 0, xz = 0;
        for (u32 i = 0; i < 4096; i++) { if (nbw[i].n) nz++; if (nbw[i].key) nk++; }
        for (u32 i = 0; i < XW_N; i++) if (xw[i].key) xz++;
        fprintf(f, "GBA_XLNBDBG calls=%lu nz=%lu keys=%lu xw_keys=%lu nbw=%08lx\n", (unsigned long)nb_calls, (unsigned long)nz, (unsigned long)nk,
                (unsigned long)xz, (unsigned long)(uintptr_t)nbw);
        nb_calls = 0;
    }
    fprintf(f, "GBA_XLWHY");                                      // xw: key none bad why
    for (int t2 = 0; t2 < 8; t2++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < XW_N; i++) if (xw[i].none + xw[i].bad > best) { best = xw[i].none + xw[i].bad; bi = i; }
        if (!best) break;
        fprintf(f, " %08lx:%lu:%lu:%u", (unsigned long)xw[bi].key, (unsigned long)xw[bi].none, (unsigned long)xw[bi].bad, xw[bi].why);
        xw[bi].none = xw[bi].bad = 0;
    }
    fprintf(f, "\n");
    memset(xw, 0, sizeof(xw));
    fprintf(f, "GBA_XLNB");                                       // chain ends at "no block": key n why (0 new, 1 bad, 100 set full, else bad code)
    for (int t2 = 0; t2 < 8; t2++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < 4096; i++) if (nbw[i].n > best) { best = nbw[i].n; bi = i; }
        if (!best) break;
        fprintf(f, " %08lx:%lu:%u", (unsigned long)nbw[bi].key, (unsigned long)nbw[bi].n, nbw[bi].why);
        nbw[bi].n = 0;
    }
    fprintf(f, "\nGBA_XLRUNPC");                                  // slot-less / miss run exits: pc n (bit 31: miss)
    for (int t2 = 0; t2 < 8; t2++) {
        u32 best = 0, bi = 0;
        for (u32 i = 0; i < 32; i++) if (rk_c[i] > best) { best = rk_c[i]; bi = i; }
        if (!best) break;
        fprintf(f, " %08lx:%lu", (unsigned long)rk_pc[bi], (unsigned long)rk_c[bi]);
        rk_c[bi] = 0;
    }
    fprintf(f, "\n");
}
// Log the busiest blocks and the most frequent exit pcs (bit 0 = Thumb).
void jita_log(void)
{
    if (!atab) return;
    for (int k = 0; k < 8; k++) {
        ablock_t *best = NULL;
        for (u32 i = 0; i < (1u << A_HASH_BITS); i++)
            if (atab[i].code && atab[i].natc && (!best || atab[i].natc > best->natc)) best = &atab[i];
        if (!best) break;
        TRAPLOG("GBA_JITA_BLK", "key=%08lx natc_ms=%lu cyc_per_insn_x10=%lu runs=%lu insns=%lu", (unsigned long)best->key,
                (unsigned long)(best->natc / (BUS_CLOCK / 1000)), (unsigned long)(best->insns ? (u64)best->natc * 40 / best->insns : 0),
                (unsigned long)best->runs, (unsigned long)best->insns);
        best->natc = 0;
        continue;
        TRAPLOG("GBA_JITA_BLK", "key=%08lx maxc=%u runs=%lu insns=%lu",
                (unsigned long)best->key, best->maxc, (unsigned long)best->runs, (unsigned long)best->insns);
        best->insns = 0;
    }
    for (int k = 0; k < 8; k++) {
        int b = -1;
        for (int i = 0; i < 16; i++) if (exit_n[i] && (b < 0 || exit_n[i] > exit_n[b])) b = i;
        if (b < 0) break;
        TRAPLOG("GBA_JITA_EXIT", "key=%08lx n=%lu", (unsigned long)exit_pc[b], (unsigned long)exit_n[b]);
        exit_n[b] = 0;
    }
    TRAPLOG("GBA_JITA_IO", "hit=%lu miss=%lu vcount_fast=%lu", (unsigned long)jita_stats.io_hit, (unsigned long)jita_stats.io_miss, (unsigned long)xl_vcf_n);
    { extern u32 gba_dbg_breaks; TRAPLOG("GBA_BREAKS", "outer_passes=%lu io_hit_set_brk=%lu", (unsigned long)gba_dbg_breaks, (unsigned long)xl_io_brk); }
    { extern u32 gba_hle_ticks, gba_hle_calls, gba_hle_steps, gba_irq_count;
      TRAPLOG("GBA_IRQHLE", "irqs=%lu calls=%lu steps=%lu ticks=%lu", (unsigned long)gba_irq_count, (unsigned long)gba_hle_calls,
              (unsigned long)gba_hle_steps, (unsigned long)gba_hle_ticks); }
    { extern u32 gba_hle_sync, gba_hle_zero, gba_pass_cat[8], gba_interp_bios; u32 *c = gba_pass_cat;
      TRAPLOG("GBA_IRQPATH", "hle_sync=%lu hle_zero=%lu interp_bios=%lu pass18=%lu pass128=%lu passbios=%lu iw_arm=%lu iw_thumb=%lu rom_arm=%lu rom_thumb=%lu other=%lu",
              (unsigned long)gba_hle_sync, (unsigned long)gba_hle_zero, (unsigned long)gba_interp_bios, (unsigned long)c[0], (unsigned long)c[1],
              (unsigned long)c[2], (unsigned long)c[3], (unsigned long)c[4], (unsigned long)c[5], (unsigned long)c[6], (unsigned long)c[7]); }
    { extern u32 gba_pass_ticks[8]; u32 *t = gba_pass_ticks;
      TRAPLOG("GBA_PASSTIME", "p18=%lu p128=%lu p138=%lu iw_arm=%lu iw_thumb=%lu rom_arm=%lu rom_thumb=%lu other=%lu (ticks, incl. halt steps at the loop top)",
              (unsigned long)t[0], (unsigned long)t[1], (unsigned long)t[2], (unsigned long)t[3], (unsigned long)t[4], (unsigned long)t[5], (unsigned long)t[6], (unsigned long)t[7]); }
    { extern u32 gba_ptr[64][4], gba_ptr_n;
      for (u32 i = 0; i < gba_ptr_n; i++) TRAPLOG("GBA_PTR", "%02lu pc=%08lx cpsr=%08lx hle=%08lx jr=%08lx", (unsigned long)i, (unsigned long)gba_ptr[i][0],
              (unsigned long)gba_ptr[i][1], (unsigned long)gba_ptr[i][2], (unsigned long)gba_ptr[i][3]); }
    int sv[16], nsv = 0; u32 svn[16];
    for (int k = 0; k < 16; k++) {                    // top I/O misses (exits from native code)
        int b = -1;
        for (int i = 0; i < 128; i++) if (iom[i].n && (b < 0 || iom[i].n > iom[b].n)) b = i;
        if (b < 0) break;
        u32 key = iom[b].key;
        TRAPLOG("GBA_JITA_IOMISS", "%s%lu addr=%08lx n=%lu", key >> 31 ? "st" : "ld", (unsigned long)((key >> 28) & 7),
                (unsigned long)(key & 0x0F0003FF), (unsigned long)iom[b].n);
        sv[k] = b; svn[k] = iom[b].n; nsv = k + 1; iom[b].n = 0;
    }
    for (int k = 0; k < nsv; k++) iom[sv[k]].n = svn[k];   // v148v: keep the counts for the batch line
    nsv = 0;
    for (int k = 0; k < 16; k++) {                    // top I/O hits (served natively through gba_xl_io)
        int b = -1;
        for (int i = 0; i < 128; i++) if (iomh[i].n && (b < 0 || iomh[i].n > iomh[b].n)) b = i;
        if (b < 0) break;
        u32 key = iomh[b].key;
        TRAPLOG("GBA_JITA_IOHIT", "%s%lu addr=%08lx n=%lu", key >> 31 ? "st" : "ld", (unsigned long)((key >> 28) & 7),
                (unsigned long)(key & 0x0F0003FF), (unsigned long)iomh[b].n);
        sv[k] = b; svn[k] = iomh[b].n; nsv = k + 1; iomh[b].n = 0;
    }
    for (int k = 0; k < nsv; k++) iomh[sv[k]].n = svn[k];   // v148v: keep the counts for the batch line
    nsv = 0;
    TRAPLOG("GBA_JITA_M4A", "instructions_k=%lu", (unsigned long)(jita_stats.m4a / 1000));
    TRAPLOG("GBA_XL_SAVEGATE", "unknown=%lu due=%lu form=%lu near=%lu ok=%lu", (unsigned long)xl_sgw[0], (unsigned long)xl_sgw[1], (unsigned long)xl_sgw[2], (unsigned long)xl_sgw[3], (unsigned long)xl_sgw[4]);
    for (int i = 0; i < 64; i++) if (n0c[i] > 20000) TRAPLOG("GBA_XL_N0", "key=%08lx n=%lu (bit31: left at a miss)", (unsigned long)n0k[i], (unsigned long)n0c[i]);
    TRAPLOG("GBA_JITA_ENTER", "calls=%lu end_region=%lu end_noblock=%lu end_budget=%lu end_declined=%lu end_n0=%lu end_chain64=%lu runs=%lu slot_exits=%lu",
            (unsigned long)xe_n[0], (unsigned long)xe_n[1], (unsigned long)xe_n[2], (unsigned long)xe_n[3], (unsigned long)xe_n[4],
            (unsigned long)xe_n[5], (unsigned long)xe_n[6], (unsigned long)xe_n[7], (unsigned long)xe_n[8]);
    TRAPLOG("GBA_JITA_RUNK", "none=%lu cpsr=%lu arm_dyn=%lu arm_slot=%lu t_dyn=%lu t_static=%lu n0=%lu miss=%lu", (unsigned long)rk_n[0], (unsigned long)rk_n[1],
            (unsigned long)rk_n[2], (unsigned long)rk_n[3], (unsigned long)rk_n[4], (unsigned long)rk_n[5], (unsigned long)rk_n[6], (unsigned long)rk_n[7]);
    for (int i = 0; i < 32; i++) if (rk_c[i] * 100 > rk_n[0] + rk_n[7] && rk_c[i]) TRAPLOG("GBA_JITA_RUNPC", "pc=%08lx n=%lu (bit31: miss)", (unsigned long)rk_pc[i], (unsigned long)rk_c[i]);
    TRAPLOG("GBA_JITA_LINK", "no_lent=%lu list_full=%lu dyn_arm=%lu dyn_new=%lu dyn_retarget=%lu static_linked=%lu slots=%lu",
            (unsigned long)lk_n[0], (unsigned long)lk_n[1], (unsigned long)lk_n[2], (unsigned long)lk_n[3], (unsigned long)lk_n[4],
            (unsigned long)lk_n[5], (unsigned long)nslots);
    TRAPLOG("GBA_JITA_TMR", "ctl_flags=%lu tm3_cascade=%lu ctl_pending=%lu start_irq=%lu rl_cascade=%lu rl_pending=%lu rl_overflow=%lu reg_high=%lu",
            (unsigned long)tmr_why[1], (unsigned long)tmr_why[2], (unsigned long)tmr_why[3], (unsigned long)tmr_why[4],
            (unsigned long)tmr_why[5], (unsigned long)tmr_why[6], (unsigned long)tmr_why[7], (unsigned long)tmr_why[8]);
    TRAPLOG("GBA_JITA_SMC", "full=%lu words=%lu no_marks=%lu", (unsigned long)smc_full, (unsigned long)smc_words, (unsigned long)smc_nowg);
    TRAPLOG("GBA_JITA_SMCI", "marked_now=%lu variant_hits=%lu variant_saves=%lu", (unsigned long)smc_marked, (unsigned long)xvar_hits, (unsigned long)xvar_saves);

    TRAPLOG("GBA_JITA_CAREFUL", "runs=%lu", (unsigned long)jita_stats.careful);
#ifdef ODSI_DEV
    TRAPLOG("GBA_JITA_WG", "rm_ok=%d wg_bad=%lu", rm_ok, (unsigned long)xl_wg_bad);
    {   // stub entry addresses (map GBA_PCS_FINE buckets to stubs)
        char line[200]; int o = 0;
#define SP(nm, p) o += snprintf(line + o, sizeof(line) - o, " %s=%lx", nm, (unsigned long)(uintptr_t)(p) & 0xFFFF)
        SP("tseg", tseg_stub); SP("tk", tseg_k); SP("ta", tseg_a);
        SP("ld0_1", stub_ld[0][1]); SP("ld1_1", stub_ld[1][1]); SP("ld1_3", stub_ld[1][3]); SP("ld1_0", stub_ld[1][0]);
        SP("st1_1", stub_st[1][1]); SP("st1_3", stub_st[1][3]); SP("r1", rstub[1]); SP("rl1", rstub_ld[1]);
        TRAPLOG("GBA_STUBMAP", "%s", line); o = 0;
        SP("ldf0_0", stub_ldf[0][0]); SP("ldf2_0", stub_ldf[2][0]); SP("ldp0_3", stub_ldp[0][3]); SP("ldp1_3", stub_ldp[1][3]);
        SP("stp0_3", stub_stp[0][3]); SP("st0_3", stub_st0[3]); SP("txin", tx_entry); SP("txout", tx_exit);
        TRAPLOG("GBA_STUBMAP", "%s", line);
#undef SP
    }
#endif
}
#endif

// Arena and block table: allocated before the ROM cache (the translator is
// worth ~3x speed; the cache only saves SD stalls). Once per session.
bool jita_alloc(void)
{
#ifndef XLB_HOST
    // v148l: 4 KB aligned + a fixed offset (autorun HEAPOFF): the cache sets of the
    // translated code and the block table no longer follow the BSS end of each build
    // (v148f-k A/Bs: -1.0 to -1.4 % with identical hot code).
    extern u32 gba_heapoff[3];
    if (!arena) { u8 *p = aligned_alloc(4096, A_ARENA_WORDS * 4 + 4096); if (p) arena = (void *)(p + (gba_heapoff[0] & 0xFE0)); }
    if (!atab) {                        // 32-byte aligned: a 32-byte entry (release) is one D-cache line
        u8 *p = aligned_alloc(4096, (sizeof(ablock_t) << A_HASH_BITS) + 4096);
        if (p) { atab = (void *)(p + (gba_heapoff[1] & 0xFE0)); memset(atab, 0, sizeof(ablock_t) << A_HASH_BITS); }
    }
#else
    if (!arena) arena = aligned_alloc(32, A_ARENA_WORDS * 4);
    if (!atab) {                        // 32-byte aligned: a 32-byte entry (release) is one D-cache line
        atab = aligned_alloc(32, sizeof(ablock_t) << A_HASH_BITS);
        if (atab) memset(atab, 0, sizeof(ablock_t) << A_HASH_BITS);
    }
#endif
    return arena && atab;
}

// (Re)emit the memory stubs into ITCM (their costs depend on WAITCNT).
__attribute__((long_call, noinline)) static void stubs_rebuild(gba_t *g)
{
    tg = g;
    if (!itcm_base) return;                                  // stubs in the arena: arena_reset emits them
    cb = itcm_base; cn = 0; nlit = 0; ovf = false; climit = itcm_words - 8;
    emit_stubs();
    if (gba_xlstubmain) ovf = true;                          // test: the stubs-in-main-RAM fallback
    tx_itcm = false;
    if (!ovf && cn + 40 < climit && !gba_xltxarena) {        // the shared Thumb entry/exit too (21 words)
        u32 cap = e_cap;
        e_cap = 4096;                                        // past the per-block cap (E() stops there)
        u32 cn0 = cn, nl0 = nlit;
        emit_tx();
        e_cap = cap;
        tx_itcm = !ovf;
        if (ovf) { cn = cn0; nlit = nl0; ovf = false; }      // v146d: no room for tx: it goes to the arena, the stubs stay
    }
    itcm_stub_end = ovf ? 0 : cn;
    static bool map_logged;             // stub entry offsets (bytes from the stub base), once per boot: pc buckets -> stub kinds
    if (!ovf && !map_logged) {
        map_logged = true;
#define SO(p) ((p) ? (unsigned long)(((const u32 *)(p) - itcm_base) * 4) : 0ul)
        TRAPLOG("GBA_STUBMAP", "base=%08lx tseg=%lx ld0=%lx/%lx/%lx st0=%lx/%lx/%lx r0=%lx/%lx ld1=%lx/%lx/%lx st1=%lx/%lx/%lx r1=%lx/%lx ldf=%lx stfe=%lx ldp=%lx tx=%lx end=%lx",
                (unsigned long)(uintptr_t)itcm_base, SO(tseg_stub),
                SO(stub_ld[0][0]), SO(stub_ld[0][1]), SO(stub_ld[0][3]), SO(stub_st[0][0]), SO(stub_st[0][1]), SO(stub_st[0][3]),
                SO(rstub[0]), SO(rstub_ld[0]),
                SO(stub_ld[1][0]), SO(stub_ld[1][1]), SO(stub_ld[1][3]), SO(stub_st[1][0]), SO(stub_st[1][1]), SO(stub_st[1][3]),
                SO(rstub[1]), SO(rstub_ld[1]), SO(stub_ldf[0][0]), SO(stub_st0[0]), SO(stub_ldp[0][0]),
                tx_itcm ? SO(tx_entry) : 0ul, (unsigned long)cn * 4);
#undef SO
    }
    drain_wb();
    jita_stub_lo = ovf ? 0 : (u32)(uintptr_t)itcm_base; jita_stub_hi = ovf ? 0 : (u32)(uintptr_t)(itcm_base + cn);
}

#ifndef XLB_HOST
void odsi_xl_io(void);                  // xl_io.s
#endif

bool jita_init(gba_t *g)
{
#ifndef XLB_HOST
    g->xl_io = (u32)(uintptr_t)odsi_xl_io;
#endif
    gba_bus_resolve = xl_site_pc;
    g->bus_site = 0;
    memset(exit_pc, 0, sizeof(exit_pc)); memset(exit_n, 0, sizeof(exit_n));
    m4a_o = 0;                                                // a new run: no known mixer loop
    jita_m4a_on = 1;
    jita_m4a_found = 0;
    tier_moved = 0; tier_resets = 0; tier_reset_frame = 0;
#ifndef XLB_HOST
    if (gba_xltier) tier_init();
#endif
    if (!arena || !atab) jita_alloc();
    if (!arena || !atab) return false;
    jita_arena_lo = arena; jita_arena_hi = arena + A_ARENA_WORDS;
    memset(amap, 0, sizeof(amap)); jita_samp_r = jita_samp_w;
    memset(&jita_stats, 0, sizeof(jita_stats));
    xg = g;
    if (!itcm_base) {
        u32 lo = ((u32)(uintptr_t)__itcm_end + 31) & ~31u, hi = 0x01008000;
        if (lo < hi && hi - lo >= 1024) { itcm_base = (u32 *)(uintptr_t)lo; itcm_words = (hi - lo) / 4; }
    }
    stubs_rebuild(g);                                         // costs from this run's WAITCNT
    xl_epoch = g->t_epoch;
    jita_stats.itcm_free = (itcm_words - itcm_stub_end) * 4;
    arena_reset();
    jita_stats.flushes = 0;
    g->jit_arm = xlate_enter;
    return true;
}
