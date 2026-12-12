# Fast mode plan (user request 2026-12-11)

User request: a settings menu with a fast mode. Fast mode must always reach
DSi vsync (60 fps). Test every ROM in exact mode and fast mode, show both in
every result table, check that the games are played (not menus). Fast-mode
ideas that are exact-compatible go into exact mode too.

## 1. The guarantee

An emulator cannot do more work per frame than the DSi CPU allows. Fast mode
guarantees vsync with a **CPU throttle**: when a frame is late, the emulated
CPU gets fewer cycles per scanline (stall cycles after each line end, as a DMA
stall: hardware time goes on, the CPU stands still). Display, timers, sound and
music stay real-time. In heavy scenes the game logic can lag, as on an
overloaded real GBA. Results report the CPU share that was delivered.

Inexact speedups (part 3) lower the throttle that each game needs.

### Stall rules (measured on the Mac, 59 ROMs, 2026-12-11)

| Stall rule | First crash (from gameplay states, 1800 frames) |
|---|---|
| every line, every mode | 27 % CPU: 2 ROMs (Sword of Mana: corrupt CPSR, nested IRQs pile up) |
| not in IRQ mode | worse: 10 failures at 27 % / 11 % (nested handlers run in System mode) |
| visible lines only | 43 % CPU: 1 ROM |
| **visible lines only, no stall while an IRQ is in service (IRQ stack below its idle top)** | **none, also at the maximum stall (0 % CPU in visible lines outside IRQs); also from boot: 0 of 177 runs** |

v148 (all 228 lines; visible lines only gave at least 30 % CPU, heavy games need ~10 %):

| Stall rule (v148) | Result (59 ROMs, gameplay states, 1800 frames) |
|---|---|
| all lines + IRQ rule above | 19 % CPU: 0 crashes; 15 % and 7 %: NFS Most Wanted bad_pc |
| + a capped stall inside IRQ handlers (if no other IRQ waits) | 10 %: 5 crashes (cap = full stall); cap 300/600: small gain (Block Party 50 -> 45 % of instructions), NFS crash at some caps: **rejected** |
| + no stall in a halt (the halt path ticks outside gba_sync: a pending stall > next_event wrapped the budget; DSi Digimon ran 16743 frames instead of 1800) | needed |
| + no stall and **no IRQ entry while SP is not a RAM address** (NFS Most Wanted uses SP as a scratch register in an IWRAM loop; a nested handler pushed to the scratch value and overwrote the IRQ vector) | **0 crashes at 27, 15, 10, 7 and 6 %**; 3 %: 1 (1943) |
| + **one stall per tick span** (v148d; no stall while `tick_pending` is set or in a DMA). A span of many lines (events skipped, e.g. VBlank) got one stall per line (36 lines x 767 = 27612 cycles); that time ran past the next event as one span, which added more stalls. In the visible lines each HBlank DMA to I/O synced inside the one before: DMA nesting 41-63 deep on the Mac, stack overflow into the GBA core on the DSi (1942, 1943, Van Helsing: HANG / bad abort) | DMA nesting 1-2; **0 crashes at 76, 38, 11 and 6 %**; melonDS 1942 fast: no hang; hot layout = v147c |

v148e-g (DSi data with the new columns: vsync %, stack, crash rows):

| Rule | DSi fast (59 ROMs) | Mac (59 ROMs, 4 stall patterns) |
|---|---|---|
| v148e: no stall while tick_pending != 0 | 0 hangs; Driver 2 data abort (stack 24 B from the floor); CPU 55 %, >= 59.8 fps: 18, vsync mean 34 % | 0 crashes |
| v148f: one stall per tick span (span = cycles - tick_pending) | **0 crashes**; CPU 41 %, >= 59.8 fps: 30, vsync mean 52 % | 0 crashes, DMA nesting <= 2 |
| v148g: + stall debt (owed lines paid one line per span, cap 8 lines) | pending | 0 crashes in 3 of 4 patterns, stalled lines 53-78 %; 1943 fails with a random stall per frame (0-1231 / 600-1231): stack underflow in its IRQ return path (`ldmia sp!` past 03007FA0 at frame 2366, state p_d6429cc2bba6 + 986 frames); not with fixed stalls or 900-1231; not seen on the DSi |

Governor floor: 6 % CPU. These rules are in gba_mem.c fast_line and
gba_cpu.c gba_fast_irq_wait. Exact mode (stall 0): FireRed 1800 d4865659,
Seaglass 1800 4099b3ce, melonDS gate 8 of 8 EXACT (unchanged).

Limit: work in IRQ handlers runs at full speed. Games with long handlers
(Block Party, Chessmaster: IRQ mode 27-38 % of the lines; Jimmy Neutron, DBZ:
nested handlers) cannot go below 30-80 % of their instructions.

## 2. Parts

| # | Part | Where |
|---|---|---|
| 1 | `g->fast_stall`: stall cycles per line end (core, also Mac probe env FASTSTALL) | gbacore/gba_mem.c gba_tick |
| 2 | Governor: per frame, raise the stall when the frame is late, lower it when there is time left; target ~62 fps | arm9 gba_run.c |
| 3 | Settings file `/OpenDSi/settings.cfg` (`fast=0/1`), menu: START = Settings | arm9 main.c |
| 4 | Autorun `FAST ON` / `FAST OFF` (release too) | main.c |
| 5 | Batch result: fast flag, mean CPU share %, frames late | main.c batch_result, fastbench.sh |
| 6 | Gameplay proof on the DSi: `SHOTS AUTO` = one screenshot per ROM at the window end, pulled, contact sheet | gba_run.c, fastbench.sh |
| 7 | `modecmp.py exact.tsv fast.tsv`: table Exact fps / Fast fps / Fast CPU % / gameplay | src/tools |
| 8 | Inexact speedups (measured one by one): coarser event checks, larger native budgets, ... | later |
| 9 | Port of exact-compatible findings to exact mode | later |

## 3. Result table format (every report)

| ROM | Exact fps | Fast fps | Fast CPU % | Played |
|---|---|---|---|---|

Fast fps must be >= 59.8 for every ROM (DSi vsync). CPU % = emulated CPU
cycles delivered / full GBA speed (100 % = no throttle).

## 4. Rules kept

- Exact mode stays the default and stays bit-exact (stall 0: same results).
- Fast mode is never compared against the Mac CRC; it must not crash or hang.
- Layout and ITCM checks for each build (fastbench warns on stubs out of ITCM).

### Limit: games that work inside their IRQ handler (Mac, v148g core, FASTSTALL=1155, FASTALL)

| ROM | Lines halted / in System-mode handler / stalled (no stall in handlers) | Stall in handlers too (probe FASTHSTALL=1) |
|---|---|---|
| Sword of Mana | 18708 / 16699 / 94139 | stop=bad_pc at once |
| Jimmy Neutron | 24582 / 37006 / 75164 | never leaves its handler (halt 0, 136728 handler lines) |

These games run their game logic in a nested VBlank handler (System mode). The handler work must finish each frame; a stall in it breaks the game.
Fast mode cannot cut this work. Only a faster core (exact-mode speed) helps these ROMs: Sword of Mana, Jimmy Neutron, Colin McRae, DBZ Taiketsu, Frogger, Van Helsing, Contra.
FASTHSTALL stays as a probe-only option (GBA_PROBE) for later tests.
