# OpenDSi Test Log

Device: Nintendo DSi, Unlaunch, DSi mode (`SCFG_EXT9=8307b100`).
Network: "<home network>", 2.4 GHz channel 3, WPA2 (security=3), RSSI -49 to -52 dBm.
Mac: 192.168.1.2, link port 7777. DSi: 192.168.1.3.
Emulator: melonDS 1.1, DS mode, DLDI folder sync, slirp (host 10.64.0.1).
Raw logs: `device_logs/` (not in git).

All results below come from logs. "Not tested" means not tested.

## 1. Summary

| # | Test | Emulator | DSi hardware |
|---|---|---|---|
| 1 | Boot to menu | 76 ms | 47-50 ms (typical), 82 ms (first boot with autorun) |
| 2 | Homebrew handoff (testapp) | PASS, 36 ms, argv `fat:/...` | PASS, 70 ms, argv `sd:/...`, `TESTAPP OK dsi_mode=1` |
| 3 | Retail examine: Mario Kart DS (AMCE) | PASS, 1087 KB staged in 258 ms | PASS, 1087 KB staged in 143 ms (7.8 MB/s) |
| 4 | Retail start: Mario Kart DS | not tested | FAIL (expected): jump done, no return. Cause: no card-read patch |
| 5 | GBA examine: FireRed (BPRE) | PASS, scan 4.8 s | PASS, scan 3.1 s, FLASH1M_V103 at 0x006FBE54 |
| 6 | GBA examine: Seaglass (BPEE hack) | PASS, scan 2.8 s | PASS, scan 1.7 s, FLASH1M_V103 at 0x00368F94 |
| 7 | GBA run (both) | STOP: `execution_core_not_implemented` | STOP: `execution_core_not_implemented` |
| 8 | ARM9 data abort capture | not possible (melonDS free BIOS) | PASS, exact PC |
| 9 | ARM9 undefined instruction capture | not possible (melonDS free BIOS) | PASS, exact PC |
| 10 | ARM9 main-loop hang capture | PASS, exact PC | PASS, exact PC |
| 11 | ARM7 crash | ARM7 heartbeat HANG detected | not run (cannot recover remotely) |
| 12 | Wi-Fi scan + join + DHCP | PASS (melonAP, open) | PASS (WPA2): scan 233-986 ms, join+DHCP 5068-5093 ms |
| 13 | Link: PING / LS / PUT (CRC) / GET | PASS | PASS, 262 KB in 1069 ms (245 KB/s), CRC OK |
| 14 | Over-the-air update of `/boot.nds` | PASS | PASS (0.1.1 -> 0.2.0 -> 0.2.1) |
| 15 | Remote REBOOT | not possible in emulator | PASS, back online in 6.6-7.0 s |
| 16 | Auto-reboot after hang screen | not possible in emulator | PASS, back online in 19.8 s (3 s detect + 10 s count + boot) |
| 17 | Self-restart (RUN `/OpenDSi.nds`) | PASS, relink 0.5 s | PASS, back online in 5.8 s |
| 18 | `PREV_SESSION` marker after no-return jump | PASS (0.1.1+) | PASS (0.2.1) |
| 19 | Static IP (wifi.cfg `ip=`) | PASS, join 62 ms | PASS, join 2960-2968 ms, link at 3.36-3.50 s (DHCP: 5.70 s) |
| 20 | Bad static IP: fallback to DHCP | PASS: marker file + reboot, next boot DHCP links in 0.5 s | not run (reboot path proven in #15) |
| 21 | Link stability | - | 20 min linked, no drop (uptime 1228 s) |

## 1b. GBA Core (clean-room interpreter, added 2026-11-25 night)

Mac host probe (`src/tools/gbaprobe`), same core as the DSi build:

| ROM | Frames | Result | Evidence |
|---|---|---|---|
| FireRed (BPRE) | 1800 | runs, no stop | copyright, Game Freak, intro, Gengar vs Nidorino (`docs/img/gbacore_host_frames.png`) |
| Seaglass (BPEE hack) | 1800 | runs, no stop | copyright, logo, grass, bike-rider scene |
| Seaglass, paged ROM (16 x 64 KB slots) | 900 | identical to unpaged: 29,344,369 instructions | 12,401 page misses |

Core faults found by the probe and fixed:
1. DISPCNT reset value must be 0x0080 (forced blank). With 0, FireRed never enabled the VBlank IRQ.
2. IntrWait re-execution applied to every SWI. Seaglass's VBlank handler calls CpuSet while the main thread waits; CpuSet looped forever (instruction trace).

DSi build (melonDS, DS mode, ARM9 67 MHz): the core draws the FireRed copyright screen on the top screen. Speed 0.8 fps (about 160 k GBA instructions/s). The interpreter is a diagnostic tool; play speed needs native execution.

DSi hardware (0.3.3, 2026-11-25 morning), autorun after boot, 300 frames each:

| ROM | Result | Time | Speed | GBA instructions (DSi) | Mac host, same ROM | Page misses |
|---|---|---|---|---|---|---|
| FireRed (BPRE) | `frame_limit`, no fault | 167.9 s | **1.7 fps** (about 347 k instr/s) | 58,216,058 | 58,216,058, same stop PC 080008ac | 25 (235 ms) |
| Seaglass | `frame_limit`, no fault | 44.7 s | **6.7 fps** (more BIOS Halt) | 9,073,901 | 9,073,901, same stop PC 0000001c | 34 (324 ms) |

The DSi run is bit-exact with the Mac run (same instruction count and stop PC). Real DSi speed is about 2x melonDS. A manual FireRed run (RUN over Wi-Fi) reached frame 420 at 1.7 fps with intro graphics (BG + OBJ + blend).

**Device freeze, root cause (corrected).** Runs 0.3.0 (night) and 0.3.2 (morning) froze after `GBA_HEADER`, inside the 16 MB save-tag scan. Evidence:
- Both runs started the scan at T=250 ms, while the Wi-Fi join was still running (join ends at T=330 ms or later).
- The same scan with Wi-Fi already linked: no freeze (manual run above).
- The watchdog escalation reboot did not happen. On DSi the SD reads and the reboot both go through ARM7, so ARM7 stopped.
- The screen kept the boot status "wifi scan"; the DSi did not answer ICMP ping.

Fix (0.3.3): autorun starts only after the Wi-Fi join ends (`AUTORUN_GATE`, max 30 s). Re-test: the same autorun sequence passed (table above). The blocking `connect()` found in melonDS (fixed in 0.3.2) is a real fault, but not the cause of the device freeze. The exact ARM7 stop point is **not measured** (ARM7 has no telemetry path while it is stopped).

Also fixed in 0.3.3: the `OK reboot` reply was lost (socket closed at once). The DSi now waits 300 ms before the close, and repeats the reboot request if no reboot comes in 5 s.

Emulator artifact (not an OpenDSi fault): in melonDS DS mode, all Wi-Fi transmit stops about 65 s after boot (raw server test, new connections also fail). The real DSi opened a new link at 1228 s uptime.

## 1c. GBA Core Speed on DSi (2026-11-25 day)

All runs: autorun after boot, 300 frames, DSi hardware, ARM9 at 134 MHz. Every row is bit-exact with the host; from 0.3.16 the DSi computes the state CRC itself (FireRed 54246bc8, Seaglass 6472c2a8) (FireRed 58,216,058 instructions, Seaglass 9,073,901; state hash and framebuffer hash unchanged).

| Version | Change | FireRed fps | Seaglass fps |
|---|---|---|---|
| 0.3.3 | baseline (per-instruction tick) | 1.7 | 6.7 |
| 0.3.4 | event scheduling, inline memory paths | 3.1 | 10.6 |
| 0.3.6 | exact spin-loop skip (81 % of FireRed's instructions are a VBlank wait loop) | 10.4 | 10.6 |
| 0.3.7 | renderer rewrite into DS VRAM (58 -> 17 ms per frame) | 11.8 | - |
| 0.3.9 | core struct in DTCM | 12.6 | 14.8 |
| 0.3.12 | exec_arm in ITCM, no libc/libgcc calls in the hot path | 14.1 | 15.8 |
| 0.3.15 | inner run loop (checks once per event) | 15.7 | 17.5 |
| 0.3.16 | hardware NZCV flags (adcs + mrs), pending counters; **state CRC on the DSi = host reference** | 16.1 | 17.9 |
| 0.3.17 | 256-way Thumb jump table, fetch window, 32-bit loop budget | 17.9 | 19.2 |
| 0.3.18 | sparse events (FireRed 202,231 -> 598 events; Seaglass 165,395 -> 550 halt steps) | 17.8 | 20.2 |
| 0.3.19 | ARM decoder inlined, direct group jumps | 18.3 | 20.9 |
| 0.3.20 | I/O-aware spin skip (a loop without I/O reads skips to the next event) | 22.2 | 20.8 |
| 0.3.23 | ARM data-processing fast path, direct halfword jump; memory pools (fix: `out_of_memory` on the 3rd GBA run in one session, heap fragmentation) | 22.5 | 21.1 |
| 0.4.0 (lean build) | computed-goto Thumb dispatch, leaner cycle accounting, threaded tails, lazy spin snapshot, NZCV word, split inner loops; memory and size work (sections 1e/1f) | **28.4** | **26.1** |

Measurements behind the changes (device benchmarks):

| Benchmark | Result |
|---|---|
| BENCH state_mix (8 stores + 8 loads) | DTCM 251 ns, main RAM 2159 ns (stores to lines not in the cache go to the bus: ARM946E-S allocates on read only) |
| BENCH loads (cache hit) | main RAM = DTCM (63 ms per 1 M) |
| BENCH loads (cache miss, 1 MB stride 32) | 694 ns per miss |
| BENCH2 MPU (DSi mode) | region 6 = main RAM 16 MB, cachable + bufferable (write-back); no free region |
| CORE_BENCH synthetic loops | Thumb 174 -> 136, ARM (mixer-like) 174 -> 166 ARM9 cycles per GBA instruction; IRQs on/off: same; calibration loop 7.0 cycles (CPU at full speed) |
| GDB step count (melonDS), Thumb ADDS | 96 -> 79 ARM9 instructions per GBA instruction (0.3.15 -> 0.3.16) |
| Clock | ARM9 already at 134 MHz in DSi mode (BlocksDS default) |

**Native-execution proof of concept (JIT_POC, 0.3.24, DSi hardware).** A small translator turns the CORE_BENCH Thumb loop (ADDS imm, ADDS reg, LSLS, EORS, LDR/STR IWRAM, B) into ARM9 code: GBA r0-r7 in host r4-r11, GBA NZCV = host CPSR flags, inline IWRAM path. 1,000,000 GBA instructions:

| Mode | Time | ARM9 cycles per GBA instruction | Result hash |
|---|---|---|---|
| Interpreter | 1,196 ms | 160 | b028dfec |
| Native (translated) | **32 ms** | **4.3** | b028dfec (same registers, flags, IWRAM) |

37x faster with an identical result. Full speed needs <= 11.5 cycles per instruction, so a block translator can reach it. First run failed with UNDEFINED_INSTRUCTION in Thumb state (GCC turned the call through a constant pointer into a direct `bl`); fixed with an indirect `blx`.

**Device freeze, second cause found.** 0.3.8 froze once more: the first Wi-Fi join failed, the autorun started during the retry wait, and the scheduled rejoin ran during the GBA ROM reads (`NET state=rejoin` at T=10786, run start T=9768). Fix 0.3.9: quiet mode (no Wi-Fi join during GBA work) and the autorun waits for the full link. No freeze since (6 device sessions).

**Static-IP fallback misfire (fixed 0.3.10).** After the Mac tool closed, the DSi saw 2 connection resets and 1 timeout and dropped its static IP. A reset proves the IP path works; the fallback now needs no reset and no link in the session.

## 1d. Block Translator v1 (Thumb, 0.4.0, DSi hardware)

`src/arm9/source/jit.c`: GBA Thumb code from ROM -> ARM9 code. GBA r0-r7 in host r4-r11, NZCV in the host CPSR, inline IWRAM/EWRAM/ROM loads and IWRAM/EWRAM stores; any other address leaves the block before the instruction (the interpreter runs it). A block runs only if its longest path ends before the next event. Blocks end before short backward branches, so the interpreter's spin skip still works.

| Run (300 frames) | JIT off (0.3.23) | JIT on (0.4.0) | State CRC with JIT |
|---|---|---|---|
| FireRed | 22.5 fps | 20.4 fps | 54246bc8 (= reference) |
| Seaglass | 21.1 fps | 18.2 fps | 6472c2a8 (= reference) |

Exact, but not faster yet: 3.85 M of FireRed's 9.1 M real instructions run native, 2.85 instructions per block call, and every call is a C round trip. Main block enders (run-time count): BLS backward 845 K (an I/O polling loop: stays in the interpreter), BNE backward 45-54 K, POP 16-26 K, PUSH 8-11 K, BX 2-3 K. Default: JIT off (`JIT ON` in autorun enables it).

Faults found on the way: (1) without spin skip the VBlank wait loop ran natively (47 M instructions): blocks now end before short backward branches and native stores count `mem_writes`; (2) hash collisions re-filled the code arena: table 8 K -> 32 K entries.

0.4.1 (melonDS, state CRC = reference for both games): direct block chaining (static and dynamic targets, budget-checked in native code), shared memory stubs (code size per access 40 -> 12 words), PUSH/POP inline (IWRAM stack, `pop {pc}` chains), counted short loops run natively (polling loops stay in the interpreter), blocks whose first access is I/O fall back after 4 misses. Spin skip bound by what the loop read (VCOUNT only: line ends; DISPSTAT: HBlank + line; other I/O: events). DSi measurement pending (see below).

**Freeze stress test (0.4.0, DSi, 2026-11-25 afternoon): not reproduced.** 16 back-to-back 16 MB ROM scans with 1,501 pings during them, then 3 repeats of the exact freeze flow (reboot, link, autorun GBA runs, host only listening): all clean (about 22 heavy SD sessions). The 0.4.1 freeze log ends at `GBA_HEADER` (start of the scan) with the link up and quiet mode on, so a Wi-Fi join was not the cause there. Status: open, not reproducible on 0.4.0; a race between SD and Wi-Fi traffic on the ARM7 (both on the DSi SDIO controllers) is a hypothesis, not proven.

**DSi freeze during the 0.4.1 test (open).** After the upload of the shared-stub build the DSi stopped answering (no link for > 6 min, no CRASH.LOG entry pulled yet). The same build passes in melonDS with exact CRCs. The Mac tool closed the link during the run (its wait was shorter than the run), so the DSi made TCP reconnect attempts during ROM reads; a DSi-only translator fault is also possible. Next step: power cycle, pull the logs, then decide. Until then no device runs.

## 1e. Memory and Size (2026-11-25)

| Item | Before | After | How |
|---|---|---|---|
| ARM9 static BSS | 418.9 KB | **19.8 KB** | LZ77 window 256 KB -> 4 KB (12-bit displacement); directory list packed on the heap (was 49.7 KB fixed); scan buffer, autorun lines, JIT PoC: temporary heap; one 4 KB Wi-Fi transfer buffer (was 2 x 16 KB); LZ77 window + renderer OAM list share one 4 KB GBA scratch buffer (pool, allocated only when a GBA game runs); OAM entry 26 -> 14 bytes |
| ARM9 code | 262.8 KB | **188.2 KB** | cold code -Os, hot core objects -O3 per object; dev tools only with `make DEV=1`; one CRC-32 (64-byte nibble table); HLE BIOS without floating point (sine: exact 65-entry quarter-wave table, Sqrt: exact integer root, ArcTan/ArcTan2: BIOS fixed-point algorithm from GBATEK, MidiKey2Freq: integer) so libm is gone (-9.7 KB); printf without float (`__l_vfprintf`) and an empty `tzset` (no TZ parser, no scanf) (-12.4 KB); DSWiFi ARM9 rebuilt (same tag v1.25.0-blocks) with IPv4-only lwIP, `third_party/dswifi_ipv4` (-21.5 KB: IPv6, DHCPv6, MLD, ND), and without IGMP, ACD, raw sockets, IP reassembly/fragmentation, broadcast/multicast ping (-6.7 KB), and without DNS (numeric addresses only; -1.3 KB code, -1.2 KB BSS) |
| ARM7 code | 55.0 KB | **50.5 KB** | no sound / camera FIFO services (not used) |
| `OpenDSi.nds` | 346.6 KB | **266.2 KB** | (less for Unlaunch to load at each boot) |
| GBA heap pool | 544 KB | **532 KB** | HLE BIOS 16 KB -> 256 B (other BIOS reads are 0, unchanged), + 4 KB scratch |

All exact: host STATE_HASH and framebuffer hash; melonDS state CRC for FireRed/Seaglass 300 frames. Speed unchanged (melonDS FireRed 36.9 s, Seaglass 60.2 s). IPv4-only Wi-Fi checked in melonDS (DHCP, link 630 ms, PUT of the 267 KB .nds at 215 KB/s with CRC OK, GET byte-identical); WPA2 runs in the unchanged ARM7 library. Kept: the 16 KB DLDI area (our patcher copies our own DLDI driver into DS-mode children; a flashcart driver can need the full size). Measured trap: with `#pragma GCC optimize("O3")` alone under a global `-Os` the core ran 14 % slower; the hot objects now get `-O3` on the command line.

## 1f. Boot Path (2026-11-25)

Faults found in the boot path:
1. **The menu waited for the Wi-Fi link at every boot** (autorun gate ran even without `autorun.txt`): on the DSi the full link time (3-5 s), in melonDS without a host 30 s. Now the menu is drawn before the Wi-Fi init; the gate runs only when `autorun.txt` exists.
2. **The last-session check read the whole BOOT.LOG at every boot** (the log only grows: 46 KB on the DSi). Now it reads the last 512 bytes. Logs over 64 KB rotate to `*.OLD` at boot (bounded size).
3. **Each boot log line was a separate SD open/append/close** (5-7 per boot). Now boot lines collect in a heap buffer and are written once per log after the menu is up; a crash log line flushes them first; the Wi-Fi mirror still sends each line live.
4. The ms timer now starts before the SD init (`sd_init_ms` in the BOOT line).

melonDS (DS mode): menu visible at **16 ms** from the timer start (SD init 8 ms). **DSi hardware (0.4.0): SD init 21 ms, menu visible at 37-48 ms, BOOT_DONE 58-74 ms** (before: menu after the Wi-Fi link, 3-5 s).

## 1g. Hardware Accuracy (jsmolka gba-tests, 2026-11-25)

Public hardware test ROMs (MIT, github.com/jsmolka/gba-tests), run on the host probe: `src/tools/gbaprobe/hwtests.sh` (r12 = number of the first failed test, 0 = pass).

| Suite | Before | After | Fix |
|---|---|---|---|
| thumb | pass | pass | - |
| memory | pass | pass | - |
| arm | **fail 234**, then 513 | **pass** | TSTP/TEQP/CMPP/CMNP (Rd = 15, S): CPSR = SPSR, no flush; LDM/STM empty list: only r15, base +/- 0x40 |
| bios | **fail 1** | **pass** | BIOS read protection: a BIOS read from outside returns the last BIOS fetch (start-up 0xE129F000, SWI 0xE3A02004, IRQ 0xE25EF004, after IRQ 0xE55EC002) |
| save/flash128 | **fail 5** | **pass** | 8-bit save bus: wider reads repeat the byte, wider stores write the byte lane of the address |
| save/flash64 | **fail 5** | **pass** | + Flash 64 KB chip ID (Panasonic 32/1B), no bank switch |
| save/sram | **fail 2** | **pass** | save type from the ROM tag: plain 32 KB SRAM (no Flash commands) |
| save/none | pass | pass | - |
| nes (runs code from VRAM) | stopped (bad PC) | runs | code may run from PAL/VRAM/OAM |

FireRed/Seaglass reference (state hash, 300/1800 frames) unchanged by all fixes; melonDS CRC unchanged; speed unchanged.

## 1h. Romhack: Pokemon Lazarus v2.0 (2026-11-25, host probe)

32 MB decomp-based hack, Flash 128 KB save. Played with scripted A presses (`KEYS=` in the probe, new): 12,000 frames.

| Check | Result |
|---|---|
| Boot, intro, title screen | correct (frame 1800 title) |
| Professor intro, naming, overworld, cutscenes, indoor maps, name-tag text boxes | correct |
| In-game save ("SAVING...") | 14 Flash sectors written, both 64 KB banks |
| Starter received (Popplio), nickname screen | correct |
| Paged ROM (DSi mode) vs flat | same state hash (d8046ffc at 12,000 frames) |
| Host time | 4.8 s for 12,000 frames |

**DSi (0.4.0 + key input, 2026-11-25 14:55):** Lazarus 1800 frames (intro + title, no input): **18.0 fps**, state_crc **e488b4cd = host (EXACT)**; 96.2 M GBA instructions, real 99.5 s, of which render 14.0 s, halt 16.9 s, sync 1.1 s, page misses 0.5 s (50). Save scan 2.1 s (32 MB). FireRed 300 regression: 28.3 fps, CRC 54246bc8 EXACT. Few instructions per frame (53 k vs FireRed 194 k) but slower: the time goes to per-scanline work (render about 7.8 ms per frame, HBlank events while halted), not to the CPU. Next target.

Core change: KEYINPUT now comes from `g->keys` (was fixed "no key"). A stall at "Come, let's get inside." was a probe bug (key script cut at 1024 chars), not a core bug.

## 1i. ARM Translator for IWRAM/EWRAM Code (2026-11-25, DSi hardware)

Profile (host probe, new `PROFILE=`): in decomp hacks the ARM sound mixer in IWRAM is most of the work: Lazarus gameplay 78 % ARM IWRAM (72.5 % in two 64-byte blocks), Seaglass 76 %; Thumb ROM 21-22 %. The Thumb translator (1d) only covered ROM Thumb code, so it could not win. Interpreter cost: about 115 ARM9 cycles per GBA instruction.

`src/arm9/source/jit_arm.c` (DEV, `JITA ON`): ARM blocks from IWRAM/EWRAM, 10 most used GBA registers in host r0-r9, flag-preserving memory stub (IWRAM, EWRAM, ROM pages), native loops with a flag-free budget check (computed jump) at each backward branch, source words compared at each entry (code in RAM can change), blocks chained in C while the budget allows.

| DSi run | Interpreter | v1 | + chaining | CRC |
|---|---|---|---|---|
| Lazarus 600 frames | 30.5 fps | 38.1 | **41.5** | 5e6ffe52 exact |
| Seaglass 300 | 26.1 | 29.1 | **31.4** | 6472c2a8 exact |
| FireRed 300 | 28.3 | 32.1 | **35.3** | 54246bc8 exact |
| Lazarus 1800 | 18.0 | - | **32.8** | e488b4cd exact |
| Seaglass 1800 | - | - | **43.9** | 31eac65b exact |
| FireRed 1800 | - | - | **43.3** | 28b38309 exact |

Chaining: entries per run 76 -> about 1,200 GBA instructions (Seaglass: 27,613 -> 2,215 runs). Lazarus first 600 frames: native 7.6 M of 8.1 M ARM IWRAM instructions; the rest is Thumb (ROM 5.0 M, IWRAM 2.6 M) = next target (Thumb translator v2 on the same design, return-address stack for BX LR / POP {PC}).

**Release build (always on, 2026-11-25):** stats and `JITA` commands stay DEV-only. .nds 267.3 -> 275.5 KB (+8.2 KB). Run-time RAM while a GBA game runs: code arena 64 KB + block table 24 KB (the 3 test games use about 5 KB of code). DSi: Lazarus 1800 33.0 fps (e488b4cd exact), FireRed 300 35.4 fps (54246bc8 exact); melonDS Seaglass/FireRed 300 exact.

**Link fix (same session).** After a Mac-side timeout the DSi stayed "linked" on a half-open TCP link and never dialed again (log: linked at T=279 s to a Mac session that had already closed). DSi: a link with no byte from the Mac for 90 s is closed (`IDLE_MS`); Mac tool: `wait:` sends PING every 20 s. Verified: 100 s wait with 5 PONGs; silent test host -> DSi closed after 90.0 s and dialed again.

## 1j. Combined ARM + Thumb Translator (2026-11-25, DSi hardware)

`src/arm9/source/xlate.c` replaces `jit.c` (Thumb v1, removed) and `jit_arm.c`: Thumb and ARM front ends make one record per GBA instruction (Thumb op -> equivalent ARM op, or PUSH/POP/LDMIA/STMIA via one range check, BL pair, ROM literal = constant at translation); one back end. Hook: taken branches in both interpreters.

| Step (DSi, all CRCs exact) | Lazarus 600 | FireRed 300 | Seaglass 300 | Finding |
|---|---|---|---|---|
| ARM-only translator (1i) | 41.5 | 35.4 | 31.4 | baseline |
| + Thumb, 64 KB arena | 39.1 | 33.8 | 30.3 | arena flushed 94x (Lazarus 1800) |
| 256 KB arena, hot = 32 | - | 35.3 | 31.7 | native 18-21 cycles/insn; entry cost 720-1700 cycles per run |
| Thumb only for blocks with a loop | 40.4 | 32.3 | 31.0 | native 10-11 cycles/insn; hook on every Thumb branch costs 7.6 % (FireRed) |
| + DTCM hotness filter (untagged) | 39.6 | 30.2 | 32.8 | "never" marks hid the mixer entry (slot sharing) |
| + 4-bit tag per slot | 41.7 | 35.9 | 32.5 | |
| + word compare instead of memcmp | **43.4** | **36.1** | **32.7** | entry overhead -55 % |

| + stubs in ITCM (free ITCM tail, no .nds bytes) | 43.5 | 36.0 | - | |
| + hot blocks promoted into ITCM | 43.6 | 36.0 | 32.6 | identical with/without: promotion removed |

**ITCM overflow bug (found and fixed):** with promotion, Seaglass hung in melonDS. GDB (melonDS stub): data abort in `xtranslate`, address r6 + r0 = 0x01008000 = one word past ITCM. After an overflow the emitter stops, but branch fix-ups still patch cb[cn]; the main arena has 64 words of slack, the ITCM region had none. Fix: 8 words of slack. Lesson: my build filter matched "error" in lower case only and hid an assembler "Error:" once, so a DSi run used an old binary; filters are now case-insensitive.

**Release, 1800 frames (DSi, 2026-11-25 17:30):** Lazarus 37.5 fps (e488b4cd exact), Seaglass 45.6 (31eac65b exact), FireRed 47.3 (28b38309 exact). .nds 279.6 KB.

**Network fixes (same day):** (1) idle link 90 s -> close + redial (half-open TCP); (2) 10 connect timeouts in a row -> join the AP again (seen: "linked" with IP, but no ping answer and "host not reachable").

Why straight-line Thumb is not translated: translated code is in main RAM and the ARM9 I-cache is 8 KB; a block entry costs many line fills, while the interpreter runs from ITCM. Loops amortize this, straight code does not. Remaining native cost is mostly data access (GBA RAM in main RAM, stubs); next ideas: inline IWRAM fast path for predictable bases, direct block linking without C, software return stack for Thumb returns.

## 1k. Play Mode (2026-11-25, DSi hardware)

Before: choosing a .gba ran a fixed number of frames with no input (a test run). Now (`gba_play`): DS buttons -> GBA KEYINPUT every frame (same bit layout), exit = hold L+R+START+SELECT, `<rom>.sav` loaded at start and written when the game has not touched the save chip for 60 frames (only if the CRC changed) and at exit, speed limit 59.73 fps, screen drawn every 2nd frame. Release: Wi-Fi radio off while a game runs (`net_pause` / `net_resume`, no re-init). DEV commands: `KEYS A@1900/40*253:4` (scripted buttons), `GBAPLAY <frames> <rom>`, `WIFIOFF ON`.

| Test (DSi) | Result |
|---|---|
| Lazarus, scripted A presses to frame 12,000 (same as the Mac probe run) | game saved: `.sav` 131,072 bytes written in 1.04 s, CRC 76d07e15 = Mac core save memory (exact) |
| Gameplay speed (frames 10,860-11,040) | 26.3 fps, render 48 % of the time (about 36 ms per drawn frame on gameplay screens; title screen: 8 ms) |
| Same run, log pull over Wi-Fi during ROM page reads | ARM7 hang (ARM9 waits in swiIntrWait for the ARM7), watchdog rebooted after 10 s. Reproduces the freeze class: SD + Wi-Fi traffic together |
| Radio off during play (WIFIOFF ON), 600 frames | no hang; radio on after exit, AP joined again in 11 s, Mac link back |

Also fixed: the "10 connect timeouts" recovery called `net_reinit` (reboot + static IP off); now it only joins the AP again. Open: EEPROM save type not emulated yet.

## 1l. Hardware Video: GBA Picture on the DS 2D Engine (2026-11-25, DSi hardware)

`src/arm9/source/gba_video.c`: tile modes 0-2 are drawn by DS engine A (same tile/map/palette/OAM formats and register offsets). Per GBA frame: changed 1 KB VRAM blocks (core dirty bits on every VRAM write), palette, OAM (positions +8/+16), registers (scroll -8/-16, affine reference points, windows normalized per the GBA rule and moved, DISPCNT bit mapping, GBA mode 1/2 -> DS mode 2). Bitmap modes 3-5: software renderer into a DS bitmap BG (bank D). Border: window 0 mask when the game uses no windows; black bars above/below via master brightness switched by a VCount IRQ (lines 16 and 176). DEV: `SHOTS f1,f2` = display capture -> /OpenDSi/shot_NNNNN.bmp.

| DSi (all CRCs exact) | Software renderer | DS hardware |
|---|---|---|
| Lazarus 600 | 43.4 | **57.5** |
| Lazarus 1800 | 37.5 | **49.5** |
| FireRed 300 | 36.1 | **41.7** |
| Seaglass 300 | 32.7 | **41.9** |
| Lazarus play mode, 12,000 frames, scripted A | 26.3 | **50.0** (render 0.26 ms per frame; save CRC 76d07e15 and state d8046ffc exact) |

Screenshots (DSi, display capture): title, intro, overworld, indoor scenes with text boxes and name tags, naming screen: correct. A black band and a black strip in two indoor frames are part of the game (same in the Mac software render). Known limits: per-scanline effects (HBlank DMA, mid-frame register writes) use the register state at frame end; with game windows on, the 8-pixel left/right border can show outside-window layers.

## 1m. Sound: Direct Sound FIFOs -> DS Channels (2026-11-25, DSi hardware)

Core: FIFO A/B (32 bytes each), one byte played per overflow of the selected timer (SOUNDCNT_H bits 10/14), refill by DMA1/2 with special timing (4 words, fixed destination) at 16 bytes or less, FIFO writes at 0x040000A0-A7, reset bits 11/15. This changes the emulated timing, so all reference CRCs changed (Mac flat = Mac paged = DSi):

| Run | Old CRC | New CRC (sound DMA) | DSi |
|---|---|---|---|
| FireRed 300 / 1800 | 54246bc8 / 28b38309 | 2fe9d890 / 49d0475b | 2fe9d890 exact, 39.9 fps |
| Seaglass 300 / 1800 | 6472c2a8 / 31eac65b | 7c666d41 / fe934084 | 7c666d41 exact, 40.2 fps |
| Lazarus 600 / 1800 | 5e6ffe52 / e488b4cd | 4f65643a / 07aa0186 | both exact, 54.1 / 46.6 fps |

Frontend (`gba_audio.c`): the played bytes go into two looped 4 KB rings; the ARM7 plays them on DS channels 0/1 (new mailbox fields + ODSI_CMD_SND_START/STOP, no libnds sound FIFO module). Play position from the bus clock; the writer stays 1200 samples ahead and re-syncs (short silence) when the game runs slower than real time: Lazarus title 600 frames at 54 fps = 90 re-syncs. Not heard yet (remote test). PSG channels (square/wave/noise) not emulated yet.

**User report (DSi, release): audio dropouts and visual glitches.** Fixes:
- Audio rate control: the DS playback rate follows the buffer level (70-100 % of the GBA rate, 1/8 of the error per frame, new ODSI_CMD_SND_RATE); ring 8 KB, lead 1800 samples (135 ms). Lazarus gameplay 9000 frames (49 fps): re-syncs 1196 per 900 frames on the old scheme -> 270 (lead 1200) -> **172 in 183 s** (lead 1800). The rest: moments below 70 % speed (more speed is the cure).
- Video: palette, OAM and registers are staged and applied in the DS VBlank IRQ (the screen never mixes two GBA frames); VRAM tiles are still copied at once. melonDS FireRed 900: picture correct, state 172cdd8c = Mac.

Also: the libnds template rule "L+R+START+SELECT = leave" removed from the ARM7 loop (it was the same as the play-mode exit combo). The Makefile now cleans the ARM9 objects when the build mode (release/DEV) changes.

## 1n. Toward Stable 60 fps: FireRed Gameplay Benchmark (2026-11-25, DSi hardware)

User verdict after playing FireRed (DEV build, Wi-Fi on): audio dropouts and stutter, "unplayable compared to GBARunner2". Live log: 73 % of the time at 60 fps, dips to 32-44 fps, SD page stalls up to 130 ms per second. User decision: no approximate fast mode; exact core, optimized. Goal: stable 60 fps.

`src/tools/frbench.sh`: FireRed, scripted (A through the intro, Oak, naming, then walking in the bedroom), 8600 frames, no speed cap, DEV build; expected CRC 656b1297 (Mac core). ROM cache now sized at start: up to 200 pages (12.5 MB), 1 MB heap reserve.

| Run (DSi, all CRC exact) | avg fps | windows >= 59 fps | min / p10 | note |
|---|---|---|---|---|
| baseline (12.5 MB cache) | 66.4 | 85 % | 32.0 / 54.0 | 75 page loads, 712 ms |
| + interpreter tail: event countdown in a register, r15 only for hi-reg ops, brk on I/O sync | 66.7 | 85 % | 32.1 / 54.3 | tail 24 -> about 19 instructions: no measurable gain |
| + straight-line Thumb blocks (>= 8 instructions) | 46.0 | 7 % | 27.2 / 39.4 | 107,532 translations, 278 arena flushes, 64.6 s translating |

Breakdown of the 66.7 fps run (128.9 s): native code 17.3 s for 236 M instructions (69 %, 9.8 cycles each); translator entry 5.4 s (667 k runs); translation 2.6 s; event processing incl. frame callback 15.5 s; interpreter about 80 s for 108 M instructions (about 100 cycles each: memory latency, not the dispatch tail).

| + fixed Thumb mapping (shared entry/exit), straight-line on | 49.7 | 18 % | 29.1 / 42.2 | 106,987 translations, 239 flushes: blocks only 170 -> 146 words |
| + 1 MB arena (ROM cache reserve 2 MB) | 50.4 | 33 % | 29.5 / 41.8 | still 102,130 translations: |
| + block table 2K -> 8K slots | 67.2 | 75 % | 35.6 / 52.6 | 16,106 translations, 7 flushes: the 2K table collisions caused the churn |
| + per-run DEV profiling off (XL_PROF) | **76.6** | **89 %** | **41.2 / 59.0** | median 89.7 fps; the profiling itself cost ~13 % |

Finding: native code is 7-10x faster than the interpreter, and straight-line Thumb code would pay off if its code were small. A Thumb block is about 170 ARM words (prologue/epilogue load/store 10 registers per block, literals). Next: fixed Thumb register mapping (GBA r0-r7 -> host r0-r7, SP -> r8, LR -> r9), one shared entry/exit stub, so blocks hold only their body.

## 1o. Frame Lock to the DS Screen (2026-11-25, DSi hardware)

Old play-mode limit: busy wait on a millisecond timestamp (judder from ms rounding and an unsynchronized timer, CPU spinning, catch-up bursts after slow frames). New: one GBA frame per DS VBlank (59.83 Hz; GBA 59.73 Hz). Early frame: sleep in `cothread_yield_irq(IRQ_VBLANK)` (CPU halted, other threads run). Late frame (a VBlank already passed): no wait and no catch-up. Audio rate control may now run up to 1 % faster (absorbs the 0.17 % DS surplus). Picture state is applied in that same VBlank (1l staging): constant one-frame latency.

FireRed play mode with the benchmark script (DEV: `NOSAVE` keeps the player's .sav untouched): 7074 frames slept (82 %), 1526 late (18 %), 151.9 s for 8600 frames (ideal 143.7 s), audio re-syncs 48 in 152 s, state 656b1297 exact.

## 1p. Audio-Driven Pacing: Constant Pitch (2026-11-25, DSi hardware)

User report after 1o: "the audio feels slow motion almost all the time". Cause: the pitch followed the buffer level; after every dip the buffer refilled only through the 0.17 % DS surplus, so the pitch stayed low for long. A speed-following pitch (game speed smoothed over 16 frames, +-2 % buffer trim) still gave true pitch in only 58 % of frames (2591 rate changes).

Now: pitch = GBA rate; the emulator refills the buffer instead: an early frame skips the VBlank wait while the sound buffer is below its target (bounded by the buffer: game time tracks real time). Emergency only: buffer under half the target -> slower; 1.5x over -> 1 % faster.

| FireRed play, scripted, 8600 frames (DSi) | true pitch (within 1 %) | rate changes | re-syncs | waited / late / refill frames | state |
|---|---|---|---|---|---|
| buffer-level pitch (1o) | not measured ("slow motion") | 346 | 48 | 7074 / 1526 / - | exact |
| speed-following pitch | 58 % | 2591 | 44 | 7064 / 1536 / - | exact |
| **audio-driven pacing** | **97 %** | 270 | 48 | 6575 / 1896 / 129 | exact |

## 1q. Night Session: Exactness Hunt, FIFO Code Ring, Translator Cost (2026-11-25/26)

**Late frames come from translation spikes.** Per-second windows below 59 fps (FireRed bench): 1718 ms of 1986 ms over budget was translation (about 0.5 ms per block), SD 374 ms.

**Translation queue (translate in idle time): removed.** A queue drained before the VBlank looked worse, but that measurement was invalid: straight-line Thumb translation had stayed off after a bisection step. Not pursued further (idle time is short in heavy scenes anyway).

**Exactness hunt (DEV tools, kept):** `MEMHASH` (state hash every 60 frames vs the Mac core), `MEMHASH2 lo hi` (per frame, per region: registers, cycles, EWRAM, IWRAM, I/O, palette, VRAM, OAM), `IWDUMP f` (IWRAM to SD), `TRACEW lo hi` (IRQ entries, spin skips, native runs), `XLMASK` (switch off ARM/Thumb/literals/PUSH-POP/BL/hi-reg translation), `XL_OVERSHOOT` check. Chain of evidence: first divergence frame 1205, IWRAM only, a saved return address in the IRQ frame 3 instructions apart, spin skip 24044 vs 24043 periods, no budget overshoot, divergence also with all translation off -> the cause was not the translator: in the frame callback an `else if` skipped the scripted buttons whenever a translation was pending. Fixed; window exact again.

**FIFO code ring:** only the oldest 64 KB chunk of code is evicted when the arena is full (was: full flush). Exact (melonDS + DSi bench 656b1297). Bench unchanged (76.2 fps): the ~16,000 translations are new code (intro, Oak, naming, house), not churn.

**Translator cost:** phases (DSi): scan 2.28 s, emit 4.44 s, cache maintenance 0.18 s for 16,031 blocks / 485,437 instructions = about 1900 ARM9 cycles per translated instruction. Warm-cache re-translation is ~75 % of the cold cost (not a cache effect); `-O2 -marm` instead of `-Os` Thumb: no change. MPU check: main RAM is cached and write-buffered (region 6). Host harness `src/tools/xlbench` (the translator compiled on the Mac, fed with the FireRed branch targets): 0.58 us per block; flat profile (decode, classify, emit helpers). A faster translator needs a table-driven emitter; the larger lever is the entry/exit cost (about 18 s per bench run: 4.5 M runs return through C) -> direct block linking (needs safe invalidation with the FIFO ring).

Open: one DSi run stopped at frame 8580 of 8600 with no log after it (radio off; suspected ARM7 stop, the old freeze class); the preceding host script had been cut off mid-run.

## 1r. Lazarus Gameplay: Stack Overflow Fixed, Robustness (2026-11-25/26 night, DSi hardware)

New benchmark `src/tools/lzbench.sh`: Lazarus, A every 40 frames from 1900, 12000 frames, no speed cap. Mac reference (with sound DMA): **1cee621f**.

**Crash (deterministic, frame ~1930):** ARM9 data abort in `dma_run`, then a prefetch abort at 0, with the stack pointer **inside the core struct** (sp 0x02FF57A0 / 0x02FF56A0; `gba_core` 0x02FF4100-0x02FF5C20, DTCM stack top 0x02FF7DC0 = 8.6 KB of stack). The stack showed `dma_run` / `gba_write16` frames repeating: DMA to I/O (sound FIFO, HBlank DMA into scroll registers) syncs events, which can start more DMA. Not a problem on the Mac (large stack). Fixes:
- the GBA run gets its own 32 KB stack in main RAM (trampoline `call_on_stack`; IRQs and cothreads use the current sp). Watermark: Lazarus gameplay needs **9200 bytes** (more than the old 8.6 KB);
- logging is deferred during runs (RAM buffer 8 KB) and flushed once per frame: no SD writes from deep core callbacks.

**FIFO eviction bug:** only blocks that *started* in the evicted chunk were forgotten; a block starting before the chunk and ending inside it kept running overwritten code. Now every overlapping block is forgotten (blocks store their length).

**Translator memory first:** with a 3 MB arena the allocation failed after the ROM cache and Lazarus ran without the translator (16.8 fps instead of ~45, silently). The arena and table are now allocated before the ROM cache, which takes what is left (1 MB heap reserve).

**DMA fast path:** writes by a DMA into display registers (0x08-0x55: scroll, affine, windows, blending) skip the event sync, the frontend notify and the next-event computation (HBlank DMA does this every line). CPU writes keep the full path (a DMA write earlier in emulated time must not come after them). All Mac references unchanged (check.sh, FireRed bench 656b1297, Lazarus 1800 07aa0186, Lazarus 12000 1cee621f).

| Lazarus gameplay (DSi) | avg fps | p10 | median | 60-fps windows | translations / evictions | CRC |
|---|---|---|---|---|---|---|
| 32 KB run stack, 1 MB arena | 44.8 | 41.2 | 47.0 | 21 % | 45,350 / 471 | exact |
| + DMA fast path, 3 MB arena | 45.6 | 41.6 | 47.8 | 24 % | 40,342 / 394 | exact |

Lazarus costs (267 s run): translation 31.8 s (45k blocks: Lazarus runs far more distinct code than FireRed), halt steps 22 s (424k steps, ~1 per scanline: HBlank DMA), SD 1.3 s. The 3 MB arena was not worth 2 MB of ROM cache: back to 1 MB.

**Direct block linking (tried, reverted):** linkable exits (branch/fallthrough/BL to ROM blocks) with a flag-free budget check and a patchable branch; C patched the site when the target ran next; one budget bound (every Thumb block <= 256 cycles); all links undone before code memory was reused. Exact (melonDS, FireRed bench 656b1297). FireRed bench: 18k links made, C-level block entries 4.5 M -> 2.3 M, but 74.7-74.9 fps vs 76.2-76.9 without links (p10 55.7 vs 58): with profiling off a C entry is cheap, and the per-exit check, the 256-cycle cap and undoing links at 128 evictions cost as much. Reverted (right-sizing: no gain, no complexity). Duplication from overlapping blocks (host harness): FireRed x2.37, Lazarus x1.81.

**Where Lazarus spends its time (DSi, sampling profiler):** each code path writes a phase byte (one store per transition); the DS VCount/VBlank IRQs (3 per frame) count the interrupted phase. Lazarus gameplay (48,099 samples): interpreter 47.6 %, native 22.7 %, translation 10.5 %, translator entry/lookup 9.3 %, halt 5.1 %, frame callback 3.1 %, sync 0.9 %, SD 0.4 %. Declines near events: only ~3 % of instructions. Interpreted-pc histogram (`IPROF lo hi`, build with -DODSI_IPROF), frames 6000-6600: hot spots are the ARM mixer (0x030058xx-0x030059xx, ~710 instructions per frame interpreted: blocks stop at its `push`/`pop` = ARM LDM/STM) and Thumb counting loops (e.g. 0x08114Exx: a 16-entry search loop) whose native run is cut by the budget at a scanline event: the exit is at the loop head, and short backward branches never called the translator, so the rest of the loop ran interpreted.

Changes (exact: Mac refs unchanged, melonDS Seaglass/FireRed 300 and Seaglass 1800 fe934084; DSi measurement pending: the DSi stopped answering while idle at 00:45, needs a power cycle):
- the Thumb hook also fires at short backward branches (polling loops: their branch is not translated, so the spin skip still sees it);
- ARM LDM/STM translated (no S bit, no r15, base not in the list with writeback): one range check, plain loads/stores, n extra cycles like exec_arm.
- Tried and reverted (no gain on the DSi): translator call at interpreter loop entry (43.9 fps); FIFO-DMA fast path (not state-neutral: the nested sync inside sound-DMA FIFO writes processes pending time).

**DSi results, 2026-11-26 01:10-02:05 (all exact):**

| Change | Lazarus gameplay fps | FireRed bench fps (60 fps windows) |
|---|---|---|
| before (entry hook reverted) | 44.7 | 73-77 |
| + ARM LDM/STM, short-backward hook | 46.1 | 73.0 (84 %) |
| short-backward hook off (A/B) | 45.8 | 73.5 (85 %) |
| hotness threshold 6 / 13 (A/B) | 46.4 / 46.4 | - |
| whole run on DTCM stack (A/B, unsafe for Lazarus) | - | 75.8 |
| **hybrid stack: core on DTCM, SD/frame callbacks on main RAM** | **47.9** | **75.4 (90 %)** |

| **2-way block table, counted keys never displace translated blocks** | **53.7** (median 59.7, 52 % at 60) | **80.2 (93 %, p10 70.3)** |

| **+ Thumb BX translated (target stays Thumb: native exit to rm & ~1; ARM target: exit before)** | **55.0** (median 61.6, 60 % at 60) | **82.6 (94 %, p10 73.1)** |
| **+ hotness filter 2 KB (was 1 KB; DTCM)** | **55.9** (median 63.3, 64 % at 60) | **82.8 (95 %, p10 74.9)** |
| 1 KB filter + block-table lookup on a filter miss (A/B) | 55.7 | 81.2 (twice: lookups of untranslated pcs cost main-RAM accesses) |
| re-tests after the table fix: hotness threshold 4 / entry hook | 53.3 / 52.5 (no gain, reverted) | - |

Interpreted-pc profile after the table fix (`make DEV=1 IPROF=1`, frames 6000-6600): the hot spots were short Thumb functions that return with `pop {r1}; bx r1` (GCC interworking return); BX ended every block, so each return went back to the interpreter up to the next taken branch. The ARM mixer share dropped from 426 k to 45 k instructions with ARM LDM/STM.

Block table: with the direct-mapped table Lazarus translated 43,150 blocks (28.4 s of translator time in 12,000 frames); new counters showed 34,713 translated blocks lost to collisions and 8,210 to ring eviction. Cause: chain lookups of successor pcs (only counted, not hot) took the slot of a translated block. Now: 2-way sets, way 0 = most recently used, a counted key never displaces code. Result: 1,339 translations, 0.85 s, 177 collision losses, 0 evictions. Exact (melonDS Seaglass/FireRed 300, DSi Lazarus 1cee621f, FireRed 656b1297).

Hybrid stack: host backtrace probe (deepest chain: two levels of sound-DMA recursion) and DSi watermark: the core needs 2,028 B of the 6,216 B DTCM room (Lazarus); the run falls back to the main-RAM stack if the room is below 5 KB. Callbacks that go to the aux stack: ROM page miss (SD read), frame callback (video, audio, saves, log flush).

DSi regression with the night build (1800 frames, exact): Lazarus 48.4 fps (07aa0186), Seaglass 78.5 (fe934084), FireRed 75.3 (49d0475b).

## 2. Crash Dumps (DSi hardware, 0.1.0)

Each logged PC matches the disassembly of `build/arm9.elf`.

### 2.1 Data abort (`CRASH arm9abort`)
```
T=9378 EXCEPTION cpu=ARM9 kind=DATA_ABORT pc=02006002 thumb=1 stage=menu
T=9394 REGS cpu=ARM9 r0=00000001 r1=0202a4d1 r2=deadbeef r3=10000000 r4=02ff75a0 r5=00000000
       r6=00000010 r7=00000000 r8=0202c760 r9=0202daa0 r10=02041d44 r11=02ff75a6 r12=00000001
       sp=02ff7398 lr=02008eaf r15=0200600a cpsr=200000d7 spsr=0000003f
T=9410 MEMMAP cpu=ARM9 dsi_mode=1 pc_region=6 sp_region=7 lr_region=6
disassembly: 02006002  str r2, [r3, #0]     (r2=0xDEADBEEF, r3=0x10000000: no MPU region)
```

### 2.2 Undefined instruction (`CRASH arm9undef`)
```
T=5768 EXCEPTION cpu=ARM9 kind=UNDEFINED_INSTRUCTION pc=02006006 thumb=1 stage=menu
T=5779 REGS ... r15=02006008 cpsr=200000db spsr=6000003f
disassembly: 02006006  udf #255
```

### 2.3 Main-loop hang (`CRASH hang`)
```
T=9503 HANG cpu=ARM9 pc=02006012 thumb=1 mode=SYS stage=hang_test beat=366 timeout_ms=3000
disassembly: 02006012  b.n 02006012      (infinite loop)
0.2.1: T=8751 HANG ... pc=02006062 ... then T=8800 AUTO_REBOOT after_s=10
```

### 2.4 Retail start: Mario Kart DS
```
T=5826 NDS_STAGED bytes=1113816 read_ms=142 kbps=7843
T=5831 NDS_WARN retail=1 card_read_patch=absent save_redirect=absent expect=hang_at_first_card_read
T=5837 NDS_JUMP entry9=02000800 entry7=02380000 total_ms=190
```
Result: no return. Exact stop point after the jump: **not measured**. OpenDSi has no code on the CPU after the jump. The cause in the log is the known gap (no card-read patch). It is not a measured fault address.

## 3. Wi-Fi Faults Found and Fixed

| Symptom | Evidence | Root cause | Fix |
|---|---|---|---|
| DSi "Searching", never joins | `NET state=assoc ssid=wfc_saved`, no change | No WPA network saved in DSi settings | `/OpenDSi/wifi.cfg` (ssid, pass) |
| "name not found", `aps_seen=0` | A/B test: BlocksDS core sees 1 AP, OpenDSi ARM7 sees 0 | ARM7 VBlank did not call `Wifi_Update()` | Call it each VBlank |
| Join OK, stuck at "Acquiring DHCP" | lwIP runs in a cothread | `swiWaitForVBlank()` never yields | `cothread_yield_irq(IRQ_VBLANK)` |
| Self-restart: no relink | no HELLO after RUN | Radio left on at the jump | `net_shutdown()` before `NDS_JUMP` |
| One-time "cannot connect" | `T=5461 NET state=failed reason=cannot_connect` | Router refused the first join; no retry | Retry with backoff, rejoin on AP loss (0.2.1) |
| Watchdog crash in IRQ | GDB: `libndsCrash("Using TLS from IRQ")` | File I/O inside the IRQ | IRQ return redirect to `hang_report()` |

## 4. Open Findings

1. Join + DHCP took 5.07-5.18 s on every boot. A static IP cuts it to 2.96 s (tested, #19). The rest is the WPA2 handshake.
   Measured DSWiFi limits: a scan after `Wifi_DisconnectAP()` finds 0 APs; `Wifi_SetIP(0,...)` does not start DHCP on a live link; a second `Wifi_InitDefault()` in one session hangs in `swiIntrWait`. OpenDSi avoids all three.
2. Retail `.nds` needs a clean-room card-read patch and save redirection.
3. GBA: the interpreter core runs both test ROMs on DSi hardware at 26.1-28.4 fps (0.4.0), bit-exact with the host (CRC on device). Full speed needs native execution (ARCHITECTURE.md 6.2). For play speed the DSi needs native execution (ARM9 runs GBA code, MPU traps I/O). ROM paging exists (64 KB pages, 8 MB cache).
4. ARM7 exception path is not tested on hardware. When ARM7 stops, there is no remote recovery (seen 2026-11-25: SD + Wi-Fi join at boot). Workaround: no long SD reads during the join.
5. The test plan names New Super Mario Bros. and Pokémon Unbound. The card has neither. Substitutes: Mario Kart DS, Pokémon Seaglass.


**Open lead (04:10, not yet measured on the DSi):** host event histogram for Lazarus (7,000 frames): 30 % of event distances at a sync are under 1,024 cycles (HBlank IRQ/DMA: 2 events per line). A native run is declined when the block's cycle maximum does not fit before the event, and then the interpreter runs to the event. DEV counters `decl_first` / `decl_mcyc` (GBA_JITA_LOSS) are in the build to measure that cost. Possible fix: budget checkpoints inside long straight-line blocks (exit at an instruction boundary), so that a block can start when its first segment fits. The DSi stopped answering after a reboot at 04:02 (needs a power cycle).

**Morning 2026-11-26 (DSi, Lazarus gameplay, all exact):**

| Test | fps | Finding |
|---|---|---|
| decline counters | 56.0 | declines cost only 13 M of ~3,350 M cycles (0.4 %): not the cause |
| short backward branch to before the block = chain-stopping exit | 55.8 | no gain, reverted |
| IPROF by cause (interpreted instructions per last native exit pc; `IPROF lo hi [window]`) | - | 524 k after breaks (I/O, IRQ), 446 k after exits at 0x08114E5C (return site, 7-instruction block rejected by XL_THUMB_MIN 8) |
| short blocks allowed when they end in BX/BL/B/POP {pc} | 55.5 | interpreter 46 -> 39 %, translator entry/exit 10.6 -> 13 %: the gain moves into entry/exit cost. Needs direct block linking first. Reverted. |

## Timing branch: speed work (2026-11-26, DSi, all exact unless noted)

| Change | Lazarus bench fps (avg / median) |
|---|---|
| timing model + exact translator (start) | 34.1 / 44.7 |
| budget checks inside blocks (segments), 2 MB arena | 36.8 / 39.8 |
| stubs: constant costs per path, plain / prefetch variants | 39.3 / 46.1 |
| shared Thumb tail (inline fetch), checks every 96 cycles | 39.7 / 44.6 |
| direct block linking + short chaining blocks | 39.2 / 44.7 |
| tight bounds (reachable regions, exact refill), MUL m via table, checks every 128 | **42.0-42.1 / 47.2** |
| tier-2 region speculation (inline guarded accesses) | 39.2 (slower: reverted) |
| budget check via ITCM helper | inexact with linking on Unbound: reverted |

FireRed bench at be566e2: 64.5 fps (median 72.5), CRC 897eaf76 = Mac reference (main, old timing: 82.8).
Main (old timing) Lazarus: 56.0 fps. XL_PROF (Lazarus): native 770 M instructions, 610 M of them ARM (IWRAM mixer); 25 ARM9 cycles per native instruction (main: 13).

Findings:
- Inflated worst-case bounds (WS1/WS2 regions, worst refill on every branch) put a budget check every 2-4 instructions in the mixer loop.
- Tier-2 inline accesses: guesses were right (15.2 M hits, 156 misses), but code got bigger and slower: translated code runs from main RAM through the 8 KB I-cache, the stubs from ITCM. On the DSi, code density matters more than instruction count.
- Upper bound for removing all dynamic prefetch-credit code: +10 % (measurement build, inexact).

### Night 2026-11-26/27 (Lazarus bench, DSi, all exact)
| change | Lazarus fps |
|---|---|
| eviction fix (linked entry) + credit helper (e7a4d2e) | 42.0-42.2 |
| 2-way table MRU bit (no swaps) + DMA bulk path (plain regions) | 43.2 |
| BIOS CpuSet/CpuFastSet bulk path | 43.7 |
| Thumb exits to a loop head before the block start (ROM) | 44.4 |
| 4-word source compare, tm_ms without 64-bit division, inline block hash, fwin_fill + dma_run in ITCM, dynamic-exit inline cache (91151b9) | 44.6 / 44.7 (two runs) |
| same, XLNODYN (no dynamic-exit cache) | 44.7 |
| same, XLRAMCHAIN (short RAM Thumb blocks) | 44.7 |

Dynamic-exit cache and RAM chains: no measurable effect (within 0.1 fps).

### Morning 2026-11-27 (Lazarus bench, DSi, all exact 697b1c60)
| build / switch | fps |
|---|---|
| d4b6460: loop-weighted ARM register allocation, MUL m without table, fast load front-ends | **46.0** (two runs) |
| same, XLNOLDF (no load front-ends) | 45.1 |
| same, XLMTAB (old MUL timing) | 45.6 |
| same, XLNOLOOPW (no loop weights) | 45.6 |
| 7f79db1: + short credit helpers (use only / add only) | **46.9** (two runs) |
| same, XLTSEG1 (one helper) | 46.2 |
| same, XLNOLDFP (no ROM front-ends in prefetch code) | 46.9 (no gain: removed) |
| + DMA contiguous path (one memcpy/fill per plain span, same mem_writes and VRAM dirty bits) | **48.7** (median 57.3, 60-fps windows 43 %) |
| same, DMASLOW (per-halfword DMA loop) | 46.9 |

### Event model fix (2026-11-27 late morning; new references, see HANDOFF)
Sound FIFO refills were applied at the next sync point: results depended on where the core synced (probe SYNCALL=1 changed the hash of FireRed, Seaglass, Unbound, Monomyth, Lazarus). Now the timer overflow that starts a refill is an event; HBlank-DMA scenes no longer stop at every line end. With the fix, SYNCALL gives the same hash on all ROMs (Mac) and on the DSi (Lazarus bench bf3c8c5c with SYNCALL at 23 fps).
| build (DSi Lazarus bench, all exact bf3c8c5c) | avg fps | p10 | median |
|---|---|---|---|
| old model (27f9d8a, ref 697b1c60) | 48.7 | 31.0 | 57.3 |
| new model, event_dist grew: stubs fell out of ITCM (silent) | 43.3 | 37.5 | 47.6 |
| new model, stubs in ITCM (ev2) | 43.1 (x2) | 37.2 | 48.6 |
| same, HBLINEEND (old line-end events) | 41.1 | 27.3 | 48.6 |
| same, SYNCALL | 23.4 | 20.9 | 24.9 |
| + straight-line sound check in event_dist (ev3) | 43.8 | 38.1 | 49.2 |
| + next-event cache (absolute time; EVCHECK: 0 late/0 early outside DMA on 6 ROMs) (ev4) | 45.6 | 39.4 | 49.9 |
| same, EVNOCACHE | 44.2 | 38.8 | 49.5 |

Heavy scenes are faster (p10 31 -> 39), the average is lower: gba_event_dist is called ~735 times per frame and costs ~5x the old HBlank-DMA early return (pc sampler: 7.8 % before the cache).

**CORRECTION (afternoon): the new event model did not crash.** The data abort quoted earlier (r0=1, r11=0x0000f194) is from run `t_all` at 07:39, which pushed `ab_tseg.nds` (the prefetch front-end bug, fixed in 7f79db1); every CRASH.LOG pulled after 07:39 still contains it. What the new builds had is **2 hangs with no log** (ev3 run 1, ev4 run 3): no EXCEPTION, no HANG line, no reboot. Same kind as older hangs (00:45, 01:40, 05:52 after a reboot). Cause unknown. The ARM7 watchdog covers ARM9 hangs only: if ARM7 (SD, reboot) is stuck, nothing restarts the console.

**ARM7 watchdog (new):** ARM9 publishes its main-loop beat in an own mailbox cache line (4 Hz watchdog IRQ); ARM7 restarts the console (I2C reset) when it stops for 60 s while armed (disarmed at .nds boot handoff). Covers ARM9 hangs the ARM9 cannot leave (IRQs off, nested exceptions: today's white screens). melonDS: `CRASH wd7probe` -> WD7_FIRED after_ms=60124; melonDS does not emulate the restart itself (the old crash reboot does not restart melonDS either). Tests: `CRASH hardhang`, `CRASH wd7probe`.

Bug found and fixed on the way: the ROM front-end for prefetch code jumped into its own hit path when the ROM page was not loaded (data abort in Lazarus at frame ~480 in an IPROF run; the 900-frame game checks never evicted a page). New test option: DEV `ROMSLOTS n` (small ROM cache); `src/tools/emu_games.sh` with `EXTRA="ROMSLOTS 24"` crashes on the buggy build and is exact on the fixed one (Unbound, Monomyth, FireRed, Lazarus 600 = 7510cd19).
Second bug (IPROF build only): the front-end padding loop never ended when the stubs overflowed ITCM (E() stops at overflow).

pc sampler at 46.0 fps (46,770 samples): translated code 28 %, stubs 16 % (full credit helper alone 5.4 %: fixed by the short helpers), run_arm 8.7 % (main RAM: the ARM interpreter loop that enters native ARM blocks), run_thumb 5.8 %, xlate_enter + get_block 8.9 %, dma_fast 3.8 %, gba_tick + event_dist 4.3 %. About 450 C-level native entries per frame (two scanline events per line end the native run).
IPROF note: the histogram is indexed by the exit cause; bucket 0 = "after a break", not BIOS code. Interpreted instructions are only ~450 per frame.
Stub share (pc sampler, ITCM 512-byte buckets): stubs 18.6 % of all samples, most of it in the first no-prefetch load stubs (ARM mixer: ROM ldrsb).

DEV pc sampler (Lazarus, 51 k samples): ITCM 54 %, translated code 24 %, main-RAM C 22 %.
Top: xlate_enter 5 %, get_block 5 % (RAM source check), run_arm 7 % (main RAM), slow bus read/write 8 %, gba_tick/event_dist/sync 5 %.
Interpreted entries (IPROF, 600 frames): BIOS IRQ code 239 k (about 400 per frame), game IRQ handler 18 k.

### Remote robustness (2026-11-27, nobody can power-cycle the DSi for 2 days)
| guard | covers | test (melonDS) |
|---|---|---|
| ARM7 watchdog (60 s without ARM9 beat -> I2C restart) | ARM9 hangs with IRQs off, nested exceptions (today's white screens) | `CRASH wd7probe`: WD7_FIRED after_ms=60124 |
| crash handler: a fault inside the handler stops at once | a second abort inside the handler (defensive; the two records seen on 07:39 were two separate runs, each rebooted) | `CRASH arm9abort`: logs as before + CODE line |
| network watchdog (5 min without a working network -> restart) | wedged Wi-Fi stack, lost AP | refused connects (errno 104): no restart; unreachable host (errno 116) with `NETWD 20`: net_watchdog action=reboot |
melonDS does not emulate the console restart itself, so the restart step is untested there; the old ARM9 crash restart uses the same ARM7 call and worked on the DSi.

### 2026-11-27 afternoon (DSi offline)
- Heap capped at the mailbox: libnds let the heap grow to DTCM (0x02FF4000), past the mailbox / ARM7 watchdog line at 0x02F80000 (runs reached 0x02FC3000). Moving the mailbox was rejected (untestable on hardware; a boot.nds that does not start cannot be fixed remotely). ROM cache 200 -> 192 pages.
- HBlank-DMA-only scenes: no HBlank events in lines 160-227 (HBlank DMA runs on 0-159; HBlank IRQ keeps every line). Lazarus bench: 3.98 M syncs vs 4.08 M (-97 k, ~68 per frame in ~12 % of the frames). Exact: Mac (SYNCALL, EVCHECK, all references) and melonDS. DEV `HBALL` = old behaviour; DSi speed not measured yet.

### Interpreter use over the whole Lazarus bench (melonDS, IPROF, exact bf3c8c5c)
26.5 M of 806 M instructions interpreted (3.3 %, ~2,200 per frame). After an event or I/O access (cause "break"): 13.2 M; after a native exit: 10.3 M (hottest exits 0x030059xx mixer 2.6 M, 0x03007dxx 2.2 M); other: 3.0 M. I/O accesses: 1.19 M reads, 2.53 M writes (every one leaves native code). pc sampler: run_arm + run_thumb ~14 % of DSi time, so an interpreted instruction costs several native ones.
Conclusion: the "careful mode" for declined blocks is not the best next step. Candidate: re-enter native code right after an I/O instruction / sync (today only after a taken branch).

### What the Lazarus bench actually spends time on (2026-11-27 afternoon, exact Mac counts, hash bf3c8c5c)
Frames 1900-12000: the IWRAM sound-mixer loop 0x030058c0-0x0300593f is **71.5 % of all executed instructions** (ARM IWRAM 77 %, Thumb ROM 22 %). Earlier "about half" was too low.
Slow stretches are I/O-heavy loops, not loading (SD <= 0.2 s per 6 s window), DMA or BIOS work:
| frames | CPU register reads/writes per frame | cause |
|---|---|---|
| 1900-12000 average | 93 / 95 | |
| 1920-1980 (9.7 fps on DSi) | 9,959 / 76 | busy-wait on TM3CNT_L at 0x08011d1c (`ldrh; cmp #31; bls`); spin skip rejects it because the read value changes |
| 10560-10740 (10 fps) | 816 / 3,221 | routine 0x0800cc28 (~270 calls/frame) writes IME, IE, IF, TM2 |
Priorities: (1) faster mixer loop (optimised loop translation or a hand-written exact equivalent); (2) timer-wait skip (exact: counter value is computable) and register access without leaving native code; (3) native resume after breaks, linking.

### Free test ROM set (2026-11-27, src/tools/fetch_test_roms.py -> git-ignored TEST_ROMS/public/)
82 ROMs (17 open-source homebrew games, 65 test ROMs): all run to the frame limit on the Mac (no unknown SWI / undefined opcode). Screens: homebrew render and respond (Solar Guard black only in the Mac screenshot renderer, which fades every layer and has no windows; the DSi uses the DS 2D engine).
**The Mac reference is not hardware-exact.** nba-emu/hw-test at frame 880: FuzzARM (CPU) 5/5 pass; cancel-irq-if 8/8, cancel-irq-ime 7/8, cancel-irq-ie 4/8; irq-delay 0/3 (IRQ taken ~9 cycles early); haltcnt 0/6; DMA: burst-into-tears 0/3, force-nseq 0/2, latch 0/4, start-delay 0/1, 128kb-boundary mostly fail; ppu basic-timing 1/6; vram-mirror 7/10; timer reload 4/7, start-stop 1/2. Cause confirmed for DMA: a flat 2 cycles per unit (no wait states, no start delay). "Exact" in this project so far means "identical to the Mac reference".

### Late afternoon 2026-11-27 (DSi offline; Mac + melonDS)
| change | evidence |
|---|---|
| native resume right after a break (I/O, sync, BIOS call) | melonDS: full Lazarus bench bf3c8c5c, games, ROMSLOTS (committed 35ac463) |
| exact timer-wait skip (`ldrh` timer; `cmp #k`; `bls/blo`) | Lazarus frames 1920-1980: 9,959 -> 74 register reads/frame; Mac state identical with skip / NOTSKIP / no skip (per frame); waits.gba (1,152 waits, 23k IRQs, dada5d07) identical |
| budget check only where needed (not at labels reached only by forward branches from the same segment) | the mixer loop loses one of two checks per sample (~7 of ~50 ARM9 instructions) |
| cartridge clock (S-3511A, GBATEK) for SIIRTC_V games + SWI 0x00 SoftReset | Monomyth stopped at "replace your cart battery" then SWI 0x00: now reaches the story; SoftReset state checked with a test program; Monomyth anti-speed check still passes |

mGBA test suite (run per category with scripted keys, 3,000 frames; with the register-mirror fix below): Shifter 140/140, Carry 93/93, Memory 1391/1552, DMA 1056/1244, Timing 1068/2020, Multiply long 52/72, BIOS math 322/615, Timer count-up 359/936, Timer IRQ 28/90, Misc edge 3/12, I/O read 11/130.
**Bug found:** the whole 0x04 region was decoded as registers (mirrored every 1 KB); the suite's memory tests corrupted IE/IME and hung. Registers must decode only at 0x04000000-0x040003FF.
With DMA wait-state timing + IRQ vector branch (experiment): mGBA Timing 1188/2020, Timer count-up 367/936, DMA and Memory unchanged.

### Accuracy fixes verified (2026-11-27 evening)
Register decode (no mirrors), DMA duration per GBATEK + time ticked at once, IRQ vector branch. Mac: every reference SYNCALL-invariant, EVCHECK 0, timer-wait skip = NOTSKIP = no skip. melonDS DSi: timing ROM, all games, Monomyth and Lazarus with small ROM caches, Lazarus with SYNCALL, full Lazarus bench 36a19c0d: exact, no overshoot.
Test suites: mGBA Timing 1068 -> 1188/2020, Timer count-up 359 -> 367/936; nba-hw DMA durations mostly right (2 cycles short: start delay). New references: HANDOFF.

### Coverage on free ROMs (2026-11-27 evening, src/tools/emu_coverage.sh)
Mac state hash = melonDS DSi mode with the translator, accuracy build: FuzzARM, THUMB_Any, ARM_Any (XLHOT 1), Apotris, Skyland, Blind Jump, Attack on Voxelburg, BeatBeast, The purple night, piuGBA demo: all EXACT, no overshoot or exceptions.

### Evening 2026-11-27: native sound mixer, translated I/O, budget check, PSG
| change | evidence |
|---|---|
| DSi bench, accuracy + EEPROM build (compat_dev) | Lazarus 44.7 fps avg, median 48.3, min 7.3, p10 40.8, 59+ fps 22 %, exact 36a19c0d |
| native MP2K mixer loop (gba_m4a.c, ARM9 assembly m4a_core.s; found by CRC of 27 words) | Mac: state + 60-frame memory hashes identical with/without on Lazarus bench, FireRed 8600, Seaglass, Unbound, Monomyth. melonDS: Lazarus bench 36a19c0d and FireRed bench 7b786801 with M4AVERIFY (assembly vs C every call): 804,864 checks, 0 differences; 573 M Lazarus instructions run natively |
| loads/stores to IE/IF/IME, stopped TM2/3 reload, palette/VRAM/OAM, SRAM/Flash bytes without leaving native code (xl_io.s + gba_xl_io) | iotest.gba f4e72023 exact (Mac SYNCALL, melonDS); melonDS games, SYNCALL, ROMSLOTS 24, XLVERIFY, full Lazarus bench exact; 1.37 M handled, 0.87 M left to the interpreter |
| budget check: one computed jump when the budget fits, exit out of line; limit load first | in the same melonDS runs |
| PSG channels 1-4 on DS channels 8/9/2/3 (psg.c; core counts restart writes only) | src/tools/psgtest unit checks; FireRed intro: 86/94/5/126 note starts; all references unchanged. Not heard on hardware |
DSi speed of these: pending (A/B flags XLNOM4A, M4AC, XLNOIO, XLOLDCHK).

### DSi A/B, 2026-11-27 night (build m4a_dev = 4893a2e, DEV, Lazarus bench 12000 frames, all exact 36a19c0d)
| run | avg | median | min | p10 | 59+ fps |
|---|---|---|---|---|---|
| all new features | 44.3 | 46.6 | 9.2 | 39.7 | 14 % |
| XLNOM4A (native mixer off) | **45.9** | 48.3 | 9.2 | 40.7 | 22 % |
| M4AC (mixer in C) | 43.3 | 45.2 | 9.1 | 38.6 | 6 % |
| XLNOIO (I/O handler off) | 42.8 | 46.4 | 7.2 | 39.5 | 14 % |
| XLOLDCHK (old budget check) | 43.6 | 45.6 | 9.2 | 38.3 | 13 % |
| XLNORESUME | 44.7 | 46.7 | 9.8 | 39.7 | 14 % |
| all (repeat) | 44.3 | 46.4 | 9.2 | 39.7 | 14 % |
| FireRed bench (8600) | 58.9 | 65.1 | 22.9 | 49.9 | 54 % (exact 7b786801) |
Conclusions: the native mixer loses 1.6 fps (per-call overhead, runs cut at every event, block links lost): now OFF by default (DEV XLM4A). I/O handler +1.5 fps and minimum 7.2 -> 9.2. New budget check +0.7. Earlier verified build (accuracy + EEPROM): 44.7 avg.
After the series the DSi did not come back from the restart before the profile run (no network since ~21:07; needs a power cycle).

### Timer start/stop in native code (xl_timer_ctl)
TM2/TM3 control writes without IRQ/cascade handled natively (stop: the timer advances by the not-yet-ticked cycles; start: they go into the start delay). Exact in melonDS (iotest, games, SYNCALL, both full benches). Lazarus save dip: no change (its timer has the IRQ bit; misses unchanged 868,450).

### Accuracy, 2026-11-27 night (Mac; game references unchanged)
| mGBA suite | before | after | fix |
|---|---|---|---|
| I/O read | 11/130 | 130/130 | readable-bit masks per register; open bus (prefetched opcode, GBATEK rules) for write-only/unused I/O, past 0x04000400 and unmapped memory (interpreter passes the instruction address to slow-path reads) |
| Memory | 1391/1552 | 1552/1552 | DMA latch per channel (DMA0 cannot read the cartridge; BIOS/unused areas); CpuSet/CpuFastSet: LDRH rotation for odd 16-bit sources, SRAM unaligned, sources in the BIOS area refused; byte writes to OBJ VRAM ignored |
| DMA | 1056/1244 | 1184/1244 | (DMA latch) |
| BIOS math | 322/615 | 615/615 | ArcTan/ArcTan2 with full 32-bit inputs and wrapping arithmetic, BIOS register side values r1/r2/r3; Div 0x80000000/-1 |
Not done: Timer count-up / Timer IRQ / Timing need the real BIOS's cycle counts in its IRQ/IntrWait code (clean-room BIOS: not matchable exactly); little game impact.
iotest.gba reference now 0d8a8a4a (its Thumb part writes bytes to OBJ VRAM, which hardware ignores).

### Night 2026-11-27/28: where the DSi time goes (Mac models + DSi profile of the best run, nom4a 45.9 fps)
| check | result |
|---|---|
| D-cache model (probe GBA_CACHESIM, 4 KB 4-way, GBA data accesses only) | 500 read + 177 write misses per frame (~2 % of a frame at 93 cycles per miss): not the bottleneck |
| I-cache model of translated code (8 KB, expansion from xld dumps) | 1,400-2,000 misses per frame, Thumb code run once per frame (~5 %); 32 KB barely helps (compulsory misses) |
| I/O registers per frame (Lazarus bench, Mac) | ~30 reads, ~85 writes (IME 28, IE 15, IF 8, TM2 28 writes) |
| syncs / full next-event computations per frame (Mac) | 271 / 302: each sound refill DMA wrote 4 FIFO words, each with a sync + full computation (8 per refill) |
| DSi pc profile (46,893 samples) | translated code 28 %, stubs 14 %, run_arm 6 %, get_block 4.8 %, xlate_enter 4.6 %, event_dist_full 4.2 %, gba_tick 1.9 % |
| interpreted instructions (melonDS IPROF, current build) | 14.7 M (was 26.5 M): after mixer-block exits 4.66 M, after breaks 3.90 M |
| DSi run counters | 632,836 declined native entries (53 per frame): the first segment did not fit before the event, the interpreter ran to it |

Changes from this (melonDS checks running; Mac references, SYNCALL and EVCHECK identical on 12 ROMs):
- Next-event cache: FIFO writes inside a sound DMA with nothing pending skip the sync (it would do nothing); a repeating VBlank/HBlank DMA no longer invalidates the cache; after an HBlank event only the HBlank part is recomputed. Mac: full computations 302 -> 60 per frame, syncs 271 -> 160. event_dist_full moved to main RAM (ITCM -1 KB). DEV A/B: EVNOSPLIT.
- Careful copies: a declined block is run from a second translation with a budget check before every instruction (exact stop at the event) instead of interpreting up to it. DEV A/B: XLNOCAREFUL.
- Mixer fast path m4a_core2: when the samples keep every MUL at m = 1 (r0 and r0 + r1 sign-extended bytes, position < 2^23, step < 0x3F800000; invariant under the loop) the pass costs are constants: ~16 host instructions per sample without a step, ~28 with one (translated: ~45 / ~70 + two stub calls). DEV XLM4A (mixer on), M4AV1 (old assembly).

### melonDS speed A/B, 2026-11-28 morning (Lazarus bench 12000 frames, all exact 36a19c0d)
melonDS as a speed proxy: on the 5 DSi A/B builds of 2026-11-27 night it ranks 4 of 5 pairs the same; phase profile matches the DSi (native 47/49 %, interp 21/20 %, sync 10/9 %); melonDS fps is ~1.72 x DSi.
| build / switch | melonDS fps |
|---|---|
| m4a_dev XLNOM4A (DSi 45.9) | 78.9 |
| wg_dev XLM4A, careful copies of whole blocks | 50.7 (-38 %: careful copies flooded the arena) |
| same, XLNOCAREFUL | 81.5 |
| same, careful on, EVNOSPLIT | 48.0 (split/FIFO change: +5.6 %) |
| same, careful on, XLNOWG | 50.1 (page marks: +1.2 %) |
| same, careful on, M4AV1 | 50.0 (m4a_core2 vs old asm: +1.4 %) |
| cn32_dev XLM4A, careful copies limited to 32 instructions | **86.2** |
| same binary, XLNOCAREFUL | 83.0 |
| inl_dev XLM4A XLNOCAREFUL XLTSEGINL (inline credit updates) | 85.0 (+2.4 % over 83.0; I-cache cost not modelled by melonDS) |
| v4_dev (careful 32 default, mixer fast path off) | 89.6 |
| v4_dev XLM4A | 84.9 (fast path slower: see below) |
| v4_dev XLCAREFULN 16 / 64 | 87.1 / 51.8 (64: 1288 flushes) |
| v4_dev XLSEG 64 | 89.3 |
| v4_dev XLNOCAREFUL | 84.8 |
| v4_dev XLTSEGINL | 91.9 |
| v4_dev XLTSEGINL XLM4A | 87.0 |
| v4_rel | **92.5** (FireRed bench: 114.3) |

v4 exactness (melonDS, v4_dev/v4_rel): games XLWGCHECK XLM4A, default games, ROMSLOTS, XLVERIFY (SECS 600), timing, coverage, release games, both benches: all EXACT, wg_bad=0. SYNCALL Unbound 900: no result at SECS 150 (timeout); rerun at SECS 900: EXACT.

Why XLM4A was slower (pc samples, v4b_inl_m4a): gba_m4a_at compared its 108-byte copy of the loop with libc memcmp, one byte per step, on every call: 14 % of all samples (bucket 0x02032c00: memcmp and the IRQ-enable point after it). Fix: word compare (v5).
| v5_dev XLM4A (memcmp fix) | **96.0** (+7 % over the mixer translated) |
| v5_dev XLM4A XLTSEGINL | 98.8 |
| v6_rel (XLM4A + XLTSEGINL default) | **102.0** (FireRed bench 121.7) |
| v7_dev / v7_rel (mixer code compare once per call) | 100.2 / **103.5** |

### DSi, 2026-11-28 evening (Lazarus bench 12000 frames / FireRed bench 8600, all EXACT)
| build / switch | avg fps | median | p10 | full 60 |
|---|---|---|---|---|
| v4_rel (careful 32) | **49.5** | 52.2 | 42.6 | 28 % |
| v6_rel (+ XLM4A + XLTSEGINL default) | 47.4 | 50.0 | 41.5 | 24 % |
| v6_dev | 44.9 | 48.0 | 39.5 | 22 % |
| v6_dev XLNOM4A | 45.2 | 48.6 | 39.9 | 23 % |
| v6_dev XLNOTSEGINL | 46.2 | 49.1 | 40.4 | 23 % |
| FireRed v6_rel | 61.4 | 68.5 | 50.8 | 54 % |
| v6_dev XLNOCAREFUL | 45.2 | 48.0 | 40.2 | 22 % |

DSi pc samples (v6_dev XLNOM4A): ITCM 34 %, arena 36 %, main-RAM C 30 %. Hot main-RAM C per call pays I-cache misses: event_dist_full 2.3 %, gba_xl_io 1.8 %, io_write16 1.2 %, jit_resume 1.0 %, gba_set_mode 0.9 %, gba_obs_dist 0.5 %, dma_time 0.4 %; run_arm (ARM interpreter, 9.6 KB) 4.1 %. Translated blocks never go to ITCM (no xtranslate(..., true) caller), so the release build has ~3 KB of ITCM free after the stubs: v9 puts event_dist_full, jit_resume, gba_set_mode, gba_obs_dist, dma_time there (GBA_HOTREL: release only; DEV ITCM is full).

melonDS got these two wrong: it showed XLM4A +7 % and XLTSEGINL +2.6 %; on the DSi they are -0.7 % and -2.9 %. melonDS does not model the cost of main-RAM code (I-cache misses: m4a_exec is 3.5 KB of main-RAM C) and code size. Rule: changes that add code or move work into main-RAM C need a DSi A/B; melonDS is only a guide for changes that remove work. Both defaults back to off (v8).

v6 exactness (melonDS): both benches, games XLWGCHECK (wg_bad=0), timing, release games, coverage, ROMSLOTS 24, XLVERIFY 300 (0 mismatches), SYNCALL: all EXACT. v7: Lazarus bench, M4AVERIFY (0 bad), games XLWGCHECK: EXACT. Mac probe with the changed gba_m4a.c: Lazarus 600 9d79d50d with and without M4A.

### DSi stops without a crash (2026-11-27/28): causes
| stop | log evidence | cause |
|---|---|---|
| 27 Nov 11:16-19:22 (build ab_ev4) | run ends; cached rejoin `cannot_connect`, then `assoc_timeout last=Searching` every 60 s (409 tries) | the AP moved channel during the run (the router changes channel often: 1, 3, 4, 11 seen in the boot logs); the rejoin uses the cached AP record (old channel). That build was made 1 h before the network watchdog (b8909db). |
| 27 Nov 21:07 - 28 Nov 19:10 | `state=reboot_request`, no `state=shutdown` line | hang in the REBOOT command, in net_shutdown (Wifi_DisableWifi/Wifi_Deinit need ARM7) |
| 28 Nov 19:53 (v6_dev XLNOTSEGINL XLNOM4A) | logs still on the DSi | not known yet |
Fixes (v10): REBOOT does no Wi-Fi shutdown before the hard (I2C) reset (the jump to a new .nds keeps it); one reboot function for REBOOT and the network watchdog: `reboot_send`, 3 retries 5 s apart (`reboot_retry`), then the main beat stops (ARM9 hang path, ARM7 watchdog). Network watchdog 3 min (was 5; a rejoin after a run takes ~10 s). Retry lines log `wd_s`, `dead_s`, `quiet`. Bench scripts read the run from TRAP.OLD if a restart came after it. A cold boot scans all channels, so the watchdog restart also cures the channel move.
| check (melonDS) | result |
|---|---|
| host unreachable, no GBA run, NETWD 120 (v6_dev) | fires at dead_ms=120001 |
| host unreachable, after a Lazarus 600-frame run with WIFIOFF ON, NETWD 120 (v6_dev) | fires 120003 ms after the resume |
| same, v10_dev | fires 120009 ms after the resume; retry lines show wd_s=120 dead_s=0/26/108 quiet |
| REBOOT over the link (v10_dev) | "OK reboot" reaches the Mac; reboot_request, 300 ms, reboot_send (no Wi-Fi shutdown). melonDS stops at the reset request, so the retries are DSi-only |

### Where Lazarus spends its instructions and misses (Mac core, bench frames 1900-12000)
| measure | value |
|---|---|
| ARM in IWRAM 0x030058c0-0x0300593f (MP2K mixer per-sample loop) | 71.5 % of all GBA instructions (other ARM IWRAM 5.5 %, Thumb ROM 21.7 %) |
| per frame: syncs / events (EVSTAT) | 190 / 58 |
| per frame: dma_run / IRQ entries / halts / breaks | 48.5 / 2.0 / 29.8 / 171 |
| translated-code I-cache misses (ICSIM model, 8 KB) | 2505 per frame (~10 % of a DSi frame at ~93 cycles) |
| GBA data D-cache misses (CSIM 4 KB) | 867 per frame; 263 with IWRAM+EWRAM in fast memory |

DSi samples with the native mixer on (v6_dev, 47.9 k samples): m4a_exec (main-RAM C wrapper) 2117, gba_m4a_at (108-byte compare) 539, m4a_core2 + m4a_core ~1180; the translated mixer it replaces (stubs + arena) ~5855. The mixing is ~5x faster native; the wrapper (~59 calls per frame, ~2000 cycles each: I-cache misses) ate the gain.

v11 (build `M4AFAST=1`): lean wrapper gba_m4a_fast (only the m4a_core2 case; any other case runs the translated loop, exact too), m4a_core2, m4a_head and m4a_try in the release ITCM; the loop identity from the written-page generations of its two IWRAM pages (the 108-byte compare only after a write there; XLWGCHECK counts a missed mark). Room: run_thumb at -O2 in M4AFAST builds (5036 B instead of 8028 B; ITCM C ends 0x010068f8, stubs fit). DEV: XLM4A uses the lean path (main RAM), M4AOLD the old wrapper.

### I/O accesses that leave native code (melonDS, v10io_dev, Lazarus bench: 704,839 = 59 per frame)
| access | count | per frame |
|---|---|---|
| store TM2CNT_L / TM2CNT_H (0x108 / 0x10A) | 170,112 / 114,337 | 14.2 / 9.5 |
| load VCOUNT (16-bit + 8-bit) | 95,538 + 8,676 | 8.7 |
| store DMA3 SAD / DAD / CNT (32-bit) | ~31,000 each | 2.6 each |
| load KEYINPUT, load DISPCNT, store BG1-3 scroll | 23 k, 17 k, 13-18 k each | 1-2 each |
Full source compares in get_block: 878 in the whole bench (GBA_JITA_SMC): not a cost.
The TM2 writes are the Flash save loop (Mac trace, from frame 10534, pc 0800cc50-0800ccd2, ~57,000 rounds): stop, reload 0xFFBD, start with IRQ (0xC2), reload 0, stop. v13: a control write that leaves a stopped timer stopped only stores the value (as io_write16); a reload write to a running TM2/TM3 runs natively when its next overflow comes after the write (then the later tick sees only overflows after it, which use the new value), not with cascades. DEV GBA_JITA_TMR counts the remaining reasons; GBA_JITA_ENTER counts why the dispatcher chain ends.

### Interpreted instructions (melonDS IPROF, frames 1900-12000, v9 base)
9.58 M interpreted = ~950 per frame (1.4 %): after a break 3.82 M, after a native exit 4.12 M, other 1.64 M. Top 256-byte areas: 08005900 811 k, mixer setup and mode-switch thunks 03005600-03005900 839 k together, 0800d000 300 k, 08132b00 195 k, 08003700 182 k, 0821d900 169 k, IRQ dispatcher 03001a00 152 k. The DSi "interp" phase (17 % of samples) is therefore per-break work (I/O side effects, DMA copies, re-entry), not the instructions themselves.
v11_rel melonDS: Lazarus bench EXACT 36a19c0d, 96.7 fps (v10_rel 93.2), stubs still in ITCM (end 01007dbc); FireRed bench EXACT 7b786801, 117.6 fps; all 7 games EXACT. v11_dev XLM4A XLWGCHECK: all 7 games EXACT, wg_bad=0; Lazarus bench EXACT, lean path ran 496.8 M of 806 M instructions (old wrapper v6: 572.8 M; the rest ran translated, mostly the 4 KB page margin).
v13 also: m4a_core2 page-end margin 1024 bytes (was 4096; a word of 4 samples moves < 4 x 128 + 1 bytes): less of each 64 KB sample page runs translated (1.6 % instead of 6.25 %). DEV PC sampler: main RAM in 256-byte buckets (GBA_PCS_MR256, pcmap.py).
Branch range (found before any tier run): B/BL reach +-32 MB; the ITCM stubs (0x01006xxx) are ~33 MB from the NWRAM tier (0x03100000), so tier code needs veneers (ldr pc, [pc, #-4]; .word target; pool of 128 at the tier start) for stub calls and the branch to the shared Thumb exit. The first v12 build (no veneers) was deleted unrun. The shared Thumb entry/exit (21 words, every Thumb run) now sits in ITCM after the stubs when there is room (DEV XLTXARENA: old place).
Builds for the next DSi session: v11 (lean mixer), v13n (v11 + native timer writes + mixer margin 1024 + Thumb entry/exit in ITCM), v13 (v13n + NWRAM tier, TIER=1), v13_dev (DEV, all counters).
v14: VCOUNT loads (16-bit) in native code: the line after the cycles not yet ticked (only non-event line ends can lie in them; near a line end, 16 cycles, the interpreter); DMA SAD/DAD/CNT_L stores in native code (stored only; the channel latches them at enable). DEV XLNOIOX: old behaviour. Builds v14n_rel (M4AFAST), v14_rel (M4AFAST + TIER), v14_dev.
Bug found by the gate (v13n, melonDS): `itcm_stubs_end=00000000` (stubs in main RAM: slow on the DSi, melonDS did not show it: 100.9 fps). emit_tx after the stubs ran with the per-block emission cap (E() stops at 1100 words; the stubs end at ~1327): overflow, so all stubs fell back to main RAM. Fixed (cap raised around emit_tx); v13 builds deleted; the gate now fails on itcm_stubs_end=00000000.
v14 melonDS: v14n_rel Lazarus bench EXACT 107.8 fps (v11 96.7, v10 93.2), stubs in ITCM (01007e04); FireRed bench EXACT 119.0 (v11 117.6). v14n_rel all 7 games EXACT. v14_rel (tier) all 7 games EXACT. v14_dev XLTIER XLM4A XLWGCHECK: 7 games EXACT, wg_bad=0, tier active in melonDS (Lazarus 600: 355 blocks moved, 45,742 of 65,536 words, 38 veneers). v14_rel (tier) Lazarus EXACT 103.7 (melonDS does not model the cache misses the tier saves; only its cost). DEV counters (v14_dev, Lazarus bench): I/O exits 265,718 (v10: 704,839); left: DMA3CNT start 40.6 k, KEYINPUT 22.8 k, BG1-3 scroll stores ~75 k, DISPCNT loads 16.6 k. Dispatcher (GBA_JITA_ENTER): 1,352,587 calls, 3,265,663 runs, 1,422,356 runs left through a link slot; chain end: no block 969,884, declined 192,740, first instruction missed 176,146, budget 13,657. Timer writes: no misses left (GBA_JITA_TMR all 0).
DEV ITCM overflow found: m4a_core2.s went to ITCM in DEV builds too (ASFLAGS took DEFINES before the DEV defines): DEV stubs fell to main RAM. ASFLAGS now after the DEFINES; DEV ITCM ends 01006a10 (stubs fit). Release unchanged (same bytes).
Exactness hole found by review (no gate showed it): io_read16 sets g->io_mask (2 = VCOUNT) for the spin-loop skip, which then stops a skipped loop at the next line end; the v14 native VCOUNT load raised io_reads but not io_mask, so a skip could jump over line changes the loop reads. v15: the native path sets io_mask like io_read16. v15 also: KEYINPUT loads (keys change only at a frame start, an event) and DISPCNT loads native (io_mask 4); BG/window/mosaic/blend stores 0x008-0x055 native (plain stores in the core, no event input). v14 builds stay valid for speed A/B (same results on the benches), v15 is the merge candidate.
v14_dev Lazarus 2400 XLM4A M4AVERIFY (margin 1024): 168,960 checks, bad=0. BENCH3 sanity (melonDS, v14_dev): runs to done=1, then the Lazarus run (no crash); melonDS maps WRAM-B to the ARM9 (MBK2 8c888480, MBK3 9c989490: master 0), so the ARM7 guard lets the remap run. melonDS timings are not hardware numbers.
Tier policy (v15): the tier filled 70 % in the first 600 frames (intro and title code). When full it is now reset: its blocks are forgotten (they come back through the ring; hot ones move again after 24 entries), links into it undone, flushes++ (xlate_enter drops a pending link slot, as for a ring eviction); the veneers stay. GBA_TIER logs resets.
v15n_rel melonDS: Lazarus EXACT 108.7 fps (v14n 107.8), stubs in ITCM. v15p_rel (plain default build, no M4AFAST): Lazarus EXACT 95.9 (v10 93.2), stubs in ITCM. v15n_rel: FireRed bench EXACT 119.6, all 7 games EXACT. v15_rel (tier policy 2): all 7 games EXACT. v15p_rel (plain): all 7 games EXACT. v15_rel with reset policy 1 (24 entries, reset when full): EXACT but 92.7 fps: 15,164 moves and 45 resets in the bench (most blocks translated twice). Policy 2: 64 entries, at most one reset per 1800 frames (else no more moves until then).
v15n FireRed bench EXACT 119.6. v15_dev counters (Lazarus bench): I/O exits 121,889 (DMA3CNT start 35.9 k, DMA3CNT load 13.2 k, VCOUNT 8-bit loads 9.3 k, DMA0/1 control 6-5 k, RCNT 5.1 k); slot exits (GBA_JITA_LINK): dynamic re-target 906,302, dynamic new 1,491, static linked 3,955, target without linked entry 11,612, list full 0. So returns that alternate between call sites miss the one-entry inline cache ~75 times per frame. Hottest native blocks (melonDS sample, mixer translated in DEV): 0820d263, 0812b9ed, 0800888d, 081931e9, 08148b6f, the mixer's careful copy (130058c8).
v16: shared table for dynamic exits (256 entries: Thumb target pc -> linked entry), looked up natively on a per-site miss before leaving (no flags changed; r0 through the DTCM stack; hit: xl_slot = the site's slot, jump to the linked entry, which checks the budget); filled by xlate_enter when it links a dynamic slot; slots_evict and arena_reset clear its entries. DEV XLNODT: old.
v16 also: 8-bit VCOUNT loads native (same rule; high byte 0; io_mask 2 as gba_read8 -> io_read16).
v15_dev XLTIER XLM4A XLWGCHECK: 7 games EXACT, wg_bad=0 (Lazarus 600: 169 moves, 0 resets). v15_dev XLM4A XLTIER Lazarus bench EXACT: mixer native 561.9 M instructions (old wrapper 572.8 M, v11 margin 4096: 496.8 M); tier 2,735 moves, 7 resets, 24,853 words at the end; native pc samples (melonDS): tier 1,906, arena 1,361.
v15_rel tier policy 2: Lazarus bench EXACT 103.1 fps melonDS (policy 1: 92.7; v15n no tier: 108.7), stubs in ITCM.
v16 melonDS: v16n_rel Lazarus bench EXACT 110.0 fps (v15n 108.7), stubs in ITCM. FireRed bench EXACT 120.8 (v15n 119.6); all 7 games EXACT. v16_dev XLM4A XLWGCHECK: 7 games EXACT, wg_bad=0. v16p_rel (plain default): Lazarus EXACT 97.1 (v15p 95.9), stubs in ITCM (end 01007fbc). v16p_rel all 7 games EXACT. v16_rel (tier): Lazarus EXACT 104.9 (2,427 moves, 6 resets). v16_dev counters: dynamic re-links 906,302 -> 34,700; native runs 3,119,490 -> 2,267,151; slot exits 1,419,544 -> 575,886; chain end "no block" 986,856 (now the main dispatcher exit).
Refused keys after v16 (v16_dev XLM4A, Lazarus bench; chain end "no block" 980,008): ARM `bx r0` 03005950 (mixer exit, why=5: the ARM front end has no BX) 105 k + 8.9 k not found; Thumb `bx r0` 03005757 (mixer entry to ARM, why=8) 112 k; 030056d5 (4-instruction Thumb tail with a conditional branch, why=8) 64 k; 0821d939 (short ROM block) 41 k; 0824c529 (why=6) 27 k; IRQ dispatcher 03001a38/5c/80 (mrs/msr, why=5) 3 x 23.5 k; 080045f9 no block 26.8 k (a chain target in a full 2-way set: chain lookups never displace).
v17 (M4AFAST and DEV builds; plain build unchanged = v16p, its ITCM has ~36 bytes left): a chain lookup of a new key in a full 2-way set is counted in a 256-entry side table (main RAM helper); at XL_HOT it displaces the LRU way like a hot key. melonDS Lazarus: v17n EXACT 111.0 fps (v16n 110.0); DEV: chain end "no block" 986,856 -> 856,605, dispatcher calls 1,293,122 -> 1,173,450, blocks 10,074 (more translations: translation time 4.2 s vs ~3.1 s per bench). DEV XLNOPEND: old.
v17n_rel: all 7 games EXACT; FireRed bench EXACT 122.3 fps (v16n 120.8).
v17_dev XLM4A XLWGCHECK: all 7 games EXACT, wg_bad=0. v17 gate complete.

### DSi results 2026-11-29 (power cycle 07:52; release builds, Lazarus bench 12,000 frames, all EXACT 36a19c0d)
| build | runs | avg fps | median | p10 | full 60 |
|---|---|---|---|---|---|
| v4w (v4 + IPv4 Wi-Fi lib) | 2 | 49.3 | 52.1 | 42.5 | 27 % |
| v10 (hot C in release ITCM) | 3 | 51.9-52.0 | 54.6 | 44.2 | 32 % |
| v11 (M4AFAST=1: lean mixer) | 3 | 51.6-51.7 | 55.0 | 46.0 | 30 % |
| v17n (M4AFAST=1) | 3 | 56.0 | 58.2 | 47.9 | 45 % |
| v16 (M4AFAST=1 TIER=1) | 3 | **56.9** | **61.2** | **49.8** | **58 %** |
| v17t (v17 + TIER=1) | 1 | 56.1 | 60.4 | 47.9 | 54 % |
| v10_dev BENCH3 | 1 | 46.6 | 49.5 | 40.6 | 25 % |
| v17_dev (PC sampler) | 1 | 48.0 | 50.3 | 42.1 | 26 % |
FireRed bench (8600 frames, EXACT 7b786801): v17n 65.8 fps (median 72.9, full 60 73 %), v10 65.5 (71.7, 66 %).
Repeat runs of one build give the same numbers to 0.1 fps: the DSi bench is deterministic. melonDS ranks the tier last (it sees only its cost); the DSi ranks it first. The v17 displacement rule costs 0.8 fps on the DSi with the tier (v17t 56.1, v16 56.9): v18 turns it off in release builds.

BENCH3 (v10_dev, ARM9 cycles; MBK1 8d898581: WRAM-A to the ARM7; MBK2/3 8c888480/9c989490: WRAM-B to the ARM9; MBK4/5: WRAM-C to the ARM9):
| test | main RAM | NWRAM uncached | NWRAM cached |
|---|---|---|---|
| 16 KB code (I-cache misses), cycles per instruction | 9.78 | 12.08 | **4.37** |
| loads, 32-byte stride (D-cache misses), cycles per load | 93.0 (hit: 8.1) | 20.1 | 40.3 |
A main-RAM line miss costs ~93 cycles; a cached NWRAM line fill ~40. Code that misses the I-cache runs 2.2x faster from cached NWRAM (the tier). Data with many misses: an NWRAM home halves the miss cost.

DSi PC samples (v17_dev, 44,843 samples; no XLM4A, so the mixer runs translated): phases native 57 %, interpreter 15 %, translator lookups 7 %, sync 7 %, halt 5 %, frame 3 %. By place: ITCM stubs 17.8 % (prefetch-credit helper tseg/tk 4.4 %, word-load stub ldf2 3.3 %), arena 32.8 %, run_arm 6.2 %, xlate_enter 4.2 %, get_block 3.0 %, event_dist_full 2.7 %, gba_tick 2.5 %, run_thumb 2.5 %, gba_xl_io 2.1 %.

Stop of 28 Nov 19:53 (dev_v6_base): BOOT.LOG ends at `NET quiet=1 state=7` (the GBAPROBE start), TRAP.LOG at GBA_ANALYSIS_DONE; no HANG record in CRASH.LOG. The ROM analysis reads the SD card while the radio is still on (net_pause came after it): the SD + Wi-Fi freeze class (1k). v18: net_pause before the analysis; net_pause waits 15 frames after Wifi_DisableWifi (dswifi9.h: the ARM7 needs "a frame or two").
v18 (release defaults M4AFAST=1 TIER=1; chain-lookup displacement off in release; radio off before the ROM analysis, 15 frames after Wifi_DisableWifi): DSi Lazarus bench 56.6 fps twice (median 60.9-61.0, p10 49.5, full 60 56 %), EXACT; FireRed bench 64.8 (median 68.0, full 60 72 %), EXACT.

### Lazarus save dip (DSi, v16 run): the largest loss
Per 60-frame window, the bench loses 27.3 s against 59.73 fps; frames 10,500-10,800 alone lose ~15.5 s (11.6 fps for 180 frames). The Mac core (bench keys) traces frame 10,650: 104,376 GBA instructions, 56 k mixer, ~45 k Flash save code; 299 rounds of the per-byte program loop (0800d3b6-0800d3ea: Flash command AA/55/A0, data byte, then 0800d094: start TM2 as a timeout (reload 0xFFBD, 0xC2), poll the byte through the IWRAM thunk 03007d00 `ldrb r0,[r0]; bx lr`, stop TM2), 145 instructions and 578 GBA cycles per round. On the DSi a round costs ~31,000 ARM9 cycles: far more than interpreting it (~3,000). No WAITCNT write in the loop.
DSi profile of the save frames only (v18_dev XLM4A XLTIER, PCWIN 10560 10740, 3,370 samples): main-RAM C 58 %, translated code 10 %. I/O path (gba_xl_io 14 %, io_write16, io_read_cpu, gba_write16, save_write8) 25 %; event recompute (event_dist_full 7.9 %, sync, tick) 12 %; stubs 9 %; translation (xtranslate, tier_move, scan) 6 %; interpreter 7 %. A round has ~19 native I/O accesses (IME/IE/IF, TM2CNT_L/H, 4 Flash bytes).
Cause found with the Mac core (FRAME lines now print t_epoch and WAITCNT): the Flash library writes WAITCNT twice per sector, always the same value 0x4017; each write bumped t_epoch, and xlate_enter then rebuilt the stubs and reset the arena (all translated code and the tier lost, the code warms up again in the interpreter). 64 resets in frames 10,500-10,800 (one every ~4 frames), 68 more in frames 180-240. v20: a WAITCNT write of the same value does not update the tables (they are a function of the value only): t_epoch now changes 3 times in the whole bench. Mac references: all 12 ROMs EXACT in default, SYNCALL and EVCHECK modes (EVCHECK bad=0). FireRed bench, Unbound, Monomyth, FireRed, Seaglass: WAITCNT written only at boot.
v20 DSi: Lazarus bench **57.9 fps** (median 60.7, p10 49.5, full 60 57 %), EXACT; time lost vs 59.73 fps 23.9 s (v18 28.2 s); save frames 10,500-10,800: 17.0 s (v18 20.8 s); the boot window at frame 240 (68 WAITCNT writes) is no longer slow.
v21: TM2/TM3 reload writes and control writes that leave the timer stopped keep the next-event cache (event_dist_full uses their counters and controls, not the reload, and skips stopped timers; TM0/TM1 excluded: sound refill math uses their reload and TM1's cascade bit). In the save loop 3 of 5 timer writes per round no longer force a full recompute. Mac references: 12 ROMs EXACT in default, SYNCALL and EVCHECK (bad=0).
v21 DSi: Lazarus bench 58.2 fps (median 60.9, p10 49.5), EXACT. v20 FireRed bench 66.0 (median 69.0, full 60 76 %, min 32.8; v18 64.8, min 22.9), EXACT.
v20 save-frame profile (DSi, v20_dev PCWIN 10560 10740): translation 8.5 % -> 0.5 %, interpreter 12.8 % -> 8.6 %; I/O path (gba_xl_io, io_write16, io_read_cpu, gba_write16, odsi_xl_io, gba_timer_advance) ~28 %, event_dist_full 8.8 %, stubs 9.7 %.

### v22: hot main-RAM code in DSi NWRAM (WRAM-C)
Own linker files (src/arm9/ld/odsi_arm9.{mem,ld,specs}: BlocksDS ds_arm9 files + section .nwram at 0x03700000 in its own segment, load copy after .data and before the BSS, segments in load-address order for ndstool). GBA_NW (gba.h) puts a function there: odsi_xl_io, gba_xl_io, xl_pending, io_notify, io_read16, io_read_cpu, io_write16, open_bus, open_bus16, unmapped16, flash_write, save_write8, gba_timer_advance, dma_fast, gba_write8, spin_check, run_arm, gbav_present (22,008 bytes). nwcode_init (first in main): WRAM-C slots to the ARM9 (none taken from the ARM7), mapping at 0x03700000, read/write test, MPU region 3 cachable, copy and compare; a GBA run refuses to start without it (GBA_NWCODE line). The linker adds the long-branch veneers (ITCM -> NWRAM is 39 MB): ITCM +32 bytes, stubs still in ITCM.
| DSi Lazarus bench (EXACT) | avg | median | p10 | full 60 | lost vs 59.73 fps | frames 10,500-10,800 |
|---|---|---|---|---|---|---|
| v18 | 56.6 | 60.9 | 49.5 | 56 % | 28.2 s | 20.8 s |
| v20 | 57.9 | 60.7 | 49.5 | 57 % | 23.9 s | 17.0 s |
| **v22** | **60.8** | **63.5** | **51.1** | **66 %** | **18.5 s** | 15.0 s |
melonDS (v22_rel): iotest and Lazarus 600 EXACT, GBA_NWCODE ok=1.
v23 (v22 + NWRAM pc buckets) DSi 60.4 fps; v24 (+ PCWIN in release) 60.7, EXACT (code-layout noise ~0.5 fps).
Release profile, gameplay frames 4,500-10,400 (v24, 18,316 samples): phases native 48 %, dispatcher (xl) 17 %, interpreter 15 %, sync 6 %, halt 4 %, frame 4 %, translation 3 %. Places: ITCM 44 % (stubs 16 %, m4a_core2 5.6 %, run_thumb 3.5 %, get_block 3.4 %, xlate_enter 3.4 %, gba_tick 2.4 %), arena 18 %, tier 12 %, main RAM 16 % (xtranslate + scan 2.2 %, gba_m4a_at 0.7 %, psg_send 0.5 %), NWRAM 10 % (run_arm 4.5 %, gbav_present 2.1 %). Hot main-RAM buckets (whole bench): rpage/rpage_gen (get_block's page checks) 1.6 %, gba_m4a_at + sub_flags 1.9 %, psg_send + gbaa_sample 1.2 %, interpreter helpers (cond_ok, set_nz, rd/wr) ~1.3 %, memcpy 1.1 %, scan/xtranslate ~2 %.
v25: those to NWRAM (GBA_NW; 34 KB there now), rpage/rpage_gen to the release ITCM (ITCM ends 0x01006928, stubs end 0x01007de4). DSi Lazarus bench **61.4 fps** (median 64.0, p10 51.9, full 60 68 %), EXACT; time lost 17.8 s.
melonDS gate (v22_rel): all 7 games EXACT, GBA_NWCODE ok=1.
Release save-frame profile (v24, PCWIN 10560 10740, 2,052 samples): gba_xl_io 16 % (NWRAM), stubs 14 %, gba_event_dist + event_dist_full 7.4 %, io_write16 + gba_write16 7.4 %, gbav_present 3.9 %, gba_sync 2.3 %, odsi_xl_io 2.1 %: ~800 ARM9 cycles per native I/O access.
v26: the polling-loop test of a short backward branch (tloop_has_counter: such loops stay in the interpreter for the spin skip) also counts BL/BLX/BX and PUSH as work: Lazarus' task loop 0821d92a-0821d93c (bl, then a state compare; 41 k exits per bench, why=8) is translated. Exact by construction (only native vs interpreter). DSi **62.0 fps** (median 64.4, p10 52.8), EXACT.
v27: RAM Thumb blocks look back up to 16 halfwords before their start for that test (ROM blocks did already): 030056d5 (beq 28 bytes back to a loop with a store; 63 k exits). DSi 61.9 (median 65.1), EXACT: no measurable change.
v28: gba_xl_io and xl_pending as ARM -O2 (xlate.c is Thumb -Os), io_write16, io_read_cpu, save_write8, io_notify as ARM (GBA_ARMFN). DSi **62.8 fps** (median 65.9, p10 53.2, full 60 72 %), EXACT; save frames 14.9 s.
melonDS gate (v22_rel): Lazarus bench EXACT 36a19c0d.
v28 FireRed bench DSi: **69.9 fps** (median 77.0, p10 55.2, full 60 84 %), EXACT (v20 66.0, v18 64.8).
v29: fwin_fill in main RAM for DEV builds only (DEV ITCM was full after v28); timing ROM compare in melonDS DSi mode (DS mode has no NWRAM: since v22 a GBA run refuses to start there, GBA_NWCODE ok=0, and compare.sh printed nothing; found by the v22 gate).
v30: WRAM-B mapped at 0x03740000, right after WRAM-C: one tier from the end of the NWRAM C code (0x03709000) to 0x03780000 (476 KB, was 256 KB at 0x03100000). DSi Lazarus bench **63.1 fps** (median 65.8, p10 54.1, full 60 72 %), EXACT; tier 1,953 moves, 3 resets (v16-v28: 6-7); time lost 14.8 s.
Tier move threshold A/B with the 476 KB tier: TIER_HITS 32: 62.4 fps (3,455 moves, 6 resets) vs 64: 63.1: 64 stays. (The "16" build was byte-identical to "32": make did not rebuild after a sed edit in the same second; not measured.)
v32: the block table (8,192 x 32-byte entries in release, static assert) 32-byte aligned (aligned_alloc; calloc gave 8: most entries crossed two D-cache lines). DSi 63.1 fps (median 65.6, p10 54.3), EXACT: same as v30.
v29 DEV counters on the DSi (XLM4A XLTIER, whole bench): dispatcher calls 962 k (v17: 1.17 M), chain end "no block" 643 k (857 k), declined 188 k, careful runs 309 k; refused keys: 03005757 (Thumb bx to the ARM mixer, why=8) 46 k, 03005910 declined 30 k, 0824c529 (why=6) 27 k, the ARM IRQ handler 03001944/1a38/1a44/1a5c/1a64/1a80 (why=5: MRS/MSR) ~20-24 k each. The "xl" phase includes the native mixer (m4a_try runs it inside xlate_enter): about 8 of its 17 %.
v33: gba_xlramchain on in release (short RAM Thumb blocks that end in a branch, e.g. the Flash read thunk 03007d00 `ldrb r0,[r0]; bx lr`, once per saved byte). DSi 63.0 fps (median 65.9, p10 53.9), EXACT; save frames 14.7 s (v32 14.9 s). v30 repeat: 63.1 (identical numbers: runs are deterministic).
Phase-restricted release profiles (new autorun PCPHASE n, release builds too; gameplay frames 4,500-10,400): interpreter phase = run_arm 33 %, run_thumb 22 %, gba_run 5 %, t_fetch 3 %; hot part of run_arm: its loop head (fetch, timing calls through veneers). IPROF (DEV, DSi, frames 1900-12000): 6.35 M interpreted instructions = ~630 per frame; ARM in IWRAM (mixer setup/exit 0x030057xx-0x030059xx, IRQ handler 0x03001a00) is interpreted cold. Sync phase: gba_tick 25 %, sound FIFO DMA (dma_run, gba_write32, io_write16), audio output.
v35: MRS (CPSR: guest NZCV from the host flags inside a block + g->cpsr; SPSR: g->spsr) in the ARM translator; MSR still ends a block. DSi 62.8 fps (median 65.6), EXACT: no gain (the IRQ handler is not a cost). Kept as DEV switch XLMRS, off by default.
v36: an I/O write that leaves the next-event cache valid (no time passed, same cached event time) keeps next_event (gba_event_dist would return the value gba_sync just stored). Mac references: 36 of 36 OK (12 ROMs x default, SYNCALL, EVCHECK bad=0). DSi 63.0 fps (median 65.8), EXACT: no measurable change. Release save-frame profile before it (v34): stubs 13.5 %, gba_xl_io 11 % (Thumb build: 16 %), gba_event_dist + event_dist_full 8 %, io_write16 + gba_write16 7 %.
Gate notes: the timing ROM needs a DEV build (IWDUMP is a DEV command), so "release timing" in the v20/v22 chains was not a valid step; the DEV timing step is (ALL EXACT on v22_dev). v22 coverage: The_purple_night CRC = Mac (b25c4136), flagged only for STUBS_IN_MAIN_RAM (v22 DEV ITCM full); DEV ITCM room now: fwin_fill and gba_read32 in main RAM for DEV only (GBA_HOTD; release byte-identical).
ITCM placement A/B for the native I/O handler (DSi, Lazarus, all EXACT; lost = time below 59.73 fps):
| build | change | avg | median | save frames | lost in the save | lost elsewhere |
|---|---|---|---|---|---|---|
| v36 | (I/O handler ARM in NWRAM) | 63.0 | 65.8 | 14.7 s | 9.7 s | **5.2 s** |
| v37 | gba_xl_io (ARM) + odsi_xl_io in ITCM; gba_m4a_fast, dma_run to NWRAM | 62.4 | 64.0 | 12.4 s (20 fps) | 7.4 s | 6.7 s |
| v38 | gba_xl_io as Thumb in ITCM; dma_run, gba_obs_dist to NWRAM | 62.9 | 64.4 | 12.9 s | 7.9 s | 5.8 s |
The handler in ITCM makes the save ~20 % faster, but what has to leave ITCM costs more in normal play: v36 stays. Next: free ITCM that normal play does not use (boot9_stub, 460 bytes, runs only when an NDS file boots), then retry.
FireRed v36: 70.4 fps (median 79.1, full 60 84 %), EXACT.

### v36 merge gate (melonDS, DSi mode, 13:14-15:04): all EXACT
Release: 7 games EXACT, Lazarus bench 36a19c0d, FireRed bench 7b786801 (GBA_NWCODE ok=1, stubs in ITCM to 01007f64). DEV: 7 games EXACT; XLM4A XLTIER XLWGCHECK 7 games EXACT (wg_bad=0); timing ROM ALL EXACT; network boot associated; Lazarus SYNCALL + ROMSLOTS 24 EXACT; coverage 10 of 10 EXACT (FuzzARM, THUMB_Any, ARM_Any, Apotris, Skyland, BlindJump, Attack_on_Voxelburg, BeatBeast, The_purple_night, piuGBA demo). DSi: Lazarus 63.0 fps, FireRed 70.4 fps, both EXACT. Merge rule met: timing merged to main.

### v39: per-K prefetch-credit helpers in the NWRAM tier
tseg with add = 0 ("use credit": s = min(c, K); x -= s; c -= s) called the ITCM helper tseg_k (mov r11, #K; bl; 9 words with a push/pop of r0). Now 31 helpers, one per K (K <= cap <= 24), made once at tier_init after the veneer pool: ldrb r11,[pf_c]; sub r10,r10,r11,lsl#16; sub r11,r11,#K; bic r11,r11,r11,asr#31; add r10,r10,r11,lsl#16; strb r11,[pf_c]; bx lr (flag-free, no stack); the call site is one bl. Same arithmetic. DEV A/B switch XLNOTKN.
| DSi (EXACT) | v36 | v39 |
|---|---|---|
| Lazarus avg / median / p10 | 63.0 / 65.8 / 53.9 | **64.5 / 66.1 / 55.8** |
| Lazarus full 60 | 71 % | **78 %** |
| Lazarus lost vs 59.73: save / elsewhere | 9.7 s / 5.2 s | 9.6 s / **3.1 s** |
| slowest gameplay 60-frame window | 42.7 fps | **50.1 fps** |
| FireRed avg / p10 / full 60 | 70.4 / 54.9 / 84 % | **72.0 / 57.5 / 88 %** |
melonDS: iotest, FireRed 300, Lazarus 600 EXACT; stubs in ITCM.
DEV break counters (GBA_BREAKS, v39 DEV on the DSi): 1.03 M outer-loop passes per Lazarus bench (86 per frame); 160 k of them after a native I/O hit set g->brk (gba_sync). v40 kept the break flag after native I/O hits (no IRQ can become pending there; run_thumb reloads its event countdown after every native run): DSi 64.4 fps (median 65.9), EXACT, save frames unchanged (14.6 s): no gain, removed. The counters stay (DEV).

### Other games on the DSi (v39, Lazarus bench script: A every 40 frames from 1900, 12,000 frames; Mac references with the same keys)
| game | avg | median | p10 | full 60 | state CRC | translator share |
|---|---|---|---|---|---|---|
| Unbound | **14.2** | 12.9 | 7.0 | 37 % | 3f14732c EXACT | 57 % |
| Monomyth | **12.6** | 11.7 | 8.2 | 14 % | 933a6e4a EXACT | 58 % |
| Seaglass | 106.8 | 110.5 | 95.7 | 99 % | dbeaedab EXACT | 2 % |
| FireRed (this script) | 74.2 | 73.9 | 61.8 | 92 % | e4e4174c EXACT | 2 % |
Cause (Unbound, DEV counters on melonDS, 1,800 frames): 113,393 translations, 88,005 of them again after a source change, 160 k full source compares. The retranslated keys are ARM IWRAM code at 0x0300619c-0x03006314: a sound mixer (not the MP2K one) that patches its own inner loop for each channel (030061d8: ldm a table of instruction words, add lr, pc, #52; stm lr, {r0, r1} into the loop). New DEV histogram XL_RETRANS.
v41: after XL_SMC_MAX = 8 translations after source changes, a block is interpreted (bad = 9); counts and marks are cleared every 600 frames (on_frame), so code that changes once per scene comes back to native. Unbound 1,800 frames (DEV): 2,351 translations, 236 retranslations, translator 1.0 s (was 112.7 s), EXACT. DSi Unbound bench **26.0 fps** (median 21.5), EXACT; now 60 % interpreter (the patched mixer loop). melonDS: iotest, Unbound 900, Monomyth 900, Lazarus 600 EXACT. DEV ITCM: hb_dist to main RAM for DEV only (GBA_HOTD).
v41 DSi: Monomyth 20.9 fps (was 12.6), Lazarus 64.2, EXACT.
v42: saved translations of changing blocks (128-entry table, arena code only; swapped in when the current source equals a saved copy; ring eviction and arena resets drop them; no tier moves for such blocks; the mismatch path is one NWRAM function so the ITCM still fits the stubs). Unbound 1,800 frames (DEV): 38,609 variant hits, 687 saves, no block marked for the interpreter, EXACT.
| DSi (EXACT) | v39 | v41 | v42 |
|---|---|---|---|
| Unbound bench | 14.2 | 26.0 | **36.7** (median 33.1) |
| Monomyth bench | 12.6 | 20.9 | **35.8** (median 33.4) |
| Lazarus bench | 64.5 | 64.2 | 63.7 |
melonDS v42 release: iotest, Unbound 900, Monomyth 900, Lazarus 600, FireRed 300 EXACT. Unbound (v42) phases: interpreter 31 %, native 42 %, dispatcher 16 %; interpreter phase: run_arm 52 %, run_thumb 16 %.
v43 (A/B): AMAX 128 (blocks up to 128 instructions) made Unbound slower (DEV interpreter 80 %): back to 64. Kept: a translation that overflows the per-block caps (1,100 words, 128 literals, misses) is retried with half the records (before: false, then an arena reset and the block refused).
Unbound DEV counters (v42, 1,800 frames): 720,605 of 849,151 dispatcher calls ended at "no block"; new DEV histogram XL_NOBLOCK (4,096 keys): 614,968 of them at 03006314, refused with reason 9 (self-modifying). Its code does not change: the block ended with `b 0x3006404` (0x03006354), and the scan went on past an unconditional forward branch because the branch's own target counted as "code may continue", so it took the next word, a counter that changes every frame, as an instruction. Every change was a new source: 8 translations, then the interpreter.
v44: an unconditional block end stops the scan unless an EARLIER branch jumps past it (conditional forward branches still extend the block; DEV XLNOFWDSTOP = old rule). Unbound 1,800 frames (DEV): interpreter 45 % -> 19 %, dispatcher calls 849 k -> 231 k, "no block" 720 k -> 83 k, EXACT. melonDS release: all 7 games EXACT.
| DSi (EXACT) | v42 | v44 |
|---|---|---|
| Unbound | 36.7 | **41.7** (median 40.0) |
| Monomyth | 35.8 | 36.0 |
| Lazarus | 63.7 | **64.7** (median 67.3) |
Monomyth DEV counters (v44, 3,000 frames with the bench keys, EXACT bc23b41d): dispatcher 20 %, interpreter 14 %, 73 k declined chain ends; refused: short Thumb RAM blocks 030017e9 / 03001875 (why=8), ARM blocks with MRS/MSR/BX 03001f0c, 030026fc-03002878 (why=5); its self-modifying mixer (0x03001b48-0x03001cc8) uses the variant cache (400 translations again).
DSi stop 2026-11-29 ~20:40: during the v44 FireRed bench (it rebooted and started the run: AUTORUN KEYS logged, Wi-Fi off; no answer after that). melonDS runs the same FireRed bench with v44 EXACT 7b786801 (118.6 fps): not a v44 fault as far as melonDS shows. Needs a power cycle; scratchpad dsi_rescue.sh saves the logs when it answers.

### Romhack tech stack and the stress ROM (2026-11-29)
Modern romhacks: binary FireRed hacks (Radical Red, Unbound) insert C code built with modern GCC (CFRU battle engine, DPE); decomp hacks (Lazarus and most new hacks) use pret pokeemerald/pokefirered with pokeemerald-expansion (modern GCC by default since 1.7.0, agbcc possible). Sound: the MP2K (m4a) driver, often with ipatix' HQ mixer (about 0xB00 bytes of ARM code in IWRAM). Measured on the Mac reference, one frame each (instructions, ARM share, Thumb/ARM switches; IRQs: 2 per frame in all):
| game @frame | instructions | ARM (IWRAM) | ARM from ROM | switches |
|---|---|---|---|---|
| Unbound @600 | 45,760 | 67 % | 12 | 42 |
| Monomyth @600 | 37,061 | 23 % | 0 | 8 |
| Lazarus @500 | 55,814 | 87 % | 0 | 26 |
| FireRed @250 | 101,650 | 28 % | 0 | 18 |
| Seaglass @400 | 38,940 | 73 % | 612 | 66 |
| Radical Red @5000 (frbench keys) | 41,889 | 54 % | 0 | 16 |
| FRLG+ @8000 (frbench keys) | 41,045 | 56 % | 6 | 20 |
Stress ROM (own code, src/tools/stressrom, Thumb C built with modern GCC, ARM IWRAM routines, own Thumb division like agbcc's libgcc): 8 phases of 600 frames (logic: objects, sort, collisions, a bytecode script engine with a switch table; mixer: 8 channels into a buffer, ARM IWRAM; self-patching mixer; Thumb<->ARM calls 3,000 per frame (a micro-benchmark: real games switch 8-66 times); HBlank IRQ with a per-line scroll write (228 IRQs per frame); DMA (HBlank DMA, DMA3, BIOS CpuFastSet); Flash save (one 4 KB sector per pass, byte program, timer-IRQ timeout, Flash read from IWRAM through a pointer, as agb_flash); all). Load on a GBA (reference): logic 90 %, mixer 59 %, self-patching mixer 48 %, calls 67 %, HBlank IRQ 44 %, DMA 2 %, all 76 % of a frame; Flash: a sector takes about 6 frames (normal for a save). mkplan.py makes single-workload ROMs. Mac reference 4,800 frames 509f404e (EVCHECK same; SYNCALL runs the same instructions with the same cycles to the end (traced frames 2699-2701, 4799, 4800), only its final hash differs: it syncs the I/O state later at the stop).
v45: Thumb `mov pc, rm` / `add pc, rm` (the switch tables of GCC and agbcc: `ldr r3, [r2, r3]; mov pc, r3`) translated as a computed Thumb jump (no interpreter exit; DEV XLNOMOVPC = old).
| melonDS fps per phase (EXACT) | logic | mixer | smc mixer | calls | HBlank IRQ | DMA | Flash | all |
|---|---|---|---|---|---|---|---|---|
| v44 release | 31.9 | 114.0 | 123.1 | 13.8 | 21.9 | 170.8 | 12.0 | 36.3 |
| v45 release | **50.3** | 113.6 | 122.6 | 13.8 | 21.9 | 172.1 | 12.1 | **45.3** |
melonDS v45 release: all 7 games EXACT.
Romhack patcher src/tools/romhack_patch.py (IPS/UPS/BPS, own code, CRC checks): Radical Red 4.1 (UPS, 32 MB, crc fba55dd8) and FRLG+ 1.5.1 (BPS, crc 964763c0) from the user's FireRed v1.0 (dd88761c); cfr.bps needs FireRed v1.1 (84ee4776): not built. Both reach the bedroom with the FireRed bench keys (frbench_keys.txt); Mac references 8,600 frames: Radical Red 223203a2, FRLG+ a2f375fe.
Per-line display effects (probe LINEW=1: CPU writes to display registers during lines 0-159, and frames with an HBlank DMA into a display register at VBlank), bench runs: FireRed / Radical Red 8,600 frames: 25 frames HBlank DMA to BLDY (fades); Lazarus 12,000: 1,428 frames (11.9 %) HBlank DMA to BG1HOFS (title screen, frames ~530-1980); Seaglass 64 frames BG1HOFS; Unbound 1, Monomyth 0; CPU mid-frame writes 2-4 per run. The DSi renderer keeps one register state per frame (gba_video.c), so these effects show flat: a picture gap, not a state difference.

### DSi results 2026-11-30 (v45 release, after the power cycle; all EXACT)
| bench | v44 | v45 |
|---|---|---|
| Lazarus (12,000 frames) | 64.7 | **64.9** (median 67.4, p10 55.5, 76 % full 60) |
| FireRed (frbench, 8,600) | crashed | **73.0** (median 79.6, p10 60.0, 90 % full 60) |
| Unbound (12,000) | 41.7 | **42.2** (median 39.9) |
| Monomyth (12,000) | 36.0 | 35.8 |
Stress ROM on the DSi (4,800 frames, EXACT 509f404e), fps per phase: logic 44.2, mixer 98.4, self-patching mixer 88.1, calls 12.7, HBlank IRQ 14.3, DMA 111.9, Flash 9.4 (6.4x slower than a GBA), all 36.2 (melonDS: 50.3 / 113.6 / 122.6 / 13.8 / 21.9 / 172.1 / 12.1 / 45.3).
v45 meets the merge rule: main fast-forwarded to 585459e (v45).
v44 FireRed crash (2026-11-29 ~20:40, the red bottom screen): DATA_ABORT at 0x02124230 (translated code in the main-RAM arena), 14 s into the run (intro, before the scripted keys), r11 = 0x0000f194, lr = pc - 4; the handler logged the record twice (same registers, 68 ms apart), no CODE line, and did not restart (stuck on the red screen until the power cycle). melonDS runs the same bench EXACT (no caches in melonDS). v45 runs it on the DSi without a crash: cause unknown (the switch-table change moves FireRed's blocks).
Romhacks on the DSi (v45 release, FireRed bench keys, 8,600 frames; ROMs pushed to /roms/gba at ~250 KB/s): Radical Red 4.1 **70.9 fps** (median 68.6, p10 60.7, 92 % full 60) EXACT 223203a2; FRLG+ 1.5.1 **89.8 fps** (median 93.3, p10 75.2, 97 % full 60) EXACT a2f375fe.
v46: per-line display effects (core log of display-register writes in lines 0-159, CPU and the HBlank DMA fast path; frontend tables per DS line, two DS DMA channels in HBlank mode). lines.gba (own test ROM): wave, HBlank-IRQ stretch, window circle, fade, mode 7 floor all match the probe's per-line reference (SNAP frame_N_ln.png; the probe renderer has no windows: the circle checked by eye). melonDS: stress 4800 and 7 games EXACT. Cost (melonDS): DMA phase 172 -> 147 fps; v48: tables hold only the written register range.
v47: MP2K checks off after 600 frames when no MP2K loop was found (GBA_M4A_OFF; Unbound: off at 600; Lazarus/FireRed: stay on).
v49: crash handler body on its own 16 KB main-RAM stack. melonDS CRASHAT 120 (DEV): one record with the CODE line, then the console restarted (Unlaunch menu). The v44 record (twice, no CODE line, no restart) fits a handler stack overflow.
v50: Thumb short-loop test: self-updating registers count as progress. DSi v50 Lazarus 58.1 with STUBS_IN_MAIN_RAM: ITCM 32 bytes too full (stubs need __itcm_end <= 0x01006b20: climit = itcm_words - 8, stubs 1,327 words).
v51: gba_set_mode to NWRAM: __itcm_end 0x010069c8, stubs and the shared Thumb entry/exit in ITCM. DSi (EXACT): Lazarus 64.4, Unbound **44.0** (v45 42.2), Monomyth **37.4** (35.8), Radical Red 70.7; stress per phase logic **72.0** (44.2), mixer 100.9, smc mixer 93.7, calls 14.9, HBlank IRQ 15.1, DMA 105.3, Flash 9.8, all **42.3** (36.2). FireRed: **DIFF** b61f62f6 and 52.6 fps.
FireRed DIFF cause (melonDS v50 DEV, MEMHASH2 per frame): split at frame 14 (registers, cycles, IWRAM; EWRAM same); XLVERIFY found no bad block; XLNOSELFC = EXACT. The new rule made FireRed's IF wait 080008aa-080008b2 native (ldrh r1, [r2, #28]; adds r0, r3, #0; ands r0, r1; cmp r0, #0; b): a polling loop that the reference spin-skips.
v52: a self-updating register counts only if nothing else in the loop sets it (load, copy, mov #imm, mov hi, pop). melonDS FireRed 120 EXACT.
DSi v52/v53 (all EXACT): FireRed 72.9 (v52), stress (v52) logic 71.6, all 42.4; v53 Lazarus 64.6, Unbound 44.2, Monomyth 37.8, Radical Red 70.9, FRLG+ 90.0. v53 adds the volume setting (/OpenDSi/volume.cfg; VOLUME 5 set on the DSi). main fast-forwarded to v53.

### Homebrew sweep on the DSi (v53 release, 1,800 frames, no input; Mac references made the same way; all EXACT so far)
| ROM | fps | full 60 | cause found (reference + DSi profile) |
|---|---|---|---|
| Apotris | 39.9 | 34 % | HBlank DMA into palette 0 every line (backdrop gradient): a line event per line; gradient not drawn (v56 draws it) |
| Attack on Voxelburg | 11.3 | 0 % | bitmap mode 4 drawn in software (23 %), VBlank wait by DISPSTAT polling: 60 % of instructions spin-skipped, interpreter 55 % (v57, v60) |
| BeatBeast | 31.3 | 0 % | 46 KB ROM -> VRAM DMA per frame over a 64 KB ROM page boundary: per-unit loop, dma_fast 38 % (v58) |
| BlindJump | 29.8 | 6 % | 73 IRQs per frame (timers), libgba IntrMain with MRS/MSR/BX: run_arm 24 % (v59: MRS) |
| Celeste Classic | 64.9 | 100 % | |
| Galactic Quest | 16.1 | 0 % | 98 % ARM code in IWRAM: dispatcher (xlate_enter + get_block) 25 %, run_arm 12 %, bitmap rendering 13 % (v61: ARM RAM block links, v60) |
| GBADEV Containers | 112.7 | 100 % | |
| MeteoRain | 28.0 | 0 % | (not profiled yet) |
| Minicraft | 232.4 | 100 % | |
| piuGBA demo | 146.4 | 96 % | |
Lazarus title (HBlank DMA to BG1HOFS each line): 64.1 fps at 66.7 k instructions per frame against the intro's 87.0 fps at 70.4 k: about 26 us per line event. A lazy HBlank DMA is not exact (the reference sets t_nseq after each DMA: the next CPU access is N, so the DMA's position in the instruction stream matters).
v55 melonDS: Monomyth 900, Unbound 900, FireRed 300, Lazarus 600 EXACT. v57 reference change (VBlank polling skip) and v58 (paged DMA copies): all Mac references unchanged (stress, FireRed/Lazarus/Unbound/Monomyth/Radical Red benches, 17 homebrew).
v61: ARM RAM block links (link epilogue + tagged slot word per exit to a known target; linked entry at the block end: budget, page marks and generations, xl_lo/hi, pf_live, flags, registers; the dispatcher links tagged slots, never to the MP2K mixer head; eviction resets ARM slots to the shared ARM exit; block start = the lower of code and linked entry). The link body moved out of ITCM (xl_link, NWRAM): __itcm_end 0x01006a18, stubs and the Thumb entry/exit in ITCM.

### DSi v63 -> v65 (2026-11-30 morning; all EXACT)
v61 ARM links broke the variant cache for self-patching code (xv_save refused blocks with a linked entry): v63 DSi stress self-patching mixer 16.3 fps (v52 93.2), Unbound 26.5; melonDS sw2 (DEV, v63): 14.6 fps, XLNOALINK 110.7, XLNOLOOPSTOP 14.6; DEV counters: interpreter 95.7 %, mixer blocks retranslated 7 times each. v65: the variant cache takes ARM blocks with a linked entry (their entry checks the source pages): melonDS sw2 128.7 fps EXACT. v64: stage_tiles / ln_build in NWRAM (with two callers they left gbav_present and fell into main RAM: Lazarus mainram samples 3,065 -> 3,718).
| DSi | v53 | v65 |
|---|---|---|
| Lazarus | 64.6 | 63.7 |
| FireRed | 72.9 (v52) | 72.0 |
| Unbound | 44.2 | **46.9** (median 46.0) |
| Monomyth | 37.8 | **40.3** (median 39.6) |
| Radical Red | 70.9 | 70.8 |
| FRLG+ | 90.0 | 90.1 |
| Attack on Voxelburg | 11.3 | **30.5** (median 60.9, 79 % full 60) |
| BeatBeast | 31.3 | **47.7** |
| BlindJump | 29.8 | 33.7 |
| Apotris | 39.9 | 38.8 (gradient drawn) |
| MeteoRain | 28.0 | 32.2 |
| Skyland | 27.1 | 28.0 |
| Galactic Quest | 16.1 | **23.6** |
Stress (v65): logic 72.5, mixer 100.2, self-patching mixer 93.0, calls 14.8, HBlank IRQ 17.5 (v52 15.5), DMA 105.1, Flash 8.4 (v52 9.8), all 41.6. A/B queued: v65na (no ARM links), v65nl (no store-loop stop) on Lazarus, FireRed, stress (Lazarus/FireRed -1 %, Flash -14 %).
DSi screenshots (v65 DEV): Apotris backdrop gradient drawn; Attack on Voxelburg (mode 4) one flat color: the game never sets BG2PA-PD (write-only, zero in the core, 0100h on hardware after the BIOS); v66: a zero matrix in bitmap modes is drawn 1:1 (as the software renderer).
A/B on the DSi (all EXACT): v65na = v65 without ARM links, v65nl = without the store-loop stop.
| | Lazarus | FireRed | stress logic / mixer / smc mixer / HBlank IRQ / Flash / all |
|---|---|---|---|
| v65 | 63.7 | 72.0 | 72.5 / 100.2 / 93.0 / 17.5 / 8.4 / 41.6 |
| v65na | 63.8 | 71.6 | 72.5 / 100.7 / 96.0 / 17.7 / **9.9** / 41.7 |
| v65nl | 64.0 | 72.3 | 72.6 / 101.3 / 93.6 / 17.6 / 8.6 / 42.0 |
Neither explains the 1 % Lazarus/FireRed drop against v53. ARM links cost the Flash phase 15 % on the DSi only: melonDS DEV counters for sw6 are identical with and without links (no ARM links form there), so it is a hardware effect (likely cache pressure from the larger ARM blocks). Next: v65na on Unbound, Monomyth, Galactic Quest (what the links bring in games).
No-link A/B in games (DSi, EXACT): Unbound v65na 45.2 (v65 46.9: links +3.8 %), Monomyth v65na 41.1 (v65 40.3: links -2 %), Galactic Quest v65na 19.3 (v65 23.6: links +22 %). Links stay on (ARM-heavy code gains; the Flash phase and Monomyth lose a little).
Monomyth IPROF (v66, MRS on, frames 1000-3000): 837 interpreted instructions per frame (v53: 1,506); the mixer bucket 03001b00 fell from 1.275 M to 33 k. Left: after breaks 1.04 M, 03001c00 115 k, 03001800 92 k (MP2K Thumb part and its bx to ARM), the IRQ handler (MSR CPSR blocks 030027f8, 03002850-0300287c).
BlindJump DEV counters: the libgba IntrMain blocks are entered ~64 times per frame; refused in release: bx r2 (030000bc), mov pc, lr to the BIOS (030000e8), msr cpsr_fc (030000ac, 030000d8); Thumb bx pc veneers into ARM division code in ROM (08049db5 etc.).
DSi screenshots: the bitmap-mode picture was missing only in the screenshot (the capture used bank D, which holds the bitmap); captures now use bank C. Attack on Voxelburg mode 4 on the DS hardware: correct title screen.
main fast-forwarded to v67 (release = v66).

## 2026-11-30 day: v68-v70b (DSi, all EXACT)
| Test | v65 | v69b | v70b |
|---|---|---|---|
| Lazarus 12000 | 63.7 (60 fps 76 %) | 65.6 (82 %) | 65.4 (83 %) |
| FireRed bench | 72.0 | 73.0 | 73.0 |
| Monomyth 12000 | 40.3 | 44.1 | - |
| Unbound 12000 | 46.9 | 47.2 | - |
| BlindJump 1800 | 33.7 | 37.6 | - |
| Attack on Voxelburg / BeatBeast / Apotris | 30.5 / 47.7 / 38.8 | 31.3 / 48.2 / 39.5 | - |
| MeteoRain / Skyland | 32.2 / 28.0 | 35.6 / 29.2 | - |
| Galactic Quest 1800 | 23.6 | ARM7 stop (see below) | 23.8 |
| Stress calls / HBlank IRQ / Flash | 14.8 / 17.5 / 8.4 | 18.2 / 21.0 / 9.7 | 18.1 / 21.0 / 10.4 |

v69: native ARM BX / MOV pc / MSR CPSR and Thumb BX to ARM (IRQ handler paths of libgba and the decomp IntrMain). v69 first wrote g->brk through an ARM 12-bit immediate (brk is at ~7.8 KB): melonDS DIFF on 3 games; v69b sets brk in C (xl_cpsr_changed), compile-time checks for the offsets. v70: a WAITCNT write that changes only the SRAM wait bits keeps the translations.

ARM7 stop (red bottom screen, 2026-11-30 10:34, v69b, Galactic Quest): the run log ends at GBA_RUN_BEGIN (no audio start line, no frame line), no crash record (the ARM9 watchdog paints red when the ARM7 heartbeat stops; SD and restart go through the ARM7). melonDS: the same build runs Galactic Quest 600 EXACT. Same point as the earlier "ev3" hang (after the audio start). Likely cause: enableSound() (two SPI transactions to the power chip) ran in the ARM7 FIFO IRQ at the first SND_START / PSG command, while the VBlank IRQ reads the touch screen over SPI. Fix (v70b): enableSound() once at ARM7 start, before the VBlank IRQ is on. v70b: Galactic Quest 1800 EXACT on the DSi (one run; the hang was random).

## 2026-11-30: new games sweep (v70c, DSi, 3600 frames, keys START@300/90*36:4,A@330/45*72:4; all EXACT vs Mac)
| Game | avg fps | slowest 60-frame window | windows >= 59 fps |
|---|---|---|---|
| Pokemon Ruby (Rev 2) | 101.9 | 53.1 | 98 % |
| Pokemon Sapphire (Rev 2) | 99.2 | 51.2 | 96 % |
| Metroid Fusion | 90.2 | 49.3 | 98 % |
| Pokemon Emerald | 89.1 | 35.1 | 94 % |
| Ghost Grey 1.0.5 (hack) | 81.7 | 32.2 | 88 % |
| Harvest Moon FoMT | 80.4 | 35.2 | 93 % |
| Gaia 3.2 (hack) | 72.4 | 36.3 | 79 % |
| Mother 3 (Tr) | 66.5 | 34.6 | 47 % |
| Fire Emblem 8 | 52.3 | 12.7 | 72 % |
| Fire Emblem 6 (T) | 48.1 | 14.7 | 74 % |
| Advance Wars 2 | 29.2 | 11.4 | 0 % |
| Golden Sun TLA | 26.5 | 20.2 | 3 % |
Mac refs (3600 frames, those keys): mother3 0536fee6, fe6 990e1547, aw2 4d7e859a, fe8 4d230be6, gs2 c132714f, hmfomt 7cf8b632, mfusion dc7284f9, emerald e323b623, ruby 85ff1fb9, sapphire 951df66a, gaia 1fd7157a, ghostgry 38124008. Mother 3 600 frames (no keys): ed571256.

Second ARM7 stop (11:06, v70b, Mother 3 start): the log ends at GBA_HEADER (inside the save-tag scan, before any sound command), 5 ms after NET state=paused. So the v70b sound change did not fix it. melonDS: Mother 3 600 EXACT. v70c: ARM7 stage markers (own cache line at mailbox + 0x1E0: VBlank stage, own FIFO command, libnds storage FIFO handler entries/exits, main loop, IME/IE) and the ARM9 watchdog writes them on the bottom screen when the ARM7 stops (rows 18-23, live; test command A7SHOW reads them back). Found with it in melonDS: the ARM7 VBlank handler runs with IME = 0 (no nested IRQs), so the v70b SPI-overlap idea is unlikely; after start, SD data does not pass the ARM7 storage handlers (6 calls in 60 s).

Golden Sun TLA: Mac profile: the hot Thumb loop 0801353a is an idle poll (spin-skipped on the DSi); the work is the interpolating sound mixer (ARM, IWRAM 03000980-03000e40: conditional MUL/MLA, conditional LDRSB with writeback, 14 live registers). DSi IPROF: ~6.5k interpreted instructions per frame only; the native code is the cost (~95 DSi cycles per native GBA instruction).

Dead end (not shipped): silent-write spin skip (a verify pass, interpreted, compares every RAM store; only unchanged memory -> skip). Exact (13 references unchanged) but it never fired: the Advance Wars 2 idle loop (08036dfe, 27-48 % of the instructions in frames 1550-3200) calls a task function that bumps epoch every pass (an I/O access that changes with time), so the passes are not identical. AW2 frame 3500 is real work (148k instructions, IWRAM Thumb pixel loop 03005d30).
Second try (not shipped): silent-write verify + "line-only epoch steps do not break a match when the loop read no DISPSTAT/VCOUNT" (exact on 16 references). The AW2 idle loop then matches and arms, but every verify pass sees a DMA: AW2 runs an HBlank DMA each line (its per-line effect table) and one idle pass takes about half a line. A skip cannot cross the per-line event anyway. No gain -> reverted.
Prefetch credit code cost (DSi, DEV build, XLNOTIME = no credit code, inexact, upper limit): AW2 25.3 -> 28.7 fps (+13 %), FE8 41.9 -> 44.8 (+7 %). Not the main limit.
Native profiles (DSi XLPROF, 3600 frames): Golden Sun phases interp 31 % / native 28 % / dispatcher 20 % / sync 13 % / translate 4 %; mixer loop 030009a4 native at ~20 DSi cycles per GBA instruction; 488k chain exits at 03000ca4 (an ARM LDM from ROM: the range stub serves IWRAM/EWRAM only) = ~3 % of the time. AW2: native 56 % / interp 19 % / dispatcher 11 % / sync 7 %; Thumb ROM blocks at ~45 DSi cycles per GBA instruction; the idle-loop blocks (08036e09-08036e43) ~18 % of the time.

## W2 (2026-11-30): jit_resume refusals; t_nseq resume = dead end (not shipped)
Counts (v71 DEV + XLM4A XLTIER XLMRS, 3600 frames, DSi, all EXACT), first failing reason of jit_resume:
| Game | calls | ARM pc not RAM | t_nseq | no hot mark | translator declined | native run ok |
|---|---|---|---|---|---|---|
| AW2 | 1,026,416 | 511k (440k ROM) | 197k | 38k | 30k | 250k |
| FE8 | 464,123 | 221k | 34k | 89k | 22k | 97k |
| GS2 | 1,069,652 | 11k | 463k | 379k | 37k | 173k |
pipe_n, tick>=event, Thumb BL 2nd half: ~0. ARM code in ROM is interpreted by design.
v72 (t_nseq: charge N-S extra before the native run): Lazarus DIFF. Cause: Game Pak code whose first instruction is a cart data access is charged N once by the interpreter, but the native block adds N-S itself (pf_nx0): double charge. Reverted.
v73 (t_nseq accepted for IWRAM/EWRAM code only, cart refused), DSi release, all EXACT:
| Game | v70c avg fps | v73 avg fps | v73 slowest | v73 >=59 |
|---|---|---|---|---|
| AW2 | 29.2 | 29.4 | 11.5 | 0 % |
| GS2 | 26.5 | 26.2 | 20.7 | 3 % |
| FE8 | 52.3 | 51.8 | 12.5 | 74 % |
| FE6 | 48.1 | 48.0 | 14.9 | 74 % |
| Mother 3 | 66.5 | 66.8 | 34.8 | 47 % |
| Lazarus | 65.4 | 64.8 | 15.2 | 80 % |
| FireRed bench | 73.0 | 72.5 | - | - |
Lazarus 36a19c0d EXACT, FireRed 7b786801 EXACT. No gain (< 2 %): the t_nseq refusals are in Game Pak code. Dead end; code reverted. no_want: xl_want already counts every call of a resume pc in the same filter, so the "count resumes" option is already in effect.
(One earlier v73 Lazarus run was lost to a DSi Wi-Fi/log failure and power cycle, not a result.)
Kept: dsibench.sh passes EXTRA through; DEV GBA_JITA_IOHIT table (W3 step 1).

## 2026-11-30 evening: M1 fast timing model (branch magic, v80e; DSi, all EXACT vs the fast-model refs.txt)
Fast model (PLAN_MAGIC.md): Game Pak fetch with prefetch on = 1 cycle per halfword, otherwise S of the code region; no prefetch buffer, no "next fetch N" rule; data N/S, refills, MUL m unchanged. ARM code in ROM is translated now. References made by src/tools/makerefs.sh (M0 proved it reproduces every old reference on the exact model).
| Test | v70c (exact model) | v80e (fast model) |
|---|---|---|
| Lazarus 12000 | 65.4 (60 fps windows 83 %) | 76.8 (96 %) |
| FireRed bench | 73.0 (91 %) | 84.9 (95 %) |
| Mother 3 | 66.5 (47 %) | 74.4 (84 %) |
| Fire Emblem 8 / 6 | 52.3 / 48.1 | 61.5 / 57.1 |
| Advance Wars 2 | 29.2 | 34.5 |
| Golden Sun TLA | 26.5 | 28.2 |
| Stress logic / calls / HBlank IRQ | 70.6 / 18.1 / 21.0 | 114.1 / 18.7 / 22.1 |
Translator fixes found with XLVERIFY on the way (each charged differently from the interpreter): (1) the folded ROM literal load charged the next fetch as N (K_CONST: now T_SM1); (2) ARM B/BL to the next instruction: the interpreter sees sequential flow (npc == pc + 4 in ARM state, no refill), the translator charged a refill (BlindJump 08047b90); (3) the same for ARM BX/MOV pc jump tables at index 0 (Fire Emblem 8 03003df8): a flag-free compare with pc + 4 leaves through the plain epilogue. A v80d bug on the way: `add pc, pc, lr, lsl #2` reads pc + 8, so the next word is always skipped (a nop is needed): it took the wrong exit (Lazarus bad_pc at frame 1, melonDS and DSi). DEV verifier fix: XLVERIFY replays a block in the state it ran in (t_run), not the state after a BX/MSR (it reported false mismatches since v68).
Stability: test runs restart the DSi after the run (AFTERRUN REBOOT, release too) and play mode restarts after the player exits a game: no radio rejoin after SD work (the ARM7 stops of today). Bench scripts empty the DSi TRAP logs before a run and print NO_RESULT for a lost run.
M2a dead end (v81, not kept): guessed IWRAM/EWRAM loads inline (flag-free check, host address, cost; full stub out of line). Exact (XLVERIFY clean on Lazarus, stress, Monomyth; DSi all EXACT) but no gain: the memory-stub share fell and the translated-code share rose by the same amount (bigger blocks, 8 KB I-cache): Lazarus 76.8 -> 76.4, FireRed 84.9 -> 83.7, Mother 3 74.4 -> 71.7, FE6 57.1 -> 55.1, AW2 34.5 -> 34.2; only the stress mixer phase 107.4 -> 117.6. Lesson: an access costs ~10 instructions whether in a stub or inline; only native addresses (one host instruction, no check; M4) cut it.
M2b (v82, kept): KEYINPUT fast path in front of odsi_xl_io (generated in arena_reset): a 16-bit load of 0x04000130 gets g->keys with io_reads++, io_mask |= 4 and the data cost, without the 13-register C call. DSi, all EXACT: AW2 34.5 -> 36.9 (I/O share 13.0 % -> 6.2 %), others unchanged (Lazarus 76.9, FireRed 84.9, GS2 28.1, FE8 61.2, FE6 56.9, Mother 3 74.2). melonDS iotest, stress sw4, Lazarus, BlindJump EXACT. DEV A/B: XLNOKIO.

## 2026-11-30 night: M3 events at taken branches (v83c; DSi 8/8 and melonDS 11/11 EXACT vs the new refs.txt)
Model rule (interpreter and translator): a due event is processed only after a taken branch / pc write, at a syncing I/O access, or in halt/SWI; not after every sequential instruction. Translator: no worst-case refusals and no careful variants; a due check on every taken internal branch edge (exit to the target); exits are "sequential" (miss, fall-through, MSR, ARM pc + 4: g->xl_seq) or "taken" (the dispatcher stops when due and the caller processes the event: g->xl_due). Native I/O fast paths miss when an event is due at the access (xl_pending, exact: counts flushed before every memory call, before the condition skip).
| Game | v82 | v83c |
|---|---|---|
| Lazarus 12000 | 76.9 | 82.0 (96 %) |
| FireRed bench | 84.9 | 88.8 (96 %) |
| Mother 3 | 74.2 | 75.6 (98 % windows >= 59) |
| FE8 / FE6 | 61.2 / 56.9 | 64.5 / 60.7 |
| AW2 | 36.9 | 40.8 |
| Golden Sun TLA | 28.1 | 34.2 |
Bugs found on the way: (1) xl_seq first placed above 4 KB in gba_t (build failure); it replaces the unused stub scratch byte t_reg (offset 138). (2) The DEV verifier replay processed the due event inside the replay (DMA cycles counted, DMA writes not undone): the replay now ignores events. (3) The I/O "due" check used r10 without the unflushed counts (BlindJump DIFF): xl_pending + a flush before every memory call. (4) That flush first sat inside a conditional access's skip region (counts lost on the not-taken path; iotest DIFF): it is before the skip now.
M2c (v84, kept): Thumb PUSH/POP through SP in ROM blocks inline: the range stub's IWRAM hit (canonical IWRAM range + alignment flag-free check, host address, cost words + 1 for loads, first/last byte page marks for stores; no own-range check: the block is in ROM); the stub out of line otherwise. Found by mapping ITCM PC samples to stubs (GBA_PCS_FINE + GBA_STUBMAP): AW2 spent 21 % of DSi time in the range stubs (push/pop of its idle loop's calls). DSi (all EXACT): AW2 40.8 -> 46.9 (memory stubs 36.7 % -> 18.3 %, 60 fps windows 0 -> 28 %), FE8 64.5 -> 65.7, FE6 60.7 -> 61.6, others unchanged. melonDS 4/4 EXACT. DEV A/B: XLNOINPP. (XLVERIFY journals stores through the stubs: the inline path is off under XLVERIFY.)
M4b dead end (v85, not kept): clear brk after a native I/O hit when no IRQ can be taken, no halt and the next event did not move (ev_abs/ev_ok), to save the outer-loop pass. Exact (melonDS 4/4, DSi 8/8) but no gain: Lazarus 82.4 -> 81.1, AW2 46.9 -> 46.2, FE6 61.6 -> 60.9, others within 0.3 (the outer passes are cheap). DSi dispatcher stats (v84 XLPROF, 3600 frames): block runs per frame AW2 286, FE8 292, GS2 745; outer passes per frame 170 / 131 / 304; native I/O hits that set brk 88.7k / 117k / 3.9k; declined runs 0 (M3).
v86 (kept): spin skip re-detection. A loop pass with the same registers and flags as the snapshot but other memory/I/O state (an event or DMA came between the passes, e.g. a sound FIFO refill) takes a new snapshot at once (was: the old snapshot was kept up to 8 passes). Golden Sun 2's VBlank wait (0801353a, ldrh/and/cmp/beq on IWRAM 0300121c) is broken ~78 times per frame by sound DMA refills: spin_check calls 632 -> 142 per frame (Mac probe). A skip gives the same state as running the passes: Mac references 47 of 47 unchanged. DSi (all EXACT): GS2 34.6 -> 38.9, FireRed 88.9 -> 96.3, AW2 47.1, FE8 66.0, FE6 61.7, Mother 3 75.5, Lazarus 82.4. A/B: SPINOLD8. Probe tools: IOHIST=lo,hi (I/O writes and CPU reads per register in a frame window; IOHLOG=1 logs each write of the first frame; SPINCK lines: spin_check calls per loop).
Lazarus slow scene (frames 10560-10740, 14 fps) = Flash save: per byte StartFlashTimer/StopFlashTimer (timer 2 as timeout) + 4 Flash writes + 1 poll: ~17 accesses, ~240 us per byte on the DSi (~385 bytes per frame). Earlier work (v24-v38) measured ~800 DSi cycles per native I/O access there. Open.
v86 romhack sweep (DSi, all EXACT; seaglass added to makerefs.sh/dsibench.sh, 12000 frames ref 8121a678): Unbound 12000 58.1 fps (min 32.2, median 55.0, 47 % >= 59; split: native 31.6 %, stubs 15.2 %, disp 11.8 %), Monomyth 12000 55.2 fps (min 38.9, median 50.8, 26 % >= 59; split: stubs 23.4 %, native 23.4 %, disp 12.9 %), Seaglass 12000 125.2 fps (min 38.1, median 129.9, 99 % >= 59), Ghost Grey 3600 100.0 fps (min 34.1, median 123.7, 91 % >= 59).
v87 (kept): remove dead T_PF stubs from ITCM (~2.4 KB freed), enable stub_ldf[1] (EWRAM fast loads), add stub_stf[0..1] (1-reg ROM-block fast stores, no CPSR save, no SMC check). melonDS 4/4 EXACT. DSi (all EXACT): Monomyth 55.2 -> 56.4 (+2.2 %, stubs 23.4 % -> 21.3 %, full60 26 % -> 28 %), Lazarus 82.4 -> 83.0, AW2 47.1 -> 46.9, FE6 61.7 -> 60.9, GS2 38.9 -> 38.7.
v88 (kept): range loads (LDM/POP) from the Game Pak ROM in the range-load stub: WS0 (0x08/0x09), the whole range in one loaded 64 KB page, cost N + (words - 1) * S + 1 (t_data); else miss. Found in the DSi block statistics (v84 XLPROF, GS2): block 03000ca4 had 951 ms native time and 0 runs: Golden Sun's mixer loop (IWRAM ARM) reads its samples with ldm r3!, {r10} from ROM; every pass missed (exit, dispatcher, a second entry with n = 0, interpreter): end_n0 = 193 per frame. melonDS: GS2 1800 frames XLVERIFY EXACT, 0 mismatches. DSi v87 -> v88 (all EXACT, 12 games): GS2 38.7 -> 43.6 (+13 %), AW2 46.9, FE8 65.3, FE6 61.0, Mother 3 76.2, Lazarus 83.4, FireRed 97.0, stress 28.7, Unbound 59.2, Monomyth 57.0, Radical Red 87.2, FRLG+ 105.0. A/B: XLNOROMLDM.
v89 (melonDS verified, DSi pending): the Thumb BL low half alone (0xF8xx: pc = lr + off, lr = next | 1; Golden Sun's indirect calls: mov lr, rX; .hword 0xF800) as a K_BX variant (aux 3). GS2 keys 081c09eb / 080147ff / 08024023 / 08024165 were refused blocks (reason 6). melonDS: gs2p path 2400 frames XLVERIFY EXACT, 0 mismatches; release iotest / sw4 / blindjmp EXACT. A/B: XLNOBLSUF.
v90 (melonDS verified, DSi pending): miss exits store xl_seq = 2; the dispatcher then leaves to the interpreter at once (was: a block entered at the missed instruction, which missed again with n = 0). melonDS release: iotest, sw2 (ca69879e), blindjmp, lazarus EXACT. A/B: XLMISSRETRY. Open question for the DSi: self-modifying stores (own-range miss) ran natively in the second block before; watch the stress smc-mixer phase.
Bench: the gs2 script (START/A) only reaches the data-transfer password menu (seen with SNAP screenshots). New id gs2p (B at the transfer question): the prologue scenes, ref 3600 = c5458ff5. gs2 kept for comparison.
DSi unreachable since 2026-12-02 20:48 (no hello after the v88 bench's last reboot): v90 bench not run.
v90 DSi (v88 + v89 + v90, all EXACT): AW2 47.3, GS2 (menu) 43.7, gs2p 50.1 (first run of the real scenes), FE8 66.8, FE6 62.4, Mother 3 74.7, Lazarus 83.3, FireRed 97.5, stress 29.4. main -> cacc3fa.
v91 (kept): conditional ARM BX Rm / MOV pc, Rm (was: unconditional only): the K_ABX exit code inside a condition skip; not taken = the fetch only (as a conditional B); the scan goes on after it. Golden Sun's decompressor bit reader (IWRAM: subs r2, r2, #n; movpl pc, lr) was refused ~75 times per frame (reason 5). melonDS gs2p 2400 XLVERIFY EXACT, 0 mismatches. A/B: XLNOCABX.
v92 (kept): a refusal (b->bad) of RAM code expires when its first two pages were written since (page generations kept in nwords; at most 8 retries per key). Before, a verdict was permanent: wrong for code overlays (Golden Sun swaps IWRAM routines). A/B: XLBADKEEP. DEV log XL_BAD5 (first 12 ARM first-instruction refusals with the opcode).
Dispatcher calls, melonDS DEV, gs2p 2400 frames (deterministic): before v88 585,305; v90 443,125; v92 342,660 (-41 %); end_n0 205,743 -> 95,467.
v92 DSi (all EXACT): AW2 47.5, gs2p 51.0, FE8 66.9, FE6 62.3, Mother 3 76.5 (the 74.7 on v90 was noise), Lazarus 83.6, FireRed 97.5, stress 29.6. melonDS release: iotest, lazarus, blindjmp, monomyth EXACT.
Open coverage gaps (gs2p, XL_BAD5 / XL_NOBLOCK): ARM LDR pc jump tables (0300285c: ldr pc, [pc, r12, lsl #2], 38 per frame), add pc, pc, rX (0300028c) and addne pc, lr, #8 (03000bb8), MRS as a block's first instruction in release (XLMRS is a DEV switch, off), SWI as first instruction (AW2/FE8 wrappers), Thumb bx pc veneers, reason-8 short RAM blocks.
Bottleneck check (v92, DSi release PC samples, share of DSi time): AW2 47.5 fps: native 21.2 %, stubs 17.4 %, I/O 9.8 %, interpreter 8.7 %, events 8.4 %, dispatcher 8.1 %. gs2p 51.0: interpreter 14.8 %, events 14.0 %, native 13.9 %, I/O 12.1 %, stubs 11.8 %, dispatcher 11.6 %. FE8 66.9: interpreter 14.1 %, native 13.9 %, I/O 11.9 %, stubs 11.6 %. FE6 62.3: stubs 15.4 %, native 15.1 %, interpreter 13.9 %. Lazarus 83.6: native 21.0 %, sound 12.4 %, stubs 10.8 %. Mother 3 76.5: native 27.4 %, unknown 18.3 %.
Slow scenes (PCWIN, v92 release): FE8 frames 660-900 (17-20 fps): interpreter 26.8 %, I/O 13.5 %, dispatcher 13.1 %, stubs 8.8 %, native 5.9 %; run_arm 18 % of samples. AW2 frames 1740-1920: interpreter 22.9 %, native 13.2 %, I/O 13.1 %, dispatcher 12.5 %; run_arm 16.5 %.
IRQ PATH = THE SLOW-SCENE BOTTLENECK (DSi, DEV IPROF build with release switches XLM4A XLTIER XLMRS XLRAMCHAIN, FE8 frames 660-900): interpreted instructions by address: BIOS page 0x000000xx 424,237 (class after_break 424,095), IWRAM 03002b00 45,431, 03003a00 10,221, all ROM buckets <= 5,028. Interpreter bus accesses: I/O reads 161,228, I/O writes 177,609, VRAM writes 72,176 (240 frames). The scene takes an IRQ per scanline (HBlank effect): ~228 IRQs per frame; each one = BIOS entry and exit in the interpreter, mode switches, IE/IF/IME accesses, chain ends (melonDS DEV, FE8 900 frames: end_region 54,005, end_budget 33,338). Same class as the stress ROM's hbl-irq phase (23 fps). Not the sound mixer (the pitched MP2K loop at 03002f38 is translated; GBA_M4A_OFF at frame 600 only stops the fixed-loop checks).
Coverage check (melonDS DEV + XLMRS XLRAMCHAIN = release rules, 2400 frames, hits): GS2 scenes: ARM ldr pc, [pc, r12, lsl #2] 92,145; Thumb bx pc veneers (4778, 20 IWRAM sites) ~20 k; add pc, pc, rX, lsl #n (e08ff1xx) ~7 k; addne pc, lr, #8 4,425. AW2: swi wrappers (df06/0b/0c/0e/11/12 + bx lr) 23.5 k, bx pc 7 k. Lazarus: ARM pop {.., pc} (e8bd80e5) 9,494, swi wrappers 5.4 k, bx pc 1.5 k. Unbound: pop {.., pc} 13,958, swi wrappers 2.7 k. FE8 (900 frames): swi wrappers 2.9 k, bx pc 0.9 k. MRS and short RAM blocks are DEV-default artifacts (on in release). melonDS note: the emulated SD image holds ~3 extra 16 MB ROMs; more = file_open_failed.
v93 (Mac verified, DSi pending): the BIOS IRQ stub in C (bios_irq_hle in gba_cpu.c, NWRAM, not inlined): the 7 instructions (0x18 b; 0x128 stmfd; mov; add lr; ldr pc; 0x138 ldmfd; subs pc, lr, #4) one per step with the same state, counts and event points as exec_arm + the ARM loop tail; it stops at brk or the instruction limit and the old path goes on from that pc. Hook in gba_run before jit_resume (ARM, IRQ mode, no trace, no stale pipeline). Mac probe: all 49 references unchanged (stress with its hbl-irq phase, FE8, all games). A/B: NOIRQHLE (DSi autorun and probe env). __itcm_end 0x01006948 (v92 0x01006770). DSi unreachable at 2026-12-03 (no hello): bench not run.
v93 DSi (kept, all EXACT): stress hbl-irq phase 23.8 -> 30.6 fps (+29 %); FE8 66.9 -> 73.0 (p10 20.6 -> 26.2, min 17.9 -> 20.6); FE6 62.3 -> 67.5 (p10 23.3 -> 29.4); AW2 47.5 -> 49.2 (p10 28.9 -> 32.9, min 19.4 -> 22.9); gs2p 51.2; Lazarus 84.2; FireRed 98.1; Mother 3 76.8; stress phases: logic 130.0, mixer 116.5, smc-mixer 111.2, calls 18.8, hbl-irq 30.6, dma 107.2, flash 8.0. Note: a ping fails while a bench run plays (WIFIOFF ON): not a dropped DSi.
v94 (kept): Thumb BX pc (interworking veneer: bx pc; nop; ARM code) as a K_BX variant (aux 4): the ARM path of a BX with the constant target (pc + 4) & ~3 (ttx_arm + epilogue). DSi (all EXACT): stress calls phase 18.8 -> 22.4 fps; others unchanged. A/B: XLNOBXPC. The calls phase (3000 Thumb -> ARM -> Thumb calls per frame through __arm_leaf_veneer = bx pc; b; ldr pc, [pc, #-4]; .word) was 49 % interpreter + 34 % dispatcher (PCWIN 1830-2390).
v95b (kept): ARM LDR pc, [..] (word, no writeback, unconditional): emit_mem loads into g->r[15] (rd 15 is never mapped), then the K_ABX MOV pc tail (bic #3, pc + 4 = sequential, else epi_dyn); ends the block. The epi_dyn epilogue is emitted for such blocks too (v95 without that: jump to a stale address, DATA_ABORT pc=fffffff8 on melonDS and a crash of the stress run on the DSi; watchdog reboot, bench went on). melonDS: stress 2000 frames XLVERIFY EXACT, 0 mismatches. DSi (all EXACT): stress calls 22.4 -> 31.4; gs2p 51.6 (p10 41.8); AW2 49.3; FE8 72.3; FE6 67.4; Lazarus 83.8; FireRed 97.9; Mother 3 76.7; stress hbl-irq 27.9 (v93 30.6, v94 30.2: watch), smc-mixer 106.8. A/B: XLNOLDPC.
Rule (again): a new-emitted-code build goes to the DSi only after its melonDS pre-check finished.
v96 dead end (not kept): DMA-fed FIFO channels played in batches (pending overflows; flush at line 160 and before writes to sound / FIFO / DMA / timer registers; no refill events). Deterministic, Mac probe GS2 26 % faster, but the audio changes: a late DMA read sees buffer data the game's mixer has already overwritten. Measured with the new probe tools SNDHASH=1 / SNDDUMP=path (FIFO A sample stream): frame-sized chunks of the exact stream found in the batched one: whole frame: Lazarus 8/40, GS2 0/40; one event per M refills: Lazarus 40/40 for M = 1, 2, 4; GS2 40/40 (M = 1), 38/40 (M = 2), 23/40 (M = 4). Golden Sun's mixer writes right behind the read position: no batching is audio-exact for it. Sound refill events stay per refill.
v97 dead end (not kept): straight-line BIOS IRQ entry/exit (bios_irq_fast; 1.0-1.3 KB, too big for ITCM, NWRAM). Exact (Mac 3/3, DSi 8/8) but no gain: FE6 67.4 -> 66.5, FE8 72.3 -> 71.9, stress hbl-irq 27.9 -> 26.6, others within 0.3. The 9 % "bios_irq_hle" share in FE8's slow scene is not the step loop itself.
FE8 slow scene per IRQ (DSi DEV XLPROF, frames 660-900, 228 IRQs per frame = one per scanline): 393 GBA instructions per line (59 = the IRQ round trip), 7.0 native runs, 1.88 dispatcher calls, 3.46 outer passes, 5.3 native I/O hits. Native time per run (natc, includes stubs, I/O C and the events synced inside them): 03004160 (IRQ dispatcher, IE/IF read + IF ack) 41 us, 08014cc5 (Thumb handler: VCOUNT, BG1VOFS) 31 us, 03004270 (exit: IE write, msr spsr, bx lr; 4 instructions) 18.5 us, 03004244 6.4 us, 0300425c 5.2 us; the game's main code 080d197d 113 ns per instruction. Release window profile: dispatcher 16.6 %, I/O 14.3 %, other C 12.1 %, stubs 8.7 %, interpreter 8.6 %, events 7.4 %, native 7.4 %. Next: split the I/O C cost from the event work synced inside it (per-step DSi timing), then decide: IRQ round trip inside one dispatcher call, or I/O asm handlers for IE/IF/IME/VCOUNT.
Note: stress hbl-irq phase by build: v92 23.8, v93 30.6, v94 30.2, v95b 27.9, v97 26.6 (falls with code layout: check placement of the IRQ path code).
v98 (review fixes, cloud review of PR #2): (1) v88 ROM range loads: a ROM whose size is not a multiple of 64 KB gets an end check (past the ROM end = open bus: interpreter), as stub_ldf; (2) the ITCM/ARM/noinline attribute of get_block had moved to bad_gen (v92 inserted bad_gen under it): get_block was inlined into its caller; now in ITCM again (__itcm_end 0x01006950); (3) a retried RAM refusal that fails again no longer resets the arena (the reset cleared smc, so the 8-retry cap never held, and each retry flushed all blocks); (4) a retry that translates clears smc (smc counts real code changes: tier and XL_SMC_MAX). Also is_ldr_pc() helper for the 3 LDR pc tests. melonDS release: waits, compat, iotest, lazarus 600, tonc bigmap and m7_ex (odd ROM sizes, Mac refs f52fa826 / f80988fb) EXACT. DSi (all EXACT): Lazarus 83.7, FireRed 98.0, stress 32.8 (calls 30.3, hbl-irq 28.2), AW2 49.0, gs2p 51.5, FE8 71.5, FE6 66.5; Mother 3: no result, the DSi did not reconnect after it (not run again). Same speed as v95b (noise). Open (pre-existing): a RAM key refused at chain 0 gets XL_NEVER in xl_hot, so the v92 expiry never runs for it.
ARM7 stop (2026-12-05 21:32, v98, Mother 3 start, red screen photo): stage gba_scan (loader reads the 32 MB file), SD in = 1CD / out = 1CC (an SD command in flight), V = 2 (inside Wifi_Update in the ARM7 VBlank IRQ), IE = 0x61 without the FIFO bit (libnds runs the storage handler with the FIFO IRQ masked and IME on, so VBlank nests into it). Wifi_Update never returned. v98b fix: the ARM7 VBlank handler skips Wifi_Update while sd_in != sd_out (next frame instead). melonDS waits, iotest EXACT. DSi: Mother 3 x3 76.6 EXACT (be84a606), Lazarus 83.7 EXACT, no stop. main -> v98b.

## 2026-12-06 night: library test (Option A, 1.0 = GBA complete + DS homebrew)
Library on the SD (from the user): /roms/gba/library 412 GBA, /roms/nds 604, /roms/gb 12, /roms/gbc 17 (GB/GBC: no emulator yet). Local copy GBA_NDS_ROMS_FOR_TESTING/ (gitignored).
Mac triage (src/tools/libtriage.py, gbaprobe 1800 frames, START/A keys, 23 s for all): 404/412 run with a picture. Stops: Boktai (bad_pc 002f00d8), CIMA (bad_pc fffffb5a), Iron Man and WrestleMania (bad_pc 04000000), Buffy and Double Dragon (Thumb at 0x1a: the DMA1 IRQ handler-table entry holds 1; sound DMA with IRQ on), Tomb Raider Prophecy (undefined e611e610 in ROM), Daredevil (no picture in 1800 frames). Core accuracy issues, open.
Batch mode (v99, autorun BATCH <frames> <list>, release): one ROM per boot, position file advanced before the run (a hang is skipped after the watchdog restart), result line per ROM in /OpenDSi/logs/batch.tsv (CRC, avg fps, slowest 60-frame window, stop). Scripts: libbatch.sh start/stop/resume, libreport.py (EXACT/DIFF/STOP/HANG against the Mac triage). melonDS: one step EXACT (waits b70ea5a4); DSi: restart loop works.
First DSi results: 1942 and 1943 EXACT but 6.6 / 7.1 fps. 1942 profile: xl_blocks=0, dispatcher 42 %, interpreter 21 %: its bytecode engine (IWRAM ARM) dispatches with ldrpl pc, [r10, r0, lsl #2] (157 sites), refused (v95 took only unconditional LDR pc).
v99 (kept): ARM LDR pc conditional forms and writeback forms (ldr pc, [sp], #4); the dynamic exit inside a condition skip (as v91). melonDS DEV XLVERIFY 1942 600 frames EXACT (4f8e85ac), 0 mismatches. DSi 1942: 6.6 -> 11.7 fps EXACT; now dispatcher 51 % (xlate_enter + get_block per bytecode).
v100 (kept): dtab_a, a 256-entry table (ARM target pc -> linked entry) in atx_dyn: a hit jumps straight into the target ARM RAM block's linked entry (budget, due, source pages checked there); xlate_enter fills it after an ARM dynamic exit (xl_slot = 2); slots_evict / arena_reset clear it. A/B: XLNODYNA. First build crashed in melonDS (ldr_const in the shared exit code has no literal pool: r0 = an instruction word); fixed with an inline word. melonDS release 7/7 + 1942 EXACT. DSi (all EXACT): 1942 19.9 fps (6.6 at v98b); stress calls 30.3 -> 38.6, mixer 118.3 -> 125.6, hbl-irq 29.3; Lazarus 83.0, FireRed 97.7, AW2 47.7 (noise range 47.5-49.3), gs2p 51.8, FE8 72.2, FE6 66.9, Mother 3 76.5. 1942 now: memory stubs 26.8 % (ldf 20.7 %: bytecode loads), translated code 15.7 %, dispatcher 13.2 %.
Library batch v100 (DSi, 1800 frames per ROM), first 96 ROMs (02:47): 92 EXACT, 4 STOP (Boktai, Buffy, CIMA, Double Dragon: same stops as the Mac), 0 DIFF, 0 HANG. Speed: 42/92 (45 %) at avg >= 60 fps. Slowest: Daredevil 9.4 (BIOS loop, see below), Boktai 2 13.7, Army Men Turf Wars 14.2, 3 Games in 1 14.3, Denki Blocks 15.8, DKC3 16.8, Block Party 17.3, 1942 19.9.
v101 (Mac verified, DSi pending): BIOS RegisterRamReset (SWI 1) now always sets DISPCNT = 0x0080 and does flag bits 5-7 (GBATEK): SIO registers (RCNT = 0x8000), sound registers (master off), all other I/O (display registers with BG2/BG3 PA/PD = 0x100, DMA, timers, KEYCNT, IE, IF acknowledge, WAITCNT, IME). Before: bits 5-7 ignored. Double Dragon Advance and Buffy: the intro enabled IE bit 9 (DMA1 sound IRQ) and reset into the game with SWI 1 (flags 0xdc); IE stayed on, the game's handler table has no DMA1 entry (bx 1 / bx 0). Iron Man, WrestleMania, CIMA: fixed by the same change. Mac triage: 409/412 ok (was 404). 66 library CRCs change (games that call SWI 1 with bits 5-7 at boot, Pokemon too): refs.txt regenerated (makerefs.sh); Emerald per-frame picture hashes unchanged (65 samples). __itcm_end unchanged (0x010069f8).
Mac failures left: Tomb Raider Prophecy (bad dump: the entry branch goes to 0x087fd9c0, zeros), Boktai (bad function pointer at frame 103; solar sensor GPIO not emulated), Daredevil (boot race: the VBlank IRQ comes while the main code clears a structure the handler uses; null pointer -> BIOS read e25ef004 -> bx 0; timing-dependent).
Probe tools: IEWLOG=1 (IE/IME/DMA-control writes), WATCH=<iwram offset> (each change of that word with pc), TR lines now with r1-r4.
v102 (melonDS verified, DSi pending): ARM LDM with pc in the list (ldmfd sp!, {.., pc}; conditional ldmlefd sp!, {pc}) translated: the loads as K_AMULTI, pc to g->r[15], then the v95 LDR pc tail (ARMv4: pc = value & ~3, no Thumb switch; sequential target = plain exit, else epi_dyn). STM with pc stays refused. A/B: XLNOLDMPC. DKC3 (16.8 fps on v100): 6 IWRAM keys refused ~44k times each per 1800 frames (reason 5, XL_BAD5 e8bd8030 / d8bd8000); after: gone. melonDS DEV XLVERIFY EXACT, 0 mismatches: DKC3 900 (290839c7), Lazarus 600, stress 2000 (80840483), 1942 600 (f2575685). melonDS release 8/8 EXACT. __itcm_end unchanged.
v101 batch (DSi), first 103 of 354: 99 EXACT, DIFF: Harry Potter IV [E], Kuru Kuru Kururin; HANG: Froggers Adventures, M-Type (all first runs, not seen on v100). Profile columns: interpreter-bound slow games (Justice League Chronicles 68.6 % interp, M&M's Blast 64.9, Iridion 3D 60.4, Kirby NiD 58.4) and native-bound ones (Go! Go! Beckham 87 % native, International Karate 79 %).
v103 (melonDS verified, DSi pending): two DSi/Mac differences from the v101 batch. (1) Kuru Kuru Kururin DIFF: native slow reads served by the I/O helper (VCOUNT, KEYINPUT, DISPCNT, IE/IF/IME, palette/VRAM/OAM, SRAM) left g->bus_pc stale; the game copies 0x04000000-0x04000056 to IWRAM by DMA3, the write-only registers read open bus = [bus_pc + 4]. Fix: the helper reads the access's GBA pc from its miss exit (xl_site_pc: ldr r11, =pc) and sets bus_pc for every read it serves. A/B: XLNOBUSPC. melonDS: Kuru 0289f0d7 = Mac (was b5146ad9 = DSi v101). Open: the KEYINPUT asm fast path (kio) does not set bus_pc. (2) Harry Potter IV [E] DIFF: the Mac reference was wrong: rom_fast returned ROM data for 0x0DFFFF00+ (EEPROM of a 32 MB cartridge) whenever that page was loaded (always in the flat Mac core; the paged DSi had it unloaded -> gba_read16 -> EEPROM). Fix in rom_fast (gba_cpu.c). Mac flat = paged = DSi a965ad59. Probe PAGED: partial last page of odd-size ROMs no longer read past the file (Breath of Fire, Castlevania AoS x2 gave "error"); whole library PAGED = flat. Triage v103: only Harry Potter IV changes; refs.txt unchanged. __itcm_end 0x01006a80 (stubs 01006a80-01007658 still in ITCM). melonDS release 9/9 EXACT (Kuru without keys 9ffb021f = Mac).
Mac failures checked: Boktai 1: bad pointer at frame 103 (r4 = a ROM function address used as data); a solar sensor model (GBATEK) did not change it: reverted. Open.
v104 (melonDS verified, DSi pending): batch HANGs. (1) Froggers Adventures [E] (old bug, v98b too): the game calls BIOS LZ77 with src = 0 (header = BIOS read e3a02004 -> 14.9 MB to EWRAM, as on hardware ~2.7 s of GBA time); the HLE read past the BIOS into unmapped space: open bus -> code16 -> gba_read16 -> unmapped16 -> open bus ...: endless recursion (DSi hang pc in unmapped16). code16 now reads only data regions (unmapped / I/O -> 0); then the 14.9 MB call itself passed the 3 s watchdog: gba_long_beat hook (core, every 16 K steps of LZ77/RLE/Huffman/diff; DSi: crash_main_beat). melonDS: Froggers 1800 EXACT 270b3c83 (43.6 fps). (2) M-Type: not a hang: the loader refused the header (complement check 0); batch wrote no result. Now a warning (GBA_HEADER_WARN) and the ROM runs (flash carts and emulators do too). melonDS: EXACT a6c98824. Mac refs unchanged. melonDS release 8/8 EXACT.
v101 batch 302/354 (07:50): 295 EXACT; new HANG: Super Mario Advance 3 [E].
v101 batch done (09:15): 351 results; combined with v100 (first 129) and the v103 Mac refs: 405/412 EXACT; no result 3 (Froggers, M-Type, Yoshi's Island [E]: fixed in v104, melonDS), DIFF 2 (Kuru Kuru: fixed v103; Double Dragon: open), STOP 2 (Tomb Raider bad dump, Boktai).
v104 DSi bench (all EXACT, new refs): Lazarus 82.8, FireRed 97.4, stress 32.3, AW2 48.5, gs2p 49.6, FE8 70.0, FE6 65.4, Mother 3 76.1. Bisect (fe8/gs2p/fe6): v101 71.4/51.8/67.5, v102 70.5/51.8/65.9, v103 70.7/51.6/65.9, v104 70.0/49.6/65.4: v102 (LDM pc) ~ -1 to -1.5 in FE6/FE8 (single runs, noise ~1); watch.
Yoshi's Island [E] hang (v101): same unmapped16 recursion as Froggers (v101 melonDS hang pc in unmapped16); v104 melonDS EXACT a8f8747f.
Double Dragon Advance DIFF (open): DSi/melonDS aca7757f vs Mac 1a1e1cbf; first difference frame 15: cycles 2 lower on the DSi (same instruction count), frame end at line 160 lc ~46180 (a long stall). Not the translator (XLHOT 1000000, XLNOLINK, XLNOIO, NOIRQHLE, XLNOM4A, DMASLOW: same). New DEV/probe line GBA_MH2C / MH2C (exact cycles, instructions, pc, line at the MEMHASH2 frames).
v105 (melonDS verified, DSi pending): native SRAM-space loads of 16/32 bits (the byte repeated, as gba_read16/32) and BIOS/unmapped (0x00/0x01) loads in the I/O helper; word loads skip the full stub's alignment check (DSi ARM9 legacy unaligned LDR = GBA rotation for RAM/ROM; the helper serves unaligned ones only for SRAM). A/B: XLNOOPEN. Justice League Chronicles (13.8 fps DSi, 69 % interpreter): a list walk through SRAM space (unaligned, ~5,000 miss exits per frame at 080883c8); melonDS interp 61 % -> 22 %, 14.9 -> 17.0 fps, EXACT 803c1971. XLVERIFY: JL 700 (40 XL_VERIFY lines at key 03001520, the same with XLNOOPEN: pre-existing, final CRC exact), stress 2000 and Lazarus 600 0 lines. DEV: GBA_XL_N0 (keys of miss exits), GBA_XL_MISSAT. melonDS release 8/8 EXACT.
v106 (melonDS verified, DSi pending): palette / VRAM / OAM accesses in the full memory stub (were: the C I/O helper per access: register save, instruction decode, gba_write16). All loads; 16/32-bit stores (8-bit stores stay with the helper: the hardware duplicates or ignores them); VRAM offset with the 0x10000-0x17FFF mirror and the core's 1 KB dirty bit; region access cost tn16/tn32; video stores join the XLVERIFY journal. A/B: XLNOVID. Need for Speed Most Wanted (12.8 fps DSi; 15 % of melonDS samples in gba_write16, bitmap renderer): melonDS 14.1 -> 16.5 fps, EXACT 73fce013. XLVERIFY (with keys): NFS 400 f472eecd, stress 2000, Lazarus 600 94f4fefc: 0 lines. Release stubs 01006a80-010078f4 (ITCM). melonDS release 8/8 EXACT.
New tool: src/tools/compatlist.py (COMPATIBILITY.md from batch results + Mac triage).
v107 (melonDS verified, DSi pending): ARM STM with pc in the list (APCS prologue stmfd sp!, {fp, ip, lr, pc}) translated: stores the instruction address + 12 (as the interpreter / ARM7TDMI). A/B: XLNOSTMPC. Justice League Chronicles: 20 XL_BAD5 refusals -> 0, EXACT, no speed change (17.0 fps melonDS). The 40 XL_VERIFY lines at 03001520 (IRQ entry: stmfd {lr}; mrs spsr; stmfd {r0}; msr to SYS; push) are a verifier artifact: XL_VMEM shows native = interp at the reported word (two journaled stores to the same stack word across a mode switch). melonDS release 8/8 EXACT.
Batch tool bug (fixed in libbatch.sh): a stop pushed after BATCH_DONE stayed on the SD; the v105 batch (10:45) and its 12:15 resume ended at the first item. Restarted 12:40 with v106 (list gba_list_v105.txt, 195 ROMs: < 60 fps or not EXACT).
v106 batch done (16:00, 195 ROMs: all < 60 fps or not EXACT at v101): 192 EXACT (Froggers, M-Type, Yoshi's Island [E], Kuru Kuru Kururin, Harry Potter IV now EXACT on the DSi), STOP 2 (Boktai, Tomb Raider: same as the Mac), DIFF 1 (Double Dragon). Library total 409/412. Speed vs v101 (189 ROMs): mean +0.55 fps, median -0.1. Gains: High Heat 2002 [E] 58.0 -> 89.2, Final Fight One 58.1 -> 65.4, Justice League 13.8 -> 21.1, Dragon Ball GT 41.6 -> 48.4, Medal of Honor Underground 53.0 -> 59.2, Doom 42.4 -> 48.5, Double Dragon 55.3 -> 60.7. Losses: Quieres Ser Millonario -6.6, SI Kids Baseball -5.0, Monsters Inc -4.3, Go! Go! Beckham -3.6 (A/B on frozen v101/v104-v107 running). COMPATIBILITY.md committed (compatlist.py --md: v101 rows for the 217 ROMs not in this batch).
Build A/B of the v106 losers on the DSi (frozen release builds, 1800 frames): the loss is from v103 (Beckham 36.8 -> 34.3, Monsters Inc 46.2 -> 43.8, Millonario 57.7 -> 53.4, SI Kids Baseball 40.6 -> 36.8); v104-v107 add nothing to it. Cause: v103 decoded the access pc (xl_site_pc: reads of translated code as data, D-cache misses) at every read the C I/O helper served; these games are helper-bound ("other" = NWRAM helper code 45-68 % of the DSi samples).
v108 (melonDS verified, DSi pending): 8-bit loads/stores at 0x0E (save region) in the memory stub (were: C I/O helper per access). A small C gate (xl_save_gate) does the helper's checks (no event due at the access, the helper's instruction forms, far from the next event); SRAM: g->sram[a & 0x7FFF] (stores: save_dirty, epoch++, mem_writes += 2 as wr8 + gba_write8); EEPROM / no save: loads read 0xFF, stores go to g->xl_wsink; Flash: the helper. Cost from g->tn16[14] at run time: a WAITCNT write of only the SRAM bits does not change t_epoch (no stub rebuild); the first version used the emit-time value: Kuru Kuru and Bomberman Tournament DIFF. A/B: XLNOSAVEST. Go! Go! Beckham [E] (EEPROM; reads and writes 0x0E000000 ~3,000 times per frame each): melonDS 1800 frames 67.7 s -> 29.6 s (26.6 -> 60.8 fps), EXACT ee513544; XLVERIFY 600: 0 lines. EXACT vs Mac: Kuru Kuru, Bomberman Tournament, F-Zero MV (SRAM). melonDS release 8/8 EXACT.
v109 (melonDS verified, DSi pending): lazy bus_pc. The helper (and the v108 gate, and the KEYINPUT fast path kio, which did not set it: open item closed) store only the miss word (g->bus_site); gba_bus_fix decodes it in open_bus or before translated code goes (arena_reset, slots_evict); interpreter reads clear it. EXACT: Kuru Kuru (the open-bus DMA case), Beckham, Bomberman, Justice League 803c1971. __itcm_end 0x01006a70.
v109 DSi (release, 1800 frames, 11 ROMs, all EXACT vs the Mac refs), v107 -> v109 fps: Go! Go! Beckham 33.8 -> 50.2, Monsters Inc 43.9 -> 51.0, Quieres Ser Millonario 51.4 -> 56.1, SI Kids Baseball 35.5 -> 39.4, Bomberman Tournament 141.2 -> 142.3, Justice League 21.3 -> 22.3, Final Fight One / MoH Underground / F-Zero MV / Krazy Racers / Kuru Kuru: same. v108 + v109 confirmed on hardware.
v109 DSi bench (all EXACT): Lazarus 83.1, FireRed 100.0, stress 31.7, AW2 48.9, gs2p 52.0, FE8 73.5, FE6 66.9, Mother 3 81.1 (v104: 82.8/97.4/32.3/48.5/49.6/70.0/65.4/76.1). The FE8/FE6/gs2p loss of v102-v104 was v103 (xl_site_pc per helper read), not v102. main fast-forwarded to v109.
v110 (melonDS verified, DSi pending): short ARM polling loops (backward branch <= 32 bytes, no store / counter / writeback / call / PSR write in the loop; aloop_has_work) stay in the interpreter, as the Thumb ones (tloop_has_counter), so its spin skip sees them; a block that starts inside such a loop is not translated at all (no native entry per pass); 8 words before an ARM block start are read for loops whose head lies before it (asrc_buf, src_pre). A/B: XLNOAPOLL. Quieres Ser Millonario [E] (ARM VBlank wait 08000204: ldrh r1, [r0]; cmp r1, #159; bne): melonDS 1800 frames 42.4 s -> 34.4 s, VCOUNT helper reads 7.5 M -> 989, EXACT 0654b14b. First versions: loop head before the block (the source buffer had no words before the start) and native [ldrh, cmp] + interpreted bne (each pass entered native code: slower, 82 s). melonDS release 8/8 EXACT.
v110 DSi bench (all EXACT): Lazarus 82.0, FireRed 99.7, stress 30.7, AW2 48.3, gs2p 51.8, FE8 71.2, FE6 66.1, Mother 3 81.1 (v109: 83.1/100.0/31.7/48.9/52.0/73.5/66.9/81.1; FE8 -2.3 to check with XLNOAPOLL). v110 library batch started 19:40 (195 ROMs).
v111 (Mac + melonDS verified, DSi pending; core change): spin_vblank (the VBlank-wait skip up to the flag flip) also takes the agbcc form ldrh rd, [rb]; adds rx, rm, #0; ands rx, rd; cmp rx, #0; beq/bne (5 instructions); its measured pass may leave epoch unchanged (the TST form keeps epoch + 1: relaxing it there skipped nothing more). Before: the general skip, which stops at every HBlank change (~456 per frame). A/B: SPINNOVBL2 (DSi autorun and probe env). Mac: all 412 library CRCs unchanged; 12 ROMs skip more (3 Games in 1 +34 M instructions, Rampage Puzzle Attack, Iridion 3D, Sonic Advance 1-3, Kirby AM [E], DBZ Advance Adventure), none less. Iridion 3D melonDS 1800 frames: 83.0 s -> 50.3 s (21.6 -> 35.7 fps), EXACT bc44e4e3. The first version required epoch + 1 also for this form: it skipped less (Iridion 150 s).
FE8 v110 -2.3 on the DSi: melonDS XLNOAPOLL = NONE (same time and CRC, no XL_APOLL hit): noise.
v112 (melonDS verified, DSi pending): ARM add/sub pc, pc, #imm (no S) translated as a pc-relative branch (K_B, target known; the interpreter takes the same taken-branch path). A/B: XLNODPPC. DKC3 [E] (XL_BAD5 at 03002f14, 080af4c8, ...): EXACT b02d7924, no speed change (68.8 s both): its interpreter time (22 %) is IRQ-time code: IPROF 400-700: BIOS IRQ stub 297 k instructions, 08000300 120 k, 0800b500 106 k, 369 k interpreted I/O writes. Open: DKC3 IRQ path; add pc, rX, rY (register form) still refused.
v110 batch, first 82 ROMs vs v106 (same list): mean +0.66 fps, median +0.1; gains Digimon BS1 58.9 -> 73.0 / [E] 58.8 -> 66.8, Beckham 33.9 -> 45.8 (v108/v109), Doom 48.5 -> 55.1, Dave Mirra 2 45.7 -> 51.6, GT Racers +3.0; losses Colin McRae Rally 2.0 34.5 -> 30.4, International Karate Advanced 43.9 -> 40.6. melonDS A/B XLNOAPOLL: Karate v110 faster (51.1 -> 38.7 s), Colin McRae v110 slower (37.9 -> 42.9 s, EXACT both). Colin: the refused loop is a VCOUNT wait at 02000cb0 (ldrh r8, [r10, #6]; sub r7, r0, #1; cmn r7, #1; movle r7, #0xdc; cmp r8, r7; bne); with it interpreted, IPROF 1-400 shows 4.2 M interpreted instructions at pc 0x00-0xff (BIOS zeros before the IRQ vector; 56 k without the rule) and I/O reads 663 k (56 k). Open.
v110 batch done (195 ROMs, DSi release): 192 EXACT, STOP 2 (Boktai, Tomb Raider: as v106), DIFF 1 (Double Dragon). vs v106: mean +0.35 fps, median +0.1. Losses: Medabots -5.0, Quieres Ser Millonario -4.6, Colin McRae -4.1, International Karate -3.3, PowerPuff Girls -2.6, M-Type -2.5. Data: device_logs/library/batch_v110_full.tsv.
DSi A/B on these 8 (ab_l110_*.tsv), v109 -> v110 -> v112 fps: Millonario 56.0 -> 46.9 -> 49.9, Int. Karate 48.5 -> 40.6 -> 43.9, M-Type 47.5 -> 40.9 -> 43.6, Colin McRae 35.5 -> 30.4 -> 30.1, Medabots 52.1 -> 50.2 -> 50.6; others same. v110 (ARM polling loops interpreted) is slower on the DSi, also on Millonario, its target (melonDS: 42.4 s -> 34.4 s faster): the DSi interpreter entry + spin skip per loop costs more than the native loop. melonDS does not show it.
v113: polling loops with a register compare (cmp r8, r7) stay native (Colin McRae 02000cb0: ldrh VCOUNT; sub r7, r0, #1; cmn; movle; cmp r8, r7; bne: entered once per line, ~29 passes). melonDS Colin 42.6 s -> 37.8 s, Millonario 34.4 s (same). A/B XLNOAREGC. melonDS release 8/8 EXACT.
v114: the v110 rule off by default (release #define gba_xlnoapoll 1; DEV A/B XLAPOLL turns it on). melonDS release 8/8 EXACT. DSi A/B v114/v109/v110 on 14 ROMs running.
DSi A/B on 14 ROMs (ab_l114_*.tsv; all CRCs = v109), v109 / v110 / v114 fps: Digimon Battle Spirit 1 58.8 / 73.2 / 58.8, Digimon [E] 58.9 / 73.2 / 57.1, GT Racers 35.5 / 38.4 / 35.3, Iridion 3D 18.1 / 17.9 / 27.2 (v111 VBlank-wait form: confirmed on hardware, +50 %); Millonario, Int. Karate, M-Type back to v109 with v114.
Loops: Digimon 08011224 ldrb r9, [r8]; cmp r9, #0; beq (r8 = literal: a RAM flag the IRQ handler sets: the interpreter skips to the next IRQ); Millonario 08000204, Int. Karate 0800028c, M-Type 08003e58: ldrh VCOUNT; cmp #imm; bne (I/O: the interpreter stops at each line; slower on the DSi).
v115: v110 rule only for loops that read RAM: the base register of each load is found from the code before the loop (straight-line walk over src_pre words: mov / ldr pc literal / add / sub / orr #imm; areg_value, aloop_reads_io); I/O, ROM, BIOS or unknown = native. A/B: XLNOAPOLL (all native), XLAPOLLIO (v110 rule for I/O loops too). melonDS release 8/8 EXACT. DSi v115 (14 ROMs, all CRCs same): Digimon 72.8 / 72.8, Millonario 56.1, Int. Karate 48.8, M-Type 47.5, Iridion 3D 27.3, Doom 57.8, DK King of Swing 38.9, GT Racers 35.2 (v110 gain lost: I/O loop). Open: Virtual Kasparov 37.8 (v109) -> 35.8 (v110+).
v115 DSi bench (all EXACT): Lazarus 82.6, FireRed 98.6, stress 30.7, AW2 48.8, gs2p 48.9, FE8 72.4, FE6 67.4, Mother 3 81.0. gs2p / FE8 repeats (DSi runs repeat to 0.1 fps): v109 52.0 / 73.7, v111 51.2, v115 50.5 / 72.6: real. Virtual Kasparov melonDS v109 38.2 s, v115 39.3 s, v115 SPINNOVBL2 38.4 s (same skips): cost of the v111 spin_vblank form check (Kasparov 08000932 ldrh r1, [r3]; adds; ands; cmp; beq polls IF, not DISPSTAT: 5 opcode reads per spin check before the address test).
v116 (core, Mac 413 CRCs unchanged): spin_vblank tests the DISPSTAT address right after the LDRH decode (no more opcode reads for other loops); the v111 form tests its cheap halfwords first. melonDS Kasparov 37.9 s; release 8/8 EXACT. DSi bench (all EXACT): Lazarus 82.8, FireRed 100.4, stress 31.0, AW2 49.0, gs2p 52.1, FE8 73.1, FE6 67.3, Mother 3 81.1 (= v109).
main fast-forwarded to v116 (8d9a5ed). DSi 14-ROM list v109 -> v116: Digimon 58.8 -> 72.9 (x2), Iridion 3D 18.1 -> 27.5, Virtual Kasparov 37.8 -> 39.9, DK King of Swing 37.0 -> 38.8, Int. Karate 48.5 -> 47.1, PowerPuff Him And Seek 59.7 -> 58.4, rest +-0.5; all CRCs = v109.
Open (correctness): Daredevil [E] (DSi 9.4 fps, 99 % interpreter): at frame 3 its VBlank handler (system mode, 08026348) indexes a ROM jump table (083fbac0) with script byte 0xC0, reads 0 and does bx r2 = 0: our HLE BIOS has zeros at 0x00-0x17, so it slides into the IRQ stub at 0x128 and the game runs on in IRQ mode with IRQs off (IRQSTATE cpsr=a0000092 at frame 600; the translator never runs). On hardware address 0 is the BIOS reset vector. Probably an earlier emulation difference (the script byte); not found yet.
v111 confirmed on the DSi (8 ROMs that gain v111 skips on the Mac, ab_l111_*.tsv; same CRCs): v109 -> v116 fps: 3 Games in 1 14.0 -> 51.2, Sonic Advance 1 34.5 -> 66.8, Sonic Advance 2 34.3 -> 65.8, Sonic Advance 2 [E] 34.4 -> 66.1, Iridion 3D 18.1 -> 27.5; v110 batch -> v116: Sonic Advance 3 35.7 -> 51.9, DBZ Advance Adventure 30.2 -> 36.5, Kirby Amazing Mirror 32.8 -> 41.5.
Open: Xploder Advance [E] (cheat device, 128 KB ROM): reads past the ROM end (open bus) in a strlen loop; native code refuses them: 2.85 M zero-instruction native entries in 600 frames (melonDS end_n0). Fix needs native open-bus ROM reads.
v117 (melonDS verified, DSi pending): VCOUNT loads (0x04000006, 8/16-bit) get a short path at the start of odsi_xl_io: gba_xl_vc (5 registers saved, not 13; no generic decode) with xl_io_do's exact checks and result (pending cycles from the miss exit, event due -> no, non-event line ends passed, 16-cycle margins; io_mask, io_reads, bus_site, data cost, prefetch credit). A/B: XLNOVCF. Rampage Puzzle Attack (64 % of melonDS samples in the helper; 4,150 VCOUNT reads per frame): melonDS 1200 frames 16.3 s -> 10.9 s, EXACT 472ede71; 2.58 M of 2.70 M VCOUNT reads served by the short path.
v117 DSi (release, 12 VCOUNT-heavy ROMs, ab_l117_*.tsv; same CRCs as v116), v116 -> v117 fps: Quieres Ser Millonario 55.8 -> 68.9, International Karate 48.8 -> 63.3, M-Type 47.5 -> 58.9, Rampage Puzzle Attack 65.9 -> 70.0, Doom 58.0 -> 61.5, Spiderman Mysterio 44.0 -> 46.2, Motoracer 23.3 -> 25.6, Jurassic Park 3 38.4 -> 39.1, Colin McRae 35.9 -> 36.3; Medabots 52.0 -> 50.9, Monsters Inc 49.8 -> 49.0, Xploder 8.0. DSi bench v117 (all EXACT): 82.3 / 100.1 / 30.9 / 48.3 / 50.5 / 71.9 / 67.2 / 81.0 (gs2p -1.6, FE8 -1.2 vs v116: the 4-instruction VCOUNT test at the start of odsi_xl_io runs for every helper call).
v118 (melonDS verified): the VCOUNT path is emitted inline in the KEYINPUT routine (kio, in front of odsi_xl_io): ARM code with xl_io_do's checks (instruction form, pending cycles from the miss exit, event due, line wraps, 16-cycle margins), r1 = g + 4096 for the timing fields; prefetch state live -> generic. The v117 prefix in odsi_xl_io and gba_xl_vc removed. A/B: XLNOVCF. melonDS SI Kids Baseball 1200 frames: v116 42.5 s, v117 25.8 s, v118 21.6 s (EXACT e1d3d690).
v118 DSi (12-ROM list, same CRCs), v116 -> v117 -> v118 fps: Millonario 55.8 / 68.9 / 73.1, Int. Karate 48.8 / 63.3 / 68.6, M-Type 47.5 / 58.9 / 62.7, Doom 58.0 / 61.5 / 62.6, Motoracer 23.3 / 25.6 / 26.5, Rampage 65.9 / 70.0 / 69.6, Monsters Inc 49.8 / 49.0 / 50.3. Bench v118: 82.3 / 100.1 / 30.0 / 48.5 / 52.0 / 71.5 / 66.0 / 81.1.
v119: kio address tests first (sub r0, r11, #0x04000000; cmp #6; cmp #0x130), then the budget test per path. Bench 82.5 / 100.0 / 30.8 / 48.5 / 51.8 / 71.4 / 64.4 / 81.0. FE6 / FE8 repeat: v116 67.3 / 73.0, v119 with the VCOUNT path compiled out 68.0 / 73.5, v119 66.0 / 71.1: the 80-word VCOUNT block inside the kio routine costs FE ~2 fps although FE never takes it (it moves the fixed routines after it: layout).
v120: the VCOUNT block is emitted after the fixed routines (kio keeps only cmp #6 / beq). melonDS SI Kids Baseball 20.5 s EXACT, release 8/8 EXACT. DSi bench + 12-ROM list running.
v120 DSi: bench (all EXACT) 82.8 / 99.9 / 30.7 / 48.7 / 52.0 / 71.2 / 65.8 / 81.2; 12-ROM list (same CRCs) v116 -> v120: Millonario 55.8 -> 73.8, Int. Karate 48.8 -> 69.6, M-Type 47.5 -> 63.6, Doom 58.0 -> 62.9, Motoracer 23.3 -> 26.6, Spiderman 44.0 -> 46.8, Rampage 65.9 -> 68.5, Monsters Inc 49.8 -> 51.1, others same. FE8 / FE6 stay ~2 fps under v116: FE8 calls the I/O helper ~290 times per frame (melonDS), so the 2 added instructions cannot cost it; FE6 measured 67.3 / 67.2 / 66.0 / 64.4 / 66.0 / 65.8 on builds without a change in its path: binary layout. main fast-forwarded to v120.
v120 library batch (195 ROMs, batch_v120_full.tsv): 192 EXACT, STOP 2 (Boktai, Tomb Raider), DIFF 1 (Double Dragon): CRCs = v110 for all 195. Mean +2.24 fps vs v110. Gains: 3 Games in 1 14.0 -> 51.1, Rampage 25.6 -> 68.6, Sonic Advance 1/2 ~34.5 -> ~66, Millonario 46.8 -> 73.8, Int. Karate 40.6 -> 69.3, M-Type 40.9 -> 63.6, SI Kids Baseball 39.4 -> 56.1, Sonic Advance 3 35.7 -> 51.7, Doom 2 39.3 -> 49.9, Iridion 3D 17.9 -> 27.2. Loss: GT Racers 38.3 -> 35.3 (open). COMPATIBILITY.md regenerated: full speed 97 -> 103, full speed with slow scenes 125 -> 130, slow 121 -> 111.
melonDS survey (v120_dev, 20 slowest ROMs, 900 frames): NFS Most Wanted / Carbon 67 % interpreter: IWRAM memcpy ldmia/stmia into VRAM missed (2.0 M zero-instruction entries); Madden 2002: IWRAM bytecode dispatch orr pc, r3, #0x03000000 untranslatable (1.25 M no-block entries); Corvette add pc, pc, r11, lsl #2; DKC3 add pc, r0, r2; Block Party 030000b4 strge pc (open); Denki Blocks: EEPROM DMA bit reads per frame (open).
v121: (1) range accesses (LDM/STM/PUSH/POP) to palette, VRAM, OAM: a helper in the arena, reached from the range stubs by a literal (ldrls pc, [pc]). First version inline in the stubs overflowed ITCM (DEV: 124 bytes free) and the main-RAM stub fallback crashed (prefetch abort at 0; open: that fallback is broken). (2) AND/EOR/SUB/RSB/ADD/ORR/BIC pc, Rn, #imm / Rm{,shift #n} (no S): as MOV pc, Rm (K_ABX). melonDS 900 frames, same CRCs: NFS Most Wanted 61.8 -> 13.3 s, Madden 2002 24.4 -> 11.6 s, Corvette 21.7 -> 15.6 s, DKC3 / Block Party unchanged; release 8/8 EXACT. DSi list + bench running.
v121 DSi (release, same CRCs as v120): NFS Most Wanted [E] 14.3 -> 31.5, NFS Carbon [E] 20.0 -> 44.9, Madden 2002 14.5 -> 23.8, GT Racers 35.3 -> 58.1 (the v120 batch loss is gone), Corvette 20.8 -> 23.5, Block Party / DKC3 unchanged. Bench (CRCs = v120): Lazarus 82.3, stress 31.1, AW2 48.4, gs2p 52.6, FE8 72.0, FE6 67.2, Mother 3 81.1. main fast-forwarded to v121.
v122: arena_reset restored e_cap (1100 words per block) before the v120 VCOUNT block and the v121 video helpers: with the stubs in the arena (ITCM-full fallback, XLSTUBMAIN) E() stopped there and left truncated code (melonDS: prefetch abort at 0 from v120 on; v118 fine). e_cap now goes back after all fixed code. melonDS XLSTUBMAIN Block Party EXACT, release 8/8 EXACT.
v122 DSi core bench (all EXACT): Lazarus 82.2, FireRed 100.0, stress 31.5. main fast-forwarded to v122.
Ultrareview (cloud) of the whole project, split into 4 PRs against an empty base (review-p1..p4, PRs #5-#8; #4 whole project was too large). #5 translator: 5 real findings, 3 nits. #6 core: 7 real findings, 3 nits. All real ones fixed in v123 (nits deferred: duplicate MPU/alloc/m4a/timer/MSR code, dead stub_time code).
v123: see the commit (18c7ed1). Mac library (413 ROMs, 1800 frames): 48 CRCs change, all from the halt fix (with it off all 48 return to gba_triage_v111b); new reference gba_triage_v123.tsv. melonDS: Justice League Chronicles 16.2 -> 13.8 s (BIOS/unmapped loads native, CRC same); release 8/8 EXACT. DSi: the 48 ROMs + bench running.
v123 DSi: the 48 ROMs with new CRCs (ab_l123_v123.tsv) 48/48 EXACT vs gba_triage_v123.tsv. Bench (all EXACT): Lazarus 82.0, FireRed 100.0, stress 30.8, AW2 48.7, gs2p 52.4, FE8 72.2, FE6 67.7, Mother 3 81.0 (= v122 within run noise). main fast-forwarded to v123.
Speed method change (2026-12-07): library median 34.5 (v106) -> 37.0 fps (v120), 15/195 at >= 60 fps; slow ROMs (v123 batch): native 50 %, interpreter 15-27 %, dispatch 12 %: no single hotspot, so the per-feature A/B path gives ~2 % steps. Next: a library-wide CPU profile (batch writes the full PC histograms per ROM to logs/batchpcs.txt; src/tools/profagg.py maps them to symbols and categories over all slow ROMs), then structural changes to the 2-3 largest costs, measured by the library median.
Library CPU profile (v124p release = v123 + batchpcs logging; DSi, 59 ROMs: every third of the 177 slow v120 ROMs; 59/59 EXACT vs gba_triage_v123; data prof_v124p.tsv / prof_v124p_pcs.txt; profagg.py). Avg over the 57 ROMs < 59.5 fps, PC category: translated code 22.4 %, interpreter 15.7, other C 11.8 (spin_check 3.4, gba_run 2.6, bios_irq_hle 2.1, swiIntrWait 1.2), events/timing/DMA 10.3 (gba_tick 3.5, event_dist_full 2.0, gba_event_dist 1.6, gba_sync 1.2), I/O + slow memory C 10.0 (gba_xl_io 3.1, io_write16 1.9, gba_read16 1.3, gba_write16 1.1), dispatcher 9.9 (xlate_enter 5.9, get_block 3.4), ITCM memory stubs 9.0, video 3.3, sound 2.1, translate 1.9. Result: the translated code is not the main cost; the C around it is ~2/3 of the time. Ceiling if all that went away: ~3x. Interpreter-heavy ROMs: Xploder 51 %, Tang Tang 51, MK Deadly Alliance 43, MMZ3 42, CT Special Forces 40, 3 Games in 1 38, Block Party 37, Iridion 3D 33, MMZ2 29, JL Chronicles 27. I/O-heavy: Froggers 28, JL Chronicles 27, Denki 25, Rayman 10th 22, Van Helsing 22, Contra 20, ISS 20. Dispatch-heavy: Monster House 22, DKC2 19, Jimmy Neutron 17, Crash Fusion 16.
v124: dispatcher returns (DEV GBA_JITA_RUNK: run exits by kind, top exit pcs). melonDS 900 frames: DKC2 1.31 M of 1.36 M runs and Monster House 849 k of 958 k left with no slot: sequential block ends (M3 fall exit, exit_to: never linked; Monster House's IWRAM ARM mixer: conditional BL per sample) and Thumb RAM blocks (no linked entry). (1) Sequential exits link past the target's due check (linked entry + LENT_SEQ = 6 words, same in the Thumb ROM, Thumb RAM and ARM forms; the entry clears xl_seq), A/B XLNOSEQLINK. (2) Thumb RAM blocks get a linked entry: due check, then per source page rdirty + generation (flag-free: clz; the guest flags live in the host CPSR across Thumb links), xl_lo / xl_hi; A/B XLNOTRLINK. melonDS: Monster House runs 958 k -> 196 k, 19.5 -> 14.0 s, DKC2 faster; CRCs same. Release 8/8 EXACT.
v124 DSi (release, 59-ROM profile list, prof_v124.tsv; 59/59 EXACT vs gba_triage_v123): median 36.9 -> 38.9 fps, mean +0.76. Gains: DKC2 39.0 -> 48.9, Monster House 37.6 -> 44.5, Crash Fusion 36.2 -> 41.5, Batman Begins 48.7 -> 53.4, Spiderman 3 39.4 -> 43.7, NFSU2 70.9 -> 75.2. Losses: Tony Hawk 3 35.5 -> 29.5, JL Chronicles 22.1 -> 19.6. Bench (all EXACT) slower: Lazarus 81.2, FireRed 97.8, stress 28.9, AW2 47.6, gs2p 54.5 (+2.1), FE8 70.7, FE6 65.9, Mother 3 81.1. melonDS THPS3: sequential links faster (15.7 -> 14.0 s): the DSi loss is a hardware effect (caches?), not instruction count. Not on main. DSi A/B of release variants (v125s: no sequential links, v125t: no Thumb RAM links, v125n: neither) running.
v125 (core): spin skip: a pass after I/O reads with other registers (a VCOUNT poll at a new line) takes a new snapshot at once (was: the old one kept up to 8 passes, each an interpreted pass with an I/O break; per line in a VCOUNT wait). A/B SPINIO8 (DSi autorun and gbaprobe env). Found with the library profile + IPROF: MK Deadly Alliance (EWRAM 020002e0 ldrh VCOUNT; cmp #160; bne) and Tang Tang (0802296a: cmp #159; bhi / bls): ~4.2 k interpreter breaks per frame. Mac library 412/412 CRCs = v123. melonDS (v125 DEV, 900 frames, same CRCs): Tang Tang 23.1 -> 11.2 s, MK DA 25.3 -> 15.3 s. Release 8/8 EXACT.

v125 link A/B and v126 (DSi, 9 ROMs, all CRCs equal; ab_l125_*.tsv). Variant builds now use `make XDEF="-DODSI_RNOSEQ -DODSI_RNOTR"` (the first v125s/t/n were one binary = sequential off).
| ROM | v125 | seq off | Thumb RAM off | both off | v126 |
|---|---|---|---|---|---|
| THPS3 | 29.8 | 35.1 | 29.4 | 35.3 | 35.4 |
| DKC2 | 49.7 | 39.0 | 49.5 | 39.3 | 50.0 |
| Monster House | 44.5 | 41.5 | 40.2 | 37.6 | 44.3 |
| NFSU2 | 75.3 | 71.3 | 75.5 | 70.9 | 74.2 |
| AW2 | 46.8 | 44.1 | 47.0 | 46.4 | 46.3 |
| Lazarus | 100.8 | 101.1 | 101.2 | 101.0 | 102.7 |
Cause: NWRAM tier promotion counts only dispatcher entries; linked successors stayed in main RAM. v126: a tier block's exit links only to a tier target (or one that cannot move).

v126 DSi (bench_v126.txt, prof_v126.tsv). 59-ROM list: 59/59 EXACT, median 36.9 (v123) -> 40.9, mean +1.98. Top: Tang Tang 33.1 -> 55.1, MK DA 27.8 -> 43.7, DKC2 39.0 -> 50.0, Monster House 37.6 -> 44.3, Spiderman 3 +5.9, Crash Fusion +4.7, Block Party +3.9. Worst: DBZ Taiketsu -0.7, Colin McRae -0.6.
Bench vs v123 (all EXACT): Lazarus 82.0 -> 83.7, FireRed 100.0 -> 102.2, stress 30.8 -> 29.2, AW2 48.7 -> 47.2, gs2p 52.4 -> 55.1, FE8 72.2 -> 69.8, FE6 67.7 -> 67.9, Mother 3 81.0 -> 81.9. stress/AW2/FE8 lower: A/B pending (v123, v126s, v126t, v126).
Bench A/B AW2 / FE8 (DSi, all EXACT; deterministic: v123 gives 48.7 / 72.2 twice): v123 48.7/72.2, v124p (v123 + batchpcs logging only) 47.7/70.4, v126 47.1/69.8, v126 without logging (XDEF ODSI_NOPCS) 47.7/70.3, v126 seq off 47.3/69.1, v126 Thumb RAM off 47.3/70.7. Two causes: (1) main-RAM layout (logging code shifts C by 280 B, data by 480 B: ~1 fps); (2) v126 tier moves 1129-1147 vs 306-402 in v123, tier full, 1 reset (translate 2.9 -> 4.7 % in FE8). Variants v127a (deferral only for sequential links), v127b (no tier reset: moves stop when full), v127c (both): A/B pending.
v127 tier A/B (DSi). Bench AW2/FE8: v127a 48.1/71.5 (moves 288/356, 0 resets), v127b 48.0/72.0 (717/733, tier full, no reset), v127c 48.0/71.5. 9 ROMs (fps): THPS3 v126 35.4, a 29.9, b 30.8, c 30.3 -> THPS3 needs deferral for all links and the reset. Next: v127d/e = v126 policy with TIER_HITS 128/256.
v127d/e (TIER_HITS 128/256, v126 deferral): bench AW2/FE8/Lazarus d 48.0/71.3/84.3, e 47.9/71.0/84.0; THPS3 30.3/30.2 (lost again). Hit counts only from the dispatcher are the root problem.
v128: tier moves also from PC samples (sampler ring of arena pcs -> amap bucket -> block, +16 hits per sample, in get_block). melonDS pre-check 8/8 EXACT. DSi A/B v128 (with v126 deferral) / v128n (without): pending.
v128 DSi A/B. Bench AW2/FE8/Lazarus: v128 48.0/71.6/84.5 (moves 1295/1223, 1 reset), v128n (no v126 deferral) 49.4/73.3/85.9 (397/431, 0 resets). 9 ROMs v128 / v128n: THPS3 36.1/29.9, Colin 37.2/37.6, DKC2 50.5/50.3, Monster House 44.6/45.5, NFSU2 74.8/75.1, Lazarus 104.6/102.9, AW2 47.7/47.6, FE8 60.8/60.9; all CRCs equal. THPS3 release profile v128n: run_arm 16.1 % (v128: 5.8 %), interp phase 26 % (15.7 %). DEV + XLTIER runs (1800 frames) do not show it: 28.5 vs 27.9 fps, interp 123 vs 117 of 11.4k samples. THPS3 is bimodal (~30 or ~36) across builds: open.

v128 DSi (bench_v128.txt, prof_v128.tsv). 59-ROM list: 59/59 EXACT, median 36.9 (v123) / 40.9 (v126) / 41.4 (v128), mean +2.46 vs v123. Worst: Eragon 56.6 -> 55.0, MMZ4 57.5 -> 57.1.
Bench vs v123 (all EXACT): Lazarus 82.0 -> 84.8, FireRed 100.0 -> 101.8, stress 30.8 -> 32.6, AW2 48.7 -> 48.2, gs2p 52.4 -> 55.1, FE8 72.2 -> 71.4, FE6 67.7 -> 69.8, Mother 3 81.0 -> 86.8. AW2/FE8 within the main-RAM layout effect (v124p, logging only: -1.0/-1.8). main = v128.

Interpreter causes (DSi DEV v128 + release switches XLM4A XLTIER XLMRS XLRAMCHAIN, 1800 frames). Note: DEV defaults refuse MRS and short RAM Thumb blocks; use the release switches.
- Block Party: IWRAM mixer threaded dispatch, `strge pc, [r1, #-76]` at 030000b4 refused (bad 5): 556k refusals. -> v129.
- Xploder (128 KB ROM): strlen over ROM past the end (open bus 0x0806xxxx): 22.9M chain ends at a miss (n0). Fix needs open-bus pages for small ROMs (rom_size used in many core paths): deferred.
- MMBN2: Nintendo nested IRQ handler (mrs spsr; msr cpsr_fc to SYS and back; bx lr to BIOS 0x138): 375k region ends, 1.49M outer-loop passes (830 per frame). IRQ path = next structural target.
- JL Chronicles: miss pcs 080883bd/c9 (330k misses), interp 27 %.
v129: STR/STRB pc translated (stores pc + 12). melonDS DEV XLVERIFY Block Party 900 frames: 0 mismatches, CRC = NONE. Pre-check 8/8 EXACT. DSi 10 ROMs (all CRCs equal): Block Party 21.8 -> 24.3; others -0.6..+0.1 except FE8 60.8 -> 59.3 (code layout: run_arm/io_write16/gba_xl_io moved +20 B in NWRAM).
v130: GBA_NW functions aligned to 32 B (I-cache lines). A/B pending.
v130 A/B (DSi, all EXACT). AW2/FE8/Lazarus: v129 47.5/69.0/84.3, v130 47.8/71.4/85.4, v130s (seq-link off) 48.1/71.4/84.9. Alignment removes the NWRAM layout loss.
v130 DSi (bench_v130.txt, prof_v130.tsv). 59-ROM list: 59/59 EXACT, CRCs = v128, median 41.4 (v128) -> 42.3, mean +0.34 vs v128. Top: DBZ Taiketsu [E] 34.3 -> 48.0, DBZ Taiketsu 32.0 -> 37.6, JP3 +2.5, Block Party +2.2. Worst: Colin McRae -1.2, MMZ3 -1.1.
Bench vs v128 (all EXACT): Lazarus 84.8 -> 85.0, FireRed 101.8 -> 102.3, stress 32.6 -> 33.4, AW2 48.2 -> 47.9, gs2p 55.1 -> 55.2, FE8 71.4 -> 70.8, FE6 69.8 -> 70.2, Mother 3 86.8 -> 86.9. main = v130.
v131: Thumb loop rule: `ldr rX, [rX, #imm]` (pointer chase) with no other set of rX in the loop = progress, run natively (A/B: XDEF ODSI_RNOCHASE). Cause found with DSi DEV IPROF on MMZ3 (release switches): 13.3 M interpreted insns in 1200 frames at 080e9ad0 / 080e9aee (list walks: ldrh; cmp; beq; ldr r2, [r2]; cmp r2, #0; bne), left to the interpreter as "polling loops". melonDS pre-check 8/8 EXACT. DSi MMZ3 1800 frames (batch keys): v130 52.1, v131 91.2 fps, CRC 806af15a both. Full bench + 59-ROM list: pending.
v131 DSi (bench_v131.txt, prof_v131.tsv). 59-ROM list: 59/59 EXACT, CRCs = v130. vs v130: mean +0.86, 9 up, 7 down (all <= 1.5: layout), 43 same; median 42.3 -> 41.7 (ROMs near the median moved by < 1.5). MMZ3 52.0 -> 91.9, MMZ2 45.0 -> 58.6. vs v123: median 36.9 -> 41.7, mean +3.65. Bench vs v130 (all EXACT): Lazarus 85.0 -> 84.4, FireRed 102.3 = , stress 33.4 -> 32.6, AW2 47.9 -> 48.0, gs2p 55.2 =, FE8 70.8 -> 70.9, FE6 70.2 =, Mother 3 86.9 =. main = v131.
S1 upper bound, v131L (XDEF ODSI_RLOOPALL: every short backward loop native, no polling-loop exception; DSi 59-ROM list, all CRCs = v131): median 41.7 -> 38.3, mean -4.36, 25 ROMs down (Candy Land 50.4 -> 4.0, Iridion 27.8 -> 4.4, MMZ3 91.9 -> 58.7, Tang Tang -16.6, MMZ4 -15.7, MK DA -15.5), 1 up (MMBN2 21.0 -> 23.5). The spin skip of polling loops is worth far more than native loops; the static loop rule is right in nearly all cases. Adaptive loop rule: low ceiling (MMBN2-like cases); not the next step.
Per-ROM dispatcher shares (v131, PROFSYM): slow ROMs show bios_irq_hle 4-8.5 % + gba_run 3-5 % + xlate_enter 5-10 % together (JP3, Jimmy Neutron, Advance GTA, ISS, Van Helsing, MMBN2, Yu-Gi-Oh DDM, Contra): the IRQ path. v132: release counters for IRQs and outer-loop passes per frame (batchpcs.txt GBA_RATES; profagg PROFSYM prints them).
v133: bios_irq_hle in ITCM (release, ARM, -Os; A/B XDEF ODSI_RIRQNW). DSi 10 IRQ-heavy ROMs (ab_irq.txt), v132 -> v133 (all CRCs equal): Jimmy Neutron 33.6 -> 34.7, MMBN2 20.6 -> 22.0, FE8 58.4 -> 60.3, others +0.3..+1.0, AW2 -0.2.
DEV IRQ path counters (DSi, Jimmy Neutron, 1800 frames): per IRQ 3.9 outer passes, 2.8 HLE calls, 7 BIOS steps; HLE event syncs < 0.1 % of HLE time; the interpreter never runs the BIOS stub. Release samples (v133): bios_irq_hle still 5.6 % in ITCM: -Os did not inline its helpers, so each step called cold code in main RAM (rot_read32, pipe_guard, set_cpsr) and NWRAM (rd32, wr32).
v134: bios_irq_hle stack pushes/pops and the vector read go straight to IWRAM when the stack is in IWRAM (same writes, marks, counts; other regions: old path); set_cpsr inline. v135: gba_set_mode to ITCM (2 calls per IRQ), gba_obs_dist to NWRAM (library samples: mean 0.04 %). Pre-check 8/8 EXACT for both.
DSi 10 IRQ-heavy ROMs (all CRCs equal), v132 / v134 / v135: Jimmy Neutron 33.6 / 35.9 / 37.8, JP3 41.4 / 44.4 / 45.5, Advance GTA 38.0 / 40.6 / 41.2, Van Helsing 24.1 / 25.0 / 25.4, Contra 29.2 / 30.3 / 30.8, ISS 20.5 / 21.9 / 22.7, MMBN2 20.6 / 22.8 / 22.7, FE8 58.4 / 61.3 / 64.2, AW2 47.6 / 48.6 / 48.5, Lazarus 104.4 / 104.8 / 105.0.
v135 DSi (bench_v135.txt, prof_v135_pcs.txt, ab_lib_v135.tsv). 59-ROM list: 59/59 CRCs = v132, median 42.1 -> 43.3, mean 41.45 -> 42.41, 21 up >= 1 fps, 2 down (DBZ Taiketsu [E] -1.6, Sword of Mana -1.0); avg >= 60: 3 -> 4. Top: Prehistorik Man 56.0 -> 62.9, Jimmy Neutron 33.4 -> 38.0, Supercampeones 54.4 -> 58.7, Colin McRae 2.0 35.6 -> 39.5, Yu-Gi-Oh DDM 32.5 -> 35.9, Advance GTA 38.0 -> 41.4.
Bench vs v131 (all EXACT): Lazarus 84.4 -> 85.3, FireRed 102.3 -> 102.2, stress 32.6 -> 32.2 (flash phase 7.5 -> 7.2: past builds 6.2-8.0, layout noise; hbl-irq 29.9 -> 32.7), AW2 48.0 -> 48.6, gs2p 55.2 -> 55.0, FE8 70.9 -> 74.8, FE6 70.2 -> 71.7, Mother 3 86.9 -> 86.8. main = v135.
DEV pass trace (Jimmy Neutron, frame 1200): the game waits in SWI IntrWait (08030106, Thumb, not translated). Per HBlank IRQ 4 outer passes: 0x18 (woken from halt: budget 1, one BIOS step), 0x128 (stub entry, native handler 03000cd0, leaves at 0x138 with brk), 0x138 (stub exit), 08030106 (interpreted SWI, HLE IntrWait, halt).
v136 (rejected): (A) after a halt wake, budget 1 only when the halt tick reached the frame limit (else full budget: one pass fewer per IRQ); (B) IntrWait HLE out of gba_hle_swi (NWRAM). Mac library 412/412 CRCs = v125, pre-check 8/8 EXACT. DSi 10 IRQ ROMs vs v135: Jimmy Neutron 37.8 = 37.8, FE8 64.2 -> 61.9, JP3 45.5 -> 44.6, others +-0.6. The pass count is not the IRQ cost. Reverted.
DEV per-pass time (v135 DEV, Jimmy Neutron 1300 frames, ticks per IRQ): pass 0x18 896, pass 0x138 450, Thumb ROM pass (SWI IntrWait + halt tick + IRQ entry) 1360, pass 0x128 (handler, game work) 4775.
v137: spin_vcount: exact skip for Thumb VCOUNT polling loops (ldrh rd,[VCOUNT]; cmp rd,#k; b<cond> back): whole passes up to the first line that ends the loop or one pass before the next event (same rule as spin_vblank; a VCOUNT read may not count an epoch). A/B: DSi autorun SPINNOVCNT, probe env NOVCNTSKIP. Found with the library profile (spin_check 10-16 % in 5 slow ROMs) + Mac SPINCK (Tang Tang 08022972: 579 checks per frame). Mac library 412/412 CRCs = v125 (VCNT_SKIPS: MK DA 23.6 M, Block Party 22.7 M, Tang Tang 18.2 M passes). Pre-check 8/8 EXACT.
v137 inlined into spin_check (5.6 -> 7.4 KB NWRAM) cost 1-2 fps in other spin users (Candy Land -2.1, FE8 -1.8); v137b: spin_vcount noinline (spin_check 5.7 KB). DSi 10 ROMs (ab_spin.txt, all CRCs equal), v135 / v137 / v137b: MK Deadly Alliance 44.2 / 56.5 / 56.3, Tang Tang 54.9 / 70.1 / 69.4, Block Party 26.0 / 25.7 / 25.8, Candy Land 51.6 / 49.5 / 50.6, Iridion 3D 30.1 / 28.7 / 29.3, Driver 2 38.0 / 38.2 / 38.1, NFSU2 74.9 / 75.0 / 75.2, Jimmy Neutron 37.9 / 37.6 / 37.8, FE8 65.1 / 63.3 / 64.8, Lazarus 105.3 / 104.9 / 105.0.
v137b DSi (bench_v137b.txt, prof_v137b_pcs.txt, ab_lib_v137b.tsv). 59-ROM list: 59/59 CRCs = v135, median 43.3 -> 43.5, mean 42.41 -> 42.77, avg >= 60: 4 -> 5. Top: Tang Tang 54.9 -> 69.4, MK DA 43.8 -> 57.4. Worst: Prehistorik Man 62.9 -> 60.2, Yu-Gi-Oh DDM -1.7, Batman Begins -1.7 (layout). Bench vs v135 (all EXACT): Lazarus 85.3 -> 84.7, FireRed 102.2 -> 101.7, stress 32.2 -> 32.7, AW2 48.6 -> 48.8, gs2p 55.0 -> 54.0, FE8 74.8 -> 74.5, FE6 71.7 =, Mother 3 86.8 -> 86.5. main = v137b.
v138 (rejected): spin_check decodes the special forms only after a Thumb LDRH; spin_timer and spin_vblank noinline in NWRAM. Pre-check 8/8 EXACT, Mac 412/412. DSi 12 ROMs vs v137b: Candy Land 50.6 -> 47.2, Tang Tang 69.4 -> 67.1, MK DA 56.3 -> 55.5, Block Party -1.0, Iridion -1.0, Yu-Gi-Oh DDM 34.2 -> 37.8, Beckham +1.3, JL Chronicles +1.1. Out-of-line special forms cost more in the spin-heavy ROMs (call + cold NWRAM line). Reverted.
v139: spin_vblank + spin_vcount (DISPSTAT / VCOUNT waits): (A) clean-pass rule: a pass that an event came into is a valid measure when it took the same instructions and cycles as the last clean pass of this loop and no IRQ is pending (first try without the IRQ test: Iridion CRC DIFF: loop_sync at the loop branch can raise an IRQ before the check); (B) skip up to the event (was: one real pass left before it). A/B: DSi autorun SPINNOCLEAN, probe env NOSPINCLEAN. Found with DEV IPROFPC (new: after-break instructions by pc; melonDS, deterministic counts): Iridion 89 % of after-break instructions in the DISPSTAT waits 08004e9c / 0800506c; probe SVB counters: per event 3-4 real passes. Mac (frames 900-1500) spin checks: Iridion 611 k -> 408 k, Candy Land 399 k -> 266 k, Block Party 741 k -> 649 k. Tried and dropped: the same rule in the general path (no change). Mac library 412/412 CRCs = v125, pre-check 8/8 EXACT.
v139 DSi 12 ROMs (ab_spin2.txt, all CRCs equal) vs v137b: Tang Tang 69.4 -> 85.2, Candy Land 50.7 -> 60.2, Iridion 3D 29.3 -> 32.2, MK DA 57.4 -> 58.5, Block Party 25.9 -> 26.8, Yu-Gi-Oh DDM 34.2 -> 34.4, SMA2 =, Beckham 57.0 -> 55.8, Monster House -0.5, JL Chronicles 21.9 -> 21.1, FE8 64.8 -> 64.3, Lazarus 105.0 -> 105.1.
v139 DSi (bench_v139.txt, prof_v139_pcs.txt, ab_lib_v139.tsv). 59-ROM list: 59/59 CRCs = v137b, mean 42.77 -> 43.13, median 43.5 -> 43.2 (ROMs near the median moved < 1.5), avg >= 60: 5 -> 6. Top: Tang Tang 69.4 -> 85.2, Candy Land 50.7 -> 62.2, Iridion 3D 29.3 -> 32.4. Worst: CT Special Forces -1.8, Van Helsing -1.4 (layout). Bench vs v137b (all EXACT): Lazarus 84.7 -> 84.9, FireRed 101.7 -> 101.6, stress 32.7 -> 33.3, AW2 48.8 -> 48.9, gs2p 54.0 =, FE8 74.5 -> 73.7, FE6 71.7 -> 73.7, Mother 3 86.5 =. main = v139.
JL Chronicles cause (DSi DEV IPROF v139, frames 1200-1800, release switches): 12.2 M interpreted instructions after taken branches to 080883bc (a list walk that runs past its list into the save region and on: r2 = 0x0EEA1FA4, each read 0xFFFFFFFF, next = r2 + 3). Native misses: ld4 at 0x10000000+ 2.37 M (unmapped, refused), ld4 at 0x0E 377 k (budget margin); C helper hits 13.7 M.
v140: xl_io_do serves loads above 0x0FFFFFFF (open bus, as 0x00/0x01; timing index r & 15 as t_data; save-region margin check; unaligned 32-bit loads rotated as rot_read32). A/B DEV XLNOHIGH. melonDS pre-check 8/8 EXACT. DSi JLC 1800 frames: v139 21.0, v140 21.4 fps, crc 803c1971 (= Mac) both. The rest of its cost: 13.7 M C helper calls (a stub path for 32-bit save / open-bus loads: one ROM, not now).
v141 (rejected): ARM block exits store only the mapped registers the block writes (rec_defs; A/B XLNODIRTY). Pre-check 8/8 EXACT, XLVERIFY Monomyth/Lazarus EXACT. DSi 10 ARM-heavy ROMs (ab_arm.txt) vs v139: 1942 +0.1, 1943 +0.1, Block Party +0.8, Star Wars +0.4, Mario Golf +1.0, Doom 2 -0.7, Wario Ware -1.1, FE8 -1.8: noise. The stores to g are not the cost. Reverted.
CT Special Forces cause (DSi DEV IPROFPC v139, frames 1200-1800): 4.68 M interpreted instructions in IWRAM 03000900-030009ff (sound mixer: 4-channel ARM loop, ROM samples ldrsb, mul/mla). DEV XL_WHY: keys 03000978 / 03000988 bad=9 after 14 retranslations: the game rewrites `mov lr, #volume` (03000990) in the loop on each call (Mac IWRAM dumps: only that word's immediate changes). Unbound's mixer patches its loop too (xv_miss comment).
v142: patched immediates. xv_miss: when the only changed words of an ARM RAM block are data-processing immediates (S = 0, no pc; bits 0-11 only), their word mask is kept per key (16-entry side table) and the block is translated again: those instructions load the GBA word at run time and rebuild imm8 ror 2*rot (emit_dp_vimm); the source copy has those 12 bits cleared and get_block compares masked (vimm_cmp, flag: ablock pflive bit 1; ablock_t stays 32 B). A/B DEV XLNOVIMM. melonDS pre-check 9/9 EXACT (+ ctsf 900 = Mac 9f80b5b9). DSi CT Special Forces 1800 frames: v139 54.3, v142 85.0 fps (p10 38.9 -> 65.4, full60 31 % -> 93 %), crc b6e29b98 = Mac.
v142 bench: FE6 -1 fps (repeats: v139 72.0-73.8, v142 71.3-72.5). Not v142's code: FE6 never marks a block (DEV XL_VIMM: 0 lines); v140 alone is also -1.0 (v139 72.8 vs v140 71.8, 3 pairs). Cause: the .nwram load copy is before .bss, so each NWRAM code size change moves all hot data (dtab, dtab_a, amap, rpgen: +0x528 bytes v139 -> v142) and the D-cache conflicts with it.
v142f: (1) ld: __bss_vma = ALIGN(0x1000) (data position independent of NWRAM code size, at most 4 KB lost); (2) the masked compare moved from get_block (ITCM) into xv_miss (NWRAM): get_block as in v139; (3) vimm only when the saved variants fail (smc + 1 >= XL_SMC_MAX); (4) v140's high-region load out of line (xl_io_high), common xl_io path as v139; ximm_get/vbit inline (main-RAM .text as v139). melonDS 8/8 EXACT. DSi: FE6 v139 72.7 / v142f 72.6 (3 pairs), AW2 v139 47.3 / v142f 48.8, CTSF 85.5, JLC 21.0 -> 21.8 (v142e), all EXACT.
v142f library: 58/59 EXACT, Doom 2 DIFF (f1710b04, Mac c628d5d0; repeatable). Bisect: v142b/c EXACT, v142d (vimm only after variants fail) DIFF. Cause (design hole since v142): the masked compare used the key's CURRENT mask, also for copies translated before a word was marked (their code has that immediate as a constant). Such a copy with immediate 0 compares equal for any new value: old constant code runs. v142d keeps more unmasked variants alive, so Doom 2 hits it.
v142g: each ARM RAM copy stores its own mask after the page generations (2 words); vimm_cmp and the detection use the copy's mask, the key table only says what to mask in the next translation. melonDS 8/8 EXACT; DSi Doom 2 57.8 EXACT, CTSF 85.5 EXACT.
v142g library: 59/59 EXACT, mean 43.13 -> 43.84, median 43.2 -> 43.5, >= 60 fps 6 -> 7 (CTSF 53.0 -> 85.6). Bench all EXACT: lazarus 84.7, firered 101.5, stress 32.8, aw2 48.8, gs2p 54.3, fe8 73.3, fe6 72.5, mother3 86.4 (v139: 84.9 101.6 33.3 48.9 54.0 73.7 73.7 86.5).
Layout study (JP3 -1.7 in v142 libraries, no XL_VIMM marks in JP3): v142h (BSS at v139's 2 KB-way offset, new data in .nwram) JP3 43.8 / FE6 71.2; v142i (+ translator NWRAM code linked last) JP3 44.5 / FE6 71.2; control v139L = v139 code + only the v142i layout: JP3 46.2 (v139 47.7), FE6 71.8 (v139 73.2). So v139's NWRAM function layout is a lucky one: a layout change alone moves these games ~3 %. GCC does not emit functions in source order, so no cheap pinning. Kept v142g (best measured v142 layout); v142h/i reverted. Future: a deterministic hot-code layout (explicit sections per hot function, measured once).
Note: melonDS SD image full twice (crc=none on all games): emu/sd had 75 old .nds copies (37 MB); 72 removed. Keep emu/sd below 256 MB.
v143: spin_vcount computed gba_vcnt_dist (a line-by-line walk, up to 228 steps) on every pass of a Thumb VCOUNT wait loop, before the "one" check; its result is used only when a skip follows. Now only then (same result). MKDA profile v142g: gba_vcnt_dist 4.5 %, spin_vcount 2.0 %. Mac probe MKDA 1800 = 07cb28b5 (Mac ref). melonDS 8/8 EXACT. DSi MKDA 1800 frames: v142g 59.1 / 59.4, v143 62.3 / 63.1 (min 56.8 -> 59.8 / 60.5, full60 75 % -> 100 %), EXACT. JP3 46.6 / 46.0, FE6 73.0 / 73.3 (no change).

v143 library + bench (DSi): 59/59 EXACT vs Mac. Mean 43.90 (v142g 43.84), median 43.4, avg >= 60: 8 (v142g 7; MegaMan Zero 4 56.8 -> 58.7). NFSU2 75.1 -> 71.5 in the library run was noise: A/B rerun v142g 74.8, v143 75.3. Bench all EXACT: lazarus 84.1, firered 101.7, stress 32.7, aw2 48.3, gs2p 54.5, fe8 74.3, fe6 73.2, mother3 86.7. main -> v143.

v144b: (1) ln_build keeps one row of DS values per group and recomputes only the registers written before a line plus the affine reference points (was every register of every line). Host test: old = new on 200 000 random logs. (2) dma_disp: DMA from EWRAM/IWRAM into display registers copies directly (same value, epoch, mem_writes, latch, line log; no gba_read/gba_write/lnlog_dma per unit). (3) A CPU write to FIFO A/B keeps the next-event cache when no sound DMA (DMA1/2 start mode 3, SOUNDCNT_X on) feeds a FIFO. Mac probe 59/59 EXACT, EVCHECK bad=0 on all 59. melonDS 8/8 EXACT. DSi 1800 frames: Beckham 57.1 -> 59.0 (full60 20 % -> 62 %), EXACT; Eragon 55.5 -> 55.1 (no change, EXACT). Eragon cause: 250 full next-event computations per frame come from passed timer/sound events (only the HBlank part is split); invalidations are only 60 per frame.

Tools (8910d5e, 6de53bf): one-boot BATCH1 with savestates (fastbench.sh, ~20 min for 59 ROMs), fastcmp.py (noise between identical runs: per-ROM median 0.34 %, mean 0.23 %), layoutcheck.py (LAYOUT SAME gate), iprofagg.py. Gameplay bench: per-ROM key script + window (playkeys.tsv; playcheck.py contact sheets with a D-pad response test, playfilm.py, playsearch.py key search on the Mac probe). Bench ROMs that stood on menus, title or select screens now play (30 confirmed in gameplay).
v144 A/B on the fast bench: new line tables (LNNEW) -0.43 %, no display DMA (DISPOFF) -0.09 % (Beckham -8.2 %). v144j: v143 line tables by default; 59/59 EXACT, +0.44 % vs v144h. main = v144j (d1cbf25).
v145 (fb1d1ec): EEPROM bit stream split into whole commands, run in order; a 16-bit DMA3 of 9/17/73/81 units to 0x0E000000 on an EEPROM-typed ROM switches it to SRAM (SRAM-patched EEPROM dumps). Denki Blocks boots to its menus. Mac 412: 409 same, 3 intended changes (Denki, Gradius Advance, ISS). ST_VERSION 2. DSi gameplay bench v145_g1: 59/59 EXACT, mean 35.68 fps, avg >= 60: 6 (gameplay windows are slower than the old menu windows).
Gameplay profile (v145 DEV IPROF AUTO, measure windows): interpreted instructions are small (median ~1.3 k per frame); exceptions: Xploder (cheat device, not a game), 1942 16 k, Doom 2 10 k, Driver 2 6 k, Iridion 6 k, MMBN2 6 k. Release phases (slow ROMs, avg): native 43.8 %, interp loop 19.1 %, dispatch 12.6 %, sync 8.3 %, translate 6.6 %. PC: translated code 26 %, dispatcher (xlate_enter + get_block) 8.4 %, interpreter 12 %, frame-lock wait (swiIntrWait) 3-7 % on slow games.
Profile tool fix (80ed652): PCWIN AUTO / IPROF AUTO sample only each ROM's measure window (before: also the 120 warm-up frames after the state load, with an empty code cache).
v146a: frame lock with debt. A late game may run up to 3 frames behind the DS VBlank without waits (light frames after heavy ones no longer wait). Autorun PACE 0 = v145 lock.
v146a (rejected, 037774e): DSi gameplay bench v146a 35.39 / PACE 0 on the same binary 35.34 vs v145 35.68 / 35.63, v145b (= v145 + PCWIN AUTO) 35.67 / 35.61; all 59/59 EXACT. The pacing itself gave +0.09 %; the loss (-0.8 %) is layout (on_frame_body +0x18 bytes). Windowed PC profile: swiIntrWait ~0.7 % only. Reverted.
v145b windowed profile (slow ROMs): translated code 28.2 %, ITCM stubs 9.6 %, interpreter 12.3 %, dispatcher 9.7 % (xlate_enter 5.3, get_block 3.6, jit_resume 1.2), events 9.1 %, I/O (C) 7.5 %, translate 3.5 %. Tier resets: 10 of 59 ROMs, 1 each.
playsearch.py: env NRAND (zsh RANDOM is special), process pool. playkeys: +6 search rows, + hand rows MMZ2, CTSF, Monster House, Frogger; MMZ3 row removed (dialog).
v145c DEV GBA_XLRATES (dispatcher entries per window): slow ROMs (Sword of Mana, Colin McRae 2.0, ISS, Van Helsing, Contra, MMBN2, Tekken) per frame ~100-160 xlate_enter, of which 60-150 end at "no block" after an ARM slot exit, 20-38 at a non-code region (BIOS return), 10-20 at the event budget. Xploder: 2731 per frame, all n=0 (first instruction misses). 1942: 536 "no block" per frame.
v145b_g3 (new gameplay windows, v145b release): 59/59 EXACT, mean 31.98 fps, avg >= 60: 5. New baseline for the gameplay bench (the old windows of 9 ROMs stood on menus).
DEV counter notes (v145d-v145g): (1) GBA_XLNB was empty because gba_run's end-of-run jita_why_log cleared nbw / xw (found with the melonDS GDB stub: emu_run_gdb.sh, GDBCMDS = gdb command file; hbreak on the store showed the table full); jita_why_log now skips while the batch window counters run. (2) Run kind "cpsr" was never counted (npc bit 0 cleared before the count); new end_cpsr = chain ends at a CPSR change. (3) DEV builds had translator rules off by default (tier, m4a, MRS, short RAM Thumb chains: release has them on), so DEV counter runs without the XLTIER XLM4A XLMRS XLRAMCHAIN lines did not match release. v145g: DEV defaults = release.
v145b_g4 (repeat of v145b_g3): 59/59 EXACT, mean 31.96 (g3 31.98), mean change -0.11 %, 2 ROMs > 1 % each way.
v145g DEV dispatcher counters (release rules, 300-frame windows): HBlank-IRQ games (ISS, Contra, Van Helsing, Froggers, JLC, MMBN2, Jimmy Neutron, Colin McRae, Sword of Mana, Prehistorik, JP3, SMA2) per frame ~1300-1500 native runs, ~220 BIOS returns, 830-960 runs that end at an ARM<->Thumb BX (the libgba-style IRQ dispatcher: ARM handler in IWRAM -> bx to Thumb ROM handler -> bx back). Each goes through xlate_enter. Miss-heavy: Super Monkey Ball Jr 1289 n=0 ends per frame, DBZ Taiketsu ~500, Digimon 485.
v146b: cross-state BX links. ARM BX to Thumb (atx_dyn): dtab hit -> load r0-r7, SP, LR, flags from g, jump to the Thumb linked entry. Thumb BX to ARM (tx_exit after ttx_arm): dtab_a hit -> the ARM linked entry. xl_slot 4 / 6 mark the misses (xlate_enter fills dtab / dtab_a). xlate_enter reloads the T state from g->cpsr after each run (brk = 1 when it changed). A/B XLNOXLINK.
v146b DSi (v146b_g1): 59/59 EXACT but mean 31.98 -> 30.26 (-5.3 %, 54 ROMs slower). Cause: ITCM. xlate_enter +0xB0 and tx_exit +15 words; the stubs end at 0x01007F44 (v145b), the emit limit is 0x01007FE0 (margin 0x9C), so emit_tx overflowed, and an overflow there dropped ALL stubs to main RAM (GBA_STUBS itcm_stubs=00000000 in 58 ROMs). Fixes (v146d): a tx overflow keeps the stubs (tx goes to the arena); tx_exit only jumps (4 words) to ttx_link in the arena; both dtab fills in one cold function (the v100 dtab_a fill moved out too); brk set by the link code. xlate_enter 0x618 (v145b) -> 0x5DC, __itcm_end 0x01006FB0 -> 0x01006F70. fastbench prints a WARNING when stubs are not in ITCM.
v146c: native immediate DMA start (xl_dma_ok / xl_dma_store, cold): DMAxCNT_H write (16-bit, or the CNT word) with an enable edge, timing 0, no end IRQ, 1..1024 units, from EWRAM / IWRAM / video / Game Pak (not EEPROM) into palette / VRAM / OAM. gba_write runs it; its cycles move from g->cycles / tick_pending into the store's cost (r10). A/B XLNODMAX. Targets (v145g counters): SMB Jr, DBZ Taiketsu, Jimmy Neutron, Chessmaster, Digimon (str CNT, 30-190 per frame each).

## v147 fast mode (2026-12-11)

- Core: `g->fast_stall` cycles after each visible line, never while an IRQ is in service
  (IRQ mode, or IRQ stack below its idle top). Mac, 59 ROMs: no crash from boot (177 runs,
  stall 0/600/1232) nor from gameplay states at the maximum stall. Simpler rules crashed
  (Sword of Mana corrupt CPSR at 27 % CPU, see PLAN_FAST.md). Exact (stall 0): Lazarus 162e009d.
- Governor (gba_run.c fast_gov): 63 fps work-time target, CPU share from the counted stall cycles.
- Settings menu (START): Speed EXACT/FAST, Volume; /OpenDSi/settings.cfg. Autorun FAST ON/OFF, SHOTS AUTO.
- v146d melonDS gate DIFF (lazarus, jlc, fe8, unbound). DMA off: same DIFF. XLNOXLINK: EXACT.
  Cause: the v146b ARM<->Thumb cross-state links. v147c: links off in release; bisect switches XLNOXLA / XLNOXLT.
  v146d also: xl_dma_ok now checks the DMA's cycles against the block budget (an event inside the DMA).
- DSi play mode, Doom 2, fast, DEV v147c (links on): undefined instruction at frame 210 (the link bug).
  With XLNOXLINK: 3000 frames, 59.6-60.0 fps per second, mean CPU 63 %. BUT the screenshot at
  frame 2940 is the title screen: the boot key script is timed for exact speed. Fast-mode results
  only from fastbench (gameplay savestates + SHOTS AUTO).
- Save round trip (release gate 5): PASS (savetest.sh, Lazarus Flash 128 KB, DSi = Mac).

## v148 fast mode, all lines (2026-12-11)

- v148a: stall in all 228 lines, governor floor 6 % CPU. DSi fast: mean 91.4 fps, 39 of 56 ROMs >= 59.8.
  Digimon ran 16743 frames (a stall in the halt path wrapped the budget): v148b no stall in a halt.
- v148b: + no stall / no IRQ entry while SP is a scratch value (NFS Most Wanted). DSi exact 59/59 EXACT;
  fast 56 of 59 rows (mean 115.8, 44 >= 59.8). 1942, 1943, Van Helsing: HANG / data abort in fast mode only.
- v148b exact repeat (10 ROMs, v147c vs v148b): 6 ROMs 1.4-2.3 % slower. Layout: ITCM +40 bytes.
  The same build without gba_fast_irq_wait (v148x): also slower, so the layout shift is the cause.
- Root cause of the fast-mode hangs (melonDS reproduces 1942 at 0.1 s; new HANG report line GBA_HANG):
  a tick span of many lines got one stall per line; the stalls ran past the next event; in the
  visible lines each HBlank DMA to I/O synced inside the one before (Mac: DMA nesting 41-63 deep;
  DSi: stack overflow into the GBA core at 0x02FF4000). v148d: one stall per tick span
  (no stall while tick_pending is set or in a DMA). Mac: nesting 1-2, 0 crashes of 59 ROMs at
  76/38/11/6 % CPU; melonDS 1942 fast: no hang; FireRed 1800 d4865659; hot layout = v147c.

### Measurement review #1 (2026-12-11; rule from now on: a review every 3 runs)

| Question | Gap found | Tool change (v148e) |
|---|---|---|
| Does each ROM leave a result? | A crash or hang (watchdog reboot) left no batch row | batch.cur marker; the next boot writes a row `crash_<KIND>` with pc (from CRASH.LOG after the run's start offset); fastbench prints `CRASH ...`, warns about ROMs without a row; modecmp lists MISSING / CRASH rows |
| Are hang reports trustworthy? | A stack overflow into gba_core gave garbage values | DTCM stack painted in release; the watchdog tick checks the 4 lowest words (no GBA hot-path cost): reason `stack_overflow`; GBA_HANG + GBA_HANG_STACK guard=ok/BROKEN + GBA_HANG2 lines; batch column: stack bytes used |
| Does a test run what I asked? | Unknown autorun lines were ignored without a message | `AUTORUN_RESULT msg="ERR unknown command (no effect)"` (also DEV-only commands in release); emu_games marks the run INVALID |
| Does the metric match the goal (vsync)? | Bench fps is throughput (WarioWare "1503 fps") | Per-ROM frame work time histogram (% of a DSi frame: <50 <75 <90 <100 <110 <125 <150 <200 >=200) and max %; vsync % = frames < 100 %; modecmp/fastbench show it |
| Why does a fast ROM not reach 60? | One counter mixed halt, pending stall and DMA | Stall reasons split: halt, IRQ mode, IRQ stack, System-mode handler, stalled, pending/DMA, scratch SP (batch column and Mac FASTWHY) |
| Does the Mac probe see DSi failures? | DSi-only stack overflow; per-frame governor changes | Probe FASTVAR=lo: random stall per frame |

Also found by the layout check: make kept an old gba_cpu.o (the source edit was in the same second as the build), so v148c/v148d had no IRQ wait. v148e: the NFS rule moved out of gba_run into fast_line (IRQs masked while SP is a scratch value; governor stall >= 1); hot layout = v147c.

### v148e DSi (gate 8/8 EXACT; tool check unknown-command: PASS)

- Exact: 59/59 EXACT, mean 30.88. vs v148b on the 56 ROMs with unchanged windows: 19 faster > 1 %, 0 slower, median +0.7 %
  (4 ROMs have new gameplay windows: MMZ3, Beckham, Sword of Mana, WarioWare).
- Fast: mean CPU share 55 % (v148b 30 %), vsync >= 99 %: 0 of 58, Driver 2 crash row `crash_DATA_ABORT pc=010023dc` (dma_run, sp 02ff6018 = 24 bytes above the stack floor).
  Cause of the CPU share: the v148d rule "no stall while tick_pending != 0" blocks most stalls on the DSi
  (translated code ticks with cycles pending; Xploder 100 % CPU). v148f: one stall per tick span, the span known by its start time (cycles - tick_pending).

### Measurement review #2 (after 3 runs: v148e gate, exact, fast)

| Question | Gap found | Tool change (v148f) |
|---|---|---|
| Why is the DSi stack deep in fast mode (2.3 KB; exact 256 B) when the Mac nests DMA only 2 deep? | No DSi data on the deep path | Sampler (3 per DS frame, in the DS IRQs): DMA nesting histogram, deepest sp, its pc and in_dma: batch columns 19-22 |
| What was the GBA state at an exception? | Only hangs had GBA_HANG lines | Exceptions log GBA_HANG / GBA_HANG_STACK / GBA_HANG2 too |
| Does the Mac see DMA nesting? | Only with temporary code | Probe build -DGBA_PROBE: DMADEPTH line (WARN_NESTING > 2) in every probe run; scratchpad depthsweep.py (crashes, nesting, stalled-line share, all ROMs) |
| Why does a gate take 80 min? | melonDS writes the SD back only at quit: fixed 600 s per game | emu_games: 90 s + frames/8 per game, one retry at 600 s if no result (can only fail, not pass) |
| Is the frozen build the source I think? | make kept an old object (edit in the same second as the build) | Rule: touch the sources before a freeze build; layoutcheck against the last good build |

Mac v148f: 0 crashes of 59 at stall 500 / 1155 / random 0-1231 / random 900-1231; DMA nesting max 2; stalled lines 45-67 %. FireRed exact d4865659. Hot layout = v147c.

### v148f DSi (gate 8/8 EXACT in ~20 min with the adaptive melonDS time)

- Fast: **0 crashes, 59/59 rows**; >= 59.8 fps: 30; mean CPU 41 %; vsync mean 52 %. Sampler bug: the deepest sp was the main-RAM aux stack (fixed in v148g: DTCM only).
- Exact: 59/59 EXACT; vs v148e median -0.5 %. A/B repeat (abrepeat.sh, 14 ROMs, interleaved): A v148e 29.16 / 29.29 / 29.23, B v148f 28.76 / 28.91 / ... -> real, about -1.3 %.
  Cause: .rodata +0xB0 and .data +0xEC (cold code before them grew; hot code layout SAME). layoutcheck did not check data.
- v148h: linker script: .rodata ALIGN(2048) with gbacore + xlate tables first; .data ALIGN(2048); .bss: gbacore + xlate first.
  layoutcheck: + every core/translator data symbol (names from arm9.map): cache set check. Retro-check v148f vs v148e: "214 of 222 moved" (now visible).

### v148g DSi (stall debt)

| Metric | v148f fast | v148g fast |
|---|---|---|
| Rows / crashes | 59 / 0 | 59 / 0 |
| Mean fps | 75.4 | 97.3 |
| >= 59.8 fps | 30 | **43** |
| Vsync mean | 51.9 % | **66.4 %** |
| Mean CPU | 41 % | 34 % |

Exact v148g: 59/59 EXACT, mean 30.38 (moved data layout, see v148h).
Big gains: NFS MW 25 -> 72, NFS U2 34 -> 72, Doom 2 21 -> 71, Star Wars 38 -> 77, Stuntman 53 -> 86, GT Racers 54 -> 97, Rayman HR 47 -> 78.
Still < 59.8: Xploder 6 (CPU 96 %), 1942 34, Sword of Mana 35, Jimmy Neutron 38, Colin McRae 45, DBZ 46, Van Helsing 47, 1943 47, Contra 50, Block Party 52, Chessmaster 53, Frogger 53, SMA2 56, ISS 57, Batman 58.
Vsync problem in ROMs with fps > 60: e.g. Advance GTA 70 fps but 20 % of the frames late (ft hist 0,87,122,31 | 22,26,12,0,0): governor v1 oscillates.

### Measurement review #3 (after v148f gate/exact/fast, A/B v148e-f, v148g)

| Question | Answer | Tool change |
|---|---|---|
| Is a 0.5-1.5 % exact change real? | abrepeat (3 interleaved rounds): yes, -1.24 %, rounds do not overlap | done (abrepeat.sh, abcmp.py) |
| Why was it slower with the hot code layout SAME? | .rodata/.data moved; layoutcheck did not check data | layoutcheck: 222 core data symbols; linker: 2 KB aligned data, core first (v148h/i) |
| Is the deepest stack in fast mode a GBA nesting? | No: DTCM-only sampler shows deepest sp at fifoInternalSend / memcpy4 / cache_sector_add (frontend IRQ / cache code, ~2.3 KB below the top), not GBA DMA nesting (dma hist depth >= 2: 0) | sampler DTCM filter (v148g) |
| Does mean fps show vsync? | No: 70 fps mean with 20 % late frames | ft hist + max per ROM (done); governor v2 test (v148i GOV 2 vs GOV 1, same binary) |
| Do governor A/Bs need two binaries? | No: autorun `GOV n` | done (v148i) |
| Open | Per-ROM time in GBA IRQ handlers (limit for Sword of Mana, Jimmy Neutron, 1942): not measured directly | next: count cycles with CPSR mode IRQ per frame (cold path, fast_line already sees the mode) |

### v148h A/B (fixed 2 KB data alignment) vs v148e, exact, 14 ROMs x 3 rounds

median -0.97 %, SLOWER 8, FASTER 0 (rounds A 29.31 29.23 29.34 | B 29.11 29.00 28.99).
Hot code: identical to v148e (normalised disassembly of the 67 hot functions). Sampler: 3 calls per frame (not a cause).
Core BSS (72.7 KB) is 0xB00 away from its v148e place (mod 4 KB): other D-cache sets (1 KB way).
v148k: linker padding puts the core BSS / tables back on the v148e sets (72727 of 74594 BSS bytes, 1324 of 1797 rodata bytes), fixed from now on. A/B v148e vs v148k queued.

### v148j DSi fast: governor v1 vs v2 (same binary, autorun GOV 1 / GOV 2)

| Metric | GOV 1 | GOV 2 |
|---|---|---|
| Rows / crashes | 59 / 0 | 59 / 0 |
| >= 59.8 fps | 42 | 43 |
| Vsync mean | 62.4 % | **67.7 %** |
| Vsync per ROM, GOV 2 - GOV 1 | | mean +5.4, median +5.0; better > 5: 28, worse < -5: 1 (Digimon 99.9 -> 88.7, still 92 fps) |

New columns (wanted / given CPU, mean work time):
- ~45 ROMs: the governor asks for its floor (6.2 %), the stall rules give 10-30 %. The governor is not the limit.
- Near-60 ROMs (busy 80-100 %): phase split in fast mode: native 22-45 %, **sync 16-28 %**, frame 3-20 %, xl+transl 10-25 %.
  The per-line sync (events, PPU line work) is a fixed cost in both modes: it is the first candidate for work that helps fast AND exact mode.
Decision: GOV 2 is the default from v148l (autorun GOV 1 keeps the old governor for A/Bs).

### Measurement review #4 (after v148h A/B and v148j fast GOV 2 / fast GOV 1 / exact)

| Question | Answer | Tool change |
|---|---|---|
| Are all ROMs in gameplay in the measured window? | **No.** Contact sheet review: Denki Blocks (name entry), 1942 (PocketNES compilation: game paused), MK Deadly Alliance (scene cracktro intro), Supercampeones (name entry). The "Played" column was "?" in v148j (no SHOTS AUTO) | keyexplore.py (key script -> picture sheet); new key scripts for MK (fight), Denki (tutorial board), 1942; playstatus.tsv (manual status in the Played column); SHOTS AUTO in exact AND fast runs from v148k |
| Can the Mac check all ROMs? | No: the probe picture of PocketNES (1942, 1943) is only the backdrop, also per line | open: verify on the DSi pictures; probe renderer fix later |
| Is the fast-mode limit the governor? | No: it asks for its floor (6 %) in ~45 ROMs; the stall rules give 10-30 % | wanted/given CPU columns (v148j) |
| Where does fast-mode time go in near-60 ROMs? | sync 16-28 %, native 22-45 %, frame 3-20 % | phase columns already there |
| Is the v148f-h exact loss the code? | No: hot code identical; core BSS moved 0xB00 (other D-cache sets) | layoutcheck by map address; v148k padding to the v148e sets (A/B running) |
| Open | Which data is hot (D-cache misses per structure) is not measured: layout fixes are by A/B only | idea: PC-sampler + data-address classes not possible; use A/B |

### v148k A/B vs v148e (core data on the v148e sets): hypothesis FALSE

median -1.36 %, SLOWER 8, FASTER 1 (A 29.19 29.19 29.27 | B 28.85 28.81 28.85). Core data placement is not the cause.
Normalised disassembly v148e vs v148h, all functions: ITCM / NWRAM identical; main RAM: only run_gba_inner, gbav_start, pc_sample (3 calls per frame), fast_line (fast mode only), save_eeprom_dma (+1 insn), exception code.
New suspect: heap placement. The translator arena (translated code, I-cache) and block table (D-cache) are aligned_alloc(32) and the ROM cache pool is malloc: their addresses follow __end__ (v148e 0207a36c, v148h 0207b39c, v148k 0207b8bc), so their cache sets change with every build.
v148l: arena, block table, ROM cache: aligned_alloc(4096) + offset (autorun HEAPOFF a,t,c; default 0); GBA_HEAP log line. Tool: varsweep.sh (N variants of autorun lines on one binary, interleaved).
Sweep queued: HEAPOFF arena 0 / 0x200 / 0x400 / 0x600, and table+cache 0x200; 14 ROMs, 2 rounds.

### v148k DSi full runs (new key scripts, SHOTS AUTO in both modes)

- Exact: 59/59 EXACT. Fast: 59 rows, 1 crash row: Jurassic Park 3 crash_nolog. Cause: the shot after the ROM hung in its SD write (b035.bmp 0 bytes; no CRASH.LOG line: the logger needs the SD too). The GBA run itself had finished.
  Fixes (v148m): the row is written before the shot; modecmp keeps a valid row and shows "(then crash_...)"; shotsheet accepts cut-off BMPs; fastbench pulls the device logs after a crash row.
- Key scripts checked on DSi pictures: MK fight (both modes), Denki tutorial board, 1943 take-off; 1942 blank blue (script wrong; new script: START x2, then fire/move).
- **Measurement problem:** v148k exact vs v148j exact, 56 ROMs with unchanged scripts: median +5.2 % (55 of 56 faster). Same binary v148k, same 14 ROMs: A/B runs (no shots, 14-ROM list) 28.81-28.85, full-list run with SHOTS AUTO 30.44 (+5.5 %).
  Mechanism candidate: SHOTS AUTO mallocs a 96 KB shot buffer at autorun time, BEFORE the translator arena / block table / ROM cache: their addresses (cache sets) change. Same heap-placement suspect as v148f-k.
  Test queued: v148l (heap blocks 4 KB aligned) HEAPOFF sweep, then "no shots" vs "SHOTS AUTO" on v148l. Prediction if the heap is the cause: offsets change fps; shots do not (4 KB alignment hides the 96 KB shift).

### v148l heap sweep (one binary, exact, 14 ROMs x 2 rounds, interleaved): BREAKTHROUGH in measurement

| HEAPOFF arena,table,cache | fps round 1 / 2 | per ROM vs 0 (median / mean) |
|---|---|---|
| 0,0,0 | 28.41 / 28.43 | - |
| 0x200,0,0 | 28.78 / 28.74 | +0.82 / +1.09 % |
| 0x400,0,0 | 28.49 / 28.46 | +0.43 / +0.51 % |
| 0x600,0,0 | 28.80 / 28.71 | +0.86 / +1.09 % |
| 0,0x200,0x200 | 28.49 / 28.47 | 0.00 / +0.17 % |

The translator arena's cache placement alone moves exact mode by ~1 % (period 1 KB); block table / ROM cache: no effect. This explains the v148f-k "slower with identical hot code" results.
All variants < 30.44 (v148k full-list run with SHOTS AUTO): a second, larger factor is open (shots test running). Next: finer arena offsets.

### v148l SHOTS on/off (one binary, exact, 14 ROMs x 2 rounds)

| Variant | fps round 1 / 2 | per ROM vs no shots (median / mean) |
|---|---|---|
| no shots | 28.47 / 28.41 | - |
| SHOTS AUTO | 30.41 / 30.14 | **+7.28 / +6.47 %** |

The heap is 4 KB aligned in v148l: the shot buffer's heap shift is not the cause. ROM 0 (before the first shot): +1.7 %; ROMs 1-13 (after a shot): +4 to +11 %. Phase split: less interpreter, more native code after a shot.
Something the shot does leaves the DSi faster for the next ROM. Test queued (v148m, SHOTMODE: 1 buffer only, 2 capture + VRAM switch only, 3 SD write only).
All exact-mode comparisons must use the same SHOTS setting (A/B runs: no shots; full benches since v148k: shots).

### Review #5: measurement + sanity check (after v148k full fast / full exact, heap sweep, shots test)

Sanity check (new rule 2026-12-12: is the current target worth the runs?)

| Target | Runs spent | Gain | Decision |
|---|---|---|---|
| Exact-mode "-1 %" between builds (v148f-k A/Bs) | 5 A/B runs (~7 h) | cause found (translator arena placement, ~1 %), placement now fixed | stop chasing; take the best offset from the sweep already done (0x200) |
| Fine arena offset sweep (12 runs queued) | 0 | expected <= 0.3 % over 0x200 | **cancel** (not worth 2 h of DSi time) |
| Shots side effect (+7 % exact) | 2 runs | largest open gain in exact mode | **continue first** (SHOTMODE sweep running) |
| Fast-mode governor | 2 runs | GOV 2: +5.4 vsync points; now governor asks its floor | stop: the governor is no longer the limit |
| Fast-mode IRQ-handler games (Sword of Mana, Jimmy Neutron, ...) | Mac tests | stall in handlers breaks games | stop: needs a faster core |
| Per-line sync cost (16-28 % in fast mode, also in exact) | 0 | helps both modes | **next target** after the shots mechanism |
| Key scripts | ~1 h | 4 ROMs fixed; Supercampeones left | stop for Supercampeones (menu game, marked "menu") |

Measurement: the screenshot setting changes exact speed by 7 %: every comparison must use the same setting until the mechanism is found and made the default.

### v148m SHOTMODE sweep (round 1, stopped early: answer found)

| Variant (arena 0x200) | fps |
|---|---|
| no shots | 28.71 |
| SHOTS, full shot | 30.56 |
| SHOTS, SHOTMODE 1 (96 KB buffer malloc only, no shot work) | **30.69** |

The buffer allocation alone gives the full +7 %: the speed comes from heap placement, not from the shot's work. Arena / table / ROM cache are 4 KB aligned since v148l, so the sensitive block is another one: the GBA memory pools (EWRAM+IWRAM: aligned_alloc(256); VRAM, SRAM, BIOS, scratch: 32). Their D-cache sets follow the heap blocks before them.
Sanity check: SHOTMODE 2/3 cannot add information: sweep stopped between runs (no run cut).
v148n: all GBA pools 4 KB aligned + offset (HEAPOFF 4th field RAM pool, 5th VRAM pool); GBA_HEAP log line with ewram/vram/arena/cache. Probe exact (firered d4865659). Sweep queued: RAM pool 0 / 0x100 / 0x200 / 0x300, and 0 + shot buffer (must equal 0 if the cause is fixed).

### v148n pool offset sweep (round 1; round 2 stopped: no signal)

| HEAPOFF (arena 0x200) RAM pool | fps |
|---|---|
| 0x000 | 28.80 |
| 0x100 | 28.70 |
| 0x200 | 28.64 |
| 0x300 | 28.74 |
| 0x000 + shot buffer (96 KB malloc) | **30.54** |

GBA RAM pool cache sets: <= 0.6 % spread. With every pool 4 KB aligned, the 96 KB block still gives +6 %: the effect has a period >= 4 KB (not D-cache sets).
MPU checked (setregions): main RAM = one 16 MB region, cached + write-back; the 32 KB region 4 is the ITCM. Not an MPU window.
v148o: autorun HEAPSKIP n (n KB malloc before the run, never freed). Sweep queued: 0 / 24 / 48 / 96 / 144 / 192 KB, 1 round.

### v148o HEAPSKIP map (one binary, exact, 14 ROMs, 1 round)

| HEAPSKIP (KB malloc before the run) | fps | per ROM vs 0 (median / mean) |
|---|---|---|
| 0 | 28.44 | - |
| 24 | 28.95 | 0.00 / +2.13 % |
| 48 | 30.69 | +5.86 / +8.09 % |
| 96 | 30.88 | +6.91 / +8.56 % |
| 144 | 29.01 | 0.00 / +2.27 % |
| 192 | 28.98 | 0.00 / +2.23 % |

(mean includes one slow outlier run of DBZ Taiketsu [E] at 0.) A window, not a threshold: almost every ROM +4 to +11 % at 48-96 KB only.
v148p GBA_HEAP line (skip 0): ewram 0208f800, vram 020da000, arena 0211c200, ROM cache 02360000, 192 slots: the cache ends near the heap top.
Blocks allocated after the cache, once: audio ring 16 KB, PSG buffer ~33 KB, run stack 32 KB (= ~81 KB; only 8/32-byte aligned). Hypothesis: with >= ~84 KB free at the top (skip 0/24) they land there; with less (48/96) elsewhere; at 144/192 the cache drops to 184 slots and they land at the top again.
Audio is not off in the fast case (sound share 2.2-2.4 %, gbaa_sample present). Gain is spread over all categories (uniform), swiIntrWait 1.6 -> 0.6 %.
v148q logs ring / psg / run stack / slot table addresses; runs queued: skip 0 / 48 / 144.

### Review #6: measurement + sanity check (after SHOTMODE sweep, pool sweep, HEAPSKIP map)

| Question | Answer | Action |
|---|---|---|
| Data gap | heap addresses and slot count were not recorded per run | GBA_HEAP line in batchpcs (v148p/q) |
| Data gap | per-run sweeps of 5-6 variants: 1 round is enough to locate, 2 rounds to confirm | 1 round for search sweeps, 2 for decisions |
| Is the target worth it? | +7 % exact for almost every ROM: the largest gain in many versions | continue |
| Limit | 4 sweeps (~6 h DSi) so far | cap: if the v148q address runs + 2 more runs do not name the block, ship the empirical fix (a fixed pad that puts the late blocks in the fast place) with a guard check, and move on to the per-line sync target |

### v148p slot test (exact, 14 ROMs, 1 round)

| Variant | fps | slots | ewram / arena / ROM cache |
|---|---|---|---|
| skip 0 | 28.64 | 192 | 0208f800 / 0211c200 / 02360000 |
| skip 48 KB | **30.47** | 192 | 0209b800 / 02128200 / 0236c000 |
| SLOTS 176 | 28.84 | 176 | same as skip 0 |
| SLOTS 168 | 28.67 | 168 | same as skip 0 |
| SLOTS 160 | 28.60 | 160 | same as skip 0 |

Slot count: no effect. The 48 KB skip moves every big block up by 0xC000. Next: v148q late-block addresses (ring, psg, run stack, slot table) at skip 0 / 48 / 144.

### BREAKTHROUGH v148q: the "+7 % heap effect" is the stack, not the cache

| HEAPSKIP | run stack (32 KB malloc) | stack path | DTCM used | fps |
|---|---|---|---|---|
| 0 | 02f71278 | whole run on the main-RAM aux stack | 256 B (untouched) | 28.68 |
| 48 KB | 00000000 (no room above the ROM cache) | whole run on DTCM | 2,076-2,348 B | 30.56 |

Cause: DTCM_MIN_ROOM = 4 KB, but the batch caller chain leaves only ~3.8 KB of DTCM below sp (7.5 KB DTCM stack; callers use ~3.7 KB; run_gba_inner frame 500 B). So the "hybrid" (core on DTCM, deep callbacks on aux) never ran: every run since that rule ran entirely on main RAM. The window in the HEAPSKIP map = the sizes where the 32 KB run stack malloc fails.
v148r: DTCM_MIN_ROOM 3 KB (1.5x the 2,028 B core-only need; the watermark guard stays), STACKMODE n knob (0 new, 1 old 4 KB, 2 all DTCM), dtcm_room + stackpath in the GBA_HEAP line.
Open: menu play (not batch) may have more DTCM room; the GBA_HEAP line answers it for batch only.

### v148r stack A/B (exact, 14 ROMs; melonDS gate GAMES EXACT)

| Variant | stack path | fps (rounds) | per ROM vs old (median) |
|---|---|---|---|
| STACKMODE 1 (old 4 KB rule) | 1 all main RAM | 28.49 | - |
| default (3 KB rule) | 0 DTCM core + aux callbacks | **30.31** | **+6.16 %** |
| STACKMODE 2 (all DTCM) | 2 | 30.32 / 30.29 | +6.50 % |

dtcm_room = 3,680 B in batch runs. Default = hybrid (same speed as all-DTCM, deep callbacks keep the aux stack). Round 1 of variants 1-2 was lost to the DSi lock (leftover v148q run): varsweep now retries a run with no result (3 tries) and the summary warns about missing runs.
Full exact + fast run of v148r queued (all ROMs, SHOTS AUTO).

### v148r full run (59 ROMs, SHOTS AUTO; tables: device_logs/fast/v148r_modecmp.md)

| Mode | v148k | v148r |
|---|---|---|
| exact mean fps (59 EXACT) | 32.16 | 32.10 (median per ROM 0.0 %) |
| fast mean fps | 94.43 | **105.32** |
| fast ROMs >= 59.8 fps | 42 | **44** |

Stack path in both full runs: 59 x stackpath=2 (all DTCM). Reason: SHOTS AUTO allocates the 96 KB shot buffer, so the 32 KB run-stack malloc fails. So the full tables since SHOTS AUTO were already on DTCM: exact does not change. Real play (no shots) up to v148q ran on main RAM, ~6 % slower than the tables; v148r closes that gap.
Fast-mode +11.5 % v148k -> v148r: not explained by the stack (both on DTCM); v148l-r changed heap placement (arena 4 KB aligned) and data layout. Open.
1942 (new key script): gameplay reached (score 000150, enemies, bullets) but the background shows font tiles ("0", "2"); exact shot 1 colour (same in v148k). PocketNES render bug: known issue, playstatus "gameplay, BG garbled".
Shots FEW COLOURS (same in v148k): 1942, Iridion 3D, DKC2 exact shots.

### v148s: more DTCM room (gate GAMES EXACT; DSi 14 ROMs EXACT)

run_gba_inner: gba_result_t and gba_run_result_t now static (frame 500 -> 180 B). Batch dtcm_room 3,680 -> 4,016 B, stackpath 0 (DTCM core + aux callbacks), 30.28 fps (v148r 30.31: same). Margin over the 3 KB rule: 944 B; core need 2,028-2,348 B.

### Review #7: measurement + sanity check (after stack A/B, v148r full run, v148s check)

| Question | Answer | Action |
|---|---|---|
| Do the benches measure real play? | NO, twice: SHOTS AUTO (96 KB shot buffer) made (1) the run-stack malloc fail (bench on DTCM, real play on main RAM, until v148r) and (2) the PSG buffer malloc fail (59/59 rows psg=0: no PSG sound work in the bench) | v148t: ring, PSG buffer and run stack allocated before the ROM cache (never fail late); GBA_HEAP line shows them per ROM |
| Data gap | 5.3 % "unknown" PCs in the exact profile | next: classify them (GBA_PCS other / main-RAM ranges) |
| Data gap | fast mode +11.5 % v148k -> v148r not explained | low value (a gain, both on DTCM); no bisect unless a regression shows |
| Is the target worth it? | the heap/stack hunt gave +6 % real play and found 2 bench biases: yes. Closed with v148t. | next target: general core speed (15 fast-mode ROMs < 60 are CPU- or IRQ-bound; exact gains help both modes) |

### v148t: bench = real play (gate GAMES EXACT; DSi 14 ROMs EXACT x2)

| Run | fps | PSG buffer | run stack | stack path |
|---|---|---|---|---|
| no shots (real play) | 30.29 | yes | yes | 0 |
| SHOTS AUTO (bench) | 30.16 (median per ROM 0.0 %) | yes (v148r: missing in 59/59) | yes | 0 |

Audio ring, PSG buffer and run stack are now allocated before the ROM cache. Benches with shots now include the PSG sound work.
Tool limit: GBA_HEAP free_above is not the free heap (the 16 B probe can land in a lower free hole).
profagg: size-0 (assembly) symbols cover up to the next symbol; padding slices between hot functions get no samples; new categories "memcpy/memset/divide", "host IRQ / libnds"; BIOS HLE includes bios_irq_hle and do_swi. Unknown: 5.3 % -> 0.0 %.

v148r exact profile with the fixed tool (59 ROMs, %): translated 29.2, interpreter 11.0, stubs 10.4, other C 9.3, dispatcher 8.7, events/timing/DMA 8.6, I/O + slow memory 8.0, translate 4.6, video 2.8, sound 2.6, memcpy/memset/divide 1.9, BIOS HLE 1.7, host IRQ 1.3.

### v148t full run (59 ROMs, SHOTS AUTO, PSG now on in the bench): new baseline (device_logs/fast/v148t_modecmp.md)

| Mode | v148r | v148t |
|---|---|---|
| exact (59 EXACT) | 32.10 | 31.99 (median per ROM 0.00 %, mean -0.20 %: the PSG work now counted) |
| fast mean fps | 105.32 | 89.16 (Digimon idle scene 1080 -> 93: no meaning for play) |
| fast ROMs >= 59.8 | 44 | 44 |

ISS fast 56.2 -> 42.6 (stable 56 since v148f; worst frame 265 -> 1852 %): A/B v148s vs v148t queued (3 rounds).
ISS A/B (fast, v148s vs v148t, 4 ROMs x 3 rounds): ISS 56.9 / 56.7 (6 runs 56.4-57.0, worst frame 261-285 %), median change -0.10 %, no ROM slower. The v148t full-run 42.6 (worst frame 1852 %) was a one-off hitch, not a regression. Open: what makes a rare ~300 ms frame (SD, Wi-Fi?); watch the worst-frame column.

### Cross-state links (v146b) bisect, melonDS DEV v148t/v148u, lazarus 600 + jlc 1500

| Variant | lazarus | jlc |
|---|---|---|
| XLNOXLINK (links off) | EXACT | EXACT |
| links on | DIFF 23eafc87 | DIFF 35ed043e |
| XLNOXLA (only ARM->Thumb on) | DIFF 23eafc87 | DIFF 35ed043e |
| XLNOXLT (only Thumb->ARM on) | DIFF 6ce6f55c | DIFF 1a23ee9f |
| links on + v148u IRQ gate | DIFF 23eafc87 | DIFF 35ed043e |

Both directions are wrong. The IRQ gate (stop the chain when an IRQ is pending after the state change, as xl_cpsr_changed) changes nothing: not the cause (gate kept, A/B XLNOXGATE). Sanity check first: DSi speed probe release vs links on (make XDEF=-DODSI_XLINK, not exact), 14 ROMs x 2, before a frame-by-frame hunt.
Frame bisect result: links-on lazarus gives crc 23eafc87 at 60, 75, 150, 300 and 600 frames: the run STOPS at frame 16 (GBA_RUN_END stop=bad_pc pc=fffffffc, 1.14 M instructions). So the v146d DIFF is a crash (a bad jump), not a timing error. Checked and ruled out: run entry/exit frames (both push {r4-r11, lr}), flags in g at atx_dyn, budget check (the linked entries have one), IRQ gate. Next if the speed probe says the links are worth it: DEV trace of the last native runs before the bad_pc (TRACEW), Lazarus frame 16.

### v148u: cross-state link crash narrowed (melonDS DEV, lazarus 600)

| Variant | result |
|---|---|
| links on (both paths) | crash frame 16 (bad_pc fffffffc: BIOS IRQ return pops LR = 0, IRQ stack corrupt) |
| shared C code only (XLNOXLA + XLNOXLT) | EXACT |
| ARM->Thumb link code, no dtab fill after its misses (XLNOXLA + XLNOFILL4) | EXACT |
| ARM->Thumb link with its own table dtab_x (no sharing with the Thumb dynamic exits) | same crash |

So the ARM->Thumb link HIT itself is wrong (a hit needs a fill; no fill = no hit = EXACT). The corruption happens at an earlier IRQ than the last 32 native runs (DEV XL_RING: 32 runs before a stop with an error, with hit_t / hit_a markers written by the link code). The IRQ gate (v148u) is not the cause.
Sanity check: 8 melonDS runs on this target; gain not measurable until fixed (estimate +3-5 % for ~12 HBlank-IRQ games: ~900 of ~1500 dispatcher entries per frame are cross-state BX). PARKED. Next attempt: XL_RING with a larger ring and a stop at the first hit in IRQ mode; compare g->r[13] / banked SP before and after the hit with the miss path.
DEV tools kept: XL_RING, XLNOFILL4, XLNOXGATE, dtab_x (release: compiled out, links off).
v148u release check: gate GAMES EXACT; DSi 14 ROMs EXACT, 30.26 fps (v148t 30.29). Results database: src/tools/resdb.py, device_logs/results.db (local).

### Review #8: measurement + sanity check + results DB

| Question | Answer | Action |
|---|---|---|
| Data gap | DEV counter runs: TRAP.LOG is lost to the reboot after the bench | DEV counters go into batchpcs (GBA_IOHIT/IOMISS, GBA_XLIOTIME); fastbench PULLLOGS=1 |
| Data gap | DEV builds have cross-state links ON by default (crash): every DEV DSi run needs XLNOXLINK | noted; DEV default should follow release (todo) |
| Data gap | gba_xl_io: 6-7 % of exact time in IRQ games, but only ~2-70 calls per 300-frame window counted | GBA_XLIOTIME (calls + ticks inside gba_xl_io) running |
| Sanity | cross-state links: 8 runs, parked (crash narrowed) | moved to I/O (targets: io 16 % weighted) |
| Native render rate | web: Doom II variable, Colin McRae unverified, SMB Jr unverified (has an in-game fps display) | resdb games table; most GBA games have no published number |

### v148v/v148w: I/O hits (IRQ-bound games) — BREAKTHROUGH +11 %

| Step | Finding |
|---|---|
| DEV counters | ~2,000 gba_xl_io calls/frame; hits are IE/IF/IME (0x200/0x202/0x208) in per-line IRQ handlers; misses: DMA3 control polls (DBZ 87 k / 300 frames), DISPCNT stores (Colin 64 k) |
| Cost | each I/O store went through gba_write16: gba_sync + brk = 1 (extra outer-loop pass) + next-event pass: ~570 cycles |
| v148v | DMA count/control loads and DISPCNT 16-bit stores served natively |
| v148w | IE/IF/IME stores (16-bit, 32-bit IE+IF) done directly in xl_io_do (no IRQ becomes pending: checked; no event due: xl_pending) |
| Tool error | A/B knobs are `#define 0` in release: EXTRA="XLNO..." runs the same code. Compare frozen builds instead |

Same session, 8 IRQ games, exact mode, all EXACT (melonDS GAMES EXACT):

| Game | v148u | v148w |
|---|---|---|
| DBZ Taiketsu | 33.5 | 39.5 |
| Colin McRae | 13.0 | 14.9 |
| Contra | 23.7 | 26.9 |
| ISS | 15.7 | 17.5 |
| Van Helsing | 20.2 | 22.3 |
| Jimmy Neutron | 24.1 | 26.3 |
| Sword of Mana | 13.8 | 14.4 |
| Frogger | 19.9 | 20.5 |
| mean | 20.5 | 22.8 |

### Review #9: measurement + sanity + results DB + native rate

| Question | Answer | Action |
|---|---|---|
| Tool error | release A/B with EXTRA="XLNO..." ran the same code (knobs are `#define 0`); v148v "no gain" was false | compare frozen builds in one session (base148u vs v148w) |
| Tool error | resdb `sql` did not commit (a delete was lost) | fixed |
| Data gap | native render rates: web has no numbers for 7 of 7 games checked | new `picrate.py`: Mac probe renders the bench window, counts picture changes; `games.measured` |
| Data gap | picrate 0 (still picture in all 300 window frames): Iridion 3D, 1942, Chessmaster, Xploder | play windows to check (Iridion moves at 780-1080) |
| Sanity | I/O target: +11 % in 2 runs | continue: IE/IF/IME + DMA control loads without sync (v148x, gate EXACT, DSi queued) |

picrate (59 ROMs, exact core, play keys): 31 ROMs >= 57 (picture every frame), 3D / racing 15-31
(NFS U 14.6, NFS MW 18.6, Stuntman 19.8, Eragon 26.6, Doom 2 27.4, GT Racers 30.8, Driver 2 31.0),
Contra 34, Sword of Mana 36, Van Helsing 42. This is an upper bound of the game's own rate.

### v148w full run; fast-mode runaway; v148x/v148y

| Run | Result |
|---|---|
| v148w exact, 59 ROMs | 59/59 EXACT, mean 32.99 fps (v148t 31.99) |
| v148w fast, 59 ROMs | 6 ROMs ~1000 fps (runaway: ~16,700 frames of line ends in one tick span), Driver 2 crash UNDEF 02046614 |
| bisect (DEV knobs, fast) | cause: native DMA control loads (not DISPCNT, not IRQ stores); with the v148x no-sync loads only Batman Begins still runs away |
| v148x (IE/IF/IME + DMA control loads without sync) | irq8 exact 22.8 -> 23.45 (+3 %), 8/8 EXACT, gate EXACT |
| v148y | DMA control loads native in exact mode only; full exact + fast run queued |

### v148y full run; Digimon bisect; v148z

| Check | Result |
|---|---|
| v148y exact, 59 | 59/59 EXACT, 33.05 fps (v148t 31.99) |
| v148y fast, 59 | 47 >= 59.8, mean 107.8, no crash (Driver 2 OK); Digimon BS2 1024 fps (runaway), Wario Ware 954 (as v148t) |
| Digimon (DEV fast) | runaway from the native DISPCNT store (XLNODISPS: 64 fps) |
| Tang Tang 43.1 | one-off (2x2 repeats: 52.8-53.2) |
| Iridion 3D | 28.1-28.3 in v148w and v148y (v148t 30.1): -6 %, open |
| v148z | DISPCNT native store exact-only too; full run queued |

### Play-window check (picrate 0 ROMs; Mac probe snapshots, play keys)

| ROM | Frames 150-1000 | Bench window 1500-1800 | Status |
|---|---|---|---|
| 1942 | PocketNES game menu | plain blue | menu? (render or hang: open) |
| Iridion 3D | logos, title at 1200 | black from ~1300 | menu (possible core hang: open) |
| Chessmaster | board at 700 | board, no move (A does not pick a piece) | menu (script: open) |
| Xploder | "Working.." | same | utility |

playstatus.tsv updated; resdb targets exclude menu/utility. Rule check: a single screenshot cannot show a still game; picrate 0 can.

### v149a: fast-mode runaway root cause

Batman Begins runaway (DEV counters): XLRATES enter=0 runs=1 in the measure window, IRQ passes 0, ~16,700 frames.
fast_line (a stall of up to one line per sync) also ran inside syncs from gba_xl_io, i.e. inside a native run:
the clock moved, the run's budget did not. A native poll loop then passed ~1 line per loop pass and never
left the run to take its IRQ. Fix: gba_fast_inxl (set by gba_xl_io) -> no stall there. The exact-only
restrictions of v148z are removed again.

### v149b: HBlank DMA in VBlank lines — BREAKTHROUGH (compatibility)

Iridion 3D: black screen from frame ~1300. Trace: IRQ handler spins on DMA3CNT bit 31 after
DMA3CNT=0xA4000A50 (HBlank, 32-bit, no repeat) written in VBlank; the core started HBlank DMA only in
lines 0-159. GBATEK (LCD I/O Interrupts and Status): "The H-Blank conditions are generated once per
scanline, including for the 'hidden' scanlines during V-Blank"; the NDS9 DMA table has "Start at H-Blank
(paused during V-Blank)", the GBA table has no such limit. Change: HBlank DMA on every line.

| Check (Mac probe, play keys) | Result |
|---|---|
| Iridion 3D | gameplay (tunnel, ship, HUD), picrate 0 -> 59.1 |
| 1942 (PocketNES) | gameplay (score, planes; BG still garbled), picrate 0 -> 22.2 |
| other 57 ROMs | 42 same state; 15 different state, picture rates equal, all 15 snapshots gameplay |
| jsmolka gba-tests | 8/8 PASS |

### v149b DSi run -> v149c (DMA priority nesting)

v149b on the DSi: 1942 crash PREFETCH_ABORT, 1943 HANG (exact and fast), Jimmy Neutron fast HANG pc=03700ca0.
Probe DMADEPTH: 1942 66, 1943 67 nested DMA levels (old rule: 1): HBlank DMAs started inside the sync of a
running DMA, again and again (DSi stack overflow; the Mac stack holds it). Hardware: a DMA is interrupted
only by a higher-priority channel. v149c: a trigger during a DMA starts at once only for a channel with a
higher priority than every running one; others are held until the running DMAs end. Max depth over 59 ROMs: 2.
Iridion 3D stays fixed (pic 59.1); 1942 back to a blue screen (its "gameplay" needed the unlimited nesting).
Iridion exact on the DSi (v149b): 28.2 -> 54.0 fps.

### Review #10: measurement + sanity + results DB + native rate

| Question | Answer | Action |
|---|---|---|
| Data gap | fast-mode single runs swing (Jimmy 39.7 vs 45.4, Batman 58.6-62.8 between builds) | fast-mode claims under ~10 % need a repeat run |
| Data gap | a full run hid a fast-mode runaway once (v148z: none in the full run, two in the next run) | runaway is fixed at the root (v149a); fast>500 check in every run |
| Tool | probe DMADEPTH caught the DSi-only crash (stack) | check DMADEPTH (all ROMs) after DMA/timing changes |
| Sanity | I/O target done (+14 %); compat fixes gave the biggest single gain (Iridion 28 -> 52 exact) | next: remaining non-play ROMs (1942 blue, Chessmaster script), then translated code (37 %) |
| Native rate (web) | Iridion 3D, NFS U2: reviews only ("high"/"smoother"), no numbers | unverified; picrate stored |

### v149c full run: ITCM overflow -> v149d

v149c, 59 ROMs: exact 59/59 EXACT but 31.24 fps (v148z 33.15) and "stubs not in ITCM for 59 ROMs (ITCM full)":
the DMA priority code was inlined into gba_tick (+676 B) and dma_run (+96 B): __itcm_end 0x7420 (v149b 0x7018 fit).
My short check runs grepped only "^FAST" and hid the warning. v149d: dma_trigger noinline (main RAM), the held-start
path cold (dma_held_run): __itcm_end 0x6ED8 (v148z 0x6F60). Same behaviour as v149c (refs and states unchanged).
Iridion 3D exact on the DSi: 28.2 -> 52.4 fps (v149c).

### v149e: IE/IF/IME accesses in emitted code

The kio routine branches IE/IF/IME (0x200/0x202/0x208) to an emitted path (source:
src/tools/xlasm/irqregs.s; offsets checked by a _Static_assert). It does what xl_io_do
does: budget, pf_live, event-due checks; strh rd<=9 (no IRQ may become pending with I clear,
mem_writes++, epoch++), ldrh, ldr 0x200 (no sync, io_reads). DSi A/B, 8 IRQ-bound ROMs,
two repeats each: v149d 23.20/23.21, v149e 24.91/24.85 (+7.3 %, 8/8 EXACT). Contra +16.1 %,
Van Helsing +13.6 %, ISS +12.8 %, Sword of Mana +8.3 %, Colin +7.1 %, Jimmy +7.0 %.
melonDS GAMES EXACT.

Native-rate review: Super Mario Advance 2, Jimmy Neutron, Frogger's Adventures: no GBA
fps source found -> unverified (no target recorded).

### a9sim: the real arm9.elf on the Mac (new test tool)

src/tools/a9sim (clean-room, ~1,300 lines): ARMv5TE CPU (ARM + Thumb), the DSi memory map
(main RAM + 0x0C mirror, ITCM, NWRAM as RAM), CP15 with the MPU, and an ARM946E-S cache model
(D 4 KB / I 8 KB, 4-way, 32-byte lines, read-allocate, write-back per MPU region). The cache
model reports: an instruction fetch of a line still dirty in the D-cache, a hit on a stale
I-cache line, a DMA read of dirty data, a D-invalidate of dirty data. The I/O needed by the
boot and probe paths (DISPSTAT/VCOUNT, timers, DMA, NDMA, divider, sqrt, IPC FIFO empty).
Replaced at function level: POSIX file calls (to a host folder as the SD card), ARM7
handshake (IPCSync), Wi-Fi (net_*), FIFO sends, IRQ waits, read_dir. No timing model.
Boot: the real crt0 (DSi detection by the 0x0C mirror; arm9i copy via the DSi header field
0x02FFE1C8), main(), the autorun, the probe, the logs. Speed ~70 M ARM9 instructions/s.

- src/tools/a9games.sh: the melonDS gate list (7 games), in parallel: 18 s (melonDS ~17 min).
  v149e and v149f: GAMES EXACT, no hazards.
- src/tools/a9lib.sh: the fastbench library list (same states/keys/refs): v149f 59/59 EXACT
  in 175 s, fast mode 59/59 no crash or hazard in 128 s.
- Negative test: v149b (DSi crash on 1942, DMA nesting): caught in 2 s with the path
  __nw_23 -> gba_write16 -> __io_notify_veneer -> jump to 0x0A68.
melonDS stays as a second check until a9sim has a longer record.

a9sim checks (v149f): the cache model catches both broken test builds (no DC_FlushRange after
translation: FETCH_DIRTY_DCACHE in 3/3 games; no IC_InvalidateRange: STALE_ICACHE in 3/3).
Pitfall found on the way: make did not rebuild after two source edits in the same second
(the "restored" build was still the broken one): compare the ELF md5 with the frozen build.
New a9sim options: -prof (ARM9 instructions per function inside the probe run; translated
code by area: arena / NWRAM tier) and -count sym (calls and callers). Work counter
(instructions per frame) vs DSi fps, v149e -> v149f: Digimon -5.6 % / +5.5 %, DBZ -3.1 / +2.1,
Chessmaster -2.8 / +2.6, DBZ [E] -3.6 / +0.1 (outlier): a screening proxy, the DSi decides.
odsi_crc32 (2-3 % of a probe's instructions): state_crc only, twice per run, outside the
measured window: no bench distortion.

### v149f DSi full run; v149g dropped (measured with a9sim first)

v149f (native DMA starts into EWRAM/IWRAM), DSi 59 ROMs: exact 59/59 EXACT, 33.77 -> 33.90 fps
(Digimon 40.9 -> 43.1, DBZ 39.4 -> 40.3, Chessmaster 30.4 -> 31.1). Fast mode: Wario Ware 97.9 -> 46.6,
DBZ -3.5 fps, Batman 59.2: repeat runs v149e/v149f in progress (a9sim: v149f does 0.8-7.2 % less work
on these four in fast mode, so not extra work).
v149g idea (IRQ return at 0x138 after a native handler: stub HLE instead of run_arm): a9sim work
+-0.0 % on 57 of 59 ROMs. a9sim -count1 bios_irq_hle on Jimmy Neutron showed why: the return is already
in the HLE (95 k calls at 0x138); entries 95 k at 0x18 plus 68 k at 0x128 (entry split in two outer
loop passes). ~227 IRQs per frame; the IRQ round trip (2 xlate_enter + 2-3 stub calls + loop) is
~27 % of Jimmy's ARM9 instructions. Dropped without a DSi run (a9sim screened it in 10 minutes).
Fast-mode repeats (v149e / v149f, 2 runs each): Wario Ware 101.3, 100.1 / 99.0, 99.6 (the 46.6 was a
one-off), DBZ 48.1, 48.1 / 48.5, 48.3, DBZ [E] 50.6, 49.2 / 48.2, 46.7, Batman 62.5, 62.0 / 61.6, 63.1:
no regression beyond the fast-mode spread. v149f ships.
v149g second idea (normal pass after a halt wake unless the halt step reached a limit): exact on
59/59 but a9sim work +0.76 % mean (Jurassic Park 3 +8.4 %, Contra +6.5 %, Van Helsing +5.6 %): dropped.

### v149h-v149m: IRQ path, m4a filter, est cache model, slot cache (DSi verified)

| Build | Change | Mac (a9sim) | DSi |
|---|---|---|---|
| v149h | m4a first-word filter at the xlate_enter call site; m4a CRC miss memory | work -3 % (12 IRQ ROMs) | 24.62 -> 25.31 fps (+2.8 %), 12/12 EXACT |
| v149i | bios_irq_fast (direct IRQ entry/return in C, Thumb -Os, NWRAM) | instr -5 % | +-0 (NWRAM I-cache fills) |
| v149k | bios_irq_fast in ITCM, ARM -O2 | est +5.77 % pred. | 26.10 -> 27.72 (+6.2 %), 12/12 EXACT. Full run: exact 59/59 EXACT 34.79 fps (v149f 33.90); fast 77.8 fps, 49 of 59 >= 59.8 (v149f 47) |
| v149l | slot target cache (hash + free list; stable indices) | est -0.42 %, pred. +1.56 % | 28.60 -> 28.73 (+0.45 %), 10/10 EXACT |
| v149m | spin skip reuse | 28/59 DIFF (skip with brk set) | dropped |

a9sim est model (fit on 24 DSi points): est = instr + 50 I-fill(main) + 25 fill(NWRAM) + 80 D-fill(main).
rms 0.51 % in sample; out of sample v149k: pred +5.77 %, DSi +6.2 %. Instruction count alone: rms 4.13 %.

### v149n: cross-state link crash (v146d-v148u) root cause found

a9sim reproduces it in 54 of 59 ROMs (links on: `make XDEF=-DODSI_XLINK`). Tang Tang crashes 3 frames
after its saved state. New DEV tools: XLTRACE f (state after every xlate_enter: instructions, pc, CPSR,
brk, timing, register hash), XLXCHK (every dtab_x entry = the current block's linked entry).
A/B trace links on vs XLNOXLT: same registers and instruction count at 69141110 (pc 08025590), but
brk = 0 with links on and 1 with links off. Cause: offsetof(gba_t, brk) = 0x16AC. The 12-bit strb
immediate cannot hold it: `0xE5CCB000 | 0x16AC` = strb r11, [r12, #0x6AC]. Both link paths (ARM->Thumb
and Thumb->ARM) never set brk and wrote one byte into another gba_t field. With brk = 0, the ARM
interpreter loop went on and ran the Thumb code as ARM.
Fix: brk through g + 4096 (as the other fields past 4095); _Static_assert on the offset; DEV XL_BADOFF
check in ldr_g / str_g. Links on: 59/59 EXACT (a9sim).
Second problem: links bypass the dispatcher, so their targets never reach TIER_HITS and stay in main
RAM (JP3: arena code 143 -> 229 M est cycles). Fix as v126: dtab_x is filled only with blocks that
cannot move (in the tier, or tier off). est vs v149l: +0.82 % -> +0.22 % mean; instr -1.67 %;
Star Wars -11.3 %, Jimmy Neutron -5.3 %; JP3 +3.8 %, 3 Games +3.3 %. DSi A/B (12 ROMs x 2) queued.
DSi A/B v149l vs links on (v149n_xlink2: both directions, tier rule for dtab_x), 12 ROMs x 2, 12/12 EXACT:
33.32 -> 33.55 (+0.68 %). Star Wars +15.2 % (pred +11.3), Jimmy +2.5, Contra +2.4, Digimon +2.0; JP3 -2.8 (pred -3.8),
3 Games -3.1 (pred -3.3), DBZ [E] -2.3. The per-game predictions hold: the losses are real. Library est for the
variants +0.22 / +0.34 / +0.41 %: links stay OFF in release (make XDEF=-DODSI_XLINK, -DODSI_NOXLA: ARM->Thumb
only). Open: why links raise main-RAM (arena) time in JP3 / spin_check in 3 Games.
v149n release (links off): a9games EXACT, a9lib 59/59 EXACT, est vs v149l -0.004 % (layout +-3 % per game).

### v149n DSi full run; review #9

v149n (links off): exact 59/59 EXACT 34.77 fps (v149k 34.79); fast 77.5 fps, 49 of 59 >= 59.8. main -> db7be5c.
Per game vs v149k: exact -2.7 % (Van Helsing) .. +4.1 % (Crash 2); fast Tang Tang 120 -> 105 (above 60 both).

| Question | Answer | Action |
|---|---|---|
| Data gap | code layout alone moves single games +-3 % (a9sim est, DSi agrees); hides < 1 % changes | pin hot main-RAM code before small A/Bs |
| Sanity | v149l +0.45 % (10 ROMs) not visible in the full run | treat as unproven; layout first |

### 2026-12-12/13: project review, data tools, plan to exact 60 (docs/PLAN_EXACT60.md)

New docs: `docs/RECAP.md`, `KNOWLEDGE.md` (fact IDs), `DATA.md`, `PLAN_EXACT60.md`, `HARDWARE.md`,
`METHODS.md`, `README.md`; tables `docs/data/correlations.md` (`src/tools/correlate.py`), guest work
per ROM `docs/data/demand.tsv` (`src/tools/demand.py`).
a9sim: `A9SIM_WINDOW=n` (count from the n-th frame, = DSi window), `A9SIM_PAGES=1` (fill pages, D-fill
symbols, translated-code D pages, unnamed hot lines), `A9SIM_RFILL` (fills by code region x type),
tier start from `__nwram_end` (was a fixed 0x0370F3A8: `dma_disp` and 6 veneers counted as tier code),
D-fill symbol only inside its size (was: nearest symbol below; `gfields` / `started` took unnamed data).
Main results (v149n, 58 ROMs, window S+120..S+420):

| Measure | Value |
|---|---|
| est vs DSi cycles per guest instruction | r = 0.99; DSi = 1.62 x est (1.48-1.92) |
| ARM9 instructions per guest instruction | 30.3: translated 5.5, ITCM C + stubs 16.7, other C 9.1 |
| translated code | 18.3 est/GI = 5.5 instructions + 12.8 fill cycles (I-fills 65 %) |
| native entries / GI per entry | 206 per frame / 266 (median) |
| chain ends | event due 39 %, region (BIOS etc.) 27 %, no block 18 %, refused first instruction 17 % |
| C per entry (release -prof) | xlate_enter 429, get_block 210, run_thumb+run_arm 372, gba_run 192 instructions |
| warm window churn | 0 evictions; 0-3 tier moves per frame, each a full `slots_evict` scan (1.8 % of est) |

H1, cache replacement (same binary v149o_rel, knob `CACHERR 0/1`, one pass each, 59 ROMs, 59/59 EXACT):
pseudo-random (default, c1 0005307d) 34.82 fps -> round-robin (c1 0005707d, read back in BOOT.LOG) 34.96;
mean +0.48 %, median +0.34 %, 37 up / 17 equal / 5 down (min -0.4 %); Crash 2 +7.3 %, Doom 2 +3.7 %.
Reverse-order repeat (round-robin first) queued. Note: the knob logs "ERR unknown command" after it ran
(missing result message; the c1 value proves the effect).

### v150a: round-robin cache at boot, hot variables in DTCM, offset checker (Mac checks)

Changes: CP15 c1 bit 14 set at boot (BOOT.LOG `CP15 c1=`), 11 hot variables (`jita_m4a_on`, `jita_stats`,
`jita_samp*`, `tier_*`, `tx_entry/exit`, `xl_epoch`, `atab`, `rm_ok`, `gba_dbg_breaks`, `gba_rdirty`,
`started`; 228 B) in DTCM section `.sbss.gbahot`, autorun result message fixed (a known knob logged the
last unknown line's error), `src/tools/offchk.py` in the gate (95 emitted offsets checked).
First build: a9lib 59/59 EXACT but est +12.8 % mean (1943 +99 %, 1942 +85 %, GT Racers +74 %; xlate_enter
and get_block x14). Cause: `started` (1 byte) was linked before `gba_core`, so `gba_core` moved to
0x02FF4008 and `rm_ok` (needs g & 0xFF == 0) turned the written-page marks off: RAM code lost its fast
paths. Fix: `gba_core` in `.sbss.gbacore`, first in `.sbss` (odsi_arm9.ld), aligned(256); TRAPLOG
`XL_RMOFF` when marks are off. Found by the new Mac screen (`a9cmp.py`) before any DSi time.
Fixed v150a (gba_core first, aligned): a9games EXACT, a9lib 59/59 EXACT; est vs v149n -2.45 % mean,
-2.37 % median, 55 better / 3 worse (prediction in PLAN P1.1: -2.2 %). Parts: D-fill main -2.49 % of est,
instructions 0.00 %. Worse: DBZ Taiketsu x2 +3.9 / +5.0 %, Digimon BS2 +1.3 %: I-fills in other C code
(`xl_dma_ok`, `gba_xl_io`, `dma_fast`, `io_write16`; .text moved): layout effect F11 (P0.3).
DTCM: .sbss 0x20E4 (+228 B); ITCM and NWRAM ends unchanged; heap start 0x0208C7A4 (-224 B).
v150b = v150a + PLAN P2.6 (release knob TMKEEP, default 1): a moved ROM block keeps the links into its
old arena copy (valid code until its ring chunk is evicted, then slots_evict unlinks it); RAM blocks
still unlink at the move (SMC). a9games EXACT.
H1 repeat (reverse order, round-robin first, rr1b_v149o): vs pseudo-random rr0 +0.38 % mean (6 ROMs > +1 %,
0 < -1 %); vs the first round-robin pass rr1 -0.10 % mean, median 0.00: the gain repeats. Pass rr0b running.
H1 pass rr0b (pseudo-random, last): 34.70. ABBA result: round-robin vs pseudo-random +0.68 % (rr0b->rr1b),
+0.48 % (rr0->rr1); pseudo-random passes agree (-0.26 %), round-robin passes agree (-0.10 %). Confirmed.
v150b TMKEEP 1 vs 0 (a9lib, same binary, 59/59 EXACT): est -0.91 % mean, median -0.16 %, 25 better /
8 worse (max +2.2 % Chessmaster): instructions -1.19 %, NWRAM fills -0.96 %, but I-fill main +1.79 %
(linked arena copies keep running from main RAM). DSi A/B queued.

### v150b DSi results, v150c (tier-move redirect)

| Run | Mean fps | vs | Change |
|---|---|---|---|
| v150b_k0 (TMKEEP 0 = v150a behavior) | 35.36 | rr1_v149o / rr1b_v149o | +1.27 % / +1.37 % (37 up, 3 down): DTCM variables (P1.1) confirmed |
| v150b_k1 (TMKEEP 1) | 35.44 | v150b_k0 | +0.64 % mean, median 0.00, 16 up / 12 down |

TMKEEP 1 losers on the DSi (Tang Tang -3.0, MMZ4 -2.6, Chessmaster -2.5, Beckham -2.4, JP3 -2.1) are the
ROMs the Mac screen named (+1.3..+2.2 % est, I-fill main from the old arena copies): the model predicts
the direction per ROM.
v150c: TMKEEP 2 (default): the old copy's two link entries jump to the tier copy (4 words rewritten, kept
in a 1024-entry list; tier reset restores them; ring eviction drops them; list full: TMKEEP 1 path).
get_block +28 B ITCM (rd_drop kept in main RAM), +20 KB .bss. a9games EXACT; a9lib 59/59 EXACT both.
Mac est TMKEEP 2 vs 1: -0.46 % mean, median -0.58 %, 31 better / 8 worse; I-fill main -1.70 % of est,
NWRAM fills +0.98 %. First try (256 entries, full list -> full scan): +0.60 % (list full in 23 ROMs).
Worse: Shrek 2 +6.3 %, Justice League +4.8 %: tier 98 % full in TMKEEP 1; TMKEEP 2 moves a few more
blocks -> one tier reset -> xtranslate +11..13 M in the window (tier capacity edge, PLAN P3.2).
DSi A/B v150c_k1 / v150c_k2 running.

### v150d (TIERHITS knob), v150e (tier ring), F38 (Mac)

v150d: release knob `TIERHITS n` (DTCM .sbss, 0 = 64; an initialized DTCM variable moved .sbss to
0x02FF4004, so gba_core lost 252 B to its alignment: not used). a9lib same binary vs 64:

| TIERHITS | Mean est | Median | No reset (base and new) | Reset already at 64 | New reset |
|---|---|---|---|---|---|
| 32 | +0.49 % | -1.11 % | -1.63 % (33) | -2.60 % (12) | +8.12 % (14) |
| 16 | -0.76 % | -1.36 % | -2.22 % (22) | -9.02 % (12) | +4.49 % (25) |

v150e: tier ring (`TIERRESET 0`, default): full tier -> evict the oldest 32 KB chunk ahead (blocks,
redirect records into it, link slots), as the arena ring. a9games EXACT; a9lib same binary vs TIERRESET 1:

| Config | Mean est | Median | Better / worse | ROMs that reset at base |
|---|---|---|---|---|
| ring, 64 | -0.70 % | 0.00 % | 12 / 0 | -3.44 % (12) |
| ring, 32 | +2.49 % | -0.08 % | 29 / 28 | +8.99 % |
| ring, 16 | +13.19 % | +5.94 % | 19 / 36 | +34.4 % |

Ring at 64: no ROM worse. Lower thresholds thrash a FIFO tier (moves 24.9 k -> 45.9 k (32) -> 92.5 k (16);
Mario Kart +74 %): the hot code at 16 does not fit 448 KB. The old reset hid this with its 30 s throttle.
Decision: ring on, TIERHITS 64. A lower threshold needs an eviction that keeps used blocks (next item).
F38: P2.0 closed by code read (no interpreted gap after a budget exit).
DSi: v150c_k1 (TMKEEP 1) 35.47 fps (v150b_k1 35.44: repeat); v150c_k2 running.

### v150c DSi A/B, v150f (640 KB tier: WRAM-A slots 1-3)

DSi v150c same binary: TMKEEP 2 vs 1: +0.34 % mean, median +0.68 %, 22 up / 9 down, 59/59 EXACT
(35.47 -> 35.54). Up: Mario Kart +5.3, Rayman 10th +3.7, Crash XS +3.4, JP3 +2.9, Tang Tang +2.5.
Down: 3 Games in 1 -10.6, Supercampeones -6.9, Justice League -5.4, ISS -4.1, Shrek 2 -3.3.
Repeat of 4 ROMs alone (loser4.txt; k1, k2, k1, k2): 3 Games 55.3 / 55.2 / 55.3 / 55.4, Supercampeones
90.0 / 90.9 / 90.0 / 90.1, Tang Tang 51.8 / 52.7 / 51.7 / 52.8, Mario Kart 26.7 / 27.7 / 26.5 / 27.7:
the two big losses do not repeat (batch-run outliers: their extra time was in swiIntrWait + gba_copy_plain,
not translated code; cause open), the gains repeat. Justice League / Shrek 2: tier-reset edge (v150e).
v150f: the ARM7 clears MBK9 bits 1-3 at boot; the ARM9 maps WRAM-A slots 1-3 at 0x03780000 (MBK1
8d898581 -> 88848081, MBK6 07b03780), pattern test per slot, fallback to 448 KB (log `wram_a=locked/fail`).
Tier 448 -> 640 KB; TIERHITS default 32 with 640 KB (64 without). PC sampler tier buckets 1792 -> 2560.
melonDS DSi: before the ARM7 change `wram_a=locked mbk9=0000000f` (fallback EXACT); after: `wram_a=on`,
FireRed 300 + Lazarus 600 EXACT. a9games EXACT. a9lib vs v150e TIERRESET 1 (= v150d behavior):
est -2.23 % mean, median -1.54 %, 43 better / 10 worse (max +4.9 % Driver 2, Froggers +3.8), 59/59 EXACT;
ROMs that reset before: -7.1 % (Spiderman 3 -14.8, Monster House -12.4, Crash Fusion -12.4).
640 KB experiment (a9sim build) vs 448 KB ring: TIERHITS 64 -0.90 % (0 worse), 32 -2.07 % (49 / 7), 16 +0.17 %.
DSi: v150f and v150f TIERNOA 1 running.

### P0.9 per-line profiles; v150g (hot data placement)

P0.9 (a9sim -profsym, v150f, 59 ROMs, -g build with the same instruction sequences): get_block runs ~72
instructions per call on the found-block path; 10 lines = 87 % (sampler check at entry 13.9 %, set hash
12.5 %, entry/exit 15 %, RAM-block written-page check ~39 %). xlate_enter: no line above 6.5 %; the C chain
step is spread (region check, m4a check, get_block, budget math, link). Line trimming: < 0.5 % est. The
lever is fewer C round trips (P2.1, P2.2, P2.4, P2.5).
D-fill ranking (a9sim A9SIM_PAGES, v150a): named static symbols = 30.2 % of main-RAM D-fills; dtab_a 3.1,
dtab 3.1, thumb_tab 3.0, slot_list 2.2, slot_tgt 1.9, rpgen 1.9, then ~25 small flags/scalars 0.1-0.8 each.
v150g: 25 hot zero-init scalars -> DTCM .sbss.gbahot (+116 B); dtab_a, dtab, rpgen, rec -> NWRAM .nwbss
(new NOLOAD section after the NWRAM code, zeroed in nwcode_init; 9,984 B); thumb_tab, tm_shift,
dma_count_mask -> .nwram.rodata. Tier starts at __nwfree (628 KB). a9games EXACT; melonDS FireRed 300 +
Lazarus 600 EXACT (GBA_NWCODE data=9984, wram_a=on). a9lib vs v150f: est -1.95 % mean, median -1.86 %,
54 better / 2 worse (DBZ Taiketsu +1.0 / +0.5), 59/59 EXACT; D-fill main -2.61 % of est, NWRAM +0.43 %.

### v150f DSi (BREAKTHROUGH), v150h, v150i

DSi v150f vs v150c_k2: +3.31 % mean (35.54 -> 36.74), median +1.92 %, 39 up / 1 down (Driver 2 -7.3 %,
named by the Mac), 59/59 EXACT, ROMs at 60: 3 -> 4 (Rayman 10th 60.7). Spiderman 3 +18.5, Crash Fusion
+15.4, Shrek 2 +14.3, MMZ2 +12.7, Batman Begins +12.4. Split (same binary, TIERNOA 1 = 448 KB ring, 64):
ring + v150c..e parts +0.89 % (35.84); 640 KB tier + threshold 32 +2.38 % (43 up / 5 down).
v150h: 12 more hot scalars to DTCM (wpos, gba_hb_lineend, gba_sync_all, ev_oabs, gba_lnlog*, ...).
a9lib vs v150f: est -2.45 % mean, 55 better / 0 worse. Main-RAM D-fills 96.8 M -> ~67 M (v150a -> h).
v150i: adaptive tier threshold: starts at 32 (640 KB), doubles at each tier ring wrap up to 64, per run
(knob TIERADAPT). Basis: at 32, ROMs with >= 6 evicted chunks +5.6 % est, others -1.8 %. a9lib vs fixed:
-0.47 % mean, 8 better / 0 worse (Mario Kart -10.7, THPS3 -6.4, Colin McRae -3.1, Driver 2 -2.8).
DSi v150i full run queued.

### v150i DSi; measurements for the next step

DSi v150i vs v150f: +2.63 % mean (36.74 -> 37.58), median +2.23 %, 53 up / 3 down (Digimon BS2 -2.7, DBZ
Taiketsu -1.7 / -1.5), 59/59 EXACT, 4 ROMs at 60. Mac predicted -2.9 % est. Mario Kart +15.5, THPS3 +9.5,
Driver 2 +8.4, Colin McRae +7.0, ISS +6.4 (the adaptive threshold). Session total: 34.82 (v149o rr0) ->
37.58 fps mean (+7.9 %).
Measured (v150i, DEV + IPROF a9lib, window = DSi measure window):
- Interpreted guest instructions: 3.4 % of all (after a break 0.8 %, after a native exit 0.5 %, other
  2.1 %; Xploder alone 24.4 M of 28.3 M "other").
- Translator calls per ROM-frame, median ROM: 169 calls; ends: budget 68, noblock 15, n0 12, region 2
  (IRQ-heavy ROMs: region 190-220). P2.1 (no C round trip at budget ends) is ~1.5 % est on the median ROM.
- Xploder (5.8 fps): 99 % interpreted. strlen loop at 0x0800254e reads the ROM mirror 0x0B3Cxxxx past the
  ROM end (open bus); the translated load misses every iteration (GBA_XL_MISSAT).
- I-cache line use (a9sim A9SIM_ILINE, words executed per fetched 8-word line): tier 5.83 (73 %), arena
  6.17 (77 %), C code 5.31 (66 %). Hot/cold layout of emitted code: at most ~25 % fewer translated I-fills.

### v151a-f (2026-12-13)

| Build | Change | Mac est | DSi mean | EXACT |
|---|---|---|---|---|
| v151a | GBA IWRAM in NWRAM (split page marks) | -0.90 % | 37.73 (+0.69 %) | 59/59 |
| v151b | native Game Pak WS1/WS2 loads (xl_io.s filter) | -1.66 % | 38.52 (+6.22 %) | 59/59 |
| v151c-e | get_block page check; chain-loop tests; fast mode removed | -2.2 % | 39.23 (+1.95 %) | 59/59 |
| v151f | interpreter events: brk only for outer-pass work | +0.65 % | rejected | - |

Xploder 5.8 -> 24.3 fps (Mac predicted 4.2x). Fast mode is removed (owner's decision): menu, governor,
per-line hook, settings key, probe flags; autorun FAST ON/OFF and GOV are ignored.
a9sim: odsi_crc32 runs natively (the end-of-run state CRC was in the window, up to 8 % of est).
Near-60 ROMs: 25-35 % of their time is idle-wait machinery (PLAN P4b); next: wake-event predictor.
ITCM: the emitted stubs sit at the ITCM end (~0xBC B free); +0x144 B pushed them to main RAM (+7 % est).

### v151g-j (2026-12-13): lazy timer IRQs, ring eviction fix

| Build | Change | Mac est | DSi mean | at 60 | EXACT |
|---|---|---|---|---|---|
| v151e_r2 | repeat of v151e (noise) | - | 39.24 (+0.04 %) | 4 | 59/59 |
| v151g | timer IRQ with its IE bit off: no event (IF set at the next tick; native IF access to C) | -3.7 % | 41.55 (58 ROMs) | 7 | 58 + 1 crash |
| v151h | lazy mask at IE / timer writes and state load (not per event) | -4.1 % | - | - | sim 59/59 |
| v151i | cascaded IRQ timer: only its own overflow is an event | -0.9 % vs h | 42.54 (+8.4 %) | 8 | 59/59 |
| v151j | ring eviction grows to a straddling block's end | +0.27 % | running | | sim 59/59 |

DSi: Iridion 56.9 -> 92.6, 3 Games 58.0 -> 96.5, CT SF 57.3 -> 84.4, Tang Tang 54.6 -> 72.9, Spiderman 3
+31 %, THPS3 +28 %, Crash Bandicoot +24 %. Sim predicts DSi fps per ROM: v151g mean error +0.2 %, none over 8 %.
m4a mixer (gba_m4a_fast, m4a_core2) moved ITCM -> NWRAM (not run in any library ROM): 1.8 KB ITCM for stubs.
Crash: v151g DBZ Taiketsu [E] (DSi, once): wild jump into the NWRAM load copy. Reproduced in a9sim with
TIERHITS 8 (NFSU2): a block that runs past a ring chunk end was evicted, but links to its entry (past the
chunk: ARM entries are at the block end) stayed; the body was overwritten later. Fix in ensure_room and
tier_room (A/B knob XLEVOLD). a9sim tools added: fatal code dumps, branch trail with sources and lr,
A9SIM_WATCHW (write watch), A9SIM_TRACE (call log), A9SIM_ENTERW (entries into a range), A9SIM_DUMPAT.
fastbench.sh: stops when the last ROM's row is in (a crashed ROM has no row; it waited 90 min).

### v151k-l (2026-12-13): dynamic-exit tables

DEV a9lib: 98 % of the dispatcher's Thumb dynamic relinks (returns) found another pc in dtab (256 entries,
(pc >> 2) & 255): Spiderman 3 34 k / 300 frames, MMZ4 14 k, THPS3 11 k. A hashed index alone: +0.3 % est
(capacity, not the index). 1024 entries alone: +0.7 % est: hits through the shared table do not count tier
hits, so hot code stayed in main RAM (Spiderman arena +88 M est, tier -42 M).
v151k: 1024 entries, index ((pc ^ pc >> 11) >> 1) & 1023, only blocks that will not move (tier, SMC) go in
the table: sim -1.57 % mean, 41 better; THPS3 / Mario Kart +5 % (more tier moves: ring churn). DSi quick
(14 ROMs): 14/14 EXACT, +2.2 %; Crash Bandicoot 56.6 -> 61.0 (9 ROMs at 60), Spiderman 3 +6.2 %, CT SF +7.8 %.
v151l (rejected): the same for dtab_a (ARM dynamic exits; 1942 53 k collisions / 300 frames): +0.44 % est
without the tier rule, +0.50 % with it.
DSi v151j full: 59/59 EXACT, 42.49 fps (v151i 42.54), 8 at 60; main = v151j.

### v151m-o (2026-12-13): I-cache footprint, ITCM placement

a9sim A9SIM_IFOOT: code touched per frame is 2.4 k-9 k I-lines (75-290 KB; the I-cache holds 256): each
line is filled about twice per frame. Tier lines are 74 % used (5.9 of 8 words): cold stubs are not the
waste; the long tail is (MMZ4: top 64 lines = 59 % of tier instructions, 4096 lines for 95 %).
v151m (rejected): tier_room scans a list of tier blocks: +0.12 %.
v151n: dma_trigger (main RAM), xl_pending, xl_cpsr_changed, odsi_xl_io (NWRAM) to ITCM (release, +600 B,
1284 B left): sim -1.44 % mean, 52 better; DSi quick 14/14 EXACT, +1.78 %.
v151o (rejected): hb_dist out of ITCM (profile 0.01 %, but it was inlined: the profile hid its cost) +
gba_read32 out + ln_build_old in: +8.7 %.
DSi v151k full: 59/59 EXACT, 43.29 fps (+1.9 %), 11 at 60, median 36.3; main = v151k.
Median band (ROMs 23-37): 5 of 15 run HBlank IRQs (~230 per frame: Justice League, Van Helsing, Contra,
Jimmy Neutron, Prehistorik Man): per IRQ ~1.4 CPSR exits + 0.7 ARM dynamic exits through the dispatcher;
Justice League xlate_enter + get_block 19 % of est (get_block: atab D-miss on 25 % of its cost).

### v151p-s (2026-12-13): IRQ round trips, event cache

DEV top exit pcs (Justice League, 69 k HBlank IRQs per 300 frames): per IRQ 3 dispatcher round trips:
CPSR exit into the handler, CPSR exit at the handler's MSR (mode switch), ARM dynamic exit to 0x138.
v151p: MSR CPSR in a block calls xl_msr_go; no T change and no IRQ takeable: registers and flags back
from g, sequential link to pc + 4. Sim -0.93 %; DSi full 59/59 EXACT, 44.36 fps (+2.5 %), median 37.7,
12 at 60; Contra 39.4 -> 43.4. main = v151p.
v151q (rejected): BIOS IRQ return (0x138) inside the xlate_enter chain. The handler's I/O syncs set brk
(gba_run clears it at its loop top after its checks: the same checks needed). Taken on ~all returns, but
-0.28 % only (gba_run -7 M est, xlate_enter +10 M, get_block +3 M: the interrupted pc is usually inside a
block); with jit_resume's xl_want filter +1.02 % (a second xl_want call per return counts twice).
v151r: io_write16 clears the next-event cache only for DMA controls (0xBA + 12 n) and SOUNDCNT_H / X, not
DMA addresses / counts, SOUNDCNT_L, bias (event_dist_full reads dma_dst latched at enable). DBZ
Taiketsu: 524 recomputes per frame. Sim -0.18 % (instructions -0.68 %; the rest is I-cache layout).
v151s (rejected): known m4a mixer pc instead of the IWRAM word test: no change (m4a_o is 0 there).
Calls per frame (a9sim, Jimmy Neutron): xlate_enter 361 x 428 instructions (~4 chain steps per call,
~100 instructions per step), get_block 908 x 89 (RAM page checks ~35), event_dist_full 327 x 252,
gba_tick 501 x 182, bios_irq_fast 616 x 103.

### v151t-w (2026-12-13): DMA re-arm, IRQ return, DMA event cache

Review (3 runs since v151k): sim est vs DSi v151p -> v151r on 45 ROMs < 57 fps: mean error -0.04 %, SD 0.73 %.
DEV v151r (Jimmy Neutron, Chessmaster): Chessmaster's sound IRQ re-arms DMA1/2 (FIFO timing, no repeat)
~68 times per frame; native code refused every non-immediate DMA enable (interpreter round trip each).
v151t: xl_dma_ok takes a VBlank / HBlank / FIFO enable when gba_ev_probe_dmac (event_dist_full with the new
control and latched destination, state restored) is not earlier than g->next_event. First version: Driver 2
not EXACT. Cause: HBlank DMA runs in VBlank lines too (gba_tick, v149b), but hb_dist does not count those
HBlank starts as events; native code stores the enable before the not-yet-ticked cycles, so the DMA ran in
them. Fix: the probe counts HBlank on all lines for timing 2. Chessmaster sim -10.6 %.
v151u: the BIOS IRQ return (0x138) inside xlate_enter (as bios_irq_fast). Alone mixed (same-binary DEV
A/B -0.23 %: Stuntman / GTA -4.5 %, Jimmy Neutron +2.9 %: its returns go to swi 4 IntrWait, no block).
v151v: io_write16 and dma_run keep the next-event cache for immediate / VBlank DMA (only enabled HBlank /
FIFO channels are event inputs). IRQ ROMs -1 %.
a9lib 59/59 EXACT, est -1.26 % vs v151r. DSi quick 14/14 EXACT 60.81 (+1.4 %); DSi full 59/59 EXACT,
44.85 fps (+0.8 %), median 37.8 -> 38.6, 11 at 60 (Eragon 60.1 -> 59.4). Chessmaster 35.9 -> 40.3,
DBZ Taiketsu +3.5, Stuntman +2.4. main = v151v (1aaa6a4).
v151w (rejected): IRQ return only when the return pc has a block: DEV A/B -0.07 %, release +0.42 % (layout).
Findings: Mario Golf (58.3) 19 % run_arm = IWRAM ARM renderer that patches its own instructions and starts
DMA3 by STM to I/O (SMC -> interpreter). Doom 2: IWRAM ARM keys bad=9 (SMC limit), 77 k chain ends.
I-fill from NWRAM = 16 % of est (mean); Jimmy Neutron tier lines 86.7 % used (exec-weighted): packing
cold exits gains <= ~2 %. Hot emitted code is tight; MUL timing costs 5 host instructions per MUL.


### v152a-d (2026-12-14): review fixes (REVIEW_FINDINGS, Astra)
v152a (740e7af): E1, E2, E4, E6, E7 (a9lib 59/59 EXACT, est mean -0.01 %).
v152b: E5 (store into the running block through a RAM mirror): mirror fold + self-store check in the
IWRAM / EWRAM stub paths only (Astra's always-on fold: est +1.50 %, instructions +0.54 %; this form:
instructions -0.06 %). Warm main-RAM functions (xl_dma_ok, tier_room, slot_note, xl_dyn_fill,
gba_ev_probe_dmac) pinned at their v152a cache sets (ld script). a9sim: A9SIM_FILLFN=n (I-fills per function).
v152c: R1 (.sav via .sav.new / .sav.old, recovery at load, odd sizes still load; failed write: retry
after 600 quiet frames, reason save_write_failed), R2 (autorun continuation removed when RUN returns),
M1 (join contract), D1 (IPROF = DEV, gba_run in main RAM), L1 + S1 (ARCHITECTURE: trust model of the link).
v152d: E3. Option (a) (VBlank-line HBlanks as events while HBlank DMA is on = HBALL) changes 6 refs and
costs +1.61 % est (MMZ2/3 +11.7 %, 1942 +9.3 %): rejected. Option (b): g->hbl_lazy (set by hb_dist in its
lazy branch); native no-sync I/O (xl_io_do gate, KEYINPUT / VCOUNT asm flag test, irqregs via the
irq_lazy halfword) leaves when the next VBlank-line HBlank start lies in the pending cycles (xl_hbl_lim).
Reference model unchanged: a9lib 59/59 EXACT with the old refs; edges.sh 5/5, check.sh, hwtests 8/8,
xlasm 132 words, DEV EDGE equal. est vs v152a +1.48 % (instructions +0.02 %): layout only (gba_xl_io
+0x88 moves NWRAM code +0x80; main-RAM shifts). Pad sweep after the hot area (0x100-0x700): all worse
than pad 0. NEXT: layout pass (gate inside xl_pending tail: device_logs/wip/v152e_gate_in_xl_pending_full.diff,
keeps gba_xl_io 0xb2c but __itcm_end 0x01006fa8 crosses the stub base), then DSi quick/full runs.
GNU Make 3.81: 1-second mtimes; delete the ELF before relinking in loops (ld script edits).

### v152e (2026-12-14): E3 gate out of gba_xl_io, E5 mirror pc, layout pass, boot9 stub out of ITCM
- E3 gate: `odsi_xl_io` (xl_io.s) calls `gba_xl_io_hbl` (main RAM, warm) while `g->hbl_lazy` is set.
  `gba_xl_io` (NWRAM) is back to its v152a size, so no NWRAM function moves (0 of 77).
- E5: `src_ptr` gives no source for a RAM pc with mirror bits. A block entered at a mirror address
  is not translated, so `xl_lo` / `xl_hi` are always canonical (the stub checks compare canonical
  addresses). Block lookup uses the full key, so a mirror pc never finds a canonical block. No size change.
- Layout:
  - `save_flush` noinline (R1 had inlined it into `on_frame_body`: past its hot slot, +0x60 for all
    later hot functions).
  - New `src/tools/warmpin.py`: pins warm main-RAM functions (A9SIM_FILLFN >= 20000 I-fills in the
    v152a library run, plus the functions that start in their last cache line) at their v152a
    address mod 2 KB. 74 functions. `--check build.elf` reports moved pins.
  - Cold area start pinned at mod 2 KB = 0x4d8: the main-RAM veneers keep their v152a sets.
- boot9_stub (NDS boot, 0x234 bytes) is linked in main RAM (`.boot9`) and copied into ITCM before
  the jump. `__itcm_end` 0x01006fa0 -> 0x01006db0; free ITCM after the stubs 68 -> 476 bytes.
  E5 had made the stubs 80 bytes larger, so hot blocks no longer fitted in ITCM: Super Monkey Ball
  arena instructions 15.6 M -> 20.2 M. Now 15.6 M again.
  melonDS (DSi mode): `RUN` of an OpenDSi copy starts it (menu shows, same as ec5caf0; the copy sees
  no SD card in melonDS in both builds). The DSi deploy path (REBOOT = hard reset) does not use the stub.
- est vs v152a, step by step: asm gate +0.91 %, warm pins +0.82 %, boot9 out of ITCM +0.61 %,
  last-line pins +0.36 % (median +0.16 %). vs v152d (ec5caf0): -1.09 % (41 better, 3 worse).
  Rest: E3 on HBlank-DMA games (MMZ2/3/4, DKC2, Shrek 2: +1.4..2.5 % each, measured with the flag
  forced off), E5 instructions, and the NWRAM veneer order (set by ld; changes between builds).
- Checks: a9lib 59/59 EXACT, edges.sh 5/5, check.sh OK, hwtests 8/8, xlasm 132 words, DEV EDGE
  equal (jit 0/1), IPROF link, release rebuild byte-identical.
DSi v152e (d962d70): quick 14/14 EXACT 60.72 (v151v 60.81, -0.15 %); full 59/59 EXACT 44.81 fps
(v151v 44.85, -0.09 %: noise), median 38.6 -> 38.8, 11 at 60. E3 cost as predicted: MMZ4 -2.6, MMBN2 -2.4,
DKC2 -2.0, MMZ3 -1.9, Shrek 2 -1.8 %; DBZ Taiketsu +1.2 / +2.1, Digimon BS2 +1.3. main = v152e.
3-run review (v151v -> v152e, 45 ROMs < 57 fps): sim predicts -0.43 %, DSi -0.25 %; error mean +0.18 %,
SD 1.06 % (last review 0.73 %). Outliers > 2 %: ISS -3.5 (sim +1.3, DSi -2.2: A/B repeat open), Prehistorik
+2.6, Froggers +2.4, 1942 +2.3, DBZ [E] +2.1. resdb: runs v152e_q, v152e_full; findings added.

## v153a-d: dispatcher diet (2026-12-14)

Search for a large exact gain. The study: gap-weighted ARM9 shares (v153a3 sim): translated 38.2, dispatch 11.1,
stubs 10.0, interp 5.0, events 3.7, video 3.4, translate 2.2, idle 1.6 %. IRQ-heavy games: dispatch 16-23 %.
Model of a lean round trip: -7 to -8 %. Measured steps:

| Step | Change | a9lib | est, gap-weighted | Status |
|---|---|---|---|---|
| v153a | Thumb IntrWait / VBlankIntrWait (swi 4/5) at the pc of the last IRQ return: `gba_xl_swiwait` (NWTAIL) in the chain, no interpreter trip | 59/59 | -0.127 % (same-binary A/B; Contra -2.2, JP3 -1.7, SoM -1.4, Jimmy -1.3) | kept |
| v153b | Lean release copy of `xlate_enter` (link state in a struct) | 5/5 | 0 % (GCC scalarizes it the same way) | reverted |
| v153c | `get_block`: sample test first, tier fields first, one-page write check without a loop | 59/59 | get_block -10..-15 % instructions (JL 162k -> 137k / frame); small overall | kept |
| v153d | Idle lane: a straight Thumb polling loop on RAM skips scanline events that leave no IRQ, write or frame change | 59/59 | +0.026 % (same-binary A/B; Prehistorik +3.2, Froggers +3.1, SMA2 +2.3; MMZ3/4 -2.6, DKC2 -2.8) | reverted |

Conclusion: polish of the C dispatcher does not give a large gain. Next: structural changes (handoff to an
external agent on branch `astra`, breakthrough = -3 % gap-weighted, same-binary A/B, 59/59 exact).
Tools: a9sim `A9SIM_POKE=sym=v` (release globals: same-binary A/B, no layout noise); `src/tools/a9ab.sh`
(gate + A/B), `src/tools/a9gap.py` (per-game and gap-weighted compare); a9lib.sh default 1/5 of the cores
at nice 10 (about 50 % of the Mac CPU stays free; one 59-game run about 10 min).
