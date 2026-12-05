# OpenDSi "magic" plan (2026-11-30): every game at a steady 60 fps

Decision (user, 2026-11-30: "what is closer to magic ... GO WITH THAT"):
the goal is the player's experience: every GBA game and romhack at a steady
60 fps, correct behavior, no crashes. Cycle-exactness against the real
GBA's Game Pak prefetch buffer is invisible to the player and is the main
source of overhead (the early proof of concept translated Thumb at 4.3 DSi
cycles per GBA instruction; the exact model costs ~45). So:

- New branch `magic` (from `timing` HEAD). `timing` stays as the archive of
  the exact model; `main` stays at v70b until `magic` meets its merge rule.
- A simpler, deterministic timing model, the **fast model (FM)**. The Mac
  probe and the DSi use the same model, so every DSi result is still
  checked bit-for-bit against the Mac (new references, made once by a
  script).
- Then native-speed paths that the fast model makes possible.

Read PLAN_SPEED.md sections 2 (rules) and 3 (tools) first: they all still
apply, with one change: "exact" now means "equal to the Mac probe running
the same code (fast model)". The old reference CRCs are no longer valid on
`magic`; use the table made by `src/tools/makerefs.sh` (M0).

## Measured facts (do not repeat)

- DSi time split (release PC sampler, v70c): memory stubs 8-25 %,
  interpreter 11-32 %, I/O in C 5-12 %, dispatcher 4-11 %, events/timing
  6-11 %, the game's translated code only 10-20 %.
- Prefetch credit code alone: 7-13 % (XLNOTIME test).
- Interpreter time = mostly "after a break" re-entry. AW2: 511k refused
  resumes because the pc is ARM code in ROM (ARM-in-ROM is not translated:
  the exact prefetch model is per halfword in the interpreter, per unit in
  the translator). GS2: 463k refused because `t_nseq` was set.
- v73 (resume with t_nseq in RAM code): no gain. v72 (charge N-S): wrong
  (double charge after a ROM data access).

## The fast model (FM), exact definition

Same as today unless listed. All costs are in GBA cycles; the tables
`tn16/ts16/tn32/ts32/tns16` (gba_timing_update) stay as they are.

1. Opcode fetch (sequential): code in the Game Pak (0x08-0x0D) with
   prefetch enabled (WAITCNT bit 14, `g->pf_en`): **1 cycle per halfword**
   (Thumb 1, ARM 2). All other cases: `ts16` (Thumb) / `ts32` (ARM) of the
   code region, as today without prefetch. No N fetch after a data access
   or after a DMA: the `t_nseq` rule is removed (always S).
2. Branch / pc write refill: unchanged (`t_branch`: N + S of the target).
3. Data access: unchanged cost: N of the region for the first access, S for
   the next ones (LDM/STM), + internal cycles (loads +1). No side effects
   on any prefetch state.
4. No prefetch buffer: `pf_c`, `t_pf_run`, the credit cap and every credit
   update are gone (fields may stay in gba_t, unused).
5. MUL m cycles from the operand: unchanged. Events, IRQs, DMA timing,
   spin skips, budgets: unchanged.

Why this is safe for the games: wait states and N/S stay, so the game's
CPU pace stays close to a real GBA (the old 1-cycle model was ~2-3x too
fast). Rule 1 makes prefetch-enabled ROM code a bit faster than real
hardware (the buffer is always ready): heavy scenes lag less than on a
GBA, never more. Everything stays deterministic.

## Phases (in order; one at a time; measure each on the DSi)

### M0. References for the fast model (Mac only)
- `src/tools/makerefs.sh`: runs `src/tools/gbaprobe/gbaprobe` for every
  test (game, frames, keys as used by dsibench.sh, frbench.sh,
  emu_games.sh defaults, the melonDS crash-check set, stress and sw0-sw7
  (600), lines, timing ROMs) and writes `src/tools/refs.txt` (one line per
  test: id frames crc). Use the ROM paths on the Mac (TEST_ROMS/...,
  emu/sd/roms/gba/..., src/tools/stressrom/*.gba). Keys: convert DSi key
  scripts with keys2host.py.
- Change dsibench.sh, frbench.sh (its reference argument), lzbench callers
  and emu_games.sh default refs to read refs.txt (by id), so a model change
  needs only `makerefs.sh` again.
- First run on the unchanged code (exact model): every CRC must equal the
  current references (this proves the script). Commit.

### M1. The fast model in the core and the translator
Branch `magic`. Implement FM in:
- `src/gbacore/gba_timing.h`: t_fetch, t_fetch16_inl (rule 1, no t_nseq,
  no pf_c), t_data (no pf_c/t_nseq side effects), t_pf_run (no-op),
  t_icyc (no credit), t_branch (cost unchanged).
- `src/gbacore/gba_cpu.c`, `gba_mem.c`: every other use of t_nseq / pf_c
  (DMA end sets t_nseq: remove; jit_resume's t_nseq refusal disappears).
- `src/arm9/source/xlate.c`: the translator must charge exactly the same:
  T_SM1 = fetch cost - 1 per instruction (prefetch Game Pak code: 0 for
  Thumb, 1 for ARM; else ts - 1); T_ROMNP / T_NX (N after data) removed;
  tseg/T_K/T_CZERO credit code removed (no emitted credit code);
  stub_time / emit_fe / rstub / xl_io: no pf_c updates (prefetch and
  no-prefetch stub variants become equal: keep the arrays, emit the same);
  rec_w/budget bounds updated to the new costs (T_RMAX, T_DW).
- ARM code in ROM: allow translation also with prefetch on (it was refused
  only because of the per-halfword prefetch model). Check classify/scan and
  `jit_resume` (`!thumb && region not RAM` refusal) and the inner-loop ARM
  hook (`((npc >> 24) - 2) <= 1`): extend them to Game Pak ARM code.
- Rebuild the Mac probe, `makerefs.sh`, commit the new refs.txt.
Tests: Mac probe on all refs (new CRCs, no stop/hang: compare the
`stop=` and frame counts with the old model); melonDS crash check (new
refs); DSi `dsibench.sh <v> <nds> core slow fast` (all EXACT vs the new
refs). Also look at 2-3 screenshots per slow game (DEV SHOTS) to see the
games behave normally.
Expected: +15-30 % on AW2/FE/GS2 (no credit code, ARM-in-ROM native,
fewer refused resumes).

### Course correction (audit 2026-11-30 evening, user: "proceed with what's best for success")
- Stop 3-13 % micro-items in the old structure. The root cost is the
  structure: native code leaves to C at every I/O access and every event;
  the game's own translated code is only 10-20 % of the DSi time.
- Target structure: **native-first**. GBA RAM at native DSi addresses,
  translated instructions close to 1:1, the MPU traps wrong guesses, I/O
  through short fast handlers, events at block boundaries, the
  interpreter only for rare code.
- Verification after M3 (when events move to block boundaries): (a) the
  same DSi run gives the same state CRC every time (determinism); (b) per
  block, the native result (registers, memory) equals the interpreter's
  (XLVERIFY without cycles); (c) games: no hang or crash, scripted
  checkpoints reached. Until then: cycle-equal to the Mac fast model.
- Delegation: the light model only for mechanical work (bench runs,
  references, logs). Core design and debugging stay with the planner.
- M1 lessons: the interpreter's ARM rule "npc == pc + 4 -> no refill"
  (sequential flow) also covers B/BL to the next instruction and BX/MOV pc
  jump tables (index 0); the translator must follow it.

### M2. Inline RAM paths and fast I/O (fast model, still exact)
M2a RESULT (v81): no gain, reverted (see TEST_LOG): the check moved, the cost stayed. Go to M4 (native addresses) for memory; keep M2b.
- M2a: guessed IWRAM/EWRAM loads/stores inline (flag-free range check,
  host address, static timing; miss -> the existing stub out of line). No
  call, no push/pop. Memory stubs are 13-29 % of DSi time on v80c.
- M2b: KEYINPUT fast path in odsi_xl_io (AW2: 5.04 M of 5.6 M I/O calls),
  then the next top I/O addresses (DEV hit table in xlate.c).

### M3 DESIGN (2026-11-30): events at taken branches (keeps DSi = Mac bit-exact)
Model rule (interpreter and translator alike): a due event (next_event
reached: lines, timers, DMA, frame end, IRQ raise) is processed only
(a) after a taken branch / pc write (the interpreter's thumb_done and the
ARM loop's npc != pc + 4 path), (b) at an I/O access that syncs (as now),
(c) in halt / SWI. Sequential instructions no longer check (the Thumb tail's
`--bud <= 0 -> loop_sync` and the ARM loop's per-instruction check go).
Events are late by at most one straight-line run.
Translator, to stay equal:
- B1: every xl_io_do fast path (VCOUNT, KEYINPUT, DISPCNT, IRQ-register,
  DMA-address, BG-register stores, SRAM) and the M2b KEYINPUT routine: if
  an event is due at this access (tick_pending + pending >= next_event) ->
  miss (the interpreter runs the access, its sync processes the event).
- B2: a block runs when the event is not due at entry (no maxc > lim
  decline, no careful variants); keep the instruction limit `left`.
- B3: a budget check at every internal taken branch target (backward
  labels already have one; add forward targets): due -> exit at the target.
- B4: dispatcher: after a taken-branch exit stop when due; after a
  fall-through exit (block size limit) go on (the interpreter would too).
  Linked entries: the same check.
- B5: label/budget checks test "due" (used >= avail), not "room for the
  next segment".
Order: A (interpreter rule; makerefs; every test reaches frame_limit on the
Mac), then B1-B5, XLVERIFY on melonDS (cycles too), melonDS set, DSi bench.

### M3 (old text). Events at block boundaries (verification changes, see above)
Deliver IRQs/events only between blocks (static per-block cycle count, no
careful variants, no budget declines). Expected: interpreter and dispatcher
shares fall (after-break re-entry, careful replays).

### M4 FINDING (2026-11-30): not feasible as written
- The ARM7 program runs from the shared WRAM (.text at 0x037F8000, WRAMCNT = 3)
  and its .twl part sits at 0x03000000 (ARM7 NWRAM window): no free 32 KB
  there without moving the ARM7 program (Wi-Fi/SD risk).
- A no-check native access needs the MPU to trap wrong guesses, but
  translated code must reach main RAM itself (gba_t, the code arena, GBA
  EWRAM): the 8-region MPU cannot separate them (no privilege split).
- With a check kept, M2a measured no gain. So memory access stays ~10 host
  instructions; the next gains are in M3 (events, declines, re-entry).
Data for M3 (DSi XLPROF, v70c-era): runs declined because the block's worst
cost exceeds the time to the next event: AW2 315k of 1.15M runs (27 %), GS2
227k of 2.09M (11 %); each decline = interpretation up to the event.

### M4 (old text). GBA IWRAM at host 0x03000000 (DSi shared WRAM to the ARM9), MPU
Loads/stores with a guessed IWRAM region become one host instruction;
the MPU traps the rest. Measure the abort cost first. Check the ARM7's use
of shared WRAM (BlocksDS default WRAMCNT) before taking it.

### M5. GBA EWRAM at host 0x02000000 (ARM9 program moved up), M6. direct
video memory (palette/OAM/VRAM), then the time-split leftovers.

## Merge rule for `magic`
Release build, all tests EXACT vs the fast-model refs.txt, Lazarus >= 60
fps average, and no game in the slow set slower than on v70c. Then `main`
fast-forwards to `magic`.

## Code review (2026-12-02, v87-v89): how the code behaves, what is wrong, what to do

### How it behaves (measured, DSi)
- Three tiers: translated blocks (native ARM9), a C dispatcher (get_block + xlate_enter), an
  interpreter (run_thumb / run_arm). The game's own translated code is 11-31 % of DSi time.
- Inside blocks: 15-50 DSi cycles per GBA instruction (GS2 DEV: 14.8-52.9 per block). The
  ARM9 could do ~3. The gap is memory stubs (a call per load/store), cycle counts, flag save
  and restore in stubs, and calls into C for I/O (~800+ cycles per access).
- Code size: GS2 = 1,987 blocks, 51,369 guest instructions, 272,867 host words:
  5.3 host words per guest instruction. The I-cache is 8 KB (2,048 words).
- A tier change is expensive: an unlinked block entry costs ~500 cycles; an interpreter
  round trip more. GS2 (DEV): dispatcher + interpreter time > native time.

### Critique
1. Coverage gaps are amplified. One instruction the translator refuses = exit, dispatcher,
   a second block entry that misses at once ("n0"), interpreter, hook, dispatcher. Found
   2026-12-02 by reading the per-block statistics: LDM/POP from ROM (Golden Sun's mixer:
   190 failed entries per frame), the lone BL low half 0xF800 (every Golden Sun indirect
   call), SWI as a block's first instruction (AW2/FE8 swi wrappers), BX pc veneers, short
   straight-line Thumb blocks in RAM (reason 8), I/O registers without a fast path.
   Nobody looked for these as a class; each speed step so far tuned the paths that exist.
2. Memory access is checked at run time even when the address is known at translate time
   (globals through the literal pool: ldr rX, =addr; ldr rY, [rX]).
3. I/O goes through one generic C path (decode the host instruction, gba_sync, event
   distance) for every register.
4. Sound is emulated at the lowest level: the game's software mixer runs as GBA code
   (GS2: 37 % of native instructions; m4a games: ~10-12 % of DSi time), then its samples
   go through FIFO DMA events (GS2: ~78 events per frame, each breaks native flow).
5. Benchmarks were not checked on screen: the GS2 run sat in the password menu.

### Solutions, in order of gain per risk
A. Coverage sweep: DONE v88 LDM/POP from ROM, v89 lone BL low half, v90 no second entry
   after a miss, v91 conditional ARM BX/MOV pc, v92 refusals of RAM code expire (overlays).
   NEXT (TEST_LOG 'Open coverage gaps'): ARM LDR pc jump tables, add pc forms, MRS in release,
   SWI inside blocks, Thumb bx pc, reason-8 RAM blocks. (old text: v88 LDM/POP from ROM (GS2 +13 %), v89 lone BL low half; next: no
   second entry after a miss (go straight to the interpreter), SWI inside blocks (call the
   HLE), BX pc, reason-8 RAM blocks. Tool: a per-game "why native code was left" table.
B. Constant-address propagation: track registers that hold translate-time constants
   (literal loads, mov/add of constants). Accesses through them need no region check:
   IWRAM/EWRAM = host address as a literal, 1-2 host instructions; I/O = a direct call to
   that register's handler. Exact (same result, same cost), smaller code.
C. Per-register I/O handlers in ITCM asm for the top registers (IME/IE/IF, DISPSTAT,
   VCOUNT, timers), as done for KEYINPUT (M2b).
D. Sound events: process FIFO refills lazily (at the next sync) instead of as events
   (model change, deterministic; needs new references).
E. Sound mixer HLE to the 16 DS hardware channels (no software mixing at all). Largest
   single gain for m4a games and romhacks, but it changes what "exact" means (the mix
   buffer is not computed). Decision for the user; measure the mixer share first.
F. Bench hygiene: every scripted run gets a screenshot check on the Mac (SNAP) before its
   reference is made.

### BREAKTHROUGH TARGET (2026-12-02 night): the IRQ fast path
Measured (TEST_LOG "IRQ PATH"): the scenes that fall to 17-28 fps (FE8, FE6, AW2, stress
hbl-irq) take an IRQ per scanline. Per IRQ the DSi runs: BIOS entry + exit in the
interpreter (424 k of 553 k interpreted instructions in FE8's slow scene), CPU mode switches,
IE/IF/IME accesses through the generic I/O path, and 2-3 chain ends. ~228 IRQs per frame.
Plan (exact: same state and cycles as the interpreted BIOS code, so references do not change):
1. IRQ entry in C: mode switch, push {r0-r3, r12, lr} on the IRQ stack, lr = BIOS return
   address, pc = [0x03007FFC], + the constant cycle cost of the BIOS instructions it replaces.
2. IRQ exit in C when pc reaches the BIOS return address: pop, restore CPSR from SPSR, + cost.
3. IntrWait / VBlankIntrWait / Halt loops of the BIOS the same way (no interpreted BIOS code).
4. The user handler: keep it native end to end (IE/IF/IME handlers in asm, MSR mode switch
   without leaving the dispatcher), then link "IRQ return -> interrupted block".
5. Bench: stress hbl-irq phase (23 fps now), FE8 frames 660-900, AW2 frames 1740-1920.
Then: coverage items (LDR pc jump tables, pop {.., pc}, swi wrappers, bx pc), item B.
