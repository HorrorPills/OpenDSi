# Review request for a deeper pass (2026-11-27 afternoon)

> REVIEW DONE. The crash facts in section 1 below are WRONG (see TEST_LOG
> "CORRECTION"). The agreed plan is in HANDOFF.md. Kept for the record.

You take over the branch `timing` of OpenDSi. Read HANDOFF.md and the
TEST_LOG.md sections "Night", "Morning", "Event model fix" and "Remote
robustness" first. The user wants you to **question the earlier work**, find
mistakes or missed alternatives, then make a plan. Push back where you
disagree. Evidence beats my reasoning below.

## Goal and hard rules
- GBA emulation on a real DSi: 60 fps, results bit-identical to the Mac
  reference (`src/tools/gbaprobe`). No approximate modes.
- Clean-room. Never `rm` (use python `os.remove`). Never commit Wi-Fi
  credentials, `secrets/`, `DSI_HARWARE_DUMPS/`, `emu/`. Commit + push after
  each verified step (message ends with the Co-Authored-By / Claude-Session
  lines). Replies: short, ASD-STE100, tables first.
- The DSi is OFFLINE (hung 11:10) until the user power-cycles it on Sunday
  evening. Until then: melonDS (`EMU_DSI=1`) and the Mac probe only.

## Where we are
| Item | State |
|---|---|
| DSi Lazarus bench | old model 48.7 fps (ref 697b1c60); exact new model 45.6 fps (ref bf3c8c5c), p10 31 -> 39 |
| main branch (old 1-cycle timing) | 56.0 fps |
| Uncommitted (tests pass so far) | RAM front-ends (`emit_fe`, switch XLNOFE2), narrower next-event cache invalidation (EVWIDE), 3 cold functions out of ITCM, stub emission cap 2048 |
| Open bug | intermittent DSi crash/hang with the new event model builds (2 of 7 runs) |

Before anything else, finish the uncommitted step: wait for/redo
`NDS=device_logs/frozen/fe2_dev.nds EXTRA="ROMSLOTS 24" GAMES="lazarus:600:b31b6ca1 unbound:900:1dad985d" src/tools/emu_games.sh`,
then commit if exact. Rebuild `src/OpenDSi.nds` only when no melonDS job uses it
(a check of mine ran the wrong binary that way).

## Please question these (my doubts in brackets)
1. **The open crash** (TEST_LOG "Event model fix"). ev3 run 1: DATA_ABORT in
   translated code, r0=1, r11=0x0000f194, GBA `ldr r5,[r0,#4]` at 0x08009e08
   (Thumb ROM, prefetch on, base 0x09xxxxxx). Identical registers to the
   melonDS crash of the old (fixed) prefetch ROM front-end bug, which ev3 no
   longer contains. Not reproducible in melonDS (ROMSLOTS 150-200, 12000
   frames). [My weak lead: failures started when the stubs moved close to the
   ITCM end (0x01007ec0 / 0x01007fb0); ev2 ended at 0x01007de0. Now they end at
   0x01007d3c. Another idea: the crash handler overflowed the small abort
   stack, which explains the second abort but not the first.] What would you
   check? Is "r0 = 1 after `sub r0,r0,#8` for region 9" in the generic stub a
   better reading? Can the generic stub ever return with r0 not restored?
2. **The event model fix changed every reference.** I claim the old model
   was wrong (sound DMA refills applied at the next sync point, so results
   depended on sync placement: SYNCALL changed hashes) and the new one is
   right (SYNCALL invariant on 6 ROMs, Mac and DSi). Is "refill at the exact
   timer overflow" the right hardware behavior? Do DMA bus cycles stolen at
   that moment match real GBA timing in this core? Are other lazy effects
   left (timer IRQ-less overflows of cascades, serial, keypad IRQ)?
3. **Next-event cache** (`gba_event_dist`, absolute time, cleared on I/O
   writes to DISPSTAT/sound/FIFO/DMA/timers and at DMA end; bypassed inside
   DMA). EVCHECK found 0 late/early mismatches on 6 ROMs. Anything that
   changes the inputs without an I/O write (BIOS HLE writing I/O directly,
   save states, XLVERIFY restore, `gba_reset`)?
4. **Speed plan.** Remaining DSi cost (pc sampler, 46 fps build): translated
   code 28 %, stubs ~13 %, interpreter loops that enter native code
   (run_arm in main RAM 8.7 %, run_thumb 5.8 %), xlate_enter + get_block 9 %,
   event computation ~5 % (before the narrower invalidation). About 450
   C-level native entries per frame. Lessons: translated code runs from main
   RAM through an 8 KB I-cache, so code size matters more than instruction
   count (inline accesses and block linking measured slower). ITCM is full.
   Is there a better architecture than more stub tricks, for example a
   cheaper native entry/exit path, resident registers across blocks, or
   letting native code run through soft events?
5. **Measurement.** Benches are DEV builds on one ROM (Lazarus). Repeat runs
   agree within 0.1 fps. Is the method sound? Should a release-build check or
   a second ROM (FireRed bench, ref d0a0b533) gate merges?
6. **Robustness** (ARM7 watchdog 60 s, nested-fault guard, network watchdog
   5 min, reboot after each bench). Any way these can loop or brick remote
   access (e.g. the network watchdog when the Mac is asleep)?

## Useful commands
- Mac reference: `KEYS="$(python3 src/tools/keys2host.py 'A@1900/40*253:4')" src/tools/gbaprobe/gbaprobe emu/sd/roms/gba/lazarus.gba 12000`
  (switches SYNCALL=1, SNDLAZY=1, HBLE=1, EVCHECK=1, EVNOCACHE=1).
- melonDS checks: `src/tools/emu_games.sh` (NDS=, EXTRA=, GAMES=, SECS=),
  `src/tools/timingrom/compare.sh` (NDS=).
- DSi (Sunday): a watcher installs `device_logs/frozen/guard_b8909db.nds`;
  benches with `NDS=<frozen> src/tools/ab_series.sh "label:EXTRA" ...`.

## What the user asks of you
Make a plan first (with your disagreements), show it to the user, then the
user switches back to normal effort to carry it out.
