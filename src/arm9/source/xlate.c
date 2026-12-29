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
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlnoqs 0
#else
u32 gba_xlnoqs;                         // A/B: no quiet stores (T144)
#endif
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlnopool 0
#else
u32 gba_xlnopool;                       // A/B: no ITCM pool (T146)
#endif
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
u32 gba_xlnovbla;                        // A/B XLNOVBLA: the ARM DISPSTAT VBlank wait form stays native (before T62)
u32 gba_xlnoidle;                        // A/B XLNOIDLE: the Thumb idle counter form stays native (before T66)
u32 gba_xlnosavest;                      // A/B XLNOSAVEST: 8-bit stores to 0x0E through the C I/O helper (before v108)
u32 gba_xlnovid;                         // A/B XLNOVID: palette/VRAM/OAM accesses through the C I/O helper (before v106)
u32 gba_xlnodisps;                      // A/B XLNODISPS: DISPCNT stores leave native code (before v148v)
u32 gba_xlnoirqd;                       // A/B XLNOIRQD: IE/IF/IME stores through gba_write16 (sync, brk; before v148v)
u32 gba_xlnodmald;                      // A/B XLNODMALD: DMA count/control loads and DISPCNT stores leave native code (before v148v)
u32 gba_xlnodmax;                       // A/B XLNODMAX: a DMA start (immediate) leaves native code (before v146c)
u32 gba_xlnocart;                        // A/B XLNOCART: Game Pak WS1/WS2 (0x0A-0x0D) loads leave native code (before v151b)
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
u32 gba_xlnoxla, gba_xlnoxlt, gba_xlxchk, gba_xltrace, gba_xlxtall;           // A/B: only Thumb->ARM (ttx_link) / only ARM->Thumb (atx_dyn dtab) links off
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
u32 gba_xlnovbf;                         // A/B XLNOVBF: no VRAM byte-store front-ends (T89; before)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlnovbf 0
#endif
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
#ifdef ODSI_NOXLA
#define gba_xlnoxla 1                   // v149n: Thumb->ARM link off (ARM->Thumb only)
#else
#define gba_xlnoxla 0
#endif
#define gba_xlnoxlt 0
#define gba_xlxtall 0
#define gba_xlbadkeep 0
#define gba_xlnobxpc 0
#define gba_xlnoldpc 0
#define gba_xlnoldmpc 0
#define gba_xlnobuspc 0
#define gba_xlnoopen 0
#define gba_xlnohigh 0
#define gba_xlnocart 0
#define gba_xlnodmax 0
#define gba_xlnodmald 0
#define gba_xlnoirqd 0
#define gba_xlnodisps 0
#define gba_xlnovid 0
#define gba_xlnosavest 0
#define gba_xlnoapoll 0
#define gba_xlapollio 0                // v115: I/O polls native (DSi v109 -> v110: Millonario 56.0 -> 46.9, Int. Karate 48.5 -> 40.6, M-Type 47.5 -> 40.9)
#define gba_xlnoaregc 0
#define gba_xlnovbla 0
#define gba_xlnoidle 0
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
#define OFF_APCX ((u32)offsetof(gba_t, xl_apcx))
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
#define OFF_HBLL ((u32)offsetof(gba_t, hbl_lazy))           // v152d
#define OFF_LINECYC ((u32)offsetof(gba_t, line_cycle))
#define OFF_VCOUNT ((u32)offsetof(gba_t, vcount))
#define OFF_PFC ((u32)offsetof(gba_t, pf_c))
#define OFF_BRK ((u32)offsetof(gba_t, brk))
// v149n: brk is past 4095 (0x16AC): a 12-bit 'strb rX, [r12, #brk]' stored to g+0x6AC (the
// cross-state link crash of v146d-v148u). Every use goes through g + 4096.
_Static_assert(offsetof(gba_t, brk) >= 4096 && offsetof(gba_t, brk) - 4096 < 4096, "v149n: brk offset form");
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
#define A_HASH_BITS 14                  // T258: 16K blocks (8K: the preparation of the list left out 5 % of the blocks, both ways of their set were taken); before: 8K (2K: collisions -> 102k retranslations)
#define A_OV 2048u                      // T251: entries behind them for keys whose 2-way set is full (ov_get)
#define A_N ((1u << A_HASH_BITS) + A_OV)
// XL_PROF: per-run timing and exit histogram (costs ~150 cycles per run; off).
#ifndef XL_THUMB_STRAIGHT
#define XL_THUMB_STRAIGHT 1             // straight-line Thumb blocks (fixed mapping, 8K table: TEST_LOG 1n)
#endif
#define XL_THUMB_MIN 1                  // ... if at least this many instructions
_Static_assert(1, "CAP: also SND_CAP in gba_state.c");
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
static u32 rpgen[GBA_RPAGES] GBA_NWB;   // v150g: NWRAM
// Their out-of-line copies (get_block's page checks) were hot in main RAM
// (DSi release pc samples, 1.6 %): ITCM in release (the DEV ITCM is full).
#ifdef ODSI_DEV
#define XL_ITCM_SMALL
#else
#define XL_ITCM_SMALL __attribute__((section(".itcm.text.xlsmall")))
#endif
// T103: the mark byte of a clean page holds the low byte (1-254) of its generation (0: written since), so
// a linked entry tests a page with one compare; the value is an immediate in the entry (gw_code). When the
// low byte wraps, every such immediate for the page gets 255 (never a generation): gw_reg lists them, per
// code copy (Star Wars, ISS: code and data in one page, 60 generations per frame).
#define GW_REG 4096
#define AX_LENT 36                        // T105: bytes from a block's ax_desc words to its linked entry
static u32 *gw_ra[GW_REG];               // the instruction
static u16 gw_rp[GW_REG];                // its page
static u32 gw_rn;
static bool gw_full;                     // the list was full: a wrap flushes (rp_wrapped)
static gba_t *xg;                       // core (for the hotness filter reset)
#define rp_wrapped xg->h_rpw
static __attribute__((noinline, section(".late9"))) u32 rp_wrap(u32 *gn)
{
    u32 p = (u32)(gn - rpgen);
    for (u32 i = 0; i < gw_rn; i++) {
        if (gw_rp[i] != p) continue;
        u32 *w = gw_ra[i];
        *w |= 255;
        DC_FlushRange(w, 4);
        IC_InvalidateRange(w, 4);
    }
    if (gw_full) rp_wrapped = true;
    return *gn = (*gn | 255) + 2;
}
static __attribute__((noinline, section(".late9"))) void gw_note(u32 *w, u32 p)
{
    if (gw_rn == GW_REG) { gw_full = true; return; }
    gw_ra[gw_rn] = w; gw_rp[gw_rn++] = (u16)p;
}
static __attribute__((noinline, section(".late9"))) void gw_drop(const u32 *lo, const u32 *hi)   // code in [lo, hi) goes
{
    for (u32 i = 0; i < gw_rn; )
        if (gw_ra[i] >= lo && gw_ra[i] < hi) { gw_rn--; gw_ra[i] = gw_ra[gw_rn]; gw_rp[i] = gw_rp[gw_rn]; } else i++;
}
XL_ITCM_SMALL static inline u8 rp_clean(u32 *gn)
{
    u32 v = ++*gn;
    if (__builtin_expect((v & 255) == 255, 0)) v = rp_wrap(gn);
    return (u8)v;
}
static bool rm_ok GBA_DTCMB;                      // translated stores mark pages (stubs emitted with marks)
XL_ITCM_SMALL static inline u32 rpage(u32 a) { return (a >> 24) == 2 ? (a & 0x3FFFF) >> 8 : (GBA_EWRAM_SIZE >> 8) + ((a & 0x7FFF) >> 8); }
XL_ITCM_SMALL static inline u32 rpage_gen(u32 p)
{
    u8 *m = gba_rdp(p);
    if (!*m) *m = rp_clean(&rpgen[p]);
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
    u8 careful : 1, ahead : 1;         // ahead: made from the list (T180), not yet replaced; careful copy (key | XL_CAREFUL): a budget check before every instruction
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
jita_stats_t jita_stats;                       // T124: main RAM (cold); its DTCM room holds wt (gba_cpu.c)

static u32 *arena;
static u32 aused;
// Code ring (FIFO): [ring_lo, RING_END). Blocks are written at aused; the
// region [aused, evict_pos) holds no live block. When room runs out, the
// oldest 64 KB chunk is evicted (its blocks forgotten), not the whole arena:
// hot blocks survive (full flushes re-translated everything: stutter).
#define RING_END (A_ARENA_WORDS - 64)
#define EVICT_CHUNK (16 * 1024)          // words (64 KB)
#define BLOCK_MAX_WORDS 1300             // largest block incl. literals and source copy
static u32 ring_lo, evict_pos;
static ablock_t *atab GBA_DTCMB;
// T263: per entry of atab where its code starts, in 64-word steps: arena 0.., tier 4000h.., ITCM pool 8000h; FFFFh: look into the entry (RAM code: a saved
// translation can be put back without a new one). Making room read the whole table before (0.5 MB: half a picture per tier chunk).
static u16 apos[A_N] __attribute__((aligned(32), section(".bzz,\"aw\",%nobits@")));
#define AP_BACK (2 * BLOCK_MAX_WORDS)
#define AP_LO(p, base, off) ((off) + ((u32)((p) - (base)) > AP_BACK ? ((u32)((p) - (base)) - AP_BACK) >> 6 : 0))
#define AP_N(p, base, off, lo) ((off) + ((u32)((p) - 1 - (base)) >> 6) - (lo))
#define AP_OUT(i, lo, n) (apos[i] - (lo) > (n) && apos[i] != 0xFFFF)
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
// T208: one byte of each entry's key. xv_find read all 128 entries (4.6 KB: more than the data cache) for each changed block; now
// 4 cache lines. A wrong or old tag only costs a look at the entry (its key decides); an entry with a key always has its tag.
static u8 xv_tag[XV_N] __attribute__((aligned(32), section(".late9.d")));
#define XV_TAG(k) ((((k) >> 1) ^ ((k) >> 9)) & 255)
static const gba_t *tg GBA_DTCMB;                 // core during translation (ROM literals, timing tables)
static u32 *stub_ld[2][4], *stub_st[2][4], *rstub[2], *rstub_ld[2], *tseg_stub, *tseg_k, *tseg_a;   // [prefetch variant]
static u32 *vr_lit[2], vr_help[2], vr_miss[2];      // v121: [load] the range stub's helper literal, the helper (arena; 0: none)
static u32 *stub_ldf[3][4];             // fast load front-ends (no prefetch): [guess IW, EW, ROM][amask], NULL: none
// T89: VRAM byte-store front-ends [host register] (NULL: none) and their code area: words in xlate.c's existing
// .late9 input section (asm below emit_vbf; a new section or .bss variable moved veneers / data).
extern u32 *vbf_stubs[10], *vbf_areap;
#define stub_vbf vbf_stubs
#define vbf_area vbf_areap                   // T89: their code, in the arena allocation's 4 KB slack (ITCM is full)
#define VBF_WORDS 256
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
static u32 itcm_stub0;                  // T95: end of the memory stubs; the fixed exit and I/O helpers follow (arena_reset), to itcm_stub_end
// T186: the emitter's state in one cache line (E() runs ~60 times per block).
static struct { u32 *b_; u32 n_, lim_, cap_; int lit_; u32 pn_, px_; bool ovf_, ovc_; } __attribute__((aligned(32))) em = { .cap_ = 1100 };
#define cb em.b_
#define cn em.n_
#define climit em.lim_                                    // words available at cb
#define e_cap em.cap_                                     // words per block (stubs: more, see emit_stubs)
#define nlit em.lit_
#define pn em.pn_
#define px em.px_
#define ovf em.ovf_
#define ovf_cap em.ovc_                                   // the overflow came from the per-block caps (e_cap, literals, misses), not the room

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
static u32 *tier_base GBA_DTCMB, tier_words GBA_DTCMB, tier_used GBA_DTCMB;
#define TSC_N 20                        // T196: PC samples per 32 KB of the tier; the last 3 chunks chosen (8 bits each, + 1); the tier was full once
static u16 tsc[TSC_N] __attribute__((section(".late9.d")));
static u32 tsc_hist __attribute__((section(".late9.d"))), tier_full __attribute__((section(".late9.d")));
static u32 tier_evpos;                  // v150e: tier ring: words [tier_used, tier_evpos) are free (tier_words: no ring wrap yet)
static u32 tier_chunks;                 // v150e: tier chunks evicted (ring mode)
u32 gba_xltierreset GBA_DTCMB;           // v150e knob TIERRESET 1: full tier reset when full (v150d and before); 0: ring
#define TIER_END 0x03080000u          // WRAM-C 0x03700000 + WRAM-B 0x03740000 (256 KB each)
#define TIER_END_A 0x030B0000u        // v150f: + WRAM-A slots 1-3 (192 KB) at 0x03780000
static u32 tier_end = TIER_END;
#define VRAM_NW 0x18000u              // T195: the last 96 KB of WRAM-A hold the GBA VRAM copy (was main RAM: a store waited ~25 cycles for the bus, a line read costs 93 cycles, here 40)
u32 gba_xltiernoa GBA_DTCMB;           // v150f knob TIERNOA 1: no WRAM-A (448 KB tier, before v150f); per boot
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
volatile u32 jita_samp[8] GBA_DTCMB, jita_samp_w GBA_DTCMB;
static u32 jita_samp_r GBA_DTCMB;       // v150g: DTCM
static u16 amap[A_ARENA_WORDS / 64];
// T146: a third level for translated code: the free end of ITCM (the pool, ~8.8 KB: gba_run, gba_xl_io and dma_run went to
// NWRAM). I-cache misses of tier code cost 8-16 % of the time in the slow games: an HBlank IRQ handler is evicted between two
// lines. The PC sampler also reports tier pcs; a tier block with POOL_HEAT samples is translated once more into the pool
// (b->itcm 3). Full and other blocks get hot (pool_miss samples): everything out, start again; each time the limit
// doubles. Code runs at the last ITCM image (0x01FF8000: in branch reach of the tier).
#define RE_MARK 0x7F00u                 // T149: b->hits: the next move is a new translation in the tier (known regions)
#define POOL_MARK 0x7FF0u               // b->hits: the next move goes to the pool (more than any tier threshold)
#ifndef POOL_HEAT
#define POOL_HEAT 3
#endif
static u32 *pool_base, pool_n, pool_used, pool_miss, pool_lim, pool_moved, pool_flushes;   // words
static u16 tmap[4096] __attribute__((section(".late9.d")));   // atab index + 1 of the last block that starts in each 256 bytes of the tier (8 KB: later data keeps its cache sets)
#define IN_POOL(p) ((u32)((const u32 *)(p) - pool_base) < pool_n)
#ifdef ODSI_RNOSTRPC
#define XL_NOSTRPC 1
#else
#define XL_NOSTRPC 0
#endif
#ifndef TIER_HITS
#define TIER_HITS 64                    // entries after translation before the move (24: 15,164 moves, 45 resets per Lazarus bench)
#endif
// v150d (PLAN P3.2): release knob TIERHITS n (same-binary A/B). DTCM .sbss (an initialized DTCM
// variable moves .sbss off 0x02FF4000: gba_core then wastes 252 B for its alignment, F37); 0 = TIER_HITS (jita_init).
u32 gba_xltierhits GBA_DTCMB;
// v150i: the threshold in use (per run): starts at gba_xltierhits (or its default); doubles at each
// tier ring wrap up to TIER_HITS (the hot code does not fit: a9lib 640 KB, TIERHITS 32, ROMs with
// >= 6 evicted chunks +5.6 % est, the others -1.8 %). Knob TIERADAPT 0: fixed (v150f-h).
static u32 tier_hits GBA_DTCMB;
static u32 tier_late GBA_DTCMB;         // T101: the threshold once the tier is TIER_EARLY / 8 full; before that tier_hits = 4 and
                                        // no exit is linked to a block that can still move (linked blocks are not counted)
#ifndef TIER_EARLY
#define TIER_EARLY 6     // T195: was 5 of 140,288 words; now 6 of 115,712: the same amount
#endif
u32 gba_xltiernoadapt GBA_DTCMB;
#define TIER_RESET_FRAMES 1800          // at most one tier reset per 30 s (else: no more moves until then)
#define TIER_VEN 128                    // space for the two-word fallback veneers
u32 gba_astra_off GBA_DTCMB, gba_astra_ven_off GBA_DTCMB;
#define DT_VEN 60                       // 256 bytes, preserves gba_core alignment (T270: the last 4: rp_help)
static u32 ven_target[DT_VEN + 4] __attribute__((section(".sbss.ven_target"), aligned(256)));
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
// T8a: also arithmetic S = 1 forms (SUB RSB ADD ADC SBC RSC CMP CMN): their NZCV come from the ALU,
// so the register form with the same value sets the same flags. Logical S = 1 forms and TST/TEQ
// take C from the rotated immediate: excluded.
u32 gba_vimm1 GBA_DTCMB;                // A/B: patched immediates as before T8a (S = 0 only, no mask with other changes)
static inline bool vimm_ok(u32 w)
{
    u32 opc = (w >> 21) & 15;
    if ((w & 0x0E000000) != 0x02000000 || (w >> 28) == 0xF || ((w >> 12) & 15) == 15 || ((w >> 16) & 15) == 15) return false;
    if (!(w & (1u << 20))) return !(opc >= 8 && opc <= 11);
    return !gba_vimm1 && ((opc >= 2 && opc <= 7) || opc == 10 || opc == 11);
}
// v153e: keep only the mask bits that are still patched immediates in the current source (n words).
// A masked word that changed into another form (register operand, S = 1, not DP) is translated and
// compared whole: else emit_dp_vimm decodes it as an immediate and its copy ignores bits 0-11.
static void vimm_valid(u32 *m, const u32 *s, u32 n)
{
    for (u32 i = 0; i < 64; i++) if (vbit(m, i) && (i >= n || !vimm_ok(s[i]))) m[i >> 5] &= ~(1u << (i & 31));
}
// T116: words of RAM code that a game switches (Doom 2: B <-> NOP in its renderer). A block with several of them has a variant
// per combination, more than XL_SMC_MAX: it stayed in the interpreter. A block ends before such a word now, and the next one
// starts with it: a few variants each (xv_find). Direct mapped by word address.
#define XV_W 64
static u32 xl_vw[XV_W] __attribute__((section(".late9.d"))) = { 1 };
static inline u32 xl_vwix(u32 a) { return ((a >> 2) ^ (a >> 8)) & (XV_W - 1); }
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
// v150f: WRAM-A slots 1-3 (192 KB) to the ARM9, right after WRAM-B: tier 448 -> 640 KB. The ARM7
// uses only slot 0 (.twl + .twl_bss end at 0x03009108, arm7.elf). MBK1 (slot owner, offset, enable)
// is ARM9-writable unless the ARM7's MBK9 protects the slot (GBATEK DSi New Shared WRAM). Each slot
// gets a distinct pattern at both ends (also catches a mirrored window); any failure: slots back to the
// ARM7 (their old offsets), 448 KB tier. a9lib (TIER_END 0x037B0000 build): est -0.9 % at TIERHITS 64,
// -2.1 % at 32 vs the 448 KB ring.
static u32 tier_map_a(void)
{
    u32 m1 = XMBK(1), m9 = *(vu32 *)0x04004060;
    if (m9 & 0xE) { TRAPLOG("GBA_TIER", "wram_a=locked mbk1=%08lx mbk9=%08lx", (unsigned long)m1, (unsigned long)m9); return TIER_END; }
    bool ok = true;
    for (int s = 1; s <= 3 && ok; s++) ok = nwramMapWramASlot(s, NWRAM_A_SLOT_MASTER_ARM9, s - 1, true) == 0;
    if (ok) {
        nwramSetBlockMapping(NWRAM_BLOCK_A, TIER_END, TIER_END_A - TIER_END, NWRAM_BLOCK_IMAGE_SIZE_256K);
        vu32 *a = (vu32 *)TIER_END, *bb = (vu32 *)(TIER_END - 0x40000);
        u32 b0 = bb[0];
        for (u32 k = 0; k < 3; k++) { a[k * 0x4000] = 0xA5A50000u + k; a[k * 0x4000 + 0x3FFF] = 0x5A5A0000u + k; }
        for (u32 k = 0; k < 3; k++) ok = ok && a[k * 0x4000] == 0xA5A50000u + k && a[k * 0x4000 + 0x3FFF] == 0x5A5A0000u + k;
        ok = ok && bb[0] == b0;
    }
    if (!ok) {
        nwramSetBlockMapping(NWRAM_BLOCK_A, TIER_END, 0, NWRAM_BLOCK_IMAGE_SIZE_256K);
        for (int s = 1; s <= 3; s++) nwramMapWramASlot(s, NWRAM_A_SLOT_MASTER_ARM7, s, true);
        TRAPLOG("GBA_TIER", "wram_a=fail mbk1=%08lx->%08lx mbk9=%08lx", (unsigned long)m1, (unsigned long)XMBK(1), (unsigned long)m9);
        return TIER_END;
    }
    TRAPLOG("GBA_TIER", "wram_a=on mbk1=%08lx->%08lx mbk6=%08lx mbk9=%08lx end=%08lx", (unsigned long)m1, (unsigned long)XMBK(1),
            (unsigned long)XMBK(6), (unsigned long)m9, (unsigned long)TIER_END_A);
    return TIER_END_A;
}
extern char __nwx_start[], __nwx_end[], __nwx_lma[];
#define LZ_ROOM 2144u                   // gba_bios.c LZ_AREA
__attribute__((long_call, noinline, section(".twlz.text"), target("thumb"), optimize("Os"))) static u32 nwx_init(void)      // T345: the code behind the NWRAM tables; returns the start of the tier
{
    extern bool nwcode_ok; extern char __nwfree[];
    u32 n = (u32)(__nwx_end - __nwx_start);
    if (nwcode_ok) { memcpy(__nwx_start, __nwx_lma, n); DC_FlushRange(__nwx_start, n); IC_InvalidateRange(__nwx_start, n); }
    extern u8 *gba_lz_buf; if (nwcode_ok) gba_lz_buf = (u8 *)(uintptr_t)__nwfree;      // T350: work area of the unpackers
    return ((u32)(uintptr_t)__nwfree + LZ_ROOM + 0x7FF) & ~0x7FFu;
}
__attribute__((long_call, noinline, section(".twlz.text"), target("thumb"), optimize("Os"))) static bool tier_init2(void)      // T345: was tier_init
{
    const u32 base = nwx_init();                         // T345: before any return: gba_xl_io is there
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
    if (!nwcode_ok) { TRAPLOG("GBA_TIER", "off=no_nwcode"); return false; }
    nwramSetBlockMapping(NWRAM_BLOCK_B, TIER_END - 0x40000, 0x40000, NWRAM_BLOCK_IMAGE_SIZE_256K);
    vu32 *nw = (vu32 *)(TIER_END - 0x40000);
    nw[0] = 0x12345678; nw[0xFFFF] = 0x9ABCDEF0;
    if (nw[0] != 0x12345678 || nw[0xFFFF] != 0x9ABCDEF0) { TRAPLOG("GBA_TIER", "off=rw"); return false; }
    tier_mpu();
    tier_end = gba_xltiernoa ? TIER_END : tier_map_a();
    if (tier_end == TIER_END_A) tier_end -= VRAM_NW;    // T195
    tier_base = (u32 *)(uintptr_t)base; tier_words = (tier_end - base) / 4; tier_used = TIER_FIRST; tier_evpos = tier_words; tier_nven = 0;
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
    if (tier_end > TIER_END) { extern u8 *gba_vram_nw; gba_vram_nw = (u8 *)(uintptr_t)tier_end; }   // T195: from the next gba_mem_alloc
    jita_tier_lo = base; jita_tier_hi = tier_end;
    TRAPLOG("GBA_TIER", "on=1 base=%08lx words=%lu", (unsigned long)base, (unsigned long)tier_words);
    return true;
}
static __attribute__((noinline)) bool tier_init(void)                                   // T345: old place and size (filler)
{
    if (tier_base) return true;
    if (!isDSiMode() || !nwramIsAvailable()) { TRAPLOG("GBA_TIER", "off=no_nwram dsi=%d", (int)isDSiMode()); return false; }
    bool ok = tier_init2();
    __asm__ volatile("b 1f\n .space 764\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n 1:");
    return ok;
}
#endif

// Drain the write buffer (code written to ITCM: not cached, but buffered).
__attribute__((target("arm"), noinline)) static void drain_wb(void)
{
    asm volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory");
}

// ------------------------------------------------------------ emitter ---
static struct { u32 at, val; } lit[128];

static int xl_nmax = AMAX;              // records per block now (halved for a retry after a cap overflow)
__asm__(".pushsection .text\n .section .text.emit_stubs,\"ax\",%progbits\n .section .text.gba_bus_fix,\"ax\",%progbits\n .section .text.gba_rdp,\"ax\",%progbits\n .section .text.vimm_ok,\"ax\",%progbits\n .section .text.drain_wb,\"ax\",%progbits\n .section .text.E,\"ax\",%progbits\n .section .text.ldr_g,\"ax\",%progbits\n .section .text.str_g,\"ax\",%progbits\n .section .text.b_word,\"ax\",%progbits\n .section .text.mark_base,\"ax\",%progbits\n .section .text.rm_lit,\"ax\",%progbits\n .section .text.emit_smc_chk,\"ax\",%progbits\n .section .text.fast_bias,\"ax\",%progbits\n .section .text.emit_rsmc_chk,\"ax\",%progbits\n .section .text.scratch_need,\"ax\",%progbits\n .section .text.dp_pc_reg,\"ax\",%progbits\n .section .text.dp_pc_imm,\"ax\",%progbits\n .section .text.count_uses,\"ax\",%progbits\n .section .text.tloop_has_counter,\"ax\",%progbits\n .section .text.thumb_seq,\"ax\",%progbits\n .space 120\n .section .text.set_seq,\"ax\",%progbits\n .section .text.ax_unswap,\"ax\",%progbits\n .section .text.dtab_clear,\"ax\",%progbits\n .section .text.dtab_x_clear,\"ax\",%progbits\n .section .text.dtab_a_clear,\"ax\",%progbits\n .section .text.shared_return,\"ax\",%progbits\n .section .text.tmul,\"ax\",%progbits\n .space 84\n .section .text.addsub_imm,\"ax\",%progbits\n .section .text.addsub_reg,\"ax\",%progbits\n .section .text.mem_kind,\"ax\",%progbits\n .section .text.get_reg,\"ax\",%progbits\n .space 332\n .section .text.src_ptr,\"ax\",%progbits\n .section .text.rom_span,\"ax\",%progbits\n .section .text.emit_link_irq_gate,\"ax\",%progbits\n .section .text.emit_tx,\"ax\",%progbits\n .section .text.mirror_check,\"ax\",%progbits\n .section .text.slot_note,\"ax\",%progbits\n .section .text.rd_drop,\"ax\",%progbits\n .section .text.vimm_cmp,\"ax\",%progbits\n .section .text.unlikely.xl_dma_store,\"ax\",%progbits\n .section .text.reach,\"ax\",%progbits\n .section .text.bad_gen,\"ax\",%progbits\n .section .text.rd_untarget,\"ax\",%progbits\n .space 36\n .section .text.slots_evict,\"ax\",%progbits\n .section .text.tier_room,\"ax\",%progbits\n .section .text.tier_mpu,\"ax\",%progbits\n .section .text.copy_xlink,\"ax\",%progbits\n .section .text.ximm_put,\"ax\",%progbits\n .section .text.add_miss,\"ax\",%progbits\n .section .text.emit_fast_prefix,\"ax\",%progbits\n .section .text.fast_ram_hit,\"ax\",%progbits\n .section .text.rom_arm,\"ax\",%progbits\n .section .text.areg_value,\"ax\",%progbits\n .space 432\n .section .text.rom_thumb,\"ax\",%progbits\n .section .text.emit_state_regs.constprop.0,\"ax\",%progbits\n .section .text.ax_b.constprop.0,\"ax\",%progbits\n .section .text.add_big.constprop.0,\"ax\",%progbits\n .space 24\n .section .text.emit_mark.constprop.0,\"ax\",%progbits\n .section .text.emit_mark2,\"ax\",%progbits\n .section .text.xl_hbl_lim.constprop.0,\"ax\",%progbits\n .section .text.is_ldr_pc,\"ax\",%progbits\n .section .text.tier_init.isra.0,\"ax\",%progbits\n .section .text.epi_branch.constprop.0,\"ax\",%progbits\n .section .text.fm_get,\"ax\",%progbits\n .section .text.emit_stub.constprop.0,\"ax\",%progbits\n .section .text.emit_rstub.constprop.0,\"ax\",%progbits\n .section .text.gw_ldmark,\"ax\",%progbits\n .section .text.exit_to.constprop.0,\"ax\",%progbits\n .section .text.exit_link,\"ax\",%progbits\n .section .text.exit_dyn,\"ax\",%progbits\n .section .text.emit_mul,\"ax\",%progbits\n .space 488\n .section .text.emit_mull,\"ax\",%progbits\n .section .text.emit_dp_vimm,\"ax\",%progbits\n .section .text.direct_ram,\"ax\",%progbits\n .section .text.emit_const,\"ax\",%progbits\n .section .text.due_check,\"ax\",%progbits\n .section .text.trefill_k.constprop.0,\"ax\",%progbits\n .section .text.exit_branch.constprop.0,\"ax\",%progbits\n .section .text.classify,\"ax\",%progbits\n .section .text.tier_move,\"ax\",%progbits\n .section .text.stubs_rebuild,\"ax\",%progbits\n .section .text.arena_reset,\"ax\",%progbits\n .section .text.epoch_new,\"ax\",%progbits\n .section .text.gba_xl_io_hbl,\"ax\",%progbits\n .section .text.jita_tier_log,\"ax\",%progbits\n .section .text.jita_alloc,\"ax\",%progbits\n .section .text.jita_mirror,\"ax\",%progbits\n .section .text.jita_init,\"ax\",%progbits\n .popsection\n"); // T236 gap
// T236: small translator functions used for every instruction of a new block: they were in main RAM (a scene change spends 11 % of its time in these 2 KB).
#ifndef ODSI_DEV
#define XT_NW __attribute__((section(".nwtail02")))
#define FM_NW __attribute__((noinline, section(".nwtail02"), target("thumb"), optimize("Os")))
#else
#define XT_NW
#define FM_NW FM_FN
#endif
XT_NW __attribute__((target("arm"), optimize("O2"))) __attribute__((noinline)) static void E(u32 w)
{
    if (cn >= climit || cn >= e_cap) { ovf = true; if (cn < climit) ovf_cap = true; return; }
    cb[cn++] = w;
}

XT_NW static void ldr_const(u32 cond, u32 rd, u32 val)
{
    if (nlit >= 128) { ovf = true; ovf_cap = true; return; }
    lit[nlit].at = cn; lit[nlit].val = val; nlit++;
    E((cond << 28) | 0x059F0000 | (rd << 12));
}

#ifdef ODSI_DEV
static void off_chk(u32 off) { if (off > 0xFFF) { static int shown; if (shown++ < 4) TRAPLOG("XL_BADOFF", "off=%lx (12-bit field)", (unsigned long)off); } }
#else
#define off_chk(o) ((void)0)
#endif
static void ldr_g(u32 rd, u32 off) { off_chk(off); E(0xE59C0000 | (rd << 12) | off); }
static void str_g(u32 cond, u32 rd, u32 off) { off_chk(off); E((cond << 28) | 0x058C0000 | (rd << 12) | off); }

extern u32 gba_xlmsrold; static u32 xl_msr_go(gba_t *g, u32 v, u32 op);   // v151p (below)
static u32 b_word(u32 cond, u32 from, u32 to) { return (cond << 28) | 0x0A000000 | (((s32)to - (s32)(from + 2)) & 0x00FFFFFF); }
// A B/BL reaches +-32 MB. The NWRAM tier (0x0371xxxx-0x0377xxxx) is ~39 MB from the
// ITCM stubs: there an out-of-range target goes through a veneer
// from a pool at the tier start. r12 holds g at these calls. Read the
// target from DTCM to avoid pulling the veneer into the data cache.
#ifndef XLB_HOST
#define XL_ITCM_MIRROR 0x00FF8000u   // T97: the last image (0x01FF8000): in reach of the tier at 0x03E1F000-0x03EB0000
static bool mirror_on, mirror_safe;
#endif
static const u32 *reach(const u32 *to)
{
    s32 d = (s32)(to - (cb + cn + 2));
    if (d >= -0x800000 && d < 0x800000) return to;
    u32 *v = tier_base;                                  // only tier code can be this far
    if (!v || (u32)(cb - tier_base) >= tier_words) { ovf = true; return to; }
#ifndef XLB_HOST
    // Redirect only the emitted helpers. They use internal relative branches
    // and literals, and absolute addresses for transfers outside ITCM.
    // The linked C functions do not satisfy that restriction.
    u32 target = (u32)(uintptr_t)to;
    if (mirror_on && mirror_safe && target - (u32)(uintptr_t)itcm_base < itcm_stub_end * 4) {
        u32 alt = target + XL_ITCM_MIRROR;
        if (alt - (u32)(uintptr_t)(cb + cn + 2) + 0x02000000u < 0x04000000u)
            return (const u32 *)(uintptr_t)alt;
    }
#endif
    u32 delta = (u32)(uintptr_t)tg - (u32)(uintptr_t)ven_target;
    bool packed = !gba_astra_off && !gba_astra_ven_off && delta >= sizeof(ven_target) && delta <= 4095;
    if (packed) {
        u32 i = 0;
        for (; i < tier_nven && i < DT_VEN; i++)
            if (ven_target[i] == (u32)(uintptr_t)to) return v + i;
        if (i < DT_VEN) {
            ven_target[i] = (u32)(uintptr_t)to;
            v[i] = 0xE51CF000 | (delta - 4 * i);         // ldr pc, [r12, #-offset]
            tier_nven++;
            DC_FlushRange(v + i, 4);
            IC_InvalidateRange(v + i, 4);
            return v + i;
        }
    }
    // A larger pool can still use two-word veneers beyond the packed ones.
    u32 first = packed ? DT_VEN : 0;
    for (u32 i = first; i < tier_nven; i++) if (v[2 * i + 1] == (u32)(uintptr_t)to) return v + 2 * i;
    if (tier_nven >= TIER_VEN) { ovf = true; return to; }   // pool full: this translation fails (ring copy stays)
    u32 *w = v + 2 * tier_nven++;
    w[0] = 0xE51FF004;                                   // ldr pc, [pc, #-4]
    w[1] = (u32)(uintptr_t)to;
    DC_FlushRange(w, 8);
    IC_InvalidateRange(w, 8);
    return w;
}
XT_NW static u32 bl_abs(const u32 *to) { to = reach(to); return 0xEB000000 | (((s32)(to - (cb + cn + 2))) & 0x00FFFFFF); }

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
u32 xl_sink GBA_DTCMB;                      // loads read it, stores write it away

u32 gba_astra2_off GBA_DTCMB;
// Take one snapshot per arena. The entry offsets and the promotion
// redirects must agree until the next reset.
u32 gba_astra3_off GBA_DTCMB;
u32 gba_astra4_off GBA_DTCMB;
static u32 astra_layout GBA_DTCMB;

// Cycles not yet ticked before the current instruction: the interpreter's
// pending ones, the blocks already run (g->xl_used), the running block's
// counts (r10). Only emit_mem calls scalar I/O stubs. It flushes before
// the call, so the miss exit adds nothing. Range stubs never use this path.
GBA_HOTREL __attribute__((optimize("Os"))) static u32 xl_pending(   /* v151n: release ITCM (was NWRAM) */const gba_t *g, const u32 *saved, const u32 *site)
{
    u32 r10 = saved[9], p = XL_CNT(r10);
    p += g->tick_pending + g->ins_pending + g->xl_used;
#ifdef __arm__
    if (!(gba_astra2_off & 1)) return p;
#endif
    u32 b = site[0];
    if ((b >> 24) != 0xEA) return ~0u;
    const u32 *t = site + 2 + ((s32)(b << 8) >> 8);
    u32 n = *t ^ 0xE28AA000u;
    if (n <= 255) { p += n; t++; }
    u32 x = *t ^ 0xE28AA800u;
    return x <= 255 ? p + x : p;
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
    if ((t[0] >> 24) == 0xEB) return t[1];  // shared miss tail, BL followed by the guest PC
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
__attribute__((always_inline, target("arm"), optimize("O2"))) static inline u32 xl_save_gate(gba_t *g, u32 r10, const u32 *site, bool load)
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
    (void)r10;                          // T247: no margin before the next event: events run only after a taken branch (M3), and the save chip has no clock
    SGW(4);
    if (load && !gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;
    return 1;
}
#ifndef ODSI_DEV
extern const u8 *gba_svb;                // T235: the save bytes of rs_svf / rs_svs (the bank), NULL: the C gate (chip ID mode, bank just changed)
void rs_patch_sv(u32 *miss);
void rs_patch_ss(u32 *miss);
#endif
// T163: loads: the host address of the byte (0 = the helper), flash too (Pokemon reads its 64 KB save byte by byte: the gate's checks
// and then the whole helper for each one).
GBA_NWS(xl_save_gate_ld) __attribute__((used, target("arm"), optimize("O2"))) static const u8 *xl_save_gate_ld(gba_t *g, u32 r10, const u32 *site, u32 a)
{
    if (!xl_save_gate(g, r10, site, true)) return NULL;
    u32 ty = g->save_type;
    if (ty > GBA_SAVE_SRAM) return &g->xl_wsink[1];               // 0xFF
    const u8 *b = g->sram;
    if (ty == GBA_SAVE_SRAM) a &= 0x7FFF;
    else {
        a &= 0xFFFF;
        if (g->flash_id_mode) return a < 2 ? NULL : &b[(u32)g->flash_bank << 16 | a];
        b += (u32)g->flash_bank << 16;
    }
#ifndef ODSI_DEV
    gba_svb = b;                                                  // T235: the next time this site goes to rs_svf / rs_svs
    u32 bl = site[-1];                                            // a call of the load stub (any mirror of the ITCM)
    if ((bl >> 24) == 0xEB) { void (*f)(u32 *) = rs_patch_sv; __asm__("" : "+r"(f)); f((u32 *)(uintptr_t)site); }
#endif
    return &b[a];
}
GBA_NWS(xl_save_gate_st) __attribute__((used, target("arm"), optimize("O2"))) static u32 xl_save_gate_st(gba_t *g, u32 r10, const u32 *site)
{
    if (!xl_save_gate(g, r10, site, false)) return 0;
#ifndef ODSI_DEV
    if (g->save_type <= GBA_SAVE_SRAM) {                          // T235: as xl_save_gate_ld
        if (g->save_type == GBA_SAVE_SRAM) gba_svb = g->sram;
        u32 bl = site[-1];
        if ((bl >> 24) == 0xEB && !(((u32)(uintptr_t)(site + 1) + (u32)((s32)(bl << 8) >> 6) - (u32)(uintptr_t)stub_st[0][0]) & ~0xFF8000u)) { void (*f)(u32 *) = rs_patch_ss; __asm__("" : "+r"(f)); f((u32 *)(uintptr_t)site); }
    }
#endif
    return 1;
}

// TM2CNT_H / TM3CNT_H (16-bit), enable changing (start or stop), no
// cascade (in it or in TM3 counting TM2). Stop: the timer first advances by
// the cycles up to now (the later tick skips a stopped timer; an IRQ timer's
// overflow is an event, so none happens in them, except a lazy one (v151g):
// gba_timer_advance sets its IF bit, v152a review E2). Start: those cycles are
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
#define DMA_CTL(off) (0xC30C30u >> (((off) - 0xB0) >> 1) & 1)      // T222: (off - 0xB0) % 12 >= 8 for off = 0xB0-0xDF (as in gba_mem.c)
// T148: cycles after the last sync to timer n's next overflow (its counter flushed); a cascaded one: not before the one it counts.
GBA_NWS(xl_tm_rem) __attribute__((noinline)) static u32 xl_tm_rem(gba_t *g, u32 n)
{
    u16 c = IO16(g, 0x102 + 4 * n);
    if (!(c & 0x80)) return 0x7FFFFFFF;
    if (n && (c & 4)) return xl_tm_rem(g, n - 1);
    return ((0x10000u - g->tm_counter[n]) << xl_tsh[c & 3]) - (u32)g->tm_last[n] + g->tm_delay[n];
}
// T148: 16-bit reads of other registers: a value that changes only at events and CPU stores (BG and window controls, timer
// controls, the serial port: a transfer's end is an event), or a timer counter without an overflow in the cycles not yet ticked.
// Fortress reads the serial registers and TM3 3,300 times per frame, Corvette and SSX measure their mixer with TM2 + TM3.
// T179: IF with lazy timers (their IRQ on, but not in IE): up to date when none of them overflows in the cycles not yet ticked.
GBA_NWS(xl_io_rare) __attribute__((noinline)) static bool xl_lazy_if(gba_t *g, const u32 *saved, const u32 *site)
{
    u32 p = xl_pending(g, saved, site);
    if (p == ~0u) return false;
    gba_tm_flush(g);
    for (u32 n = 0; n < 4; n++) if ((g->irq_lazy >> n & 1) && p + 4 >= xl_tm_rem(g, n)) return false;
    return true;
}
// A store to IE, IF or both (off, val; ie: the new IE): does it touch a lazy timer's bit? (IF acknowledge: a byte or halfword at 0x202, a word at 0x200)
GBA_NWS(xl_io_rare) __attribute__((noinline)) static bool xl_lazy_st(gba_t *g, u32 os, u32 val, u32 ie)   // os: off | size << 16
{
    u32 off = os & 0xFFFF;
    if (off >= 0x208) return false;
    if (off == 0x203) val <<= 8; else if (off < 0x202) val = os >> 16 == 4 ? val >> 16 : 0;
    return (ie | val) & ((u32)g->irq_lazy << 3);
}
// T236: LDRH of a serial register (Fortress: 2,200 per frame, ~500 cycles each): the next time this site goes to rs_ldt.
#ifndef ODSI_DEV
void rs_patch(u32 *miss, u32 a);
#endif
__attribute__((noinline, section(".late9"))) static s32 xl_sio_ld(gba_t *g, u32 off, const u32 *site)
{
    s32 v = (s32)gba_io_read_ns(g, 0x04000000 + off, 2);
    g->io_reads--;                                              // the caller counts it
#ifndef ODSI_DEV
    if (((u32)(uintptr_t)site & 3) == 0 && site) rs_patch((u32 *)(uintptr_t)site, 0x04000000 + off);
#endif
    return v;
}
GBA_NWS(xl_io_rare) __attribute__((noinline)) static s32 xl_io_rare(gba_t *g, u32 os, const u32 *saved, const u32 *site)   // os: off | size << 24
{
    u32 off = os & 0x00FFFFFE, sh = os >> 24 == 1 ? 8 * (os & 1) : 0, mk = os >> 24 == 1 ? 0xFF : 0xFFFF;   // T184: bytes (the serial library of Doom 2)
    if (off >= 0x100 && off < 0x110 && !(off & 2)) {
        u32 n = (off - 0x100) >> 2, p = xl_pending(g, saved, site);
        gba_tm_flush(g);
        if (p == ~0u || p + 4 >= xl_tm_rem(g, n)) return -1;
        u16 c = IO16(g, 0x102 + 4 * n);
        u32 v = g->tm_counter[n];
        if ((c & 0x80) && !(n && (c & 4)) && p > g->tm_delay[n]) v += (p - g->tm_delay[n] + (u32)g->tm_last[n]) >> xl_tsh[c & 3];
        g->epoch++;                                             // as io_read16
        g->io_mask |= 4;
        return (s32)((v & 0xFFFF) >> sh & mk);
    }
    if (os - 0x02000120u < 12) { s32 (*f)(gba_t *, u32, const u32 *) = xl_sio_ld; __asm__("" : "+r"(f)); return f(g, off, site); }   // T236
    u32 k = off >> 3;                                           // T236: 0x008-0x00F, 0x100-0x137, 0x204-0x207 (WAITCNT: the EEPROM library reads it before each transfer)
    if (k - 0x20 >= 7 && k != 1 && k != 0x40) return -1;        // (0x200-0x203 do not come here)
    s32 v = (s32)gba_io_read_ns(g, 0x04000000 + off, 2);
    g->io_reads--;                                              // the caller counts it
    return (s32)((u32)v >> sh & mk);
}
void sio_write(gba_t *g, u32 v);
static void xl_ne_cut(gba_t *g, u32 cnt, u32 rem0);
// T181: timer 1 is like timer 2 when no FIFO runs from it and timer 2 does not count it.
GBA_NWS(xl_tm_rem) __attribute__((noinline)) static bool xl_tm1_free(const gba_t *g)
{
    return !((IO16(g, 0x84) & 0x80) && (IO16(g, 0x82) & 0x4400)) && (IO16(g, 0x10A) & 0x84) != 0x84;
}
// T222: in NWRAM, in the space behind spin_vcount (from main RAM: 2,000 cycles per write in Corvette, 80 writes per frame; 4 Fantasticos); xl_pending
// (ITCM) by pointer: the linker's Thumb veneer lies in main RAM.
GBA_NWS(xl_timer_ctl) __attribute__((noinline)) static u64 xl_timer_ctl(gba_t *g, u32 off, u16 v, const u32 *saved, const u32 *site)
{
    u32 (*pend)(const gba_t *, const u32 *, const u32 *) = xl_pending;
    __asm__("" : "+r"(pend));
    int n = (int)(off - 0x102) >> 2;
    if (n == 1 && !xl_tm1_free(g)) return 0;                    // T181
    u16 old = IO16(g, off);
    bool on0 = old & 0x80, on1 = v & 0x80;
    if (!on0 && !on1) {
        // Stopped and stays stopped: only the register changes (as io_write16:
        // no counter effect). Seen: the Flash save loop's stop before reload
        // (Lazarus: ~57,000 per save).
    } else {
        // T148: TM3 counting TM2 (no IRQ): no TM2 overflow in the cycles not yet ticked, then TM3 has no time in it
        bool cas = ((old | v) & 0x04) != 0, up = n == 2 && (IO16(g, 0x10E) & 0x84) == 0x84;
        if (on0 == on1 || (gba_xlnotirq && ((old | v) & 0x40)) || (cas && (n != 3 || ((old | v) & 0x40))) || (up && (IO16(g, 0x10E) & 0x40))) TMR_MISS(1);
        gba_tm_flush(g);                                        // T125
        u32 p = pend(g, saved, site);
        if (p == ~0u) TMR_MISS(3);
        if ((cas || (up && on0)) && p + 4 >= xl_tm_rem(g, 2)) TMR_MISS(2);
        if (cas && !(on0 ? old & 4 : v & 4)) TMR_MISS(2);       // the running mode decides
        if (on1 && (v & 0x40)) {            // start with IRQ: its first overflow
            u32 ev = p + 2 + ((0x10000u - g->tm_reload[n]) << xl_tsh[v & 3]);   // (T222: 27 bits: no 64-bit shift call)
            if (ev < g->next_event) {                           // T181: the run ends earlier (was: the interpreter; the Flash library's
                u32 rem0 = g->next_event - p;                   // timeout timer, once per byte of a save)
                g->next_event = ev;
                xl_ne_cut(g, XL_CNT(saved[9]), rem0);
            }
        }
        if (on0) { if (!cas) gba_timer_advance(g, n, p); }
        else {
            g->tm_counter[n] = g->tm_reload[n];
            g->tm_last[n] = 0;
            g->tm_delay[n] = cas ? 2 : 2 + p;                   // cascaded: the delay is never used up
        }
    }
    if ((old | v) & 0x80) g->ev_ok = 0;  // as io_write16 (stays stopped: the next event cannot move)
    gba_tm_lazy(g, off, v);              // v151g: as io_write16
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
    bool st = size & 8;                                    // T148: a store there does nothing (gba_write*: only mem_writes); DKC 1: 1,680 per frame
    size &= 7;
    if (st) g->mem_writes++;
    else if (!gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;
    u32 v = st ? 0 : size == 4 ? gba_read32(g, a) : size == 2 ? gba_read16(g, a) : gba_read8(g, a);
    if (size == 4 && (a & 3)) { u32 sh = (a & 3) * 8; v = (v >> sh) | (v << (32 - sh)); }   // as rot_read32
    xl_sink = v;
    u32 r = (a >> 24) & 15;
    u32 d = (size == 4 ? g->tn32[r] : g->tn16[r]) + !st;   // t_data: loads + 1 internal cycle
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
#ifdef ODSI_DEV
u32 gba_xlnodmawr;                      // A/B XLNODMAWR: native DMA starts into palette/VRAM/OAM only (before v149f)
#else
#define gba_xlnodmawr 0
#endif
#ifdef ODSI_DEV
static u32 xl_dmr[8];                                // v148v DEV: DMA start refusals: 0 no enable 1 was on 2 timing/IRQ 3 dest 4 src 5 count 6 budget
#endif
u32 gba_xldmaarm_old;                   // A/B XLDMAARMOLD: non-immediate DMA enables leave native code (before v151t)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xldmaarm_old 0
#endif
extern u32 gba_ev_probe_dmac(gba_t *g, int n, u16 v);
GBA_NWT2 static int xl_dma_ok(gba_t *g, u32 off, u32 size, u32 val, u32 saved9)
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
    u32 tm = (v >> 12) & 3;
    if (tm && !gba_xldmaarm_old && (tm != 3 || n == 1 || n == 2)) {
        // v151t: a VBlank / HBlank / sound FIFO enable: no copy now, only the latch
        // (gba_write: as the interpreter). It can bring the next event earlier (HBlank,
        // a FIFO refill): only when it does not (this block's budget came from
        // g->next_event). Chessmaster: its sound IRQ re-arms DMA1/2 (no repeat),
        // ~68 interpreter round trips per frame.
        // T105: an earlier event after this access: the budget is cut (xl_io_do, xl_ne_cut).
        u32 pd_ = gba_ev_probe_dmac(g, n, v);
        if (pd_ < g->next_event && pd_ <= g->tick_pending + g->ins_pending + g->xl_used + XL_CNT(saved9)) DMR(2);
        return n;
    }
    if (v & 0x7000) DMR(2);                                  // not immediate, or IRQ
    u32 sad = *(const u32 *)&g->io[0xB0 + 12 * n] & (n == 0 ? 0x07FFFFFFu : 0x0FFFFFFFu);
    u32 dad = *(const u32 *)&g->io[0xB4 + 12 * n] & (n == 3 ? 0x0FFFFFFFu : 0x07FFFFFFu);
    u32 sr = sad >> 24, dr = dad >> 24;
    if (sr < 2 || sr == 4 || sr >= 0xD) DMR(4);             // EWRAM, IWRAM, video, Game Pak (no EEPROM)
    u32 cntl = (size == 4 ? val : IO16(g, 0xB8 + 12 * n)) & (n == 3 ? 0xFFFFu : 0x3FFFu);
    if (!cntl || cntl > 1024) DMR(5);                       // r10 keeps extra cycles in 16 bits
    bool w = v & 0x400;
    if (dr == 2 || dr == 3) {
        // v149f: into EWRAM/IWRAM too (DBZ Taiketsu: ~65 starts per frame). dma_run marks
        // the written pages (gba_rmark_host), as a native store's stub does; as there, the
        // running RAM block's own range (xl_lo..xl_hi) exits (self-modifying code). The span
        // (any address mode: increment, decrement, fixed) in region offsets, no wrap.
        if (gba_xlnodmawr) DMR(3);
        u32 rs = dr == 2 ? 0x40000u : 0x8000u, o = dad & (rs - 1), by = cntl << (w ? 2 : 1);
        u32 lo = (v & 0x60) == 0x20 ? o - by : o, hi = o + by;   // decrement: downwards
        if ((s32)lo < 0 || hi > rs) DMR(3);
        if (g->xl_hi > g->xl_lo && (g->xl_lo >> 24) == dr) {
            u32 bl = g->xl_lo & (rs - 1), bh = bl + (g->xl_hi - g->xl_lo);
            if (lo < bh + 4 && bl < hi + 4) DMR(3);
        }
    } else if (dr < 5 || dr > 7) DMR(3);                    // palette, VRAM, OAM
    // Its time (gba_mem.c dma_time; bound: + a ROM page step per 128 KB) must
    // fit in this block's budget: the interpreter takes an event that comes
    // inside the DMA right after the store, native code would run on.
    u32 c = (w ? g->tn32[sr] + g->tn32[dr] : g->tn16[sr] + g->tn16[dr]) + 4 +
            (cntl - 1) * (w ? g->ts32[sr] + g->ts32[dr] : g->ts16[sr] + g->ts16[dr]);
    if (sr >= 8) c += ((cntl << (w ? 2 : 1)) / 0x20000 + 1) * (w ? g->tn32[sr] : g->tn16[sr]);
    u32 used = XL_CNT(saved9);
    // T114: an event inside the DMA waits for the next taken branch or synced access, in the interpreter too (M3 rule): only
    // the 16-bit fields of the budget count.
    if ((s32)(used + c) > 28000 || ((s32)g->jit_dyn_lim >> 16) - (s32)(used + c) < -28000) DMR(6);
#undef DMR
    return n;
}
// v146c: the store that starts it; returns the DMA's cycles (taken out of g).
__attribute__((noinline, cold)) static u32 xl_dma_store(gba_t *g, u32 a, u32 size, u32 val)
{
    g->mem_writes++;                     // as the interpreter's wr16/32
    // gba_write16/32 synchronizes I/O and folds ins_pending into cycles.
    // These instructions have already run. Exclude them from the DMA
    // charge, or subtracting that charge can underflow tick_pending.
    u64 c0 = g->cycles + g->ins_pending;
    if (size == 4) gba_write32(g, a, val);
    else gba_write16(g, a, (u16)val);
    u32 c = (u32)(g->cycles - c0);
    g->cycles = c0;
    g->tick_pending -= c;
    return c;
}
// v152d (review E3): HBlank DMA runs in VBlank lines too (v149b), but with HBlank DMA
// only those HBlank starts are no events (hb_dist): gba_tick runs the DMA at the next
// sync, and every interpreter I/O access syncs. Native code that accesses I/O without
// a sync (VCOUNT, KEYINPUT, DISPCNT, IE/IF/IME, DMA count/control, timer control) must
// not pass such an HBlank start in the p cycles not yet ticked: then the interpreter
// (it syncs, the DMA runs there). g->hbl_lazy (set by hb_dist) gates this check; it is
// cleared here when no such HBlank start can come before the next event. Returns the
// limit for the pending cycles: lim, or the distance to that HBlank start if earlier.
extern u32 gba_hb_allines;
#ifdef ODSI_DEV
extern u32 gba_hb_visonly, gba_hb_lineend, gba_sync_all;
#else
#define gba_hb_visonly 0
#define gba_hb_lineend 0
#define gba_sync_all 0
#endif
GBA_WARM static u32 xl_hbl_lim(gba_t *g, u32 lim)
{
    u16 stat = IO16(g, 0x004);
    u32 v = g->vcount, lc = g->line_cycle, d;
    bool dma = false;
    for (int n = 0; n < 4; n++) dma |= (IO16(g, 0xBA + 12 * n) & 0xB000) == 0xA000;     // enabled, HBlank start
    if (stat & 2) { d = XL_CYC_LINE - lc + 960; v = v + 1 == 228 ? 0 : v + 1; }    // the next line's HBlank start
    else d = lc < 960 ? 960 - lc : 0;
    if (!dma || v < 160 || (stat & 0x10) || gba_hb_visonly || gba_hb_lineend || gba_sync_all || gba_hb_allines) {
        g->hbl_lazy = 0;                // an event (hb_dist) or no DMA there: the budget ends before it
        return lim;
    }
    return d < lim ? d : lim;
}

// T105: a native store that moves the next event. The budget of the running code comes from the old one: jit_dyn_lim (its
// due checks) and, through xl_avcut, xlate_enter's avail get the earlier end. cnt: the running code's cycles (r10),
// rem0: cycles from this access to the old event.
u32 xl_avail GBA_DTCMB;                           // T205: avail of the running code (set before each run)
u32 xl_avcut GBA_DTCMB, xl_shift GBA_DTCMB;       // T139: xl_shift: cycles to add to r10 (taken out of xl_used)
GBA_NWS(gba_xl_io) __attribute__((noinline, target("arm"), optimize("O2"))) static void xl_ne_cut(gba_t *g, u32 cnt, u32 rem0)
{
    // T205: against the end of the budget, not the old event (rem0): sound DMA off, then on: the event goes later (the budget
    // stays), then back to the same place. The cut made avail negative: no event point and an exit at every branch, 64 blocks
    // long (Sword of Mana: 18 times per frame, 22 % of the time).
    (void)rem0;
    s32 pos = (s32)(g->xl_used + cnt), rem = (s32)(g->next_event - g->tick_pending - g->ins_pending) - pos;
    s32 rav = (s32)(xl_avail - xl_avcut) - pos;
    if (rem >= rav) return;                                       // not earlier: the old end stays (one extra sync)
    xl_avcut += (u32)(rav - rem);
    s32 l = (s32)cnt + rem - 1;
#if XL_BIAS
    if (l < -1) { u32 d = (u32)(-1 - l); g->xl_used -= d; xl_shift += d; }
#else
    if (l < (s32)g->jit_dyn_lim >> 16) g->jit_dyn_lim = (u32)l << 16;
#endif
}
// T105: stores that left native code (~1,000+ cycles each): DISPSTAT (NFS, Stuntman: line-match chains, ~110 per frame)
// and a DMA control that stays or becomes disabled (Sword of Mana: ~140). As io_write16, without the sync: no line end or
// HBlank start may lie in the p cycles not yet ticked (DISPSTAT), and the new next event must come after them. 0: the interpreter.
GBA_NWS(gba_xl_io) __attribute__((noinline, target("arm"), optimize("O2"))) static bool xl_io_ctl(gba_t *g, u32 off, u32 size, u32 val, u32 p, u32 cnt)
{
    if (g->in_dma || g->hbl_lazy) return false;
    if (off >= 0xB0) {                                            // CNT_H without the enable bit
        IO16(g, off) = (u16)val;
        g->ev_ok = 0;                                             // (events can only go: the old end stays)
    } else {
        u16 old = IO16(g, 4);
        u32 v = size == 2 ? val : off & 1 ? (old & 0xFFu) | (val & 0xFF) << 8 : (old & 0xFF00u) | (val & 0xFF);
        u32 lc = g->line_cycle + p;
        if (lc >= XL_CYC_LINE || (lc >= 960 && !(old & 2))) return false;
        IO16(g, 4) = (u16)((old & 7) | (v & 0xFFF8));
        extern u64 ev_oabs;
        g->ev_abs = ev_oabs = 0;                                  // T213: only the line and HBlank parts again (ev_lines)
        u32 rem0 = g->next_event - p, ne = gba_event_dist(g);
        if (ne <= p) { IO16(g, 4) = old; g->ev_ok = 0; return false; }
        if (ne < g->next_event) { g->next_event = ne; xl_ne_cut(g, cnt, rem0); }
    }
    g->epoch++;
    g->mem_writes += 2;                                           // wr16 + gba_write16 (as xl_timer_ctl)
    return true;
}
__attribute__((long_call)) int xl_snd_put(gba_t *g, u32 os, u32 val, const u32 *saved, const u32 *site);
// T177: 0: the interpreter, 1: a plain store may follow, 2: stored here. WAITCNT with the value it has (the EEPROM library, twice per
// 8 bytes): io_write16 changes nothing.
GBA_NWS(gba_xl_io) __attribute__((noinline, target("arm"), optimize("Os"))) static int xl_io_last(gba_t *g, u32 os, u32 val, const u32 *saved, const u32 *site)   // os: off | size << 24
{
        u32 off = os & 0x00FFFFFF;
        if (off - 0xA0 < 8) { if (os >> 24 == 1) { __asm__(".space 8"); return 0; } return xl_snd_put(g, os, val, saved, site); }   // T319, T325 (the space: the code behind keeps its address)
        // T184: the serial registers (halfword or byte; a write that starts a transfer makes an event: the interpreter) and a byte into a
        // timer control: the serial library of Doom 2 and 4 Fantasticos (8 interpreter round trips per serial or timer IRQ)
        if (off - 0x210 < 0xF0 && os >> 24 == 2) {              // T206: no register there (The Lord of the Rings: 0x040002BA for IF, in every HBlank IRQ)
            IO16(g, off) = (u16)val;
            g->mem_writes++; g->epoch++;
            return 2;
        }
        bool sio = off - 0x120 < 12;
        if (sio || os >> 24 == 1) {
            if (!sio && off != 0x106 && off != 0x10A && off != 0x10E) return 0;
            u32 v = val & 0xFFFF, o = off & ~1u;
            if (os >> 24 == 1) {                                // as gba_write8
                u32 cur = gba_io_read_ns(g, 0x04000000 + o, 2);
                g->io_reads--;
                v = off & 1 ? (cur & 0xFF) | (val & 0xFF) << 8 : (cur & 0xFF00) | (val & 0xFF);
            }
            if (!sio) { u8 c = g->pf_c; bool ok = xl_timer_ctl(g, o, (u16)v, saved, site) != 0; g->pf_c = c; return ok ? 2 : 0; }
            if (o == 0x128) {
                if (g->sio_on || (!(IO16(g, 0x134) & 0x8000) && (v & 0x2081) == 0x0081)) return 0;
                sio_write(g, v);
            } else IO16(g, o) = (u16)v;
            g->mem_writes++; g->epoch++;
            return 2;
        }
        if (off == 0x204) {
            if ((val ^ IO16(g, 0x204)) & 0x5FFF) return 0;
            g->mem_writes++; g->epoch++;
            return 2;
        }
        if (off != 0x108 && off != 0x10C && !(off == 0x104 && xl_tm1_free(g))) return 0;
        {
            // TM2/TM3 reload. A running timer could overflow in the cycles
            // not yet ticked, with the old value: only when its next overflow
            // comes after this write (then the later tick sees only overflows
            // after it, which use the new value, as in the interpreter).
            u16 ctl = IO16(g, off + 2);
            if (ctl & 0x80) {
                int n = (int)(off - 0x100) >> 2;
                bool cas = (ctl & 4) || (n == 2 && (IO16(g, 0x10E) & 0x84) == 0x84);
                if (cas && ((IO16(g, 0x10E) & 0x40) || ((ctl & 4) && n != 3))) TMR_MISS(5);   // T148: cascades without an IRQ are no event
                gba_tm_flush(g);                                // T125
                u32 p = xl_pending(g, saved, site);
                if (p == ~0u) TMR_MISS(6);
                u64 rem = xl_tm_rem(g, (u32)n);
                if ((u64)p + 4 >= rem) TMR_MISS(7);
            }
            if (off == 0x108 && (IO16(g, 0x10A) & 0x80) && (IO16(g, 0x10E) & 0xC4) == 0xC4) return 1;   // TM3 counts TM2 and has the IRQ: the next event can move (T182: without the IRQ it uses the counter only)
        }
        // T181: stored here as io_write16 does it, without the sync and the next-event pass (Flash library: twice per byte of a save)
        g->tm_reload[(off - 0x100) >> 2] = (u16)val;
        g->mem_writes++; g->epoch++;
        return 2;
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
        if (p == ~0u) return 0;
        if (p >= g->next_event) { extern u32 xl_iodue; if (a - 0x04000000 < 0x400) xl_iodue = p; return 0; }   // T214: xl_due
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
            } else if (!gba_xlnodmald && !gba_xlnoiox && off >= 0xB8 && end < 0xE0 && DMA_CTL(off) &&
                       DMA_CTL(end)) {         // (T222: one channel: size <= 4)
                // v148v: DMA count/control (busy polls: DBZ 87 k exits per 300 frames). Only CPU
                // stores and DMA ends change them; no DMA end lies in the cycles not yet ticked
                // (xl_pending above: no event due), immediate DMAs end inside their store.
                // (v149a: fast mode too; the runaway was the fast-mode stall inside the helper's sync)
                io_ns = !gba_xlnoirqd;
            } else if (off == 0x005 && size == 1 && !gba_xlnoiox) {
                vc_val = IO16(g, 0x004) >> 8;    // T105: the line of the match: CPU stores only
                g->io_mask |= 1;
            } else if (((off >= 0xB0 && end < 0xE0 && !DMA_CTL(off) && !DMA_CTL(end)) || (off >= 0x210 && end < 0x300) || (off >= 0x010 && end < 0x058)) && !gba_xlnoiox) {     // T222: 0x010-0x057: display registers, mostly write-only (Inspector Gadget reads them all: 22 per frame)
                io_ns = true;                    // T206: DMA addresses: write-only (open bus, bus_site below): no time in them. Games read them back
                                                 // after the store (Dragon Ball Z - Advance Adventure: 320 exits per frame)
            } else if (!irq_regs) {          // T148: others: xl_io_rare
                if (size > 2 || gba_xlnoiox || (vc_val = xl_io_rare(g, off | size << 24, saved, site)) < 0) return 0;
            }
            else if (g->irq_lazy && off <= 0x203 && end >= 0x202 && !xl_lazy_if(g, saved, site)) return 0;   // v151g: IF may lag (timer IRQ not in IE)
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
            // v151g: IF may lag / an IE store may make a lazy timer IRQ an event: the interpreter. T114: not for IME, and not
            // for an acknowledge without the lazy timers' bits: those bits of IF are not in IE, and a later overflow sets them.
            // T179: an IE store without the lazy timers' bits changes nothing for them (Powerpuff, ISS: two per HBlank IRQ).
            if (g->irq_lazy && xl_lazy_st(g, off | size << 16, val, ie)) return 0;
            if (!gba_xlnoirqd && ((size == 2 && off != 0x20A) || (size == 4 && off == 0x200))) {
                // v148v: the store as io_write16 does it, without gba_write16's sync, brk and
                // next-event pass: no event is due in the cycles not yet ticked (xl_pending
                // above), IE/IF/IME do not move the next event (io_write16), and no IRQ becomes
                // pending (checked above). io_notify: nothing for these (on_io: DISPCNT only).
                IO16(g, 0x200) = (u16)ie; IO16(g, 0x202) = (u16)iff; IO16(g, 0x208) = (u16)ime;
                g->mem_writes++; g->epoch++;
                irq_direct = true;
            }
        } else if (!gba_xlnoiox && ((off >= 4 && end <= 5) ||
                   (size == 2 && off >= 0xBA && off <= 0xDE && (off - 0xBA) % 12 == 0 && !(val & 0x8000)))) {
            u32 p = xl_pending(g, saved, site), r10 = saved[9];    // T105
            if (p == ~0u || !xl_io_ctl(g, off, size, val, p, XL_CNT(r10))) return 0;
            irq_direct = true;
        } else if (size == 2 && (off == 0x10A || off == 0x10E || off == 0x106)) {
            return xl_timer_ctl(g, off, (u16)val, saved, site);
        } else if (!gba_xlnoiox && off >= 0xB0 && end < 0xE0 && (off - 0xB0) / 12 == (end - 0xB0) / 12
                   && (end - 0xB0) % 12 <= 9) {      // SAD, DAD, CNT_L of one channel, not CNT_H
        } else if (!gba_xlnodmax && !gba_xlnoiox && off >= 0xB8 && end < 0xE0 && (end - 0xB0) % 12 == 11 &&
                   ((size == 2 && (off - 0xB0) % 12 == 10) || (size == 4 && (off - 0xB0) % 12 == 8))) {
            dma_n = xl_dma_ok(g, off, size, val, saved[9]);    // v146c: an immediate DMA start (cold check)
            if (dma_n < 0) return 0;
        } else if (!gba_xlnoiox && size >= 2 && off >= 0x008 && end < 0x056) {
            // BG control / scroll / affine, window, mosaic, blend: plain stores
            // in the core (io_write16 default; no event input).
            // T217: gba_write16 logs them with the line of g->vcount: right only if no line end lies in the cycles not yet
            // ticked. Else the interpreter (it syncs first). xl_io4_c takes nearly all of them before.
            if (g->line_cycle + xl_pending(g, saved, site) >= XL_CYC_LINE) return 0;
            // DMA source / destination (and the 16-bit count): stored only;
            // the channel latches them when its control enables it.
        } else if (!gba_xlnodmald && !gba_xlnodisps && !gba_xlnoiox && size == 2 && off == 0x000) {
            // v148v: DISPCNT: a plain store in the core; read only at VBlank (gba_render, an event)
            // and by VRAM byte stores (the C helper, at run time). Colin McRae: 64 k exits / 300 frames.
            if (g->line_cycle + xl_pending(g, saved, site) >= XL_CYC_LINE) return 0;      // T217
        } else {                             // T177: rare ones out of line (TM2/TM3 reload, WAITCNT)
            int k = size != 4 ? xl_io_last(g, off | size << 24, val, saved, site) : 0;
            if (!k) return 0;
            irq_direct = k == 2;
        }
    } else if (r == 0x0E || r == 0x0F) {
        // 8-bit bus: 16/32-bit stores stay with the interpreter; v105: wider loads
        // read the byte repeated (gba_read16/32, as the interpreter).
        if (size != 1 && (store || gba_xlnoopen)) return 0;
        // T247: no margin before the next event (see xl_save_gate)
    } else if ((r == 0 || r == 1 || (r >= 0x10 && !gba_xlnohigh)) && (!store || r >= 0x10) && !gba_xlnoopen) {
        // v105: BIOS (protected: last BIOS fetch) and unmapped 0x01 (open bus
        // from bus_pc, set below): plain reads with no time in them (Justice
        // League Chronicles walks a list through such addresses, ~4,000 per frame).
        // v140: unmapped 0x10-0xFF too (the same list walk runs on past the save
        // region: 2.4 M interpreted passes in 600 frames). Their time is the
        // region (r & 15) one, as t_data: the save-region margin check too.
        if (r >= 0x10) {                 // (own path: the common one stays as before v140)
            return xl_io_high(g, a, size | (u32)store << 3, site);
        }
    } else if (r >= 0x0A && r <= 0x0D && !store && !gba_xlnocart) {
        // v151b: Game Pak WS1/WS2 loads (WS0 0x08/0x09 has the stub's own path): value
        // and time as the interpreter's gba_read*: past the ROM end the open-bus value
        // (address / 2), time t_data of region r as below. Not the EEPROM chip (0x0D of
        // an EEPROM game: serial state). Xploder Advance: a strlen over 0x0B3Cxxxx (past
        // its 128 KB ROM) left native code at every byte (99 % interpreted, 5.8 fps).
        if (r == 0x0D && g->save_type == GBA_SAVE_EEPROM && size != 4) return 0;   // T206: a word: not the chip (cart_read32; Justice League Chronicles: 3,700 exits per frame)
    } else if (r < 5 || r > 7) {
        return 0;
    }
    if (!store && !gba_xlnobuspc) g->bus_site = (u32)(uintptr_t)site;   // v109: bus_pc resolved when used (gba_bus_fix)
    if (store) {
        if (irq_direct) { }
        else if (__builtin_expect(dma_n >= 0, 0)) {
            u32 cnt = XL_CNT(saved[9]), rem0 = g->next_event - (g->tick_pending + g->ins_pending + g->xl_used + cnt);
            dma_c = xl_dma_store(g, a, size, val);   // v146c
            if ((size == 4 ? val >> 16 : val) & 0x3000) xl_ne_cut(g, cnt, rem0);   // T105
        }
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
// v152e: odsi_xl_io (xl_io.s) calls this instead of gba_xl_io while g->hbl_lazy is set
// (v152d had the check in gba_xl_io: +0x94 bytes there, its NWRAM layout moved).
GBA_WARM __attribute__((used)) u64 gba_xl_io_hbl(gba_t *g, u32 a, const u32 *saved, const u32 *site)
{
    u32 p = xl_pending(g, saved, site);
    if (p != ~0u && xl_hbl_lim(g, ~0u) <= p) return 0;                 // v152d (review E3): the interpreter
    return gba_xl_io(g, a, saved, site);
}
// T104: g->xl_evl for the native code that runs now: one compare (xl_evl - used > 0) tells an I/O thunk that no event
// is due in the cycles not yet ticked and that no lazy state (HBlank DMA, timer IRQ flags) or prefetch credit is live.
// Set before each native run and after each C I/O access (it can sync).
static inline __attribute__((always_inline)) void evl_set(gba_t *g)
{
#ifndef ODSI_DEV
    s32 e = (s32)(g->next_event - g->tick_pending - g->ins_pending - g->xl_used);
    if (g->next_event >= 0x40000000u || e > 0x7FFF) e = 0x7FFF;
#if XL_BIAS
    if (e < -0x7FFF || (g->hbl_lazy | g->pf_live)) e = (s32)0x80000000;   // T139: never "before the event"
    else { e = (s32)((u32)e << 16); if (g->irq_lazy) e--; }
    g->xl_evl = (u32)e;
    return;
#endif
    if (e < 0 || (g->hbl_lazy | g->pf_live)) e = 0;
    e <<= 16;
    if (g->irq_lazy && e) e--;                               // T124: bit 0: lazy timer IRQ flags: only for the IRQ register thunks
    g->xl_evl = (u32)e;
#endif
}
__attribute__((section(".itcm.text.xlio"), noinline, target("arm"), optimize("O2"))) static void xl_evl_set(gba_t *g) { evl_set(g); }
#if XL_BIAS
// T139: xl_ne_cut moved the end of the run: the caller adds the cost (high word) to r10. A miss: r10 stays, so xl_used goes back.
__attribute__((section(".nwram.text.rs_irq"), noinline)) static u64 xl_shift_fix(gba_t *g, u64 r)      // T223: was main RAM (170 cycles for 14 instructions; Need for Speed 41 per frame)
{
    u32 d = xl_shift; xl_shift = 0;
    if ((u32)r) return r + ((u64)d << 32);
    g->xl_used += d;
    return r;
}
#endif
// T213: small Thumb code: ~6,000 cycles per frame in 3.5 KB; the ITCM left over holds the hottest translated blocks (~70 cycles per frame and byte)
__attribute__((section(".itcm.text.xlio"), used, noinline, target("thumb"), optimize("Os"))) u64 gba_xl_io(gba_t *g, u32 a, const u32 *saved, const u32 *site)   // T146: was ITCM
{
#ifdef ODSI_DEV
    u8 brk0 = g->brk;
#endif
#ifdef ODSI_DEV
    u32 xio_t0 = cpuGetTiming();
#endif
    u64 r = xl_io_do(g, a, saved, site);
#if XL_BIAS
    if (__builtin_expect(xl_shift, 0)) r = xl_shift_fix(g, r);
#endif
    xl_evl_set(g);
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
#ifdef ODSI_DEV
u32 gba_xlnoirqf;                       // A/B XLNOIRQF: IE/IF/IME accesses through the C helper (before v149e)
#else
#define gba_xlnoirqf 0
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

// The dirty byte is at (gba_rdirty - (EWRAM >> 8)) + (host >> 8).
// EWRAM is 256-aligned. r12 = g supplies the zero byte. The short form
// uses the store's shifted offset and leaves the base intact.
static inline __attribute__((always_inline)) bool short_ram(void) { return !(gba_astra4_off & 8); }   // T89: stays inline (a veneer moved the others)
// T95: one base per region (reg: 0 IWRAM, 1 EWRAM): the arrays are in DTCM / NWRAM.
static u32 mark_base(u32 reg)
{
    return (u32)(uintptr_t)(reg ? gba_rdirty : gba_rdirty_iw) - ((u32)(uintptr_t)(reg ? tg->ewram : tg->iwram) >> 8)
           - (short_ram() ? 0u : (u32)(uintptr_t)tg);
}
static u32 rm_lit_at;
static void rm_lit(void)
{
    rm_lit_at = cn;
    E(mark_base(0)); E(mark_base(1));
}
static void emit_mark(u32 x, u32 h, u32 reg)
{
    if (!rm_ok) return;
    E(0xE51F0000 | (x << 12) | ((cn + 2 - rm_lit_at - reg) * 4));    // ldr rX, [pc, #-off]  (lit)
    if (short_ram()) {
        E(0xE7C0C420 | (x << 16) | h);                        // strb r12, [rX, rH, lsr #8]
        return;
    }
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
// effect (xl_wsink[0]). Flash stores: the helper. Go! Go! Beckham [E] (EEPROM) reads
// and writes 0x0E000000 ~3,000 times per frame each.
// Entered from the dispatch (r11 >> 24 == 0x0E); out: branch to ret / jr
// (r11 = host), or the helper jump (r0 free: odsi_xl_io reads r11).
static void emit_save_access(bool load, u32 jr_at, u32 ret_at)
{
#ifndef ODSI_DEV
    if (load) {                         // T235: the code is in NWRAM (rs_sv_code); sv_tr: the way there for a site in ITCM (too far for a BL)
        extern const u32 rs_svgate[1], rs_svf[1], rs_svs[1], *sv_tr;
        E(0xE51FF004); E((u32)(uintptr_t)rs_svgate);                    // ldr pc, [pc, #-4]
        sv_tr = cb + cn; E(0xE51FF004); E((u32)(uintptr_t)(tg->save_type == GBA_SAVE_SRAM ? rs_svs : rs_svf));
        return;
    }
#endif
    if (load) {                         // T163
        E(0xE92D500E);                  // stmfd sp!, {r1-r3, r12, lr}
        E(0xE1A0000C);                  // mov r0, r12       (g)
        E(0xE1A0100A);                  // mov r1, r10       (counts)
        E(0xE1A0200E);                  // mov r2, lr        (site)
        E(0xE1A0300B);                  // mov r3, r11       (address)
        E(0xE59FC000);                  // ldr r12, [pc]
        E(0xEA000000);                  // b over
        E((u32)(uintptr_t)xl_save_gate_ld);
        E(0xE12FFF3C);                  // blx r12
        E(0xE8BD500E);                  // ldmfd sp!, {r1-r3, r12, lr}
        E(0xE3500000);                  // cmp r0, #0
        E(0x059CF000 | OFF_XLIO);       // ldreq pc, [r12, #xl_io]
        E(0xE1A0B000);                  // mov r11, r0
        save_time(true);
        E(b_word(0xE, cn, ret_at));
        return;
    }
    E(0xE52D1004);                      // str r1, [sp, #-4]!
    E(0xE92D500E);                      // stmfd sp!, {r1-r3, r12, lr}
    E(0xE1A0000C);                      // mov r0, r12       (g)
    E(0xE1A0100A);                      // mov r1, r10       (counts)
    E(0xE1A0200E);                      // mov r2, lr        (site)
    E(0xE59F3000);                      // ldr r3, [pc]
    E(0xEA000000);                      // b over
    E((u32)(uintptr_t)xl_save_gate_st);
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
#ifndef ODSI_DEV
    extern const u32 rs_ssf[1], rs_sss[1], *ss_tr;
    ss_tr = cb + cn; E(0xE51FF004); E((u32)(uintptr_t)(tg->save_type == GBA_SAVE_SRAM ? rs_sss : rs_ssf));     // T235: as sv_tr
#endif
}

// v152b (review E5): r11 (canonical RAM address) in [xl_lo, xl_hi): a store into the
// running block's own code: miss (exit before it). r0 free. 6 words.
static void emit_smc_chk(u32 *fx, int *nf)
{
    E(0xE59C0000 | OFF_XLLO);           // ldr r0, [r12, #xl_lo]
    E(0xE15B0000);                      // cmp r11, r0
    u32 bok = cn; E(0);                 // bcc ok
    E(0xE59C0000 | OFF_XLHI);           // ldr r0, [r12, #xl_hi]
    E(0xE15B0000);                      // cmp r11, r0
    fx[(*nf)++] = 0x30000000 | cn; E(0);                 // bcc miss
    cb[bok] = b_word(0x3, bok, cn);
}

static u32 *cart_byte_word;              // set by emit_stub, filled at arena_reset
u32 gba_astra_dispatch_off GBA_DTCMB;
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
    // T150: a store there: the GBA drops the low address bits (below; SSX Tricky's decompressor: strh at odd addresses, 4,000 per
    // frame, and the interpreter went on from each of them to the end of the block).
    u32 bodd = 0;
    if (amask && !(load && amask == 3 && !gba_xlnoopen)) { E(0xE31B0000 | amask); if (load) fx[nf++] = 0x10000000 | cn; else bodd = cn; E(0); }   // tst r11, #m ; bne miss
    E(0xE1A00C2B);                      // mov r0, r11, lsr #24
    bool vid = !gba_xlnovid && (load || amask);
    bool sav = !amask && !gba_xlnosavest && !gba_xlnoio;
    bool indexed = !gba_astra_off && !gba_astra_dispatch_off && !gba_xlnoio;
    u32 biw = 0, bew = 0, bvid[3] = {0}, bhit = 0, bsav = 0;
    u32 table = 0, io = 0, last = load ? 9 : vid ? 7 : 3;
    if (indexed) {
        // Keep the entire high byte. Addresses above the table still
        // take the save check (byte only) and the existing I/O path.
        E(0xE3500000 | last);           // cmp r0, #last
        E(0x979FF100);                  // ldrls pc, [pc, r0, lsl #2]
        io = cn;
        E(0xE59CF000 | OFF_XLIO);
        table = cn;
        for (u32 k = 0; k <= last; k++) E(0);
        if (sav) {
            cb[io] = b_word(0xE, io, cn);
            E(0xE350000E);
            bsav = cn; E(0);
#ifndef XLB_HOST
            // Only indexed byte loads with high byte >= 10 reach here.
            // Low regions jump directly to io. LDRB and LDRSB both
            // consume one byte at [r11], with the sign handled at the site.
            bool cart = load && !gba_xlnocart && !(gba_astra2_off & 1);
#ifdef ODSI_DEV
            if (gba_xlverify || gba_xlnokio || gba_xlnoiox) cart = false;
#endif
            if (cart) {
                if (gba_astra4_off & 32) E(0xE59CF000 | OFF_XLIO);
                else E(0xE51FF004);
                cart_byte_word = cb + cn;
                E(0);
            }
#endif
            io = cn;
            E(0xE59CF000 | OFF_XLIO);
        }
    } else {
        E(0xE3500003); biw = cn; E(0);
        E(0xE3500002); bew = cn; E(0);
        if (vid) for (int k = 0; k < 3; k++) {
            E(0xE3500005 + (u32)k); bvid[k] = cn; E(0);
        }
        if (sav) { E(0xE350000E); bsav = cn; E(0); }
        if (load) {
            E(0xE2400008);
            E(0xE3500001);
            if (gba_xlnoio) { fx[nf++] = 0x80000000 | cn; E(0); }
            else E(0x859CF000 | OFF_XLIO);
        } else if (gba_xlnoio) {
            fx[nf++] = 0xE0000000 | cn; E(0);
        } else E(0xE59CF000 | OFF_XLIO);
    }
    u32 rom = cn;
    if (load) {                         // Game Pak WS0 (0x08/0x09)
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
    }
    u32 iw = cn;
    if (!load) {                        // v152b (review E5): a store into the running block's own code leaves before
        E(0xE3CBB8FF);                  // bic r11, r11, #0xFF0000   it, also through a RAM mirror: the check on the
        E(0xE3CBBC80);                  // bic r11, r11, #0x8000     canonical address (here, not before the region
        emit_smc_chk(fx, &nf);          // dispatch: video / I/O / save stores skip it)
    }
    ldr_g(0, OFF_IWRAM);
    E(0xE1A0B88B);                      // mov r11, r11, lsl #17
    E(0xE080B8AB);                      // add r11, r0, r11, lsr #17
    stub_time(1 + I, pf, false);
    if (!load) emit_mark(0, 11, 0);     // written-page mark (r0 is free here)
    u32 biwhit = cn; E(0);              // b hit
    u32 ew = cn;
    if (!load) {
        E(0xE3CBB8FC);                  // bic r11, r11, #0xFC0000
        emit_smc_chk(fx, &nf);
    }
    ldr_g(0, OFF_EWRAM);
    E(0xE1A0B70B);                      // mov r11, r11, lsl #14
    E(0xE080B72B);                      // add r11, r0, r11, lsr #14
    stub_time((amask == 3 ? 6 : 3) + I, pf, false);
    if (!load) emit_mark(0, 11, 1);
    u32 hit = cn;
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
            u32 r = 5 + (u32)k, lit = cn;
            const bool vmk = r == 6 && !load && rm_ok && short_ram();
            if (vmk) { E((u32)(uintptr_t)gba_vmark); E((u32)(uintptr_t)tg->vram); }
            vat[k] = cn;
            if (vmk) {                  // T111: one byte mark (was: a bit in vram_dirty, 14 instructions; 4600 stores per frame in NFS MW)
                E(0xE1A0B78B);          // mov r11, r11, lsl #15
                E(0xE1A0B7AB);          // mov r11, r11, lsr #15   (o = a & 0x1FFFF)
                E(0xE35B0B60);          // cmp r11, #0x18000
                E(0x224BB902);          // subhs r11, r11, #0x8000
                E(0xE51F0000 | (cn + 2 - lit) * 4);          // ldr r0, [pc, #-off]   (gba_vmark)
                E(0xE7C0C52B);          // strb r12, [r0, r11, lsr #10]
                E(0xE51F0000 | (cn + 2 - lit - 1) * 4);      // ldr r0, [pc, #-off]   (g->vram)
                E(0xE080B00B);          // add r11, r0, r11
            } else if (r == 6) {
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
    if (bodd) {
        cb[bodd] = b_word(0x1, bodd, cn);
        E(0xE35B0408);                  // cmp r11, #0x08000000
        E(0x33CBB000 | amask);          // biclo r11, r11, #m
        E(b_word(0x3, cn, bodd + 1));   // blo back   (else: the save memory rotates bytes: miss)
    }
    u32 miss = cn;
    E(0xE49D0004);
    E(0xE128F000);
    E(0xE49D0004);
    E(0xE1A0F00E);                      // mov pc, lr
    if (indexed) {
        if (ovf) return;
        for (u32 k = 0; k <= last; k++) {
            u32 dst = k == 2 ? ew : k == 3 ? iw : k >= 8 ? rom :
                      vid && k >= 5 ? vat[k - 5] : io;
            cb[table + k] = (u32)(uintptr_t)(cb + dst);
        }
    } else {
        cb[biw] = b_word(0x0, biw, iw);
        cb[bew] = b_word(0x0, bew, ew);
        if (vid) for (int k = 0; k < 3; k++) cb[bvid[k]] = b_word(0x0, bvid[k], vat[k]);
    }
    if (load) cb[bhit] = b_word(0xE, bhit, hit);
    cb[biwhit] = b_word(0xE, biwhit, hit);
    for (int i = 0; i < nf; i++) {
        u32 at = fx[i] & 0xFFFFFF;
        cb[at] = b_word(fx[i] >> 28, at, miss);
    }
}

u32 gba_astra_bias_off GBA_DTCMB;
static bool fast_bias(void) { return !gba_astra_off && !gba_astra_bias_off; }

// Both outcomes of the computed branch skip the word before the fallback.
// For a canonical RAM hit, (host base - guest base) + address is exact.
// The buffers stay fixed from gba_mem_alloc through the run.
static u32 fast_literal(u32 reg)
{
    if (!fast_bias() || reg > 1) return 0xE1A00000;
    return reg ? (u32)(uintptr_t)tg->ewram - 0x02000000u
               : (u32)(uintptr_t)tg->iwram - 0x03000000u;
}

static void fast_ram_hit(u32 reg, u32 cost)
{
    if (fast_bias()) {
        E(0xE51F0010);                  // ldr r0, [pc, #-16] (fast_literal)
        E(0xE28AA800 | cost);           // independent of the load
        E(0xE080B00B);                  // add r11, r0, r11
    } else {
        ldr_g(0, reg ? OFF_EWRAM : OFF_IWRAM);
        E(reg ? 0xE1A0B70B : 0xE1A0B88B);
        E(reg ? 0xE080B72B : 0xE080B8AB);
        E(0xE28AA800 | cost);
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
    E(fast_literal(reg));
    E(0xEA000000 | (((s32)((full + 1) - (cb + cn + 2))) & 0x00FFFFFF));   // b full stub (r0 pushed)
}

static void emit_ldf(u32 reg, u32 amask, const u32 *full)
{
    // As in emit_stub, legacy ARM LDR rotates an unaligned word in place.
    bool rotate = fast_bias() && amask == 3 && !gba_xlnoopen;
    emit_fast_prefix(reg, rotate ? 0 : amask, full);
    u32 jat = 0;
    if (reg < 2) {
        fast_ram_hit(reg, reg ? (amask == 3 ? 7 : 4) : 2);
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
        u32 D = (amask == 3 ? tg->tn32[8] : tg->tn16[8]) + 1;
        E(0xE28AA800 | D);
    }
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
    fast_ram_hit(reg, reg ? (amask == 3 ? 6 : 3) : 1);
    emit_mark(0, 11, reg);              // written-page mark (r0 free, flags untouched)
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
    E(fast_literal(reg));
    u32 bfb = cn; E(0);                 // b fallback
    u32 D = (reg ? (amask == 3 ? 6 : 3) : 1) + (u32)load;
    fast_ram_hit(reg, D);
    if (pf) {
        E(0xE5DC0000 | OFF_PFC);        // ldrb r0, [r12, #pf_c]
        E(0xE2800000 | D);              // add r0, r0, #D
        E(0xE2401000 | tg->pf_cap0);    // sub r1, r0, #cap
        E(0xE0011FC1);                  // and r1, r1, r1, asr #31
        E(0xE2810000 | tg->pf_cap0);    // add r0, r1, #cap       (min(c + D, cap))
        E(0xE5CC0000 | OFF_PFC);        // strb r0, [r12, #pf_c]
    }
    if (!load) emit_mark(0, 11, reg);   // written-page mark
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
// v152b (review E5): a range store [r11, r11 + bytes) overlapping the running block's
// code [xl_lo, xl_hi) (r11 canonical): miss1. r0, r1 free. Returns the bhi word to patch.
static u32 emit_rsmc_chk(void)
{
    E(0xE59C0000 | OFF_XLHI);           // ldr r0, [r12, #xl_hi]
    E(0xE15B0000);                      // cmp r11, r0
    u32 bok = cn; E(0);                 // bcs ok   (starts at/after the code end)
    E(0xE59E1000);                      // ldr r1, [lr]  (bytes)
    E(0xE08B1001);                      // add r1, r11, r1
    E(0xE59C0000 | OFF_XLLO);           // ldr r0, [r12, #xl_lo]
    E(0xE1510000);                      // cmp r1, r0
    u32 b = cn; E(0);                   // bhi miss1 (ends after the code start)
    cb[bok] = b_word(0x2, bok, cn);
    return b;
}

// Keep the byte count in r1 through the two dirty marks. A word
// takes one IWRAM cycle or six EWRAM cycles. Add the load cycle here
// so that ROM and video keep their own timing.
static void short_range(bool ew, bool load, u32 *smc, u32 *wrap)
{
    if (!load) {
        E(ew ? 0xE3CBB8FC : 0xE3CBB8FF);     // canonicalize before the overlap test
        if (!ew) E(0xE3CBBC80);
        *smc = emit_rsmc_chk();
    }
    E(0xE59E1000);                           // ldr r1, [lr]
    E(ew ? 0xE1A0B70B : 0xE1A0B88B);        // mov r11, r11, lsl #14/17
    E(ew ? 0xE081072B : 0xE08108AB);        // add r0, r1, r11, lsr #14/17
    E(ew ? 0xE3500701 : 0xE3500902);        // cmp r0, #region_size
    *wrap = cn; E(0);                        // bhi miss1
    ldr_g(0, ew ? OFF_EWRAM : OFF_IWRAM);
    if (ew) {
        E(0xE08AA801);                       // add r10, r10, r1, lsl #16
        E(0xE08AA781);                       // add r10, r10, r1, lsl #15
    } else E(0xE08AA701);                    // add r10, r10, r1, lsl #14
    E(ew ? 0xE080B72B : 0xE080B8AB);        // add r11, r0, r11, lsr #14/17
    if (load) E(0xE28AA801);
}

static void emit_mark2(u32 reg)              // first and last byte of a range store (r11 = host, r1 = bytes)
{
    emit_mark(0, 11, reg);
    E(0xE08B1001);                           // add r1, r11, r1
    E(0xE2411001);                           // sub r1, r1, #1
    E(0xE7C0C421);                           // strb r12, [r0, r1, lsr #8]
}
static void emit_rstub(bool load, bool pf)
{
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE10F0000);                      // mrs r0, cpsr
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE31B0003);                      // tst r11, #3
    u32 bal = cn; E(0);                 // bne miss
    E(0xE52D1004);                      // str r1, [sp, #-4]!
    u32 bsmc[2] = { 0, 0 };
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
    u32 iw = cn, ew, bm2, bm3, bh, hit;
    if (short_ram() && !pf) {
        short_range(false, load, &bsmc[0], &bm2);
        if (!load && rm_ok) emit_mark2(0);
        bh = cn; E(0);
        ew = cn;
        short_range(true, load, &bsmc[1], &bm3);
        if (!load && rm_ok) emit_mark2(1);
        hit = cn;
    } else {
        if (!load) {                        // v152b (review E5): the running block's code, also through a RAM mirror
            E(0xE3CBB8FF);                  // bic r11, r11, #0xFF0000
            E(0xE3CBBC80);                  // bic r11, r11, #0x8000
            bsmc[0] = emit_rsmc_chk();
        }
        E(0xE1A0088B);                      // mov r0, r11, lsl #17
        E(0xE1A008A0);                      // mov r0, r0, lsr #17
        E(0xE59E1000);                      // ldr r1, [lr]
        E(0xE0800001);                      // add r0, r0, r1
        E(0xE3500902);                      // cmp r0, #0x8000
        bm2 = cn; E(0);                 // bhi miss1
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
        bh = cn; E(0);                  // b hit
        ew = cn;
        if (!load) {
            E(0xE3CBB8FC);                  // bic r11, r11, #0xFC0000
            bsmc[1] = emit_rsmc_chk();
        }
        E(0xE1A0070B);                      // mov r0, r11, lsl #14
        E(0xE1A00720);                      // mov r0, r0, lsr #14
        E(0xE59E1000);                      // ldr r1, [lr]
        E(0xE0800001);                      // add r0, r0, r1
        E(0xE3500701);                      // cmp r0, #0x40000
        bm3 = cn; E(0);                 // bhi miss1
        u32 bewt = cn; E(0);                // b ew timing
        u32 ewbase = cn;
        ldr_g(0, OFF_EWRAM);
        E(0xE1A0B70B);                      // mov r11, r11, lsl #14
        E(0xE080B72B);                      // add r11, r0, r11, lsr #14
        hit = cn;
        if (!load && rm_ok) {               // written-page marks: first and last byte of the range
            ovf = true;                     // T95: this form (A/B switch, prefetch) does not know the region here
        }
        cb[biwt] = b_word(0xE, biwt, tim);
        cb[bewt] = b_word(0xE, bewt, ewt);
        cb[btoew] = b_word(0x1, btoew, ewbase);
    }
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
    for (int k = 0; k < 2; k++) if (bsmc[k]) cb[bsmc[k]] = b_word(0x8, bsmc[k], miss1);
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
// v149e: IE/IF/IME accesses (0x04000200/202/208) in emitted code: the kio routine's
// branch (entry state as the VCOUNT path: r11 = GBA address, r12 = g, lr = the miss
// word, the access after it; [sp] = saved CPSR, [sp, #4] = saved r0). It does what
// xl_io_do does for them, with the same checks: budget, no prefetch state, no event due
// at this access, strh rd (rd <= 9) to 0x200/0x202/0x208 (no IRQ may become pending
// with CPSR I clear), ldrh 0x200/0x202/0x208, ldr 0x200 (gba_io_read_ns: no sync);
// all else (0x20A, other forms): the C helper. IRQ-bound games do ~2,000 of these per
// frame (v149d DEV: about 1/4 of all helper calls, the C path 11-13 % of the time).
// The code: src/tools/xlasm/irqregs.s (arm-none-eabi-as, objcopy -O binary; the
// offsets there are checked below). Patched: branches to the last word (generic),
// the literal (&xl_sink), the data costs (markers add r10, #1/2/3 << 16), bus_site.
_Static_assert(offsetof(gba_t, io) == 0x9a4 && offsetof(gba_t, cpsr) == 0x40 && offsetof(gba_t, epoch) == 0xf4 && offsetof(gba_t, mem_writes) == 0xf8 && offsetof(gba_t, io_reads) == 0xfc && offsetof(gba_t, pf_live) == 0x87 && offsetof(gba_t, bus_site) == 0xec && offsetof(gba_t, jit_dyn_lim) == 0x104 && offsetof(gba_t, xl_used) == 0xb4 && offsetof(gba_t, tick_pending) == 0x16a4 && offsetof(gba_t, next_event) == 0x16a8 && offsetof(gba_t, ins_pending) == 0x16b0, "irqregs.s offsets");
_Static_assert(offsetof(gba_t, irq_lazy) == 0x16BA && offsetof(gba_t, hbl_lazy) == 0x16BB, "irqregs.s: irq_lazy, hbl_lazy at 0x16BA (halfword)");
static const u32 irqregs_code[132] = {
    0xE59C0104, 0xE040000A, 0xE040080A, 0xE3500000, 0xBA00007D, 0xE5DC0087,
    0xE3500000, 0x1A00007A, 0xE28C0C16, 0xE1D00BBA, 0xE3500000, 0x1A000076,
    0xE92D03FE, 0xE59E1000, 0xE1A02C21, 0xE35200EA, 0x1A00006E, 0xE1A01401,
    0xE08E1341, 0xE2811008, 0xE1A0280A, 0xE1A02822, 0xE082284A, 0xE5913000,
    0xE3C300FF, 0xE22004E2, 0xE220088A, 0xE2300A0A, 0x020300FF, 0x00822000,
    0x05B13004, 0xE3C300FF, 0xE22004E2, 0xE220088A, 0xE2300B2A, 0x020300FF,
    0x00822000, 0xE28C1A01, 0xE59106A4, 0xE0822000, 0xE59106B0, 0xE0822000,
    0xE59C00B4, 0xE0822000, 0xE59106A8, 0xE1520000, 0x2A000050, 0xE59E1004,
    0xE24B0301, 0xE2406C02, 0xE28C5C0B, 0xE28550A4, 0xE3C12A0F, 0xE1A03621,
    0xE203300F, 0xE22244E1, 0xE22448CB, 0xE23440B0, 0x0A000007, 0xE22244E1,
    0xE22448DB, 0xE23440B0, 0x0A000029, 0xE22244E5, 0xE234489B, 0x0A00002E,
    0xEA00003C, 0xE3530009, 0x8A00003A, 0xE356000A, 0x0A000038, 0xE2534001,
    0x459D4028, 0x579D4104, 0xE1A04804, 0xE1A04824, 0xE1D570B0, 0xE1D580B2,
    0xE1D590B8, 0xE3560000, 0x01A07004, 0xE3560002, 0x01C88004, 0xE3560008,
    0x01A09004, 0xE3190001, 0x0A000005, 0xE0070008, 0xE3D00903, 0x0A000002,
    0xE59C0040, 0xE3100080, 0x0A000022, 0xE1C570B0, 0xE1C580B2, 0xE1C590B8,
    0xE59C00F8, 0xE2800001, 0xE58C00F8, 0xE59C00F4, 0xE2800001, 0xE58C00F4,
    0xE28AA801, 0xE59FB064, 0xEA000011, 0xE356000A, 0x0A000014, 0xE19540B6,
    0xE59C00FC, 0xE2800001, 0xE58C00FC, 0xE28AA802, 0xEA000006, 0xE3560000,
    0x1A00000C, 0xE5954000, 0xE59C00FC, 0xE2800002, 0xE58C00FC, 0xE28AA803,
    0xE58CE0EC, 0xE59FB01C, 0xE58B4000, 0xE8BD03FE, 0xE49D0004, 0xE128F000,
    0xE49D0004, 0xE28EF004, 0xE8BD03FE, 0xEA000000, 0x00000000, 0xE1A00000 };
// irqregs.s with --defsym LAZYIF=1: words 10..36.
// The short pending-cycle calculation frees space for the timer guards.
u32 gba_native_if_old;
static const u32 lazy_if_code[27] = {
    0xE3500000, 0x1A000004, 0xE92D03FE, 0xE1A0280A, 0xE1A02822, 0xE082284A,
    0xEA000013, 0xE92D03FE, 0xE28C8C0B, 0xE1D88AB6, 0xE2088078, 0xE1D081A8,
    0x1A000068, 0xE59E1004, 0xE3110601, 0x1AFFFFF2, 0xE31B0002, 0x0A000063,
    0xE2011A0F, 0xE3510A09, 0x8A000060, 0xE2511A01, 0x459D4028, 0x579D4521,
    0xE1140180, 0x1A00005B, 0xEAFFFFE7,
};
// T104: direct IRQ register accesses. An access to IE, IF or IME went stub -> kio -> irqregs: ~150 cycles, up to 2,000
// times per frame (each interrupt handler: ISS 13 % of its time). The first run of such a site points its BL to a
// shared routine in ITCM (io_patch): 16-bit stores (one entry per host register), 16-bit loads, the 32-bit load of IE | IF.
// It tests the address, one limit (g->xl_evl) and "no IRQ becomes pending", and does what irqregs does. Any other
// case: the full stub as before. irqregs itself is rare now: in NWRAM (iot_area).
#define IOT_WORDS 136
_Static_assert(sizeof irqregs_code / 4 - 1 + 2 <= IOT_WORDS, "irqregs does not fit in iot_area");
static u32 iot_area[IOT_WORDS] __attribute__((section(".nwend"), aligned(32)));
static u32 *io_st0, *io_ld2, *io_ld4, *io_word;
// T223: IE / IF / IME accesses that the routines of io_emit decline: code in the ROM with prefetch (its credit: pf_c), stores of a register
// without a DSi register (ldr lr, [r12, #reg] ; strh lr, [r11]), loads. Before: xl_io_do, 440-530 cycles each (The Simpsons - Road Rage 201 per frame,
// Final Fantasy VI 171, Super Monkey Ball Jr 114: its timer 0 has the IRQ on, but not in IE). Same checks and effects as xl_io_do. One entry for all forms: it reads the instruction.
_Static_assert(offsetof(gba_t, io) == 0x9a4 && offsetof(gba_t, tn16) == 0x44 && offsetof(gba_t, tn32) == 0x64 && offsetof(gba_t, pf_c) == 0x85 && offsetof(gba_t, pf_live) == 0x87 && offsetof(gba_t, pf_cap0) == 0x88 &&
               offsetof(gba_t, irq_lazy) == 0x16BA && offsetof(gba_t, hbl_lazy) == 0x16BB && offsetof(gba_t, tick_pending) == 0x16A4 && offsetof(gba_t, next_event) == 0x16A8 && offsetof(gba_t, ins_pending) == 0x16B0 &&
               offsetof(gba_t, xl_used) == 0xb4 && offsetof(gba_t, epoch) == 0xf4 && offsetof(gba_t, mem_writes) == 0xf8 && offsetof(gba_t, io_reads) == 0xfc && offsetof(gba_t, io_mask) == 0x108 &&
               offsetof(gba_t, bus_site) == 0xec && offsetof(gba_t, cpsr) == 0x40, "rs_irq offsets");
#ifndef ODSI_DEV
extern const u32 rs_irq[1];
__asm__(".pushsection .nwram.text.rs_irq, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_irq\n"
    "rs_irq:\n push {r0, lr}\n push {r1-r9}\n mrs r1, cpsr\n"
    "    add r6, r12, #0x1600\n ldrh r2, [r6, #0xba]\n ldr r3, [r6, #0xa4]\n ldr r4, [r6, #0xb0]\n ldr r5, [r6, #0xa8]\n ldr r7, [r12, #0xb4]\n"
    "    ldr r0, [lr, #4]\n add r3, r3, r4\n add r3, r3, r7\n mov r4, r10, lsl #16\n add r3, r3, r4, lsr #16\n add r3, r3, r10, asr #16\n"
    "    cmp r2, #0x100\n bhs 8f\n cmp r3, r5\n bhs 8f\n mov r6, r2, lsl #3\n"      // lazy HBlank DMA; an event due before this access; r6 = the IF bits of lazy timers (their IRQ on, not in IE)
    "    sub r8, r11, #0x04000000\n subs r8, r8, #0x200\n cmpne r8, #2\n cmpne r8, #8\n bne 8f\n"
    "    ldr r5, =0xe1cb00b0\n bic r2, r0, #0xf000\n cmp r2, r5\n beq 1f\n"
    "    add r5, r5, #0x100000\n cmp r2, r5\n moveq r7, #1\n beq 4f\n"
    "    ldr r5, =0xe59b0000\n cmp r2, r5\n bne 2f\n cmp r8, #0\n bne 8f\n mov r7, #2\n b 4f\n"
    // the value: of the miss entry's register (r0-r9: on the stack), or of g->r
    "1:  mov r4, r0, lsr #12\n and r4, r4, #15\n cmp r4, #9\n bhi 8f\n subs r4, r4, #1\n movmi r4, #9\n ldr r0, [sp, r4, lsl #2]\n add r9, lr, #8\n b 3f\n"
    "2:  ldr r2, [lr, #8]\n ldr r5, =0xe1cbe0b0\n cmp r2, r5\n bne 8f\n mov r4, r0, lsr #8\n ldr r5, =0xe59ce0\n cmp r4, r5\n bne 8f\n"
    "    and r0, r0, #0xff\n ldr r0, [r12, r0]\n add r9, lr, #12\n"
    // store: r2 = IE | IF << 16, r3 = IME after it
    "3:  add r5, r12, #0xb00\n ldr r2, [r5, #0xa4]\n ldrh r3, [r5, #0xac]\n mov r0, r0, lsl #16\n cmp r8, #2\n movhi r3, r0, lsr #16\n biceq r2, r2, r0\n"
    "    movlo r2, r2, lsr #16\n movlo r2, r2, lsl #16\n orrlo r2, r2, r0, lsr #16\n"
    "    moveq r4, r0, lsr #16\n movne r4, #0\n orr r4, r4, r2\n cmp r8, #8\n tstne r4, r6\n bne 8f\n"          // as xl_lazy_st: the new IE or the acknowledged bits touch a lazy timer
    "    tst r3, #1\n tstne r2, r2, lsr #16\n ldrne r4, [r12, #0x40]\n eorne r4, r4, #0x80\n tstne r4, #0x80\n bne 8f\n"    // an IRQ would be pending
    "    str r2, [r5, #0xa4]\n strh r3, [r5, #0xac]\n ldr r2, [r12, #0xf4]\n ldr r4, [r12, #0xf8]\n add r2, r2, #1\n add r4, r4, #1\n str r2, [r12, #0xf4]\n str r4, [r12, #0xf8]\n"
    "    ldrb r3, [r12, #0x48]\n b 5f\n"
    // load: r7 = halfwords
    "4:  cmp r6, #0\n beq 7f\n cmp r7, #2\n cmpne r8, #2\n beq 8f\n"                // IF may lag (lazy timer)
    "7:  ldr r2, [r12, #0xfc]\n ldr r3, [r12, #0x108]\n add r2, r2, r7\n orr r3, r3, #4\n str r2, [r12, #0xfc]\n str r3, [r12, #0x108]\n str lr, [r12, #0xec]\n"
    "    add r11, r12, #0xb00\n add r11, r11, #0xa4\n add r11, r11, r8\n cmp r7, #2\n ldrneb r3, [r12, #0x48]\n ldreqb r3, [r12, #0x68]\n add r3, r3, #1\n add r9, lr, #4\n"
    // the time, the prefetch credit
    "5:  ldrb r2, [r12, #0x87]\n add r10, r10, r3, lsl #16\n str r9, [sp, #40]\n cmp r2, #0\n beq 6f\n"
    "    ldrb r2, [r12, #0x85]\n ldrb r4, [r12, #0x88]\n add r2, r2, r3\n cmp r2, r4\n movhi r2, r4\n strb r2, [r12, #0x85]\n"
    "6:  msr cpsr_f, r1\n pop {r1-r9}\n pop {r0, pc}\n"
    // any other case: the full stub after its pushes ([sp] = cpsr, [sp, #4] = r0)
    "8:  ldr r0, [lr, #4]\n ldr r2, =0xe59b0000\n bic r3, r0, #0xf000\n cmp r3, r2\n mov r4, r0, lsr #20\n ldr r3, =rs_full\n moveq r2, #12\n beq 9f\n"
    "    ldr r2, =0xe1d\n cmp r4, r2\n moveq r2, #8\n movne r2, #0\n"
    "9:  ldr r3, [r3, r2]\n str r3, 10f\n ldr r0, [sp, #36]\n str r0, [sp, #40]\n str r1, [sp, #36]\n msr cpsr_f, r1\n pop {r1-r9}\n ldr pc, 10f\n"
    "10: .word 0\n .ltorg\n .popsection\n");
extern u32 *rs_full[5];
#endif
u32 *io_irq; static u32 io_idle;                          // calls of io_patch that found nothing to do
#ifndef ODSI_DEV
__attribute__((noinline, section(".late9"))) static void io_emit(void)
{
    const u32 oie = (u32)offsetof(gba_t, io) + 0x200, evl = (u32)offsetof(gba_t, xl_evl);
    u32 sl[4]; int ns = 0;
    io_st0 = cb + cn;
    for (u32 h = 0; h < 10; h++) { E(0xE52D0004); E(0xE1A00000 | h); E(b_word(0xE, cn, (u32)(io_st0 - cb) + 34)); }   // push r0 ; mov r0, rh ; b
    // T223: entry io_st0 + 30: ldr lr, [r12, #reg] ; strh lr, [r11] (a register without a DSi register: The Simpsons - Road Rage 201 per frame, Final
    // Fantasy VI 171): lr one word on: the end is the same, the slow case sees it (its [lr] is the LDR, not a branch)
    E(0xE52D0004); E(0xE5BE0004); E(0xE20000FF); E(0xE79C0000);   // push r0 ; ldr r0, [lr, #4]! ; and r0, #255 ; ldr r0, [r12, r0]
    // store: r0 = the value, [sp] = the saved r0
    E(0xE92D000E);                                            // push {r1-r3}
    E(0xE10F1000);                                            // mrs r1, cpsr
    ldr_g(2, evl);
    E(0xE24BB301);                                            // sub r11, r11, #0x04000000
    E(0xE3120001);                                            // tst r2, #1             (lazy timer IRQ flags; T223: not for IME: Super Monkey Ball Jr)
    E(0x122B3008); E(0x13130008);                             // eorne r3, r11, #8 ; tstne r3, #8
    E(0x13A02102);                                            // movne r2, #0x80000000
    E(0xE052200A);                                            // subs r2, r2, r10
    E(0xE24BBC02);                                            // sub r11, r11, #0x200
    sl[ns++] = 0xD0000000 | cn; E(0);                         // ble slow
    E(0xE35B0008); E(0x135B0002); E(0x135B0000);              // cmp r11, #8 ; cmpne #2 ; cmpne #0
    sl[ns++] = 0x10000000 | cn; E(0);                         // bne slow
    ldr_g(2, oie);                                            // r2 = IE | IF << 16
    ldr_g(3, oie + 8);                                        // r3 = IME
    E(0xE35B0002);                                            // cmp r11, #2
    E(0x81A03000);                                            // movhi r3, r0
    E(0x01C22800);                                            // biceq r2, r2, r0, lsl #16
    E(0x31A00800); E(0x31A02822); E(0x31820000 | 2u << 12); E(0x31A02862);   // lo: r0 <<= 16 ; r2 >>= 16 ; r2 |= r0 ; ror #16
    E(0xE3130001);                                            // tst r3, #1
    E(0x11120822);                                            // tstne r2, r2, lsr #16
    E(0x159C0000 | OFF_CPSR);                                 // ldrne r0, [r12, #cpsr]
    E(0x12200080);                                            // eorne r0, r0, #0x80
    E(0x13100080);                                            // tstne r0, #0x80        (ne: an IRQ would be pending)
    sl[ns++] = 0x10000000 | cn; E(0);                         // bne slow
    E(0xE28C0000 | 0xC00 | (oie >> 8));                       // add r0, r12, #(io + 0x200) & 0xFF00
    str_g(0xE, 2, oie);
    E(0xE1C030B0 | ((oie + 8) & 0xF0) << 4 | ((oie + 8) & 15));   // strh r3, [r0, #..]
    E(0xE28C0000 | OFF_EPOCH);                                // add r0, r12, #epoch
    E(0xE890000C); E(0xE2822001); E(0xE2833001); E(0xE880000C);   // epoch + 1, mem_writes + 1
    E(0xE28AA800 | xg->tn16[4]);
    E(0xE128F001);                                            // msr cpsr_f, r1
    E(0xE8BD000E); E(0xE49D0004);                             // pop {r1-r3} ; pop {r0}
    E(0xE28EF008);                                            // past the block's own store
    u32 slow = cn;
    for (int i = 0; i < ns; i++) { u32 a = sl[i] & 0xFFFFFFF; cb[a] = b_word(sl[i] >> 28, a, cn); }
    E(0xE28BB301); E(0xE28BBC02);                             // r11 = the address again
    E(0xE59E2000); E(0xE3120301); E(0x124EE004);              // T223: ldr r2, [lr] ; tst r2, #0x04000000 ; subne lr, lr, #4
    E(0xE128F001); E(0xE8BD000E);
    E(0xE10F0000); E(0xE52D0004);                             // push cpsr: the full stub after its pushes
    E(0xE51FF004); E((u32)(uintptr_t)(stub_st[0][1] + 3));
    (void)slow; ns = 0;
    // loads: r11 = the register in g->io, the block's own load reads it
    for (int k = 0; k < 2; k++) {
        if (!k) io_ld2 = cb + cn; else io_ld4 = cb + cn;
        E(0xE92D0007);                                        // push {r0-r2}
        E(0xE3A02001 + (u32)k);                               // mov r2, #1 / #2  (halfwords)
        if (!k) E(b_word(0xE, cn, cn + 3));
    }
    E(0xE10F1000);                                            // mrs r1, cpsr
    ldr_g(0, evl);
    E(0xE24BB301);
    E(0xE3100001);                                            // tst r0, #1
    E(0x13A00102);                                            // movne r0, #0x80000000
    E(0xE24BBC02);
    E(0xE050000A);                                            // subs r0, r0, r10
    sl[ns++] = 0xD0000000 | cn; E(0);                         // ble slow
    E(0xE35B0000);                                            // cmp r11, #0
    E(0x13520001);                                            // cmpne r2, #1        (words: IE | IF only)
    sl[ns++] = 0x10000000 | cn; E(0);                         // bne slow
    E(0xE35B0008); E(0x135B0002); E(0x135B0000);
    sl[ns++] = 0x10000000 | cn; E(0);
    ldr_g(0, OFF_IOREADS);
    E(0xE28BB000 | 0xC00 | (oie >> 8));                       // add r11, r11, #(io + 0x200) & 0xFF00
    E(0xE0800002);                                            // add r0, r0, r2
    str_g(0xE, 0, OFF_IOREADS);
    str_g(0xE, SB, OFF_BUSSITE);
    E(0xE28BB000 | (oie & 255));
    E(0xE08BB00C);                                            // add r11, r11, r12
    E(0xE28AA800 | ((u32)xg->tn16[4] + 1u));
    E(0xE128F001); E(0xE8BD0007);
    E(0xE28EF004);
    for (int i = 0; i < ns; i++) { u32 a = sl[i] & 0xFFFFFFF; cb[a] = b_word(sl[i] >> 28, a, cn); }
    E(0xE28BB301); E(0xE28BBC02);
    E(0xE128F001); E(0xE8BD0007);
    E(0xE52D0004); E(0xE10F0000); E(0xE52D0004);              // as the full stub's pushes; r0 and the flags are free now
    E(0xE59E0004); E(0xE3100301);                             // ldr r0, [lr, #4] ; tst r0, #0x04000000   (ldr: a word)
    E(0x059FF000); E(0xE59FF000);                             // ldreq pc, =halfword stub ; ldr pc, =word stub
    E((u32)(uintptr_t)(stub_ld[0][1] + 3)); E((u32)(uintptr_t)(stub_ld[0][3] + 3));
}
__attribute__((used, noinline, section(".late9"))) void io_patch(u32 *miss, u32 a)
{
    u32 op = miss[1], x = a - 0x04000200u, f = op & 0xFFFF0FFF, rt = (op >> 12) & 15, bl = miss[-1];
    u32 *t = NULL; bool un = (op & 0xFFFFFF00) == 0xE59CE000 && miss[2] == 0xE1CBE0B0;      // T223
    if ((bl >> 24) != 0xEB || (x && x != 2 && x != 8) || xg->hbl_lazy) { }
    else if (xg->pf_live || (xg->irq_lazy && !((f == 0xE1CB00B0 || un) && x == 8))) {     // T223
        // (lazy timer IRQs: irqregs has its own way for the others; a load of IF is always the C route then: no detour by rs_irq)
        if (un || (xg->pf_live && (f == 0xE1CB00B0 ? rt <= 9 : (f == 0xE1DB00B0 || (f == 0xE59B0000 && !x)) && !(xg->irq_lazy && (x == 2 || f == 0xE59B0000))))) t = (u32 *)(uintptr_t)rs_irq;
        rs_full[0] = (u32 *)stub_st[0][1] + 3; rs_full[2] = (u32 *)stub_ld[0][1] + 3; rs_full[3] = (u32 *)stub_ld[0][3] + 3;
    }
    else if (un) t = io_st0 + 30;
    else if (f == 0xE1CB00B0 && rt <= 9) t = io_st0 + 3 * rt;
    else if (f == 0xE1DB00B0) t = io_ld2;
    else if (f == 0xE59B0000 && !x && xg->tn32[4] == xg->tn16[4]) t = io_ld4;
    if (t) {
        s32 d = (s32)(t - (miss + 1));
        if ((d < -0x800000 || d >= 0x800000) && mirror_on && mirror_safe && (u32)(t - itcm_base) < itcm_words) d += XL_ITCM_MIRROR / 4;
        if (d >= -0x800000 && d < 0x800000 && bl != (0xEB000000 | ((u32)d & 0xFFFFFF))) {
            miss[-1] = 0xEB000000 | ((u32)d & 0xFFFFFF);
            DC_FlushRange(miss - 1, 4);
            IC_InvalidateRange(miss - 1, 4);
            io_idle = io_idle > 32 ? io_idle - 32 : 0;        // T223: sites of new blocks still come: keep the trap while it finds some (4 Fantasticos: mostly nothing, 2 % of the time)
            return;
        }
    }
    if (++io_idle > 4096) *io_word = (u32)(uintptr_t)io_irq;  // nothing to patch here: no more trap
}
__attribute__((section(".late9"), naked, used, target("arm"))) static void io_trap(void)
{
    __asm__ volatile(
        "    push    {r1-r3, r12, lr}\n"
        "    mov     r0, lr\n"
        "    mov     r1, r11\n"
        "    bl      io_patch\n"
        "    pop     {r1-r3, r12, lr}\n"
        "    ldr     r0, =io_irq\n"
        "    ldr     pc, [r0]\n"
        "    .ltorg\n");
}
#endif
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(XLB_HOST)
// T120: display register stores (STRH / STR at 0x04000008-0x04000055). They went stub -> kio -> odsi_xl_dma -> xl_vbyte ->
// xl_io4_c: ~230 cycles, 2,400 per frame in Sword of Mana, 1,900 in Colin McRae. rs_patch points the BL of such a site here
// after its first run by that route. Same checks and effects as xl_io4_c; "event due, lazy state, prefetch" is one compare
// (g->xl_evl, T104). r1 bit 0 (a mode bit, not restored): a second halfword follows. Any other case: the full stub.
_Static_assert(offsetof(gba_t, xl_evl) == 0x9c && offsetof(gba_t, line_cycle) == 0x16a0 && offsetof(gba_t, vcount) == 0x1748 && offsetof(gba_t, xl_used) == 0xb4, "rs_st offsets");
u32 *rs_full[5];
extern const u32 rs_sth[30], rs_stw[30], rs_end[1];
// T340: the halfword path. Regs as RSCHK; r5-r9 are saved only when the value is a new one.
__asm__(".pushsection .nwpad2, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_sth1\nrs_sth1:\n"
    " sub sp, sp, #36\n stm sp, {r1-r4}\n mrs r1, cpsr\n ldr r2, [r12, #0x9c]\n sub r11, r11, #0x04000000\n subs r2, r2, r10\n sub r3, r11, #8\n ble 8f\n"
    " mov r3, r3, ror #1\n cmp r3, #0x26\n bhi 20f\n add r3, r12, #0x9a0\n add r3, r3, r11\n ldrh r2, [r3, #4]\n mov r4, r0, lsl #16\n cmp r2, r4, lsr #16\n bne 1f\n"
    " sub r4, r11, #0x28\n cmp r4, #0x18\n blo 1f\n"
    ".global rs_same\nrs_same: ldr r2, [r12, #0xf4]\n add r10, r10, #0x10000\n str r12, [r12, #0xf8]\n add r2, r2, #1\n str r2, [r12, #0xf4]\n msr cpsr_f, r1\n ldm sp, {r1-r4}\n add sp, sp, #36\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    ".global rs_diff\nrs_diff:\n1: add r4, sp, #16\n stm r4, {r5-r9}\n bic r1, r1, #1\n add r6, r12, #0x1600\n"
    " ldr r2, [r6, #0xa0]\n ldr r7, [r6, #0xa4]\n ldr r4, [r6, #0xb0]\n ldr r5, [r6, #0x148]\n"
    " add r2, r2, r7\n add r2, r2, r4\n ldr r4, [r12, #0xb4]\n add r2, r2, r10, asr #16\n add r2, r2, r4\n subs r2, r2, #1232\n bhs 7f\n"
    "4: ldr r7, [r12, #0xf4]\n ldr r6, =gba_lnlog_max\n add r7, r7, #1\n str r7, [r12, #0xf4]\n str r12, [r12, #0xf8]\n"
    " mov r4, r0, lsl #16\n mov r4, r4, lsr #16\n strh r0, [r3, #4]\n cmp r5, #160\n bhs 6f\n cmn r2, #720\n sublo r5, r5, #1\n"       // T374: before cycle 512: it counts for this line (line 0: mark 255)
    " ldm r6, {r7, r8, r9}\n cmp r9, #0\n beq 6f\n add r8, r8, #1\n cmp r8, r7\n bhi 6f\n str r8, [r6, #4]\n"
    " orr r4, r4, r11, lsl #16\n orr r4, r4, r5, lsl #24\n add r9, r9, r8, lsl #2\n str r4, [r9, #-4]\n"
    "6: add r10, r10, #0x10000\n msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "7: cmp r5, #227\n cmplo r2, #1232\n addlo r5, r5, #1\n sublo r2, r2, #1232\n blo 4b\n b rs_sth8\n"
    "8: add r4, sp, #16\n stm r4, {r5-r9}\n b rs_sth8\n"
    "20: add r4, sp, #16\n stm r4, {r5-r9}\n b rs_sth20\n"
    "rs_stwe: cmp r2, #0\n addmi r2, r2, #1232\n cmp r2, #512\n bhs 21f\n cmp r5, #0\n beq rs_stw10\n cmp r5, #160\n sublo r5, r5, #1\n21: ldr r2, [r12, #0xf4]\n b rs_stw4\n"
    // T375: u32 win_map(u32 v, u32 reg): GBA window edges (first << 8 | second) of register 0x40-0x42 (left, right) or 0x44-0x46 (top, bottom) to DS edges. 0: never on
    ".global win_map\nwin_map: cmp r1, #0x44\n movlo r1, #240\n movhs r1, #160\n mov r2, r0, lsr #8\n and r3, r0, #255\n cmp r2, r3\n beq 33f\n cmp r1, #160\n bne 30f\n"
    " cmp r2, #228\n bhs 33f\n cmp r3, #228\n movhs r2, #0\n movhs r3, #160\n"            // lines go to 227
    "30: cmp r2, r3\n bls 31f\n cmp r2, r1\n movhs r2, #0\n bhs 31f\n cmp r3, #0\n bne 32f\n mov r3, r1\n"
    "31: cmp r3, r1\n movhi r3, r1\n cmp r2, r3\n bhs 33f\n"
    "32: cmp r1, #160\n moveq r1, #16\n movne r1, #8\n add r2, r2, r1\n add r3, r3, r1\n orr r0, r3, r2, lsl #8\n bx lr\n33: mov r0, #0\n bx lr\n"   // T374: the same for words and DISPCNT; line 0: the long way (io_write16_ctl)
    " .ltorg\n .popsection\n");
__asm__(".pushsection .nwtail3, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_sth, rs_stw, rs_end\n"
    ".macro RSENT r, to\n str r0, [sp, #-4]!\n mov r0, \\r\n b \\to\n .endm\n"
    ".macro RSCHK\n push {r1-r9}\n mrs r1, cpsr\n ldr r2, [r12, #0x9c]\n sub r11, r11, #0x04000000\n"
    " subs r2, r2, r10\n sub r3, r11, #8\n .endm\n"
    "rs_sth:\n .irp r, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9\n RSENT \\r, rs_sth1\n .endr\n"   // T340
    "rs_stw:\n .irp r, r0, r1, r2, r3, r4, r5, r6, r7, r8, r9\n RSENT \\r, 2f\n .endr\n"
    "1:  RSCHK\n ble 8f\n mov r3, r3, ror #1\n cmp r3, #0x26\n bhi 20f\n bic r1, r1, #1\n"
    "3:  add r6, r12, #0x1600\n"
    "    ldr r2, [r6, #0xa0]\n ldr r3, [r6, #0xa4]\n ldr r4, [r6, #0xb0]\n ldr r5, [r6, #0x148]\n"   // line_cycle, tick_pending, ins_pending, vcount
    "    add r2, r2, r3\n add r2, r2, r4\n ldr r4, [r12, #0xb4]\n add r3, r12, #0x9a0\n add r2, r2, r10, asr #16\n add r2, r2, r4\n subs r2, r2, #1232\n bhs 7f\n"   // T217: xl_used, r10: the line of the store, not of the start of the native run
    "4:  b rs_stwe\nrs_stw4: and r4, r1, #1\n add r2, r2, #1\n add r2, r2, r4\n str r2, [r12, #0xf4]\n str r12, [r12, #0xf8]\n"
    "    ldr r6, =gba_lnlog_max\n add r3, r3, r11\n"
    "5:  ldrh r2, [r3, #4]\n mov r4, r0, lsl #16\n mov r4, r4, lsr #16\n strh r0, [r3, #4]\n"
    "    cmp r5, #160\n bhs 6f\n sub r7, r11, #0x28\n cmp r7, #0x18\n cmphs r4, r2\n beq 6f\n"
    "    ldm r6, {r7, r8, r9}\n cmp r9, #0\n beq 6f\n add r8, r8, #1\n cmp r8, r7\n bhi 6f\n str r8, [r6, #4]\n"
    "    orr r4, r4, r11, lsl #16\n orr r4, r4, r5, lsl #24\n add r9, r9, r8, lsl #2\n str r4, [r9, #-4]\n"   // T211: one word
    "6:  tst r1, #1\n bne 9f\n add r10, r10, #0x10000\n msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "9:  bic r1, r1, #1\n mov r0, r0, lsr #16\n add r11, r11, #2\n add r3, r3, #2\n b 5b\n"
    "7:  cmp r5, #227\n cmplo r2, #1232\n bhs 10f\n add r5, r5, #1\n b 4b\n"     // T217: the next line; two or more, or a new frame: xl_io4_c
    "rs_stw10:\n10: tst r1, #1\n beq 8f\n b 11f\n"
    ".global rs_stw2\nrs_stw2:\n2:  RSCHK\n ble 11f\n mov r3, r3, ror #2\n cmp r3, #0x12\n orrls r1, r1, #1\n bls 3b\n"
    // T124: DMA registers. r3 = the offset in the channel, r4 = the io address
    ".macro RSDMA out\n subs r3, r11, #0xb0\n blo \\out\n cmp r3, #0x30\n bhs \\out\n add r4, r12, #0x9a0\n add r4, r4, r11\n"
    " cmp r3, #24\n subhs r3, r3, #24\n cmp r3, #12\n subhs r3, r3, #12\n .endm\n"
    "    RSDMA 11f\n tst r3, #3\n bne 11f\n cmp r3, #8\n bhs 21f\n str r0, [r4, #4]\n mov r3, #2\n b 22f\n"
    "rs_sth20:\n20: cmp r11, #0\n biceq r1, r1, #1\n beq 3b\n"                 // T222: DISPCNT: as the others (Colin McRae, Shrek Swamp Kart: ~100 per frame)
    "    RSDMA 8f\n tst r3, #1\n bne 8f\n cmp r3, #10\n bhs 23f\n strh r0, [r4, #4]\n mov r3, #1\n"
    "22: ldr r2, [r12, #0xf4]\n add r2, r2, r3\n str r2, [r12, #0xf4]\n str r12, [r12, #0xf8]\n"
    "    add r10, r10, #0x10000\n msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "21: mov r2, r0, lsr #16\n orr r9, r1, #1\n b 24f\n"
    "23: mov r2, r0\n bic r9, r1, #1\n"
    "24:\n"                                                       // T213: every control value: xl_dma_one looks at it
    "    mov r2, r0\n push {r12, lr}\n add r1, r11, #0x04000000\n mov r0, r12\n mov r3, r10\n bl xl_dma_one\n pop {r12, lr}\n"
    "    cmp r0, #0\n beq 25f\n add r10, r10, r0, lsl #16\n msr cpsr_f, r9\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "25: mov r1, r9\n tst r9, #1\n beq 8f\n"
    "11: ldr r4, =rs_full + 4\n b 12f\n"
    "rs_sth8:\n8:  ldr r4, =rs_full\n"
    "12: ldr r4, [r4]\n str r4, 13f\n add r11, r11, #0x04000000\n msr cpsr_f, r1\n pop {r1-r9}\n mrs r0, cpsr\n str r0, [sp, #-4]!\n ldr pc, 13f\n"
    "13: .word 0, 0\n .ltorg\nrs_end:\n"      // T211: + 1 word: the code behind it stays
    // loads of DMA control words (the read after each start): LDR at CNT_L, LDRH at CNT_L / CNT_H. As .Lread in xl_io.s.
    ".global rs_ldh, rs_ldw\n"
    "rs_ldw:\n str r0, [sp, #-4]!\n mov r0, #2\n b 30f\n"
    "rs_ldh:\n str r0, [sp, #-4]!\n mov r0, #1\n"
    "30: push {r1-r9}\n mrs r1, cpsr\n ldr r2, [r12, #0x9c]\n sub r11, r11, #0x04000000\n subs r2, r2, r10\n ble 38f\n"
    "    RSDMA 38f\n cmp r3, #8\n blo 38f\n cmp r0, #2\n beq 31f\n"
    "    tst r3, #1\n bne 38f\n cmp r3, #8\n moveq r5, #0\n ldrneh r5, [r4, #4]\n b 32f\n"
    "31: cmp r3, #8\n bne 38f\n ldrh r5, [r4, #6]\n"
    "32: cmp r11, #0xd4\n biclo r5, r5, #0x800\n bic r5, r5, #31\n cmp r0, #2\n moveq r5, r5, lsl #16\n"
    "    ldr r11, =xl_sink\n str r5, [r11]\n"
    "    ldr r2, [r12, #0xfc]\n ldr r3, [r12, #0x108]\n add r2, r2, r0\n orr r3, r3, #4\n str r2, [r12, #0xfc]\n str r3, [r12, #0x108]\n str lr, [r12, #0xec]\n"
    "    add r10, r10, #0x20000\n msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #4\n"
    "38: add r11, r11, #0x04000000\n cmp r0, #2\n ldreq r4, =rs_full + 12\n ldrne r4, =rs_full + 8\n ldr r4, [r4]\n str r4, 39f\n"
    "    msr cpsr_f, r1\n pop {r1-r9}\n mrs r0, cpsr\n str r0, [sp, #-4]!\n ldr pc, 39f\n"
    "39: .word 0\n .ltorg\n"
    // T183: rs_stw for a value from g->r (two instructions at the site: return to lr + 12): DMA registers only (Super Monkey Ball Jr: 254 starts per frame)
    ".global rs_stwu\nrs_stwu:\n str r0, [sp, #-4]!\n ldr r0, [lr, #4]\n and r0, r0, #0xff\n ldr r0, [r12, r0]\n"
    "    RSCHK\n ble 41f\n RSDMA 41f\n tst r3, #3\n bne 41f\n cmp r3, #8\n bhs 42f\n str r0, [r4, #4]\n"
    "    ldr r2, [r12, #0xf4]\n add r2, r2, #2\n str r2, [r12, #0xf4]\n str r12, [r12, #0xf8]\n add r10, r10, #0x10000\n"
    "40: msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #12\n"
    "42:\n"                                                       // T222: every control value (as T213): xl_dma_one looks at it
    "    mov r9, r1\n mov r2, r0\n push {r12, lr}\n add r1, r11, #0x04000000\n mov r0, r12\n mov r3, r10\n bl xl_dma_one\n pop {r12, lr}\n"
    "    mov r1, r9\n cmp r0, #0\n addne r10, r10, r0, lsl #16\n bne 40b\n"
    "41: b 11b\n .space 4\n"                                      // T222: the size as before
    "rs_end2:\n .popsection\n");
// T224: LDRH of a timer counter (Super Monkey Ball Jr: 300-380 per frame, ~200 cycles each by stub -> kio -> odsi_xl_dma -> xl_vbyte -> xl_tmr_c) or of DISPCNT
// (Shrek Swamp Kart: 83 per frame by xl_io_do). Same value and effects as xl_tmr_c / xl_io_do; an overflow in the cycles not yet ticked: the full stub.
_Static_assert(offsetof(gba_t, tm_counter) == 0x1630 && offsetof(gba_t, tm_last) == 0x1640 && offsetof(gba_t, tm_delay) == 0x1660 && offsetof(gba_t, tm_owed) == 0x17A4, "rs_ldt offsets");
extern const u32 rs_ldt[1];
__asm__(".pushsection .nwram.text.rs_ldt, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_ldt\n"
    "rs_ldt:\n str r0, [sp, #-4]!\n push {r1-r9}\n mrs r1, cpsr\n ldr r2, [r12, #0x9c]\n sub r11, r11, #0x04000000\n subs r2, r2, r10\n ble 8f\n"
    "    add r9, r12, #0xa00\n cmp r11, #0\n ldreqh r5, [r9, #-0x5c]\n beq 6f\n"                       // DISPCNT
    "    sub r3, r11, #0x100\n mov r4, r3, ror #2\n cmp r4, #3\n bhi rs_lds\n"                               // r4 = the timer
    "    add r9, r9, #0xa0\n add r9, r9, r3\n add r6, r12, #0x1600\n add r8, r6, r4, lsl #2\n ldrh r7, [r9, #6]\n ldr r5, [r8, #0x30]\n tst r7, #0x80\n beq 5f\n"
    "    ldr r2, [r6, #0xa4]\n ldr r3, [r6, #0xb0]\n add r2, r2, r3\n ldr r3, [r12, #0xb4]\n add r2, r2, r3\n ldr r3, [r6, #0x1a4]\n add r2, r2, r3\n"
    "    add r2, r2, r10, asr #16\n mov r3, r10, lsl #16\n add r2, r2, r3, lsr #16\n"                     // r2 = the cycles the timers have not got yet
    "    cmp r4, #0\n beq 1f\n tst r7, #4\n bne 2f\n"
    "1:  ldr r3, [r8, #0x60]\n subs r2, r2, r3\n movlo r2, #0\n add r8, r6, r4, lsl #3\n ldr r3, [r8, #0x40]\n add r2, r2, r3\n"
    "    ands r7, r7, #3\n movne r7, r7, lsl #1\n addne r7, r7, #4\n add r5, r5, r2, lsr r7\n cmp r5, #0x10000\n bhs 8f\n b 5f\n"
    // cascade: its count, when the timer below cannot overflow in these cycles
    "2:  ldrh r7, [r9, #2]\n tst r7, #0x80\n beq 5f\n cmp r4, #1\n beq 3f\n tst r7, #4\n bne 8f\n"
    "3:  ldr r3, [r8, #0x2c]\n add r8, r6, r4, lsl #3\n ldr r4, [r8, #0x38]\n add r2, r2, r4\n ands r7, r7, #3\n movne r7, r7, lsl #1\n addne r7, r7, #4\n"
    "    add r3, r3, r2, lsr r7\n cmp r3, #0x10000\n bhs 8f\n"
    "5:  ldr r2, [r12, #0xf4]\n add r2, r2, #1\n str r2, [r12, #0xf4]\n"                                  // epoch (io_read16): timers only
    ".global rs_ldt6\nrs_ldt6:\n6:  ldr r11, =xl_sink\n str r5, [r11]\n ldr r2, [r12, #0xfc]\n ldr r3, [r12, #0x108]\n add r2, r2, #1\n orr r3, r3, #4\n str r2, [r12, #0xfc]\n str r3, [r12, #0x108]\n str lr, [r12, #0xec]\n"
    "    add r10, r10, #0x20000\n msr cpsr_f, r1\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #4\n"
    ".global rs_ldt8\nrs_ldt8:\n8:  ldr r4, =rs_full + 8\n ldr r4, [r4]\n str r4, 9f\n add r11, r11, #0x04000000\n msr cpsr_f, r1\n pop {r1-r9}\n mrs r0, cpsr\n str r0, [sp, #-4]!\n ldr pc, 9f\n"
    "9:  .word 0\n .ltorg\n .popsection\n");
// T236: rs_ldt for the serial registers 0x120-0x12B: the stored value; the end of a transfer is an event (none due: tested above). r3 = offset - 0x100.
__attribute__((section(".nwram.text.rs_ldt"), used, naked, target("arm"))) void rs_lds(void)
{
    __asm__("sub r4, r3, #0x20\n cmp r4, #12\n bhs rs_ldt8\n tst r3, #1\n bne rs_ldt8\n add r9, r9, r3\n ldrh r5, [r9, #0xa4]\n b rs_ldt6");
}
_Static_assert(offsetof(gba_t, io) == 0x9a4, "rs_lds");
// T224: STRH / STRB to DISPSTAT and the timer registers: from the site to the routines of xl_io_do without its way there (stub -> kio -> odsi_xl_dma ->
// xl_vbyte -> odsi_xl_io -> gba_xl_io: ~400 of 750-1,100 cycles; Corvette 555 per frame, Stuntman 160, Need for Speed 82).
// os: offset | size << 24. The time (tn16, moves of the event), 0: the full stub.
__attribute__((section(".nwram.text.rs_ldt"), used, noinline, target("arm"), optimize("O2"))) u32 xl_stx(gba_t *g, u32 os, u32 val, u32 r10, const u32 *site)
{
    u32 off = os & 0xFFFFFF, size = os >> 24, sv[10];
    sv[9] = r10;
    if (gba_xlnoio) return 0;
    if (off - 4 < 2) {                                           // T225: not 0 (DISPCNT) or 6: one routine of a game can write all registers
        if (gba_xlnoiox || !xl_io_ctl(g, off, size, val, XL_CNT(r10) + g->tick_pending + g->ins_pending + g->xl_used, XL_CNT(r10))) return 0;
    } else if (size == 2 && (off == 0x10A || off == 0x10E || off == 0x106)) {
        if (!(u32)xl_timer_ctl(g, off, (u16)val, sv, site)) return 0;
    } else if (xl_io_last(g, os, val, sv, site) != 2) return 0;
    u32 d = g->tn16[4] + xl_shift;                               // as xl_shift_fix
    xl_shift = 0;
    void (*ev)(gba_t *) = xl_evl_set;                            // (no linker veneer in .nwram: it would move the code behind it)
    __asm__("" : "+r"(ev));
    ev(g);
    return d;
}
extern const u32 rs_stx[1];
__asm__(".pushsection .nwram.text.rs_ldt, \"ax\", %progbits\n .arm\n .balign 32\n .global rs_stx\n"
    "rs_stx:\n str r0, [sp, #-4]!\n push {r1-r9}\n mrs r9, cpsr\n ldr r2, [r12, #0x9c]\n ldr r5, [lr, #4]\n subs r2, r2, r10\n ble 8f\n"
    "    mov r4, r5, lsr #12\n and r4, r4, #15\n subs r4, r4, #1\n movmi r4, #9\n ldr r2, [sp, r4, lsl #2]\n"           // the value (r0-r9: on the stack)
    "    sub r1, r11, #0x04000000\n cmp r1, #0x400\n bhs 8f\n tst r5, #0x04000000\n orrne r1, r1, #0x01000000\n orreq r1, r1, #0x02000000\n"
    "    push {r12, lr}\n str lr, [sp, #-4]!\n mov r0, r12\n mov r3, r10\n bl xl_stx\n add sp, sp, #4\n pop {r12, lr}\n"
    "    cmp r0, #0\n beq 8f\n add r10, r10, r0, lsl #16\n msr cpsr_f, r9\n pop {r1-r9}\n ldr r0, [sp], #4\n add pc, lr, #8\n"
    "8:  ldr r4, =rs_full\n tst r5, #0x04000000\n ldreq r4, [r4]\n ldrne r4, [r4, #16]\n str r4, 9f\n msr cpsr_f, r9\n pop {r1-r9}\n mrs r0, cpsr\n str r0, [sp, #-4]!\n ldr pc, 9f\n"
    "9:  .word 0\n .ltorg\n .popsection\n");
// T235: LDRB / LDRSB of the save chip from the site (Pokemon reads its whole save at the start and after each save, 15,300 bytes per frame at 203 cycles
// each: 40 fps for half a second). The checks of xl_save_gate: instruction form: at the patch. Far from the end of the budget (XL_IO_MARGIN); the
// budget never ends after the next event, so no event is due either. flash_write clears gba_svb when the bank or the ID mode changes.
_Static_assert(offsetof(gba_t, bus_site) == 0xec && GBA_SAVE_FLASH128 < 2 && GBA_SAVE_FLASH64 < 2 && GBA_SAVE_SRAM == 2, "rs_sv");
extern const u32 rs_svf[1], rs_svs[1];
extern u32 *rs_svfull;
extern const u32 *sv_tr;                 // the jump to it in ITCM (emit_save_access)
__asm__(".pushsection .text.emit_stubs, \"ax\", %progbits\n .space 0x78\n .popsection\n");     // the code behind keeps its place (cache sets)
#define RS_SV(name, sh) #name ":\n str r0, [sp, #-4]!\n mrs r0, cpsr\n str r0, [sp, #-4]!\n mov r0, r11, lsr #24\n cmp r0, #0x0e\n bne 8f\n cmp r10, #0\n ldr r0, gba_svb\n bge 8f\n cmp r0, #0\n beq 8f\n" \
    " mov r11, r11, lsl #" #sh "\n str lr, [r12, #0xec]\n add r11, r0, r11, lsr #" #sh "\n ldrb r0, [r12, %[tn]]\n add r10, r10, #0x10000\n add r10, r10, r0, lsl #16\n ldr r0, [sp], #4\n msr cpsr_f, r0\n ldr r0, [sp], #4\n add pc, lr, #4\n"
__attribute__((used, section(".nwram.text.xl_save_gate"), naked, target("arm"))) static void rs_sv_code(void)
{
    __asm__(".balign 32\n .global rs_svf, rs_svs, gba_svb, rs_svfull, sv_tr\n" RS_SV(rs_svf, 16) "8: ldr pc, rs_svfull\ngba_svb: .word 0\nrs_svfull: .word 0\nsv_tr: .word 0\n" RS_SV(rs_svs, 17) "8: ldr pc, rs_svfull\n"
            // from the dispatch of the load stub: the C gate
            ".global rs_svgate\nrs_svgate: stmfd sp!, {r1-r3, r12, lr}\n mov r0, r12\n mov r1, r10\n mov r2, lr\n mov r3, r11\n bl xl_save_gate_ld\n ldmfd sp!, {r1-r3, r12, lr}\n cmp r0, #0\n"
            " ldreq pc, [r12, %[io]]\n mov r11, r0\n ldrb r0, [r12, %[tn]]\n add r10, r10, #0x10000\n add r10, r10, r0, lsl #16\n ldr r0, [sp], #4\n msr cpsr_f, r0\n ldr r0, [sp], #4\n add pc, lr, #4\n"
            : : [tn] "I"(offsetof(gba_t, tn16) + 14), [io] "I"(offsetof(gba_t, xl_io)));
}
// T235: STRB to the save chip from the site. Flash: a save writes 4 bytes per byte (555 AA, 2AAA 55, 555 A0, the byte), each by stub -> gate -> kio ->
// gba_xl_io -> gba_write8 -> save_write8: ~75 cycles and more each, Pokemon saves 57 KB. The usual sequence only (flash_write's states 0-2 with these values
// and the program byte), all other writes: the full stub. SRAM: the byte. Checks as rs_svf; effects as the stub: save_dirty, epoch, mem_writes += 2.
extern const u32 rs_ssf[1], rs_sss[1], *ss_tr;
__attribute__((used, section(".nwtail0"), naked, target("arm"))) static void rs_ss_code(void)
{
#define RS_SS0 " str r0, [sp, #-4]!\n mrs r0, cpsr\n str r0, [sp, #-4]!\n mov r0, r11, lsr #24\n cmp r0, #0x0e\n bne 8f\n cmp r10, #0\n ldr r0, =gba_svb\n bge 8f\n ldr r0, [r0]\n cmp r0, #0\n beq 8f\n"
#define RS_SS1 " ldrb r4, [r12, %[tn]]\n ldr r5, [r12, %[ep]]\n ldr r6, [r12, %[mw]]\n add r10, r10, r4, lsl #16\n add r5, r5, #1\n add r6, r6, #2\n str r5, [r12, %[ep]]\n str r6, [r12, %[mw]]\n mov r4, #1\n strb r4, [r3, %[sd]]\n"
    __asm__(".balign 32\n .global rs_ssf, rs_sss, ss_tr, rs_ssfull\nrs_ssf:\n" RS_SS0
            " push {r1-r9}\n ldr r5, [lr, #4]\n add r3, r12, #0x1000\n mov r4, r5, lsr #12\n and r4, r4, #15\n subs r4, r4, #1\n addmi r4, r4, #11\n"
            " ldr r7, [r3, %[fc]]\n ldr r2, [sp, r4, lsl #2]\n ldr r8, [r3, %[fs]]\n and r2, r2, #255\n mov r1, r11, lsl #16\n cmp r7, #0xa0\n bne 2f\n"
            " ldrb r4, [r0, r1, lsr #16]\n mov r7, #0\n mov r8, #0\n and r4, r4, r2\n strb r4, [r0, r1, lsr #16]\n b 5f\n"      // the program byte
            "2: cmp r7, #0\n bne 7f\n orr r1, r1, r2\n cmp r8, #1\n ldrlo r4, =0x555500aa\n ldreq r4, =0x2aaa0055\n ldrhi r4, =0x555500a0\n"
            " cmp r1, r4\n bne 7f\n add r8, r8, #1\n cmp r8, #3\n moveq r8, #0\n moveq r7, #0xa0\n"
            "5: str r7, [r3, %[fc]]\n str r8, [r3, %[fs]]\n" RS_SS1
            " pop {r1-r9}\n ldr r0, [sp], #4\n msr cpsr_f, r0\n ldr r0, [sp], #4\n add pc, lr, #8\n"
            "7: pop {r1-r9}\n8: ldr pc, rs_ssfull\nrs_ssfull: .word 0\nss_tr: .word 0\n"
            ".balign 32\nrs_sss:\n" RS_SS0 " push {r3-r6}\n mov r11, r11, lsl #17\n add r3, r12, #0x1000\n add r11, r0, r11, lsr #17\n" RS_SS1
            " pop {r3-r6}\n ldr r0, [sp], #4\n msr cpsr_f, r0\n ldr r0, [sp], #4\n add pc, lr, #4\n"
            "8: ldr pc, rs_ssfull\n .ltorg\n"
            : : [tn] "i"(offsetof(gba_t, tn16) + 14), [ep] "i"(offsetof(gba_t, epoch)), [mw] "i"(offsetof(gba_t, mem_writes)), [sd] "i"(offsetof(gba_t, save_dirty) - 4096),
                [fc] "i"(offsetof(gba_t, flash_cmd) - 4096), [fs] "i"(offsetof(gba_t, flash_state) - 4096));
}
__attribute__((used, noinline, section(".late9"))) void rs_patch_ss(u32 *miss)
{
    extern u32 *rs_ssfull;
    if ((miss[1] & 0xFFFF0FFF) != 0xE5CB0000 || ((miss[1] >> 12) & 15) > 9 || gba_xlnoio) return;
    const u32 *t = xg->save_type == GBA_SAVE_SRAM ? rs_sss : rs_ssf;
    if ((u32)(uintptr_t)miss < 0x02000000u) { if (ss_tr[1] != (u32)(uintptr_t)t) return; t = ss_tr; }
    s32 d = (s32)(t - (miss + 1));
    if (d < -0x800000 || d >= 0x800000) return;
    rs_ssfull = stub_st[0][0] + 3;
    miss[-1] = 0xEB000000 | ((u32)d & 0xFFFFFF);
    DC_FlushRange(miss - 1, 4);
    IC_InvalidateRange(miss - 1, 4);
}
__attribute__((used, noinline, section(".late9"))) void rs_patch_sv(u32 *miss)
{
    u32 op = miss[1], f = op & 0xFFFF0FFF;
    if ((f != 0xE5DB0000 && f != 0xE1DB00D0) || ((op >> 12) & 15) > 9 || gba_xlnobuspc || gba_xlnoio) return;
    u32 cur = (u32)(uintptr_t)(miss + 1) + (u32)((s32)(miss[-1] << 8) >> 6);          // the load stub or one of its front-ends
    bool st = !((cur - (u32)(uintptr_t)stub_ld[0][0]) & ~0xFF8000u);
    for (int i = 0; i < 3; i++) if (stub_ldf[i][0] && !((cur - (u32)(uintptr_t)stub_ldf[i][0]) & ~0xFF8000u)) st = true;
    if (!st) return;
    const u32 *t = xg->save_type == GBA_SAVE_SRAM ? rs_svs : rs_svf;
    if ((u32)(uintptr_t)miss < 0x02000000u) { if (sv_tr[1] != (u32)(uintptr_t)t) return; t = sv_tr; }          // from ITCM: 32 MB and more
    s32 d = (s32)(t - (miss + 1));
    if (d < -0x800000 || d >= 0x800000) return;
    rs_svfull = stub_ld[0][0] + 3;
    miss[-1] = 0xEB000000 | ((u32)d & 0xFFFFFF);
    DC_FlushRange(miss - 1, 4);
    IC_InvalidateRange(miss - 1, 4);
}
extern const u32 rs_stwu[1];
extern const u32 rs_ldh[1], rs_ldw[1], rs_end2[1];
// T235: STRH to the reload register of TM2 / TM3 while that timer is stopped (Flash library: twice per byte of a save): only tm_reload, epoch and
// mem_writes change (xl_io_last), no event moves. All else: rs_stx.
_Static_assert(offsetof(gba_t, tm_reload) < 4096 + 4096 && offsetof(gba_t, xl_evl) == 0x9c && offsetof(gba_t, io) == 0x9a4, "rs_trl");
extern const u32 rs_trl[1];
__attribute__((used, section(".nwtail0"), naked, target("arm"))) static void rs_trl_code(void)
{
    __asm__(".balign 32\n .global rs_trl\nrs_trl: push {r0-r9}\n mrs r6, cpsr\n ldr r2, [r12, #0x9c]\n sub r1, r11, #0x04000000\n sub r1, r1, #0x108\n subs r2, r2, r10\n ble 8f\n"
            " bics r2, r1, #4\n bne 8f\n ldr r5, [lr, #4]\n add r3, r12, r1\n add r3, r3, #0xa00\n ldrh r4, [r3, #0xae]\n and r5, r5, #0xf000\n tst r4, #0x80\n bne 8f\n"
            " ldr r2, [sp, r5, lsr #10]\n add r3, r12, r1, lsr #1\n add r3, r3, #0x1600\n ldr r4, [r12, %[ep]]\n ldr r5, [r12, %[mw]]\n strh r2, [r3, %[rl]]\n"
            " add r4, r4, #1\n add r5, r5, #1\n str r4, [r12, %[ep]]\n str r5, [r12, %[mw]]\n add r10, r10, #0x10000\n msr cpsr_f, r6\n pop {r0-r9}\n add pc, lr, #8\n"
            "8: msr cpsr_f, r6\n pop {r0-r9}\n ldr pc, =rs_stx\n .ltorg\n"
            : : [ep] "i"(offsetof(gba_t, epoch)), [mw] "i"(offsetof(gba_t, mem_writes)), [rl] "i"(offsetof(gba_t, tm_reload) + 4 - 0x1600));
}
__attribute__((used, noinline, section(".late9"))) void rs_patch(u32 *miss, u32 a)
{
    extern u32 *gba_lnlog, gba_lnlog_n, gba_lnlog_max;
    u32 bl = miss[-1], op = miss[1], f = op & 0xFFFF0FFF, rt = (op >> 12) & 15;
    bool un = (op & 0xFFFFFF00) == 0xE59CE000 && miss[2] == 0xE58BE000;       // T183
    if ((bl >> 24) != 0xEB || (rt > 9 && !un)) return;
    u32 cur = (u32)(uintptr_t)(miss + 1) + (u32)((s32)(bl << 8) >> 6);
    extern const u32 rs_dmw[30];
    if (cur - (u32)(uintptr_t)rs_dmw < 120 || cur == (u32)(uintptr_t)rs_ldt || cur == (u32)(uintptr_t)rs_stx || cur == (u32)(uintptr_t)rs_trl) return;
    if (cur - (u32)(uintptr_t)rs_sth < (u32)((const u8 *)rs_end2 - (const u8 *)rs_sth)) return;   // done before
    if (io_st0 && cur < 0x02000000 && ((cur - (u32)(uintptr_t)io_st0) & 0x7FFF) < 136) return;   // an IRQ register site: no switching
    if (xg->tn16[4] != 1 || xg->tn32[4] != 1 || &gba_lnlog_n != &gba_lnlog_max + 1 || (u32 *)&gba_lnlog != &gba_lnlog_max + 2) return;
    u32 dw = (a - (u32)(uintptr_t)&xg->io[0xB0]) >> 2;        // T212: DMA source / destination (a: host address, from .Lstore only)
    const u32 *t = f == 0xE1CB00B0 ? rs_sth : f == 0xE58B0000 ? (dw < 12 && !(a & 3) && (0x6DBu >> dw & 1) ? rs_dmw : rs_stw) : NULL, *ld = f == 0xE1DB00B0 ? rs_ldh : f == 0xE59B0000 ? rs_ldw : NULL;
    if (un) ld = rs_stwu;
    else if (f == 0xE1DB00B0 && !xg->pf_live && (a == 0x04000000 || a - 0x04000100u < 16 || a - 0x04000120u < 12)) ld = rs_ldt;      // T224 (from xl_vb_more: a = the GBA address)
    else if ((f == 0xE1CB00B0 || f == 0xE5CB0000) && (a - 0x04000004 < 2 || a - 0x04000100u < 16)) { t = NULL; if ((a < 0x04000100u || a >= 0x04000104u) && !xg->pf_live) ld = f == 0xE1CB00B0 && (a == 0x04000108 || a == 0x0400010C) ? rs_trl : rs_stx; }
    if (!t && !ld) return;
    s32 d = (s32)((t ? t + 3 * rt : ld) - (miss + 1));
    if (d < -0x800000 || d >= 0x800000) return;
    rs_full[0] = (u32 *)stub_st[0][1] + 3; rs_full[1] = (u32 *)stub_st[0][3] + 3;
    rs_full[2] = (u32 *)stub_ld[0][1] + 3; rs_full[3] = (u32 *)stub_ld[0][3] + 3; rs_full[4] = (u32 *)stub_st[0][0] + 3;
    miss[-1] = 0xEB000000 | ((u32)d & 0xFFFFFF);
    DC_FlushRange(miss - 1, 4);
    IC_InvalidateRange(miss - 1, 4);
    (void)a;
}
#endif
static void emit_irqregs(u32 kbirq, u32 kgen)
{
    const u32 n = sizeof irqregs_code / 4 - 1;           // the last word: generic (not copied)
#ifndef ODSI_DEV
    cb[kbirq] = b_word(0x0, kbirq, cn);                  // beq: io_trap, then irqregs (in NWRAM)
    E(0xE51FF004); io_word = cb + cn; E((u32)(uintptr_t)io_trap); io_idle = 0;
    io_emit();
    io_irq = iot_area;
    u32 *cbk = cb, cnk = cn, clk = climit; const u32 *gen = cb + kgen;
    cb = iot_area; cn = 0; climit = IOT_WORDS; kgen = n;
#else
    cb[kbirq] = b_word(0x0, kbirq, cn);                  // beq irqregs
#endif
    u32 at = cn;
    for (u32 k = 0; k < n; k++) {
        u32 w = irqregs_code[k];
        // irqregs.s words 13..36 decode the miss. Keep just words 20..22
        // (sum the two halves of r10) and jump to the pending-cycle loads.
        // Leave the rest in place so every PC-relative offset stays valid.
        if (!(gba_astra2_off & 1)) {
            if (!gba_native_if_old) {
                if (k >= 10 && k <= 36) w = lazy_if_code[k - 10];
            } else {
                if (k >= 13 && k <= 15) w = irqregs_code[k + 7];
                if (k == 16) w = b_word(0xE, at + k, at + 37);
            }
        }
        if ((w & 0x0F000000u) == 0x0A000000u && ((k + 2 + (u32)((s32)(w << 8) >> 8)) == n))
            w = b_word(w >> 28, at + k, kgen);          // b<cond> generic
        else if (k == n - 1) w = (u32)(uintptr_t)&xl_sink;   // sinkp
        else if ((w & 0xFFFFFFFCu) == 0xE28AA800u) {     // data cost markers
            u32 m = w & 3;
            w = 0xE28AA800u | (m == 1 ? tg->tn16[4] : m == 2 ? tg->tn16[4] + 1u : tg->tn32[4] + 1u);
        }
        else if (w == (0xE58CE000u | OFF_BUSSITE) && gba_xlnobuspc) w = 0xE1A00000u;   // nop
        E(w);
    }
#ifndef ODSI_DEV
    E(0xE51FF004); E((u32)(uintptr_t)gen);               // index n: to the generic path
    DC_FlushRange(iot_area, cn * 4); IC_InvalidateRange(iot_area, cn * 4);
    cb = cbk; cn = cnk; climit = clk;
#endif
}
// Game Pak WS1 and the lower half of WS2. Only a byte load past the
// ROM end has no memory or device side effects here. Keep 0x0D (EEPROM)
// and prefetch credit in xl_io_do. The stub saved r0 and the flags.
static void emit_cart_byte(u32 generic)
{
    E(0xE350000D);                          // cmp r0, #13 (r0 = region >= 10)
    E(b_word(2, cn, generic));              // bhs generic
    E(0xE5DC0000 | OFF_PFLIVE);
    E(0xE3500000);
    E(b_word(1, cn, generic));

    E(0xE92D0006);                          // push {r1, r2}
    ldr_g(0, OFF_ROMSIZE);
    E(0xE3CB14FE);                          // bic r1, r11, #0xFE000000
    E(0xE1510000);                          // cmp r1, r0
    u32 inside = cn; E(0);

    // emit_mem flushes before the call. Use the same sum as xl_pending.
    E(0xE28C1A01);                          // add r1, r12, #4096
    E(0xE1A0280A);                          // mov r2, r10, lsl #16
    E(0xE1A02822);                          // mov r2, r2, lsr #16
    E(0xE082284A);                          // add r2, r2, r10, lsr #16
    E(0xE5910000 | (OFF_TICKP - 4096)); E(0xE0822000);
    E(0xE5910000 | (OFF_INSP - 4096)); E(0xE0822000);
    ldr_g(0, OFF_XLUSED); E(0xE0822000);
    E(0xE5910000 | (OFF_NEXTEV - 4096)); E(0xE1520000);
    u32 due = cn; E(0);
    E(0xE5D10000 | (OFF_HBLL - 4096)); E(0xE3500000);
    u32 lazy = cn; E(0);

    E(0xE08C0C2B);                          // add r0, r12, r11, lsr #24
    E(0xE5D00000 | OFF_TN16);               // tn16[region]
    E(0xE2800001);                          // one internal cycle
    E(0xE08AA800);                          // add r10, r10, r0, lsl #16
    if (!gba_xlnobuspc) E(0xE58CE000 | OFF_BUSSITE);
    E(0xE31B0001);                          // tst r11, #1
    E(0xE1A000AB);                          // mov r0, r11, lsr #1
    E(0x11A00420);                          // movne r0, r0, lsr #8
    u32 sink = cn; E(0xE59FB000);
    E(0xE5CB0000);                          // strb r0, [r11] (only that byte is read)
    E(0xE8BD0006);                          // pop {r1, r2}
    E(0xE49D0004); E(0xE128F000); E(0xE49D0004);
    E(0xE28EF004);                          // add pc, lr, #4
    cb[inside] = b_word(3, inside, cn);     // blo
    cb[due] = b_word(2, due, cn);           // bhs
    cb[lazy] = b_word(1, lazy, cn);         // bne
    E(0xE8BD0006);
    E(b_word(0xE, cn, generic));
    cb[sink] |= (cn - sink - 2) * 4;
    E((u32)(uintptr_t)&xl_sink);
}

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
            if (!load && rm_ok && short_ram()) {               // T111: byte marks
                E(0xE52D2004);          // str r2, [sp, #-4]!
                E(0xE59F2010);          // ldr r2, [pc, #16]       (gba_vmark, below)
                E(0xE7C2C520);          // strb r12, [r2, r0, lsr #10]
                E(0xE2411001);          // sub r1, r1, #1          (last byte)
                E(0xE7C2C521);          // strb r12, [r2, r1, lsr #10]
                E(0xE49D2004);          // ldr r2, [sp], #4
                E(0xEA000000);          // b (over the literal)
                E((u32)(uintptr_t)gba_vmark);
            } else if (!load) {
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

static rec_t rec[AMAX] GBA_NWB;          // v150g: NWRAM
static u8 hmap[16] GBA_DTCMB;                     // GBA reg -> host reg or NOMAP

static inline __attribute__((always_inline)) bool mapped(u32 r) { return hmap[r] != NOMAP; }   // (hmap[15] is always NOMAP)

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
    if (op & 0x0C000000) goto not00;                          // T186: the usual kinds first
    if (rd != 15 && is_dp(op)) goto dp;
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
    dp:;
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
not00:;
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
        if ((cond != 0xE && (cond == 0xF || gba_xlnocondm)) || S || !list || ((list & 0x8000) && !pcl && !pcs) || rn == 15) return K_NO;
        // T145: writeback with the base in the list. LDM: the loaded value stays (no writeback). STM: the old base is
        // stored when it is the first register (else the new one: refused). V-Rally 3: ldmia r2!, {r2, r3, r4}.
        if (W && (list & (1u << rn)) && !(op & (1 << 20)) && (list & ((1u << rn) - 1))) return K_NO;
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

__attribute__((long_call)) const u8 *gba_rom_src(gba_t *g, u32 o, u32 n);   // T271 (gba_run.c)
static bool rom_word(const gba_t *g, u32 a, u32 *out)
{
    u32 o = a & 0x01FFFFFF;
    if ((a >> 24) < 8 || (a >> 24) > 0xD || (a & 3) || o + 4 > g->rom_size) return false;
    const u8 *p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
    if (!p && !(p = gba_rom_src((gba_t *)g, o, 4))) return false;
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
// T66: the Thumb idle counter form (spin_idlecnt): ldr; adds #1; str; ldr; cmp; b<cond>
// back. Interpreted, so the spin skip sees its branch (shape only: interpreting is always
// exact; spin_idlecnt checks the addresses at run time).
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os"))) static bool tloop_idle(const u16 *src, int h, int i)
{
    if (gba_xlnoidle || i - h != 5) return false;
#ifdef ARM9
    __asm__ volatile("b 1f\n .space 78\n1:");               // T251: the place of the old tloop_leaves
#endif
    u32 o0 = src[h], rd = o0 & 7;
    return (o0 & 0xF800) == 0x6800 && src[h + 1] == (0x3001 | rd << 8) && src[h + 2] == (o0 & ~0x0800u) &&
           (src[h + 3] & 0xF807) == (0x6800 | rd);
}
// T93: a backward branch to code that leaves at once (straight code, then B out of from..to
// or BX) is a loop exit placed before the loop, not a polling loop (Monster House 0803aa76:
// the exit test of a search loop, one native exit and one interpreted branch per element).
// T251: conditional branches before the exit too, when they go out of from..to or not past the exit: the code behind the exit is not part
// of a loop then (Pokemon Unbound 089c9cde..089c9cfa: bls out; ...; bne to the pop; pop {pc}; ...; bne back: interpreted at each pass).
__attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os"))) static bool tloop_leaves(const u16 *src, int from, int to)
{
    int far = from;
    for (int i = from; i < to; i++) {
        u32 op = src[i];
        if ((op >> 11) == 0x1C) { int d = i + 2 + ((s32)(op << 21) >> 21); return far <= i && (d < from || d > to); }
        if ((op >> 8) == 0x47 || (op >> 8) == 0xBD) return far <= i;
        if ((op >> 11) > 0x1C || (op >> 8) >= 0xDE) return false;
        if ((op >> 12) == 0xD) { int d = i + 2 + (s8)op; if (d >= from && d <= to && d > far) far = d; }
    }
    return false;
}
static int rom_thumb(const gba_t *g, u32 pc, u16 *out, int max);
static bool tloop_has_counter(const u16 *src, int from, int to);
// T159: 'b head' at pc, 34-64 bytes after the head (constants lie between), reached only by a conditional branch of straight code
// at the head without a store or a counter: a polling loop in two parts (Sports Illustrated Baseball): the spin skip must see it
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os"))) static bool tloop_split(gba_t *g, u32 head, u32 pc)
{
    u16 c[10];
    for (int i = 0; i < 10; i++) {
        if (rom_thumb(g, head + 2 * (u32)i, &c[i], 1) != 1) return false;
        u32 op = c[i];
        if ((op >> 12) == 0xD && (op & 0x0F00) < 0x0E00 && head + 2 * (u32)i + 4 + (u32)((s32)(int8_t)(op & 0xFF) << 1) == pc) return i > 1 && !tloop_has_counter(c, 0, i);
        if (op >= 0xD000 || (op >> 8) == 0x47 || (op >> 8) == 0xBD) return false;
    }
    return false;
}
// T221: b<cond> forward to such a 'b head': the block ends behind it. With the code after the loop in the same block, a store there marked
// each pass as a pass with a write, and the spin skip did not take it (Sports Illustrated Football: 2,100 real passes per frame).
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os"))) static bool tloop_exit(gba_t *g, u32 to)
{
    u16 b;
    return rom_thumb(g, to, &b, 1) == 1 && (b >> 11) == 0x1C && (b & 0x400) && tloop_split(g, to + 4 + (u32)((s32)((u32)b << 21) >> 20), to);
}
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
        if (top >= 0xF0 || top == 0xB4 || top == 0xB5 || top == 0x47 || top == 0xDF) return true;   // T128: a SWI too (Colin: Halt, then a flag)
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
            if (from < -src_pre || (!tloop_has_counter(src, from, i) && !tloop_leaves(src, from, i)) || tloop_idle(src, from, i)) {
                // T167: the loop head lies inside the block: not taken = native, taken = to the interpreter at this branch (a miss exit; aux 1
                // marks it). Rayman Raving Rabbids: a VCOUNT wait that ends at its first pass, 900 times per frame.
                if (from <= 0) return K_NO;
                t = 1;
            }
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
static struct { u32 at, pc, n, x, fm; } miss[3 * AMAX];   // memory misses (sequential exits)
// M3: taken-branch exits with the event due (branch-edge checks, linked-entry
// checks): exit to the target, no xl_seq.
static struct { u32 at, pc; } tex[3 * AMAX];
static int ntex;
// M2c: inline SP PUSH/POP of ROM blocks: the out-of-line slow part per site
// (bl range stub; byte count; miss word with the site's counts; b back).
static struct { u32 at, cont, pc, n, x, bytes; const u32 *stub; } pool[AMAX];
static int npool;
static u32 T_S0, T_S1;                  // T106: the block's GBA code range (start & ~3, end)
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
static u32 *tx_entry GBA_DTCMB, *tx_exit GBA_DTCMB, *tx_plain, *tx_miss;
u32 *jita_arena_lo, *jita_arena_hi;      // for the DEV pc sampler
u32 jita_stub_lo, jita_stub_hi;
// Link slots in use (to unlink on eviction).
#define XL_SLOTS 8192
static u32 *slot_list[XL_SLOTS];
// v149l: each entry's slot target as last written (slots_evict reads a slot only when this is in
// the evicted range: the slot reads were 59 % of slots_evict, one D-cache miss each; Batman Begins
// 1.1 M reads for 845 unlinks per run). Entries keep their index (a removed one: NULL, its index on
// the free list), so slot_hix (slot address -> index, checked on use) finds the entry of a slot
// that is linked again, and its target is set there. Not found (hash collision): one more entry;
// an entry whose slot changed since is dropped when checked (the slot's newest entry is true).
// slot_nocache: an entry could not be added (no room): read every slot (as before) to the flush.
static u32 slot_tgt[XL_SLOTS];
static u16 slot_hix[4096], slot_free[XL_SLOTS];
static u32 slot_nfree;
static bool slot_nocache;
static inline u32 slot_h(const u32 *e) { return ((u32)(uintptr_t)e * 2654435761u) >> 20; }
#ifdef ODSI_DEV
u32 gba_xlnoslotc;                      // A/B XLNOSLOTC: read every slot (before v149l)
#else
#define gba_xlnoslotc 0
#endif
static u32 nslots GBA_DTCMB;            // v150g: DTCM
static u32 rd_n, rd_made;               // v150c: tier-move redirects (see rd_make)


// T99: r10 counts cycles only (high half): one add per flush for the opcodes and the extra cycles. The guest instruction
// count is not kept (every consumer needs n + x; xlate_enter reports the cycles as "instructions", never less than the real
// number). The DEV verifier replays n instructions: there the low half still counts them.
#ifdef ODSI_DEV
#define ONE_CNT (!gba_xlverify)
#else
#define ONE_CNT 1
#endif
static void cnt_join(u32 *n, u32 *x)    // n + x in the x word (<= 255; the rest stays in the n word: same sum)
{
    if (!ONE_CNT) return;
    u32 s = *n + *x;
    *n = s > 255 ? s - 255 : 0; *x = s - *n;
}
XT_NW static void flush(void)
{
    if (ONE_CNT) { px += pn; pn = 0; }
    // Release segments have a 128-cycle limit. A larger DEV segment
    // must not spill an immediate into the rotate field.
    while (px > 255) { E(0xE28AA8FF); px -= 255; }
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
    miss[nmiss].at = cn; miss[nmiss].pc = pc; miss[nmiss].n = pn; miss[nmiss].x = px; miss[nmiss].fm = 0; nmiss++;
    E(0);
}
XT_NW static void add_tex(u32 pc)             // M3: the next word: branch to a taken-branch exit to pc (counts flushed)
{
    if (ntex >= 3 * AMAX) { ovf = true; ovf_cap = true; return; }
    tex[ntex].at = cn; tex[ntex].pc = pc; ntex++;
    E(0);
}
// BL supplies the address of the due branch. A nonnegative difference
// skips that word. Borrow r11 only, preserving all guest registers and NZCV.
static u32 due_stub[5] GBA_NWB __attribute__((aligned(32)));
static const u32 due_code[5] = {
    0xE59CB000 | OFF_DL,   // ldr r11, [r12, #jit_dyn_lim]
    0xE04BB00A,            // sub r11, r11, r10
    0xE04BB80A,            // sub r11, r11, r10, lsl #16
    0xE1E0BFCB,            // mvn r11, r11, asr #31
    0xE04EF10B             // sub pc, lr, r11, lsl #2
};
XT_NW static bool short_due(void) { return tier_base && !gba_xloldchk && !(astra_layout & 4); }
static u32 thumb_seq(void) { return short_due() ? XL_BIAS ? 3 : 2 : 6; }

// M3: the event is due after this taken branch (used > lim): leave to target.
// r10 must hold all counts (flush() first). Flags kept.
static void due_check(u32 target)
{
    if (XL_BIAS && short_due()) {           // T139: the sign of the counter: no load, no call
        E(0xE1E0BFCA);                      // mvn r11, r10, asr #31   (-1: due)
        E(0xE08FF10B);                      // add pc, pc, r11, lsl #2 (0: skip the next word, -1: run it)
        add_tex(target);
        return;
    }
    if (short_due()) {
        E(bl_abs(due_stub));
        add_tex(target);
        return;
    }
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

XT_NW static void tseg(u32 add)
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
static bool ws12_dep;                            // T175: a block has a branch into 0x0A-0x0D (its cost depends on WAITCNT bits 5-10)
static void trefill_k(u32 cond, u32 t, bool keep_credit)
{
    u32 rr = (t >> 24) & 15;
    if (rr - 10 < 4) ws12_dep = true;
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
static u32 *atx_exit GBA_DTCMB;                   // shared ARM exit: str r10 -> jit_dyn_n; r0 = r11; return
static u32 *atx_leave;
// T103: one register contract for all ARM RAM blocks (AX), as Thumb blocks have: in a linked entry and at every link
// exit the guest r0-r9 are in host r0-r9, the flags in the host CPSR, r10 = counts, r12 = g, r10-r14 in g->r.
// Before, every block had its own map, and each link stored and loaded all registers and flags (1942: 19 k entries
// per frame, a quarter of its time). A block that uses r10-r14 often swaps them into hosts it does not need (ax_sw)
// at its start and back at its exits. Shared code in ITCM: emit_ax.
#define AX_MINUSE 3
#define AX_SEQ (-5)                      // the entry of a sequential link, relative to lent (no due check)
static bool AX;
static u8 ax_sw[5][2];
static u32 ax_nsw;
static u32 ax_dmiss;
static u32 *ax_plain, *ax_leave, *ax_dyn, *ax_go, *ax_entry, *ax_reval;
// T235: out of xtranslate (its place in NWRAM is full): the page tests of a linked Thumb RAM block and its own range (store helpers).
static void gw_ldmark(u32 cond, u32 rd, u32 p);
__attribute__((section(".late9"), long_call, noinline)) static void rv_tests(int *gl, u32 lent, u32 ap0, u32 anp, u32 start, u32 end)
{
    for (u32 k = 0; k < anp; k++) {
        gw_ldmark(0xE, SB, ap0 + k);
        gl[k] = (int)(cn - lent);
        E(0xE22EE000 | (u8)rpage_gen(ap0 + k));  // eor lr, lr, #generation
        E(0xE16FEF1E);                           // clz lr, lr
        E(0xE1A0E2AE);                           // lsr lr, lr, #5          (1: not written since)
        E(0xE08FF10E);                           // add pc, pc, lr, lsl #2
        E(0xE1A00000);                           // nop
        add_tex(start);                          // b <leave> (0: changed)   (T235: rv_out changes it)
    }
    ldr_const(0xE, SA, start & ~3u);
    str_g(0xE, SA, OFF_XLLO);
    ldr_const(0xE, SA, end);
    str_g(0xE, SA, OFF_XLHI);
}
#ifndef ODSI_DEV
// T235: the page test of a linked Thumb RAM block failed (r11 = its descriptor; r0-r10, r12 and the flags live). Mostly data beside the code: the
// Flash library runs its poll loop from the stack, its pushes write the same 256 bytes: 2-3 rounds through xlate_enter and get_block per byte of a save.
// Compare the source here and run it; the marks stay "written" (no cache maintenance). A block that is written once and then runs often needs them clean:
// the C way (it cleans them) after 4 compares, then after 8, 16 .. 64 more in the same frame (word 4: frame << 16 | reload << 8 | count).
extern const u32 tx_reval[1];
extern u32 *rv_plain;
__attribute__((used, section(".nwtail01"), naked, target("arm"))) static void tx_reval_code(void)
{
    __asm__(".balign 32\n .global tx_reval, rv_plain\n"
    "tx_reval: push {r0-r6}\n mrs r6, cpsr\n add r3, r12, %[fh]\n ldr r0, [r11, #16]\n ldr r3, [r3, %[fl]]\n ldmia r11, {r1, r2}\n mov r3, r3, lsl #16\n eor r4, r0, r3\n"
    " cmp r4, #0x10000\n orrhs r0, r3, #0x400\n orrhs r0, r0, #4\n sub r0, r0, #1\n tst r0, #0xff\n beq 7f\n str r0, [r11, #16]\n"
    " mov r3, r2, lsl #16\n movs r2, r2, lsr #17\n add r3, r11, r3, lsr #16\n ldrcs r4, [r1], #4\n ldrcs r5, [r3], #4\n bcc 1f\n cmp r4, r5\n bne 8f\n"
    "1: subs r2, r2, #1\n bmi 2f\n ldr r4, [r1], #4\n ldr r5, [r3], #4\n ldr r0, [r1], #4\n cmp r4, r5\n ldr r5, [r3], #4\n bne 8f\n cmp r0, r5\n beq 1b\n"
    "8: msr cpsr_f, r6\n pop {r0-r6}\n ldr r11, [r11, #8]\n ldr pc, rv_plain\n"
    "7: and r1, r0, #0x7f00\n cmp r1, #0x4000\n movlo r1, r1, lsl #1\n mov r0, r0, lsr #16\n orr r1, r1, r1, lsr #8\n orr r0, r1, r0, lsl #16\n str r0, [r11, #16]\n b 8b\n"
    "2: ldr r0, [r11, #12]\n msr cpsr_f, r6\n add r11, r11, r0\n pop {r0-r6}\n mov pc, r11\n"
    "rv_plain: .word 0\n" : : [fh] "I"(offsetof(gba_t, frames) & ~0xFFFu), [fl] "i"(offsetof(gba_t, frames) & 0xFFF));
}
// The end of a block (its source copy comes next, at code word cn + 8): the descriptor and the way to tx_reval; the page tests' branches go there.
__attribute__((section(".late9"), long_call, noinline)) static void rv_out(const int *gl, u32 lent, u32 np, u32 start, const void *src, u32 nw)
{
    u32 at = cn;
    if (ovf || nw > 0x7FFF) return;
    E((u32)(uintptr_t)src & ~3u); E(32 | nw << 16); E(start); E((lent + (u32)gl[np - 1] + 6 - at) * 4); E(0);     // source, its copy, pc, the code after the tests, count
    E(0xE24FB000 | 28);                                      // sub r11, pc, #28     (= the descriptor)
    E(0xE51FF004); E((u32)(uintptr_t)tx_reval);              // ldr pc, [pc, #-4]
    if (ovf) return;
    rv_plain = tx_plain;
    for (u32 k = 0; k < np; k++) { u32 w = lent + (u32)gl[k] + 5; cb[w] = b_word(0xE, w, at + 5); }          // (eor, clz, lsr, add pc, nop, b)
}
#endif
static u32 ax_desc;                      // T105: index of the block's ax_reval words (0: none)
static void ax_unswap(void)
{
    for (u32 i = 0; i < ax_nsw; i++) str_g(0xE, ax_sw[i][1], ax_sw[i][0] * 4u);
    for (u32 i = 0; i < ax_nsw; i++) ldr_g(ax_sw[i][1], ax_sw[i][1] * 4u);
}
static void ax_swapin(void)
{
    for (u32 i = 0; i < ax_nsw; i++) str_g(0xE, ax_sw[i][1], ax_sw[i][1] * 4u);
    for (u32 i = 0; i < ax_nsw; i++) ldr_g(ax_sw[i][1], ax_sw[i][0] * 4u);
}
static void ax_b(u32 cond, const u32 *to) { to = reach(to); E((cond << 28) | 0x0A000000 | (((s32)(to - (cb + cn + 2))) & 0x00FFFFFF)); }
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
    if (A_LINK) {                                // T103: registers and flags stay live
        ax_unswap();
        E(0xE28FE000);                           // add lr, pc, #0      (lr = the slot word)
        E(0xE51FF004);                           // ldr pc, [pc, #-4]
        E((u32)(uintptr_t)atx_exit);             // slot: atx_exit until linked
        E(t);
        return;
    }
    if (!T_LINK) { exit_to(0xE, t); return; }
    if (!gba_astra_off) {
        // On a hit only the slot is needed. The unlinked stub consumes lr
        // and the adjacent target word. Bit 0 marks sequential fallthrough.
        E(0xE24FE004);                           // sub lr, pc, #4 (ldr pc below)
        E(0xE59FF000);                           // ldr pc, [pc, #0]
        E(t);
        E((u32)(uintptr_t)tx_exit);
        return;
    }
    ldr_const(0xE, SA, t);                       // r11 = target (for the shared exit)
    E(0xE1A0E00F);                               // mov lr, pc        (= address of the ldr pc below)
    E(0xE58CE000 | OFF_XLSLOT);                  // str lr, [r12, #xl_slot]
    ldr_const(0xE, 15, (u32)(uintptr_t)tx_exit); // ldr pc, [pc, #slot]
}
// Dynamic exit (BX, POP {pc}; r11 = Thumb target, bit 0 clear) with a
// one-entry inline cache. The cached pc (1 when empty) and slot follow
// the ldr pc. A hit uses the linked entry's budget check. On a miss,
// xl_slot identifies that instruction so the dispatcher can fill both
// words. U=0 identifies a dynamic slot in both layouts. Flags kept.
// Shared table for dynamic exits (returns that alternate between call
// sites miss the one-entry inline cache: Lazarus 906,302 re-links per bench).
// Entry: Thumb target pc, its linked entry. xlate_enter fills it; every
// eviction (slots_evict) and arena_reset clears what it removes.
#define DT_N 1024                       // v151k: entries (was 256: capacity misses, > 256 hot return targets)
static u32 dtab[2 * DT_N + 8] GBA_NWB __attribute__((aligned(32)));     // v150g: NWRAM
// v123: empty entries hold pc 1 (never a Thumb r11: bit 0 clear); 0 is a real target (bx to 0).
static void dtab_clear(void) { for (u32 i = 0; i < DT_N + 4; i++) { dtab[2 * i] = 1; dtab[2 * i + 1] = 0; } }
// v148u: own table for the ARM->Thumb cross-state link (filled after its misses, read only by it).
// Sharing dtab with the Thumb dynamic exits crashed (lazarus frame 16, IRQ stack); see TEST_LOG v148u.
static u32 dtab_x[2 * 256] __attribute__((aligned(32)));
static void dtab_x_clear(void) { for (u32 i = 0; i < 256; i++) { dtab_x[2 * i] = 1; dtab_x[2 * i + 1] = 0; } }
static inline void dtab_x_put(u32 pc, const u32 *lent) { u32 *e = &dtab_x[2 * (((pc >> 2) ^ (pc >> 10)) & 255)]; e[0] = pc; e[1] = (u32)(uintptr_t)lent; }   // T91: hashed as dtab_a
// v151k: 1024 entries, index ((pc ^ pc >> 11) >> 1) & 1023 (was 256, (pc >> 2) & 255: DEV a9lib: 98 % of
// the dispatcher's dynamic relinks found another pc there, Spiderman 3 34 k / 300 frames).
u32 gba_xldtold;                        // A/B XLDTOLD: the old index (256 entries used; emitted code and dtab_put)
static inline u32 dtab_ix(u32 pc) { return gba_xldtold ? (pc >> 1) & 0x1FE : (((pc ^ (pc >> 11)) >> 1) & 0x3FF) * 2; }
static inline void dtab_put(u32 pc, const u32 *lent) { u32 *e = &dtab[dtab_ix(pc)]; e[0] = pc; e[1] = (u32)(uintptr_t)lent; }
// v100: the same for ARM dynamic exits (atx_dyn: BX, MOV pc, LDR pc to ARM
// code): target pc -> the ARM block's linked entry (budget, due, source
// pages). 1942's bytecode engine (IWRAM: ldrpl pc, [r10, r0, lsl #2] per
// opcode) went through xlate_enter on every opcode: dispatcher 51 % of DSi
// time. Empty entry: pc 1 (never an ARM target). xlate_enter fills it after
// an ARM dynamic exit (xl_slot = 2); evictions and arena_reset clear it.
// v151l (rejected): 1024 entries with a hashed index, with or without the v151k tier rule: a9lib +0.44 /
// +0.50 % est (1942 -0.7 %; the bigger table costs more fills than the 53 k refills per 300 frames save).
// T192: the last 2 KB of ITCM (it had 5.2 KB free above the stubs): read at every dynamic ARM jump (Madden 2002: 5,700 per frame), it was in
// NWRAM (cached; most reads missed the 4 KB D-cache).
#define DTAB_A_AT 0x01007800u
#define dtab_a ((u32 *)DTAB_A_AT)
static inline u32 dtab_a_ix(u32 pc) { return 2 * (((pc >> 2) ^ (pc >> 10)) & 255); }   // T91: hashed (1942: 0x03000910 / 0x03001510 shared an entry)
// T191: two ways: an entry that has to go moves to the other slot of its pair (the same cache line); ax_dyn and atx_dyn look there after a miss.
// Madden 2002: its hot functions share slots in pairs (0x03005448 / 0x03004854, 0x03000120 / 0x03002504, ..): 1,000 misses per frame, 1,200 cycles each.
// T239: a second, larger table behind dtab_a (main RAM): every fill goes to both. Madden 2002 has more than 256 hot ARM targets: 305 misses per picture,
// ~1,000 cycles each through xlate_enter and get_block. A hit here is a hit in dtab_a: the target's linked entry tests budget, events and source pages.
// Cleared where dtab_a is cleared. 1 of 16 hits misses on purpose: xlate_enter and get_block must go on seeing hot blocks (T149: thunks are translated again).
#define DB_N 1024
static u32 dtab_b[2 * DB_N] __attribute__((aligned(32), section(".bzz,\"aw\",%nobits@")));
static inline u32 dtab_b_ix(u32 pc) { return 2 * (((pc >> 2) ^ (pc >> 12)) & (DB_N - 1)); }
extern const u32 dtb_tmpl[], dtb_tmpl_end[];              // the search, copied to NWRAM with its two addresses (dtb_code)
static u32 dtb_code[48] __attribute__((section(".nwz"), aligned(32)));
__asm__(".pushsection .latez, \"ax\", %%progbits\n .arm\n .balign 4\n .global dtb_tmpl\n .global dtb_tmpl_end\n"
    // from atx_dyn after a miss in dtab_a: r11 = target, r12 = g, r10 = cycles; the GBA registers are in g, the frame of xlink is on the stack
    "dtb_tmpl:\n ldr r2, 8f\n eor r1, r11, r11, lsr #10\n mov r1, r1, lsl #20\n mov r1, r1, lsr #22\n add r2, r2, r1, lsl #3\n ldmia r2, {r3, r4}\n"
    " cmp r3, r11\n bne 1f\n tst r10, #0xF0000\n beq 1f\n"
    " eor r5, r11, r11, lsr #8\n and r5, r5, #0x3FC\n ldr r6, 7f\n add r6, r6, r5, lsl #1\n ldmia r6, {r7, r8}\n cmp r7, #1\n eorne r9, r6, #8\n stmneia r9, {r7, r8}\n"   // as dtab_a_put
    " stmia r6, {r3, r4}\n mov r11, r4\n ldr pc, 9f\n"
    "1: str r10, [r12, #%c0]\n mov r0, r11\n pop {r4-r11, pc}\n"
    "7: .word 0x01007800\n8: .word 0\n9: .word 0\ndtb_tmpl_end:\n .popsection\n" : : "i"(OFF_DN));
// all changes of dtab_b, away from the hot code: lent: put; hi: entries into [lo, hi) go (pc = lo); else: clear
__attribute__((noinline, long_call, section(".latez"))) static void dtb_op(u32 pc, const u32 *lent, const u32 *hi)
{
    if (lent) { u32 *q = &dtab_b[dtab_b_ix(pc)]; q[0] = pc; q[1] = (u32)(uintptr_t)lent; return; }
    for (u32 i = 0; i < DB_N; i++) if (!hi || (dtab_b[2 * i + 1] >= pc && dtab_b[2 * i + 1] < (u32)(uintptr_t)hi)) { dtab_b[2 * i] = 1; dtab_b[2 * i + 1] = 0; }
}
static void dtb_emit(void);
// the search to NWRAM; go: ax_go
__attribute__((noinline, long_call, section(".latez"))) static void dtb_install(const u32 *go)
{
    u32 nw = (u32)(dtb_tmpl_end - dtb_tmpl);
    for (u32 k = 0; k < nw; k++) dtb_code[k] = dtb_tmpl[k];
    dtb_code[nw - 2] = (u32)(uintptr_t)dtab_b; dtb_code[nw - 1] = (u32)(uintptr_t)go;
    DC_FlushRange(dtb_code, sizeof dtb_code); IC_InvalidateRange(dtb_code, sizeof dtb_code);
    dtb_op(0, NULL, NULL);
    dtb_emit();
}
__attribute__((noinline, long_call, section(".latez"))) static void dtab_a_put(u32 pc, const u32 *lent)
{
    dtb_op(pc, lent, NULL);
    u32 i = dtab_a_ix(pc), *e = &dtab_a[i], *o = &dtab_a[i ^ 2];
    if (e[0] != pc) {
        if (e[0] != 1) { o[0] = e[0]; o[1] = e[1]; }
        else if (o[0] == pc) { o[0] = 1; o[1] = 0; }
    }
    e[0] = pc; e[1] = (u32)(uintptr_t)lent;
}
static inline bool dtab_a_has(u32 pc) { u32 i = dtab_a_ix(pc); return dtab_a[i] == pc || dtab_a[i ^ 2] == pc; }
static void dtab_a_clear(void) { for (u32 i = 0; i < 256; i++) { dtab_a[2 * i] = 1; dtab_a[2 * i + 1] = 0; } }
// Shared Thumb return. LR points to the site's dynamic marker, cached
// guest PC and link. Both exits preserve the guest flags and the stack.
static u32 return_stub[44] GBA_NWB __attribute__((aligned(32)));
static bool shared_return(void)
{
    return tier_base && !gba_astra_off && !(gba_astra2_off & 16) &&
           !gba_xlnodyn && !gba_xlnodt && !gba_xldtold;
}
static void build_return_stub(void)
{
    if (!shared_return()) return;
    const u32 code[] = {
        0xE52D0004,                         // push {r0}
        0xE1A00C2B, 0xE200000F, 0xE08C0000, // target region
        0xE5D00000 | OFF_TNS16,             // ldrb r0, [r0, #tns16]
        0xE08AA800,                         // add r10, r10, r0, lsl #16
        0xE59E0004, 0xE04B0000,             // r0 = target - cached PC
        0xE16F0F10, 0xE1A002A0, 0xE08FF100, 0xE1A00000,
        0xEA000001,                         // b 15 (table lookup)
        0xE49D0004, 0xE59EF008,             // pop {r0}, ldr pc, [lr, #8]
        0xE52DE004,                         // push {lr}
        0xE59F0000, 0xEA000000, (u32)(uintptr_t)dtab,
        0xE02BE5AB, 0xE1A0EA8E, 0xE1A0EB2E, 0xE080018E, // dtab_ix
        // T236: about 1 of 256 table hits (the low bits of the cycle count are 0) reads another entry and misses: xlate_enter then gives the site's own
        // one-entry cache this caller. A site kept its first caller for ever; with a rare one every return came here (Circle of the Moon: 3,500
        // per frame, 11 % of the time, by luck of the start). Frequent callers win by their number.
        0xE1A0E40A, 0xE16FEF1E, 0xE1A0E1AE, 0xE080018E, // lr = r10 << 8; clz; >> 3 (0 or 1-4); r0 += 8 * lr
        0xE590E000, 0xE04EE00B,
        0xE16FEF1E, 0xE1A0E2AE, 0xE08FF10E, 0xE1A00000,
        0xEA000003,                         // b 34 (unlinked)
        0xE590E004, 0xE28DD004, 0xE49D0004, 0xE1A0F00E,
        0xE49DE004, 0xE49D0004,             // pop lr, then r0
        0xE58CE000 | OFF_XLSLOT,            // publish the site
        0xE51FF004, (u32)(uintptr_t)tx_plain
    };
    _Static_assert(sizeof code <= sizeof return_stub, "Thumb return stub");
    memcpy(return_stub, code, sizeof code);
    DC_FlushRange(return_stub, sizeof code);
    IC_InvalidateRange(return_stub, sizeof code);
}
static void trefill_dyn(void);
static void exit_dyn(void)
{
    if (T_LINK && shared_return()) {
        E(bl_abs(return_stub));
        E(0xE51FF000);                       // marker for the dispatcher
        E(1);
        E((u32)(uintptr_t)tx_exit);
        return;
    }
    trefill_dyn();
    if (!T_LINK || gba_xlnodyn) { E(epi_branch(0xE)); return; }
    u32 site;
    if (!gba_astra_off) {
        E(0xE59FE01C);                           // 0 ldr lr, [pc, #28] (9)
        E(0xE04BE00E);                           // 1 sub lr, r11, lr
        E(0xE16FEF1E);                           // 2 clz lr, lr
        E(0xE1A0E2AE);                           // 3 lsr lr, lr, #5
        E(0xE08FF10E);                           // 4 add pc, pc, lr, lsl #2
        E(0xE1A00000);                           // 5 nop
        E(0xEA000003);                           // 6 b miss (11)
        E(0xE24FE004);                           // 7 sub lr, pc, #4
        site = cn;
        E(0xE51FF000);                           // 8 ldr pc, [pc, #-0] (U=0 marks dynamic)
        E(1);                                    // 9 cached pc
        E((u32)(uintptr_t)tx_exit);              // 10 slot
    } else {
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
        site = cn - 2;
    }
    if (!gba_xlnodt) {
        // Per-site miss: the shared table dtab (target pc -> linked entry,
        // filled by xlate_enter) before leaving. Flags kept (no compare
        // instruction); r0 lent through the stack (DTCM).
        E(0xE52D0004);                           // str r0, [sp, #-4]!
        ldr_const(0xE, 0, (u32)(uintptr_t)dtab); // ldr r0, =dtab
        if (!gba_xldtold) {                      // v151k: ((pc ^ pc >> 11) >> 1) & 1023, x8
            E(0xE02BE5AB);                       // eor lr, r11, r11, lsr #11
            E(0xE1A0EA8E);                       // mov lr, lr, lsl #21
            E(0xE1A0EB2E);                       // mov lr, lr, lsr #22
            E(0xE080018E);                       // add r0, r0, lr, lsl #3
        } else {
            E(0xE20BEFFF);                       // and lr, r11, #0x3FC     (index (pc >> 2) & 255, x4)
            E(0xE080008E);                       // add r0, r0, lr, lsl #1  (8-byte entries)
        }
        E(0xE590E000);                           // ldr lr, [r0]            (entry pc)
        E(0xE04EE00B);                           // sub lr, lr, r11
        E(0xE16FEF1E);                           // clz lr, lr
        E(0xE1A0E2AE);                           // lsr lr, lr, #5          (1: hit)
        E(0xE08FF10E);                           // add pc, pc, lr, lsl #2
        E(0xE1A00000);                           // nop
        u32 bmiss = cn; E(0);                    // b miss
        E(0xE590E004);                           // ldr lr, [r0, #4]        (linked entry)
        E(0xE49D0004);                           // ldr r0, [sp], #4
        if (gba_astra_off) {
            E(0xE24FB000 | ((cn + 2 - site) * 4));
            E(0xE58CB000 | OFF_XLSLOT);
        }
        E(0xE1A0F00E);                           // mov pc, lr
        cb[bmiss] = b_word(0xE, bmiss, cn);
        E(0xE49D0004);                           // miss: ldr r0, [sp], #4
    }
    E(0xE24FE000 | ((cn + 2 - site) * 4));       // sub lr, pc, #site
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
XT_NW static void tpost(u32 n, bool data)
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

XT_NW static u32 src_reg(u32 r, u32 pcval, u32 *used, u32 *cache_r, u32 *cache_h)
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

XT_NW static void emit_dp(const rec_t *rc)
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
// register form. S = 0, or (T8a) an arithmetic S = 1 form (same NZCV); rn mapped or none (MOV/MVN).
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
    bool test = opc >= 8 && opc <= 11;                  // T8a: CMP/CMN (flags only)
    u32 hn = nrn ? 0 : mapped(rn) ? hmap[rn] : (ldr_g(SB, rn * 4), SB);
    u32 hd = test ? 0 : mapped(rd) ? hmap[rd] : SB;
    E(0xE0000000 | (0xEu << 28) | (op & 0x01F00000) | (hn << 16) | (hd << 12) | SA);
    if (!test && !mapped(rd)) str_g(0xE, SB, rd * 4);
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

// T347: BIOS Div (SWI 06h) of translated code (Digimon - Battle Spirit 2: 770 per frame in a palette fade, ~3,600 cycles each; Cruis'n 97 per frame).
// In: guest r0, r1 = host r0, r1; r12 = g, r10 = the cycles (0 or more: due). Out: r0, r1, r3 as gba_hle_swi. Flags and all other registers stay.
// Returns to lr + 4; to lr (the miss exit: the interpreter) for a division by zero and with less than 128 cycles to the end of the run (as xl_arm_op).
__attribute__((naked, used, noinline, section(".nwx"), target("arm"), aligned(32))) static void xl_div6(void)
{
    __asm__ volatile(
        " stmfd sp!, {r2, r4, lr}\n mrs r2, cpsr\n cmn r10, #0x800000\n bpl 9f\n movs r11, r1\n beq 9f\n rsbmi r1, r1, #0\n eor r11, r11, r0\n"
        " movs r4, r0\n rsbmi r0, r0, #0\n clz r3, r1\n clz lr, r0\n subs lr, r3, lr\n mov r3, #0\n bmi 5f\n"
        " rsb lr, lr, #31\n add lr, lr, lr, lsl #1\n add pc, pc, lr, lsl #2\n nop\n"
        " cmp r0, r1, lsl #31\n subcs r0, r0, r1, lsl #31\n adc r3, r3, r3\n cmp r0, r1, lsl #30\n subcs r0, r0, r1, lsl #30\n adc r3, r3, r3\n cmp r0, r1, lsl #29\n subcs r0, r0, r1, lsl #29\n adc r3, r3, r3\n cmp r0, r1, lsl #28\n subcs r0, r0, r1, lsl #28\n adc r3, r3, r3\n cmp r0, r1, lsl #27\n subcs r0, r0, r1, lsl #27\n adc r3, r3, r3\n cmp r0, r1, lsl #26\n subcs r0, r0, r1, lsl #26\n adc r3, r3, r3\n cmp r0, r1, lsl #25\n subcs r0, r0, r1, lsl #25\n adc r3, r3, r3\n cmp r0, r1, lsl #24\n subcs r0, r0, r1, lsl #24\n adc r3, r3, r3\n cmp r0, r1, lsl #23\n subcs r0, r0, r1, lsl #23\n adc r3, r3, r3\n cmp r0, r1, lsl #22\n subcs r0, r0, r1, lsl #22\n adc r3, r3, r3\n cmp r0, r1, lsl #21\n subcs r0, r0, r1, lsl #21\n adc r3, r3, r3\n cmp r0, r1, lsl #20\n subcs r0, r0, r1, lsl #20\n adc r3, r3, r3\n cmp r0, r1, lsl #19\n subcs r0, r0, r1, lsl #19\n adc r3, r3, r3\n cmp r0, r1, lsl #18\n subcs r0, r0, r1, lsl #18\n adc r3, r3, r3\n cmp r0, r1, lsl #17\n subcs r0, r0, r1, lsl #17\n adc r3, r3, r3\n cmp r0, r1, lsl #16\n subcs r0, r0, r1, lsl #16\n adc r3, r3, r3\n cmp r0, r1, lsl #15\n subcs r0, r0, r1, lsl #15\n adc r3, r3, r3\n cmp r0, r1, lsl #14\n subcs r0, r0, r1, lsl #14\n adc r3, r3, r3\n cmp r0, r1, lsl #13\n subcs r0, r0, r1, lsl #13\n adc r3, r3, r3\n cmp r0, r1, lsl #12\n subcs r0, r0, r1, lsl #12\n adc r3, r3, r3\n cmp r0, r1, lsl #11\n subcs r0, r0, r1, lsl #11\n adc r3, r3, r3\n cmp r0, r1, lsl #10\n subcs r0, r0, r1, lsl #10\n adc r3, r3, r3\n cmp r0, r1, lsl #9\n subcs r0, r0, r1, lsl #9\n adc r3, r3, r3\n cmp r0, r1, lsl #8\n subcs r0, r0, r1, lsl #8\n adc r3, r3, r3\n cmp r0, r1, lsl #7\n subcs r0, r0, r1, lsl #7\n adc r3, r3, r3\n cmp r0, r1, lsl #6\n subcs r0, r0, r1, lsl #6\n adc r3, r3, r3\n cmp r0, r1, lsl #5\n subcs r0, r0, r1, lsl #5\n adc r3, r3, r3\n cmp r0, r1, lsl #4\n subcs r0, r0, r1, lsl #4\n adc r3, r3, r3\n cmp r0, r1, lsl #3\n subcs r0, r0, r1, lsl #3\n adc r3, r3, r3\n cmp r0, r1, lsl #2\n subcs r0, r0, r1, lsl #2\n adc r3, r3, r3\n cmp r0, r1, lsl #1\n subcs r0, r0, r1, lsl #1\n adc r3, r3, r3\n cmp r0, r1, lsl #0\n subcs r0, r0, r1, lsl #0\n adc r3, r3, r3\n"
        "5: cmp r4, #0\n rsbmi r1, r0, #0\n movpl r1, r0\n cmp r11, #0\n rsbmi r0, r3, #0\n movpl r0, r3\n"
        " ldr r11, [r12, #%c[ep]]\n ldr r4, 8f\n add r11, r11, #1\n str r11, [r12, #%c[ep]]\n str r4, [r12, #%c[bl]]\n"
        " msr cpsr_f, r2\n ldmfd sp!, {r2, r4, lr}\n add pc, lr, #4\n"
        "9: msr cpsr_f, r2\n ldmfd sp!, {r2, r4, pc}\n8: .word 0xE3A02004\n"
        :: [ep] "i" (offsetof(gba_t, epoch)), [bl] "i" (offsetof(gba_t, bios_last)));
}
#define DIV_OP 0xE0803190u              // "umull r3, r0, r0, r1": refused by classify (rm == RdHi)
__attribute__((long_call, noinline, section(".twlz.text"), target("thumb"), optimize("Os"))) static void emit_mull2(const rec_t *rc);
static __attribute__((noinline)) void emit_mull(const rec_t *rc) { emit_mull2(rc); __asm__ volatile("b 1f\n .space 252\n 1:"); }      // T347: old place and size (filler)
__attribute__((long_call, noinline, section(".twlz.text"), target("thumb"), optimize("Os"))) static int swi_rec(const void *src, u32 i, u32 st, rec_t *r)    // scan: an instruction that ends the block: st: start | Thumb
{
    u32 pc, x = 40;
    if (st & 1) {
        if (((const u16 *)src)[i] != 0xDF06) return K_NO;
        pc = st - 1 + 2 * i; r->pcv = pc + 4;
        x += tg->tns16[((pc + 2) >> 24) & 15];                   // a taken branch to the next instruction (gba_xl_swiwait)
    } else {
        if (((const u32 *)src)[i] >> 16 != 0xEF06) return K_NO;
        pc = st + 4 * i; r->pcv = pc + 8;
    }
    if (tg->on_swi || tg->on_trace || !XL_BIAS) return K_NO;
    r->pc = pc; r->op = DIV_OP; r->aux = 0; r->n = 1; r->rd = 0; r->extra = (u8)x;
    return r->kind = K_MULL;
}
static void emit_mull2(const rec_t *rc)
{
    if (rc->op == DIV_OP) {
        flush();
        if (hmap[0] == 0 && hmap[1] == 1 && hmap[3] == 3) E(bl_abs((const u32 *)(uintptr_t)xl_div6));
        add_miss(rc->pc);
        px += rc->extra;
        return;
    }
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

// Facts are valid only along a straight-line path. Never specialize a
// register from its observed value at translation time. A label, a call
// or an unmodelled instruction kills all facts.
typedef struct { u32 valid, v[16]; } addr_facts;
XT_NW static void addr_note(addr_facts *f, const rec_t *r)
{
    u32 op = r->op, rd = (op >> 12) & 15, rn = (op >> 16) & 15;
    if (r->kind == K_CONST) {
        f->v[r->rd] = r->aux;
        f->valid |= 1u << r->rd;
    } else if (r->kind == K_LDST || r->kind == K_HALF) {
        if (op & (1u << 20)) f->valid &= ~(1u << rd);
        if (!(op & (1u << 24)) || (op & (1u << 21))) f->valid &= ~(1u << rn);
    } else if (r->kind == K_DP) {
        u32 k = (op >> 21) & 15;
        if (k >= 8 && k <= 11) return;     // tests have no destination
        u32 valid = f->valid, rhs;
        f->valid &= ~(1u << rd);
        if (op >> 28 != 14 || (!T_THUMB && vbit(xl_vm, (r->pc - xl_vstart) >> 2))) return;
        if (op & (1u << 25)) {
            u32 sh = ((op >> 8) & 15) * 2, imm = op & 255;
            rhs = sh ? (imm >> sh) | (imm << (32 - sh)) : imm;
        } else {
            if ((op & 0x70) || !(valid & (1u << (op & 15)))) return;
            rhs = f->v[op & 15] << ((op >> 7) & 31);
        }
        if (k == 13) f->v[rd] = rhs;
        else if (k == 15) f->v[rd] = ~rhs;
        else if (!(valid & (1u << rn))) return;
        else if (k == 4) f->v[rd] = f->v[rn] + rhs;
        else if (k == 2) f->v[rd] = f->v[rn] - rhs;
        else if (k == 12) f->v[rd] = f->v[rn] | rhs;
        else return;
        f->valid |= 1u << rd;
    } else f->valid = 0;
}

// T144: quiet stores. A store of translated code to a constant IWRAM address (STR rX, [pc, #n]: V-Rally 3, Star Wars and
// Stuntman keep the variables of their ARM routines between the code) marked its page as written: each block of the page
// was compared with its source again (V-Rally 3: 331 per frame, 15 % of its time). When the word is not in the source of
// any translated block, no mark is needed: qs_code = words in a block's source (or the mixer loop) at any
// time of this run, qs_quiet = words with such a store since the last arena reset. A block that covers a quiet word: the
// translation fails, which resets the arena (all quiet stores go); the word is code from then on.
static struct { u32 code[256], quiet[256], bad, pad[511]; } qs __attribute__((section(".late9.d")));   // 4 KB: the data behind it keeps its cache sets
#define QS_FN __attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os")))
bool qs_store2(u32 a); bool qs_range2(u32 a, u32 n);          // T323: below; the jumps have the old sizes: the code behind keeps its address
__attribute__((naked, noinline, long_call, section(".late9"), target("thumb"))) static bool qs_store(u32 a)
{
    __asm__("0: push {r4}\n ldr r4, 1f\n mov ip, r4\n pop {r4}\n bx ip\n .align 2\n1: .word qs_store2\n .space 72 - (. - 0b)\n");
}
__attribute__((naked, noinline, long_call, section(".late9"), target("thumb"))) static bool qs_range(u32 a, u32 n)
{
    __asm__("0: push {r4}\n ldr r4, 1f\n mov ip, r4\n pop {r4}\n bx ip\n .align 2\n1: .word qs_range2\n .space 96 - (. - 0b)\n");
}
static bool direct_ram(const addr_facts *f, const rec_t *r, u32 kind, u32 host, u32 mask)
{
    u32 op = r->op, rn = (op >> 16) & 15, rd = (op >> 12) & 15;
    bool half = r->kind == K_HALF, load = op & (1u << 20);
    if (T_PF || !rm_ok || XV_JR || (op >> 28) != 14 || !(op & (1u << 24)) ||
        (op & (1u << 21)) || !mapped(rd)) return false;
    if (rn != 15 && !(f->valid & (1u << rn))) return false;
    u32 a = rn == 15 ? r->pcv : f->v[rn];
    u32 off;
    if (half ? !(op & (1u << 22)) : (op & (1u << 25))) {
        if (!(f->valid & (1u << (op & 15))) || (!half && (op & 0x70))) return false;
        off = f->v[op & 15] << (half ? 0 : (op >> 7) & 31);
    } else off = half ? ((op >> 4) & 0xF0) | (op & 15) : op & 4095;
    a = (op & (1u << 23)) ? a + off : a - off;
    u32 region = a >> 24;
    if ((region != 2 && region != 3) || (a & mask)) return false;
    if (!load && !T_ROMBLK && region == T_S0 >> 24) {        // T106: a store from RAM code: not into the block itself
        u32 m = region == 3 ? 0x7FFFu : 0x3FFFFu, o = a & m, o0 = T_S0 & m;
        if (o + 4 > o0 && o < o0 + (T_S1 - T_S0)) return false;
    }
    u8 *ptr = region == 3 ? tg->iwram + (a & 0x7FFF) : tg->ewram + (a & 0x3FFFF);
    if (!load && !qs_store(a)) {
        ldr_const(14, SB, (u32)(uintptr_t)gba_rdp(rpage(a)));
        E(0xE5CEC000);                    // strb r12, [lr] (rm_ok guarantees zero)
    }
    ldr_const(14, SA, (u32)(uintptr_t)ptr);
    E(host | (hmap[rd] << 12));
    px += (region == 3 ? 1u : kind <= 1 ? 6u : 3u) + load;
    return true;
}

// ------------------------------------------------------------ T96: fast accesses ---
// A GBA IWRAM / EWRAM / Game Pak ROM access without a stub: the host address is the GBA address (+ one constant: EWRAM,
// ROM; T98: the IWRAM copy is at the GBA address), and the access is an LDRT / STRT (user permission). fm_begin gives
// user permission only to these windows, so each other address (I/O, VRAM, mirrors, another region) aborts before it
// does anything. T98: the counts stay pending (the cost is known). fm_fault then points the site (one word) to a
// thunk with the stub call, exact counts and the way back. Site forms (a = r11 or the base register, [d] = region
// constant into r11):
//   ldr / ldrb     [d] | ldrt rd, [a] (or with the instruction's own post-increment)
//   ldrsb          [d] | ldrbt rd | lsl rd, #24 | asr rd, #24
//   ldrh / ldrsh   [d] | eor r11, a, a, lsl #31 (odd: abort) | ldrbt lr | ldrh rd
//   str / strb     [d] | strt rd | ldr lr, =mark base | strb r12, [lr, a, lsr #8]
//   strh           [d] | eor | strbt rd | strh rd | mark
//   ranges         [d] | first and last word with user permission | (stores: marks) | the transfer
// The miss exit has the word FM_MAP | region << 22 | guest rd (range: words - 1) << 18 | words from the site to the
// way back << 15 | range << 14 | mirror << 13 (T318) | distance to the site, before it.
#define FM_MAP 0xF7000000u
static bool fm_on;                      // the MPU map is set and its self-test passed
static u16 fm_hist[8192] __attribute__((section(".late9.d")));   // T129: tag << 3 | state; an entry is valid only for its own pc (Doom: 27 % of the slots shared)
//   // by GBA pc: 0 none, 1 IWRAM, 2 EWRAM, 3 ROM, 4 use the stub; T318: 5 / 6 IWRAM / EWRAM at any mirror address
extern u8 *gba_rom_win; static u32 fm_rom;     // T97: bytes of the Game Pak ROM in the user-readable windows (0: none)
#define FM_TN 1024
#define FM_TW 20
static u32 fm_th[FM_TN][FM_TW] __attribute__((section(".late9.d"), aligned(32)));   // T98: [0] site, [1] its access word, [2] its branch, [3..] code
static u32 fm_ti;
static inline u32 fm_ix(u32 pc) { return ((pc >> 1) ^ (pc >> 14)) & 8191; }
static inline u32 fm_tag(u32 pc) { return (pc >> 13) & 0x1FFF; }   // bits 13-25: with the index one pc of 02/03/08/09
static inline u32 fm_get(u32 pc) { u32 h = fm_hist[fm_ix(pc)]; return h >> 3 == fm_tag(pc) ? h & 7 : 0; }
#define FM_FN __attribute__((noinline, section(".late9"), target("thumb"), optimize("Os")))
FM_FN static u32 fm_delta(u32 reg)      // host - GBA address
{
    return reg == 2 ? (u32)(uintptr_t)gba_rom_win - 0x08000000u : reg ? (u32)(uintptr_t)tg->ewram - 0x02000000u : 0;
}
FM_FN static u32 fm_addw(u32 reg, u32 rn, bool undo)   // add / sub r11, rn, #constant (EWRAM: multiple of 256 KB, ROM: of 1 MB)
{
    u32 d = fm_delta(reg);
    return (rn << 16) | (reg == 2 ? (undo ? 0xE280B600 : 0xE240B600) | ((0u - d) >> 20) : (undo ? 0xE240B700 : 0xE280B700) | (d >> 18));
}
FM_FN static u32 fm_cost(u32 reg, u32 am, bool load)
{
    if (reg == 2) return (am == 3 ? tg->tn32[8] : tg->tn16[8]) + 1u;
    return (reg ? (am == 3 ? 6u : 3u) : 1u) + load;
}
FM_FN static u32 fm_costr(u32 reg, u32 n, bool load)   // a range of n words
{
    return (reg == 2 ? tg->tn32[8] + (n - 1) * tg->ts32[8] : reg ? 6 * n : n) + load;
}
static u32 *vst[4];                     // T123: halfword / word stores to VRAM [amask] (NULL: none)
static u32 *os_iw;                      // T122: see emit_os (NULL: none)
FM_FN static bool fm_osok(void) { return os_iw && T_S0 - 0x03000000u < 0x8000 && T_S1 - T_S0 <= 508; }
// T149: the regions of a block's accesses, by a dry run of its records from the registers at its entry (it runs next): straight on,
// loads from the memory of now, conditional results unknown. Only a guess: a wrong one aborts once and gets its thunk.
static u8 ev_gr[AMAX]; static u32 ev_start, ev_sh;
static s8 rec_at[2 * AMAX + 2];
typedef struct pre_s pre_t; extern pre_t *gba_pre; static u32 ev_w[2] __attribute__((section(".bzz,\"aw\",%nobits@"))), ev_poll __attribute__((section(".bzz,\"aw\",%nobits@"))); static bool ev_in __attribute__((section(".bzz,\"aw\",%nobits@")));   // T308
static bool code_word(const gba_t *g, u32 a, u32 *v);
FM_NW static u32 ev_rg(u32 pc, u32 rn)                       // region of the access at pc (unknown: the base at the entry)
{
    u32 k = (pc - ev_start) >> ev_sh;
    int i = k < 2 * AMAX + 2 ? rec_at[k] : -1;
    return i >= 0 && ev_gr[i] != 0xFF ? ev_gr[i] : tg->r[rn] >> 24;
}
#define EV_CO(r) ((r) < 8 ? 0x45432100u >> (4 * (r)) & 15 : (r) < 16 ? 0x04444476u >> (4 * ((r) - 8)) & 15 : 0)   // region -> code (T312)
// T315: the code of access i for the list, in the walk of ev_run (r15 not, r13 only once, at most 19 accesses). p: the two words, bits used, r13 seen
typedef struct { u32 w[2], sh; bool sp; } evp_t;
void ev_pack2(evp_t *p, const rec_t *q, u32 kw, u32 c);
__attribute__((noinline, naked, section(".latez"), target("thumb"))) static void ev_pack(evp_t *p, const rec_t *q, u32 kw, u32 c)     // T320: 148 bytes before; + 8: ev_go is 8 smaller, the code behind it keeps its address
{
    __asm__("0: push {r4}\n ldr r4, 1f\n mov ip, r4\n pop {r4}\n bx ip\n .align 2\n1: .word ev_pack2\n .space 156 - (. - 0b)\n");
}
__attribute__((used, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) void ev_pack2(evp_t *p, const rec_t *q, u32 kw, u32 c)       // kw: the address is known, c
{
    u32 sh = p->sh, *w = p->w, i = (u32)(q - rec), rn = (q->op >> 16) & 15, ad = kw ? c : tg->r[rn];
    if (ad >> 24 == 3 && (ad & 0xFF0000) && !(ad & 0x8000)) *w |= 1u << 30;      // T318: mirror addresses (Classic NES Series)
    if (ad >> 24 == 2 && (ad & 0xFC0000)) *w |= 1u << 31;
    if (kw) { c = c >> 24 < 0xFE ? c >> 24 : 0xFE; ev_gr[i] = (u8)c; }
    if (rn == 15 || sh > 54) return;
    if (rn == 13) { if (p->sp) return; p->sp = true; }
    if (!kw) c = tg->r[rn] >> 24;
    p->sh = sh + 3; c = EV_CO(c);
    if (sh >= 30) { sh -= 30; w++; }
    *w |= c << sh;
}
FM_FN static void ev_run(gba_t *g, u32 nr, evp_t *ep)
{
    u32 r[16], kn = 0x7FFF, w;
    for (u32 i = 0; i < 15; i++) r[i] = g->r[i];
    for (u32 i = 0; i < nr; i++) {
        const rec_t *q = &rec[i];
        u32 op = q->op, rd = (op >> 12) & 15, rn = (op >> 16) & 15, rm = op & 15, v = 0, a = 0;
        bool al = (op >> 28) == 14, ok = false;
        r[15] = q->pcv; kn |= 0x8000;
        switch (q->kind) {
        case K_CONST: r[q->rd] = q->aux; kn |= 1u << q->rd; continue;
        case K_BL: r[14] = q->aux; kn |= 1u << 14; continue;
        case K_MRS: break;
        case K_MULL: kn &= ~(1u << rn); break;
        case K_MUL: {
            u32 rs = (op >> 8) & 15, ac = op & (1u << 21);
            ok = (kn >> rm & 1) && (kn >> rs & 1) && (!ac || (kn >> rd & 1));
            v = r[rm] * r[rs] + (ac ? r[rd] : 0); rd = rn;
            break;
        }
        case K_DP: {
            u32 oc = (op >> 21) & 15, b;
            if ((oc & 12) == 8) continue;
            if (op & (1u << 25)) { u32 k = (op >> 7) & 30; b = op & 255; if (k) b = b >> k | b << (32 - k); ok = true; }
            else {
                u32 rs = (op >> 8) & 15, k = (op >> 7) & 31, ty = (op >> 5) & 3;
                ok = kn >> rm & 1; b = r[rm];
                if (op & 16) { ok = ok && (kn >> rs & 1); k = r[rs] & 255; if (!k) ty = 0; }
                else if (!k && ty) { if (ty == 3) ok = false; k = 32; }
                if (ty == 0) b = k < 32 ? b << k : 0;
                else if (ty == 1) b = k < 32 ? b >> k : 0;
                else if (ty == 2) b = (u32)((s32)b >> (k < 32 ? k : 31));
                else { k &= 31; if (k) b = b >> k | b << (32 - k); }
            }
            if (oc != 13 && oc != 15) ok = ok && (kn >> rn & 1);
            a = r[rn];
            switch (oc) {
            case 0: v = a & b; break; case 1: v = a ^ b; break; case 2: v = a - b; break; case 3: v = b - a; break; case 4: v = a + b; break;
            case 12: v = a | b; break; case 13: v = b; break; case 14: v = a & ~b; break; case 15: v = ~b; break;
            default: ok = false;
            }
            break;
        }
        case K_LDST: case K_HALF: {
            bool half = q->kind == K_HALF, P = op & (1u << 24), reg = half ? !(op & (1u << 22)) : (op & (1u << 25)) != 0;
            u32 o = half ? ((op >> 4) & 0xF0) | rm : op & 0xFFF;
            ok = kn >> rn & 1;
            if (reg) {
                o = r[rm]; ok = ok && (kn >> rm & 1);
                if (!half) { u32 k = (op >> 7) & 31, ty = (op >> 5) & 3; if (!ty) o <<= k; else if (ty == 1) o = k ? o >> k : 0; else if (ty == 2) o = (u32)((s32)o >> (k ? k : 31)); else if (k) o = o >> k | o << (32 - k); else ok = false; }
            }
            u32 e = op & (1u << 23) ? r[rn] + o : r[rn] - o;
            a = P ? e : r[rn];
            bool kw = ok || (!P && (kn >> rn & 1));
            ev_pack(ep, q, kw, a);
            if (!P || (op & (1u << 21))) { r[rn] = e; if (!ok || !al) kn &= ~(1u << rn); }
            if (!(op & (1u << 20))) continue;                // a store
            if (!kw || !al || !code_word(g, a & ~3u, &w)) { ok = false; break; }
            ok = true;
            v = w >> (8 * (a & 3));
            if (half) { u32 k = (op >> 5) & 3; v = k == 1 ? v & 0xFFFF : k == 2 ? (u32)(s32)(s8)v : (u32)(s32)(s16)v; }
            else if (op & (1u << 22)) v &= 0xFF;
            else if (a & 3) v |= w << (32 - 8 * (a & 3));
            break;
        }
        case K_PUSH: case K_POP: case K_LDM: case K_STM: case K_AMULTI: {
            bool arm = q->kind == K_AMULTI, ld = arm ? (op & (1u << 20)) != 0 : q->kind == K_POP || q->kind == K_LDM, wb = true, c = true;
            u32 li = arm ? op & 0xFFFF : op & 0xFF, n = (u32)__builtin_popcount(li) + (arm ? 0 : (op >> 24) & 1), b = r[rn], e = b + 4 * n;
            a = b;
            if (arm) { bool P = op & (1u << 24); c = al; wb = op & (1u << 21); if (op & (1u << 23)) a = P ? b + 4 : b; else { e = b - 4 * n; a = P ? e : e + 4; } }
            else if (q->kind == K_PUSH) a = e = b - 4 * n;
            ok = kn >> rn & 1;
            ev_pack(ep, q, ok, a);
            if (wb) { r[rn] = e; if (!c) kn &= ~(1u << rn); }
            if (ld) for (u32 k = 0; k < 15; k++) {
                if (!(li >> k & 1)) continue;
                if (ok && c && code_word(g, a & ~3u, &w)) { r[k] = w; kn |= 1u << k; } else kn &= ~(1u << k);
                a += 4;
            }
            continue;
        }
        default: continue;
        }
        if (ok && al) { r[rd] = v; kn |= 1u << rd; } else kn &= ~(1u << rd);
    }
}
// T308: ev_run, and its result for the list on the card (ev_in: the other way, a block from the list): 3 bits for each access, in order
// (r13: only the first one), bits 0-56; bit 59: scan left a polling loop to the interpreter by the value of a register (pre_regs).
__attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os"))) static void ev_go(gba_t *g, u32 nr)
{
    #define EV_TO(c) (0x98654320u >> (4 * (c)) & 15)            // code -> region: 0 not known, EWRAM, IWRAM, I/O, palette (also OAM, SRAM), VRAM, ROM
    memset(ev_gr, 0xFF, nr);
    if (!ev_in) {
        evp_t p = { { 0, 0 }, 0, false };
        ev_run(g, nr, &p);
        ev_w[0] = p.w[0];
        if (gba_pre) { ev_w[1] = p.w[1] | (u32)(ev_poll == ev_start) << 27; ev_poll = 1; }
        return;
    }
    u32 w0 = ev_w[0], w1 = ev_w[1], sh = 0; u8 last[16]; bool sp = false;
    memset(last, 0, sizeof last);
    for (const rec_t *q = rec, *e = rec + nr; q < e; q++) {
        u32 k = q->kind, rn, gr;
        if (k != K_LDST && k != K_HALF && k != K_PUSH && k != K_POP && k != K_LDM && k != K_STM && k != K_AMULTI) continue;
        rn = (q->op >> 16) & 15;
        if (rn == 15) continue;
        if (sh > 54 || (rn == 13 && sp)) { ev_gr[q - rec] = last[rn]; continue; }
        gr = EV_TO((sh >= 30 ? w1 >> (sh - 30) : w0 >> sh) & 7); ev_gr[q - rec] = last[rn] = (u8)gr;
        sh += 3; if (rn == 13) sp = true;
    }
    ev_poll = 1;
}
FM_FN static int fm_pick(u32 pc, u32 rn, bool store)   // the region to translate for (-1: the stub)
{
    if (!fm_on || !rm_ok || T_PF || XV_JR || rn == 15) return -1;
    u32 h = fm_get(pc), gr = ev_rg(pc, rn);
    if (h == 4 || (store && h == 3)) return -1;
    int q, m = h > 4 ? 4 : 0;                                // T318: | 4: with the mirror bits cut off
    if (m) h -= 4;
    if (h) q = (int)h - 1;
    else if (gr == 3 || gr == 2) q = 3 - (int)gr;
    else if (store && !T_ROMBLK) return -1;
    else if (gr == 8 && fm_rom && !store) return 2;
    else if (gr >= 4 && gr <= 14) return -1;
    else q = 0;
    if (store && !T_ROMBLK && (T_S0 >> 24) == 3u - (u32)q && !(!q && fm_osok())) return -1;
    if (!h && ev_w[0] >> (30 + q) & 1) m = 4;
    return q | m;
}
FM_NW static bool fm_note(u32 at, u32 pc, u32 reg, u32 grd, u32 res, u32 range)
{
    if (nmiss >= 3 * AMAX) { ovf = true; ovf_cap = true; return false; }
    miss[nmiss].at = at; miss[nmiss].pc = pc; miss[nmiss].n = pn; miss[nmiss].x = px;
    miss[nmiss].fm = FM_MAP | reg << 22 | grd << 18 | res << 15 | range << 14; nmiss++;
    return true;
}
FM_FN static void fm_mark(u32 reg, u32 ar) { ldr_const(0xE, SB, mark_base(reg)); E(0xE7CEC420 | ar); }   // strb r12, [lr, a, lsr #8]
// T106: a store from RAM code must not change the running block (the stubs test it: ~35 cycles per store). Only a store
// guessed for the block's own region can (the other form aborts there): r11 = address | 1 << 29 when it lies in
// [the block, the block + 2^k), so it aborts and the site gets the stub (fm_fault takes the bit out). No flags, lr free.
// bytes: the size of the store. Returns the address register.
FM_FN static u32 fm_own(u32 reg, u32 ar, u32 bytes)
{
    if (T_ROMBLK || (T_S0 >> 24) != 3 - reg) return ar;
    u32 lo = (reg ? 0x02000000u | (T_S0 & 0x3FFFFu) : 0x03000000u | (T_S0 & 0x7FFFu)) - (bytes - 4), sz = T_S1 - T_S0 + bytes - 4, k = 3;
    while ((1u << k) < sz) k++;
    ldr_const(0xE, SB, lo);
    E(0xE040E00E | ar << 16);                                // sub lr, a, lr
    E(0xE1A0E02E | k << 7);                                  // mov lr, lr, lsr #k     (0: the block)
    E(0xE24EE001);                                           // sub lr, lr, #1
    E(0xE20EE202);                                           // and lr, lr, #0x20000000
    E(0xE180B00E | ar << 16);                                // orr r11, a, lr
    return SA;
}
static u32 get_reg(u32 r, u32 scratch);
// One load or store. false: nothing emitted (the stub form).
__attribute__((long_call)) FM_FN static bool fm_mem(const rec_t *rc, int kind, bool half)
{
    static const u32 host_op[8] = { 0xE4B00000, 0xE4A00000, 0xE4F00000, 0xE4E00000, 0xE1DB00B0, 0xE1CB00B0, 0xE4F00000, 0xE1DB00F0 };
    u32 op = rc->op, cond = op >> 28, pc = rc->pc, rn = (op >> 16) & 15, rd = (op >> 12) & 15, rm = op & 15, skip = 0;
    bool store = kind == 1 || kind == 3 || kind == 5, P = op & (1 << 24), U = op & (1 << 23), wb = !P || (op & (1 << 21));
    int reg = fm_pick(pc, rn, store);
    if (reg < 0 || (store && rd == 15)) return false;
    bool mir = reg & 4;
    reg &= 3;
    bool regoff = half ? !(op & (1 << 22)) : (op & (1 << 25)) != 0;
    u32 imm = half ? (((op >> 4) & 0xF0) | (op & 0xF)) : (op & 0xFFF), shb = half ? 0 : (op & 0xFF0);
    u32 am = kind <= 1 ? 3 : (kind == 4 || kind == 5 || kind == 7) ? 1 : 0, t = mapped(rd) ? hmap[rd] : SB;
    if (cond != 0xE || pn + px > 150) flush();
    if (cond != 0xE) { skip = cn; E(0); }
    u32 hb = get_reg(rn, SA), hm = 0, ar = hb, post = 0;
    if (regoff) hm = get_reg(rm, SB);
    if (P && (regoff || imm)) {
        if (regoff) addsub_reg(SA, hb, hm, shb, U); else addsub_imm(SA, hb, imm, U);
        ar = SA;
    }
    if (mir) {                                               // T318
        str_g(0xE, ar, OFF_APCX);                            // the address for a miss
        E((reg ? 0xE3C0B73F : 0xE3C0B8FF) | ar << 16);       // bic r11, a, #0xFC0000 (EWRAM) / #0xFF0000 (IWRAM)
        ar = SA;
    }
    bool os = store && !reg && !T_ROMBLK && fm_osok();
    if (os) {                                                // T122: the own-block test and the page mark in ITCM
        if (ar != SA) E(0xE1A0B000 | ar);
        ar = SA;
        E(bl_abs(os_iw));
    } else if (store) ar = fm_own((u32)reg, ar, 4);
    if (reg) { E(fm_addw((u32)reg, ar, false)); ar = SA; }
    if (store && !mapped(rd)) ldr_g(SB, rd * 4);
    u32 res = 1, at;
    if (am == 1) {
        E(0xE020BF80 | (ar << 16) | ar);                     // eor r11, a, a, lsl #31
        ar = SA; at = cn;
        E(store ? 0xE4EB0000 | (t << 12) : 0xE4FBE000);      // strbt rd / ldrbt lr, [r11], #0
        E(host_op[kind] | (t << 12));
        res = 2;
    } else {
        if (!P && !regoff && imm && !store && !reg && !mir && mapped(rn) && mapped(rd) && rd != rn) { post = imm | (U ? 0 : 1u << 23); wb = false; }
        else if (ar == t) { E(0xE1A0B000 | ar); ar = SA; }
        at = cn;
        E((host_op[kind] | (ar << 16) | (t << 12)) ^ post);
        if (kind == 6) { E(0xE1A00C00 | (t << 12) | t); E(0xE1A00C40 | (t << 12) | t); }
    }
    if (store && !os) { fm_mark((u32)reg, ar); res += 2; }
    if (!fm_note(at, pc, (u32)reg, rd, res, 0)) return true;
    if (mir) miss[nmiss - 1].fm |= 1u << 13;
    if (!store && !mapped(rd)) str_g(0xE, SB, rd * 4);
    px += fm_cost((u32)reg, am, !store);
    if (cond != 0xE) flush();
    if (wb) {
        u32 h2 = get_reg(rn, SA);
        if (regoff) { hm = get_reg(rm, SB); addsub_reg(h2, h2, hm, shb, U); } else addsub_imm(h2, h2, imm, U);
        if (!mapped(rn)) str_g(0xE, SA, rn * 4);
    }
    if (cond != 0xE) cb[skip] = b_word(inv(cond), skip, cn);
    return true;
}
// A range (LDM / STM / PUSH / POP): r11 = lowest GBA address. mask: the host registers (0: not all mapped).
// 0: nothing emitted, 1: r11 = host address, checked and marked, 2: also transferred. cond: the counts are added here.
__attribute__((long_call)) FM_FN static int fm_range(u32 pc, u32 rn, u32 n, bool load, u32 mask, bool cond)
{
    int reg = fm_pick(pc, rn, !load);
    if (reg < 0 || pn + px > 150) return 0;
    if (reg & 4) { if (fm_get(pc) > 4) return 0; reg &= 3; }   // T318: ranges have no mirror form
    if (!load && !reg && !T_ROMBLK && (T_S0 >> 24) == 3) return 0;   // T122: ranges into the own region: the stub
    u32 c = fm_costr((u32)reg, n, load), k = 4 * n - 4, at, res;
    if (c > 100 || (reg == 2 && (tg->tn32[8] != tg->tn32[9] || tg->ts32[8] != tg->ts32[9]))) return 0;
    if (!load) fm_own((u32)reg, SA, 4 * n);
    if (reg) E(fm_addw((u32)reg, SA, false));
    bool all = mask && !load;
    if (!mask || (load && n == 1)) E(0xE02BBF0B);            // eor r11, r11, r11, lsl #30 (not aligned: abort; LDR would rotate)
    at = cn;
    if (all) {
        u32 lo = (u32)__builtin_ctz(mask), hi = 31 - (u32)__builtin_clz(mask);
        E(0xE4AB0000 | (lo << 12) | k);                      // strt first, [r11], #k
        res = 3;
        if (k) { E(0xE4AB0000 | (hi << 12)); res = 6; }      // strt last, [r11], #0
        fm_mark((u32)reg, SA);
        if (k) { E(0xE24BB000 | k); E(0xE7CEC42B); }
        mask &= ~(1u << lo | 1u << hi);
        if (mask) { E(0xE98B0000 | mask); res = 7; }         // stmib r11, {the others}
    } else {
        E(0xE4FBE000 | k);                                   // ldrbt lr, [r11], #k
        res = 1;
        if (k) { E(0xE47BE000 | k); res = 2; }               // ldrbt lr, [r11], #-k
        if (!load) {
            fm_mark((u32)reg, SA);
            res += 2;
            if (k) { E(0xE28BB000 | (k + 3)); E(0xE7CEC42B); E(0xE24BB000 | (k + 3)); res += 3; }
        }
    }
    if (!fm_note(at, pc, (u32)reg, n - 1, all && res == 7 ? 6 : res, 1)) return 2;
    if (cond) E(0xE28AA800 | c); else px += c;
    return all ? 2 : 1;
}

extern u32 fm_probe_at[]; extern void fm_probe(const void *a);
static u32 fm_trap, fm_nfault;
// From fm_dabt (fm.s; abort mode, IRQ off). f = r0-r12, lr_abt. Returns the address to continue at (0: a real crash).
__attribute__((used, noinline, section(".late9"), target("thumb"), optimize("Os"))) u32 fm_fault(u32 *f)
{
    u32 *s = (u32 *)(uintptr_t)(f[13] - 8);
    if (s == fm_probe_at) { fm_trap = 1; return (u32)(uintptr_t)(s + 1); }
    bool tier = (tier_base && (u32)(s - tier_base) < tier_words) || IN_POOL(s);
    if (!fm_on || (!tier && (u32)(s - arena) >= A_ARENA_WORDS)) return 0;
    u32 w = *s, v = s[-1], k = v & 0xFFF;
    if (k && (((v & 0xFFFFF000) == 0xE4FBE000 && w == (0xE47BE000 | k)) || ((v & 0xFFFF0000) == 0xE4AB0000 && (w & 0xFFFF0FFF) == 0xE4AB0000)))
        { f[11] -= k; s--; w = v; }                          // the last word of a range
    u32 *q = s + 1, *lim = s + 8192;
    while (q < lim && ((*q ^ (u32)(q - s)) & 0xFF001FFF) != FM_MAP) q++;
    if (q == lim) return 0;
    u32 m = *q++, reg = (m >> 22) & 3, grd = (m >> 18) & 15, res = (m >> 15) & 7, rd = (w >> 12) & 15, rb = (w >> 16) & 15, a = f[rb];
    bool range = m & (1u << 14), store = range ? res >= 3 : !(w & (1u << 20)), byte = w & (1u << 22), half = !range && byte && s[-1] == 0xE02BBF8B;
    if (!range && !half && byte && (s[-1] & 0xFFF0FFF0) == 0xE020BF80) half = true;   // eor r11, a, a, lsl #31
    bool eor30 = range && s[-1] == 0xE02BBF0B;
    fm_nfault++;
    // the thunk (ring: the oldest one's site gets its access back; it aborts again when it must)
    u32 *th = fm_th[fm_ti++ & (FM_TN - 1)], *t = th + 3;
    if (th[0]) {
        u32 *o = (u32 *)(uintptr_t)th[0];
        if (xg) gba_bus_fix(xg);
        if (*o == th[2]) { *o = th[1]; DC_FlushRange(o, 4); IC_InvalidateRange(o, 4); }
    }
    if (rb != 11) *t++ = 0xE1A0B000 | rb;
    if (half) { *t++ = 0xE02BBF8B; a ^= a << 31; }
    if (eor30) { *t++ = 0xE02BBF0B; a ^= a << 30; }
    if (reg) { *t++ = fm_addw(reg, 11, true); a -= fm_delta(reg); }
    bool own = store && (a & 0xFC000000u) == 0x20000000u;    // T106: fm_own's bit
    if (own || (store && !range && !reg && rb == 11)) { *t++ = 0xE3CBB202; a &= ~0x20000000u; }   // bic r11, r11, #0x20000000 (T122: os_iw can set it later)
    if (m & (1u << 13)) { t = th + 3; *t++ = 0xE59CB000 | OFF_APCX; a = tg->xl_apcx; }                        // T318: ldr r11, [r12, #..]: the whole address
    u32 n = 0, x = 0, am = range || !(byte || half) ? 3 : half;
    if ((*q & 0xFFFFFF00) == 0xE28AA000) { n = *q & 255; *t++ = *q++; }
    if ((*q & 0xFFFFFF00) == 0xE28AA800) { x = *q & 255; *t++ = *q++; }
    u32 gr = a >> 24;
    const u32 *stub;
    if (range) stub = store ? rstub[0] : rstub_ld[0];
    else {
        stub = store ? stub_st[0][am] : stub_ld[0][am];
        if (!store && (gr == 8 || gr == 9) && stub_ldf[2][am]) stub = stub_ldf[2][am];
        if (store && !am && gr == 6 && rd <= 9 && stub_vbf[rd]) stub = stub_vbf[rd];
        if (store && am && gr == 6 && vst[am]) stub = vst[am];
    }
    u32 *cb0 = cb, cn0 = cn; bool ovf0 = ovf;                // the translator is never active here, but keep its state
    cb = t; cn = 0; ovf = false;
    *t++ = bl_abs(stub);
    bool bad = ovf;
    cb = cb0; cn = cn0; ovf = ovf0;
    if (bad) return 0;
    if (range) *t++ = 4 * (grd + 1);                         // data word for the range stub
    *t = 0xEA000000 | ((u32)(q - (t + 2)) & 0x00FFFFFF);     // b miss exit (the counts are added)
    u32 pc = xl_site_pc(t++), ix = fm_ix(pc), old = fm_get(pc);
    if (!range) {
        if (store && rd == 14) *t++ = 0xE59CE000 | (4 * grd);   // ldr lr, [r12, #rd] (the stub used lr)
        if (half) *t++ = s[1];
        else *t++ = (byte ? !store && s[1] == (0xE1A00C00 | (rd << 12) | rd) ? 0xE1DB00D0 : store ? 0xE5CB0000 : 0xE5DB0000 : store ? 0xE58B0000 : 0xE59B0000) | (rd << 12);
        u32 im = w & 0xFFF, up = w & (1u << 23) ? 0xE2800000 : 0xE2400000;
        if (im & 0xFF) *t++ = up | (rb << 16) | (rb << 12) | (im & 0xFF);
        if (im & 0xF00) *t++ = up | (rb << 16) | (rb << 12) | 0xC00 | (im >> 8);
    }
    if (range && !(w & (1u << 20))) {                        // the STRT form: the first and the last word (the block does the others)
        *t++ = 0xE58B0000 | (rd << 12);
        if (grd) *t++ = 0xE58B0000 | (s[1] & 0xF000) | (4 * grd);
    }
    x += range ? fm_costr(reg, grd + 1, !store) : fm_cost(reg, am, !store);
    if (n) *t++ = 0xE24AA000 | n;                            // the block adds these later
    *t++ = 0xE24AA800 | x;
    *t = 0xEA000000 | ((u32)(s + res - (t + 2)) & 0x00FFFFFF); t++;
    u32 now = (a >> 15) == (0x03000000u >> 15) ? 1 : (a >> 18) == (0x02000000u >> 18) ? 2 : a - 0x08000000u < fm_rom ? 3 : 4;
    if (now == 4 && !range && (a >> 24 == 2 || (a >> 24 == 3 && !(a & 0x8000)))) now = a >> 24 == 2 ? 6 : 5;   // T318
    if ((old && now != old + 4) || own || (a & am & 1) || (range && (a & 3)) || (store && now == 3)) now = 4;
    fm_hist[ix] = (u16)(fm_tag(pc) << 3 | now);
    th[0] = (u32)(uintptr_t)s; th[1] = w;
    *s = th[2] = 0xEA000000 | ((u32)(th + 3 - (s + 2)) & 0x00FFFFFF);
    DC_FlushRange(th, 4 * FM_TW);
    IC_InvalidateRange(th, 4 * FM_TW);
    DC_FlushRange(s, 4);
    IC_InvalidateRange(s, 4);
    return (u32)(uintptr_t)s;
}

static u32 fm_sv[13]; static bool fm_set;
#define MRC(r, m, o) ({ u32 v_; asm volatile("mrc p15,0,%0," #r "," #m "," #o : "=r"(v_)); v_; })
#define MCR(r, m, o, v) asm volatile("mcr p15,0,%0," #r "," #m "," #o :: "r"(v) : "memory")
__attribute__((noinline, section(".late9"), target("arm"), optimize("Os"))) void fm_end(void)
{
    fm_on = false;
    if (!fm_set) return;
    fm_set = false;
    int old = enterCriticalSection();
    DC_FlushAll();
    MCR(c1, c0, 0, fm_sv[12]);                               // BIOS vectors
    MCR(c6, c3, 0, fm_sv[3]); MCR(c6, c6, 0, fm_sv[6]); MCR(c6, c2, 0, fm_sv[2]); MCR(c6, c4, 0, fm_sv[4]); MCR(c6, c5, 0, fm_sv[5]); MCR(c6, c0, 0, fm_sv[0]);
    MCR(c5, c0, 2, fm_sv[8]); MCR(c5, c0, 3, fm_sv[9]);
    MCR(c2, c0, 0, fm_sv[10]); MCR(c2, c0, 1, fm_sv[10]); MCR(c3, c0, 0, fm_sv[11]);
    IC_InvalidateAll();
    DC_InvalidateAll();
    leaveCriticalSection(old);
}
// The MPU map of a GBA run. SDK map (DSi): 0 I/O 64 MB, 1 BIOS, 2 null page, 3 NWRAM 8 MB, 4 ITCM, 5 main RAM mirror
// (0x0C000000, not cached), 6 main RAM, 7 DTCM; all with user access. Here: 0 = 0x00000000-0x0FFFFFFF (ITCM, I/O and
// the mirror; not cached), 2 main RAM + NWRAM (32 MB, write-back), 3 GBA IWRAM, 4 and 5 the Game Pak ROM (T97; at most
// 4 MB + 4 MB; user read only), 6 GBA EWRAM. User access only in 3-6. Each step keeps all addresses in use covered. Another start map, or a failed self-test: no fast accesses.
__attribute__((used, naked, noinline, section(".late9"), target("arm"))) static void fm_pad(void) { __asm__(".space 920"); }   // T320: the code behind keeps its address
__attribute__((noinline, section(".twl.text"), target("arm"), optimize("Os"))) void fm_begin(gba_t *g)
{
    fm_on = false; fm_nfault = 0; fm_ti = 0;
    memset(fm_th, 0, sizeof fm_th);
    memset(fm_hist, 0, sizeof fm_hist);
    u32 iw = (u32)(uintptr_t)g->iwram, ew = (u32)(uintptr_t)g->ewram, bad = 0;
#ifdef ODSI_DEV
    return;
#endif
    fm_sv[0] = MRC(c6, c0, 0); fm_sv[1] = MRC(c6, c1, 0); fm_sv[2] = MRC(c6, c2, 0); fm_sv[3] = MRC(c6, c3, 0);
    fm_sv[4] = MRC(c6, c4, 0); fm_sv[5] = MRC(c6, c5, 0); fm_sv[6] = MRC(c6, c6, 0); fm_sv[7] = MRC(c6, c7, 0);
    fm_sv[8] = MRC(c5, c0, 2); fm_sv[9] = MRC(c5, c0, 3); fm_sv[10] = MRC(c2, c0, 0); fm_sv[11] = MRC(c3, c0, 0); fm_sv[12] = MRC(c1, c0, 0);
    if (iw != 0x03000000 || (ew & 0x3FFFF) || (ew >> 24) != 2 || !short_ram()) bad = 1;
    if (fm_sv[0] != 0x04000033 || fm_sv[1] != 0xFFFF001F || fm_sv[2] != 0x17 || fm_sv[3] != 0x0300002F || (fm_sv[5] >> 24) != 0x0C ||
        fm_sv[6] != 0x0200002F || fm_sv[7] != 0x02FF401B || fm_sv[8] != 0x33333063 || fm_sv[9] != 0x03333063 || fm_sv[10] != 0x4A ||
        MRC(c2, c0, 1) != 0x4A || fm_sv[11] != 0x40) bad |= 2;
    u32 rom = (u32)(uintptr_t)gba_rom_win, r4 = 0, r5 = 0;
    fm_rom = 0;
    // No user window may be in reach of a wrong-region access: IWRAM form + EWRAM address = 0x02E00000 (+ mirrors:
    // from below 0x02000000), EWRAM form (EWRAM copy at or above 0x02C00000) the same.
    if (rom && !(rom & 0x3FFFFF) && rom + g->rom_size <= 0x02C00000 && ew >= 0x02C00000 && ew < 0x02E00000 && g->rom_size >= 0x10000) {
        u32 k = 31 - (u32)__builtin_clz(g->rom_size);
        if (k > 22) k = 22;
        r4 = rom | (k - 1) << 1 | 1; fm_rom = 1u << k;
        u32 rest = g->rom_size - fm_rom;
        if (rest >= 0x10000) {
            u32 j = 31 - (u32)__builtin_clz(rest);
            if (j > k) j = k;
            r5 = (rom + fm_rom) | (j - 1) << 1 | 1; fm_rom += 1u << j;
        }
    }
    if (!bad) {
        fm_set = true;
        int old = enterCriticalSection();
        DC_FlushAll();
        MCR(c5, c0, 3, 0x03333363); MCR(c5, c0, 2, 0x13223151);
        MCR(c2, c0, 0, 0x7E); MCR(c2, c0, 1, 0x7E); MCR(c3, c0, 0, 0x74);
        MCR(c6, c0, 0, 0x00000037); MCR(c6, c2, 0, 0x02000031);
        MCR(c6, c6, 0, ew | 0x23); MCR(c6, c3, 0, iw | 0x1D); MCR(c6, c4, 0, r4); MCR(c6, c5, 0, r5);
        IC_InvalidateAll();
        DC_InvalidateAll();
        MCR(c1, c0, 0, fm_sv[12] & ~0x2000u);                // the vectors in ITCM
        leaveCriticalSection(old);
        // Self-test: access in both RAMs, an abort for all other kinds of address.
        const u32 at[14] = { iw, iw + 0x7FFC, ew, ew + 0x3FFFC, iw + 0x8000, ew + 0x40000, ew - 4, (u32)(uintptr_t)g, 0x01000000, 0x04000000,
                             rom + fm_rom, rom, rom + fm_rom - 4, 0x02E00000 };
        for (u32 i = 0; i < (fm_rom ? 14 : 10); i++) {
            fm_trap = 0;
            fm_probe((const void *)(uintptr_t)at[i]);
            if (fm_trap != ((i >= 4 && i < 11) || i == 13)) bad |= 0x100u << i;
        }
        if (bad) fm_end(); else fm_on = true;
    }
    TRAPLOG("GBA_FM", "on=%u rom=%lx bad=%lx iw=%08lx ew=%08lx r2=%08lx r5=%08lx c5=%08lx c2=%08lx", (unsigned)fm_on, (unsigned long)fm_rom, (unsigned long)bad, (unsigned long)iw,
            (unsigned long)ew, (unsigned long)fm_sv[2], (unsigned long)fm_sv[5], (unsigned long)fm_sv[8], (unsigned long)fm_sv[10]);
}

// kind: 0 ldr, 1 str, 2 ldrb, 3 strb, 4 ldrh, 5 strh, 6 ldrsb, 7 ldrsh
static void emit_mem(const rec_t *rc, bool half, const addr_facts *facts)
{
    static const u32 host_op[8] = { 0xE59B0000, 0xE58B0000, 0xE5DB0000, 0xE5CB0000,
                                    0xE1DB00B0, 0xE1CB00B0, 0xE1DB00D0, 0xE1DB00F0 };
    static const u32 amask[8] = { 3, 3, 0, 0, 1, 1, 0, 1 };
    u32 op = rc->op, cond = op >> 28, pc = rc->pc;
    int kind = mem_kind(op, half);
    if (facts && direct_ram(facts, rc, kind, host_op[kind], amask[kind])) return;
    if (fm_mem(rc, kind, half)) return;                          // T96 / T98: IWRAM / EWRAM / ROM without a stub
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
        u32 gr = ev_rg(pc, rn), am = amask[kind];
        int reg = gr == 3 ? 0 : gr == 2 ? 1 : (gr == 8 || gr == 9) ? 2 : -1;
        const u32 *f = NULL;
        if (!store && !T_PF && reg >= 0) f = stub_ldf[reg][am];
        else if (!store && T_PF && reg >= 0 && reg < 2) f = stub_ldp[reg][am];
        else if (store && !XV_JR && T_PF && reg >= 0 && reg < 2) f = stub_stp[reg][am];
        else if (store && !XV_JR && !T_PF && T_ROMBLK && reg >= 0 && reg < 2) f = stub_stf[reg][am];
        else if (store && !XV_JR && !T_PF && reg == 0) f = stub_st0[am];
        else if (store && !XV_JR && !T_PF && gr == 6 && kind == 3 && mapped(rd) && hmap[rd] <= 9) f = stub_vbf[hmap[rd]];   // T89
        else if (store && !T_PF && gr == 6 && am && vst[am]) f = vst[am];   // T123
        if (f) stub = f;
    }
    // The I/O paths use r10 directly. No unflushed counts at this site.
    if (pn || px) { ovf = true; return; }
    E(bl_abs(stub)); add_miss(pc);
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

static void gw_ldmark(u32 cond, u32 rd, u32 p)     // T103: rd = the mark byte of page p
{
    s32 d = (s32)((u32)(uintptr_t)tg - (u32)(uintptr_t)gba_rdp(p));
    if (d > 0 && d < 4096) { E((cond << 28) | 0x055C0000 | (rd << 12) | (u32)d); return; }   // ldrb rd, [r12, #-d]
    ldr_const(cond, rd, (u32)(uintptr_t)gba_rdp(p));
    E((cond << 28) | 0x05D00000 | (rd << 16) | (rd << 12));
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

// Group adjacent words of g->r in ascending host order. r11 may hold
// the target and a link exit needs lr, so only borrow lr when free.
static void emit_state_regs(bool load, bool keep_lr)
{
    for (u32 r = 0; r < 15; ) {
        if (!mapped(r)) { r++; continue; }
        u32 end = r + 1, mask = 1u << hmap[r];
        if (!(gba_astra2_off & 2) && (!r || !keep_lr)) {
            while (end < 15 && mapped(end)) mask |= 1u << hmap[end++];
        }
        if (end - r >= (r ? 3u : 2u)) {
            if (r) E(0xE28CE000 | (r * 4));   // add lr, r12, #offset
            E((load ? 0xE8900000 : 0xE8800000) | ((r ? 14u : 12u) << 16) | mask);
            r = end;
        } else {
            if (load) ldr_g(hmap[r], r * 4);
            else str_g(0xE, hmap[r], r * 4);
            r++;
        }
    }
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
    u32 fmm = 0; int fr;
    for (u32 i = 0; i < 8; i++) if (list & (1u << i)) { if (!mapped(i)) { fmm = 0; break; } fmm |= 1u << hmap[i]; if (!(list >> (i + 1))) break; }
    if (R) fmm = (!list || fmm) && (kind == K_POP || mapped(14)) ? fmm | 1u << (kind == K_POP ? SB : hmap[14]) : 0;
    if ((fr = fm_range(rc->pc, rb, n, load, fmm, false)) != 0) {
        if (fr == 2) goto done;
    } else if (rb == 13 && T_ROMBLK && !T_PF && rm_ok && !XV_JR && !gba_xlnoinpp && npool < AMAX && bytes >= 4 && bytes <= 256) {
        // M2c: the range stub's IWRAM hit inline (ROM block: no own-range
        // store check): whole range in canonical IWRAM and aligned (flag-free),
        // host address, cost (words, + 1 for loads), for stores the page
        // marks of the first and the last byte (as the stub). Else the stub
        // out of line (mirrors, EWRAM stacks, misses: as before).
        E(0xE22BE403);                                           // eor lr, r11, #0x03000000
        // Use word units so a high address cannot wrap into IWRAM.
        E(0xE1A0E12E);                                           // mov lr, lr, lsr #2
        if (bytes > 4) E(0xE28EE000 | (bytes / 4 - 1));          // last word, at most 0x4000003e
        E(0xE1A0E6AE);                                           // mov lr, lr, lsr #13     (0: in IWRAM)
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
        if (!load && short_ram()) {
            ldr_const(0xE, 14, mark_base(0));
            E(0xE7CEC42B);                                    // strb r12, [lr, r11, lsr #8]
            E(0xE28BB000 | (bytes - 1));
            E(0xE7CEC42B);
            E(0xE24BB000 | (bytes - 1));
        } else if (!load) {
            u32 lit = mark_base(0);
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
    // Thumb low registers map identically. LR (push) and the scratch
    // receiving the new PC (pop) both follow all low registers.
    if (!(gba_astra2_off & 2) && n > 1) {
        u32 mask = list;
        if (kind == K_PUSH && R) mask |= 1u << hmap[14];
        if (kind == K_POP && R) mask |= 1u << SB;
        E((load ? 0xE89B0000 : 0xE88B0000) | mask);
    } else {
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
    }
done:;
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
    if (L && (list & (1u << rn))) W = false;                     // T145: the loaded value stays
    if (pn + px > 150) flush();
    if (cond != 0xE) { skip = cn; E(0); }                        // not taken: only the fetch (data cost is in the stub)
    u32 hb = get_reg(rn, SA);
    if (U) addsub_imm(SA, hb, P ? 4 : 0, true);                  // r11 = lowest address
    else addsub_imm(SA, hb, P ? bytes : bytes - 4, false);
    u32 fmm = 0, k = 0; int fr;
    for (u32 i = 0; i < 16; i++) if (list & (1u << i)) { if (!mapped(i) || (fmm >> hmap[i])) { fmm = 0; break; } fmm |= 1u << hmap[i]; }   // T103: hosts in order
    if ((fr = fm_range(rc->pc, rn, n, L, fmm, cond != 0xE)) != 0) {
        if (fr == 2) goto done;
    } else {
        E(bl_abs(L ? rstub_ld[T_PF] : rstub[T_PF]));
        E(bytes);                                                // data word for the stub
        add_miss(rc->pc);
    }
    if (!(gba_astra2_off & 2) && n > 1) {
        // Only the mapped prefix. A spill or PC still uses its original
        // scalar transfer at the same offset. No host base writeback.
        u32 mask = 0, rest = list;
        while (rest && mapped((u32)__builtin_ctz(rest)) && !(mask >> hmap[__builtin_ctz(rest)])) {
            mask |= 1u << hmap[__builtin_ctz(rest)];
            rest &= rest - 1;
        }
        if (mask & (mask - 1)) {
            E((L ? 0xE89B0000 : 0xE88B0000) | mask);
            list = rest;
            k = (u32)__builtin_popcount(mask);
        }
    }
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
done:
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
    // v152e (review E5): no source for a RAM pc with mirror bits: such code stays with the
    // interpreter, so a running RAM block's xl_lo / xl_hi are canonical (the store stubs
    // compare canonical addresses).
    if ((pc >> 24) == 3 && !(pc & 0x00FF8000)) { u32 o = pc & 0x7FFF; *maxb = 0x8000 - o; return g->iwram + o; }
    if ((pc >> 24) == 2 && !(pc & 0x00FC0000)) { u32 o = pc & 0x3FFFF; *maxb = 0x40000 - o; return g->ewram + o; }
    *maxb = 0;
    return NULL;
}

// Thumb source from ROM pages (stops at a page that is not loaded).
// T170: the span in one loaded page: one copy (was a page lookup per halfword: ~5,600 cycles per block)
static const u8 *rom_span(const gba_t *g, u32 pc, u32 bytes)
{
    u32 o = pc & 0x01FFFFFF;
    if (o + bytes > g->rom_size) return NULL;
    if (g->rom) return g->rom + o;
    return (o & 0xFFFF) + bytes <= 0x10000 && g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL;
}
// T271: ROM code that is not in one loaded page: page by page; it stops at a page that is not there. A page that is there in part is as good.
__attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os"))) static int rom_src(const gba_t *g, u32 pc, void *out, int max, u32 sh)
{
    u32 o = pc & 0x01FFFFFF; int n = 0;
    while (n < max && o < g->rom_size) {
        u32 b = (u32)(max - n) << sh;
        if (b > g->rom_size - o) b = g->rom_size - o;
        if (b > 0x10000 - (o & 0xFFFF)) b = 0x10000 - (o & 0xFFFF);
        if (!(b >>= sh)) break;
        const u8 *p = g->rom ? g->rom + o : g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : gba_rom_src((gba_t *)g, o, b << sh);
        if (!p) break;
        memcpy((u8 *)out + ((u32)n << sh), p, b << sh);
        n += (int)b; o += b << sh;
    }
    return n;
}
static int rom_thumb(const gba_t *g, u32 pc, u16 *out, int max)
{
    __asm__ volatile(".pushsection .text.rom_thumb,1,\"ax\",%progbits\n .space 48\n .popsection");   // (keeps its size)
    const u8 *q = rom_span(g, pc, 2 * (u32)max);
    if (q) {
        const u16 *s = (const u16 *)q;
        if (max == 1) *out = *s; else memcpy(out, s, 2 * (u32)max);
        return max;
    }
    return rom_src(g, pc, out, max, 1);
}

#define APRE 16                         // T164: was 8: Motoracer sets the base register 9 words before the middle of its wait loop
static u32 asrc_buf[APRE + AMAX + 2];  // v110: words before the start (ARM polling-loop check)
#define asrc (asrc_buf + APRE)
// ARM source from ROM pages (stops at a page that is not loaded).
static int rom_arm(const gba_t *g, u32 pc, u32 *out, int max)
{
    __asm__ volatile(".pushsection .text.rom_arm,1,\"ax\",%progbits\n .space 44\n .popsection");   // (keeps its size)
    const u8 *q = rom_span(g, pc, 4 * (u32)max);
    if (q) { memcpy(out, q, 4 * (u32)max); return max; }
    return rom_src(g, pc, out, max, 2);
}

// Records for the block: number of records (0 = first not translatable).
// Is a one of the two entry points of the native mixer loop (gba_m4a.c)?
// 0: no, 1: a is the outer head O, 2: a is L (O + 8).
// The loop found last (outer head) and the generations of its two IWRAM
// pages then: no page written since = the same code, no 108-byte compare
// (v6 DSi samples: gba_m4a_at 1.1 %). jita_init forgets it.
static u32 m4a_o GBA_DTCMB, m4a_gen0 GBA_DTCMB, m4a_gen1 GBA_DTCMB;   // v150g: DTCM
#ifdef ODSI_DEV
u32 gba_xlnom4n;                                 // A/B XLNOM4N: no inline first-word filter (before v149h)
#else
#define gba_xlnom4n 0
#endif
// v47: the MP2K checks (two per ARM IWRAM block entry) stop after the first
// 600 frames of a run that found no MP2K mixer loop (Unbound, Monomyth: own
// mixers; HBlank IRQ stress: 8 % of samples). The native loop gives the same
// result as the interpreter, so a late mixer only loses speed. DEV XLM4AKEEP:
// keep checking (old).
u32 jita_m4a_on GBA_DTCMB, jita_m4a_found;               // v150a: DTCM (set to 1 per run in xlate_reset)
#ifdef ODSI_DEV
u32 gba_xlm4akeep;
#else
#define gba_xlm4akeep 0
#endif
#ifdef ODSI_DEV
u32 gba_m4aold;                         // DEV M4AOLD: the old wrapper m4a_exec (C loop after the assembly)
#endif
// v149h: the mixer loop's first word (ldr r6,[r5]) at a or a - 8: other IWRAM ARM blocks
// (IRQ handlers) skip m4a_try / m4a_head / gba_m4a_at (Jimmy Neutron: 785 k gba_m4a_at calls,
// 399 k m4a_try calls). Only a filter: gba_m4a_at reads the same words (same offset rule).
static inline __attribute__((always_inline)) bool m4a_word(const gba_t *g, u32 a)
{
    const u32 *iw = (const u32 *)(const void *)g->iwram;
    return gba_xlnom4n || iw[(a & 0x7FFC) >> 2] == 0xE5956000u || iw[((a - 8) & 0x7FFC) >> 2] == 0xE5956000u;
}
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
        if (qs_range(m4a_o, 108)) { m4a_o = 0; return 0; }       // T144: a quiet store writes into the loop: not known as the mixer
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
    bool rc = false, odd = false;                                             // T165: compare with a register; a form that w2_learn (gba_cpu.c) does not know
    u32 fresh = 0;                                                            // T164: registers loaded earlier in this pass: ldrh r1, [VCOUNT]; and r1, r1, #255 is no counter (Motoracer)
    for (int i = from; i < to; i++) {
        u32 op = src[i], rd = (op >> 12) & 15, rn = (op >> 16) & 15;
        if ((op >> 28) == 0xF) return true;
        if ((op >> 28) != 14 || (!(op & (7 << 25)) && (op & 0xFF0) && (op & 0x0F7000F0) != 0x015000B0) || (op & 0x0E000000) == 0x06000000) odd = true;
        if ((op & 0x0F000000) == 0x0F000000 || (op & 0x0E000000) == 0x0A000000) return true;   // SWI, B/BL
        if ((op & 0x0FFFFFF0) == 0x012FFF10 || (op & 0x0FB0F000) == 0x0120F000 || (op & 0x0FB0F000) == 0x0320F000) return true;   // BX, MSR
        if ((op & 0x0E000000) == 0x08000000) return true;                  // LDM / STM
        if ((op & 0x0FC000F0) == 0x00000090 || (op & 0x0F8000F0) == 0x00800090 || (op & 0x0FB00FF0) == 0x01000090) return true;   // MUL, MULL, SWP
        if ((op & 0x0E000090) == 0x00000090 && (op & 0x60)) {                // halfword / signed
            if (!(op & (1 << 20)) || (op & (1 << 21)) || !(op & (1 << 24))) return true;   // store, writeback
            if ((op >> 28) == 14) fresh |= 1u << rd;
            continue;
        }
        if ((op & 0x0C000000) == 0x04000000) {                               // LDR / STR
            if (!(op & (1 << 20)) || (op & (1 << 21)) || !(op & (1 << 24))) return true;
            if ((op >> 28) == 14) fresh |= 1u << rd;
            continue;
        }
        if ((op & 0x0C000000) == 0x00000000) {                               // data processing
            u32 opc = (op >> 21) & 15;
            if (opc >= 8 && opc <= 11) {                                      // TST TEQ CMP CMN
                // v113: a register operand = a moving target (Colin McRae Rally 2.0
                // 02000cb0: cmp r8 (VCOUNT), r7 (line - 1), entered once per line,
                // ~29 passes): a short wait, cheaper native than an interpreter entry
                // per line. An immediate (cmp r1, #159: the frame wait) stays here.
                // T165: only when w2_go cannot skip it (Colin has a movle in the loop): it keeps its loop when only that register changed.
                if (!(op & (1 << 25)) && !gba_xlnoaregc) rc = true;
                continue;
            }
            if (fresh >> rd & 1) continue;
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
    return rc && odd;
}

// v115: the word at a code address (ROM or RAM), for literal pools; false if unknown.
XT_NW static bool code_word(const gba_t *g, u32 a, u32 *v)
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
        bool kn = areg_value(g, src, start, -pre, h, rn, &v);
        if (!kn && j > h) kn = areg_value(g, src, start, h, j, rn, &v);   // T205: set in the loop itself (mov r0, #0x04000000; ldrh r0, [r0, #4]; tst; beq: V-Rally 3, 330 round trips per frame)
        if (!kn) {                                           // T165: set far before the loop: its value now, when the loop does not write it (this only decides
            kn = true; v = g->r[rn];                         // native or interpreter). Mission Impossible, Crash Nitro Kart, Beyblade: r7 = I/O
            for (int q = h; q < i; q++) {
                u32 o = src[q];
                bool cmp = (o & 0x0C000000) == 0 && ((o >> 21) & 15) >= 8 && ((o >> 21) & 15) <= 11 && !((o & 0x90) == 0x90 && !(o & (1 << 25)));
                if (!cmp && ((o >> 12) & 15) == rn) kn = false;
            }
        }
        // T148: the wait code (gba_cpu.c w2_go) skips VCOUNT and DISPSTAT polls to the line that ends them; not a HBlank flag poll
        if (kn && (op & 0x0FF00000) == 0x05D00000 && v + (op & 0xFFF) == 0x04000006) continue;       // T165: ldrb VCOUNT
        if (kn && (op & 0x0F7000F0) == 0x015000B0 && (op & (1u << 23))) {
            u32 a = v + (((op >> 4) & 0xF0) | (op & 15)), nx = src[j + 1];
            if (a == 0x04000006 || (a == 0x04000004 && (nx & 0x0E000F02) == 0x02000000)) continue;
        }
        if (!kn || (v >> 24) == 4 || (v >> 24) >= 8 || (v >> 24) < 2) return true;
    }
    return false;
}

// T62: the polling loop src[h..i] is the ARM VBlank wait form
// (ldrh rd, [rb, #4]; ands rx, rd, #1 or tst rd, #1; beq/bne back): the interpreter skips it exactly to the flag flip
// (spin_vblank_arm); native code pays one I/O helper call per pass
// (Spyro Fusion 02000514: xlate_enter + get_block + jit_resume 31 % of a9sim time).
__attribute__((noinline, long_call, section(".late9"), target("thumb"), optimize("Os"))) static bool aloop_vbl(const u32 *src, int h, int i)   // main RAM: scan keeps its size
{
    // the shape only: interpreting it is always exact; spin_vblank_arm checks the registers at run time
    if (gba_xlnovbla || i - h != 2) return false;
    u32 op = src[h], ts = src[h + 1], br = src[i];
    return (op & 0xFFF00FFF) == 0xE1D000B4 && ((ts & 0xFFF00FFF) == 0xE2100001 || (ts & 0xFFF0FFFF) == 0xE3100001) &&
           (br == 0x0AFFFFFC || br == 0x1AFFFFFC);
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
        if (thumb) {
            k = thumb_rec((const u16 *)src, (int)i, (int)nunits, start, rom, r, map);
            if (k == K_B && rom && r->op == 0xEA000000 && r->pc - r->aux - 8 <= 56 && tloop_split(g, r->aux, r->pc)) k = K_NO;     // T159; T221: from 8 bytes on (was 34: the constants between looked like stores: Sports Illustrated Football)
        }
        else k = arm_rec(((const u32 *)src)[i], start + 4 * i, r, map);
        // (the loop head may lie before the block: src_pre words there)
        if (k == K_B && !thumb && !gba_xlnoapoll && r->aux < r->pc && r->pc - r->aux <= 32
            && (s32)(r->aux - start) / 4 >= -src_pre
            && ((!aloop_has_work((const u32 *)src, (int)((s32)(r->aux - start) / 4), (int)i)
                 && (gba_xlapollio || (!aloop_reads_io(g, (const u32 *)src, start, src_pre, (int)((s32)(r->aux - start) / 4), (int)i) && (ev_poll = start, true))))
                || aloop_vbl((const u32 *)src, (int)((s32)(r->aux - start) / 4), (int)i))) {   // v110: polling loop; v115: of RAM only; T62: ARM VBlank wait
#ifdef ODSI_DEV
            static int shownp; if (map && shownp++ < 20) TRAPLOG("XL_APOLL", "start=%08lx b=%08lx head=%08lx nr=%d", (unsigned long)start, (unsigned long)r->pc, (unsigned long)r->aux, nr);
#endif
            if (r->aux <= start) return 0;   // the block starts in the loop: all of it interpreted (no native entry per pass)
            if ((r->op >> 28) == 0xE) break;
            r->aux = 1;                      // T167
        }
        if (k == K_NO && !(k = swi_rec(src, i, start | thumb, r))) break;     // T347
        nr++;
        i++;                                                 // T315: r->n is 2 only for a Thumb BL (below); reading it back here waits for the write buffer
        if (k == K_B && thumb && rom && r->aux - r->pc - 4 <= 60 && tloop_exit(g, r->aux)) break;     // T221
        bool term = false;
        if (k != K_DP)                                       // T186: the usual kind first
        term = (k == K_B && (r->op >> 28) == 0xE) || k == K_BL || k == K_BX || (k == K_ABX && (r->op >> 28) == 0xE) || k == K_AMSR ||
                    (!thumb && is_ldr_pc(r) && (r->op >> 28) == 0xE) ||
                    (k == K_POP && ((r->op >> 24) & 1));
        // Past a block end only to reach code an EARLIER branch jumps to: an
        // unconditional branch's own target does not count (the words after
        // it may be data: Unbound's mixer has a counter there that changes
        // every frame, so its block kept changing and went to the interpreter).
        if (term && rom && k == K_BL) break;                 // T186: the return address starts its own block (the code was made twice)
        if (k == K_BL && thumb) i++;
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

// T216: a block ends where another one starts, and links to it. Before, each entry into a long run of code (a jump into an unrolled loop, the
// code after a branch) made its own translation of all that follows: Doom 2's code in IWRAM was there 3.9 times, Colin McRae's 20 times, and
// 15-33 % of the time of the slow games went into I-cache fills. Not inside a loop (a jump more in each pass), not for a short piece.
// Measured over 12 slow scenes: Thumb pieces of 4-8 the same, 12-24 worse; ARM pieces below 16: Driver 2 loses 10 % (its long unrolled code has
// an entry every few instructions, each piece costs an exit and an entry).
#define CUT_MIN 8                       // shortest piece in front of the cut (Thumb), shortest rest
#define CUT_MINA 32                     // the same, ARM (mean of 4 runs: Driver 2: 24: +2.7 %, 32: -1.0 % against no cut; NFS, Doom 2 keep their gain)
static u32 xl_has(u32 key);
FM_NW static int xl_cut(u32 start, u32 th, int nr)
{
    for (int i = th ? CUT_MIN : CUT_MINA; i + CUT_MIN <= nr; i++) {
        u32 a = rec[i].pc;
        if (!xl_has(a | th)) continue;
        int j = i;
        while (j < nr && !(rec[j].kind == K_B && rec[j].aux >= start && rec[j].aux < a)) j++;
        if (j == nr) return i;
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

GBA_NWS(xtranslate) __attribute__((long_call, noinline)) static bool xtranslate(gba_t *g, u32 key, ablock_t *b, u32 to_itcm)
{
    bool thumb = key & 1;
    u32 start = key & ~1u;
    u32 unit = thumb ? 2 : 4, ush = thumb ? 1 : 2;           // T170: shifts (each / unit was a call of the library division)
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
            if ((start & 0xFFFF) >= 4 * APRE && rom_span(g, start - 4 * APRE, 4 * APRE)) { rom_arm(g, start - 4 * APRE, asrc - APRE, APRE); src_pre = APRE; }   // T170
            else
            while (src_pre < APRE && ((start - 4 * (u32)(src_pre + 1)) >> 24) == (start >> 24) &&
                   rom_arm(g, start - 4 * (u32)(src_pre + 1), &asrc[-(src_pre + 1)], 1) == 1) src_pre++;
            goto src_done;
        }
        nunits = (u32)rom_thumb(g, start, tsrc, AMAX + 1);
        if (!nunits) return true;                            // page not loaded: try later
        src = tsrc;
        src_pre = 0;                                         // code before the start: loop checks of exits
        if ((start & 0xFFFF) >= 2 * XL_PRE && rom_span(g, start - 2 * XL_PRE, 2 * XL_PRE)) { rom_thumb(g, start - 2 * XL_PRE, &tsrc[-XL_PRE], XL_PRE); src_pre = XL_PRE; }   // T170
        else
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
        else src_pre = (int)(off / 4 < APRE ? off / 4 : APRE);
        nunits = maxb >> ush;
        if (nunits > AMAX + 1) nunits = AMAX + 1;
        // T14: an `add pc, pc, Rm` target (gba.h xl_apc) ends at the next 256-byte
        // boundary: the entries of a code table then continue into shared keys.
        if (!thumb && start == gba_xl_apck && !gba_xlnoapc) {
            u32 d = (0x100 - (start & 0xFF)) / 4;
            if (nunits > d) nunits = d;
        }
        for (u32 a = (start & ~3u) + 4; a < start + nunits * unit; a += 4) if (xl_vw[xl_vwix(a)] == a) { nunits = (a - start) >> ush; break; }
    }
    src_done:
    xl_vm[0] = xl_vm[1] = 0; xl_vstart = start;
    if (!thumb && !rom && !gba_xlnovimm) ximm_get(start, xl_vm);   // v142: patched immediates of this key
    if (xl_vm[0] | xl_vm[1]) vimm_valid(xl_vm, (const u32 *)(const void *)src, nunits);   // v153e: still immediates now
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
        if (!xl_careful) nr = xl_cut(start, 1, nr);
    } else {
        nr = scan(g, start, thumb, rom, src, nunits, false);
        if (!xl_careful) {
            int c = xl_cut(start, 0, nr);
            if (c < nr) { nr = c; nunits = (rec[c].pc - start) >> 2; }
        }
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
        AX = (!rom || start >> 24 >= 8) && rm_ok && !xl_careful && !gba_xlnoalink && ax_plain   // T185: Game Pak code too
#ifdef ODSI_DEV
             && !gba_xlverify
#endif
             ;
        int nr0 = nr;
        u32 mull = 0;                                         // registers a long multiply needs mapped
        for (int i = 0; i < nr; i++) if (rec[i].kind == K_MULL) mull |= 1u << ((rec[i].op >> 16) & 15) | 1u << ((rec[i].op >> 12) & 15);
        bool few = AX;                                        // T103: r10-r14 used once or twice stay in memory
    remap:
        memset(hmap, NOMAP, sizeof(hmap));
        for (u32 h = 0; h < 10; h++) {
            int best = -1;
            for (int r = 0; r < 15; r++)
                if (use[r] && hmap[r] == NOMAP && !(few && r >= 10 && use[r] < AX_MINUSE && !(mull >> r & 1)) && (best < 0 || use[r] > use[best])) best = r;
            if (best < 0) break;
            hmap[best] = (u8)h;
        }
        // Keep the selected set but make transfer order match the guest.
        ax_nsw = 0;
        if (AX) {                                             // T103: guest r0-r9 = host r0-r9; r10-r14 borrow hosts whose guest is not mapped
            u32 hi = 0, fr = 0;
            for (int r = 10; r < 15; r++) hi += mapped(r);
            for (int r = 0; r < 10; r++) if (mapped(r)) hmap[r] = (u8)r; else fr |= 1u << r;
            while ((u32)__builtin_popcount(fr) > hi) fr &= fr - 1;     // the highest free ones, in order
            for (u32 r = 10; r < 15; r++) {
                if (!mapped(r)) continue;
                u32 h = (u32)__builtin_ctz(fr);
                fr &= fr - 1;
                hmap[r] = (u8)h; ax_sw[ax_nsw][0] = (u8)r; ax_sw[ax_nsw++][1] = (u8)h;
            }
        } else if (!(gba_astra2_off & 2)) {
            u8 h = 0;
            for (int r = 0; r < 15; r++) if (mapped(r)) hmap[r] = h++;
        }
        u32 last = rec[nr - 1].pc + unit * rec[nr - 1].n;
        nr = scan(g, start, thumb, rom, src, (last - start) >> ush, true);
        if (nr < nr0 && few) {                                // a register left in memory cut the block: all mapped
            few = false;
            nr = scan(g, start, thumb, rom, src, nunits, false);
            if (nr) goto remap;
        }
        if (nr < nr0 && mull && !(mull >> 31)) {              // T205: cut at a long multiply whose result registers lost against more used ones: the block
            u32 mop = ((const u32 *)src)[nr ? ((rec[nr - 1].pc - start) >> 2) + rec[nr - 1].n : 0];       // that starts there was bad for good (Army Men - Turf Wars: 3,800
            if ((mop & 0x0F8000F0) == 0x00800090) {           // interpreted instructions per frame): these registers first
                if (__builtin_popcount(mull) > 10) mull = 1u << ((mop >> 16) & 15) | 1u << ((mop >> 12) & 15);
                for (int r = 0; r < 15; r++) if (mull >> r & 1) use[r] += 0x100000;
                mull |= 1u << 31;
                nr = scan(g, start, thumb, rom, src, nunits, false);
                if (nr) goto remap;
            }
        }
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
        T_S0 = start & ~3u; T_S1 = end;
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
        // T132: short blocks too (Colin: a flag test after a Halt), but not the code in front of a refused polling branch:
        // the interpreter must see the whole loop for its wait skip (Yu-Gi-Oh! Dungeondice: 161 to 120 fps in T127).
        if (!loop && !chains && nr < 8) {
            u32 k = (end - start) / 2, o = k < nunits ? ((const u16 *)src)[k] : 0;
            s32 d = (o >> 12) == 0xD && ((o >> 8) & 15) < 14 ? (s32)(int8_t)o * 2 + 4 : (o >> 11) == 0x1C ? ((s32)(o << 21) >> 20) + 4 : 0;
            if (d < 0 && d >= -32 && !((s32)k + d / 2 >= -src_pre && tloop_leaves((const u16 *)src, (int)k + d / 2, (int)k))) { b->bad = 8; return true; }
        }
        if (!loop && (!XL_THUMB_STRAIGHT || (nr < XL_THUMB_MIN && !(chains && (rom || gba_xlramchain))))) { b->bad = 8; return true; }
    }
#ifdef ODSI_DEV
    u32 tp1 = cpuGetTiming();
    jita_stats.t_scan += tp1 - tp0;
    jita_stats.recs += nr;
#endif
    memset(target, 0, sizeof(target));
    memset(rec_at, -1, sizeof(rec_at));
    for (int i = 0; i < nr; i++) rec_at[(rec[i].pc - start) >> ush] = (s8)i;

    ev_start = start; ev_sh = thumb ? 1 : 2;
    ev_go(g, (u32)nr);                                        // T149, T308
    // 8 words of slack: after an overflow, fix-ups still patch cb[cn] (one
    // word past the last one written). At the end of ITCM that is no memory
    // (data abort, found with melonDS + GDB).
    if (to_itcm == 3) { cb = pool_base + pool_used; climit = pool_n - pool_used > 8 ? pool_n - pool_used - 8 : 0; }   // T146
    else if (to_itcm) { cb = tier_base + tier_used; climit = tier_used + 8 < tier_evpos ? tier_evpos - tier_used - 8 : 0; }   // the NWRAM tier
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
    static u16 seg_b[AMAX];
    static u8 back_t[AMAX];
    static s16 src_min[AMAX];
    for (int j = 0; j < nr; j++) {
        if (rec[j].kind != K_B || rec[j].aux < start || rec[j].aux >= end) continue;
        int t = rec_at[(rec[j].aux - start) >> ush];
        if (t < 0) continue;
        if (!target[t]) { target[t] = 1; back_t[t] = 0; src_min[t] = AMAX; }      // T314: only a jump target needs these (was: written for every record)
        if (j >= t) back_t[t] = 1;
        else if (j < src_min[t]) src_min[t] = (s16)j;
    }
    {
        u32 run = 0; int last = 0;
        for (int i = 0; i < nr; i++) {
            u32 w = rec_w(&rec[i]);
            bool label = target[i] && (back_t[i] || src_min[i] < last || gba_xlsegall);
            bool cp = i == 0 || label || run + w > gba_xlseg || xl_careful;
            if (cp) { if (i) { seg_b[last] = (u16)run; target[i] |= 2; } last = i; run = 0; }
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
    int gw_lit[3] = { 0, 0, 0 };
    T_LINK = false;
    b->lent = NULL;
    u32 ap0 = 0, anp = 0, abody = 0;                         // ARM link: first page, pages, body start
    A_LINK = false;
    if (!thumb && (!rom || start >> 24 >= 8) && rm_ok && !xl_careful && !gba_xlnoalink && atx_exit
#ifdef ODSI_DEV
        && !gba_xlverify
#endif
        && AX) {
        if (!rom) { ap0 = rpage(start); anp = rpage(end - 1) - ap0 + 1; }     // T185: Game Pak: no pages to test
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
    if (thumb) AX = false;
    int ax_stub = -1;
    ax_desc = 0;
    if (AX) {
        epi_abs = NULL;
        E(0); ax_stub = 1; ax_b(0xE, ax_entry);                // C entry: add r1, pc, #body ; b ax_entry (patched below)
        if (ax_nsw) { epi_at = cn; ax_unswap(); ax_b(0xE, ax_plain); }
        else epi_abs = ax_plain;
        if (A_LINK) {
            u32 leave = cn, rr = (start >> 24) & 15;
            if (rom) {                                         // T185: only the due check can fail
                ldr_const(0xE, SA, start);
                E(0xE88C03FF);                                 // stmia r12, {r0-r9}
                ax_b(0xE, ax_leave);
            } else {
            E(0xE1A0B00F);                                     // mov r11, pc         (T105: = the four words: ax_reval)
            ax_b(0xE, ax_reval);
            ax_desc = cn;
            E(start); E((u32)(uintptr_t)src & ~3u); E(0); E(0);   // the GBA pc, its source, (source copy offset | words << 16), gw_code's word
            }
            // sequential entry (lent + AX_SEQ): no due check
            str_g(0xE, SB, OFF_XLSLOT);
            E(0xE10FE000);                                     // mrs lr, cpsr
            E(0xE15C000C);                                     // cmp r12, r12        (as "not due")
            E(b_word(0xE, cn, cn + (XL_BIAS ? 5 : 7)));        // b the page tests
            E(0xE28AA800 | ((u32)tg->tn32[rr] + tg->ts32[rr]));   // dynamic entry (lent - 1): add r10, r10, #refill << 16
            if (ax_desc && cn - ax_desc != AX_LENT / 4) ovf = true;       // (fixed layout: ax_reval)
            b->lent = cb + cn;                                 // lr = slot word or tag, kept for a relink when a test fails
            str_g(0xE, SB, OFF_XLSLOT);
            E(0xE10FE000);                                     // mrs lr, cpsr         (ax_reval continues after this word)
            if (XL_BIAS) E(0xE1F0B00A);                        // mvns r11, r10          (mi: due)
            else {
            ldr_g(SA, OFF_DL);
            E(0xE04BB00A);                                     // sub r11, r11, r10
            E(0xE05BB80A);                                     // subs r11, r11, r10, lsl #16  (mi: due)
            }
            for (u32 k = 0; k < anp; k++) {
                u32 cc = k ? 0x0 : 0x5;
                gw_ldmark(cc, SA, ap0 + k);
                gw_lit[k] = (int)(cn - (u32)(b->lent - cb));
                E((cc << 28) | 0x035B0000 | (u8)rpage_gen(ap0 + k));   // cmp r11, #generation
            }
            E(b_word(rom ? 0x4 : 0x1, cn, leave));             // bne leave   (Game Pak: bmi)
            E(0xE5CCC000 | OFF_XLSEQ);                         // strb r12, [r12, #xl_seq]   (r12's low byte is 0)
            E(0xE128F00E);                                     // msr cpsr_f, lr       (T122: lr is free after it: no interlocks below)
            if (has_store) {                                   // own range (store helpers, DMA starts), spin-skip guard
                if (!rom) {
                ldr_const(0xE, SA, start & ~3u); ldr_const(0xE, SB, end);
                str_g(0xE, SA, OFF_XLLO); str_g(0xE, SB, OFF_XLHI);
                }
                str_g(0xE, 12, OFF_MW);                        // T115: "written": only a change counts (r12: never 0)
            }
        }
        cb[0] = 0xE28F1000 | ((cn - 2) * 4);                   // add r1, pc, #body
        if ((cn - 2) * 4 > 255) cb[0] = 0xE28F1F00 | (cn - 2);
        ax_swapin();
    } else if (thumb) {
        epi_abs = tx_plain;                                   // body only (shared entry/exit)
        if ((rom || tram) && xl_link_on) {
            // Linked entry: budget for the first segment, else leave before the block.
            b->lent = cb + cn;
            if (short_due()) due_check(start);
            else {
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
            }
            if (!rom) {                                      // v124: source pages unchanged (as the ARM linked entry)
                rv_tests(gw_lit, (u32)(b->lent - cb), ap0, anp, start, end);
            }
            // Only RAM needs a live sequential marker through the page
            // checks. A failed check must still return as sequential.
            if (gba_astra_off || !rom) {
                E(0xE3A0E000);
                if (gba_astra_off) str_g(0xE, SB, OFF_XLSLOT);
                E(0xE5CCE000 | OFF_XLSEQ);
            }
            if (has_store) {                                 // spin-skip guard (xlate_enter does it for unlinked runs)
                str_g(0xE, 12, OFF_MW);                      // T115: "written": only a change counts (r12 = g: never 0)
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
        emit_state_regs(true, false);
        if (XL_BIAS) ldr_g(RC, OFF_DN); else E(0xE3A0A000);   // mov r10, #0 (T139: -(limit + 1) << 16)
        u32 bbody = cn; E(0);
        epi_at = cn;                    // epilogue: r11 = next pc
        emit_state_regs(false, false);
        str_g(0xE, RC, OFF_DN);
        E(0xE10F0000);                  // mrs r0, cpsr
        str_g(0xE, 0, OFF_NZCV);
        E(0xE1A0000B);                  // mov r0, r11
        E(0xE8BD8FF0);                  // pop {r4-r11, pc}
        bool dyn = false;
        for (int i = 0; i < nr; i++)
            if (rec[i].kind == K_ABX || (!thumb && is_ldr_pc(&rec[i]))) dyn = true;   // v95: LDR pc
        if (dyn) {                      // dynamic exit epilogue: r11 = target (raw), then atx_dyn
            epi_dyn_at = cn;
            emit_state_regs(false, false);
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
                if (target[k]) break;
                if (b->kind == K_MUL && (b->op >> 28) == 0xE && ((b->op >> 8) & 15) == rs) {
                    if (b->extra == a->extra) { mul_pair[i] = (s8)k; mul_pair[k] = -1; }
                    break;
                }
                if (b->kind != K_DP || ((b->op >> 12) & 15) == rs || ((b->op >> 12) & 15) == 15) break;
            }
        }
    }
    addr_facts facts;
    facts.valid = 0;
    bool specialize = !(astra_layout & 2);
    u32 maxc = seg_b[0];                                         // admission: the first segment
    bool store = false, fall = true;
    for (int i = 0; i < nr && !ovf; i++) {
        const rec_t *rc = &rec[i];
        u32 op = rc->op, cond = op >> 28, pc = rc->pc;
        u32 lab = target[i];                                     // T314
        if (specialize) {
            if (lab & 1) facts.valid = 0;
            else if (i) addr_note(&facts, &rec[i - 1]);
        }
        if (lab) { flush(); tseg(0); }  // label / check point: counts and credit settled
        bool chk = false;                                        // M3: no straight-line / label checks (branch edges check)
        if (lab & 1) { T_CZERO = false; label_at[i] = (s32)cn; }     // read for a branch inside the block only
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
                // T14: add pc, pc, Rm (a jump into a table of code): the target, so that
                // xlate_enter translates it at once (as the interpreter: gba.h xl_apc).
                if (rn == 15 && ((op >> 21) & 15) == 4 && !gba_xlnoapc
#ifdef ODSI_DEV
                    && !gba_xlverify
#endif
                   ) str_g(0xE, 11, OFF_APCX);
            } else {
            u32 h = get_reg(op & 15, SA);                   // after the timing code (tseg can use r11)
            if (h != SA) E(0xE1A0B000 | h);                 // mov r11, h
            if ((op & 0x0FFFFFF0) == 0x01A0F000) E(0xE3CBB003);   // MOV pc: bic r11, r11, #3 (ARM)
            }
            if (AX) {                                       // T103: ax_dyn: pc + 4 test, refill, state
                ldr_const(0xE, 14, pc + 4);
                ax_unswap();
                ax_b(0xE, ax_dyn);
                if (cond != 0xE) cb[cskip] = b_word(inv(cond), cskip, cn);
                else fall = false;
                continue;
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
            if (AX) { ax_unswap(); E(0xE88C03FF); E(0xE3A00000); str_g(0xE, 0, OFF_XLSLOT); }   // stmia r12, {r0-r9}; no link tag
            else emit_state_regs(false, false);
            E(0xE10F0000);                                  // mrs r0, cpsr
            str_g(0xE, 0, OFF_NZCV);
            E(0xE1A0400C);                                  // mov r4, r12
            E(0xE1A0000C);                                  // mov r0, r12
            E(0xE1A0100B);                                  // mov r1, r11
            ldr_const(0xE, 2, op);
            bool go = A_LINK && !gba_xlmsrold;              // v151p
            ldr_const(0xE, 3, (u32)(uintptr_t)xl_msr_go);   // 0 link, 1 tagged, 2 tagged + refill (T changed)
            E(0xE12FFF33);                                  // blx r3
            E(0xE1A0C004);                                  // mov r12, r4
            if (go) {                                       // 0: registers and flags back from g, link to pc + 4
                E(0xE3500000);                              // cmp r0, #0
                u32 bne = cn; E(0);
                ldr_g(SB, OFF_NZCV);
                E(0xE128F00E);                              // msr cpsr_f, lr
                E(0xE89C03FF);                              // ldmia r12, {r0-r9}
                set_seq();
                { u32 k = ax_nsw; ax_nsw = 0; exit_link(pc + 4); ax_nsw = k; }   // (already swapped back)
                cb[bne] = b_word(0x1, bne, cn);             // bne: the tagged exit below
            }
            ldr_const(0xE, SA, (pc + 4) | 1);               // next pc, tagged: CPSR changed
            // MSR is no branch: no event point, no refill. Except when T changed:
            // the interpreter's ARM loop sees npc = pc + 4 in Thumb state as a
            // taken branch (gba_cpu.c taken_): a Thumb refill at pc + 4 and an
            // event point (CIMA The Enemy, 03000034: 2 cycles, 2026-12-20).
            {
                u32 rr = ((pc + 4) >> 24) & 15;
                E(0xE3500002);                              // cmp r0, #2
                add_extra(0x0, tg->tns16[rr]);              // addeq: refill N16 + S16 at pc + 4
                if (T_PF) {
                    E(0x03A0E000);                          // moveq lr, #0
                    E(0x05CCE000 | OFF_PFC);                // strbeq lr, [r12, #pf_c] (refill: no credit)
                }
                E(0x13A0E001);                              // movne lr, #1
                E(0x15CCE000 | OFF_XLSEQ);                  // strbne lr, [r12, #xl_seq]  (sequential exit)
            }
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
            emit_mem(rc, rc->kind == K_HALF, specialize ? &facts : NULL);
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
                if (AX) {
                    ldr_const(0xE, 14, pc + 4);
                    ax_unswap();
                    ax_b(0xE, ax_dyn);
                    if (cond != 0xE) cb[cskip] = b_word(inv(cond), cskip, cn);
                    else fall = false;
                    continue;
                }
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
            if (rc->kind == K_B && t == 1) {    // T167: a wait loop's branch: taken = the interpreter runs it (its spin skip)
                tseg(0);
                flush();
                if (nmiss >= 3 * AMAX) { ovf = true; ovf_cap = true; break; }
                u32 sk = cn; E(0);
                miss[nmiss].at = cn; miss[nmiss].pc = pc; miss[nmiss].n = 0; miss[nmiss].x = 0; miss[nmiss].fm = 0; nmiss++;
                E(0);
                cb[sk] = b_word(inv(cond), sk, cn);
                break;
            }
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
            int ti = (t >= start && t < end && !((t - start) & (unit - 1))) ? rec_at[(t - start) >> ush] : -1;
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
    // due check (linked entry + LENT_SEQ words). ROM defers xl_seq to tx_exit.
    if (fall) {
        tseg(0); flush();
        bool link = (T_LINK || A_LINK) && !gba_xlnoseqlink && !gba_xloldchk;
        bool tag = link && T_LINK && !gba_astra_off;
        if (!tag || !rom) set_seq();
        if (link) exit_link(end | (u32)tag); else exit_to(0xE, end);
    }
    for (int i = 0; i < npool && !ovf; i++) {                    // M2c: out-of-line range stub calls
        cb[pool[i].at] = b_word(0xE, pool[i].at, cn);
        E(bl_abs(pool[i].stub));                                 // hit: returns to lr + 8, miss: to lr + 4
        E(pool[i].bytes);
        if (nmiss >= 3 * AMAX) { ovf = true; ovf_cap = true; break; }
        miss[nmiss].at = cn; miss[nmiss].pc = pool[i].pc; miss[nmiss].n = pool[i].n; miss[nmiss].x = pool[i].x; miss[nmiss].fm = 0; nmiss++;
        E(0);                                                    // miss: the miss exit (patched below)
        E(b_word(0xE, cn, pool[i].cont));                        // hit: back to the register transfers
    }
    // A Thumb miss can use the fixed mapping. ARM needs this block's
    // register stores, so share a local tail only for multiple sites.
    u32 *miss_tail = NULL;
    if (!(gba_astra2_off & 4) && !ovf) {
        if (thumb) miss_tail = tx_miss;
        else if (nmiss >= 2) {
            miss_tail = cb + cn;
            E(0xE59EB000);                  // ldr r11, [lr]
            E(0xE3A0E002);
            E(0xE5CCE000 | OFF_XLSEQ);
            E(epi_branch(0xE));
        }
    }
    for (int i = 0; i < nmiss && !ovf; i++) {                    // miss exits (M3: sequential)
        if (miss[i].fm) { if (cn - miss[i].at > 0x1FFF) { ovf = true; ovf_cap = true; } E(miss[i].fm | (cn - miss[i].at)); }   // T96: the miss exit of the fast access at .at
        else cb[miss[i].at] = b_word(0xE, miss[i].at, cn);
        u32 mn = miss[i].n, mx = miss[i].x;
        cnt_join(&mn, &mx);
        if (mn) E(0xE28AA000 | mn);
        if (mx) E(0xE28AA800 | mx);
        if (miss_tail) {
            E(bl_abs(miss_tail));
            E(miss[i].pc);
            continue;
        }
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
    for (int i = 0; i < nlit && !ovf; i++) {
        u32 at = lit[i].at, pos = cn;
        E(lit[i].val);
        if ((pos - (at + 2)) * 4 > 4095) { ovf = true; ovf_cap = true; }   // v123: a size problem (halve, no reset)
        cb[at] |= (pos - (at + 2)) * 4;
    }
#ifndef ODSI_DEV
    if (thumb && !rom && b->lent) rv_out(gw_lit, (u32)(b->lent - cb), anp, start, src, (end - start + (start & 2) + 3) / 4);     // T235
#endif
    u32 code_words = cn, nsrc = 0;
    if (!rom) {                                                  // RAM source copy (aligned words)
        const u32 *s = (const u32 *)((uintptr_t)src & ~(uintptr_t)3);
        nsrc = (end - start + (start & 2) + 3) / 4;
        for (u32 i = 0; i < nsrc; i++) E((!thumb && vbit(xl_vm, i)) ? s[i] & ~0xFFFu : s[i]);   // v142: masked immediates
        u32 p0 = rpage(start), p1 = rpage(end - 1);
        for (u32 k = 0; k < 3; k++) E(p0 + k <= p1 ? rpage_gen(p0 + k) : 0);   // page generations
        if (!thumb) { E(xl_vm[0]); E(xl_vm[1]); }              // v142: the immediates masked in this copy (vimm_cmp)
        if (ax_desc && !ovf) {                                 // T105
            cb[ax_desc + 2] = (code_words - ax_desc) * 4 | nsrc << 16;
            cb[ax_desc + 3] = (u32)gw_lit[0] | (u32)gw_lit[1] << 10 | (u32)gw_lit[2] << 20;
            if ((code_words - ax_desc) * 4 > 0xFFFF) ovf = true;
        }
        E((u32)gw_lit[0] | (u32)gw_lit[1] << 10 | (u32)gw_lit[2] << 20);   // T103: gw_code (the last word)
    }
    if (ovf && ovf_cap && nr > 16) {             // too big for one block: half the records (else: arena reset, then refused)
        int keep = xl_nmax;
        xl_nmax = nr / 2;
        bool r = xtranslate(g, key, b, to_itcm);
        xl_nmax = keep;
        return r;
    }
    if (ovf || maxc >= CAP) return false;
    if (!rom && qs_range(start, end - start)) return false;     // T144: a quiet store writes into this block: arena reset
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
    if (!rom && b->lent) for (u32 k = 0; k < anp; k++) gw_note(b->lent + gw_lit[k], ap0 + k);
    b->code = cb + body_at;
    b->src = cb + code_words;
    b->nsrc = (u16)(rom ? 0 : (end - start));                    // bytes to compare
    b->maxc = (u16)maxc;
    b->store = store;
    b->nwords = (u16)cn;
    b->itcm = (u8)to_itcm;
    b->fixed = thumb;
    b->hits = 0;
    jita_stats.blocks++;
    // A bit is only a hint. Eviction or a hash collision can leave it set.
    u32 resume_bit = xl_bm_ix(key & ~XL_CAREFUL);
    gba_xl_bm[resume_bit >> 3] |= (u8)(1u << (resume_bit & 7));
    if (to_itcm == 3) pool_used += cn;                       // T146: ITCM: no cache
    else if (to_itcm) {                                      // the NWRAM tier (cached, like the arena)
        if ((u32)(b - atab) < A_N) tmap[(tier_used >> 6) & 4095] = (u16)(b - atab + 1);
        tier_used += cn;
        if (tier_hits < tier_late && 8 * tier_used > TIER_EARLY * tier_words) tier_hits = tier_late;
        DC_FlushRange(cb, cn * 4);
        IC_InvalidateRange(cb, code_words * 4);
    } else {
        if (SAMP_ON && (u32)(b - atab) < A_N) amap[(u32)(cb - arena) >> 6] = (u16)(b - atab + 1);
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

// T89: VRAM byte-store front-ends (Doom 2: 2.4 M STRB per run to VRAM went generic stub -> kio ->
// odsi_xl_dma -> xl_vbyte -> xl_vbyte_vram: about 10 % of its time). Chosen in emit_mem for a STRB
// whose base register held a VRAM address (0x06) at block entry and whose value is in host register
// h <= 9 (xl_vbyte_vram: rt <= 9). One per h: saves r0 and the CPSR as the full stub, region test
// (else the full stub after its pushes: full + 3, which redoes the dispatch), r1-r3, the value -> r0,
// then a shared body: xl_vbyte_vram's checks and effects (cost tn16[6], mem_writes + 2, the byte into
// both halves below the OBJ limit, vram_dirty); its declines go to odsi_xl_io as xl_vbyte_vram's.
// The path it skips (generic stub dispatch, kio, odsi_xl_dma, xl_vbyte, the form and rt decode) changes
// no state (README_T75 s22). Fixed words, PC-relative literals inside: position-independent. Emitted
// into vbf_area (main RAM), not ITCM: ITCM has 128 bytes free (a first try there moved all stubs out: +13 %).
static inline bool climit_low(u32 n) { return cn + n > climit; }
// T123: halfword and word stores to VRAM without the general stub's dispatch: 15 instructions (was ~40 cycles; 5,500 per
// frame in Need for Speed). One compare tests region, end (0x18000: the mirror goes to the stub) and alignment.
__attribute__((noinline, section(".late9"), target("arm"))) static void emit_vst(u32 am)
{
    vst[am] = NULL;
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(XLB_HOST)
    if (!rm_ok || !short_ram() || climit_low(28)) return;
    u32 k = am == 3 ? 2 : 1;
    vst[am] = cb + cn;
    E(0xE52D0008);                      // str r0, [sp, #-8]!
    E(0xE10F0000);                      // mrs r0, cpsr
    E(0xE24BB406);                      // sub r11, r11, #0x06000000
    E(0xE1A0B06B | k << 7);             // mov r11, r11, ror #k
    E(0xE35B0C00 | (0x18000u >> k) >> 8);   // cmp r11, #0x18000 >> k
    u32 bs = cn; E(0);                  // bhs slow
    E(0xE58D1004);                      // str r1, [sp, #4]
    u32 l0 = cn; E(0);                  // ldr r1, =gba_vmark
    E(0xE28AA800 | (am == 3 ? tg->tn32[6] : tg->tn16[6]));   // add r10, r10, #cost << 16
    E(0xE7C1C02B | (10 - k) << 7);      // strb r12, [r1, r11, lsr #(10 - k)]
    u32 l1 = cn; E(0);                  // ldr r1, =vram
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE081B00B | k << 7);             // add r11, r1, r11, lsl #k
    E(0xE8BD0003);                      // pop {r0, r1}
    E(0xE28EF004);                      // add pc, lr, #4
    cb[bs] = b_word(0x2, bs, cn);
    E(0xE1A0B06B | (32 - k) << 7);      // mov r11, r11, ror #(32 - k)
    E(0xE28BB406);                      // add r11, r11, #0x06000000
    E(0xE128F000);                      // msr cpsr_f, r0
    E(0xE49D0008);                      // ldr r0, [sp], #8
    E(b_word(0xE, cn, (u32)(stub_st[0][am] - cb)));
    cb[l0] = 0xE59F1000 | (cn - l0 - 2) * 4; E((u32)(uintptr_t)gba_vmark);
    cb[l1] = 0xE59F1000 | (cn - l1 - 2) * 4; E((u32)(uintptr_t)tg->vram);
#endif
}
// T122: a store of IWRAM code to IWRAM went through stub_st0 (~38 cycles; 4,000-6,000 per frame in Need for Speed, Driver 2,
// 1942, Doom 2). Now: this leaf (bl), then the user-mode store. In: r11 = the GBA address. It marks the page (before the store,
// index masked: when the store aborts a spurious mark only costs a revalidation) and sets r11 bit 29 when the address lies in
// [xl_lo, xl_lo + 512): the running block or near it: the store aborts and fm_fault gives the site the full stub.
__attribute__((noinline, section(".late9"), target("arm"))) static void emit_os(void)
{
    os_iw = NULL;
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(XLB_HOST)
    s32 d = (s32)((u32)(uintptr_t)tg - (u32)(uintptr_t)gba_rdirty_iw);
    if (!rm_ok || d <= 0 || d > 1020 || (d & 3) || climit_low(16)) return;
    os_iw = cb + cn;
    E(0xE52D0004);                      // str r0, [sp, #-4]!
    E(0xE1A0088B);                      // mov r0, r11, lsl #17
    E(0xE1A00CA0);                      // mov r0, r0, lsr #25
    E(0xE2400F00 | (u32)d >> 2);        // sub r0, r0, #(g - marks)
    E(0xE7CCC000);                      // strb r12, [r12, r0]
    E(0xE59C0000 | OFF_XLLO);           // ldr r0, [r12, #xl_lo]
    E(0xE04B0000);                      // sub r0, r11, r0
    E(0xE1A004A0);                      // mov r0, r0, lsr #9
    E(0xE2400001);                      // sub r0, r0, #1
    E(0xE2000202);                      // and r0, r0, #0x20000000
    E(0xE18BB000);                      // orr r11, r11, r0
    E(0xE49D0004);                      // ldr r0, [sp], #4
    E(0xE1A0F00E);                      // mov pc, lr
#endif
}
__attribute__((noinline, section(".late9"), target("arm"))) static void emit_vbf(const u32 *full)   // .late9: no other code moves
{
    extern void odsi_xl_io(void);
    extern u32 xl_sink;
    extern const u32 vbf_body[58];
    const u32 *body = vbf_body;
    memset(stub_vbf, 0, sizeof(stub_vbf));
#ifdef ODSI_DEV
    if (gba_xlnovbf) return;
#endif
#ifdef XLB_HOST
    return;
#endif
    // The arena's allocation has 4 KB of slack (jita_alloc): arena - off .. arena and the rest after its end.
    // The larger gap holds this code (no block offset changes). Not in jita_alloc: its size moved code.
    extern u32 gba_heapoff[3];
    if (!arena) return;
    u32 off = gba_heapoff[0] & 0xFE0;
    vbf_area = 4096 - off >= VBF_WORDS * 4 ? arena + A_ARENA_WORDS : (u32 *)((u8 *)arena - off);
    u32 *cb0 = cb, cn0 = cn, cl0 = climit; bool ov0 = ovf, oc0 = ovf_cap;
    cb = vbf_area; cn = 0; climit = VBF_WORDS; ovf = false;
    u32 b0 = cn;
    for (u32 i = 0; i < 58; i++) E(body[i]);
    E((u32)(uintptr_t)&xl_sink);
    E((u32)(uintptr_t)odsi_xl_io);
    u32 lf = cn;
    E((u32)(uintptr_t)(full + 3));      // the full stub after its pushes (it redoes the dispatch)
    for (u32 h = 0; h <= 9 && !ovf; h++) {
        stub_vbf[h] = cb + cn;
        E(0xE52D0004);                  // str r0, [sp, #-4]!
        E(0xE10F0000);                  // mrs r0, cpsr
        E(0xE52D0004);                  // str r0, [sp, #-4]!   (as the full stub)
        E(0xE1A00C2B);                  // mov r0, r11, lsr #24
        E(0xE3500006);                  // cmp r0, #6
        E(0x151FF000 | ((cn + 2 - lf) * 4));   // ldrne pc, [pc, #-k]  (not VRAM: full + 3)
        E(0xE92D000E);                  // push {r1-r3}
        if (h == 0) E(0xE59D0010);      // ldr r0, [sp, #16]     (the saved r0)
        else if (h <= 3) E(0xE59D0000 | ((h - 1) * 4));   // ldr r0, [sp, #(h - 1) * 4]
        else E(0xE1A00000 | h);         // mov r0, rh
        E(b_word(0xE, cn, b0));         // b body
    }
    bool bad = ovf;
    DC_FlushRange(vbf_area, VBF_WORDS * 4);
    IC_InvalidateRange(vbf_area, VBF_WORDS * 4);
    cb = cb0; cn = cn0; climit = cl0; ovf = ov0; ovf_cap = oc0;
    if (bad) memset(stub_vbf, 0, sizeof(stub_vbf));
#if defined(ARM9) && !defined(ODSI_DEV) && !defined(XLB_HOST)
    // T119: the same store in ITCM (was ~63 instructions in main RAM: Doom 2 6,500 stores per frame, 620k cycles; NFS 190k).
    // No event check: a VRAM store does not sync in the interpreter either (as T111's halfword path). BG memory only: below
    // 0x10000, or below 0x14000 in the bitmap modes; else the full stub. The block's own STRB is not run (it writes one byte).
    // T211: 21 cycles for a value in r0-r3, 24 for r4-r9 (was 30; Doom 2: 11,900 per frame). No store to mem_writes: the block's entry does it (T115).
    if (!bad && rm_ok && !climit_low(130)) {
        u32 at[10], bm[10], lv[5], lm[5];
        for (u32 h = 0; h <= 4; h++) {              // 0-3: complete; 4: the common part for r4-r9
            if (h < 4) {
                stub_vbf[h] = cb + cn;
                E(0xE92D0003);                      // push {r0, r1}
                E(0xE20000FF | h << 16);            // and r0, rh, #255
            } else {
                for (u32 q = 4; q <= 9; q++) {
                    stub_vbf[q] = cb + cn;
                    E(0xE92D0003);
                    E(0xE20000FF | q << 16);
                    at[q] = cn; E(0);               // b common
                }
                for (u32 q = 4; q <= 9; q++) cb[at[q]] = b_word(0xE, at[q], cn);
            }
            E(0xE10F1000);                          // mrs r1, cpsr
            E(0xE24BB406);                          // sub r11, r11, #0x06000000
            E(0xE35B0801);                          // cmp r11, #0x10000
            bm[h] = cn; E(0);                       // bhs more
            if (h == 4) at[0] = cn;                 // hit:
            E(0xE128F001);                          // msr cpsr_f, r1
            E(0xE1800400);                          // orr r0, r0, r0, lsl #8
            lv[h] = cn; E(0);                       // ldr r1, =vram
            E(0xE3CBB001);                          // bic r11, r11, #1
            E(0xE28AA800 | tg->tn16[6]);            // add r10, r10, #cost << 16
            E(0xE18100BB);                          // strh r0, [r1, r11]
            lm[h] = cn; E(0);                       // ldr r1, =gba_vmark
            E(0xE28EE008);                          // add lr, lr, #8
            E(0xE7C1C52B);                          // strb r12, [r1, r11, lsr #10]
            E(0xE8BD0003);                          // pop {r0, r1}
            E(0xE1A0F00E);                          // mov pc, lr
        }
        for (u32 h = 0; h <= 4; h++) cb[bm[h]] = b_word(0x2, bm[h], cn);
        E(0xE35B0905);                              // more: cmp r11, #0x14000
        u32 bn = cn; E(0);                          // bhs full
        E(0xE52D0004);                              // str r0, [sp, #-4]!
        E(0xE28C0C09);                              // add r0, r12, #0x900
        E(0xE1D00AB4);                              // ldrh r0, [r0, #0xa4]   (DISPCNT)
        E(0xE2000007);                              // and r0, r0, #7
        E(0xE3500003);                              // cmp r0, #3
        E(0xE49D0004);                              // ldr r0, [sp], #4
        E(b_word(0x2, cn, at[0]));                  // bhs hit
        cb[bn] = b_word(0x2, bn, cn);               // full: the stack as the full stub after its pushes: flags, r0; r0 = flags
        E(0xE28BB406);                              // add r11, r11, #0x06000000
        E(0xE52D1004);                              // str r1, [sp, #-4]!
        E(0xE59D1008);                              // ldr r1, [sp, #8]
        E(0xE59D0004);                              // ldr r0, [sp, #4]
        E(0xE58D0008);                              // str r0, [sp, #8]
        E(0xE49D0004);                              // ldr r0, [sp], #4
        E(0xE58D0000);                              // str r0, [sp]
        E(b_word(0xE, cn, (u32)(full + 3 - cb)));
        u32 v = cn; E((u32)(uintptr_t)tg->vram); E((u32)(uintptr_t)gba_vmark);
        for (u32 h = 0; h <= 4; h++) { cb[lv[h]] = 0xE59F1000 | (v - lv[h] - 2) * 4; cb[lm[h]] = 0xE59F1000 | (v + 1 - lm[h] - 2) * 4; }
    }
#endif
}
// The shared body (assembled from device_logs/t74/vbf_body.s; xl_vbyte_vram's checks and effects, the value in r0,
// r1-r3 pushed): pf_live | hbl_lazy, p vs next_event, cost tn16[6], mem_writes + 2, the OBJ limit, strh, vram_dirty;
// hit: r11 = &xl_sink, pops, add pc, lr, #4; decline: pop r1-r3, odsi_xl_io (2 literals after it, set by emit_vbf).
__asm__(".pushsection .late9, \"ax\", %progbits\n"
    "    .balign 4\n"
    "    .global vbf_body, vbf_stubs, vbf_areap\n"
    "vbf_body:\n"
    "    .word 0xe5dc2087, 0xe28c3c16, 0xe5d310bb, 0xe1911002, 0x1a000032, 0xe59310a4\n"
    "    .word 0xe59320b0, 0xe0811002, 0xe59c20b4, 0xe0811002, 0xe1a0280a, 0xe0811822\n"
    "    .word 0xe081182a, 0xe59320a8, 0xe1510002, 0x2a000027, 0xe5dc204a, 0xe3520000\n"
    "    .word 0x0a000024, 0xe08aa802, 0xe59c20f8, 0xe2822002, 0xe58c20f8, 0xe1a0178b\n"
    "    .word 0xe1a017a1, 0xe3510906, 0x22411902, 0xe3c11001, 0xe28c2c09, 0xe1d22ab4\n"
    "    .word 0xe2022007, 0xe3520003, 0x23a02905, 0x33a02801, 0xe1510002, 0x2a00000d\n"
    "    .word 0xe20000ff, 0xe1800400, 0xe28c2c11, 0xe59220a4, 0xe18200b1, 0xe1a007a1\n"
    "    .word 0xe08c2100, 0xe2822c15, 0xe59230c8, 0xe1a00521, 0xe200001f, 0xe3a01001\n"
    "    .word 0xe1833011, 0xe58230c8, 0xe59fb018, 0xe8bd000e, 0xe49d0004, 0xe128f000\n"
    "    .word 0xe49d0004, 0xe28ef004, 0xe8bd000e, 0xe59ff000\n"
    "vbf_stubs:\n"
    "    .space  40\n"
    "vbf_areap:\n"
    "    .space  4\n"
    "    .popsection\n");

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
    if (!rm_ok) TRAPLOG("XL_RMOFF", "g=%08lx ewram=%08lx rdirty=%08lx: written-page marks OFF (needs 256-byte aligned g and ewram; big slowdown)",
                        (unsigned long)(uintptr_t)tg, (unsigned long)(uintptr_t)tg->ewram, (unsigned long)(uintptr_t)gba_rdirty);
#endif
    cart_byte_word = NULL;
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
    emit_os();
    emit_vst(1); emit_vst(3);
    emit_vbf(stub_st[0][0]);            // T89 (its own area; before the early returns)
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
static u32 tx_pad;
u32 gba_xlink_inline;
#ifndef XLB_HOST
// These stubs only branch to internal labels, return through a register
// or load the PC from a table. Their PC-relative literals move with them.
#ifdef ODSI_DEV
// DEV (T72d): the DEV NWRAM code already ends past 0371e000, so no stub area:
// every translation keeps the inline code (as gba_xlink_inline = 1). A dummy
// array keeps the address math of the callers; copy_xlink never uses it.
static u32 xlink_text[2][1];
static bool copy_xlink(u32 which, u32 start) { (void)which; (void)start; return false; }
#else
static u32 xlink_text[2][80] __attribute__((aligned(32), section(".xlink_text")));
static bool copy_xlink(u32 which, u32 start)
{
    if (gba_xlink_inline || ovf || start >= cn || cn - start > 80) return false;
    u32 bytes = (cn - start) * 4;
    memcpy(xlink_text[which], cb + start, bytes);
    DC_FlushRange(xlink_text[which], bytes);
    IC_InvalidateRange(xlink_text[which], bytes);
    return true;
}
#endif
#endif
u32 gba_tx_room_old;  // 1: original reservation, 2: smaller reservation without arena padding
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
    if (XL_BIAS) ldr_g(RC, OFF_DN); else E(0xE3A0A000);   // mov r10, #0 (T139)
    E(0xE49DF004);                      // ldr pc, [sp], #4  (into the block)
    // Shared Thumb exit: r11 = next pc.
    tx_exit = cb + cn;
    if (!gba_astra_off) {
        // Unlinked slot only. Direct exits and table misses supply their
        // own r11 and metadata and branch to tx_plain instead.
        str_g(0xE, SB, OFF_XLSLOT);
        E(0xE59EB004);                  // ldr r11, [lr, #4]
        E(0xE20BE001);                  // and lr, r11, #1
        E(0xE3CBB001);                  // bic r11, r11, #1
        E(0xE5CCE000 | OFF_XLSEQ);
    }
    tx_plain = cb + cn;
    E(0xE88C00FF);                      // stmia r12, {r0-r7}
    str_g(0xE, 8, 13 * 4);
    str_g(0xE, 9, 14 * 4);
    str_g(0xE, RC, OFF_DN);
    E(0xE10F0000);                      // mrs r0, cpsr
    str_g(0xE, 0, OFF_NZCV);
    if (!gba_xlnoxlink && !gba_xlnoxla && !gba_xlnodyna && !gba_xlnoalink) {
        // v146b: Thumb BX to ARM (ttx_arm tagged r11): to ttx_link (arena).
        E(0xE31B0001);                  // tst r11, #1
        E(0x159FF004);                  // ldrne pc, [pc, #4] (word after the return)
    }
    E(0xE1A0000B);                      // mov r0, r11
    E(0xE8BD8FF0);                      // pop {r4-r11, pc}
    if (!gba_xlnoxlink && !gba_xlnoxla && !gba_xlnodyna && !gba_xlnoalink) {
        ttx_link_w = cb + cn;
        E(0);                           // .word ttx_link (arena_reset fills it)
    } else ttx_link_w = NULL;
}

static void mirror_check(void)
{
#ifndef XLB_HOST
    // A branch out of this image would also shift its destination by
    // XL_ITCM_MIRROR. Be conservative even if a literal resembles a
    // branch. The current helpers have no immediate BLX instructions.
    mirror_safe = itcm_stub_end != 0;
    for (u32 i = 0; i < itcm_stub_end; i++) {
        u32 op = itcm_base[i];
        if ((op & 0x0E000000u) != 0x0A000000u) continue;
        u32 dst = i + 2 + (u32)((s32)(op << 8) >> 8);
        if ((op >> 28) == 15 || dst >= itcm_stub_end) { mirror_safe = false; break; }
    }
#endif
}

// T105: the test of a linked ARM RAM block failed (r11 = its ax_desc words, lr = flags, r0-r9 live). Mostly the page
// was written but not this block (data beside code: 1942 did ~350 full rounds through get_block per frame for that):
// compare the source here, clean the marks, put the new generations into the block (as get_block and gw_code) and run it.
// An event due, changed code or a wrapped generation: ax_leave.
#define AXR_WORDS 96
static u32 axr_area[AXR_WORDS] __attribute__((section(".nwend"), aligned(32)));
__attribute__((noinline, section(".late9"))) static void emit_reval(void)
{
    u32 *cb0 = cb, cn0 = cn, cl0 = climit, bad[8], nb = 0;
    cb = axr_area; cn = 0; climit = AXR_WORDS;
    ax_reval = cb;
    E(0xE88C03FF);                                           // stmia r12, {r0-r9}
    ldr_g(0, OFF_DL);
    E(0xE040000A);                                           // sub r0, r0, r10
    E(0xE050080A);                                           // subs r0, r0, r10, lsl #16
    bad[nb++] = 0x40000000 | cn; E(0);                       // bmi leave           (due)
    E(0xE89B001E);                                           // ldmia r11, {r1-r4}  pc, source, offset | words << 16, gw word
    E(0xE1A05803);                                           // mov r5, r3, lsl #16
    E(0xE08B5825);                                           // add r5, r11, r5, lsr #16   (source copy)
    E(0xE1B038A3);                                           // movs r3, r3, lsr #17       (pairs; C: one more word)
    E(0x24926004); E(0x24958004);                            // ldrcs r6, [r2], #4 ; ldrcs r8, [r5], #4
    E(0x20260008); E(0x33A00000);                            // eorcs r0, r6, r8 ; movcc r0, #0    (even count: nothing)
    E(0xE3500000);                                           // cmp r0, #0
    bad[nb++] = 0x10000000 | cn; E(0);                       // bne leave
    E(0xE3530000);                                           // cmp r3, #0
    u32 bz = cn; E(0);                                       // beq same
    u32 loop = cn;
    E(0xE8B200C0); E(0xE8B50300);                            // ldmia r2!, {r6, r7} ; ldmia r5!, {r8, r9}
    E(0xE1560008); E(0x01570009);                            // cmp r6, r8 ; cmpeq r7, r9
    bad[nb++] = 0x10000000 | cn; E(0);                       // bne leave
    E(0xE2533001);                                           // subs r3, r3, #1
    E(b_word(0x1, cn, loop));                                // bne loop
    cb[bz] = b_word(0x0, bz, cn);
    // r5 = the block's generation words; r1 = pc; pages from the pc's page on, one per non-zero 10-bit field of r4
    u32 lm = cn; E(0); u32 lg = cn; E(0);                    // ldr r2, =mark base ; ldr r3, =rpgen    (EWRAM form)
    E(0xE3110401);                                           // tst r1, #0x01000000    (IWRAM: 0x03......)
    E(0xE1A00701); E(0xE1A00B20);                            // mov r0, r1, lsl #14 ; mov r0, r0, lsr #22   (EWRAM page)
    u32 lmi = cn; E(0); u32 lgi = cn; E(0);                  // ldrne r2, =iwram marks ; ldrne r3, =rpgen + EWRAM pages
    E(0x11A00881); E(0x11A00CA0);                            // movne r0, r1, lsl #17 ; movne r0, r0, lsr #25
    E(0xE0822000); E(0xE0833100);                            // add r2, r2, r0 ; add r3, r3, r0, lsl #2
    u32 page = cn;
    E(0xE5D20000);                                           // ldrb r0, [r2]
    E(0xE5936000);                                           // ldr r6, [r3]
    E(0xE3500000);                                           // cmp r0, #0
    u32 bcl = cn; E(0);                                      // bne clean
    E(0xE2866001);                                           // add r6, r6, #1
    E(0xE20600FF);                                           // and r0, r6, #255
    E(0xE35000FF);                                           // cmp r0, #255
    bad[nb++] = 0x00000000 | cn; E(0);                       // beq leave            (wrap: C; nothing stored yet for this page)
    E(0xE5836000);                                           // str r6, [r3]
    E(0xE5C20000);                                           // strb r0, [r2]
    cb[bcl] = b_word(0x1, bcl, cn);
    E(0xE4856004);                                           // str r6, [r5], #4     (get_block's copy)
    E(0xE1A07B04);                                           // mov r7, r4, lsl #22
    E(0xE08B7A27);                                           // add r7, r11, r7, lsr #20
    E(0xE5E76000 | AX_LENT);                                 // strb r6, [r7, #lent]!   (the immediate)
    E(0xEE077F3E);                                           // mcr p15, 0, r7, c7, c14, 1   clean + invalidate the D line
    E(0xE3A00000);
    E(0xEE070F9A);                                           // mcr p15, 0, r0, c7, c10, 4   drain
    E(0xEE077F35);                                           // mcr p15, 0, r7, c7, c5, 1    invalidate the I line
    E(0xE2822001); E(0xE2833004);                            // next page
    E(0xE1B04524);                                           // movs r4, r4, lsr #10
    E(b_word(0x1, cn, page));                                // bne page
    E(0xE28BB000 | (AX_LENT + 8));                           // add r11, r11, #the entry's tests (lr = flags there)
    E(0xE89C03FF);                                           // ldmia r12, {r0-r9}
    E(0xE1A0F00B);                                           // mov pc, r11
    for (u32 i = 0; i < nb; i++) { u32 a = bad[i] & 0xFFFFFFF; cb[a] = b_word(bad[i] >> 28, a, cn); }
    E(0xE59BB000);                                           // ldr r11, [r11]       (the pc)
    E(0xE51FF004); E((u32)(uintptr_t)ax_leave);
#define AXR_LIT(at, cond, rd, v) cb[at] = (cond) << 28 | 0x059FF000 & 0x0FFF0000 | (rd) << 12 | ((cn - (at) - 2) * 4); E((u32)(uintptr_t)(v))
    AXR_LIT(lm, 0xEu, 2u, gba_rdirty); AXR_LIT(lg, 0xEu, 3u, rpgen);
    AXR_LIT(lmi, 0x1u, 2u, gba_rdirty_iw); AXR_LIT(lgi, 0x1u, 3u, rpgen + (GBA_EWRAM_SIZE >> 8));
    DC_FlushRange(axr_area, sizeof axr_area); IC_InvalidateRange(axr_area, sizeof axr_area);
    cb = cb0; cn = cn0; climit = cl0;
}
// T103: the shared code of ARM RAM blocks (see AX). ITCM with the stubs.
static void emit_ax(void)
{
    ax_plain = cb + cn;                                      // plain exit: r11 = next pc, no link tag
    E(0xE3A0E000);                                           // mov lr, #0
    E(b_word(0xE, cn, cn + 2));
    atx_exit = cb + cn;                                      // unlinked slot: lr = the slot word, then the target
    E(0xE59EB004);                                           // ldr r11, [lr, #4]
    str_g(0xE, SB, OFF_XLSLOT);
    u32 store = cn;
    E(0xE88C03FF);                                           // stmia r12, {r0-r9}
    E(0xE10F0000);                                           // mrs r0, cpsr
    str_g(0xE, 0, OFF_NZCV);
    str_g(0xE, RC, OFF_DN);
    ldr_g(0, OFF_XLSLOT);
    E(0xE3500008);                                           // cmp r0, #8         (0 or a tag 2 / 6: as it is)
    E(0x23800001);                                           // orrhs r0, r0, #1   (an ARM slot word)
    str_g(0x2, 0, OFF_XLSLOT);
    E(0xE1A0000B);                                           // mov r0, r11
    E(0xE8BD8FF0);                                           // pop {r4-r11, pc}
    ax_leave = cb + cn;                                      // a linked entry's test failed, r0-r9 are in g: lr = flags, r11 = the block
    E(0xE128F00E);                                           // msr cpsr_f, lr
    E(b_word(0xE, cn, store + 1));
    ax_entry = cb + cn;                                      // from C: r0 = g, r1 = the block's body, lr = return
    E(0xE92D4FF0);                                           // push {r4-r11, lr}
    E(0xE1A0C000);                                           // mov r12, r0
    E(0xE1A0E001);                                           // mov lr, r1
    ldr_g(0, OFF_NZCV);
    E(0xE128F000);                                           // msr cpsr_f, r0
    if (XL_BIAS) ldr_g(RC, OFF_DN); else E(0xE3A0A000);      // mov r10, #0 (T139)
    E(0xE89C03FF);                                           // ldmia r12, {r0-r9}
    E(0xE1A0F00E);                                           // mov pc, lr
    ax_go = cb + cn;                                         // from a state in g (r11 = a linked entry, xl_slot = its tag)
    ldr_g(SB, OFF_NZCV);
    E(0xE128F00E);                                           // msr cpsr_f, lr
    E(0xE89C03FF);                                           // ldmia r12, {r0-r9}
    ldr_g(SB, OFF_XLSLOT);
    E(0xE1A0F00B);                                           // mov pc, r11
    ax_dyn = cb + cn;                                        // dynamic exit: r11 = raw target, lr = the pc after the jump
    E(0xE88C0007);                                           // stmia r12, {r0-r2}
    E(0xE10F2000);                                           // mrs r2, cpsr
    E(0xE02E000B);                                           // eor r0, lr, r11
    E(0xE3D00002);                                           // bics r0, r0, #2    (ARM BX ignores bit 1)
    u32 bseq = cn; E(0);                                     // beq sequential
    u32 lt = cn; E(0);                                       // ldr lr, =dtab_a
    E(0xE02B142B);                                           // eor r1, r11, r11, lsr #8   (dtab_a_ix)
    E(0xE2011FFF);                                           // and r1, r1, #0x3FC
    E(0xE7BE0081);                                           // ldr r0, [lr, r1, lsl #1]!
    E(0xE5CCC000 | OFF_PFC);                                 // strb r12, [r12, #pf_c]     (0)
    E(0xE150000B);                                           // cmp r0, r11        (raw: Thumb or unaligned never match)
    u32 bmiss = cn; E(0);                                    // bne miss
    E(0xE59EB004);                                           // ldr r11, [lr, #4]
    E(0xE128F002);                                           // msr cpsr_f, r2
    E(0xE89C0007);                                           // ldmia r12, {r0-r2}
    E(0xE3A0E002);                                           // mov lr, #2         (tag: fill dtab_a when the entry's test fails)
    E(0xE24BF004);                                           // sub pc, r11, #4    (the entry that adds the refill)
    cb[lt] = 0xE59FE000 | ((cn - lt - 2) * 4);
    E((u32)(uintptr_t)dtab_a);
    cb[bseq] = b_word(0x0, bseq, cn);                        // the next instruction: no refill, no event point
    E(0xE128F002);                                           // msr cpsr_f, r2
    E(0xE89C0007);                                           // ldmia r12, {r0-r2}
    E(0xE3CBB003);                                           // bic r11, r11, #3
    set_seq();
    E(b_word(0xE, cn, (u32)(ax_plain - cb)));
    cb[bmiss] = b_word(0x1, bmiss, cn);
    E(0xE22EE008);                                           // eor lr, lr, #8      T191: the other slot of the pair
    E(0xE59E0000);                                           // ldr r0, [lr]
    E(0xE150000B);                                           // cmp r0, r11
    E(b_word(0x0, cn, bmiss + 1));                           // beq hit
                                                             // miss: the state into g, then the general exit
    str_g(0xE, 2, OFF_NZCV);
    E(0xE28C000C);                                           // add r0, r12, #12
    E(0xE88003F8);                                           // stmia r0, {r3-r9}
    ax_dmiss = cn; E(0);                                     // b atx_dyn (patched when it is known)
}

__attribute__((noinline, section(".latez"))) static void dtb_emit(void) { E(0xE51FF004); E((u32)(uintptr_t)dtb_code); }   // T239: ldr pc, =dtb_code
static void pool_flush(void);
// T146: the pool = ITCM after the emitted helpers (arena_reset, after them).
__attribute__((long_call, noinline, section(".late9"), target("thumb"), optimize("Os"))) static void pool_set(void)
{
    pool_n = 0; pool_used = 0; pool_miss = 0; pool_lim = 64;
    u32 at = (itcm_stub_end + 7) & ~7u;
    if (gba_xlnopool || !tier_base || !mirror_on || !mirror_safe || !itcm_stub_end || at + 256 > itcm_words) return;
    pool_base = (u32 *)((uintptr_t)(itcm_base + at) + XL_ITCM_MIRROR);
    pool_n = itcm_words - at;
}
__attribute__((long_call, noinline)) static void arena_reset(void)
{
    if (xg) gba_bus_fix(xg);                                 // v109: before the code of a pending bus_site goes
    { extern u32 gba_pre_restart; gba_pre_restart = 1; }     // T176: the list again
    astra_layout = gba_astra3_off;
    nslots = 0;                                              // all code goes: no links
    gw_rn = 0; gw_full = false;
    slot_nocache = false; slot_nfree = 0;
    dtab_clear();
    dtab_a_clear();
    if (!gba_xlnoxlink) dtab_x_clear();                     // release: links off (compiled out)
    aused = 0;
    memset(atab, 0, sizeof(ablock_t) * A_N);
    memset(xvar, 0, sizeof(xvar));
    if (xg) memset(xg->xl_hot, 0, sizeof(xg->xl_hot));
    memset(gba_xl_bm, 0, sizeof(gba_xl_bm));
    memset(qs.quiet, 0, sizeof(qs.quiet));                   // T144
    itcm_stub_end = itcm_stub0;
    bool hi = itcm_stub0 && tx_itcm && !gba_xlstubmain;     // T95: the fixed helpers after the stubs in ITCM, if they fit
again:;
    tier_used = TIER_FIRST; tier_evpos = tier_words; tier_nven = 0;   // tier blocks go too (veneer pool and credit helpers stay)
    tier_full = 0; tsc_hist = 0; memset(tsc, 0, sizeof(tsc));   // T196
    pool_n = 0;                                              // T146: set at the end
    if (hi) { cb = itcm_base; cn = itcm_stub0; climit = itcm_words - 8; }
    else { cb = arena; cn = 0; climit = A_ARENA_WORDS; }
    nlit = 0; ovf = false;
    u32 cap = e_cap;
    e_cap = 4096;                                            // stubs (maybe) + shared entry/exit, one emission
    if (!itcm_stub_end) emit_stubs();                        // stubs in the main arena
    if (!tx_itcm) emit_tx();
    else if (!hi) for (u32 j = 0; j < tx_pad; ++j) E(0xE1A00000);   // keep later arena entries at the same offsets
    emit_ax();
    emit_reval();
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
    if (ttx_link_w && !gba_xlnoxlink) {                     // (NULL when links are off; v149n: folded in release)
        // v146b: Thumb BX to ARM at tx_exit (registers and flags in g, r11 =
        // target | 1, CPSR T clear, refill counted): dtab_a hit -> the ARM
        // block's linked entry. xl_slot = 6 either way (xlate_enter fills
        // dtab_a after a miss).
        u32 return_start = cn;
        *ttx_link_w = (u32)(uintptr_t)(cb + return_start);
        u32 gmiss = gba_xlnoxgate ? 0 : emit_link_irq_gate(); // v148u: IRQ pending -> normal tagged exit
        E(0xE3A00001);                                       // mov r0, #1
        E(0xE28C1A01);                                       // add r1, r12, #4096   (v149n: brk is past the 12-bit offset)
        E(0xE5C10000 | (OFF_BRK - 4096));                    // strb r0, [r1, #brk - 4096]   (as xl_cpsr_changed)
        E(0xE3A00006);                                       // mov r0, #6   (v149n: Thumb->ARM miss: fill dtab_a, tier rule)
        str_g(0xE, 0, OFF_XLSLOT);
        E(0xE3CB1001);                                       // bic r1, r11, #1
        E(0xE59F0000);                                       // ldr r0, [pc, #0]
        E(0xEA000000);                                       // b over the word
        E((u32)(uintptr_t)dtab_a);                           // .word dtab_a
        E(0xE0212421);                                       // eor r2, r1, r1, lsr #8   (T91: dtab_a_ix's hash)
        E(0xE2022FFF);                                       // and r2, r2, #0x3FC
        E(0xE7B02082);                                       // ldr r2, [r0, r2, lsl #1]!
        E(0xE1520001);                                       // cmp r2, r1
#ifdef ODSI_DEV
        E(0xE59F2000); E(0xEA000000); E((u32)(uintptr_t)&xl_hit_a);   // ldr r2, =xl_hit_a (DEV ring; flags kept)
        E(0x05821000);                                       // streq r1, [r2]
#endif
        E(0x0590B004);                                       // ldreq r11, [r0, #4]  (hit: linked entry)
        E(0x059FF004);                                       // ldreq pc, =ax_go     (T103)
        if (gmiss) cb[gmiss] = b_word(0x1, gmiss, cn);
        E(0xE1A0000B);                                       // mov r0, r11
        E(0xE8BD8FF0);                                       // pop {r4-r11, pc}
        E((u32)(uintptr_t)ax_go);
#ifndef XLB_HOST
        if (copy_xlink(0, return_start)) {
            *ttx_link_w = (u32)(uintptr_t)xlink_text[0];
            cn = return_start;
        }
#endif
    }
    u32 kgen = 0, kbvc = 0, kbirq = 0;                       // v120: kio generic jump, its VCOUNT branch; v149e: IRQ registers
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
        if (!gba_xlnoirqf && !gba_xlnoirqd) {                // v149e: IE/IF/IME (0x200/0x202/0x208, and 0x20A: out there)
            E(0xE3C0000A);                                   // bic r0, r0, #0xA
            E(0xE3500C02);                                   // cmp r0, #0x200
            kbirq = cn; E(0);                                // beq irqregs (emitted at the end)
            E(0xE24B0301);                                   // sub r0, r11, #0x04000000   (again)
        }
        E(0xE3500E13);                                       // cmp r0, #0x130
        u32 bg1 = cn; E(0);                                  // bne generic
        E(0xE59C0000 | OFF_DL);                              // ldr r0, [r12, #jit_dyn_lim]  (M3: near the event -> C path)
        E(0xE040000A);                                       // sub r0, r0, r10
        E(0xE040080A);                                       // sub r0, r0, r10, lsl #16    (lim - used in the top half)
        E(0xE3500000);                                       // cmp r0, #0   (exact counts: emit_mem flushes before the call)
        u32 bg0 = cn; E(0);                                  // blt generic
        E(0xE28C0C00 | (OFF_HBLL >> 8));                     // add r0, r12, #(hbl_lazy & 0xFF00)   (v152d: review E3)
        E(0xE5D00000 | (OFF_HBLL & 0xFF));                   // ldrb r0, [r0, #(hbl_lazy & 0xFF)]
        E(0xE3500000);                                       // cmp r0, #0
        u32 bg3 = cn; E(0);                                  // bne generic   (a lazy HBlank DMA may be due: xl_hbl_due)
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
        cb[bg3] = b_word(0x1, bg3, cn);
        kgen = cn;
        E(0xE51FF004);                                       // ldr pc, [pc, #-4]     (generic)
        // odsi_xl_dma uses the same register and stack contract. Keep
        // the earlier I/O behavior when any relevant DEV switch is set.
        extern void odsi_xl_dma(void);
        #ifdef ODSI_DEV
        extern u32 gba_evdma_old, gba_evcache_wide;
#else
#define gba_evdma_old 0
#define gba_evcache_wide 0
#endif
        _Static_assert(OFF_TN16 + 4 == 0x48 && OFF_TN32 + 4 == 0x68 &&
                       OFF_IOMASK == 0x108, "xl_io.s DMA offsets (also see irqregs.s)");
        bool dma = !(gba_astra4_off & 64) && !(gba_astra2_off & 1) &&
                   !gba_xlnobuspc && !gba_xlnodmald && !gba_xlnoirqd &&
                   !gba_evdma_old && !gba_evcache_wide;
#ifdef GBA_IORHIST
        dma = false;
#endif
        E((u32)(uintptr_t)(dma ? odsi_xl_dma : odsi_xl_io));
        bool kio_on = !gba_xlnokio && !gba_xlnoio && !gba_xlnoiox;
#ifdef ODSI_DEV
        if (gba_xlverify) kio_on = false;                    // XLVERIFY keeps I/O in the interpreter (xl_io_do)
#endif
        if (xg) xg->xl_io = (u32)(uintptr_t)(kio_on ? kio : (u32 *)odsi_xl_io);
    }
#endif
    atx_dyn = cb + cn;                                       // v68: dynamic ARM exit (registers and flags in g)
    cb[ax_dmiss] = b_word(0xE, ax_dmiss, cn);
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
        E(0xE02B142B);                                       // eor r1, r11, r11, lsr #8   (T91: dtab_a_ix's hash,
        E(0xE2011FFF);                                       // and r1, r1, #0x3FC          x4; same size)
        E(0xE7B01081);                                       // ldr r1, [r0, r1, lsl #1]!   (r0 = the 8-byte entry; its pc)
        E(0xE151000B);                                       // cmp r1, r11
        E(0x12200008);                                       // eorne r0, r0, #8     T191: the other slot of the pair
        E(0x15901000);                                       // ldrne r1, [r0]
        E(0x1151000B);                                       // cmpne r1, r11
        E(0x0590B004);                                       // ldreq r11, [r0, #4]    (hit: linked entry)
        E(b_word(0x0, cn, (u32)(ax_go - cb)));               // T103: its registers and flags are live
#ifndef ODSI_DEV
        {                                                    // T239: then dtab_b (no hit: it leaves as below)
            dtb_install(ax_go);                              // (clears dtab_b, emits ldr pc, =dtb_code)
            __asm__ volatile("b 1f\n .space 14\n .balign 2\n1:");      // the size of T236
        }
#endif
    }
#ifdef ODSI_DEV                                              // T239: else dtb_code leaves this way
    str_g(0xE, RC, OFF_DN);
    E(0xE1A0000B);                                           // mov r0, r11
    E(0xE8BD8FF0);                                           // pop {r4-r11, pc}
#endif
    u32 thumb_start = cn;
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
    u32 plain_exit = cn;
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
        E(0xE02B142B);                                       // eor r1, r11, r11, lsr #8   (T91: hashed as dtab_a)
        E(0xE2011FFF);                                       // and r1, r1, #0x3FC
        E(0xE7B01081);                                       // ldr r1, [r0, r1, lsl #1]!
        E(0xE151000B);                                       // cmp r1, r11
        u32 bmiss = cn; E(0);                                // bne miss
        E(0xE590E004);                                       // ldr lr, [r0, #4]   (linked entry)
#ifdef ODSI_DEV
        E(0xE59F0000); E(0xEA000000); E((u32)(uintptr_t)&xl_hit_t);   // ldr r0, =xl_hit_t (DEV ring)
        E(0xE580B000);                                       // str r11, [r0]
#endif
        if (!gba_astra_off) {                                // consume ARM->Thumb hit before the Thumb chain
            E(0xE3A0B000);
            str_g(0xE, SA, OFF_XLSLOT);
        }
        E(0xE3A0B001);                                       // mov r11, #1
        E(0xE28C1A01);                                       // add r1, r12, #4096   (v149n: brk is past the 12-bit offset)
        E(0xE5C1B000 | (OFF_BRK - 4096));                    // strb r11, [r1, #brk - 4096]   (state changed: the interpreter's loop)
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
        // Preserve the original conversion and three-word tagged exit
        // footprint. The existing conditional branch can reach NWRAM.
        u32 dest = (u32)(uintptr_t)xlink_text[1];
        u32 delta = dest - (u32)(uintptr_t)(cb + bth + 2);
        if (cn > plain_exit + 3 && delta + 0x02000000u < 0x04000000u &&
            !(delta & 3) && copy_xlink(1, thumb_start)) {
            cb[bth] = 0x1A000000 | ((delta >> 2) & 0x00FFFFFF);
            memmove(cb + plain_exit, cb + cn - 3, 12);
            cn = plain_exit + 3;
        }
    }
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
            if (gba_astra2_off & 1) {
                E(0xE59E1000);                                   // ldr r1, [lr]          (the miss word: b exit)
                E(0xE1A02C21);                                   // mov r2, r1, lsr #24
                E(0xE35200EA);                                   // cmp r2, #0xEA
                vout[nvo++] = cn; E(0);                          // bne out
                E(0xE1A01401);                                   // mov r1, r1, lsl #8
                E(0xE08E1341);                                   // add r1, lr, r1, asr #6
                E(0xE2811008);                                   // add r1, r1, #8        (t: the exit code)
            }
            E(0xE1A0280A);                                   // mov r2, r10, lsl #16
            E(0xE1A02822);                                   // mov r2, r2, lsr #16
            E(0xE082284A);                                   // add r2, r2, r10, lsr #16   (p = the block's counts)
            if (gba_astra2_off & 1) {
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
            }
            E(0xE28C1A01);                                   // add r1, r12, #4096    (the timing fields)
            E(0xE5910000 | (OFF_TICKP - 4096)); E(0xE0822000);   // ldr r0, [r1, #tick_pending - 4096] ; add r2, r2, r0
            E(0xE5910000 | (OFF_INSP - 4096));  E(0xE0822000);   // + ins_pending
            ldr_g(0, OFF_XLUSED); E(0xE0822000);             // + xl_used
            E(0xE5910000 | (OFF_NEXTEV - 4096)); E(0xE1520000);  // ldr r0, [r1, #next_event - 4096] ; cmp r2, r0
            vout[nvo++] = 0x20000000 | cn; E(0);             // bhs out   (event due: the helper misses too)
            E(0xE5D10000 | (OFF_HBLL - 4096)); E(0xE3500000); // ldrb r0, [r1, #hbl_lazy - 4096] ; cmp r0, #0   (v152d: review E3)
            vout[nvo++] = cn; E(0);                          // bne out   (a lazy HBlank DMA may be due: the helper checks)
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
        if (kbirq) emit_irqregs(kbirq, kgen);
        if (cart_byte_word) {
            *cart_byte_word = (u32)(uintptr_t)(cb + cn);
            emit_cart_byte(kgen);           // same arena layout on both sides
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
    build_return_stub();
    if (short_due()) {
        memcpy(due_stub, due_code, sizeof due_code);
        DC_FlushRange(due_stub, sizeof due_code);
        IC_InvalidateRange(due_stub, sizeof due_code);
    }
    tx_miss = cb + cn;
    E(0xE59EB000);                                           // ldr r11, [lr] (the guest PC)
    E(0xE3A0E002);
    E(0xE5CCE000 | OFF_XLSEQ);
    E(0xEA000000 | (((s32)(reach(tx_plain) - (cb + cn + 2))) & 0x00FFFFFF));
    e_cap = cap;                                             // v121: after all fixed code (v120-v121 put the VCOUNT
                                                             // block and the video helpers past the per-block cap)
    if (hi) {
        if (ovf) { hi = false; goto again; }                 // no room: in the arena, as before
        itcm_stub_end = cn;
        drain_wb();
        jita_stub_hi = (u32)(uintptr_t)(cb + cn);
        mirror_check();
        aused = 512;
    } else aused = cn;
    itcm_used = itcm_stub_end;
    pool_set();                                              // T146
    ring_lo = aused;
    evict_pos = RING_END;
    rd_n = 0;                                                // v150c: old copies gone with the ring
    DC_FlushRange(arena, aused * 4);
    IC_InvalidateRange(arena, aused * 4);
    jita_stats.flushes++;
}

// v149l: slot entry (tagged pointer e) now holds value v.
static inline void slot_note(u32 *e, u32 v, bool fresh)
{
    u32 h = slot_h(e), i = slot_hix[h];
    if (!fresh && i < nslots && slot_list[i] == e) { slot_tgt[i] = v; return; }
    if (!fresh && gba_xlnoslotc) return;                    // before v149l: an entry per slot only
    if (slot_nfree) i = slot_free[--slot_nfree];
    else if (nslots < XL_SLOTS) i = nslots++;
    else { slot_nocache = true; return; }
    slot_list[i] = e; slot_tgt[i] = v; slot_hix[h] = (u16)i;
}
// Only tier sources are patched. An arena source can have an overlapping
// promotion redirect. Bit 1 in slot_list identifies this static Thumb form.
GBA_NWTAIL __attribute__((noinline)) static void tier_edge(u32 *slot, const u32 *target)
{
    u32 *at = slot - 3;
    *at = target ? 0xEA000000 | ((((uintptr_t)target - (uintptr_t)(at + 2)) >> 2) & 0xFFFFFF)
                 : 0xE24FE004;  // sub lr, pc, #4
    DC_FlushRange(at, 4);
    IC_InvalidateRange(at, 4);
}
// Link an exit slot to block b (once per slot: NWRAM, out of the ITCM).
#define LENT_SEQ 6                      // v124: words of the due check at the start of every linked entry
GBA_NWS(xl_link) __attribute__((noinline)) static void xl_link(ablock_t *b, u32 pc, u32 t, u32 *link_slot, u32 *link_pcw, bool link_arm, bool seq)
{
    const u32 *lent = b->lent + (seq ? (b->fixed ? (s32)thumb_seq() : AX_SEQ) : 0);  // v124: a sequential exit skips the due check
    if (link_arm) {                                         // v61: ARM slot -> ARM block (not the MP2K mixer head)
        if (!t && !b->fixed && pc != m4a_o && pc != m4a_o + 8) {
            bool fresh = *link_slot == (u32)(uintptr_t)atx_exit;
            *link_slot = (u32)(uintptr_t)lent;
            slot_note((u32 *)((uintptr_t)link_slot | 1), (u32)(uintptr_t)lent, fresh);
        }
    } else if (!link_pcw || t) {                            // dynamic slot: Thumb targets only
        bool fresh = *link_slot == (u32)(uintptr_t)tx_exit;   // not in the list yet
        *link_slot = (u32)(uintptr_t)lent;
        if (link_pcw) {                                     // dynamic: the site's cache and the shared table
            *link_pcw = pc;
            // v151k: the shared table only for blocks that will not move (tier, SMC): entries
            // count tier hits only through the dispatcher (a 1024-entry table kept hot code in
            // the arena: Spiderman 3 arena +88 M est, tier -42 M).
            if (gba_xldtold || b->itcm || b->smc || !gba_xltier || !tier_base) dtab_put(pc, b->lent);
        }
        bool direct = !(astra_layout & 1) && !gba_astra_off && !link_pcw && tier_base &&
                      ((u32)(link_slot - tier_base) < tier_words || IN_POOL(link_slot)) &&
                      (uintptr_t)lent - (uintptr_t)(link_slot - 1) + 0x02000000u < 0x04000000u;
        if (direct) tier_edge(link_slot, lent);
        slot_note((u32 *)((uintptr_t)link_slot | (direct ? 2u : 0u)), (u32)(uintptr_t)lent, fresh);
    }
}

// v68: a block left with CPSR changed (next pc tagged with bit 0; it set brk):
// the new state, and true when an IRQ can be taken now (the chain stops; the
// interpreter's outer loop takes it, as after an interpreted CPSR write).
GBA_HOTREL static bool xl_cpsr_changed(   /* v151n: release ITCM (was NWRAM) */gba_t *g, u32 *t)
{
    g->brk = 1;                                             // as the interpreter's BX / MSR: leave its inner loop
    *t = (g->cpsr >> 5) & 1;
    return !(g->cpsr & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
}

// v151p: MSR CPSR from a block: gba_msr_cpsr, then 1 when the block must leave tagged as before
// (T changed, or an IRQ can be taken now: xl_cpsr_changed), 0: it goes on through a sequential
// link to pc + 4 (HBlank IRQ handlers switch mode once per IRQ: Justice League 69 k round trips).
u32 gba_xlmsrold;                       // A/B XLMSROLD: every MSR CPSR leaves tagged (before v151p)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlmsrold 0
#endif
// T125: CPSR := v with the bank change between user / system, IRQ and supervisor mode in line (gba_set_mode + the T and I bits).
static inline __attribute__((always_inline)) bool cpsr_sw(gba_t *g, u32 v)
{
    u32 a = g->cpsr & 0x1F, m = v & 0x1F;
    if (!((0x800D0001u >> m) & (0x800D0001u >> a) & 1)) return false;   // modes 0x10, 0x12, 0x13, 0x1F; T214: 0 (user bank)
    if (a != m) {
        u32 x = a - 0x12u < 2 ? a - 0x10 : 0, y = m - 0x12u < 2 ? m - 0x10 : 0;
        if (x != y) {
            g->bank_r13[x] = g->r[13]; g->bank_r14[x] = g->r[14]; g->bank_spsr[x] = g->spsr;
            g->r[13] = g->bank_r13[y]; g->r[14] = g->bank_r14[y]; g->spsr = g->bank_spsr[y];
        }
    }
    g->nzcv = v; g->cpsr = v; g->brk = 1;
    return true;
}
GBA_HOTREL static u32 xl_msr_go(gba_t *g, u32 v, u32 op)
{
    u32 c = g->cpsr;
    if ((c & 0x1F) != 0x10) {                                // T125: not from user mode, T as before
        u32 k = op & 0x10000 ? 0xFF : 0, o = (c & 0x0FFFFFFFu) | (g->nzcv & 0xF0000000u);
        if (op & 0x20000) k |= 0xFF00;
        if (op & 0x40000) k |= 0xFF0000;
        if (op & 0x80000) k |= 0xFF000000;
        u32 w = (o & ~k) | (v & k);
        if (!((w ^ c) & 0x20) && cpsr_sw(g, w))
            return !(w & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
    }
    u32 t0 = g->cpsr & 0x20;
    gba_msr_cpsr(g, v, op);
    if ((g->cpsr & 0x20) != t0) return 2;               // T changed: the interpreter counts a refill (taken_)
    return !(g->cpsr & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF);
}

// v151u: the BIOS IRQ return (0x138 ldmfd sp!, {r0-r3, r12, lr}; 0x13C subs pc, lr, #4)
// inside the chain, as gba_cpu.c bios_irq_fast does it from gba_run (same state, the same
// time c, 2 instructions): an IRQ handler's exit to 0x138 went back to gba_run (Jimmy
// Neutron ~230 per frame). Only when the return ends before the event (rem: cycles left),
// the stack is in IWRAM without wrap and it branches; else 0 (as before: gba_run).
// Returns c (0: not done); *npc: where it goes on.
u32 gba_xlirqret_old;                   // A/B XLIRQRETOLD: the IRQ return in gba_run (before v151u)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlirqret_old 0
#endif
u32 gba_xlswiold GBA_DTCMB;             // A/B XLSWIOLD: a waiting SWI in the chain goes to the interpreter (before v153a)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlswiold 0
#endif
u32 gba_xl_swiwait(gba_t *g, u32 pc, u32 op, u32 *x);   // gba_cpu.c
extern u32 gba_wait_pc;                 // T93: head of the known wait loop (gba_cpu.c wait_go), 1: none
u32 gba_t24_off GBA_DTCMB;              // A/B T24: 2 = the waiting SWI after an IRQ return only after get_block (before)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_t24_off 0
#endif
// The Thumb opcode at pc (RAM without mirror bits, or ROM, as src_ptr / rom_thumb); 0: not readable here.
static inline __attribute__((always_inline)) u32 xl_op16(const gba_t *g, u32 pc)
{
    u32 r = pc >> 24;
    const u8 *p = NULL;
    if (r >= 8) {
        u32 o = pc & 0x01FFFFFE;
        if (o + 2 <= g->rom_size) p = g->rom ? g->rom + o : (g->rom_pages[o >> 16] ? g->rom_pages[o >> 16] + (o & 0xFFFF) : NULL);
    } else if (r == 3) { if (!(pc & 0x00FF8000)) p = g->iwram + (pc & 0x7FFE); }
    else if (!(pc & 0x00FC0000)) p = g->ewram + (pc & 0x3FFFE);
    return p ? *(const u16 *)p : 0;
}
GBA_HOTREL static u32 xl_irq_ret(gba_t *g, s32 rem, u32 *npc)
{
    u32 start = g->r[13];
    if ((start >> 24) != 3 || (start & 0x7FFF) > 0x7FE8) return 0;
    u32 sp = g->spsr, t = sp & 0x20, ret = *(const u32 *)(const void *)&g->iwram[(start + 20) & 0x7FFC] - 4;
    u32 pc = t ? ret & ~1u : ret & ~3u, hr = (pc >> 24) & 15;
    if (!t && pc == 0x140) return 0;
    u32 sb = g->ts32[0], fx = sb > 1 ? sb - 1 : 0;
    u32 c = g->tn32[3] + 5 * g->ts32[3] + 1 + fx
          + sb + (t ? g->tn16[hr] + g->ts16[hr] : g->tn32[hr] + g->ts32[hr]) - 1;
    if ((s32)(2 + c) >= rem) return 0;
    g->r[13] = start + 24;
    const u32 *w = (const u32 *)(const void *)&g->iwram[start & 0x7FFC];
    g->r[0] = w[0]; g->r[1] = w[1]; g->r[2] = w[2]; g->r[3] = w[3]; g->r[12] = w[4]; g->r[14] = w[5];
    g->r[15] = ret;
    if (!cpsr_sw(g, sp)) { g->nzcv = sp; gba_set_mode(g, sp & 0x1F); g->cpsr = sp; }   // sets brk (as bios_irq_fast)
    g->bios_last = 0xE55EC002;
    *npc = pc;
    return c;
}

typedef u32 (*ablock_fn)(gba_t *g);
typedef u32 (*tentry_fn)(gba_t *g, u32 *code);
static u32 exit_pc[16], exit_n[16];
static u8 xl_epoch GBA_DTCMB;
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
#define XV_BK 28                                    // T31: bank_r13..usr_r8_12 (static: no DEV stack growth)
static u32 xv_bk[XV_BK], p_bk[XV_BK];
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

// T196: a block that lost its table entry (a third key in its 2-way set) keeps its code, and the links to it stay good until its memory
// goes. When it crosses an edge of an evicted chunk nothing knows its size: links to its entry on the other side stayed (Colin McRae,
// a9sim with a small tier). So a chunk also undoes the links into and out of one block length on both sides; they are made again when used.
static u32 ev_margin __attribute__((section(".late9.d")));
// T208: the next slot from i whose place or target may lie in [lo, lo + n bytes) (a free index with an old target too: the caller tests).
__attribute__((long_call, noinline, section(".twl.text"), target("arm"), optimize("O2"))) static u32 slots_next4(u32 i, u32 end, u32 lo, u32 n)   // T336: four slots per step
{
    const u32 *l = (const u32 *)(const void *)slot_list + i, *t = slot_tgt + i; s32 c = (s32)((end - i) & ~3u); const u32 e4 = i + (u32)c;
    // carry set = no word in the range; c = -4 at the end of the list, so i = e4 - c - 4 in both cases
    __asm__ volatile("1: subs %[c], %[c], #4\n bmi 2f\n"
        " ldmia %[l]!, {r4-r7}\n sub r4, r4, %[lo]\n sub r5, r5, %[lo]\n sub r6, r6, %[lo]\n sub r7, r7, %[lo]\n"
        " cmp r4, %[n]\n cmpcs r5, %[n]\n cmpcs r6, %[n]\n cmpcs r7, %[n]\n bcc 2f\n"
        " ldmia %[t]!, {r4-r7}\n sub r4, r4, %[lo]\n sub r5, r5, %[lo]\n sub r6, r6, %[lo]\n sub r7, r7, %[lo]\n"
        " cmp r4, %[n]\n cmpcs r5, %[n]\n cmpcs r6, %[n]\n cmpcs r7, %[n]\n bcs 1b\n2:\n"
        : [c] "+r" (c), [l] "+r" (l), [t] "+r" (t) : [lo] "r" (lo), [n] "r" (n) : "r4", "r5", "r6", "r7", "cc", "memory");
    i = e4 - (u32)c - 4;
    for (l = (const u32 *)(const void *)slot_list + i, t = slot_tgt + i; i < end; i++, l++, t++) if (*l - lo < n || *t - lo < n) break;
    return i;
}
__attribute__((noinline, section(".late9"), target("arm"), optimize("O2"))) static u32 slots_next(u32 i, u32 end, u32 lo, u32 n)
{
    __asm__ volatile("b 1f\n .space 76\n 1:"); return slots_next4(i, end, lo, n);
}
__attribute__((noinline, section(".latez"))) static void dtb_drop(const u32 *lo, const u32 *hi) { gw_drop(lo, hi); dtb_op((u32)(uintptr_t)(lo - ev_margin), NULL, hi + ev_margin); }
static void slots_evict(const u32 *lo, const u32 *hi)
{
    if (xg) gba_bus_fix(xg);                                 // v109: before the code of a pending bus_site goes
    dtb_drop(lo, hi);                                        // T239: gw_drop, and dtab_b
    lo -= ev_margin; hi += ev_margin;                        // T196
    for (u32 i = 0; i < DT_N; i++) {                                // shared dynamic-exit table: entries into the range go
        const u32 *t = (const u32 *)(uintptr_t)dtab[2 * i + 1];
        if (t >= lo && t < hi) { dtab[2 * i] = 1; dtab[2 * i + 1] = 0; }
        if (i >= 256) continue;
        const u32 *ta = (const u32 *)(uintptr_t)dtab_a[2 * i + 1];
        if (ta >= lo && ta < hi) { dtab_a[2 * i] = 1; dtab_a[2 * i + 1] = 0; }
        if (!gba_xlnoxlink) {                                       // release: links off (compiled out)
            const u32 *tx = (const u32 *)(uintptr_t)dtab_x[2 * i + 1];
            if (tx >= lo && tx < hi) { dtab_x[2 * i] = 1; dtab_x[2 * i + 1] = 0; }
        }
    }
    const bool all = slot_nocache || gba_xlnoslotc;
    for (u32 i = 0; i < nslots; i++) {
        if (!all && (i = slots_next(i, nslots, (u32)(uintptr_t)lo, (u32)(uintptr_t)hi - (u32)(uintptr_t)lo)) >= nslots) break;   // T208
        u32 *e = slot_list[i];
        if (!e) continue;                                           // a free index
        bool arm = (uintptr_t)e & 1;                                // v61: an ARM slot (unlinked: atx_exit)
        u32 *sl = (u32 *)((uintptr_t)e & ~(uintptr_t)3);
        bool drop = sl >= lo && sl < hi;                            // the slot itself goes
        if (!drop) {
            u32 c = all ? *sl : slot_tgt[i];
            const u32 *t = (const u32 *)(uintptr_t)c;
            if (t >= lo && t < hi) {                                // its target goes: unlink
                if (all || *sl == c) {
                    if ((uintptr_t)e & 2) tier_edge(sl, NULL);
                    *sl = (u32)(uintptr_t)(arm ? atx_exit : tx_exit);
                }
                drop = true;                                        // (else an old entry: the slot's newer one stays)
            } else if (all) slot_tgt[i] = c;
        }
        else {
            // T195: the code that goes can still run: a block that the sampler marked for a move (samp_promote, pool_sample) is made
            // again at its next entry, but when the game changed its code before that, the old copy is kept as a variant (xv_find) and
            // comes back. Its links were no longer in this list, and jumped into evicted code (Colin McRae, a9sim).
            u32 un = (u32)(uintptr_t)(arm ? atx_exit : tx_exit);
            if (*sl != un) { if ((uintptr_t)e & 2) tier_edge(sl, NULL); *sl = un; }
        }
        if (drop) { slot_list[i] = NULL; slot_free[slot_nfree++] = (u16)i; }
    }
}

// v150c (PLAN P2.6): a moved ROM block's old arena copy jumps to its tier copy. Links into the old
// copy enter at lent[0] (due check) or lent[LENT_SEQ] (sequential exit); both entries are rewritten:
//   lent[0] ldr pc, [pc, #-4]   lent[1] new lent   lent[2] new lent + LENT_SEQ words
//   lent[6] ldr pc, [pc, #-24]  (reads lent[2])
// The 4 old words are kept: a tier reset puts them back (the old copy runs its own code again, as
// with TMKEEP 1 without redirect); a ring eviction of the old copy drops its record (its links are
// undone there, slots_evict). No room in the list: links kept without redirect (TMKEEP 1 path).
#define RD_N 1024                       // 20 KB main RAM; 256 was full in 23 of 59 ROMs (a9lib v150c)
static struct { u32 *at; u32 w[4]; } rd_list[RD_N];
_Static_assert(LENT_SEQ == 6, "redirect: ldr pc, [pc, #-24] reads lent[2] from lent[6]");
#define RD2 (short_due() ? thumb_seq() : 2)    // T139: the word of the sequential entry
static bool rd_make(u32 *o, const u32 *n)
{
    if (rd_n >= RD_N) return false;
    uintptr_t d = (uintptr_t)n - (uintptr_t)(o + 2);
    if (short_due() && d + 0x02000000u >= 0x04000000u) return false;
    rd_list[rd_n].at = o;
    rd_list[rd_n].w[0] = o[0]; rd_list[rd_n].w[1] = o[1]; rd_list[rd_n].w[2] = o[RD2]; rd_list[rd_n].w[3] = o[LENT_SEQ];
    rd_n++; rd_made++;
    if (short_due()) {
        // Both entries have the same relative displacement. Keep the
        // destination in word 1 for rd_untarget, never touch a body word.
        o[0] = o[RD2] = 0xEA000000 | ((d >> 2) & 0xFFFFFF);
        o[1] = (u32)(uintptr_t)n;
    } else {
        o[0] = 0xE51FF004; o[1] = (u32)(uintptr_t)n; o[2] = (u32)(uintptr_t)(n + LENT_SEQ); o[LENT_SEQ] = 0xE51FF018;
    }
    DC_FlushRange(o, (LENT_SEQ + 1) * 4);
    IC_InvalidateRange(o, (LENT_SEQ + 1) * 4);
    return true;
}
static void rd_restore_all(void)
{
    for (u32 i = 0; i < rd_n; i++) {
        u32 *o = rd_list[i].at;
        o[0] = rd_list[i].w[0]; o[1] = rd_list[i].w[1]; o[RD2] = rd_list[i].w[2]; if (!short_due()) o[LENT_SEQ] = rd_list[i].w[3];
        DC_FlushRange(o, (LENT_SEQ + 1) * 4);
        IC_InvalidateRange(o, (LENT_SEQ + 1) * 4);
    }
    rd_n = 0;
}
// v150e: tier chunk [lo, hi) goes: old copies that jump into it run their own code again.
static void rd_untarget(const u32 *lo, const u32 *hi)
{
    for (u32 i = 0; i < rd_n; ) {
        u32 *o = rd_list[i].at;
        const u32 *t = (const u32 *)(uintptr_t)o[1];             // its tier target (lent[1])
        if (t >= lo && t < hi) {
            o[0] = rd_list[i].w[0]; o[1] = rd_list[i].w[1]; o[RD2] = rd_list[i].w[2]; if (!short_due()) o[LENT_SEQ] = rd_list[i].w[3];
            DC_FlushRange(o, (LENT_SEQ + 1) * 4);
            IC_InvalidateRange(o, (LENT_SEQ + 1) * 4);
            rd_list[i] = rd_list[--rd_n];
        } else i++;
    }
}
__attribute__((long_call, noinline)) static void rd_drop(const u32 *lo, const u32 *hi)   // main RAM (ensure_room inlines into ITCM get_block)
{
    for (u32 i = 0; i < rd_n; )
        if (rd_list[i].at + LENT_SEQ >= lo && rd_list[i].at < hi) rd_list[i] = rd_list[--rd_n]; else i++;
}

// T263: a translation, and where its code starts (apos).
#if !defined(ODSI_DEV) && !defined(XLB_HOST)
static u32 io_rf __attribute__((section(".twl.bss")));
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) static void io_rearm(const gba_t *g)      // T343
{
    if (io_idle <= 4096 || g->frames == io_rf) return;
    io_rf = g->frames; io_idle = 4096 - 64; *io_word = (u32)(uintptr_t)io_trap;
}
#else
#define io_rearm(g) ((void)0)
#endif
static __attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) bool xtr2(gba_t *g, u32 key, ablock_t *b, u32 to_itcm)
{
    io_rearm(g);
    bool ok = xtranslate(g, key, b, to_itcm);
    if (ok && b->code && (u32)(b - atab) < A_N) {
        const u32 *c = b->code;
        apos[b - atab] = b->nsrc ? 0xFFFF : (u32)(c - arena) < A_ARENA_WORDS ? (u16)((u32)(c - arena) >> 6) : (u32)(c - tier_base) < tier_words ? (u16)(0x4000 + ((u32)(c - tier_base) >> 6)) : 0xFFFF;
    }
    return ok;
}
static __attribute__((long_call, noinline, section(".latez"))) bool xtr(gba_t *g, u32 key, ablock_t *b, u32 to_itcm)      // T343: old place and size (filler)
{
    bool ok = xtr2(g, key, b, to_itcm);
    __asm__ volatile("b 1f\n .space 112\n .balign 4\n1:");
    return ok;
}
// Room for one more block at aused: evict the oldest chunk(s) ahead.
u32 gba_xlevold;                        // A/B XLEVOLD: ring chunks do not grow to a straddling block's end (before v151i: stale links)
#if defined(ARM9) && !defined(ODSI_DEV)
#define gba_xlevold 0
#endif
// T335: one pass over apos: the entries with a place in [lo, lo + n] and those with FFFFh go to ap_ix. Returns their number (> AP_MAX: too many, read all).
#define AP_MAX 2048
static u16 ap_ix[AP_MAX] __attribute__((section(".twl.bss")));
_Static_assert(A_N % 16 == 0, "ap_list: 16 entries per step");
__attribute__((long_call, noinline, section(".twl.text"), target("arm"), optimize("O2"))) static u32 ap_list(u32 lo, u32 n)
{
    const u32 *w = (const u32 *)(const void *)apos; u32 k = 0;
#define AP1(x, j) { u32 v_ = (x); if (__builtin_expect(v_ - lo <= n || v_ == 0xFFFF, 0)) { if (k < AP_MAX) ap_ix[k] = (u16)(i + (j)); k++; } }
#define AP2(j) { u32 q = w[(j) / 2]; AP1(q & 0xFFFF, j) AP1(q >> 16, (j) + 1) }
    for (u32 i = 0; i < A_N; i += 16, w += 8) { AP2(0) AP2(2) AP2(4) AP2(6) AP2(8) AP2(10) AP2(12) AP2(14) }
#undef AP1
#undef AP2
    return k;
}
// The blocks in the chunk go; its end, grown to the end of a block (to the last one: the caller calls again after a change, that call has nothing to do).
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("O2"))) static const u32 *ring_sweep2(const u32 *clo, const u32 *chi)
{
    static const u32 *done __attribute__((section(".twl.bss")));
    const u32 *was = done; done = NULL;
    if (was == chi) return chi;
    const u32 *in = chi, *win = chi;
    const u32 ql = AP_LO(clo, arena, 0), qn = AP_N(chi + 2 * BLOCK_MAX_WORDS, arena, 0, ql);   // the entry can be behind the start; chi can grow
    const u32 k = ap_list(ql, qn), n = k > AP_MAX ? A_N : k;
    for (bool grew = true; grew; ) {
        grew = false;
        for (u32 j = 0; j < n; j++) {
            ablock_t *b = &atab[k > AP_MAX ? j : ap_ix[j]];
            if (!b->code) continue;
            const u32 *c = (b->lent && b->lent < b->code) ? b->lent : b->code;   // block start (Thumb: linked entry first; ARM: it is at the end)
            if (c < chi && c + b->nwords > clo && c >= arena + ring_lo) {
                if (c + b->nwords > chi && !gba_xlevold) { chi = c + b->nwords; grew = true; }
                b->code = NULL; b->lent = NULL; b->hits = 0; jita_stats.evicted++;
            }
        }
    }
    if (chi != in && (u32)(chi - win) <= BLOCK_MAX_WORDS) done = chi;    // grown more than the list holds: the next call reads again
    return chi;
}
static __attribute__((long_call, noinline, section(".latez"))) const u32 *ring_sweep(const u32 *clo, const u32 *chi)   // T335: old place and size (filler)
{
    chi = ring_sweep2(clo, chi); __asm__ volatile("b 1f\n .space 210\n 1:"); return chi;
}
static void ensure_room(void)
{
    while (evict_pos - aused < BLOCK_MAX_WORDS) {
        if (evict_pos >= RING_END) { aused = ring_lo; evict_pos = ring_lo; }   // wrap
        u32 lo = evict_pos, hi = lo + EVICT_CHUNK;
        if (hi > RING_END) hi = RING_END;
        const u32 *clo = arena + lo, *chi = arena + hi;
        // Every block that overlaps the chunk (a block that starts before it
        // and ends inside it would run overwritten code: DSi crash, 1q).
        // v151i: and the chunk grows to the end of a block that runs past it: else
        // links to that block's entries past the chunk end (ARM: at the block end)
        // stay, and its body inside the chunk is overwritten (a9sim NFSU2 TIERHITS 8:
        // a stale tier link into a reused body; DSi v151g DBZ Taiketsu [E] crash).
        for (bool grew = true; grew; ) {
            grew = false;
            for (u32 v = 0; v < XV_N; v++)                            // T195: also to the end of a saved translation
                if (xvar[v].code && xvar[v].code < chi && xvar[v].code + xvar[v].nwords > chi) { chi = xvar[v].code + xvar[v].nwords; grew = true; }
            const u32 *e = ring_sweep(clo, chi);
            if (e != chi) { chi = e; grew = true; }
        }
        hi = (u32)(chi - arena);
        for (u32 v = 0; v < XV_N; v++)                                // saved translations in the chunk go too
            if (xvar[v].code && xvar[v].code < chi && xvar[v].code + xvar[v].nwords > clo) { xvar[v].code = NULL; xvar[v].key = 0; }
        rd_drop(clo, chi);
        ev_margin = BLOCK_MAX_WORDS;
        slots_evict(clo, chi);
        ev_margin = 0;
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
static u32 lk_n[9];
static u32 rk_n[8], rk_pc[32], rk_c[32];                         // DEV: run exits by kind (GBA_JITA_RUNK) and top exit pcs of slot-less runs                                              // DEV: slot exits: no target entry, list full, ARM dyn, dyn new, dyn retarget, static
#endif
// Translate a hot ring block again into the NWRAM tier (same code). Failure
// or no room: the ring copy stays (itcm = 2: no more tries). Links to and in
// the old copy are undone (they link again to the new one).
// Tier full: forget its blocks (they come back through the ring, and the hot
// ones move again), so a finished phase (title screen) does not hold it.
// T146: all pool blocks go (as a tier chunk in tier_room).
#define POOL_FN __attribute__((long_call, noinline, section(".late9"), target("thumb"), optimize("Os")))
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) static void pool_flush2(void)
{
    const u32 *lo = pool_base, *hi = pool_base + pool_n;
    const u32 k = ap_list(0xFFFF, 0);                        // T334: not in the arena or the tier: pool or RAM code (was: the whole table, 1.8 M cycles)
    for (u32 j = 0, n = k > AP_MAX ? A_N : k; j < n; j++) {
        ablock_t *t = &atab[k > AP_MAX ? j : ap_ix[j]];
        if (t->itcm == 3) { t->code = NULL; t->lent = NULL; t->hits = 0; t->itcm = 0; }
    }
    for (u32 v = 0; v < XV_N; v++) if (xvar[v].code && xvar[v].code >= lo && xvar[v].code < hi) { xvar[v].code = NULL; xvar[v].key = 0; }
    rd_untarget(lo, hi);
    slots_evict(lo, hi);
    pool_used = 0; pool_miss = 0; pool_flushes++;
    jita_stats.flushes++;
}
// T334: at its old place with its old size (filler), so the code behind it stays in its cache sets.
POOL_FN static void pool_flush(void) { if (pool_n && pool_used) pool_flush2(); __asm__ volatile("b 1f\n .space 128\n 1:"); }
// As a ring eviction: links into and in it undone, flushes++ tells
// xlate_enter that a pending link slot may be gone. Veneers stay.
static void tier_reset(void)
{
    pool_flush();                                            // T146
    for (u32 i = 0; i < A_N; i++) {
        ablock_t *t = &atab[i];
        if (t->itcm == 1 && t->code) { t->code = NULL; t->lent = NULL; t->hits = 0; }
        t->itcm = 0;
    }
    rd_restore_all();                   // v150c: old arena copies run their own code again
    slots_evict(tier_base, tier_base + tier_words);
    tier_used = TIER_FIRST;
    tier_evpos = tier_words;
    tier_full = 0;
    tier_resets++;
    jita_stats.flushes++;
}

// v150e: the tier as a ring (as the arena ring, ensure_room): room for one more block at tier_used,
// evicting the oldest tier chunk(s) ahead. Was: forget the whole tier when full (tier_reset), which
// cost a full re-translation (twice: ring, then tier) of the hot code: a9lib v150d TIERHITS 16, ROMs
// with a new reset +4.5 % est, the others -2.2..-9 %.
#ifndef XL_LATEMUL
#define XL_LATEMUL 4
#endif
#define TIER_CHUNK 8192                 // words (32 KB; the tier: 114,688 words)
// T196: after the first pass the chunk that goes is the one with the fewest PC samples, not the oldest: the first chunks hold the
// main loop as often as the start code. tsc: samples per chunk (halved at each choice); the last chunks filled stay (few samples yet).
__attribute__((section(".late9"), noinline)) static u32 tier_pick(void)
{
    u32 n = tier_words / TIER_CHUNK, best = 0, bs = ~0u;
    for (u32 c = 0; c < n; c++) {
        bool recent = c + 1 == (tsc_hist & 255) || c + 1 == ((tsc_hist >> 8) & 255) || c + 1 == ((tsc_hist >> 16) & 255);
        if (!recent && tsc[c] < bs) { bs = tsc[c]; best = c; }
        tsc[c] >>= 1;
    }
    tsc_hist = tsc_hist << 8 | (best + 1);
    return best ? best * TIER_CHUNK : TIER_FIRST;
}
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("O2"))) static void tier_room2(void)
{
    while (tier_evpos - tier_used < BLOCK_MAX_WORDS) {
        if (tier_full) tier_used = tier_evpos = tier_pick();
        else if (tier_evpos >= tier_words) {                     // the first time full
            tier_full = 1;
            if (!gba_xltiernoadapt && tier_late < 256) tier_late *= XL_LATEMUL;
            tier_hits = tier_late;   // v150i: hot code > tier: move less
            tier_used = tier_evpos = tier_pick();
        }
        u32 lo = tier_evpos, hi = tier_full ? (lo / TIER_CHUNK + 1) * TIER_CHUNK : lo + TIER_CHUNK;
        if (hi > tier_words) hi = tier_words;
        const u32 *clo = tier_base + lo, *chi = tier_base + hi;
        const u32 *wlo = clo, *whi = chi; u32 k = ap_list(AP_LO(clo, tier_base, 0x4000), AP_N(chi + BLOCK_MAX_WORDS, tier_base, 0x4000, AP_LO(clo, tier_base, 0x4000)));
    grow:
        if ((u32)(wlo - clo) > BLOCK_MAX_WORDS || (u32)(chi - whi) > BLOCK_MAX_WORDS) {   // T335: grown more than the list holds
            wlo = clo; whi = chi; k = ap_list(AP_LO(clo, tier_base, 0x4000), AP_N(chi + BLOCK_MAX_WORDS, tier_base, 0x4000, AP_LO(clo, tier_base, 0x4000)));
        }
        for (u32 j = 0, n = k > AP_MAX ? A_N : k; j < n; j++) {
            ablock_t *t = &atab[k > AP_MAX ? j : ap_ix[j]];
            if (!t->code) continue;                              // T195: by address: a block that pool_sample marked for a move (itcm 0) is here too, and stayed in the table
            const u32 *c = (t->lent && t->lent < t->code) ? t->lent : t->code;
            if (c < chi && c + t->nwords > clo) {
                bool grew = false;
                if (c < clo) { clo = c; grew = true; }        // T196: a block that starts in the chunk before (not evicted: any order): its entries too
                else if (c + t->nwords > chi && !gba_xlevold) { chi = c + t->nwords; grew = true; }   // v151i: as ensure_room: to the block end, scan again
                t->code = NULL; t->lent = NULL; t->hits = 0; t->itcm = 0; jita_stats.evicted++;
                if (grew) goto grow;
            }
        }
        for (u32 v = 0; v < XV_N; v++)                                // T195: to the end of a saved translation (ensure_room too)
            if (xvar[v].code && xvar[v].code < chi && xvar[v].code >= tier_base && xvar[v].code + xvar[v].nwords > clo) {
                const u32 *c = xvar[v].code, *e = c + xvar[v].nwords;
                if (c < clo) { clo = c; goto grow; }
                if (e > chi) { chi = e; goto grow; }
            }
        hi = (u32)(chi - tier_base);
        for (u32 v = 0; v < XV_N; v++)                                // T95: saved translations in the chunk go too
            if (xvar[v].code && xvar[v].code < chi && xvar[v].code + xvar[v].nwords > clo) { xvar[v].code = NULL; xvar[v].key = 0; }
        ev_margin = BLOCK_MAX_WORDS;
        rd_untarget(clo - BLOCK_MAX_WORDS, chi + BLOCK_MAX_WORDS);
        slots_evict(clo, chi);
        ev_margin = 0;
        tier_evpos = hi;
        tier_chunks++;
        { extern u32 gba_pre_restart; if (RING_END - aused > A_ARENA_WORDS / 4) gba_pre_restart = 1; }   // T339: what goes here is made again in idle time
        jita_stats.flushes++;
    }
}

__attribute__((long_call, noinline)) static void tier_room(void) { tier_room2(); __asm__ volatile("b 1f\n .space 528\n 1:"); }   // T335: old place and size (filler)

// v150b (PLAN P2.6): a moved ROM block keeps the links into its old arena copy. The old copy stays
// valid code (ROM never changes) until ensure_room evicts its ring chunk; slots_evict unlinks it
// then. Tier blocks never link to arena blocks (v126), so only arena code still reaches the old
// copy. RAM blocks: unlink now (an SMC flush finds only the new copy). The full scan (768 dynamic
// exits + every link slot) cost 1.8 % of est at 0-3 moves per frame (KNOWLEDGE F31).
// TMKEEP 0: scan on every move (v150a and before). Release knob (same-binary A/B).
u32 gba_xltmkeep = 2;                   // v150c: 2 = also redirect the old copy's entries to the tier copy
__attribute__((long_call, noinline)) static void tier_move(gba_t *g, u32 key, ablock_t *b)
{
    bool pool = b->hits >= POOL_MARK, re = !pool && b->hits >= RE_MARK;   // T147, T149 (pool_sample)
    if (!pool && !gba_xltierreset && tier_evpos - tier_used < BLOCK_MAX_WORDS) tier_room();   // v150e: ring
    if (tier_words - tier_used < BLOCK_MAX_WORDS && gba_xltierreset) {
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
    bool ok = xtr(g, key & ~XL_CAREFUL, b, pool ? 3 : 1);
    g->phase = ph;
    xl_careful = false;
    if (pool) {
        if (!ok || !b->code) { *b = old; b->itcm = 1; b->hits = 0; return; }   // the tier copy stays
        b->mru = old.mru; b->key = old.key;
        pool_moved++;
        return;
    }
    if (!ok || !b->code) { *b = old; b->itcm = 2; return; }
    if (re) { b->mru = old.mru; b->key = old.key; return; }  // the old copy: unlinked already
    if (old.careful) { b->careful = 1; b->lent = NULL; }   // never a link target
    b->mru = old.mru;                                        // set[0]: the way-use bit
    b->key = old.key;
    u32 kr = (key & ~XL_CAREFUL) >> 24;
    bool rom = kr >= 8 && kr <= 0xD;
    if (!gba_xltmkeep || !rom) slots_evict(olo, olo + old.nwords);   // RAM (or other) source: unlink now
    else if (gba_xltmkeep >= 2 && old.lent && !old.careful && b->lent && b->itcm == 1
             && old.lent + LENT_SEQ < olo + old.nwords)
        (void)rd_make((u32 *)old.lent, b->lent);                    // no record room: links kept (TMKEEP 1)
    tier_moved++;
}
#ifdef ODSI_DEV
// DEV: the block whose code covers host address h (key, 0: none); *start = its first word.
u32 jita_block_at(u32 h, u32 *start)
{
    *start = 0;
    if (!atab) return 0;
    for (u32 i = 0; i < A_N; i++) {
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
    for (u32 i = 0; i < A_N; i++) {
        ablock_t *b = &atab[i];
        b->smc = 0;
        if (b->bad == 9) { b->bad = 0; b->hits = 0; g->xl_hot[xl_slot(b->key)] = 0; }
    }
    smc_marked = 0;
}

void jita_tier_log(void)
{
    if (gba_xltier) TRAPLOG("GBA_TIER", "on=%d used_words=%lu of=%lu moved=%lu resets=%lu veneers=%lu redirects=%lu live=%lu chunks=%lu hits=%lu qs_bad=%lu pool=%lu/%lu pmoved=%lu pflush=%lu", tier_base != NULL,
                            (unsigned long)tier_used, (unsigned long)tier_words, (unsigned long)tier_moved, (unsigned long)tier_resets,
                            (unsigned long)tier_nven, (unsigned long)rd_made, (unsigned long)rd_n, (unsigned long)tier_chunks, (unsigned long)tier_hits, (unsigned long)qs.bad,
                            (unsigned long)pool_used, (unsigned long)pool_n, (unsigned long)pool_moved, (unsigned long)pool_flushes);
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
    // T95: tier copies too (tier_room drops the records of an evicted chunk): Driver 2, Star Wars and
    // Doom 2 patch their inner loops, and every variant stayed in main RAM (3-13 % of the time).
    if (!b->code || b->itcm == 2 || (b->lent && b->lent < b->code) || !b->nsrc || gba_xlnovar) return;
    u32 s = XV_N;
    for (u32 v = 0; v < XV_N; v++) if (!xvar[v].code) { s = v; break; }
    if (s == XV_N) { s = xvar_rr; xvar_rr = (xvar_rr + 1) & (XV_N - 1); }
    xvar[s].key = b->key; xv_tag[s] = (u8)XV_TAG(b->key); xv_take(&xvar[s], b); xvar[s].hits = b->hits;
    xvar_saves++;
}
// v142: source compare with the immediates masked that THIS copy masked
// (its mask follows the page generations): a copy made before a word was
// marked has that immediate as a constant in its code, so it must compare whole.
// T214: four words per step. The copy holds a masked immediate as 0, so a word that is equal is equal under the mask too.
__attribute__((noinline, target("arm"), optimize("O2"))) static u32 vimm_cmp(const u32 *src, const u32 *cp, u32 nw)
{
    const u32 *m = cp + nw + 3, *s = src;
    for (u32 i = 0; i < nw; i += 4, s += 4, cp += 4) {           // up to 3 words over the end: the generations; not compared below
        if (i + 4 <= nw && !((s[0] ^ cp[0]) | (s[1] ^ cp[1]) | (s[2] ^ cp[2]) | (s[3] ^ cp[3]))) continue;
        for (u32 k = 0; k < 4 && i + k < nw; k++) {
            u32 d = s[k] ^ cp[k];
            if (d && ((d & ~0xFFFu) || !vbit(m, i + k))) return d;
        }
    }
    return 0;
}
// A saved translation of b->key made from the current source: swapped with
// b's (b then holds it). src: the current source (word aligned).
GBA_NWS(xv_find) __attribute__((noinline)) static bool xv_find(ablock_t *b, const u32 *src)
{
    if (gba_xlnovar) return false;
    u32 key = b->key;
    u32 pat = XV_TAG(key) * 0x01010101u;
    for (u32 v = 0; v < XV_N; v++) {
        if (!(v & 3)) {                                          // T208: four tags at once: none equal: the next four
            u32 w = *(const u32 *)__builtin_assume_aligned(&xv_tag[v], 4) ^ pat;
            if (!((w - 0x01010101u) & ~w & 0x80808080u)) { v += 3; continue; }
        }
        if (xv_tag[v] != (u8)pat) continue;
        ablock_t *x = &xvar[v];
        if (x->key != key || !x->code) continue;
        u32 nw = (x->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, d = 0;
        if (!(key & 1) && !gba_vimm1 && (x->src[nw + 3] | x->src[nw + 4])) d = vimm_cmp(src, x->src, nw);   // T8a: this copy's masked immediates
        else for (u32 i = 0; i < nw && !d; i++) d = src[i] ^ x->src[i];
        if (d) continue;
        ablock_t tmp = *b;
        xv_take(b, x); b->hits = x->hits;                       // T95: tier hits per variant
        if (tmp.code && tmp.itcm != 2 && !(tmp.lent && tmp.lent < tmp.code)) { xv_take(x, &tmp); x->hits = tmp.hits; } else { x->key = 0; x->code = NULL; }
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
// T103: a block was compared with its source: the current page generations go into its linked entry.
GBA_NWS(xv_miss) __attribute__((noinline)) static void gw_code(ablock_t *b, const u32 *gw, u32 np)
{
    if (!b->lent) return;
    u32 at = (b->lent < b->code ? b->lent : b->code)[b->nwords - 1];   // the block's last word: 3 x 10 bits
    for (u32 k = 0; k < np; k++, at >>= 10) {
        u32 *w = b->lent + (at & 1023);
        if ((u8)*w == (u8)gw[k]) continue;
        *w = (*w & ~255u) | (u8)gw[k];
        DC_FlushRange(w, 4);
        IC_InvalidateRange(w, 4);
    }
}
// T146: a block that changes now and then stays translated: at most one more translation per 4 frames in all (8 saved up).
// Doom 2 03003b18: its first word has two values; translations lost with evicted chunks were counted as changes, and the
// loop (220 instructions, 52 passes per frame) stayed in the interpreter until the next sweep: +8 % of the time, by chance.
static u32 smc_tok, smc_tok_at;
__attribute__((long_call, noinline, section(".late9"), target("thumb"), optimize("Os"))) static bool smc_token(void)
{
    u32 f = xg ? (u32)xg->frames : 0, d = (f - smc_tok_at) / 4;
    if (f < smc_tok_at) { smc_tok_at = f; d = 0; }               // a new run
    if (d) { smc_tok_at += 4 * d; smc_tok = smc_tok + d > 8 ? 8 : smc_tok + d; }
    if (!smc_tok) return false;
    smc_tok--;
    return true;
}
GBA_NWS(xv_miss) __attribute__((noinline)) static int xv_miss(ablock_t *b, const u32 *src, u32 pc0, u32 p0)
{
    u32 key = b->key;
    u32 nwa = (b->nsrc + 3) / 4;                                 // (ARM)
    if (xv_find(b, src)) {                                       // T214: b's own masked immediates: compared in get_block
        u32 nw2 = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, np2 = rpage(pc0 + b->nsrc - 1) - p0 + 1;
        if (rm_ok && !gba_xlnowg && np2 <= 3) { for (u32 k = 0; k < np2; k++) b->src[nw2 + k] = rpage_gen(p0 + k); gw_code(b, b->src + nw2, np2); }
        return 1;
    }
    if (b->ahead) { b->ahead = 0; xv_save(b); return 0; }       // T180: made ahead from another source: like a first translation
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
        // T8a: immediates and other words changed (Doom 2: CMP limits and B <-> NOP switches): the
        // mask grows, the old translation is a saved variant, the count goes back to half. Each
        // growth adds a bit (64 at most); the other states come back as variants (xv_find).
        u32 m0[2];
        ximm_get(key & ~XL_CAREFUL, m0); m0[0] |= bm[0]; m0[1] |= bm[1];
        if (add && !gba_vimm1 && ((m[0] & ~m0[0]) | (m[1] & ~m0[1]))) {
#ifdef ODSI_DEV
            TRAPLOG("XL_VIMM2", "key=%08lx m=%08lx%08lx nw=%lu add=%lu other=%lu", (unsigned long)key, (unsigned long)m[1], (unsigned long)m[0], (unsigned long)nw, (unsigned long)add, (unsigned long)other);
#endif
            ximm_put(key & ~XL_CAREFUL, m); jita_stats.retrans++;
            xv_save(b);
            b->smc = XL_SMC_MAX / 2;
            return 0;
        }
    }
    jita_stats.retrans++;                                        // code changed: translate again
    xv_save(b);
    if (b->smc + 1 >= XL_SMC_MAX && b->src) {                    // T116: split the block at the words that changed
        const u32 *bm = b->src + nwa + 3;
        u32 nw = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, add = 0;
        for (u32 i = 1; i < nw; i++) {
            u32 a = (pc0 & ~3u) + 4 * i;
            if ((!(key & 1) && vbit(bm, i) ? src[i] & ~0xFFFu : src[i]) == b->src[i] || xl_vw[xl_vwix(a)] == a) continue;
            xl_vw[xl_vwix(a)] = a; add++;
        }
        if (add) { b->smc = XL_SMC_MAX / 2; return 0; }
    }
    if (b->smc + 1 >= XL_SMC_MAX && smc_token()) return 0;       // T146
    if (++b->smc >= XL_SMC_MAX && !gba_xlsmcnative) {
        b->bad = 9; b->code = NULL; b->lent = NULL; smc_marked++;
        return -1;
    }
    return 0;
}

// T214: xv_miss got shorter: filler, so the hot NWRAM code behind it stays in its I-cache sets.
GBA_NWS(xv_miss) __attribute__((naked, used, noinline)) static void xv_pad(void) { __asm__ volatile(".space 32"); }
// v92: generations of the first two pages of a RAM key (a refusal is valid for them).
static u16 bad_gen(u32 key)
{
    u32 p = rpage(key & ~3u), q = p + 1 < GBA_RPAGES ? p + 1 : p;
    return (u16)(rpage_gen(p) + rpage_gen(q));
}

// T146: a sample in the tier: the block that holds it goes to the pool when it has POOL_HEAT samples.
POOL_FN static bool fm_thunked(const u32 *p, u32 n)
{
    for (; n--; p++) if ((*p >> 24) == 0xEA && (u32)(p + 2 + ((s32)(*p << 8) >> 8) - &fm_th[0][0]) < FM_TN * FM_TW) return true;
    return false;
}
static void pre_heat(const gba_t *g, u32 key);
__attribute__((long_call, noinline, section(".twl.text"), target("thumb"), optimize("Os"))) static void pool_sample2(gba_t *g, u32 pc)
{
    u32 off = pc - (u32)(uintptr_t)tier_base;
    if (off < tier_words * 4 && tsc[off / 4 / TIER_CHUNK] < 0xFFFF) tsc[off / 4 / TIER_CHUNK]++;   // T196
    if (!pool_n || off >= tier_words * 4) return;
    for (u32 k = 0; k < 4 && k <= (off >> 8); k++) {
        u32 i = tmap[(off >> 8) - k];
        if (!i) continue;
        ablock_t *b = &atab[i - 1];
        if (!b->code || b->itcm != 1) continue;
        const u32 *lo = (b->lent && b->lent < b->code) ? b->lent : b->code;
        u32 a = (u32)(uintptr_t)lo - (u32)(uintptr_t)tier_base;
        if (off < a || off >= a + 4u * b->nwords) continue;
        if (!b->nsrc) pre_heat(g, b->key & ~XL_CAREFUL);         // T337
        if (b->smc || b->careful || (b->key & XL_CAREFUL)) return;
        bool re = !(b->hits & 3) && fm_thunked(lo, b->nwords);   // T149: accesses that go through thunks: translate again
        if (!re && ++b->hits < POOL_HEAT) return;
        b->hits = 0;
        if (!re && b->nwords + 24u > pool_n - pool_used) {              // no room
            if (b->nwords < pool_n / 4 && ++pool_miss >= pool_lim) { if (pool_lim < 4096) pool_lim *= 2; pool_flush(); }
            return;
        }
        // T147: not here: xtranslate chooses the memory paths by the registers at the block's entry (VRAM byte stores, fm_pick);
        // now they belong to other code (Doom 2: 5.4 -> 135 M cycles in xl_vbyte_vram). Unlinked, the next entry comes
        // through get_block, whose hit test calls tier_move with the right registers.
        rd_untarget(lo, lo + b->nwords);
        slots_evict(lo, lo + b->nwords);
        jita_stats.flushes++;                                    // a pending link slot of xlate_enter may be gone
        b->itcm = 0; b->hits = re ? RE_MARK : POOL_MARK;
        return;
    }
}
POOL_FN static void pool_sample(gba_t *g, u32 pc) { pool_sample2(g, pc); __asm__ volatile("b 1f\n .space 372\n 1:"); }   // T337: old place and size (filler)
GBA_NWS(samp_promote) __attribute__((noinline)) static void samp_promote(gba_t *g)
{
    u32 w = jita_samp_w;
    if (w - jita_samp_r > 8) jita_samp_r = w - 8;
    while (jita_samp_r != w) {
        u32 off = jita_samp[jita_samp_r++ & 7] - (u32)(uintptr_t)arena;
        if (off >= A_ARENA_WORDS * 4) { pool_sample(g, off + (u32)(uintptr_t)arena); continue; }   // T146
        for (u32 k = 0; k < 4 && k <= (off >> 8); k++) {
            u32 i = amap[(off >> 8) - k];
            if (!i) continue;
            ablock_t *b = &atab[i - 1];
            if (!b->code || b->itcm) continue;
            const u32 *lo = (b->lent && b->lent < b->code) ? b->lent : b->code;
            u32 a = (u32)(uintptr_t)lo - (u32)(uintptr_t)arena;
            if (off < a || off >= a + 4u * b->nwords) continue;
            if (b->smc < XL_SMC_MAX / 2 && b->hits < tier_hits && (b->hits += b->smc ? SAMP_W / 2 : SAMP_W) >= tier_hits) {   // T333: overlays (smc 1-3) too
                   // T147: unlinked: moved at the next entry
                rd_drop(lo, lo + b->nwords);
                slots_evict(lo, lo + b->nwords);
                jita_stats.flushes++;
            }
            break;
        }
    }
}
// A linked block may never have been a chain start. Probe without
// translating at a break. Keep the bitmap check out of jit_resume so
// the memory stubs and Thumb entry still fit in ITCM.
GBA_NWTAIL __attribute__((noinline)) static u32 xl_has(u32 key)
{
    extern u32 gba_xlnohas;
    u32 h = xl_bm_ix(key);
    if (gba_xlnohas || !((gba_xl_bm[h >> 3] >> (h & 7)) & 1)) return 0;
    ablock_t *b = afind(key);
    return b && b->code;
}

// T149: ROM code goes straight to the tier while it has room (the threshold was 4 entries then, and 80 % of the blocks moved within
// some frames: two translations each, 0.5 ms per translation: 0.2 s of every scene change). What the first translation cannot know
// (the regions of its accesses) pool_sample repairs in the hot blocks.
// T176: the list of the ROM blocks a game used, kept on the card between sessions (gba_run.c pre_*). A scene change translated up to 200
// new blocks in one frame (0.35 ms each: 30-70 ms, a third of the time of the slow seconds). With the list the blocks are made in
// the idle time before the VBlank, soon after the start. Only a cache: a block made from the list is the block the game would get
// (ROM never changes); the regions of the registers at its entry are hints for the memory paths, as at a first translation.
struct pre_s { u32 k, r0, r1; };                 // key; r0, r1: regions of the accesses (ev_go, T308); r1 bits 28-31: ROM timing
pre_t *gba_pre; u32 gba_pre_n, gba_pre_restart;                           // NULL: off
static u32 pre_hot0 __attribute__((section(".twl.bss")));   // T339: from this block of the list on: fast area
static u16 *pre_h; static u32 pre_i, pre_made, pre_away, pre_fail;
// T180: RAM code too (overlays in IWRAM: up to 60 blocks, 100,000-200,000 cycles each, in the frame of a scene change): records of
// key, r0, r1, words, the source words. Made with these words put at their address for a moment; the pages count as written, so the
// first entry compares the block with what is there then, as after any write.
u32 *gba_prm; u32 gba_prm_n; static u32 prm_i, prm_made, prm_ix __attribute__((section(".twl.bss")));
// T144, T323: may the store at a go without a mark?
#define QS_F2 __attribute__((used, noinline, section(".twl.text"), target("thumb"), optimize("Os")))
QS_F2 static void qs_known(void)                                 // T323: the IWRAM code of the list (also of this session): code from the start
{
    qs.pad[0] = 1;
    if (!gba_pre) return;
    for (u32 i = 0; i < gba_prm_n; i += 4 + gba_prm[i + 3]) {
        const u32 *o = gba_prm + i;
        if (o[0] >> 24 != 3) continue;
        for (u32 w = (o[0] & 0x7FFF) >> 2, n = (o[0] & 3) == 2 ? o[4] : o[3]; n && w < 0x2000; w++, n--) qs.code[w >> 5] |= 1u << (w & 31);
    }
}
QS_F2 bool qs_store2(u32 a)
{
    if (!qs.pad[0]) qs_known();
    u32 w = (a & 0x7FFF) >> 2, b = 1u << (w & 31);
    if (gba_xlnoqs || (a >> 24) != 3 || w >= 0x7E00 / 4 || (qs.code[w >> 5] & b)) return false;
    qs.quiet[w >> 5] |= b;
    return true;
}
QS_F2 bool qs_range2(u32 a, u32 n)                               // n bytes at a are code now; true: a quiet store writes there
{
    bool bad = false;
    if ((a >> 24) != 3) return false;
    for (u32 o = a & ~3u; o < a + n; o += 4) {
        u32 w = (o & 0x7FFF) >> 2, b = 1u << (w & 31);
        if (qs.quiet[w >> 5] & b) { bad = true; qs.bad++; }
        qs.code[w >> 5] |= b;
    }
    if (bad && gba_pre && gba_prm_n + 5 <= GBA_PRM_MAX) {        // T323: a record that is no block (address + 2): one word, the number of words from there
        u32 *o = gba_prm + gba_prm_n;
        o[0] = (a & ~3u) | 2; o[1] = o[2] = 0; o[3] = 1; o[4] = ((a & 3) + n + 3) >> 2;
        gba_prm_n += 5;
    }
    return bad;
}
#define PRE_HASH 16384u
#define PRE_FN __attribute__((long_call, noinline, section(".late9x"), target("thumb"), optimize("Os")))
static inline __attribute__((always_inline)) u32 pre_sig(const gba_t *g) { u32 w = *(const u16 *)&g->io[0x204]; return ((w >> 2) & 7) | ((w >> 14) & 1) << 3; }
PRE_FN bool jita_pre_alloc(void)                         // before each run in play mode
{
    static pre_t *buf;
    if (!buf) buf = malloc(GBA_PRE_MAX * sizeof(pre_t));
    if (!pre_h) pre_h = malloc(PRE_HASH * 2);
    if (!gba_prm) gba_prm = malloc(GBA_PRM_MAX * 4);
    gba_pre_n = pre_i = pre_made = pre_away = pre_fail = gba_prm_n = prm_i = prm_made = 0; prm_ix = ~0u;
    gba_pre = buf && pre_h && gba_prm ? buf : NULL;
    if (gba_pre) memset(pre_h, 0, PRE_HASH * 2);
    return gba_pre != NULL;
}
// T337: samples per block of the list in this session. Level in the key's bits 28-30: 0, 1, 2-3, 4-7, 8-15, 16-31, 32-63, 64+ samples; an old level counts a quarter.
#define PRE_K(e) ((e).k & 0x0FFFFFFFu)
#define PRE_LV(e) ((e).k >> 28 & 7)
static u8 pre_cnt[GBA_PRE_MAX] __attribute__((section(".twl.bss")));
#define HEAT_FN __attribute__((noinline, section(".twl.text"), target("thumb"), optimize("Os")))
HEAT_FN static void pre_heat(const gba_t *g, u32 key)
{
    if (!gba_pre) return;
    u32 s = pre_sig(g);
    for (u32 h = ((key * 2654435761u) >> 18) ^ s;; h++) {
        u32 i = pre_h[h & (PRE_HASH - 1)];
        if (!i) return;
        if (PRE_K(gba_pre[i - 1]) == key && gba_pre[i - 1].r1 >> 28 == s) { if (pre_cnt[i - 1] < 255) pre_cnt[i - 1]++; return; }
    }
}
#define PRE_HOT_N 1200u                                  // about 3/4 of the fast area (60 words per block)
HEAT_FN static u32 pre_choose(void)                      // T339
{
    u32 n = 0, i = gba_pre_n;
    for (u32 k = 0; k < gba_pre_n; k++) n += PRE_LV(gba_pre[k]) != 0;
    while (i && n < PRE_HOT_N) if (!PRE_LV(gba_pre[--i])) n++;
    return i;
}
HEAT_FN bool jita_pre_heat(void)                         // the levels into the list; false: no change
{
    bool ch = false;
    for (u32 i = 0; i < gba_pre_n; i++) {
        u32 n = pre_cnt[i], l = PRE_LV(gba_pre[i]);
        if (n < 4) { const ablock_t *b = afind(PRE_K(gba_pre[i])); if (b && b->code && !b->itcm && !b->nsrc && b->hits < RE_MARK) n += b->hits / SAMP_W; }   // T338: samples of a block in the arena (they add to its hits)
        u32 v = n ? 32 - (u32)__builtin_clz(n) : 0;
        if (v > 7) v = 7;
        if (v != l) { gba_pre[i].k = PRE_K(gba_pre[i]) | v << 28; ch = true; }
    }
    return ch;
}
PRE_FN bool jita_pre_add(u32 k, u32 r0, u32 r1)          // false: known, no ROM block, or full
{
    u32 lv = k & 0x70000000u; k &= 0x0FFFFFFFu;
    if ((k >> 24) - 8 > 1 || (k & 3) == 2 || gba_pre_n >= GBA_PRE_MAX) return false;
    for (u32 h = ((k * 2654435761u) >> 18) ^ (r1 >> 28);; h++) {
        u32 i = pre_h[h & (PRE_HASH - 1)];
        if (!i) { pre_h[h & (PRE_HASH - 1)] = (u16)(gba_pre_n + 1); break; }
        if (PRE_K(gba_pre[i - 1]) == k && !((gba_pre[i - 1].r1 ^ r1) >> 28)) return false;
    }
    pre_cnt[gba_pre_n] = (u8)((1u << (lv >> 28)) >> 2); gba_pre[gba_pre_n++] = (pre_t){ k | lv, r0, r1 };
    return true;
}
// T313: which keys are in gba_prm (a bit can be set for two keys: then the list decides). prm_ix: words of the list that are in the table.
static u32 prm_bit[128] __attribute__((section(".twl.bss")));
PRE_FN static bool prm_new(u32 key)
{
    if (prm_ix > gba_prm_n || !gba_prm_n) { prm_ix = 0; memset(prm_bit, 0, sizeof prm_bit); }
    #define PRM_H(k) (((k) >> 1 ^ (k) >> 13) & 4095)
    for (; prm_ix < gba_prm_n; prm_ix += 4 + gba_prm[prm_ix + 3]) prm_bit[PRM_H(gba_prm[prm_ix]) >> 5] |= 1u << (PRM_H(gba_prm[prm_ix]) & 31);
    return !(prm_bit[PRM_H(key) >> 5] >> (PRM_H(key) & 31) & 1);
}
PRE_FN static void pre_note(gba_t *g, u32 key, const ablock_t *b)
{
    u32 w[2] = { ev_w[0], (ev_w[1] & 0x0FFFFFFF) | pre_sig(g) << 28 };       // T308
    if (!b->nsrc) { jita_pre_add(key, w[0], w[1]); return; }
    u32 nw = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, *m = b->src + nw + 3;
    if ((key >> 24) - 2 > 1 || nw > 256 || gba_prm_n + 4 + nw > GBA_PRM_MAX || (!(key & 1) && (m[0] | m[1]))) return;   // m: patched immediates (v142)
    if (!prm_new(key)) for (u32 i = 0; i < gba_prm_n; i += 4 + gba_prm[i + 3]) if (gba_prm[i] == key && !((gba_prm[i + 2] ^ w[1]) >> 28)) return;   // the first source of a key only
    u32 *o = gba_prm + gba_prm_n;
    o[0] = key; o[1] = w[0]; o[2] = w[1]; o[3] = nw;
    memcpy(o + 4, b->src, nw * 4);
    gba_prm_n += 4 + nw;
}
PRE_FN static void pre_regs(gba_t *g, u32 r0, u32 r1)     // T308: the regions of the accesses (ev_go); the registers: nothing known, or (bit 59) a flag in RAM for scan
{
    ev_w[0] = r0; ev_w[1] = r1; ev_in = true;
    for (u32 i = 0; i < 15; i++) g->r[i] = r1 >> 27 & 1 ? 0x03000100u : 0xFF000000u;
}
PRE_FN static bool pre_make(gba_t *g, u32 key, ablock_t *set, ablock_t *b, u32 r0, u32 r1, bool hot)
{
    u32 r[15]; u8 m0 = set[0].mru, ph = g->phase;
    memcpy(r, g->r, sizeof r);
    pre_regs(g, r0, r1);
    memset(b, 0, sizeof(*b));
    b->key = key;
    g->phase = GBA_PH_TRANSL;
    bool ok = (hot && tier_hits < tier_late && gba_xltier && tier_base && xtr(g, key, b, 1)) || xtr(g, key, b, false);
    g->phase = ph; ev_in = false;
    memcpy(g->r, r, sizeof r);
    if (ok && b->code) pre_made++;
    else { memset(b, 0, sizeof(*b)); pre_fail++; ok = false; }   // the game's own first entry decides
    set[0].mru = m0;
    return ok;
}
PRE_FN static ablock_t *pre_way(ablock_t *set, u32 key)     // a way for a new block; NULL: the key has one
{
    ablock_t *b;
    if (set[0].key == key) b = &set[0]; else if (set[1].key == key) b = &set[1];
    else b = !set[0].key ? &set[0] : !set[1].key ? &set[1] : !set[0].code ? &set[0] : &set[1];
    return b->code || (b->key == key && b->bad) ? NULL : b;
}
PRE_FN static bool pre_ram(gba_t *g, const u32 *o)
{
    u32 key = o[0], nw = o[3], a = key & ~3u, ew = (a >> 24) == 2, at = a & (ew ? 0x3FFFFu : 0x7FFFu), sv[256];
    ablock_t *set = aset(key), *b = pre_way(set, key);
    if (!b || nw > 256 || !nw || at + nw * 4 > (ew ? 0x40000u : 0x8000u)) return false;
    u32 *h = (u32 *)(void *)((ew ? g->ewram : g->iwram) + at);
    memcpy(sv, h, nw * 4);
    memcpy(h, o + 4, nw * 4);
    bool ok = pre_make(g, key, set, b, o[1], o[2], true);
    memcpy(h, sv, nw * 4);
    gba_rmark_host(g->ewram, (const u8 *)h, nw * 4);         // written: the first entry compares
    if (ok) { b->ahead = 1; prm_made++; }                    // made ahead (xv_miss: another source is no change of the code)
    return true;
}
// One block of the list. false: nothing more to do now. Called in a frame callback: a block of the game can be running, so nothing is
// evicted here: only while the arena was never full, into a free way of the table.
PRE_FN bool gba_rom_here(gba_t *g, u32 a);
static __attribute__((long_call, noinline, section(".latez"))) ablock_t *pre_place(ablock_t *set, u32 k)   // pre_way; a full set: a free place in the reserve table (T263, as ov_get)
{
    ablock_t *b = pre_way(set, k), *o = &atab[(1u << A_HASH_BITS) + ((((k >> 1) ^ (k >> 10)) << 1) & (A_OV - 2))];
    if (b || !set[0].code || !set[1].code || set[0].key == k || set[1].key == k) return b;
    for (u32 i = 0; i < 2; i++) if (o[i].key == k) return o[i].code || o[i].bad ? NULL : &o[i];
    return !o[0].code ? &o[0] : !o[1].code ? &o[1] : NULL;
}
__asm__(".section .late9x,\"ax\",%progbits\n .space 108\n .previous");   // T263, T308: the functions behind keep their address
PRE_FN bool jita_pre_step(gba_t *g, u32 left)              // left: lines of time
{
    if (gba_pre_restart) gba_pre_restart = pre_i = prm_i = 0;
    if (!gba_pre || g->t_epoch != xl_epoch || evict_pos != RING_END || RING_END - aused < A_ARENA_WORDS / 8 || xl_careful) return false;
    u32 sig = pre_sig(g) << 28;
    while (prm_i < gba_prm_n) {                              // RAM code first: it gets the tier
        const u32 *o = gba_prm + prm_i;
        if (left < 32 + o[3] / 2 && left < 150) return false;    // a source word takes about half a line
        prm_i += 4 + o[3];
        if (!((o[2] ^ sig) >> 28) && pre_ram(g, o)) return true;
    }
    if (!pre_i) pre_hot0 = pre_choose();
    for (u32 skip = 0; pre_i < gba_pre_n; ) {
        u32 i = pre_i++; pre_t p = gba_pre[i];
        bool hot = PRE_LV(p) || i >= pre_hot0;               // T339
        p.k = PRE_K(p);
        if ((p.r1 ^ sig) >> 28) continue;
        ablock_t *set = aset(p.k), *b = pre_place(set, p.k);
        if (!b) { if (++skip >= 256) return true; continue; }    // it has code (one line of the table each)
        if (!gba_rom_here(g, p.k)) { pre_away++; continue; }     // its ROM page is not in memory (9.5 ms)
        pre_make(g, p.k, set, b, p.r0, p.r1, hot);
        return true;
    }
    return false;
}
HEAT_FN void jita_pre_log(void)
{
    if (gba_pre) TRAPLOG("GBA_XLLIST", "ram=%lu/%lu n=%lu made=%lu away=%lu fail=%lu tier=%lu arena=%lu hits=%lu", (unsigned long)prm_made, (unsigned long)gba_prm_n, (unsigned long)gba_pre_n, (unsigned long)pre_made, (unsigned long)pre_away,
                         (unsigned long)pre_fail, (unsigned long)tier_used, (unsigned long)aused, (unsigned long)tier_hits);
}
__attribute__((section(".late9"), long_call, noinline)) static bool xl_first(gba_t *g, u32 key, ablock_t *b)
{
    // T178: also RAM code (was: Game Pak only): an overlay's blocks were made twice in the same frame (NFS Underground 2: 102 of 355)
    bool ok = (tier_hits < tier_late && gba_xltier && tier_base && !(key & XL_CAREFUL) && !b->smc && xtr(g, key, b, 1))
           || xtr(g, key & ~XL_CAREFUL, b, false);
    if (gba_pre && ok && b->code && !(key & XL_CAREFUL) && !b->smc) pre_note(g, key, b);   // T176
    return ok;
}
// T251: the entry of a key whose set in the table is full: 2-way sets behind the table, another hash. NULL: no place yet (both ways
// hold translated blocks: the key must get hot in pend_hot first).
__attribute__((section(".latez"), long_call, noinline)) static ablock_t *ov_get(u32 key, bool hot)
{
    ablock_t *o = &atab[(1u << A_HASH_BITS) + ((((key >> 1) ^ (key >> 10)) << 1) & (A_OV - 2))], *b;
    if (o[0].key == key) { o[0].mru = 0; return &o[0]; }
    if (o[1].key == key) { o[0].mru = 1; return &o[1]; }
    if (o[0].code && o[1].code && !hot && (gba_xlnopend || !pend_hot(key))) return NULL;
    u32 w = !o[0].code ? o[0].key && !o[1].code && (!o[1].key || o[1].hits < o[0].hits) : !o[1].code ? 1 : !o[0].mru;
    b = &o[w];
    memset(b, 0, sizeof(*b));
    o[0].mru = (u8)w; b->key = key;
    return b;
}
// Block for key (pc | thumb), translated when hot; NULL if none can run.
__attribute__((section(".itcm.text.jita"), target("thumb"), optimize("Os"), noinline))
static ablock_t *get_block(gba_t *g, u32 key, bool hot)
{
    if (SAMP_ON && jita_samp_w != jita_samp_r && gba_xltier && tier_base) samp_promote(g);   // v153c: the sample test first
    ablock_t *set = aset(key), *b;
    // 2-way set; set[0].mru = way used last (no entry copies: the table is
    // far larger than the D-cache, a swap cost two 44-byte moves).
    if (set[0].key == key) { b = &set[0]; set[0].mru = 0; }
    else if (set[1].key == key) { b = &set[1]; set[0].mru = 1; }
    else {
        // New key. T251: a full set (two translated blocks): the key goes to the second table. (Before: a hot key took the place of the
        // least recently used way, a counted one had to get hot in a small side table: Pokemon Unbound, with about 6,000 blocks, had
        // 12 places in one picture that were never translated or lost their block to each other.)
        if (set[0].code && set[1].code) { if (!(b = ov_get(key, hot))) return NULL; }
        else {
        u32 w;
        // T116: two keys that are only counted took way 0 from each other and never got hot (NFS Most Wanted: its geometry
        // code, once per frame each, stayed in the interpreter): an empty way first, then the lower count.
        if (!set[0].code) w = set[0].key && !set[1].code && (!set[1].key || set[1].hits < set[0].hits);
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
        if (!b->itcm && gba_xltier && tier_base && ++b->hits >= tier_hits && !b->smc) tier_move(g, key, b);   // v153c: block fields first
        if (!b->nsrc) return b;                                  // ROM: never changes
#ifdef ODSI_DEV
        jita_stats.checks++;
#endif
        u32 maxb, pc0 = key & ~(1u | XL_CAREFUL);
        u32 nw = (b->nsrc + ((key & 2) ? 2 : 0) + 3) / 4, d = 0;
        // v151c: the marks and generations of the block's pages from one base each (was
        // rpage + gba_rdp per page). A span past the region end (mirror wrap): no page check.
        bool ew = (pc0 >> 24) == 2;
        u32 rmask = ew ? 0x3FFFFu : 0x7FFFu, o0 = pc0 & rmask, o1 = o0 + b->nsrc - 1;
        u32 *gw = b->src + nw, p0 = (ew ? 0 : (GBA_EWRAM_SIZE >> 8)) + (o0 >> 8), np = (o1 >> 8) - (o0 >> 8) + 1;
        bool wg = rm_ok && !gba_xlnowg && np <= 3 && o1 <= rmask, same = wg;
        if (wg) {
            u8 *mk = (ew ? gba_rdirty : gba_rdirty_iw) + (o0 >> 8);
            u32 *gn = rpgen + p0;
            if (np == 1) {                                       // v153c: one page (most blocks): no loop
                if (!*mk) *mk = rp_clean(gn);
                same = *gn == *gw;
            } else
            for (u32 k = 0; k < np; k++) {
                if (!mk[k]) mk[k] = rp_clean(&gn[k]);
                if (gn[k] != gw[k]) same = false;
            }
        }
        if (same && !gba_xlwgcheck) {                            // no page written since: unchanged
            if (__builtin_expect(b->smc && !b->itcm && b->hits >= tier_hits && gba_xltier && tier_base, 0)) tier_move(g, key, b);   // T95: patched code, this variant is hot
            return b;
        }
#ifdef ODSI_DEV
        smc_full++; smc_words += nw; if (!wg) smc_nowg++;        // full source compare (cost: nw words, both copies)
#endif
        const u32 *src = (const u32 *)((uintptr_t)src_ptr(g, pc0, &maxb) & ~(uintptr_t)3);
        const u32 *cp = b->src;
        u32 i = 0;
        const bool vm = !(key & 1) && (cp[nw + 3] | cp[nw + 4]);   // T214: v142: equal but for this copy's masked immediates: one compare (was: this one, then vimm_cmp in xv_miss)
        if (vm) d = vimm_cmp(src, cp, nw);
        else {
        for (; i + 4 <= nw; i += 4)                              // 4 words per step (ldm pairs)
            d |= (src[i] ^ cp[i]) | (src[i + 1] ^ cp[i + 1]) | (src[i + 2] ^ cp[i + 2]) | (src[i + 3] ^ cp[i + 3]);
        for (; i < nw; i++) d |= src[i] ^ cp[i];
        }
#ifdef ODSI_DEV
        if (same && d) xl_wg_bad++;                              // XLWGCHECK: a write path without a mark
#endif
        if (!d) {
            if (wg) { for (u32 k = 0; k < np; k++) gw[k] = rpgen[p0 + k]; gw_code(b, gw, np); }   // checked now: current generations
            if (vm || b->smc) goto patched;                      // T333: smc: counted here too
            return b;
        }
        int m = xv_miss(b, src, pc0, p0);                        // source changed (NWRAM: rare path)
        if (m > 0) {                                             // a saved translation of this source
        patched:
            if (!b->itcm && ++b->hits >= tier_hits && gba_xltier && tier_base) tier_move(g, key, b);   // T95
            return b;
        }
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
    bool ok = xl_first(g, key, b);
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
        if (!xtr(g, key & ~XL_CAREFUL, b, false)) { b->bad = 1; b->code = NULL; }
    }
    xl_careful = false;
    if (retry && b->code) b->smc = 0;                            // smc counts real code changes only
    if (b->code && (key & XL_CAREFUL)) { b->careful = 1; b->lent = NULL; }   // never a link target
    if (!b->code && b->bad && b->bad != 9 && rm_ok && ((key >> 24) == 2 || (key >> 24) == 3))
        b->nwords = bad_gen(key);                                // v92: the page generations of this refusal
    return b->code ? b : NULL;
}

__attribute__((noinline, section(".latez"))) static void dtb_clear(void) { dtab_a_clear(); dtb_op(0, NULL, NULL); }
// T103: a page generation's low byte wrapped: no link stays (a block gets links again after get_block checked it).
__attribute__((noinline, section(".late9"))) static void links_drop(void)
{
    rp_wrapped = false;
    for (u32 i = 0; i < nslots; i++) {
        u32 *e = slot_list[i];
        if (!e) continue;
        u32 *sl = (u32 *)((uintptr_t)e & ~(uintptr_t)3);
        if ((uintptr_t)e & 2) tier_edge(sl, NULL);
        *sl = (u32)(uintptr_t)(((uintptr_t)e & 1) ? atx_exit : tx_exit);
    }
    nslots = 0; slot_nfree = 0; slot_nocache = false;
    dtab_clear(); dtb_clear();
    if (!gba_xlnoxlink) dtab_x_clear();
}

// After a dynamic exit that missed its table (cold: once per new target).
// v100: ARM target (atx_dyn; v146b: also a Thumb BX to ARM) -> dtab_a;
// v146b: ARM BX to Thumb -> dtab.
#define DYF_PAD 72
GBA_NWT2 static void xl_dyn_fill(gba_t *g, u32 pc, u32 t, ablock_t *b, u32 dyn)
{
    __asm__ volatile("b 1f\n .space %c0\n1:" : : "i"(DYF_PAD));    // T239: the size of T236: the code behind it stays
    if (!b->lent || g->on_trace || gba_xlnolink) return;
#ifdef ODSI_DEV
    if (gba_xlverify) return;
#endif
    if ((dyn == 2 || (!gba_xlnoxlink && dyn == 6)) && !t && !b->fixed && pc != m4a_o && pc != m4a_o + 8
#ifndef ODSI_RNOTDEF
        && !((dyn == 6 || pc >> 24 >= 8) && gba_xltier && tier_base && !b->itcm && !b->smc && !gba_xlxtall && tier_hits < tier_late)   /* T105: as xl_link */    // v149n: as dtab_x
#endif
       ) {
#ifdef ODSI_DEV
        { u32 dp = dtab_a[dtab_a_ix(pc)]; lk_n[dp == 1 ? 6 : dp == pc ? 7 : 8] += 0x10000; }   // DEV: dtab_a state (high half)
#endif
        dtab_a_put(pc, b->lent);
    }
    else if (dyn == 4 && t && !gba_xlnoxlink && !gba_xlnofill4
#ifndef ODSI_RNOTDEF
             && !(gba_xltier && tier_base && !b->itcm && !b->smc && !gba_xlxtall && tier_hits < tier_late)   // v149n: as v126: only a block that
#endif                                                                             // cannot move (else no hits: no tier)
            ) dtab_x_put(pc, b->lent);                                    // v148u: own table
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
    npc = gba_m4a_any(g, *pc, at, avail - used, left - *tn, &hn, &hx);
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


#if defined(ARM9) && !defined(ODSI_DEV)
// T112: the common case of xlate_enter's loop after an event: IRQ handler block, IRQ return, the interrupted code, the next
// event. One pass took ~200 instructions there and ~90 in get_block (state on the stack, tests for rare cases). Only a block
// that is in the tier and whose pages did not change; everything else goes back: 0: to the loop's top (state in *s), 1: a run
// of s->b ended in another way than a taken branch without a link slot (s->npc): to the code after the run; 2: the event
// needs gba_run.
typedef struct { u32 pc, t, tn, tx, avail, iret; ablock_t *b; u32 npc; } xf_t;
// T241: no block starts at a Thumb SWI (the target of a bl to "swi; bx lr", or the next instruction), so xl_fast ended there: the SWI
// and the event point here, as xlate_enter does them (gba_xl_swi, gba_xl_swiwait, gba_xl_event), without the way out and back
// (FF VI: 246 per frame, CpuSet and Halt). s as xl_fast leaves it with 1. NWRAM (.nwtail5, a gap before rs_sth): in main RAM the calls for nothing cost 0.5 %.
// 1: not such a case, nothing done; 0: done, on with the block at s->pc; 2: the event needs gba_run.
__attribute__((section(".nwtail5"), long_call, noinline, target("thumb"), optimize("Os"), aligned(32))) static u32 xl_fast_swi(gba_t *g, xf_t *s)
{
    u32 gba_xl_swi(gba_t *g, u32 pc, u32 *tn, u32 *tx), gba_xl_event(gba_t *g, u32 *ppc, u32 n, u32 x, bool due), x;
    u32 tn = s->tn, tx = s->tx, n = XL_CNT(g->jit_dyn_n) + (XL_BIAS ? g->xl_used - tn - tx : 0);
    if (!s->t || !n || (s->npc & 1) || !(g->cpsr & 0x20)) return 1;
    tn += n;
    if (g->xl_seq != 1 && (g->xl_seq || tn + tx >= s->avail - xl_avcut)) return 1;      // after a taken branch a due event comes first
    u32 op = gba_xl_swi(g, s->npc, &tn, &tx);
    if (!op) return 1;
    xl_avcut = 0;                                                // the next event is new
    s->pc = gba_xl_swiwait(g, s->npc, op, &x);
    u32 a = gba_xl_event(g, &s->pc, tn + 1, tx + x, true);
    g->xl_seq = 0;
    s->t = (g->cpsr >> 5) & 1; s->tn = s->tx = 0; s->avail = a; s->iret = 1;
    return a ? 0 : 2;
}
__attribute__((section(".itcm.text.jita"), target("arm"), noinline, optimize("O2")))
static u32 xl_fast(gba_t *g, xf_t *s)
{
    extern u8 *gba_rdirty, *gba_rdirty_iw; extern u32 gba_wait_pc;
    u32 gba_xl_event(gba_t *g, u32 *ppc, u32 n, u32 x, bool due);
    u32 pc, t, tn, tx, avail, iret, ret;
again:
    pc = s->pc; t = s->t; tn = 0; tx = 0; avail = s->avail; iret = 1;
    for (;;) {
        u32 r = pc >> 24;
        ret = 0;
        if (r > 0xD || !((0x3F0Cu >> r) & 1)) break;
        if (r == 3 && !t && gba_xlm4a && jita_m4a_on && m4a_word(g, pc)) break;
        u32 key = pc | t;                                         // T214: no test for SWI 4 / 5 at iret: no block starts at a SWI (b->code 0)
        ablock_t *b = aset(key);
        if (b->key == key) b->mru = 0;
        else { if (b[1].key != key) break; b->mru = 1; b++; }
        if (!b->code || !b->itcm || g->h_rpw || (SAMP_ON && jita_samp_w != jita_samp_r)) break;
        u32 ns = b->nsrc;
        if (ns) {
            u32 m = r == 2 ? 0x3FFFFu : 0x7FFFu, o0 = pc & m, o1 = o0 + ns - 1, p = o0 >> 8;
            s32 k = (s32)((o1 >> 8) - p);
            if (!rm_ok || o1 > m || k > 2) break;
            const u32 *gw = b->src + (ns + (pc & 2) + 3) / 4;
            u8 *mk = (r == 2 ? gba_rdirty : gba_rdirty_iw) + p;
            u32 *gn = rpgen + p + (r == 2 ? 0 : GBA_EWRAM_SIZE >> 8);
            do { if (!*mk || *gn != *gw) break; mk++; gn++; gw++; } while (--k >= 0);
            if (k >= 0) break;
        }
        s32 slim = (s32)(avail - tn - tx) - 1;
        if (slim > (s32)CAP) slim = (s32)CAP;
        if (slim < -16384) slim = -16384;
        if (XL_BIAS) { g->jit_dyn_lim = 0xFFFF0000u; g->jit_dyn_n = (u32)~slim << 16; }
        else g->jit_dyn_lim = (u32)slim << 16;
        g->xl_seq = 0; g->xl_slot = 0;
        g->pf_live = b->pflive;
        g->mem_writes += b->store;                                // T140: before the run (b's line leaves the D-cache in it)
        g->xl_lo = pc & ~3u; g->xl_hi = pc + ns;
        g->xl_used = tn + tx + (XL_BIAS ? (u32)slim + 1 : 0);
        xl_avail = avail;
        evl_set(g);
        u32 npc;
        if (b->fixed) { tentry_fn te = (tentry_fn)(uintptr_t)tx_entry; npc = te(g, b->code); }
        else { ablock_fn fn = (ablock_fn)(uintptr_t)b->code; npc = fn(g); }
        u32 n = XL_CNT(g->jit_dyn_n) + (XL_BIAS ? g->xl_used - tn - tx : 0);
        // T141: tag 2 (a dynamic ARM jump) with nothing to fill: the IRQ return (0x138, never in the table: every return came
        // here: ~300 per frame in ISS, Sword of Mana, Colin) or a target that is in dtab_a (its linked entry found the event due).
        const u32 sl = g->xl_slot;
        if ((npc & 1) || g->xl_seq || !n || (sl && (sl != 2 || (npc != 0x138 && !dtab_a_has(npc))))) { s->b = b; s->npc = npc; ret = 1; break; }
        avail -= xl_avcut; xl_avcut = 0;
        tn += n;
        pc = npc; t = (g->cpsr >> 5) & 1;
        if (pc == 0x138 && !t) {
            u32 c = xl_irq_ret(g, (s32)avail - (s32)(tn + tx), &s->npc);
            ret = 0;
            if (!c) { iret = 1; break; }
            tn += 2; tx += c;
            pc = iret = s->npc; t = (g->cpsr >> 5) & 1;
            if (!((!(g->cpsr & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) || pc == gba_wait_pc)) continue;
        } else if (tn + tx < avail) continue;
        s->pc = pc;
        u32 a = gba_xl_event(g, &s->pc, tn, tx, true);
        tn = tx = 0;
        pc = s->pc; t = (g->cpsr >> 5) & 1;
        if (!a) { ret = 2; break; }
        avail = a; iret = 1; g->xl_seq = 0;
    }
    s->pc = pc; s->t = t; s->tn = tn; s->tx = tx; s->avail = avail; s->iret = iret;
    if (ret == 1 && !(ret = xl_fast_swi(g, s))) goto again;     // T241
    return ret;
}
#endif

// T175: translated code and stubs contain the costs of 0x08 / 0x09 only (code and data there; 0x0A-0x0D: the interpreter or a table
// read at run time). A WAITCNT write that changes only the other areas keeps them: games set WS2 for the EEPROM chip and back (some 30
// games: Need for Speed, Doom 2, Colin, Prince of Persia): two flushes, every block translated again.
static u32 ws0_sig(const gba_t *g) { return g->tn16[8] | (u32)g->ts16[8] << 4 | (u32)g->tn32[8] << 8 | (u32)g->ts32[8] << 16 | (u32)g->pf_en << 24; }
static u32 xl_ws0;
__attribute__((long_call, noinline)) static void epoch_new(gba_t *g)
{
    xl_epoch = g->t_epoch;
    if (ws0_sig(g) == xl_ws0 && !ws12_dep) return;
    xl_ws0 = ws0_sig(g); ws12_dep = false;
    stubs_rebuild(g);
    arena_reset();
}
__attribute__((section(".itcm.text.jita"), target("arm"), noinline))
static u32 xlate_enter(gba_t *g, u32 key, u32 avail, u32 left, u32 *n_out, u32 *x_out)
{
    u32 tn = 0, tx = 0, t = key & 1, pc = key & ~1u;
    u8 ph_in = g->phase;
    if (__builtin_expect(g->t_epoch != xl_epoch, 0)) epoch_new(g);   // WAITCNT changed: costs are in the code
    g->phase = GBA_PH_XL;
#ifdef XL_PROF
    u32 ta = cpuGetTiming();
#endif
    u32 *link_slot = NULL, *link_pcw = NULL;
    bool link_arm = false;                                        // v61: link_slot is an ARM slot word
    bool link_seq = false;                                        // v124: link_slot is a sequential exit
    u32 apc_pc = 1;                                               // T14: the next pc after an add pc, pc, Rm block (1: none)
    u32 dyn = 0;                                                  // v100: the last run left through atx_dyn (2: ARM target; v146b: or Thumb BX to ARM; 4: ARM BX to Thumb)
#ifdef ODSI_DEV
    xe_n[0]++;                                                    // calls
    if (gba_xlxchk && !gba_xlnoxlink) {                           // DEV XLXCHK: every dtab_x entry = the current block's lent
        static int shown;
        for (u32 i = 0; i < 256; i++) {
            u32 k = dtab_x[2 * i]; const u32 *l = (const u32 *)(uintptr_t)dtab_x[2 * i + 1];
            if (k == 1) continue;
            ablock_t *e = afind(k | 1);
            if ((!e || e->lent != l || !e->code) && shown++ < 20)
                TRAPLOG("XL_XCHK", "f=%lu i=%lu key=%08lx lent=%08lx blk=%08lx blent=%08lx code=%08lx bad=%u careful=%u",
                        (unsigned long)g->frames, (unsigned long)i, (unsigned long)k, (unsigned long)(uintptr_t)l, (unsigned long)(uintptr_t)e,
                        (unsigned long)(e ? (uintptr_t)e->lent : 0), (unsigned long)(e ? (uintptr_t)e->code : 0), e ? e->bad : 0, e ? e->careful : 0);
        }
    }
#define XE(k) xe_n[k]++
#define N0(k) n0_note(k)
#else
#define XE(k) ((void)0)
#define N0(k) ((void)0)
#endif
    extern u8 xl_moved; u32 gba_xl_event(gba_t *g, u32 *ppc, u32 n, u32 x, bool due);
    xl_moved = 0;
    int chain;
    ablock_t *b; u32 npc;
    u32 iret = 1;                                                 // v153a: pc after the last IRQ return here (1: none)
    for (chain = 0; chain < 64; chain++) {
        if (__builtin_expect(pc == 0x138, 0) && !t && !gba_xlirqret_old && !g->on_trace && left > tn + 0x10000) {
            u32 np, c = xl_irq_ret(g, (s32)avail - (s32)(tn + tx), &np);   // v151u: BIOS IRQ return here
            if (c) {
                tn += 2; tx += c;
                pc = np; t = (g->cpsr >> 5) & 1;
                iret = pc;                                        // v153a: a waiting SWI may follow
                dyn = 0; link_slot = NULL; link_pcw = NULL; link_arm = false; link_seq = false;
                if (!(g->cpsr & 0x80) && (IO16(g, 0x208) & 1) && (IO16(g, 0x200) & IO16(g, 0x202) & 0x3FFF)) goto event;
                if (pc == gba_wait_pc) goto event;           // T93: a known wait loop: gba_xl_event skips on (T107; was: gba_run)
                continue;
            }
        }
        u32 r = pc >> 24;
        if (r > 0xD || !((0x3F0Cu >> r) & 1)) { XE(1); break; }  // v151d: regions 2, 3, 8-0xD (one test)
        if (__builtin_expect(r == 3 && !t && gba_xlm4a && jita_m4a_on, 0) && m4a_word(g, pc) && m4a_try(g, &pc, key, chain, &tn, &tx, avail, left)) {
            link_slot = NULL;
            continue;
        }
        // T24: the waiting SWI after an IRQ return before the lookup (the translator refuses
        // SWI 4 / 5 at a block start: get_block returned NULL there; its counting is speed only).
        u32 swop = 0;
        if (__builtin_expect(pc == iret, 0) && t && !gba_xlswiold && !g->on_trace && !g->pipe_n && left > tn + 0x10000) {
            u32 op = xl_op16(g, pc);
            if (op == 0xDF04 || op == 0xDF05) { swop = op; if (!(gba_t24_off & 2)) goto swi_wait; }
        }
        // T105: the event first: the block after it is looked up then (was: get_block, event, get_block).
        if (chain && !g->xl_seq && tn + tx >= avail && left > tn + 0x10000) { XE(3); goto event; }
        u32 ev0 = jita_stats.flushes;
        bool hot = chain == 0;
        if (__builtin_expect(pc == apc_pc, 0) && !t) { hot = true; gba_xl_apck = pc; }   // T14
        b = get_block(g, pc | t, hot);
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
            // v153a: a Thumb IntrWait / VBlankIntrWait after an IRQ return (the handler's return to
            // the waiting SWI, ~250 per frame in SoM, JL, VH, Contra, JP3): run it now, as the
            // interpreter would run it next. No event point comes before it (a taken arrival
            // with the event due stopped above; the caller's due check follows it, xl_seq 0).
            if (swop) goto swi_wait;                                 // T24 off (bit 2): here, after get_block
#if defined(ARM9) && !defined(ODSI_DEV)
            if (left > 0x40000000u) { u32 gba_xl_swi(gba_t *g, u32 pc, u32 *tn, u32 *tx); swop = gba_xl_swi(g, pc, &tn, &tx); if (swop) goto swi_wait; }   // T110
#endif
            XE(2); break;
        }
        u32 used = tn + tx;
        // M3: events are processed only after taken branches. After a taken
        // exit with the event due: stop (the caller processes it: xl_due);
        // after a sequential exit: go on (its first taken branch checks).
        // v152a (review E7): a run (with links) reports up to 0xFFFF guest instructions and its
        // straight-line parts do not check the cycle limit (M3): keep that much room under a
        // finite instruction cap (frame runs: left = 0x7FFFFFFF), plus the caller's branch.
        if (left <= tn + 0x10000) { XE(3); break; }
        if (chain && !g->xl_seq && used >= avail) { XE(3); goto event; }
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
        if (XL_BIAS) { g->jit_dyn_lim = 0xFFFF0000u; g->jit_dyn_n = ~lim << 16; }
        else g->jit_dyn_lim = lim << 16;                         // M3: due checks (lim - used < 0: due); lim may be < 0
        g->xl_seq = 0;
#ifdef XL_PROF
        u32 tb = cpuGetTiming();
#endif
#ifdef ODSI_DEV
        if (link_slot) {                                         // why a slot exit is not linked (GBA_JITA_LINK)
            if (!b->lent) lk_n[0]++;
            else if (nslots >= XL_SLOTS && !slot_nfree) lk_n[1]++;
            else if (link_pcw && !t) lk_n[2]++;
            else if (link_pcw) { if (*link_slot == (u32)(uintptr_t)tx_exit) lk_n[3]++; else lk_n[4]++;   // dynamic: new / retarget
                u32 dp = dtab[dtab_ix(pc)]; lk_n[dp == 1 ? 6 : dp == pc ? 7 : 8]++; }   // DEV: dtab entry empty / same pc / other pc
            else lk_n[5]++;                                       // static slot linked
        }
#endif
        if (link_slot && b->lent && !g->on_trace && (nslots < XL_SLOTS || slot_nfree) && !gba_xlnolink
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
                (tier_hits < tier_late || (u32)((const u32 *)link_slot - tier_base) < tier_words || IN_POOL(link_slot))) { }
            else
#endif
            xl_link(b, pc, t, link_slot, link_pcw, link_arm, link_seq);
        }
        if (__builtin_expect(g->h_rpw, 0)) links_drop();            // T240: g, not xg (main RAM: a cache miss per pass)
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
        // T31: banked state (a block can switch modes: msr cpsr_c): r13/r14/SPSR banks, FIQ/USR r8-r12.
        _Static_assert(offsetof(gba_t, usr_r8_12) + 5 * sizeof(u32) == offsetof(gba_t, bank_r13) + XV_BK * sizeof(u32), "T31: bank fields contiguous");
        u32 xv_spsr = 0;
        if (gba_xlverify && g->frames >= gba_xlverify) {
            memcpy(xv_r, g->r, sizeof(xv_r));
            xv_spsr = g->spsr;
            memcpy(xv_bk, (u8 *)g + offsetof(gba_t, bank_r13), sizeof(xv_bk));
            g->xvj_ptr = (u32)(uintptr_t)xvj_buf;
            g->xvj_end = (u32)(uintptr_t)(xvj_buf + 3 * XVJ_N - 3);
        }
#endif
        g->mem_writes += b->store;                               // T140: before the run (a miss at the first instruction counts too: harmless)
        g->xl_used = tn + tx + (XL_BIAS ? lim + 1 : 0);
        xl_avail = avail;
        xl_evl_set(g);
        if (b->fixed) {
            tentry_fn te = (tentry_fn)(uintptr_t)tx_entry;
            asm volatile("" : "+r"(te));                         // indirect call (ARM)
            npc = te(g, b->code);
        } else {
            ablock_fn f = (ablock_fn)(uintptr_t)b->code;
            asm volatile("" : "+r"(f));
            npc = f(g);
        }
#if defined(ARM9) && !defined(ODSI_DEV)
    ran:
#endif
        g->phase = GBA_PH_XL;
        if (__builtin_expect(xl_avcut, 0)) { avail -= xl_avcut; xl_avcut = 0; }   // T105: a store moved the next event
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
        if (g->xl_slot == 2 || g->xl_slot == 4 || (!gba_xlnoxlink && g->xl_slot == 6)) dyn = g->xl_slot;     // v100: atx_dyn (ARM target): fill dtab_a; v146b 4: ARM BX to Thumb: dtab
        else if (g->xl_slot & 1) {                                    // v61: an ARM slot word (tagged)
            link_slot = (u32 *)(uintptr_t)(g->xl_slot & ~1u);
            link_arm = true;
        } else if (g->xl_slot) {                                      // left through a link slot: its literal
            u32 ins = *(const u32 *)(uintptr_t)g->xl_slot;            // ldr pc, [pc, #off]
            if (ins & (1u << 23)) link_slot = (u32 *)(uintptr_t)(g->xl_slot + 8 + (ins & 0xFFF));
            else if (!(ins & 0xFFF)) { link_slot = (u32 *)(uintptr_t)(g->xl_slot + 8); link_pcw = link_slot - 1; }
            else { link_slot = (u32 *)(uintptr_t)(g->xl_slot + 4); link_pcw = (u32 *)(uintptr_t)(g->xl_slot - 32); }   // exit_dyn
        }
        // A previous jump to the same entry is also a valid hotness
        // hint. Never read the verification journal as a guest PC.
        apc_pc = 1;
        if (dyn == 2 && !gba_xlnoapc
#ifdef ODSI_DEV
            && !gba_xlverify
#endif
            && g->xl_apcx == npc) apc_pc = npc;
        u32 v = g->jit_dyn_n, n = v & 0xFFFF;
        if (XL_BIAS) v = n = XL_CNT(v) + g->xl_used - tn - tx;
        else if (ONE_CNT) { n += v >> 16; v = n; }                    // T99: all cycles (>= the instructions; 0: the first one missed)
#ifdef ODSI_DEV
        if (gba_xlverify && n && g->frames >= gba_xlverify) {
            u32 pr[16], p_nzcv = g->nzcv, p_cpsr = g->cpsr; u8 p_pfc = g->pf_c, p_ns = g->t_nseq;
            memcpy(pr, g->r, sizeof(pr));
            u32 p_spsr = g->spsr;
            memcpy(p_bk, (u8 *)g + offsetof(gba_t, bank_r13), sizeof(p_bk));
            u64 c_cyc = g->cycles, c_ins = g->instructions; u32 c_tp = g->tick_pending, c_ip = g->ins_pending;
            u32 c_brk = g->brk, c_mw = g->mem_writes, c_ep = g->epoch, c_ne = g->next_event;
            // Undo the native stores (journal, reverse order), keep their final values.
            u32 *je = (u32 *)(uintptr_t)g->xvj_ptr, nj = je ? (u32)(je - xvj_buf) / 3 : 0;
            bool jfull = !je || nj >= XVJ_N - 1;
            g->xvj_ptr = 0;
            for (u32 k = 0; k < nj; k++) xvj_fin[k] = xv_rd(xvj_buf[3 * k], xvj_buf[3 * k + 2]);
            for (u32 k = nj; k-- > 0; ) xv_wr(xvj_buf[3 * k], xvj_buf[3 * k + 2], xvj_buf[3 * k + 1]);
            memcpy(g->r, xv_r, sizeof(xv_r)); g->nzcv = xv_nzcv; g->cpsr = xv_cpsr; g->pf_c = xv_pfc; g->t_nseq = xv_ns;
            g->spsr = xv_spsr; memcpy((u8 *)g + offsetof(gba_t, bank_r13), xv_bk, sizeof(xv_bk));   // T31: was not restored (replay read the new mode's SPSR)
            u32 epc = 0;
            u32 cyc = gba_verify_steps(g, pc, t_run, n, &epc);
            int mbad = -1;
            u32 mb_iv = 0;                                         // T31: the replay's value (read before the native result goes back)
            for (u32 k = 0; k < nj && mbad < 0; k++)
                if ((mb_iv = xv_rd(xvj_buf[3 * k], xvj_buf[3 * k + 2])) != xvj_fin[k]) mbad = (int)k;
            for (u32 k = 0; k < nj; k++) xv_wr(xvj_buf[3 * k], xvj_buf[3 * k + 2], xvj_fin[k]);   // native result back
            bool bad = cyc != n + (v >> 16) || epc != npc || g->pf_c != p_pfc;
            int rbad = -1;
            for (int k = 0; k < 15 && rbad < 0; k++) if (g->r[k] != pr[k]) rbad = k;
            if (rbad >= 0 || mbad >= 0) bad = true;
            if (g->spsr != p_spsr || memcmp((u8 *)g + offsetof(gba_t, bank_r13), p_bk, sizeof(p_bk))) { bad = true; if (rbad < 0) rbad = 16; }   // T31: banked state too (16: no register differs)
            if (jfull) bad = false;                                // journal overflow: cannot undo
            if (bad && mbad >= 0 && xv_bad < 40)
                TRAPLOG("XL_VMEM", "key=%08lx host_addr=%08lx native=%08lx interp=%08lx w=%lu", (unsigned long)(pc | t_run),
                        (unsigned long)xvj_buf[3 * mbad], (unsigned long)xvj_fin[mbad],
                        (unsigned long)mb_iv, (unsigned long)xvj_buf[3 * mbad + 2]);   // T31: was read after the restore (always = native)
            if ((pc | t_run) == gba_xldump && xv_bad < 400) {
                xv_bad++;
                TRAPLOG("XL_VK", "key=%08lx n=%lu native=%lu interp=%lu npc=%08lx ipc=%08lx store=%d", (unsigned long)(pc | t_run), (unsigned long)n,
                        (unsigned long)(n + (v >> 16)), (unsigned long)cyc, (unsigned long)npc, (unsigned long)epc, b->store);
            }
            if (bad && xv_bad++ < 40)
                TRAPLOG("XL_VERIFY", "key=%08lx n=%lu native_cyc=%lu interp_cyc=%lu npc=%08lx ipc=%08lx pfc=%u/%u reg=%d nat=%08lx int=%08lx store=%d chain=%d",
                        (unsigned long)(pc | t_run), (unsigned long)n, (unsigned long)(n + (v >> 16)), (unsigned long)cyc,
                        (unsigned long)npc, (unsigned long)epc, p_pfc, g->pf_c, rbad, (unsigned long)(rbad >= 0 && rbad < 16 ? pr[rbad] : 0), (unsigned long)(rbad >= 0 && rbad < 16 ? g->r[rbad] : 0), b->store, chain);
            memcpy(g->r, pr, sizeof(pr)); g->nzcv = p_nzcv; g->cpsr = p_cpsr; g->pf_c = p_pfc; g->t_nseq = p_ns;
            g->spsr = p_spsr; memcpy((u8 *)g + offsetof(gba_t, bank_r13), p_bk, sizeof(p_bk));   // T31: the native result
            g->cycles = c_cyc; g->instructions = c_ins; g->tick_pending = c_tp; g->ins_pending = c_ip;
            g->brk = c_brk; g->mem_writes = c_mw; g->epoch = c_ep; g->next_event = c_ne;
        }
#endif
#ifdef ODSI_DEV
        xe_n[7]++;                                               // native runs
        if (g->xl_slot) xe_n[8]++;                               // left through a link slot (target not linked yet)
        {   // run exit kind: 0 none, 1 cpsr change, 2 ARM dyn, 3 ARM slot, 4 Thumb dyn slot, 5 Thumb static slot, 6 n=0, 7 miss (xl_seq 2)
            u32 s = g->xl_slot, k = (npc_tag || s == 4 || s == 6) ? 1 : s == 2 ? 2 : (s & 1) ? 3 : s ? (((*(const u32 *)(uintptr_t)s) & (1u << 23)) ? 5 : 4) : 0;
            if (!(g->jit_dyn_n & 0xFFFF)) k = 6; else if (g->xl_seq == 2) k = 7;
            rk_n[k]++;
            if (k == 0 || k == 7 || k == 1 || k == 2) {
                u32 key = (npc & ~1u) | t | (k == 7 ? 0x80000000u : k == 1 ? 0x40000000u : k == 2 ? 0x20000000u : 0), i, lo = 0;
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
#ifdef XL_PROF
        jita_stats.runs++;
        b->runs++; b->insns += n;
#endif
        pc = npc;
        if (cstop) { XE(9); goto event; }                         // DEV xe_n[9]: chain ends at a CPSR change
        // v90: the block left at an instruction that missed (memory / I/O the
        // native path refused). A block entered there would miss again at
        // its first instruction (n = 0): go to the interpreter now.
#ifdef ODSI_DEV
        if (g->xl_seq == 2 && !gba_xlmissretry) { static int shown; if (xe_n[5] > 100000 && shown++ < 12) TRAPLOG("GBA_XL_MISSAT", "pc=%08lx r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx", (unsigned long)pc, (unsigned long)g->r[0], (unsigned long)g->r[1], (unsigned long)g->r[2], (unsigned long)g->r[3], (unsigned long)g->r[4]); }
#endif
#if defined(ARM9) && !defined(ODSI_DEV)
        if (g->xl_seq == 2 && left > 0x40000000u) {              // T212: a DMA start by STMIA: done here, then on in native code
            extern u32 xl_iodue;
            u32 xl_due(gba_t *g, u32 *ppc, u32 n, u32 x) __attribute__((long_call)), gba_xl_stm(gba_t *g, u32 pc, u32 t, u32 n, u32 x), k;
            if (xl_iodue && (k = xl_due(g, &pc, tn, tx)) != 0) { // T214: 1, 2: the instruction is done; ~0: only the sync
                tn = tx = 0; xl_moved = 1; t = (g->cpsr >> 5) & 1;
                g->xl_seq = 1;
                if (k == 2) { chain++; break; }
                if (k == 1) goto event;
                avail = g->next_event - g->tick_pending - g->ins_pending; iret = 1;
                link_slot = NULL; link_pcw = NULL; link_arm = false; link_seq = false; dyn = 0; continue;
            }
            k = gba_xl_stm(g, pc, t, tn, tx);
            if (k) { tn += 1; tx += k - 1; pc += t ? 2 : 4; g->xl_seq = 1; link_slot = NULL; link_pcw = NULL; link_arm = false; link_seq = false; dyn = 0; continue; }
        }
#endif
        if (g->xl_seq == 2 && !gba_xlmissretry) { XE(5); N0(pc | 0x80000000u); chain++; break; }
        continue;
    swi_wait: {
        u32 x;
        pc = gba_xl_swiwait(g, pc, swop, &x);                    // sets brk: the chain stops
        tn += 1; tx += x;
        g->xl_seq = 0;
    }
    event: {                                                      // T100: the event point here, then the next block
        if (left < 0x40000000 || g->on_trace) { chain++; break; }
        u32 a = gba_xl_event(g, &pc, tn, tx, !g->xl_seq);
        tn = tx = 0; xl_moved = 1;
        t = (g->cpsr >> 5) & 1;
        if (!a) { chain++; break; }
        avail = a; iret = 1; apc_pc = 1; dyn = 0;
        link_slot = NULL; link_pcw = NULL; link_arm = false; link_seq = false;
        g->xl_seq = 0;                                            // as after a taken exit (the mixer does not set it)
#if defined(ARM9) && !defined(ODSI_DEV)
        {
            xf_t s; s.pc = pc; s.t = t; s.avail = a;
            u32 k = xl_fast(g, &s);
            pc = s.pc; t = s.t; tn = s.tn; tx = s.tx; avail = s.avail; iret = s.iret;
            if (k == 2) { chain++; break; }
            if (k) { b = s.b; npc = s.npc; goto ran; }
        }
#endif
        continue;
    }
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
#ifdef ODSI_DEV
    if (gba_xltrace && tn && g->frames >= gba_xltrace) {          // DEV XLTRACE f: state after every native call (A/B diff)
        static u32 nshown;
        u32 h = g->cpsr ^ g->nzcv;
        for (int i = 0; i < 15; i++) h = (h * 31) ^ g->r[i];
        if (nshown++ < 4000)
            TRAPLOG("XL_TR", "i=%llu pc=%08lx cpsr=%08lx brk=%u cyc=%llu tp=%lu ne=%lu due=%u seq=%u slot=%08lx tn=%lu tx=%lu h=%08lx r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx r6=%08lx r7=%08lx r13=%08lx r14=%08lx nzcv=%08lx",
                    (unsigned long long)(g->instructions + g->ins_pending + tn), (unsigned long)pc, (unsigned long)g->cpsr, g->brk, (unsigned long long)g->cycles,
                    (unsigned long)g->tick_pending, (unsigned long)g->next_event, g->xl_due, g->xl_seq, (unsigned long)g->xl_slot, (unsigned long)tn, (unsigned long)tx, (unsigned long)h,
                    (unsigned long)g->r[0], (unsigned long)g->r[1], (unsigned long)g->r[2], (unsigned long)g->r[3], (unsigned long)g->r[4],
                    (unsigned long)g->r[5], (unsigned long)g->r[6], (unsigned long)g->r[7], (unsigned long)g->r[13], (unsigned long)g->r[14], (unsigned long)g->nzcv);
    }
#endif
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
        for (u32 i = 0; i < A_N; i++)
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
    for (int i = 0; i < 32; i++) if (rk_c[i] * 100 > rk_n[0] + rk_n[7] + rk_n[1] + rk_n[2] && rk_c[i]) TRAPLOG("GBA_JITA_RUNPC", "pc=%08lx n=%lu (bit31: miss, 30: cpsr, 29: arm dyn)", (unsigned long)rk_pc[i], (unsigned long)rk_c[i]);
    TRAPLOG("GBA_JITA_DTAB", "empty=%lu same=%lu other=%lu", (unsigned long)lk_n[6], (unsigned long)lk_n[7], (unsigned long)lk_n[8]);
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
_Static_assert(A_ARENA_WORDS * 4 == 2u << 20, "rom_reserve (gba_run.c) tries this size");
bool jita_alloc(void)
{
#ifndef XLB_HOST
    // v148l: 4 KB aligned + a fixed offset (autorun HEAPOFF): the cache sets of the
    // translated code and the block table no longer follow the BSS end of each build
    // (v148f-k A/Bs: -1.0 to -1.4 % with identical hot code).
    extern u32 gba_heapoff[3];
    if (!arena) { u8 *p = aligned_alloc(4096, A_ARENA_WORDS * 4 + 4096); if (p) arena = (void *)(p + (gba_heapoff[0] & 0xFE0)); }
    if (!atab) {                        // 32-byte aligned: a 32-byte entry (release) is one D-cache line
        u8 *p = aligned_alloc(4096, sizeof(ablock_t) * A_N + 4096);
        if (p) { atab = (void *)(p + (gba_heapoff[1] & 0xFE0)); memset(atab, 0, sizeof(ablock_t) * A_N); }
    }
#else
    if (!arena) arena = aligned_alloc(32, A_ARENA_WORDS * 4);
    if (!atab) {                        // 32-byte aligned: a 32-byte entry (release) is one D-cache line
        atab = aligned_alloc(32, sizeof(ablock_t) * A_N);
        if (atab) memset(atab, 0, sizeof(ablock_t) * A_N);
    }
#endif
    return arena && atab;
}

// T270: a load from a ROM page that is there in part (no entry in rom_pages). Before: the block was left there and the interpreter went
// on (Unbound's mixer: 30,000 cycles each time). The "beq miss" of the full load stubs goes to rp_help: it gets the page (gba_rom_give:
// reads the piece if needed) and returns into the stub behind the test. The fast stub for ROM loads has no address left at that point:
// while a page in part is in use (gba_xl_part) its first word jumps to the full stub.
#ifndef XLB_HOST
#define RP_FN __attribute__((noinline, long_call, section(".latez"), target("thumb"), optimize("Os")))
#define RP_BSS __attribute__((section(".bzz,\"aw\",%nobits@")))
extern u32 gba_rom_parts;
u32 rp_ret[4] RP_BSS;                   // where rp_help returns to: load byte, halfword, word, LDM
static u32 *rp_ldf[3] RP_BSS, rp_was[3] RP_BSS, rp_to[3] RP_BSS;
extern const u32 rp_help[];
__asm__("    .pushsection .latez, \"ax\", %progbits\n    .arm\n    .align 2\n    .global rp_help\n    .type rp_help, %function\nrp_help:\n"
        "    mov     r0, #0\n    b       1f\n    mov     r0, #1\n    b       1f\n    mov     r0, #2\n    b       1f\n    mov     r0, #3\n"
        "1:  stmfd   sp!, {r0-r4, r12, lr, pc}\n"     // [0]: k -> the page, [28]: -> the way back
        "    cmp     r0, #3\n    beq     2f\n"
        "    ldr     r4, =gba_rpart\n    mov     r1, r11, lsl #7\n    mov     r1, r1, lsr #23\n    and     r2, r1, #7\n    add     r4, r4, r2, lsl #4\n"
        "    ldmia   r4, {r0, r2, r3, r12}\n"         // page, pieces, reads left, start: the piece is there (nearly always)
        "    cmp     r0, r1\n    bne     2f\n"
        "    mov     r1, r11, lsl #16\n    mov     r1, r1, lsr #28\n    mov     r2, r2, lsr r1\n    tst     r2, #1\n    cmpne   r3, #0\n    beq     2f\n"
        "    ldr     r1, [sp]\n    ldr     r2, =rp_ret\n    sub     r3, r3, #1\n    str     r3, [r4, #8]\n    ldr     r2, [r2, r1, lsl #2]\n"
        "    str     r12, [sp]\n    str     r2, [sp, #28]\n    ldmfd   sp!, {r0-r4, r12, lr, pc}\n"
        "2:  ldr     r0, [sp]\n    ldr     r2, [sp, #4]\n    ldr     r12, [sp, #20]\n    cmp     r0, #3\n    movne   r2, #1\n"
        "    mov     r4, sp\n    bic     sp, sp, #7\n"
        "    mov     r0, r12\n    mov     r1, r11\n    ldr     r3, =gba_rom_give\n    blx     r3\n"
        "    mov     sp, r4\n    ldr     r1, [r4]\n    ldr     r2, =rp_ret\n    ldr     r2, [r2, r1, lsl #2]\n"
        "    str     r0, [r4]\n    str     r2, [r4, #28]\n"
        "    ldmfd   sp!, {r0-r4, r12, lr, pc}\n    .ltorg\n    .popsection\n");
_Static_assert(sizeof(gba_rpart_t) == 16, "gba_rpart_t");
RP_FN void gba_xl_part(bool on)
{
    for (int i = 0; i < 3; i++) if (rp_ldf[i]) *rp_ldf[i] = on ? rp_to[i] : rp_was[i];
    drain_wb();
}
__attribute__((noinline, section(".latez"), target("thumb"), optimize("Os"))) static void rp_stubs(void)        // after the stubs were made in ITCM
{
    static const u8 am[3] = { 0, 1, 3 };
    for (int i = 0; i < 3; i++) rp_ldf[i] = NULL;
    for (int i = 0; i < 4 && !ovf; i++) {
        u32 *p = i < 3 ? stub_ld[0][am[i]] : rstub_ld[0], *e = i < 3 ? stub_st[0][am[i]] : itcm_base + cn;
        if (!p) continue;
        for (u32 *q = p; q + 2 < e; q++) if (q[0] == (0xE5900000 | OFF_PAGES) && q[1] == 0xE3500000 && q[2] >> 24 == 0x0A) {
            // ldreq pc, [r12, #-..]: through DTCM, no branch out of ITCM (mirror_check: the second image)
            u32 d = (u32)(uintptr_t)tg - (u32)(uintptr_t)(ven_target + DT_VEN + i);
            if (d > 4095) break;
            ven_target[DT_VEN + i] = (u32)(uintptr_t)(rp_help + 2 * i);
            q[2] = 0x051CF000 | d;
            rp_ret[i] = (u32)(uintptr_t)(q + 3);
            break;
        }
        u32 *f = i < 3 ? stub_ldf[2][am[i]] : NULL;
        for (int k = 0; f && k < 16; k++) if (f[k] == 0xE1A0038B) {
            rp_ldf[i] = f + k; rp_was[i] = f[k]; rp_to[i] = 0xEA000000 | ((u32)(p + 1 - (f + k + 2)) & 0xFFFFFF);
            break;
        }
    }
    gba_xl_part(gba_rom_parts != 0);
}
#endif
// (Re)emit the memory stubs into ITCM (their costs depend on WAITCNT).
__attribute__((long_call, noinline)) static void stubs_rebuild(gba_t *g)
{
#ifndef ODSI_DEV
    gba_svb = NULL;                                              // T235: another game, another pool
#endif
    tg = g;
    if (!itcm_base) return;                                  // stubs in the arena: arena_reset emits them
    cb = itcm_base; cn = 0; nlit = 0; ovf = false; climit = itcm_words - 8;
    emit_stubs();
    if (gba_xlstubmain) ovf = true;                          // test: the stubs-in-main-RAM fallback
    tx_itcm = false;
    tx_pad = 0;
    // T81 (Astra #1562, after astra_t63/firstgen3.py tx_pad): the FIQ copy left ITCM (+30 words of room):
    // +30 here keeps every game's tight / tx_pad choice, so the arena offsets stay as before.
    bool tight = cn + 70 >= climit;
    // emit_tx adds three words only for the optional Thumb-to-ARM link.
    // climit already reserves the final eight words. E checks each write.
    bool return_link = !gba_xlnoxlink && !gba_xlnoxla && !gba_xlnodyna && !gba_xlnoalink;
    u32 need_tx = return_link ? 26 : 23;
    if (!ovf && cn + need_tx <= climit && !gba_xltxarena && (!tight || gba_tx_room_old != 1)) {
        u32 cap = e_cap;
        e_cap = 4096;                                        // past the per-block cap (E() stops there)
        u32 cn0 = cn, nl0 = nlit;
        emit_tx();
        e_cap = cap;
        tx_itcm = !ovf;
        if (tx_itcm && tight && !gba_tx_room_old) {
            tx_pad = cn - cn0;
            if (return_link && !gba_xlink_inline && tx_pad >= 3) tx_pad -= 3;
        }
        if (ovf) { cn = cn0; nlit = nl0; ovf = false; }      // v146d: no room for tx: it goes to the arena, the stubs stay
    }
    itcm_stub_end = itcm_stub0 = ovf ? 0 : cn;
    mirror_check();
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
    rp_stubs();
    jita_stub_lo = ovf ? 0 : (u32)(uintptr_t)itcm_base; jita_stub_hi = ovf ? 0 : (u32)(uintptr_t)(itcm_base + cn);
}

#ifndef XLB_HOST
void odsi_xl_io(void);                  // xl_io.s
#endif

#ifndef XLB_HOST
// The SDK configures 32 MB of ITCM from zero, with region 4 covering
// just one 32 KB image. For the duration of a GBA run, let the same
// region cover the upper 16 MB of that window. This puts 0x01800000
// within branch range of the whole NWRAM tier. Keep the region's
// access rights and cache policy. Do nothing with another startup map.
#define XL_MPU_ORIGINAL (0x01000000u | CP15_REGION_SIZE_32KB | 1)
#define XL_MPU_MIRRORS  (0x01000000u | CP15_REGION_SIZE_16MB | 1)
__attribute__((target("arm"), noinline)) void jita_mirror(bool begin)
{
    if (begin && (!tier_base || !mirror_safe || (gba_astra4_off & 128))) return;
    if (!begin && !mirror_on) return;
    int old = enterCriticalSection();
    if (begin) {
        u32 cfg, region, control;
        asm volatile("mrc p15,0,%0,c9,c1,1" : "=r"(cfg));
        asm volatile("mrc p15,0,%0,c6,c4,0" : "=r"(region));
        asm volatile("mrc p15,0,%0,c1,c0,0" : "=r"(control));
        if (region == XL_MPU_ORIGINAL && cfg == (CP15_TCM_SIZE_32MB << 1) &&
            (control & (CP15_CONTROL_ITCM_ENABLE | CP15_CONTROL_ITCM_LOAD_MODE)) == CP15_CONTROL_ITCM_ENABLE) {
            asm volatile("mcr p15,0,%0,c6,c4,0" :: "r"(XL_MPU_MIRRORS) : "memory");
            asm volatile("mrc p15,0,%0,c6,c4,0" : "=r"(region) :: "memory");
            mirror_on = region == XL_MPU_MIRRORS;
            const volatile u32 *copy = (const volatile u32 *)((uintptr_t)itcm_base + XL_ITCM_MIRROR);
            for (u32 i = 0; mirror_on && i < itcm_stub_end; i++)
                if (copy[i] != itcm_base[i]) mirror_on = false;
            if (!mirror_on)
                asm volatile("mcr p15,0,%0,c6,c4,0" :: "r"(XL_MPU_ORIGINAL) : "memory");
        }
    } else {
        asm volatile("mcr p15,0,%0,c6,c4,0" :: "r"(XL_MPU_ORIGINAL) : "memory");
        mirror_on = false;
    }
    leaveCriticalSection(old);
    if (begin && mirror_on) { if (!pool_n) pool_set(); }     // T146: arena_reset came before the mirror
    else if (begin) { pool_flush(); pool_n = 0; }            // no mirror: no pool
    if (begin) TRAPLOG("GBA_TIER", "itcm_mirror=%u", (unsigned)mirror_on);
}
#endif

__attribute__((section(".late9"))) void jita_mem_early(void)   // T195: the tier's memory map, before gba_mem_alloc places the VRAM copy
{
#ifndef XLB_HOST
    if (gba_xltier) tier_init();
#endif
}
bool jita_init(gba_t *g)
{
#ifndef XLB_HOST
    g->xl_io = (u32)(uintptr_t)odsi_xl_io;
#endif
    gba_bus_resolve = xl_site_pc;
    g->bus_site = 0;
    memset(exit_pc, 0, sizeof(exit_pc)); memset(exit_n, 0, sizeof(exit_n));
    memset(&qs, 0, sizeof(qs));                               // T144
    m4a_o = 0;                                                // a new run: no known mixer loop
    jita_m4a_on = 1;
    jita_m4a_found = 0;
    tier_moved = 0; tier_resets = 0; tier_reset_frame = 0; rd_made = 0; tier_chunks = 0;
#ifndef XLB_HOST
    if (gba_xltier) tier_init();
#endif
    if (!gba_xltierhits) gba_xltierhits = tier_end > TIER_END ? 32 : TIER_HITS;   // v150f: 32 with the 640 KB tier (a9lib -2.1 %)
    tier_late = gba_xltierhits; tier_hits = 4; // v150i: per run
    if (!arena || !atab) jita_alloc();
    if (!arena || !atab) return false;
    jita_arena_lo = arena; jita_arena_hi = arena + A_ARENA_WORDS;
    memset(amap, 0, sizeof(amap)); jita_samp_r = jita_samp_w;
    memset(&jita_stats, 0, sizeof(jita_stats));
    xg = g;
    if (!itcm_base) {
        u32 lo = ((u32)(uintptr_t)__itcm_end + 31) & ~31u, hi = DTAB_A_AT;
        if (lo < hi && hi - lo >= 1024) { itcm_base = (u32 *)(uintptr_t)lo; itcm_words = (hi - lo) / 4; }
    }
    stubs_rebuild(g);                                         // costs from this run's WAITCNT
    xl_epoch = g->t_epoch; xl_ws0 = ws0_sig(g); ws12_dep = false;
    arena_reset();
    jita_stats.itcm_free = (itcm_words - itcm_stub_end) * 4;
    jita_stats.flushes = 0;
    g->jit_arm = xlate_enter;
    gba_xl_has = xl_has;
    return true;
}
