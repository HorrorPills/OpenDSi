// OpenDSi GBA core: shared definitions. Clean-room code.
// Source of facts: public GBATEK documentation (CPU, memory map, I/O map).
#ifndef ODSI_GBA_CORE_H
#define ODSI_GBA_CORE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

// GBA_HOT: on the DSi, put the function in ITCM (fast, no wait states) and
// build it as ARM code. On the host it does nothing.
#if defined(ARM9) && defined(__NDS__)
#define GBA_HOT __attribute__((section(".itcm.text.gba"), target("arm"), noinline))
#define GBA_WARM __attribute__((target("arm"), noinline))   // was hot, now rare: main RAM (ITCM space)
// T95: out of ITCM (under 0.2 % of the DSi cycles in the mean of 59 games): the space is for the fixed
// exit and I/O helpers of the translated code (xlate.c arena_reset), 4-13 % from main RAM.
#ifdef ODSI_DEV
#define GBA_COLDIT GBA_WARM
#else
#define GBA_COLDIT __attribute__((section(".late9"), target("arm"), noinline))
#endif
// GBA_HOTREL: ITCM in the release build only. The release ITCM has ~3 KB free
// after the stubs (the DEV tools fill it). Main-RAM code called a few times
// per line costs ~93 cycles per I-cache line on the DSi (DSi pc samples,
// 2026-11-28: event_dist_full 2.3 %, jit_resume, gba_set_mode ~0.9 % each).
#ifdef ODSI_DEV
#define GBA_HOTREL GBA_WARM
#else
#define GBA_HOTREL __attribute__((section(".itcm.text.gbarel"), target("arm"), noinline))
#endif
#define GBA_M4AFAST GBA_COLDIT      // m4a_head / m4a_try (xlate.c); T95: 0.01 % each
// v151g: the mixer itself (gba_m4a_fast, m4a_core2.s) in NWRAM: not run in any of the
// 59 library ROMs (m4a_head finds no mixer loop); its 1.8 KB of ITCM went to the stubs.
#define GBA_M4AMIX __attribute__((section(".nwram.text.m4a_mix"), target("arm"), noinline, long_call))
// GBA_HOTD: ITCM in release (same section as GBA_HOT: identical release
// layout), main RAM in DEV (the DEV tools fill its ITCM; the stubs need room).
#ifdef ODSI_DEV
#define GBA_HOTD GBA_WARM
#else
#define GBA_HOTD GBA_HOT
#endif
// GBA_NW: hot main-RAM code that runs from DSi NWRAM instead (WRAM-C at
// 0x03700000, cached: an I-cache line fill costs ~40 cycles there, ~93 from
// main RAM; BENCH3). Copied at boot (nwcode.c); only GBA-run code may use it.
// v130: each function starts on a 32-byte I-cache line: a change in one
// function no longer shifts the line split of the others (DSi bench A/Bs
// moved +-1.5 fps from 20-byte shifts of run_arm / io_write16 / gba_xl_io).
#ifndef ODSI_NWNOALIGN
#define GBA_NW __attribute__((section(".nwram.text"), aligned(32)))
#else
#define GBA_NW __attribute__((section(".nwram.text")))
#endif
// v144: one section per NWRAM function: the linker script pins each one in
// its own slot (src/tools/hotlayout.py), so a change in one cannot move the others.
#define GBA_NWS(f) __attribute__((section(".nwram.text." #f), aligned(32)))
#define GBA_NWT2 __attribute__((section(".nwtail2"), noinline, target("arm")))   // T107: hot functions that were in main RAM
#define GBA_NWT3 __attribute__((section(".nwtail3"), noinline, target("arm")))
#define GBA_NWT4 __attribute__((section(".nwtail4"), noinline, target("arm"), aligned(32)))   // T146: out of ITCM (8.7 KB, 1.1 % of the time): the room is for hot translated blocks (xlate.c pool)
#define GBA_NWTAIL __attribute__((section(".nwtail"), aligned(32)))   // v144: NWRAM, after all GBA_NW code (see odsi_arm9.ld)
#define GBA_COLD __attribute__((section(".coldtail"), noinline))      // v144: cold main-RAM code, fixed area at the end of .text
#define GBA_ARMFN __attribute__((target("arm")))   // ARM code (faster per instruction than Thumb)
// v150a: hot small variables in DTCM (zeroed by crt0 like .bss; no D-cache miss). a9sim
// (2026-12-12): these 11 symbols took 11.7 % of all main-RAM D-fills (92 cycles each).
// Budget: the DTCM stack room of batch runs is ~3.8 KB and must stay > DTCM_MIN_ROOM 3 KB.
#define GBA_DTCMB __attribute__((section(".sbss.gbahot")))
// v150g: hot tables in NWRAM (cached, D-fill ~25 cycles vs ~80 main RAM; a9sim D-fill ranking):
// GBA_NWB zero-init (.nwbss, zeroed by nwcode_init), GBA_NWR read-only data (copied with the NWRAM code).
// Use only for data first touched after nwcode_init (boot, main.c).
#define GBA_NWB __attribute__((section(".nwbss")))
#define GBA_PSBSS __attribute__((aligned(32), section(".late9x.d")))   // T200: rare, main RAM after the cold area
#define GBA_LATE __attribute__((noinline, long_call, section(".late9x")))
#define GBA_NWR __attribute__((section(".nwram.rodata")))
#else
#define GBA_PSBSS
#define GBA_LATE
#define GBA_DTCMB
#define GBA_NWB
#define GBA_NWR
#define GBA_NW
#define GBA_NWS(f)
#define GBA_NWT3
#define GBA_NWT4
#define GBA_NWT2
#define GBA_NWTAIL
#define GBA_COLD
#define GBA_ARMFN
#define GBA_HOTREL
#define GBA_M4AFAST
#define GBA_M4AMIX
#define GBA_HOT
#define GBA_HOTD
#define GBA_WARM
#define GBA_COLDIT
#endif

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef int16_t s16;
typedef int8_t s8;
typedef uint64_t u64;
typedef int64_t s64;

// CPU modes
enum { M_USR = 0x10, M_FIQ = 0x11, M_IRQ = 0x12, M_SVC = 0x13, M_ABT = 0x17,
       M_UND = 0x1B, M_SYS = 0x1F };

#define F_N (1u << 31)
#define F_Z (1u << 30)
#define F_C (1u << 29)
#define F_V (1u << 28)
#define F_I (1u << 7)
#define F_F (1u << 6)
#define F_T (1u << 5)

typedef enum {
    STOP_NONE = 0,
    STOP_FRAMES,          // reached the frame limit (good)
    STOP_UNDEFINED,       // undefined instruction
    STOP_UNKNOWN_SWI,     // BIOS call not implemented in the HLE BIOS
    STOP_BAD_PC,          // execution left valid memory
    STOP_HALT_FOREVER,    // halted with no IRQ source enabled
} stop_t;

// Cartridge real-time clock (gba_rtc.c). Lives outside gba_t (DTCM is full):
// the frontend always gives the core a pointer. lib: the game has the clock library (SIIRTC_V...).
// T249: live: the clock is there; without the library from the moment the game drives its pins (romhacks with their own clock code: Pokemon Unbound).
typedef struct gba_rtc {
    u8 data, dir, ctrl, chip_sio;      // port registers; SIO as driven by the RTC
    u8 state, bit, shift, cmd, idx, len, status;
    bool cs, sck, have_orig, lib, live;
    u8 buf[7];
    u8 orig[6];                        // ROM bytes under the port registers
    s64 offset;                        // game clock - time source (s)
    u64 (*now)(void *ctx);             // seconds since 2000-01-01; NULL: fixed start + emulated time
    void *ctx;
} gba_rtc_t;

typedef struct gba_s {
    // --- CPU ---
    u32 r[16];
    u32 cpsr;
    // Memory timing (gba_timing.h): costs per region, prefetch buffer state.
    u8 tn16[16], ts16[16], tn32[16], ts32[16];
    u8 pf_en, pf_c, t_nseq;   // prefetch on; credit = halfwords ready * S16 + cycles into the next one; next fetch N
    u8 pf_live;            // translator: running block is Game Pak code with prefetch (stubs update pf_c)
    u8 pf_cap0, pf_nx0, xl_seq, t_epoch;  // WS0: credit cap 8*S16, N16-S16; M3: last native exit sequential (no event point); WAITCNT changes
    u8 tns16[16];          // N16 + S16 per region (Thumb pipeline refill)
    union {
    u32 xl_evl;            // translator T104: (cycles to the next event at the block's entry) << 16; 0: I/O not direct (lazy state, prefetch)
    u32 xvj_ptr; };        // DEV XLVERIFY: native store journal (host addr, old value, width), 0 = off
    union {                // (DTCM is full: one word for two uses)
        u32 xvj_end;       // DEV XLVERIFY: journal end
        u32 xl_apcx;       // translator T14: target of the last translated add pc, pc, Rm (off under XLVERIFY)
    };
    u32 xl_lo, xl_hi;      // translator: GBA source range of the running RAM block (stores into it exit: self-modifying code)
    u32 xl_slot;           // translator: address of the link slot an exit used (0 = none)
    u32 xl_io;             // translator: handler for accesses outside RAM/ROM (odsi_xl_io)
    u32 xl_used;           // translator: cycles of the blocks already run in this xlate_enter call
    u8 mtab[36];           // translator: MUL m cycles by clz of the operand (0..32)
    u8 psg_trig[4];        // PSG channel restarts (write-only bit 15), for the frontend's sound
    u32 spsr;
    u32 bios_last;         // last BIOS fetch: what a BIOS read returns from outside the BIOS
    u32 bus_pc;            // pc of the instruction doing a slow-path read (open bus)
    u32 bus_site;          // v109 translator: miss word of the last native slow read (0 = none): bus_pc from it when needed (gba_bus_resolve)
    u32 nzcv;              // GBA NZCV in bits 31-28 (authoritative; cpsr flags are
                           // published at gba_run exit). Lower bits: ignore.
    u32 epoch, mem_writes, io_reads;   // spin-skip guards (near the start: short offsets)
    u32 jit_dyn_n, jit_dyn_lim;  // translated block: counts out, cycle limit in
    u32 io_mask;           // I/O read classes since the last spin snapshot: 1 DISPSTAT, 2 VCOUNT, 4 other
    u32 bank_r13[6], bank_r14[6], bank_spsr[6];   // usr/sys, fiq, irq, svc, abt, und
    u32 fiq_r8_12[5], usr_r8_12[5];
    bool halted;
    bool intrwait_active;
    u64 cycles;
    u64 instructions;

    // --- memory ---
    u8 *rom;          // whole ROM in RAM (host), or NULL when paging is used
    u32 rom_size;
    // ROM paging (DSi): 64 KB pages. rom_pages[n] points into a cache slot or
    // is NULL; rom_miss() loads the page and returns its pointer.
    u8 *rom_pages[512];
    u8 *(*rom_miss)(void *ctx, u32 o);      // T270: o: place in the ROM; gba_rom_n bytes from there are needed (all in one page)
    u8 *ewram;             // 256 * 1024 bytes, separate buffer (gba_mem_alloc)
    u8 *iwram;             // 32 * 1024 bytes, separate buffer (gba_mem_alloc)
    u8 io[0x400] __attribute__((aligned(4)));
    u8 pal[1024] __attribute__((aligned(4)));
    u8 *vram;             // 96 * 1024 bytes, separate buffer (gba_mem_alloc)
    u8 oam[1024] __attribute__((aligned(4)));
    u8 *sram;             // 128 * 1024 bytes, separate buffer (gba_mem_alloc)   // flash 1M max
    u8 *bios;             // GBA_BIOS_SIZE bytes: synthetic HLE BIOS (IRQ stub only)
    u8 *scratch;          // GBA_SCRATCH_SIZE: temporary (LZ77 window, renderer OAM list)

    // flash state machine
    int flash_state;
    u16 keys;              // KEYINPUT (active low, 0x3FF = none); frontend sets it, then epoch++
    u8 save_type;          // GBA_SAVE_*: set by the frontend before gba_reset
    u8 save_dirty;
    u8 in_dma;
    volatile u8 phase;
    u8 xl_wsink[2];        // v108: translator stores with no effect (EEPROM / no-save cartridges: 0x0E bytes) land here
    u32 iprof_cause;       // DEV IPROF: last native exit pc (0 = re-entry after a break)
    u32 *iprof;            // DEV: interpreted-instruction histogram (256-byte pc buckets), NULL = off     // what the CPU does now (GBA_PH_*): sampled by DS IRQs (profiling only)             // a DMA transfer is running (dma_run): I/O fast path for display registers
    u32 vram_dirty[3];
    // Direct Sound FIFOs A/B: 32 bytes each, one byte played per overflow of
    // the selected timer, DMA1/2 (special timing) refills 16 bytes.
    u8 snd_fifo[2][32];
    u8 snd_r[2], snd_n[2];
    void (*on_sample)(void *ctx, int ch, s8 v);   // frontend audio (NULL = none)     // 1 KB VRAM blocks written since the frontend copied them (96 bits)         // set on every save-chip write (frontend writes the .sav, clears it)
    bool flash_id_mode;
    u8 snd_z[2];           // T361: silence of FIFO channel A / B in the output ring (gba_audio.c; not saved; in a hole of the struct)
    int flash_bank;
    int flash_cmd;

    // timers
    u16 tm_reload[4];
    u32 tm_counter[4];     // 16.16 fixed: counter in high 16 bits of a 32+ space
    u64 tm_last[4];
    u32 tm_delay[4];        // cycles before a started timer counts (start delay; translated starts: + cycles not yet ticked)

    // dma
    u32 dma_src[4], dma_dst[4], dma_cnt[4];

    // video timing
    u32 line_cycle;
    u32 tick_pending;      // cycles run but not yet given to gba_tick
    u32 next_event;        // cycles from the last tick to the next event
    // Spin-loop skip (see gba_run). epoch changes at each event, I/O write,
    // IRQ flag change, timer read and BIOS call; mem_writes at each CPU write.
    u8 brk;                // leave the inner loop (IRQ/halt/limit state may change)
    u32 ins_pending;       // instructions run but not yet added to cycles/instructions
    u32 rom_gen;           // +1 at each ROM page load (a page may be evicted)
    u8 in_loop_sync;       // 1: sync outside an instruction (DMA cycles then are not ticked)
    u8 xl_due;             // M3: native code stopped at a taken branch with the event due: the caller processes it
    u8 irq_lazy;           // v151g: timers whose IRQ overflow is no event (IRQ on, IE bit off): IF may lag; native IF reads leave (offset 0x16BA: irqregs.s)
    u8 hbl_lazy;           // v152d (review E3): set by hb_dist when HBlank starts in VBlank lines run HBlank DMA but are no events
                           // (the DMA runs at the next sync); native no-sync I/O paths go to C (xl_hbl_due: exact check, clears it).
                           // irqregs.s reads 0x16BA as a halfword: either byte sends it to C
    // Block translator hook (DS only; NULL = interpreter only). Runs native
    // code for pc if it ends within 'avail' cycles and 'left' instructions;
    // returns the next pc and sets *n (0 = not run) and *cyc.
    u32 (*jit_arm)(struct gba_s *g, u32 key, u32 avail, u32 left, u32 *n, u32 *extra);  // block translator (key = pc | Thumb)
    u32 spin_pc, spin_epoch, spin_writes, spin_ioreads, spin_cpsr, spin_r[15];
    u64 spin_cycles, spin_ins, spin_skipped;
    u32 spin_miss;         // failed compares since the last snapshot
    // Optional profile (host or DS): raw clock ticks around the halt path and
    // the event sync. NULL = off.
    u32 (*prof_ticks)(void);
    u64 prof_halt, prof_sync;
    u32 prof_events, prof_halts;
    u32 vcount;
    u32 frames;

    // diagnostics
    stop_t stop;
    u32 stop_pc;
    u32 stop_opcode;
    char stop_text[56];    // (written at each stop: also STOP_FRAMES, once per frame)
    // T124: hot words in the DTCM room of the longer text of before (reset: 0)
    u32 h_rpw, h_nope[2], h_late;      // rp_wrapped, wait_nope, late_nope
    u32 tm_owed;                       // T125: cycles up to the last sync that the timers have not got yet (gba_tm_flush)
    u32 sio_on, sio_end;               // T137: serial transfer on the internal clock: on, end time (low word of cycles)
    u32 h_free[3];
    void (*on_io_write)(void *ctx, u32 addr, u32 value, int size, u32 pc);
    void (*on_swi)(void *ctx, u32 num, u32 pc);
    void (*on_frame)(void *ctx, u32 frame);
    void (*on_insn)(void *ctx, u32 pc, u32 op, u32 cpsr);   // debug trace (NULL = off)
    void (*on_poll)(void *ctx);   // called every 32 scanlines (host work, e.g. Wi-Fi)
    void *ctx;
    // Translator hotness filter (in the core struct = DTCM on the DS): one
    // byte per hash slot of branch targets: bits 4-7 = tag (which target owns
    // the slot), bits 0-3 = state: 1..XL_HOT taken-branch count, XL_NEVER: do
    // not call the translator, XL_RUN: a block exists, call it.
    u8 xl_hot[2048];       // 2 KB: 1 KB lost translated targets to collisions (Lazarus 55.0 -> 55.9 fps)
    u8 pipe_n;             // 2: the two fetched opcodes after a store into them (pipe_op)
    u32 pipe_pc, pipe_op[2];   // prefetch on, halfwords ready, cycles into the next one; next fetch N
    u8 xl_thr;             // taken branches before a target is translated (1..13; 0 = XL_HOT)
    // Debug trace (DEV/probe): IRQ entries, spin skips, native runs. NULL = off.
    void (*on_trace)(void *ctx, int kind, u32 a, u32 b, u32 c);
    // Next event as an absolute time (cycles - tick_pending): valid until an
    // I/O write, a DMA end, or the event itself (gba_event_dist).
    u64 ev_abs;
    u8 ev_ok;
    gba_rtc_t *rtc;        // NULL: no cartridge clock
} gba_t;
// T139: release: r10 (the running native code's cycles << 16) starts at -(limit + 1), so "event due after this taken branch"
// is r10 >= 0; g->xl_used holds the cycles before the run + limit + 1 (the sum is the same), g->jit_dyn_lim is -1 << 16.
#if defined(ARM9) && defined(__NDS__) && !defined(ODSI_DEV) && !defined(XLB_HOST)
#define XL_BIAS 1
#define XL_CNT(r) ((u32)((s32)(r) >> 16))
#else
#define XL_BIAS 0
#define XL_CNT(r) (((r) & 0xFFFF) + ((r) >> 16))
#endif


// Per-line display effects (frontend; NULL = off; gba_mem.c): writes to
// display registers 0x10-0x57 during lines 0-159 (CPU or DMA), two words
// each: line << 24 | offset << 16 | new value, then the old value. The
// frontend reads and clears it at VBlank. Not part of the GBA state.
extern u32 *gba_lnlog, gba_lnlog_n, gba_lnlog_max;
void gba_sio_start(gba_t *g);           // T137


#define XL_HOT 6
#define XL_NEVER 14
#define XL_RUN 15
static inline u32 xl_slot(u32 key) { return ((key >> 1) ^ (key >> 12)) & 2047; }
static inline u32 xl_tag(u32 key) { return ((key >> 13) ^ (key >> 21) ^ (key >> 4)) & 15; }
// T24c: keys with code (set at translation, cleared at arena reset; evicted keys stay set,
// so a set bit means only 'maybe': jit_resume then asks the translator).
extern u8 gba_xl_bm[2048];
extern u32 (*gba_xl_has)(u32 key);
static inline u32 xl_bm_ix(u32 key) { return ((key >> 1) ^ (key >> 15)) & 16383; }
// true: call the translator for this branch target (hot or translated).
static inline bool xl_want(gba_t *g, u32 key)
{
    u8 *c = &g->xl_hot[xl_slot(key)];
    u32 v = *c, tg = xl_tag(key);
    if ((v >> 4) != tg) { *c = (u8)(tg << 4 | 1); return false; }   // new owner
    v &= 15;
    if (v == XL_RUN) return true;
    u32 thr = g->xl_thr ? g->xl_thr : XL_HOT;
    if (v >= thr) return false;
    *c = (u8)(tg << 4 | (v + 1));
    return v + 1 == thr;
}
// T14: the target of a taken `add pc, pc, Rm{, shift}` (a computed jump into
// a table of code: Driver 2 column renderer, 128 entries that each run on to
// the table end, ~11 visits per entry per 390 frames: never XL_HOT). Called
// after xl_want said no: translate it now unless it was refused (NEVER) or
// waits for a block (state at the threshold). gba_xl_apck tells the
// translator to end this block at the next 256-byte boundary, so the
// continuations of all entries share their keys and get hot.
extern u32 gba_xlnoapc, gba_xl_apck;   // A/B: 1 = counted as any other target (before T14)
static inline bool xl_apc(gba_t *g, u32 key)
{
    if (gba_xlnoapc) return false;
    u32 v = g->xl_hot[xl_slot(key)] & 15;
    if (v >= (g->xl_thr ? g->xl_thr : XL_HOT)) return false;
    gba_xl_apck = key;
    return true;
}

// gba_mem.c
u8  gba_read8(gba_t *g, u32 a);
u16 gba_read16(gba_t *g, u32 a);
u32 gba_read32(gba_t *g, u32 a);
bool gba_copy_plain(gba_t *g, u32 s, u32 d, u32 count, bool word, bool fixed_src);
void gba_write8(gba_t *g, u32 a, u8 v);
extern void (*gba_long_beat)(void);   // gba_bios.c: progress hook of long BIOS calls (frontend watchdog)
void gba_write16(gba_t *g, u32 a, u16 v);
void gba_write32(gba_t *g, u32 a, u32 v);
void gba_tick(gba_t *g, u32 cycles);
u32  gba_event_dist(gba_t *g);
u32  gba_obs_dist(gba_t *g);    // cycles to the next change visible by an I/O read
u32  gba_line_dist(gba_t *g, bool hblank);  // cycles to the next line end (or HBlank start)  // cycles to the next video/timer event (>= 1)
u32 gba_io_read_ns(gba_t *g, u32 a, u32 size);   // v148v: I/O load without sync (event-only registers)
void gba_sync(gba_t *g);        // give pending cycles to gba_tick now       // video, timers, DMA timing, IRQ flags
bool gba_irq_pending(gba_t *g);

// gba_cpu.c
void gba_reset(gba_t *g);
void gba_run(gba_t *g, u32 max_frames, u64 max_instructions);
void gba_set_mode(gba_t *g, u32 mode);
void gba_msr_cpsr(gba_t *g, u32 v, u32 op);   // v68: MSR CPSR for translated code (gba_cpu.c)

// gba_bios.c
bool gba_hle_swi(gba_t *g, u32 num);       // false = unknown SWI
void gba_soft_reset(gba_t *g, u32 entry);    // SWI 0x00 SoftReset: CPU state, jump to entry
void gba_timer_advance(gba_t *g, int n, u32 cyc);   // one timer only (no cascade, n >= 2; an IRQ overflow sets IF: v152a)
// gba_m4a.c: the sound engine's mixer loop, run natively.
bool gba_m4a_at(const gba_t *g, u32 o);      // the loop's outer head is at IWRAM o
u32 gba_m4a_run(gba_t *g, u32 pc, u32 avail, u32 left, u32 *n, u32 *x);
u32 gba_m4a_run_at(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n, u32 *x);
__attribute__((long_call)) void gba_tm_lazy(gba_t *g, u32 off, u32 v);   // v151g: g->irq_lazy (gba_mem.c)
GBA_M4AMIX u32 gba_m4a_fast(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n, u32 *x);   // ARM9: lean path, *n = 0 when not run   // at: 1 = O, 2 = L (checked)
// Cartridge clock (g->rtc != NULL).
void gba_rtc_reset(gba_t *g);                // from gba_reset
void gba_eeprom_reset(void);                 // from gba_reset (save type EEPROM)
void gba_dma_reset(void);                    // from gba_reset: DMA latches
// Savestates (gba_state.c). Same format on the host and the DSi (fields one
// by one, little-endian; no pointers). Save after gba_run returned; load
// after gba_reset with the same ROM, before the translator runs any code.
#define GBA_STATE_MAX (GBA_EWRAM_SIZE + GBA_IWRAM_SIZE + GBA_VRAM_SIZE + GBA_SRAM_SIZE + 8 * 1024)
u32 gba_state_save(const gba_t *g, u8 *out, u32 cap);        // bytes written, 0: too small
int gba_state_load(gba_t *g, const u8 *in, u32 n);          // 0 ok; < 0: bad file, other ROM, other version
int gba_state_load_fn(gba_t *g, u32 (*rd)(void *ctx, void *dst, u32 n), void *ctx);   // the same, from a stream
u32 gba_rom_id(gba_t *g);                                    // CRC of the ROM header (0xA0-0xBF): which ROM a state is for
void *gba_dma_state(u32 *n);
void *gba_eeprom_state(u32 *n);
void *gba_spin_state(u32 i, u32 *n);
void gba_spin_late_reset(gba_t *g);
void gba_tm_settle(gba_t *g);
// T125: before any use of tm_counter / tm_last / tm_delay, a reload, or the sound FIFOs outside gba_tick
static inline __attribute__((always_inline)) void gba_tm_flush(gba_t *g) { if (__builtin_expect(g->tm_owed, 0)) gba_tm_settle(g); }
// T327: what the next event of the timers and the sound was made of, in cycles from 'base': the overflow at which each FIFO asks for data (so; valid: bit in sv),
// all other timer events (oth), the lines (lin). Right as long as ev_ok is set.
typedef struct { u64 base; u32 so[2], per[2], oth, lin; u8 sv; } evs_t;       // per (T331): cycles per sample; a new timer setting clears ev_ok
extern evs_t evs;
extern u64 ev_oabs, ev_tabs;
extern u8 ev_split, ev_hb, ev_sndoff;
// FIFO ch asks dk samples later than before. false: not known, ev_ok cleared (a new search).
static inline __attribute__((always_inline)) bool ev_sfix(gba_t *g, u32 ch, u32 dk)
{
    if (g->ev_ok && ev_split && ((evs.sv >> ch) & 1)) {
        u32 x = evs.so[ch] + dk * evs.per[ch];
        if (!(x >> 30)) {
            evs.so[ch] = x;
            if (evs.so[ch ^ 1] < x) x = evs.so[ch ^ 1];
            if (evs.oth < x) x = evs.oth;
            ev_tabs = evs.base + x;
            return true;
        }
    }
    g->ev_ok = 0;
    return false;
}
#ifdef __NDS__
__attribute__((long_call))
#endif
void ev_sfix_c(gba_t *g, u32 ch, u32 dk);
#define GBAA_RING 8192u                      // T360: bytes of an output ring (gba_audio.c)
void *gba_atan_state(u32 i, u32 *n);
void gba_rtc_write(gba_t *g, u32 a, u16 v);  // port write (0x080000C4-C9)
void gba_rtc_patch(gba_t *g, u8 *page0);     // port values into a (re)loaded ROM page 0
#define GBA_PRM_MAX 12288u                   // T180: words of RAM code records
#define GBA_PRE_LOW 5440u                    // T256: the first part of the list, before the RAM records in the file
#define GBA_PRE_MAX 10880u                   // T176: blocks in the list of a game (xlate.c, gba_run.c)
typedef struct { u32 page, have, left; u8 *p; } gba_rpart_t;
extern gba_rpart_t gba_rpart[8];             // T270: pages read in part (by page & 7): pieces of 4 KB there, reads left before the rest is read at once
extern u32 gba_rom_n;
__attribute__((long_call)) u32 gba_m4a_any(gba_t *g, u32 pc, int at, u32 avail, u32 left, u32 *n, u32 *x);
const u8 *gba_rom_part(gba_t *g, u32 a, u32 *end);   // T270: the page of a with 1 KB from a on there, read now if needed; *end: the end of what is there
u8 *gba_rom_page0(gba_t *g);                 // ROM page 0 (loads it)
u8 *gba_rom_page0_loaded(gba_t *g);          // ROM page 0 if in memory, else NULL
void gba_bios_init(gba_t *g);

// Aligned word/halfword access to byte arrays (no strict-aliasing fault).
typedef u32 __attribute__((may_alias, aligned(4))) u32a;
typedef u16 __attribute__((may_alias, aligned(2))) u16a;

#define GBA_EWRAM_SIZE (256 * 1024)
#define GBA_IWRAM_SIZE (32 * 1024)
#define GBA_VRAM_SIZE  (96 * 1024)
#define GBA_SRAM_SIZE  (128 * 1024)
// Save chip on the 8-bit bus at 0x0E000000 (0 = default Flash 128 KB).
enum { GBA_PH_OTHER, GBA_PH_INTERP, GBA_PH_NATIVE, GBA_PH_XL, GBA_PH_TRANSL, GBA_PH_HALT, GBA_PH_SYNC, GBA_PH_FRAME, GBA_PH_SD };
extern u32 (*gba_bus_resolve)(const u32 *site);   // translator: the GBA pc of a native read's miss word (0: unknown)
static inline void gba_bus_fix(gba_t *g)          // v109: a native read's bus_pc, before it is used or its code goes
{
    if (g->bus_site) { u32 p = gba_bus_resolve((const u32 *)(uintptr_t)g->bus_site); if (p) g->bus_pc = p; g->bus_site = 0; }
}
enum { GBA_SAVE_FLASH128 = 0, GBA_SAVE_FLASH64, GBA_SAVE_SRAM, GBA_SAVE_NONE, GBA_SAVE_EEPROM };
bool gba_sram_patch(const u8 *p, u32 n);     // T137
int gba_save_type_from_tag(const char *tag);   // "FLASH1M_V..." etc. -> GBA_SAVE_*

#define GBA_SCRATCH_SIZE 4096     // LZ77 and the renderer never run at the same time
#define GBA_BIOS_SIZE  512          // HLE BIOS: IRQ vector + handler; the rest of 0x0000-0x3FFF reads 0

// The large memories are separate buffers, so the core struct (registers,
// I/O, palette, OAM, page table) is small enough for DTCM on the DS.
bool gba_mem_alloc(gba_t *g);
// Written-page marks for translated RAM code (one byte per 256 bytes of EWRAM
// and of IWRAM): 0 = written since the translator last looked. Every write to
// EWRAM/IWRAM clears its page's byte. The mark of a host byte h is at
// gba_rdirty[(h - ewram) >> 8] (translated stores compute it so). v151a: IWRAM
// can be in DSi NWRAM, far from EWRAM: its marks are at gba_rdirty_iw =
// gba_rdirty + ((iwram - ewram) >> 8). Page numbers (rpage): EWRAM 0..1023,
// IWRAM 1024..1151; gba_rdp(p) gives the mark byte of page p.
#define GBA_RPAGES ((GBA_EWRAM_SIZE + GBA_IWRAM_SIZE) >> 8)
extern u8 *gba_rdirty, *gba_rdirty_iw;
// T245: an IRQ during IntrWait: the BIOS has r12 = 04000000h then, and handlers use it (Bubble Bobble Old & New: strh r0, [r12, #-8] = the
// flag at 03007FF8h). The game's own r12 is on the IRQ stack and comes back. The address of the waiting SWI is kept in the FIQ bank's r12 (a
// GBA has no FIQ). ret: where the IRQ returns to; a second IRQ inside the handler is not in the wait.
#define GBA_IRQ_LINE(g) (*(u16 *)&(g)->io[0x200] & *(u16 *)&(g)->io[0x202] & 5)     // a VBlank or VCOUNT IRQ
#if defined(ARM9)
__attribute__((long_call))
#endif
void gba_irq_poll(gba_t *g, u32 *ppc);
#if defined(ARM9)
__attribute__((long_call))
#endif
u32 gba_irq_pre(gba_t *g, u32 *ppc);
#define GBA_WAIT_PC(g) ((g)->fiq_r8_12[4])
static inline bool gba_in_wait(const gba_t *g, u32 ret) { return __builtin_expect(g->intrwait_active, 0) && GBA_WAIT_PC(g) == ret; }
extern const u8 *gba_iw_host;                  // T95: = g->iwram (the two mark arrays are separate blocks)
static inline u8 *gba_rdp(u32 p)
{
    return p < (GBA_EWRAM_SIZE >> 8) ? gba_rdirty + p : gba_rdirty_iw + (p - (GBA_EWRAM_SIZE >> 8));
}
static inline void gba_rmark(u32 a)            // a: GBA address in region 2 or 3
{
    if ((a >> 24) == 2) gba_rdirty[(a & 0x3FFFF) >> 8] = 0;
    else gba_rdirty_iw[(a & 0x7FFF) >> 8] = 0;
}
static inline void gba_rmark_host(const u8 *ewram, const u8 *h, u32 bytes)   // host span inside EWRAM/IWRAM
{
    if (!bytes) return;
    u32 o = (u32)(h - gba_iw_host);
    u8 *m = gba_rdirty_iw;
    if (o >= GBA_IWRAM_SIZE) { o = (u32)(h - ewram); m = gba_rdirty; }
    for (u32 p = o >> 8; p <= (o + bytes - 1) >> 8; p++) m[p] = 0;
}
void gba_mem_free(gba_t *g);

// Add the pending instruction count to cycles and instructions (1 cycle
// each). Called before anything reads them.
extern u8 gba_vmark[96];
static inline void gba_vmark_fold(gba_t *g)
{
    u32 *m = (u32 *)(void *)gba_vmark;
    for (u32 w = 0; w < 24; w++) {
        u32 v = m[w] ^ 0x01010101u;
        if (!v) continue;
        m[w] = 0x01010101u;
        v = (v | v >> 7 | v >> 14 | v >> 21) & 15;           // bytes 0-3 -> bits 0-3
        g->vram_dirty[w >> 3] |= v << ((w & 7) * 4);
    }
}
static inline void gba_fold(gba_t *g)
{
    g->cycles += g->ins_pending;
    g->instructions += g->ins_pending;
    g->tick_pending += g->ins_pending;      // 1 cycle each, not yet ticked
    g->ins_pending = 0;
}

// Extra cycles inside an instruction (waits, MUL, BIOS calls): counted and
// ticked later. Always added after the instruction's last memory access.
#define GBA_CYC(g, n) do { u32 n_ = (n); (g)->cycles += n_; (g)->tick_pending += n_; } while (0)   // n once: it can be a timing call


#ifdef ARM9
__attribute__((long_call))
#endif
void gba_frame_cb(gba_t *g);      // T267 (gba_mem.c)
#define IO16(g, off) (*(u16 *)&(g)->io[(off)])

#endif
