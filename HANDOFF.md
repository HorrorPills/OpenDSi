# OpenDSi handoff (2026-11-30 day, branch `timing`)

## Latest (2026-11-30 night): magic v83c = M1 + M2b + M3 (main)
- Events at taken branches (PLAN_MAGIC "M3 DESIGN"): DSi = Mac exact kept.
  DSi v83c: Lazarus 82.0, FireRed 88.8, Mother 3 75.6, FE8 64.5, FE6 60.7,
  AW2 40.8, GS2 34.2 (all EXACT). Remaining biggest costs (time split):
  memory stubs (AW2 37 %), interpreter (GS2 28 %), dispatcher, I/O in C.
- gba_t: xl_seq is the old t_reg byte (offset 138, < 4 KB for strb);
  xl_due sits in the hole after in_loop_sync (C only).

## Latest (2026-11-30 evening): branch `magic` = fast timing model (M1, v80e)
- Read PLAN_MAGIC.md (decision, fast model, course correction: native-first,
  verification rules, phases M2-M6). `timing` = archive of the exact model.
- v80e (magic): DSi all EXACT vs src/tools/refs.txt (made by makerefs.sh):
  Lazarus 76.8, FireRed 84.9, Mother 3 74.4, FE8 61.5, FE6 57.1, AW2 34.5,
  GS2 28.2. Next: M2a inline RAM paths (memory stubs are 13-30 % of DSi time),
  M2b KEYINPUT fast path (AW2), then M3 events at block boundaries.
- Rule found three times today: the interpreter's ARM loop treats any pc
  write to pc + 4 as sequential flow (no refill): the translator must too.
- Emitted `add pc, pc, rX, lsl #2` reads pc + 8: always put a nop after it.
- Benches restart the DSi after each run; `NO_RESULT` = the run was lost.
- DEV A/B: XLNOROMARM (ARM code in ROM interpreted, as before M1).

## Latest (2026-11-30 day): v64-v70
- main = v67 (release = v66). timing HEAD = v69b (DSi EXACT: Lazarus 65.6,
  FireRed 73.0, Monomyth 44.1, BlindJump 37.6, Unbound 47.2; stress calls
  18.2, HBlank IRQ 21.0). v70 (built, DSi check queued): WAITCNT writes that
  change only the SRAM wait bits keep the translations (same t_epoch).
- v68/v69: state and mode switches stay native. ARM BX / MOV pc -> the
  block's epi_dyn -> atx_dyn (refill, to Thumb: CPSR T). MSR CPSR -> call
  gba_msr_cpsr, exit to pc + 4. Thumb BX to ARM -> bl ttx_arm + epilogue.
  A tagged next pc (bit 0) tells xlate_enter: xl_cpsr_changed sets brk and
  t; the chain stops when an IRQ can be taken. jit_resume restarts the outer
  loop when native code set brk. DEV A/B: XLNOASTATE.
- PITFALL: gba_t fields past 4 KB (brk at ~7.8 KB) cannot be ARM 12-bit
  load/store immediates (v69 did that: silent DIFF). New offsets used in
  emitted code need the _Static_assert next to the OFF_ defines.
- Still interpreted: the BIOS IRQ stub (0x18/0x128/0x138), linker veneers
  (Thumb `bx pc` + ARM code in ROM: ARM-in-ROM with prefetch is not exact
  in the translator's model), ARM division code in ROM (BlindJump).
- Real limit for ITCM end: tx fits while cn(stubs 1,327) + 40 < words - 8,
  i.e. __itcm_end <= ~0x01006a80 (v69: 0x01006a50).
- DEV screenshots capture into bank C (bank D holds the bitmap modes).
- xlbench/dump.sh works again (ROM, frames, pc -> emitted code listing).

## Earlier (2026-11-30 night): v46-v63, homebrew sweep
- main = v53 (DSi all EXACT: Lazarus 64.6, FireRed 72.9, Radical Red 70.9,
  FRLG+ 90.0, Unbound 44.2, Monomyth 37.8). timing HEAD = v63 (not yet
  DSi-tested beyond v53; melonDS: v55 4 games EXACT; v61 check running).
- Test policy (user): DSi first; melonDS only for crash-risk changes.
- Volume: /OpenDSi/volume.cfg (VOLUME n autorun); the DSi is set to 5 %.
- Homebrew sweep (TEST_ROMS/public/homebrew, 17 ROMs, 1800 frames, v53):
  all EXACT; 10 at full speed; slow: Attack on Voxelburg 11.3 (mode 4 +
  DISPSTAT polling), Galactic Quest 16.1 (ARM IWRAM: dispatcher), Skyland
  27.1 / MeteoRain 28.0 / BlindJump 29.8 (timer IRQs 40-73 per frame),
  BeatBeast 31.3 (ROM DMA over page boundaries), Apotris 39.9 (HBlank DMA
  backdrop, conditional LDM/STM memcpy). TEST_LOG has the table.
- v55 store loops end ARM RAM blocks (self-patching mixers); v56 per-line
  backdrop; v57 VBlank polling skip (reference change, exact); v58 paged DMA
  bulk copy; v59 MRS on; v60 bitmap modes on DS hardware; v61 ARM RAM block
  links; v62 native MSR SPSR; v63 conditional LDM/STM. DEV A/B switches:
  XLNOLOOPSTOP, XLNOALINK, XLNOMSRS, XLNOCONDM; probe NOVBLSKIP.
- ITCM: __itcm_end must stay <= ~0x01006b20 (stubs 1,327 words, climit =
  words - 8) and <= ~0x01006a40 for the Thumb entry/exit too. v61 moved the
  link body to NWRAM (xl_link): __itcm_end 0x01006a18.
- Not exact, do not do: lazy HBlank DMA (dma_time sets t_nseq). ARM code in
  ROM with prefetch on: the translator's credit model is per unit, the
  interpreter's per halfword (only exact with prefetch off).
- Crash handler (v49+): body on a 16 KB main-RAM stack; one record with CODE
  lines, then restart (melonDS: Unlaunch menu). DEV CRASHAT n.
- zsh pitfall: "$VAR:u..." is a modifier; write ${VAR}. pgrep -f matches the
  waiting shell itself when its text contains the pattern.

## Latest (2026-11-30): romhack workloads, v45
- HEAD release = v45 (Thumb `mov/add pc, rm` translated: switch tables).
  melonDS: all 7 games EXACT, Radical Red 1500 EXACT, FRLG+ 8600 EXACT.
  DSi offline since 2026-11-29 ~20:40 (needs a power cycle); v45 not yet
  measured on the DSi. Frozen: device_logs/frozen/v45_{rel,dev}.{nds,elf}.
- Stress ROM `src/tools/stressrom` (own code): 8 phases x 600 frames
  (logic, mixer, self-patching mixer, calls, HBlank IRQ, DMA, Flash, all);
  Mac ref 4800 frames 509f404e. `mkplan.py in out N` = single-workload ROM.
  Per-phase fps: scratchpad stressphases.py over TRAP.LOG GBA_FRAME lines.
  Weak phases (melonDS v45): HBlank IRQ 21.9, Flash 12.1 (5x slower than a
  GBA), calls 13.8 (micro-benchmark; real games switch 8-66 times a frame).
- Hacks: `src/tools/romhack_patch.py patch base out` (IPS/UPS/BPS, CRC
  checks). Radical Red 4.1 + FRLG+ from the user's FireRed v1.0 in
  TEST_ROMS/hacks (gitignored); on the melonDS SD as rred.gba, frlgplus.gba.
  Bench = frbench keys, 8600 frames: refs Radical Red 223203a2, FRLG+ a2f375fe.
- melonDS SD image is sized from emu/sd (FolderSync): a new large ROM may
  not fit -> move old files out (emu/old_sd/) and delete emu/dsi/dsisd.bin*.
  Use 8.3-safe short names in emu/sd/roms/gba.
- Known display gap: gba_video.c keeps register state per frame, so per-line
  effects (HBlank scroll/window effects) are not shown yet.

## Goal
Stable 60 fps GBA emulation on a real Nintendo DSi with **exact** results:
the DSi build (interpreter + block translator) must give bit-identical state
to the Mac interpreter (`src/tools/gbaprobe`), which is the reference. No
approximate "fast mode". The user wants it to feel like magic; modern hacks
(Monomyth, Unbound) need real GBA cycle timing.

## State
- Branch `timing`: real GBA timing model (`src/gbacore/gba_timing.h`: wait
  states, N/S, Game Pak prefetch credit, refills, MUL m, pipeline rule).
  Translator (`src/arm9/source/xlate.c`) matches it exactly. Main branch =
  old 1-cycle model (fast, inexact on real hardware timing). Not merged yet.
- Exact (Mac vs DSi build): FireRed, Seaglass, Lazarus bench, Monomyth 1800,
  Unbound 1800, timing ROM (52 checks).
- Speed, Lazarus bench on the DSi: main 56.0 fps; timing branch 42.0 fps at
  6ab0592; checkpoint 2f6e23b (tier-2 speculation) NOT yet measured on DSi.
- Where time goes (Lazarus, DSi phase sampler): native ~44 %, "interp" ~28 %
  (includes slow-path bus: DMA/BIOS copies to PAL/VRAM/OAM, 1.4 M per 600
  frames), xl entry/exit ~10 %, sync 6 %, BIOS HLE 3 %, halt 3.5 %.
  95 % of instructions run native; 610 M of 770 M native are ARM (IWRAM mixer).
  Native cost: 25 ARM9 cycles/insn vs 13 on main (stubs, budget checks,
  timing bookkeeping).

## Night 2026-11-27 (see TEST_LOG.md, "Night" table)
- Measured on DSi: Lazarus 42.2 -> 44.4 fps, exact (DMA bulk, CpuSet bulk,
  MRU table, Thumb exits to loop heads before the block).
- Not measured yet (DSi hung at ~02:00; exact in melonDS DSi mode):
  4-word source compare, tm_ms without 64-bit division, inline block hash,
  fwin_fill + dma_run in ITCM, dynamic-exit inline cache (exit_dyn).
- A/B switches (DEV autorun lines): XLNODYN (no dynamic-exit cache),
  XLRAMCHAIN (short RAM Thumb blocks that end in a branch).
  `NDS=<file> src/tools/ab_series.sh "label:EXTRA" ...` waits for the DSi and
  runs the benches; frozen binaries in device_logs/frozen/.
- Crash `DATA_ABORT in __bufio_seek` (mru run) = unbounded snprintf in the
  DEV pc report (registers held its text); fixed.
- Profiling: DEV pc sampler + `src/tools/pcmap.py TRAP.LOG` (symbols).
  Mixer ARM block 0x030058b0 = half of native instructions: 6 stub calls
  and 3-4 MUL m computations (5 host insns each) per sample, 4 GBA regs in memory.

## Morning 2026-11-27 (TEST_LOG "Morning" table)
- DSi Lazarus: 44.7 -> 48.7 fps, exact. Kept: loop-weighted ARM register
  allocation, MUL m without table load, fast load front-ends (no-prefetch
  code; region guessed from the base register), short credit helpers, DMA
  contiguous path. A/B switches: XLNOLOOPW, XLMTAB, XLNOLDF, XLTSEG1, DMASLOW.
- Test the ROM page-miss paths with `EXTRA="ROMSLOTS 24" src/tools/emu_games.sh`
  (found a crash the normal check missed).
- Remaining cost (pc sampler, 46 fps build): translated code 28 %, stubs ~13 %,
  interpreter loops that enter native code (run_arm in main RAM, run_thumb)
  ~14 %, xlate_enter/get_block ~9 %, about 450 C-level entries per frame.

## Event model fix (2026-11-27, changes all references)
- Sound FIFO refills (timer overflow -> sound DMA) were applied at the next
  sync point, so results depended on where the core synced (test: SYNCALL=1
  changed every game's hash). Now the overflow that starts a refill is an
  event; with it, results are the same with SYNCALL (every HBlank and line end
  an event) on FireRed, Seaglass, Unbound, Monomyth, Lazarus, timing ROM.
- HBlank-DMA scenes no longer stop at every line end (only VBlank / VCount
  IRQ line ends and HBlank starts).
- New Mac references: Lazarus bench (keys2host of A@1900/40*253:4, 12000)
  bf3c8c5c; FireRed bench d0a0b533; melonDS set: Unbound 900 1dad985d,
  Monomyth 900 cf32678f (55fa87e0 with the cartridge clock), FireRed 300 f377ab23, Lazarus 600 b31b6ca1.
  Monomyth frame 600 still shows "No throttle", frame 1800 the map.
- Probe switches: SYNCALL=1 (must not change results), SNDLAZY=1 (old sound
  timing), HBLE=1 (old line-end events). DSi autorun: SYNCALL, HBLINEEND.
- Mac probe KEYS need `src/tools/keys2host.py` (DSi script format differs).
- ITCM budget: gba_event_dist grew and pushed the stubs out of ITCM (-5 fps,
  silent). Now compiled -Os (GBA_SMALL) and the log/lzbench say
  STUBS_IN_MAIN_RAM when it happens.

## ARM7 watchdog / open crash (2026-11-27)
- ARM7 restarts the console when the ARM9 beat stops for 60 s (odsi_shared.h
  ODSI_WD7). Test in melonDS: `CRASH wd7probe` (logs WD7_FIRED).
- Open: occasional DSi hangs with no log (2 today with the newest builds,
  same kind as earlier ones). NOT a data abort: see TEST_LOG CORRECTION. Not
  reproduced in melonDS. ARM7 stuck is not covered by any watchdog.

## Sunday plan (DSi offline from 2026-11-27 11:10 until a power cycle)
1. A background watcher (started 12:16) waits for the DSi: it pulls the logs
   (device_logs/guard_install_*/before: the ev4 hang) and installs
   device_logs/frozen/guard_b8909db.nds (watchdogs) as boot.nds.
2. Bench the newest frozen build first, with A/B: XLNOFE2 (RAM front-ends),
   EVWIDE (old cache invalidation). Expected ref bf3c8c5c. Benches no longer
   reboot after a run.
3. If a run hangs: the ARM7 watchdog restarts after 60 s; CRASH.LOG now has
   CODE/STUB lines for translated-code faults.

## Plan (agreed 2026-11-27 afternoon, in order)
0. RAM front-ends committed (299c33e).
1. Records corrected (no data-abort crash with the new model).
2. DONE (70610b7): GBA_ALIVE lines (frames 1-16, ms, ARM7 heartbeat, page
   misses; the run log is already flushed every frame); red bottom screen when
   ARM7 stops; IRQ-level ARM7 restart backup. Finding: the ev3 hang happened
   after the audio start and before frame 12.
3. DONE (70610b7): heap capped at the mailbox (address kept: proven on the
   DSi); ROM cache 200 -> 192 pages.
4a. HBlank events only on lines 0-159 when only HBlank DMA needs them.
4b. A/B on DSi: ARM interpreter in ITCM instead of the Thumb one.
5. MEASURED (TEST_LOG): 3.3 % of instructions are interpreted; half follow an
   event or I/O access. Careful mode dropped. Candidate instead: re-enter
   native right after an I/O instruction / sync.
6. Prefetch credit at translation time where possible.
7. If the profile still shows it: track writes to RAM code, link ARM blocks.
8. Measurement: build id at boot and checked by the bench; release-like bench
   build; FireRed bench too.
Merge rule: a release build >= 55 fps on the Lazarus bench, all references
exact, FireRed bench exact.

## Open: .nds self chain-load
- melonDS DSi mode: `RUN /OpenDSi.nds` jumps (NDS_JUMP) but the new instance
  never logs BOOT (also with the 27f9d8a morning build). Worked on the DSi
  with 0.2.x. Re-test on hardware; it matters for the loader itself.
- Install new builds with `src/tools/safe_install.sh <new> <known-good>`
  (keeps /OpenDSi_prev.nds; recovery: hold A+B at power-on).

## Priorities by measurement (2026-11-27 afternoon; TEST_LOG "What the
## Lazarus bench actually spends time on")
1. Sound mixer loop = 71.5 % of all instructions.
2. Dips = register-access loops: timer-3 busy-wait (needs an exact timer-wait
   skip), a ~270x/frame IME/IE/IF/TM2 routine (needs I/O without exits).
3. Native resume after breaks (done), linking, the rest of the plan.

## Late 2026-11-27: speed + compatibility (DSi offline)
- Done: native resume after breaks; exact timer-wait skip (waits.gba test);
  budget checks only at labels that need them (XLSEGALL = old); cartridge
  clock (gba_rtc.c, SIIRTC_V games) and SWI 0x00 SoftReset.
- New refs (clock): Monomyth 900 55fa87e0, Seaglass 1800 7f6be5f5 (others,
  incl. the Lazarus bench bf3c8c5c, unchanged). waits.gba 300 dada5d07.
- Game compatibility check: `src/tools/emu_games.sh` also flags XL_OVERSHOOT
  and exceptions. Free test ROMs: `python3 -I src/tools/fetch_test_roms.py`.

## Accuracy fixes (committed 2026-11-27 evening; ALL references changed)
- Registers decode only at 0x04000000-0x040003FF (was mirrored: writes to
  unused addresses changed IE/IME).
- DMA time = 2N+2(n-1)S+2I (4I) with region waits (N again at ROM 128 KB),
  always ticked, next fetch N, processed in the same sync; native resume
  only with t_nseq == 0.
- IRQ vector at 0x18 branches to the handler at 0x128 (BIOS memory 512 B).
- NEW references: Lazarus bench 36a19c0d, FireRed bench 7b786801; melonDS
  set (emu_games.sh): waits 300 8ee64f21, Unbound 900 79582494, Monomyth 900
  d3a2e20d, FireRed 300 f1f81393, Lazarus 600 9d79d50d; Seaglass 1800
  fa454c4e; Unbound 1800 0d5b5184; timing ROM 2a8f1413 (unchanged).
- DSi benches of builds from this commit on: REF=36a19c0d for ab_series.sh /
  lzbench.sh, frbench.sh ref 7b786801. Builds before it keep bf3c8c5c /
  d0a0b533.
- Still open (TEST_LOG suites): IRQ latency (~4-11 cycles), DMA start delay,
  HALTCNT, timers, I/O read masks, BIOS ArcTan.

## Night 2026-11-27 (DSi offline after ~21:07; user away until Sunday)
- DSi numbers (TEST_LOG "DSi A/B, 2026-11-27 night"): Lazarus best ~45.9
  (native mixer off), FireRed 58.9. Native MP2K mixer (gba_m4a.c) is SLOWER
  on the DSi: OFF by default, DEV XLM4A turns it on. I/O handler +1.5 and
  min 7.2 -> 9.2. Budget check +0.7.
- Uncommitted until melonDS confirms (scratchpad logs acc3.log, after.log,
  mul.log): robustness (Wi-Fi init failure -> net watchdog restart; ARM7
  watchdog armed before SD start; 30 s allowance around SD/Wi-Fi init),
  I/O read masks + open bus, DMA latches, CpuSet/BIOS-area rules, OBJ VRAM
  byte writes ignored, ArcTan/ArcTan2/Div exact (mGBA suite: I/O read
  130/130, Memory 1552/1552, BIOS math 615/615, DMA 1184/1244), KEYS in
  release builds, MUL pairs (XLNOMULPAIR = off), IRQ timer starts/stops in
  native code when their event is not earlier than the planned one
  (XLNOTIRQ = off). Game references unchanged; iotest.gba 3c590bfa.
- DSi queue (scratchpad dsi_queue2.sh, then mul_chain.sh): when the DSi
  answers, it first pulls the hung session's logs (BOOT.OLD too) into
  device_logs/hang_*, then release vs DEV benches, then XLNOMULPAIR/XLNOTIRQ.
- Not matchable clean-room: Timer count-up/IRQ and Timing suites depend on the
  real BIOS's IRQ/IntrWait cycle counts.

## Night 2026-11-27/28 (DSi offline; Mac models + melonDS)
- Where DSi time goes (TEST_LOG "where the DSi time goes"): not cache misses
  (D-cache ~2 %, I-cache ~5 %); fixed costs of transitions (syncs, declined
  entries + interpreter to the event, RAM source compares) and the mixer.
- melonDS is a usable SPEED PROXY: on 5 known DSi A/B builds it ranks 4 of 5
  pairs the same (melonDS fps ~1.72 x DSi). Bench: emu_games.sh with
  KEYS A@1900/40*253:4, lazarus:12000, GBA_RUN_END fps_x10.
- New (A/B switches, DEV): m4a_core2 mixer fast path (XLM4A on, M4AV1 old
  asm; exact, 704 k checks 0 bad); careful copies of declined blocks
  (XLNOCAREFUL); next-event cache split + no sync for FIFO writes in a sound
  DMA (EVNOSPLIT; Mac: full computations 302 -> 60 per frame); written-page
  marks for RAM code (XLNOWG; XLWGCHECK compares anyway and logs wg_bad);
  inline credit updates (XLTSEGINL, off).
- Bug found and fixed: the careful lookup can evict the original block
  (stale pointer, call to address 0): re-check b after it.
- DSi queue (scratchpad dsi_queue3.sh): waits for the DSi, pulls the hang
  logs, then runs the lines of scratchpad/verified.txt (written when melonDS
  passes; plan in verified_plan.txt, NWRAM BENCH3 last: it maps WRAM-B).

## Day 2026-11-28 (DSi power cycle expected after 15:00, once)
- v4 (commit 8cc82ce): careful copies limited to 32 instructions, on by
  default. melonDS Lazarus 89.6 dev / 92.5 release, all exact.
- Big find: gba_m4a_at used libc memcmp (one byte per step) on 108 bytes at
  every mixer call: 14 % of all samples. Word compare: mixer fast path
  84.9 -> 96.0. v6 = that fix + XLM4A and XLTSEGINL on by default (DEV
  switches XLNOM4A / XLNOTSEGINL turn them off): DEV 98.8 (v5 run).
- v7: the mixer code compare once per call (xlate m4a_head passes O/L to
  gba_m4a_run_at), not two or three times.
- DSi queue: v6 gate (scratchpad v6gate.sh) writes verified.txt from
  verified_plan6.txt when v6 phase 1 passes on melonDS; else the v4 plan.
  Fallback at 15:40: v4 plan if no verified.txt.
- DSi evening (TEST_LOG "DSi, 2026-11-28 evening"): v4_rel 49.5 is the best
  DSi build; v6 (XLM4A + XLTSEGINL on) 47.4: melonDS misjudged both (main-RAM
  code cost). v8 = defaults back off. v9_rel = GBA_HOTREL: 5 hot main-RAM C
  functions into the free release ITCM (stubs end 0x01007f5c, still ITCM).
- DSi job runner: scratchpad dsi_daemon2.sh: when the DSi answers, it saves
  the stopped session's logs (device_logs/hang_*), then runs each line of
  dsi_jobs.txt once ("label nds autorun;lines"; fr_* = FireRed); line "STOP"
  ends it. BENCH3 (NWRAM code speed, may hang) not queued yet: run it last.
- DSi stops (TEST_LOG "DSi stops without a crash"): AP channel moves during a
  run (cached rejoin fails; a cold boot scans all channels) and a hang inside
  REBOOT's Wi-Fi shutdown. v10 = v9 + fixes: REBOOT without Wi-Fi shutdown,
  reboot retries then ARM7 watchdog, network watchdog 3 min, wd_s/dead_s in
  retry lines. v4w_rel = v4 (8cc82ce) + the same net.c (scratchpad worktree
  v4w; it needs third_party/dswifi_ipv4/lib, gitignored, copied in).
- The mixer loop is 71.5 % of all Lazarus GBA instructions (Mac PROFILE). The
  native mixer lost on the DSi only through its main-RAM wrapper. v11_rel
  (`make M4AFAST=1`): lean wrapper + m4a_core2 + head checks in ITCM, page
  marks instead of the 108-byte compare, run_thumb -O2 for room.
- Next DSi session (dsi_jobs.txt): v10_rel / v4w_rel / v11_rel pairs, BENCH3
  (NWRAM speed: the Mac cache model says code misses cost ~10 % of a frame),
  a v10_dev profile run (fine buckets, I/O exit histogram), FireRed v11/v10.
- Next targets (v5 profile): mixer C wrapper m4a_exec + checks ~7.6 % (I-cache:
  3.5 KB main-RAM code per call, ~70 calls/frame); stubs 12 % (ROM byte
  loads ldf2_0 when the mixer is translated); xlate_enter 7 %; interpreter
  15 % (bx veneers at 03005950/03005757, short Thumb blocks, mrs/msr IRQ code).

## Day 2026-11-29 (DSi back 07:52; all DSi numbers: Lazarus bench, EXACT)
| build | content | DSi fps |
|---|---|---|
| v10 / v11 / v17n | hot C in ITCM / lean mixer / + v16-v17 work (M4AFAST=1) | 52.0 / 51.7 / 56.0 |
| v16 (M4AFAST=1 TIER=1) | + NWRAM tier | 56.9 (FireRed 65.0) |
| v18 | release defaults M4AFAST=1 TIER=1, displacement off, radio off before the ROM analysis | 56.6 (FireRed 64.8) |
| v20 | WAITCNT same-value writes keep the translated code (Lazarus save: 64 arena resets) | 57.9 (FireRed 66.0, min 32.8) |
| v21 | TM2/TM3 reload and stopped writes keep the next-event cache | **58.2** |
| v22 | 22 KB of hot main-RAM C (I/O path, run_arm, spin_check, dma_fast, gbav_present) in DSi WRAM-C at 0x03700000 (own linker script arm9/ld/, nwcode.c) | 60.8 |
| v25 | + mixer check, sound, interpreter helpers, translator scan in NWRAM (34 KB); page checks in ITCM | 61.4 |
| v26 | loops with a call are not polling loops (41 k exits) | 62.0 |
| v28 | native I/O path as ARM code | 62.8 (FireRed 69.9) |
| v30 | one 476 KB tier (WRAM-C after the code + WRAM-B at 0x03740000) | **63.1** |
| v32 / v33 | block table cache-aligned / short RAM chain blocks (Flash thunk) | 63.1 / 63.0 (FireRed v32 70.3) |
| v35 | MRS in ARM blocks (DEV XLMRS, off: no gain) | 62.8 |
| v39 | per-K prefetch-credit helpers in the NWRAM tier | **64.5** (FireRed 72.0) |
| v41-v44 | self-modifying code: interpret after 8 retranslations, reuse saved translations, block scan stops at unconditional branches | Lazarus 64.7; **Unbound 14.2 -> 41.7, Monomyth 12.6 -> 36.0** |
Other games (A-press script, 12,000 frames, EXACT): Seaglass 106.8, FireRed 74.2 (v39). Unbound and Monomyth use a sound mixer that patches its own loop (not MP2K): see TEST_LOG "Other games".
Next for Unbound/Monomyth: link ARM RAM blocks (every block run goes through the dispatcher: 944 runs per frame), skip the MP2K checks for games without that mixer (2.5 %), MRS/MSR/BX in ARM blocks (IRQ handlers), short Thumb RAM blocks.
DSi stopped ~20:40 on 29 Nov during the v44 FireRed run (needs a power cycle).
Not better on the DSi: tier threshold 32 (62.4), RAM look-back for the polling test (neutral, kept), MRS (off).
Profiles now: release builds log GBA_PHASES and GBA_PCS* (pcmap.py), autorun PCWIN lo hi and PCPHASE n (release too). Gameplay (frames 4,500-10,400): native 48 % (stubs 16 %, tseg/tk credit helpers 5.7 %), dispatcher ~9 %, mixer ~8 % (counted in the xl phase), interpreter 15 % (run_arm 4.6 %, run_thumb 3.2 %: ~630 interpreted instructions per frame, cold), sync 6 %, halt 4 %, frame 4 %.
DS mode: the GBA core needs DSi NWRAM since v22 (a DS refuses the run: GBA_NWCODE ok=0); tests run melonDS in DSi mode (compare.sh fixed in v29).
Variant builds: after a sed edit, `touch` the file (make missed a same-second edit once: two "variants" were identical).
Main loss left: the Lazarus Flash save (frames 10,500-10,800, ~14 fps): ~19 native I/O accesses per byte round through main-RAM C (gba_xl_io, io_write16, io_read_cpu), event recomputes, one interpreted IWRAM thunk (03007d00 `ldrb r0,[r0]; bx lr`) and a timer start with IRQ that leaves native code. Tools: scratchpad windows.py (per-60-frame fps, time lost, the dip), the probe's FRAME lines print t_epoch and WAITCNT, release builds now log GBA_PHASES / GBA_PCS* (pcmap.py works on release logs).
Merge: v18+ meets the rule on the DSi; the melonDS gate runs on the newest candidate (v22), then merge.

## Night 2026-11-28/29 summary (DSi offline since 19:53; all work on melonDS + Mac)
| build | content | melonDS Lazarus fps |
|---|---|---|
| v10_rel (b36f831) | DSi stop fixes, defaults off, GBA_HOTREL | 93.2 |
| v4w_rel | v4 (8cc82ce) + the same net.c | 92.3 |
| v11_rel (M4AFAST=1) | lean mixer path in ITCM | 96.7 |
| v15p_rel / v16p_rel (plain default) | native timer/VCOUNT/KEYINPUT/DISPCNT/DMA/video I/O (+ v16: return table) | 95.9 / 97.1 |
| v15n_rel (M4AFAST=1) | + lean mixer, margin 1024, Thumb entry/exit in ITCM | 108.7 (FireRed 119.6) |
| **v16n_rel** (M4AFAST=1) | + shared table for dynamic exits, 8-bit VCOUNT | **110.0** (FireRed 120.8) |
| **v17n_rel** (M4AFAST=1) | + warm chain targets may displace in full sets | **111.0** (FireRed 122.3) |
| v15_rel / v16_rel (M4AFAST=1 TIER=1) | + NWRAM hot-code tier (policy 2) | 103.1 / 104.9 (melonDS sees only its cost) |
All exact (Lazarus bench, FireRed bench, 7 games). v17n is the merge
candidate if the DSi confirms it (v16n the fallback).
Frozen builds in device_logs/frozen. DSi jobs (scratchpad dsi_jobs.txt) A/B
them when the DSi is back; scratchpad dsi_summary.py prints the means.
Merge rule (user): a release build >= 55 fps on the DSi Lazarus bench, all
references exact, FireRed bench exact -> merge `timing` to main. If v15n (or
v16n) reaches it: make M4AFAST the default (and TIER only if the DSi A/B
shows a gain), rerun the melonDS gate on the default build, commit, merge.

## Next candidates (from the v14 DEV counters, melonDS Lazarus bench)
- Dispatcher chain ends at "no block" 970 k / 1.35 M calls. Systematic ones:
  the mixer's mode-switch thunks (Thumb `bx r0` 03005756 -> ARM, 112 k;
  ARM `bx r0` 03005950 -> Thumb, 91 k): BX with a state change always leaves
  native code (Thumb K_BX: add_miss for ARM targets; the ARM front end has no
  BX). Native needs the refill timing of the other fetch width and the T bit
  in the exit pc (bit 0) for xlate_enter. Short Thumb blocks that end in a
  conditional branch (030056d5 63 k, 0821d939 41 k) are refused (why=8).
- I/O exits left (266 k): DMA3CNT start, KEYINPUT, BG scroll stores (need the
  video line), DISPCNT loads.
- Done in v16: dynamic exits through a shared table (re-links 906 k -> 35 k).
- Chain targets in a full 2-way set never get a block from chain lookups
  (080045f9: 26.8 k "no block"): a small pending-key counter could let a
  warm chain target displace the LRU way.
- Thumb BX ends via the interpreter's taken-branch path (thumb_done): a
  native state switch must copy that refill timing exactly (study first).

## Ideas not done yet (suggestions, not orders)
- Measure tier 2 on the DSi; extend inline accesses (ROM data, stores in RAM
  blocks with the SMC range check), fewer stub calls.
- Bulk DMA / BIOS CpuSet paths (one copy + dirty marking instead of a bus call per unit).
- Link dynamic exits (BX/POP {pc}) with a one-entry inline cache.
- Static prefetch-credit tracking (credit known at compile time after branches).
- Loop budget hoisting.

## Rules (from the user / project)
- Exactness first: every change must keep the CRCs. Never report false results.
- Clean-room: no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW; mGBA etc. not copied.
- No `rm` in shell commands (prompts); delete files via python `os.remove`.
- Wi-Fi credentials only on the SD card / gitignored `secrets/`; never commit or publish them.
- `DSI_HARWARE_DUMPS/` (user's BIOS/firmware/NAND) and `emu/` are git-ignored: never commit them.
- Commit + push to branch `timing` after each verified step; message ends with the Co-Authored-By / Claude-Session lines.
- Replies to the user: short, ASD-STE100 style, tables first.

## Tools
- Build: `source env.sh; cd src; make DEV=1` (DEV tools). Release: `make`.
  Options: `IPROF=1` (interpreted-pc profile), `XLPROF=1` (native timing stats).
- Mac reference: `src/tools/gbaprobe/gbaprobe rom frames` (env KEYS, MEMHASH=1,
  MH2LO/MH2HI, IWDUMP/EWDUMP + *FILE, TRACE_FRAME/TRACE_N (pc op cycle), TRACEW).
  `src/tools/keys2host.py` converts DSi KEYS scripts.
- DSi (real, 192.168.100.34): `src/tools/lzbench.sh label <crc>` (Lazarus,
  ref bf3c8c5c since the event model fix; was 697b1c60), `src/tools/frbench.sh label` (FireRed, Mac ref d0a0b533; was 897eaf76),
  `EXTRA="..."` adds autorun lines. `src/tools/opendsi.py` (push/pull/ls/reboot/logs).
  Autorun commands (DEV): KEYS, GBAPROBE n path, MEMHASH, MEMHASH2 lo hi,
  IWDUMP/EWDUMP frame, TRACEW lo hi, XLVERIFY [frame] (exact per-block
  re-run with store journal), XLDUMP key (native code), XLNOLINK, XLHOT n,
  JITA ON/OFF, IPROF lo hi, WIFIOFF ON.
  The DSi sometimes hangs after a reboot/idle: ask the user to power-cycle.
- melonDS: `src/tools/emu_run.sh nds secs shot` with `EMU_DSI=1` (DSi mode with
  the user's dumps), `CLEAN=1`, `AUTORUN="..."`. ROMs in `emu/sd/roms/gba/`
  (firered, seaglass, monomyth, unbound, lazarus, timing).
- Timing test ROM: `src/tools/timingrom/compare.sh` (Mac vs melonDS, must say ALL EXACT).
- `src/tools/xlreplay.py`: cycle-aligned replay of DSi native runs vs Mac trace.
- Logs/measurements: `TEST_LOG.md`; architecture: `ARCHITECTURE.md`.
