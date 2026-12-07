# OpenDSi speed plan (2026-11-30): CPU-heavy games to 60 fps, exact

Written for the executing agent. Read it all before you start. Each work
item (W) has: evidence, design, exactness argument, switch, tests, accept
rule, expected gain. Do the items in the order given. One item at a time.

## 1. Goal and the gap

Goal (user): every GBA game, original and romhack, at DSi vsync speed
(60 fps; 58-59 acceptable), bit-exact against the Mac reference
(`src/tools/gbaprobe`).

Baseline (v70c release, DSi, 3600 frames, all EXACT; `dsibench` sets):

| Game | avg fps | slowest 60-frame window | windows >= 59 fps |
|---|---|---|---|
| Advance Wars 2 (aw2) | 29.2 | 11.4 | 0 % |
| Golden Sun TLA (gs2) | 26.5 | 20.2 | 3 % |
| Fire Emblem 8 (fe8) | 52.3 | 12.7 | 72 % |
| Fire Emblem 6 (fe6) | 48.1 | 14.7 | 74 % |
| Mother 3 (mother3) | 66.5 | 34.6 | 47 % |
| Emerald / Ruby / Sapphire / Fusion / HM / Gaia / Ghost Grey | 72-102 | 32-53 | 79-98 % |
| Lazarus 12000 / FireRed bench | 65.4 / 73.0 | - | 83 % / 91 % |

DSi time split (release PC sampler, `src/tools/pcscat.py`; % of all samples):

| Category | AW2 | FE8 | GS2 | Mother 3 | Emerald |
|---|---|---|---|---|---|
| memory stubs (ITCM) | 24.7 | 11.7 | 8.3 | 14.0 | 14.0 |
| interpreter | 19.1 | 18.6 | 31.5 | 10.9 | 18.1 |
| I/O access (C) | 10.7 | 12.1 | 6.6 | 4.8 | 6.9 |
| translated code | 9.9 | 10.6 | 12.3 | 37 (arena + tier) | 18.7 |
| events / timing / DMA | 6.6 | 6.4 | 10.9 | 9.3 | 8.5 |
| dispatcher | 6.4 | 8.7 | 10.7 | 4.2 | 4.9 |

Facts already measured (do not repeat):
- Native Thumb code from ROM costs ~45 DSi cycles per GBA instruction; the
  heavy games need ~20.
- Removing all Game Pak prefetch credit code (inexact test, XLNOTIME): only
  +7-13 %. Not the main cost. Do not work on prefetch credit tracking now.
- Exact idle-loop skips for AW2/FE (silent writes, line-only epoch): no gain
  (HBlank DMA every line). Do not retry.
- Golden Sun: 488k chain exits at 03000ca4 (ARM LDM from ROM: the range stub
  serves IWRAM/EWRAM only) = ~3 %. Its own item (W6), low priority.
- Interpreter time is mostly "after a break" (IPROF bucket pc=00000000):
  AW2 ~1,300 interpreted instructions per frame, FE8 ~420.
- AW2 native I/O: 5.6 M accesses through the C helper gba_xl_io per 3600
  frames (~1,500 per frame), 91 k leave native code.

## 2. Rules (from the user and the project; never break them)

- Exactness: every DSi run must print `EXACT`. A DIFF = the change is wrong.
  Never report a result you did not see. Never change a reference CRC.
- Never close RustDesk. To stop melonDS use only `pkill -x melonDS`.
- Never use `rm`. Delete files with `python3 -c "import os; os.remove(...)"`.
- Never stop `opendsi.py` while it pushes (a half-written boot.nds can break
  the DSi boot). Wait for runs to end. Never run two DSi jobs at once.
- Never commit ROMs, dumps, `TEST_ROMS/`, `emu/`, `DSI_HARWARE_DUMPS/`,
  `secrets/`, Wi-Fi data, `src/tools/psgtest/psgtest`.
- Clean-room: no code from GBARunner2/3, TWiLight, nds-bootstrap, mGBA or
  other emulators.
- Test policy: test on the DSi first. Use melonDS first only for changes that
  can crash the DSi: new emitted host code, new stubs, ITCM/memory layout,
  new hardware use. A DSi crash (red bottom screen, no answer to ping) needs
  a manual power cycle by the user: stop, write down what ran, report.
- If the DSi stops with a red bottom screen, rows 18-23 show the ARM7/ARM9
  state (v70c). Ask for a photo; do not guess.
- Commit and push after each verified step (branch `timing`). Commit
  message ends with:
  ```
  Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>
  Claude-Session: https://claude.ai/code/session_01DbxDGy69wCWTPUjYp1puZZ
  ```
- Merge rule: a release build with Lazarus >= 55 fps, all references EXACT,
  FireRed bench EXACT may fast-forward `main` (`git update-ref` + push).
- Hard limits (the build fails or slows silently otherwise):
  - `sizeof(gba_t) <= 8192` (static assert in gba_run.c). It is 8192 now:
    a new field needs space (holes after u8 fields, or shrink `stop_text`).
  - gba_t offsets used as ARM 12-bit load/store immediates must be < 4096
    (`brk` is at ~7.8 KB). Add new ones to the `_Static_assert` near the
    `OFF_` defines in xlate.c.
  - ITCM: after every build run
    `arm-none-eabi-nm src/build/arm9.elf | grep __itcm_end` (after
    `source env.sh`). Keep it <= 0x01006a80 (v70c: 0x01006a50). The ITCM
    stubs are 1,327 words; the shared Thumb entry/exit needs 40 more. A run
    log line `STUBS_IN_MAIN_RAM` in a release build = too big: fix before
    any measurement.
  - Translated code keeps GBA flags in the host CPSR: emitted helper code
    must not change flags (use flag-free tricks, or save/restore with
    mrs/msr like the stubs).

## 3. Tools and commands

Build (always from the repo root, `source env.sh` first):
```
source env.sh; cd src; make -j8                 # release -> src/OpenDSi.nds, src/build/arm9.elf
make DEV=1 -j8                                  # DEV (A/B switches, counters)
make DEV=1 IPROF=1 -j8                          # interpreted-instruction profile
make DEV=1 XLPROF=1 -j8                         # native per-block time
```
The last build overwrites src/OpenDSi.nds: build release last. If make
misses a change made in the same second: `sleep 1; touch <file>`.
Freeze every build you measure:
`cp src/OpenDSi.nds device_logs/frozen/vNN_rel.nds; cp src/build/arm9.elf device_logs/frozen/vNN_rel.elf`
(next version: v71; DEV: vNN_dev.*). The .elf next to the .nds is needed
for the time split.

DSi bench (one job at a time; ~2-4 min per game):
```
src/tools/dsibench.sh <label> device_logs/frozen/vNN_rel.nds core slow
```
Sets: core (Lazarus, FireRed bench, stress + phases), slow (aw2 gs2 fe8 fe6
mother3), fast, hacks, homebrew, or single ids. Each game prints the result
line and a `split:` line (DSi time by category). Run long benches in the
background (`nohup ... > scratchpad/log 2>&1 &`) and poll the log.

DEV options go in EXTRA (autorun lines) of lzbench.sh, e.g.
`EXTRA=$'XLM4A\nXLTIER\nXLMRS' ...` (these three make a DEV build behave
like release). IPROF: add `IPROF 1500 3600`. Existing A/B switches: see
`src/arm9/source/main.c` (XLNOASTATE, XLNOCONDM, XLNOMSRS, XLNOALINK,
XLNOTIME (inexact, measurement only), ...).

melonDS crash check (short; ROMs with 8.3 names in emu/sd/roms/gba):
```
NDS=device_logs/frozen/vNN_rel.nds SECS=200 GAMES="sw4:600:a68bdba1 blindjmp:600:212757a1 monomyth:900:d3a2e20d galquest:600:74cf3fb7 mother3:600:ed571256" src/tools/emu_games.sh
```
It prints one line per game at the end (EXACT/DIFF/WARN). WARN lines name
XL_OVERSHOOT / XL_VERIFY / EXCEPTION: all are failures. More refs: lazarus
600 9d79d50d, firered 300 f1f81393, unbound 900 79582494.
DEV XLVERIFY (re-runs each native block in the interpreter and compares;
melonDS only, slow): `EXTRA="XLVERIFY 1"` with a DEV build; any
`XL_VERIFY` line in TRAP.LOG = a bug in the item.

Analysis:
- `src/tools/pcscat.py <TRAP.LOG> <arm9.elf>`: time split by category.
- `src/tools/pcmap.py <TRAP.LOG> <arm9.elf>`: PC samples by symbol.
- `src/tools/xlbench/dump.sh <rom> <frames> <pc hex (|1 Thumb)> <outdir>`:
  emitted host code of one block (host build, no keys).
- Mac reference: `src/tools/gbaprobe/build.sh`; `KEYS="$(python3
  src/tools/keys2host.py '<DSi key script>')" src/tools/gbaprobe/gbaprobe
  <rom> <frames>` prints `crc=`. Probe env: PROFILE=<frame>, TRACE_FRAME,
  TRACE_N, IWDUMP/IWDUMPFILE.
- Logs of each DSi run: `device_logs/lzbench_<time>_<label>/after/TRAP.LOG`
  (if the run ended with a restart: TRAP.OLD).

## 4. Process for every item

1. Read the code you change. Write down the exactness argument (why the
   emulated state stays identical) in the code comment.
2. Implement behind a DEV A/B switch where possible (`gba_xlno...` variable
   in DEV, `#define ... 0` in release, autorun keyword in main.c), so the
   old path stays available.
3. Build release + DEV, check __itcm_end, freeze as vNN.
4. If the item emits new host code or changes stubs: melonDS crash check
   first (all lines EXACT, no WARN). For translator items also one DEV
   XLVERIFY run on melonDS (monomyth 900 and the item's target game if it is
   on the melonDS SD).
5. DSi: `dsibench.sh vNN ... core slow` (plus the item's target set).
6. Accept only if: all EXACT, no crash, and the target game is faster by
   more than noise (> 2 % avg fps or better slowest window) while Lazarus
   and FireRed are not slower than 1 %. Otherwise revert (`git checkout`
   the files) and record the result as a dead end.
7. Record in TEST_LOG.md (table: before/after, all EXACT), update the
   "Latest" section of HANDOFF.md, commit, push.

## 5. Work items, in order

### W1. Commit the harness (done by the planner; check only)
`src/tools/dsibench.sh`, `pcscat.py`, `stressphases.py`, this plan. If
they are not committed, commit them.

### W2. Interpretation after a break (interpreter 19-32 %)
Evidence: IPROF bucket pc=00000000 ("after a break": I/O access, IRQ,
halt, sync) is the largest interpreted bucket (AW2 ~1,300/frame, FE8 ~420,
GS2 ~2,100). In `gba_run` (src/gbacore/gba_cpu.c) the outer loop calls
`jit_resume` after every break; it refuses when `g->pipe_n`, `g->t_nseq`,
`tick_pending >= next_event`, ARM pc not in RAM, `!xl_want(key)`, or the
pc is the 2nd half of a Thumb BL. Then the interpreter runs until the next
taken branch.
Step 1 (measure, DEV only): count each refusal reason of jit_resume in a
DEV counter array and log it at the run end (TRAPLOG "GBA_RESUME" with the
counts). Run AW2, FE8, GS2 on the DSi with the DEV build (EXTRA XLM4A,
XLTIER, XLMRS). Report the counts.
Step 2 (fix the top reason). Likely candidates and their exact fixes:
- `t_nseq` set (a data access in Game Pak code with prefetch off makes the
  next fetch N). A native block can start with t_nseq = 1 only if its first
  fetch is charged N instead of S. Option: let jit_resume accept t_nseq for
  RAM code (t_fetch for non-cart code costs N = S for IWRAM; check the
  tables: for IWRAM tn32 == ts32 == 1, so t_nseq has no effect: clear it
  and resume). For Game Pak code with prefetch off: charge the difference
  (tn - ts of the code region) as extra cycles and clear t_nseq before the
  native run (same total as the interpreter's first fetch). Prove it
  against t_fetch() in src/gbacore/gba_timing.h.
- `!xl_want` (the filter has no hot mark for this pc: resume points are
  not branch targets, so they never get hot). Option: count resumes in the
  same filter (xl_hot) so frequent resume pcs get translated.
Do only what the counts show. Accept by the rules in section 4.
Expected: interpreter share -5..-10 points on AW2/FE8/GS2.

### W3. Fast native I/O paths (I/O access 5-12 %)
Evidence: AW2 ~1,500 native I/O accesses per frame through
odsi_xl_io (src/arm9/source/xl_io.s, NWRAM) -> gba_xl_io (C).
Step 1 (measure, DEV only): a small per-address hit counter in gba_xl_io
(like the existing miss table `iom` in xlate.c), logged at the run end
(top 16 addresses with load/store and size). Run AW2, FE8, Emerald.
Step 2: in odsi_xl_io (assembly, before the C call), add exact fast paths
for the top 1-3 addresses whose value cannot change before the next event
and whose read has no side effect, e.g. KEYINPUT (0x04000130, 16-bit load:
`g->keys` changes only in the frame callback, together with epoch++).
The fast path must do exactly what the C path does for that access:
host address of the value (`g->keys` is u16 in gba_t), data cost
(`g->tn16[4]` + 1 for a load) into r10 bits 16+, `io_reads++`,
`io_mask |= 4` (as xlate.c xl_io does for other I/O), the prefetch credit
update when `pf_live` (see the end of the xl_io C function in xlate.c:
`if (g->pf_live) pf_c = min(pf_c + d, pf_cap0)`), and the DEV counters.
Skipping gba_sync for such a read is exact: native blocks never cross the
next event, and sync only catches up time (state is the same whether it
runs now or at the next sync). Write this argument in the comment.
Writes are harder (side effects): only after reads are done and measured.
Accept by section 4. Expected: AW2 +3-8 %.

### W4. Inline RAM fast path for loads/stores (memory stubs 8-25 %)
Evidence: every GBA load/store calls an ITCM stub (~20-25 host
instructions: stmfd, region check, host address, timing, prefetch credit,
ldmfd, return). See emit_mem(), emit_fe(), emit_ldf() in xlate.c.
Design: for accesses whose region the translator guesses (base register
value at translation time is IWRAM 0x03 or EWRAM 0x02; the same guess
that selects stub_ldf/ldp/stp/st0 today), emit inline:
- flag-free region + alignment check (the emit_fe trick: eor with the
  region base, lsr, orr the alignment bits, clz, lsr #5, add pc, pc, ...),
  using only r11 (address) and lr (scratch) - do not touch r0-r9 (mapped
  GBA registers) or flags;
- host address from `g->iwram`/`g->ewram` (ldr from g) as in emit_fe;
- the timing add into r10 (same D as the stub) and, for Game Pak code
  with prefetch (T_PF), the same credit update as emit_fe;
- for stores: the written-page mark (emit_mark) and the self-modifying-code
  check of stub_st0 (stores into the running block's own source range must
  still leave: copy that check);
- the miss path: branch to the existing full stub (out of line, at the end
  of the block, like add_miss) so all other cases stay as today.
Keep the inline sequence short (target <= 10 host instructions on the hit
path). Code size: blocks get bigger; watch the arena use (GBA_JITA
words=...) and the run speed of Lazarus/FireRed (I-cache).
This emits new host code: melonDS crash check + DEV XLVERIFY first.
Accept by section 4. Expected: AW2 +10-15 %, others +5 %.

### W5. Dispatcher (4-11 %)
Evidence: xlate_enter + get_block. GBA_JITA_EXIT (XLPROF build) lists the
pcs where chains end.
Step 1: XLPROF run of AW2, FE8, GS2 (DEV XLPROF build, EXTRA XLM4A XLTIER
XLMRS): list the top exits and why they end (no block, declined budget,
careful variant, dynamic exit not linked).
Step 2: fix the top cause only (e.g. link a frequent dynamic exit, or
translate a frequent "no block" target). Accept by section 4.

### W6. Golden Sun: ARM LDM from ROM in the range stub (~3 %)
Evidence: rstub_ld[0] (emit_rstub in xlate.c) serves IWRAM/EWRAM only;
GS2's mixer runs `ldm r3!, {sl}` with r3 in ROM -> 488k exits.
Design: in the no-prefetch range load stub only, a Game Pak WS0 path: the
range must stay in one 64 KB ROM page (rom_pages[offset >> 16] != 0,
offset + bytes <= rom_size); cost = tn32[8] + (words - 1) * ts32[8] + 1
(the interpreter: t_data(start, n, w32, icyc 1) in gba_timing.h; for IWRAM
code the pf_c/t_nseq change has no effect because the next fetch is IWRAM).
ITCM has only ~9 words free: put the ROM path out of line (main RAM),
reached with `ldr pc, [pc, #-4]; .word <addr>` from the stub, with its own
hit/miss epilogue (copy the stub's restore sequence).
melonDS crash check first. Accept by section 4.

### W7. Events and timing (6-11 %)
Only after W2-W5. Measure gba_tick / gba_event_dist call counts per frame
(DEV) for AW2 and GS2; find events that run without an observer (e.g. a
per-line event when no HBlank IRQ/DMA/effect needs it) and skip them
exactly. Write a separate design first; ask the planner before coding.

## 6. Reporting

After each item: a short report (what changed, the table before/after with
EXACT marks, the split lines, commit hash, or why it was reverted). Do not
start the next item if a DSi crash or a DIFF is not understood.
