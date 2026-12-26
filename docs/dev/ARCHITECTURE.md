# Architecture

Target: Nintendo DSi and DSi XL (ARM9 133 MHz, ARM7 33 MHz, 16 MB RAM).

## 1. Whose code

| Part | Origin |
|---|---|
| Loader, GBA core and translator, DS card engine, user interface, crash handler, watchdog, developer link | OpenDSi |
| SD card driver (changed), file system, interrupts, Wi-Fi driver (DSWiFi, changed, + lwIP), start code, ndstool | [BlocksDS](https://blocksds.skylyrac.net/) |

OpenDSi is written from public hardware documents (GBATEK, ARM manuals). It has no code from other loaders or emulators.
There are no rules for single games: functions are found by what they do, never by the title.

## 2. System Map

```
 ┌──────────────── ARM9 (main) ────────────────┐   FIFO    ┌──────── ARM7 ────────┐
 │ main.c       console UI, file list, autorun │ ───────>  │ main.c  input, RTC,  │
 │ nds_loader.c header check, stage, DLDI,     │           │   Wi-Fi, heartbeat,  │
 │              handoff                        │ <── mbox ─│   crash record       │
 │ boot9 stub   (ITCM) copy + jump             │           │ boot7.s (VRAM C)     │
 │ gba.c        GBA check + memory plan        │           │   copy + jump        │
 │ crash.c      exceptions, watchdog           │           └──────────────────────┘
 │ hang.s       hang reporter entry            │
 │ telemetry.c  logs + screen state            │──> SD: /OpenDSi/logs/*.LOG
 │ net.c        Wi-Fi debug link              │──> TCP to Mac:7777
 │ update.c     updates from GitHub         │──> updater/ (module in the .nds file: TLS, signature)
 └─────────────────────────────────────────────┘
```

## 3. Memory Map

```
DSi mode (16 MB main RAM)
0x02000000 ┬ OpenDSi ARM9 code + data
           │ heap (grows up; main() caps it at the mailbox; the .nds loader
           │ refuses if it is above 0x02A00000 at load time)
0x02A00000 ┼ STAGE WINDOW (4.5 MB): header 4K | argv 256 | arm9 | arm9i | arm7 | arm7i
0x02E80000 ┼ ARM7 TWL area (BlocksDS)
0x02F80000 ┼ MAILBOX (odsi_mbox_t). The command line is in the stage window (header + 0x1000).
0x02FF4000 ┼ ARM9 DTCM (stack)  -- loader refuses targets here
0x02FFE000 ┼ DSi header copy (0x1000)
0x02FFFD90 ┼ BIOS exception save area (SPSR, R12, LR)
0x02FFFE00 ┴ NDS header copy (0x170), argv block at 0x02FFFE70

DS mode (4 MB, emulator tests): stage 0x02200000-0x02380000, mailbox 0x023F0000.
```

## 4. Boot Handoff

```
ARM9 main            ARM9 ITCM stub              mbox.state   ARM7 VRAM stub
---------            --------------              ----------   --------------
stage bins, map VRAM C to ARM7, WRAMCNT=3
FIFO BOOT  ──────────────────────────────────────────────────>  enter stub
wait state==1   <──────────────────────────────── 1 ─────────  IRQ off
                     IRQ off, D-cache clean, MPU off
                     state=4 ──────────────────── 4 ────────>  copy arm7 (+7i)
                     copy arm9 (+9i), headers, argv
                     wait state==2 <───────────── 2 ─────────  copied
                     state=3 ──────────────────── 3 ────────>  bx arm7 entry
                     bx arm9 entry
```

The stub in ITCM makes no calls into main RAM (checked in the disassembly).
The stub is linked in main RAM (section `.boot9`) and copied into the free ITCM
after `__itcm_end` just before the jump. It has no calls and no absolute code addresses, so it
runs at any address. Its ITCM space goes to the translator (stubs and hot blocks).

## 5. Loader Rules

| Check | Fail reason in BOOT.LOG |
|---|---|
| Header CRC16 (0x15E) | `header_crc_mismatch` |
| Secure area encrypted | `secure_area_encrypted_no_decryptor` |
| DSi modcrypt flag | `modcrypt_area_not_supported` |
| DSi-only ROM in DS mode | `dsi_only_rom_in_ds_mode` |
| Destination outside RAM or in DTCM | `outside_ram`, `overlaps_opendsi_dtcm` |
| Binaries overlap stage window or mailbox | `<bin>_overlaps_stage_window`, `binary_overlaps_mailbox` |
| ARM7 does not answer in 2 s | `arm7_did_not_enter_stub` |

### Commercial DS games

A game expects its cartridge. OpenDSi changes the copy in RAM; the file on the SD card stays as it is.

1. `nds_patch.c` finds the card functions in the game's code by the registers and commands they use.
2. These functions then call two small engines (`src/cardeng/`): `eng9.c` gives 512-byte pages from a cache in the upper RAM,
   `eng7.c` reads missing blocks from the SD card and plays the save chip.
3. The save goes to `<game>.sav` next to the game.

The game keeps its 4 MB of RAM. The extra memory of the DSi holds the engines and the cache.

### Loading time

"About 2× faster than a cartridge" is a calculation, not a stopwatch test. We recorded all reads at the start of 153 DS games.
For each loading (at least 200 KB, with short pauses between the reads) we added the work of the game and the time of the reads:

- SD card: timing measured on a DSi. A read starts after 0.39 ms and needs 0.062 ms for each 512 bytes.
- Cartridge: 0.32 ms for each 512 bytes, the speed that one game sets. Other games can set a different speed.

In the middle case a loading takes 33 to 52 % of the cartridge time. The value depends on the pause that ends a loading (20 to 100 ms).
Long loadings with much work for the processor gain less: all loadings together take 73 to 83 % of the cartridge time. A slow SD card gains less too.

## 6. GBA Module

```
open -> header (0x96, complement) -> save tag scan -> memory plan (translator first, then ROM cache)
     -> run on its own 32 KB stack: interpreter + block translator (exact)
     -> per GBA frame: picture -> DS 2D engine, sound -> DS channels, buttons, .sav, frame lock
```

### 6.1 Core (src/gbacore, clean-room, from GBATEK)

| Part | Design |
|---|---|
| CPU | ARM7TDMI interpreter (ARM + Thumb), HLE BIOS; Thumb: computed-goto dispatch, threaded sequential tail, event countdown in a register |
| State | core struct (regs, I/O, PAL, OAM, page table, translator hotness filter) in **DTCM**; IWRAM in DSi NWRAM (IW_NWRAM; main RAM if NWRAM is not free); EWRAM/VRAM/save in main RAM |
| Timing | events only (HBlank/line/timer/DMA as needed); the core batches cycles to the next event (event cache shared with the translator); I/O helpers either reproduce a synchronized access or return to the interpreter |
| Spin skip | identical loop state + no write/event: whole iterations skipped up to the next (observable) event |
| DMA | DMA into display registers (0x08-0x55) skips the event sync (state-neutral, verified) |
| Sound | Direct Sound FIFO A/B (32 bytes), timer-driven playback, sound DMA refill (special timing) |
| Saves | save type from the ROM tag (Flash 128/64 KB, SRAM, serial EEPROM: 8 KB slot, 512-byte chips use its start); 8-bit save bus semantics; the .sav is replaced through .sav.new / .sav.old, never truncated in place |
| Input | KEYINPUT from `g->keys` (frontend) |
| Accuracy | jsmolka gba-tests: arm, thumb, memory, bios, flash128, flash64, sram, none pass |

### 6.2 Block translator (src/arm9/source/xlate.c, DSi only)

| Part | Design |
|---|---|
| Front ends | ARM and Thumb, from RAM and ROM; one record per instruction: an equivalent ARM instruction or a special kind (PUSH/POP/LDM/STM via one range check, BL pair, ROM literal as constant) |
| Registers | ARM blocks: the 10 most used GBA registers in host r0-r9; Thumb blocks: fixed map r0-r7 -> r0-r7, SP -> r8, LR -> r9, shared entry/exit; r10 = counts, r11/lr scratch, r12 = g |
| Flags | GBA NZCV in the host CPSR (the ARM9 computes the same flags for every translated instruction) |
| Memory | stubs (in free ITCM) map IWRAM, EWRAM and loaded ROM pages, flags kept; selected video, save and I/O accesses are handled in the stubs or by `gba_xl_io`; anything else exits before the instruction. A store into the running block's own code (also through a RAM mirror) exits before the store. Code at a RAM mirror address is not translated, so the block range is canonical |
| Timing | extra cycles as the interpreter; a sequential run can pass an event deadline, taken exits and I/O checks keep the interpreter's synchronization points; loops check the budget at backward branches without touching the flags (computed jump) |
| Hook | after taken branches (Thumb incl. short backward ones, ARM into RAM) and `jit_resume` after interpreter breaks; a 1 KB tagged hotness filter in DTCM keeps the hook to one byte load per branch |
| Code memory | 2 MB FIFO ring in main RAM: the oldest 64 KB chunk is evicted (all blocks that overlap it are forgotten); hot blocks move to a tier in NWRAM; 8 K-slot block table; translator memory is allocated before the ROM cache |
| RAM code | page marks and generations skip the source compare when no store touched the page; else source words compared at entry; changed code uses a saved variant or is translated again (a periodic sweep can clear refusals) |

**Exact.** The interpreter is the reference: the translator must give the same state of the machine, bit for bit. Every build is
checked against reference runs of many games before it is used.

**Code layout.** The DSi has very small caches, so the place of hot code in memory changes the speed. The linker script
`src/arm9/ld/odsi_arm9.ld` gives hot functions fixed places. Large changes can need new places.

<a id="research"></a>
**Research.** Each paper describes a method that OpenDSi uses. The code is our own; a paper can use the method in another way or on other hardware.

| Method in OpenDSi | Paper |
|---|---|
| GBA condition flags live in the ARM9 condition flags, also across linked blocks | James Yen, Jiarui Wang, Zhixiang Wei, Zhibai Huang, Ziyang Zhang, Yicheng Gu, Senhao Yu, Chen Chen, Yun Wang, Xingzi Yu, Hao Wang, Zhengwei Qi: [RISCing It All: Accelerating Binary Translation Using Software-Only Validated Flag Speculation](https://doi.org/10.1109/tmc.2026.3718184), 2026 |
| Two levels: an interpreter and a fast translator with a switch between them; fixed registers for the state; one-entry inline caches at computed jumps | Haoran Xu, Fredrik Kjolstad: [Deegen: A JIT-Capable VM Generator for Dynamic Languages](https://doi.org/10.1145/3798246), 2026 |
| A standard library routine of the guest (the mixer of the usual GBA sound engine) runs as a native version | Xiongchuan Tan, Yang Liu, Sebastien Chevalier, Yangyu Chen, Xiaoyi Liu, Haohuan Fu: [Practical and Efficient x86-64 Emulation on RISC-V](https://doi.org/10.1145/3767295.3803574), 2026 |
| Fewer switches from translated code to helper functions; registers and flags stay in place in the memory stubs | Jinhu Jiang, Chaoyi Liang, Rongchao Dong, Zhaohui Yang, Zhongjun Zhou, Wenwen Wang, Pen-Chung Yew, Weihua Zhang: [A System-Level Dynamic Binary Translator Using Automatically-Learned Translation Rules](https://doi.org/10.1109/cgo57630.2024.10444850), 2024 |
| Measured hot functions get their place in memory at link time | Han Shen, Krzysztof Pszeniczny, Rahman Lavaee, Snehasish Kumar, Sriraman Tallam, Xinliang David Li: [Propeller: A Profile Guided, Relinking Optimizer for Warehouse-Scale Applications](https://doi.org/10.1145/3575693.3575727), 2023 |
| Code memory in parts: hot blocks and their helpers stay in reach of one direct branch (±32 MB), small veneers do the rest | Tim Hartley, Foivos S. Zakkak, Andy Nisbet, Christos Kotselidis, Mikel Luján: [Just-In-Time Compilation on ARM—A Closer Look at Call-Site Code Consistency](https://doi.org/10.1145/3546568), 2022 |
| The interpreter is the reference for the translator: both must give the same result | Guillermo Polito, Stéphane Ducasse, Pablo Tesone: [Interpreter-Guided Differential JIT Compiler Unit Testing](https://doi.org/10.1145/3519939.3523457), 2022 |
| What earlier runs learned is used again: the list of the used blocks of each game is kept on the SD card, and the next start translates them ahead of time (the list is saved, not the translated code) | Guilherme Ottoni, Bin Liu: [HHVM Jump-Start: Boosting Both Warmup and Steady-State Performance at Scale](https://doi.org/10.1109/cgo51591.2021.9370314), 2021 |
| Translated code in levels by heat: main RAM, then NWRAM, then ITCM | Fei Deng, Feng Gao, Yuanqiang Yan, Wei Zou: [Research on CodeCache Management Strategy Based on Code Heat in Dynamic Binary Translator](https://doi.org/10.1109/qrs-c.2018.00117), 2018 |
| Hash tables from the target of a computed jump to its translated code | Amanieu d'Antras, Cosmin Gorgovan, Jim Garside, Mikel Luján: [Optimizing Indirect Branches in Dynamic Binary Translators](https://doi.org/10.1145/2866573), 2016 |
| Translated code runs from the small fast on-chip memories (NWRAM, ITCM) | José A. Baiocchi, Bruce R. Childers, Jack W. Davidson, Jason D. Hiser: [Enabling Dynamic Binary Translation in Embedded Systems with Scratchpad Memory](https://doi.org/10.1145/2362336.2399178), 2012 |
| Code memory with a fixed size; the oldest part is removed in one large piece | Kim Hazelwood, Michael D. Smith: [Managing Bounded Code Caches in Dynamic Binary Optimization Systems](https://doi.org/10.1145/1162690.1162692), 2006 |
| Code that changes itself: the source is compared before a block runs, and immediates that a game patches often are loaded from the guest code at run time | James C. Dehnert, Brian K. Grant, John P. Banning, Richard Johnson, Thomas Kistler, Alexander Klaiber, Jim Mattson: [The Transmeta Code Morphing Software: Using Speculation, Recovery, and Adaptive Retranslation to Address Real-Life Challenges](https://doi.org/10.1109/cgo.2003.1191529), 2003 |

### 6.3 Frontend (src/arm9/source: gba_run.c, gba_video.c, gba_audio.c)

| Part | Design |
|---|---|
| Picture | tile modes 0-2 on DS engine A: changed 1 KB VRAM blocks (core dirty bits), palette, OAM and translated registers; staged and applied in the DS VBlank IRQ; 240x160 centered, black bars (VCount IRQ master brightness); bitmap modes: software renderer |
| Sound | played FIFO bytes -> two 8 KB rings -> DS channels 0/1 (ARM7 via mailbox); pitch = GBA rate; the emulator refills the buffer by skipping the VBlank wait for early frames (audio-driven pacing) |
| Pacing | one GBA frame per DS VBlank: early = sleep (`cothread_yield_irq`), late = no wait, no catch-up |
| Play mode | DS buttons -> KEYINPUT; exit L+R+START+SELECT; `<rom>.sav` loaded, written after 60 quiet frames and at exit (only if the CRC changed); Wi-Fi radio off while a game runs |
| Stack | the run uses a 32 KB main-RAM stack (DMA -> I/O -> event recursion needs 9.2 KB; the DTCM stack has 8.6 KB) |
| Logging | deferred during runs, flushed once per frame (no SD writes from deep core callbacks) |

**Wi-Fi rule.** A Wi-Fi transfer inside an SD card transfer stopped the ARM7 in our tests. So they take turns: the changed DSWiFi
(`third_party/dswifi_ipv4/arm7_safe.patch`) asks `wifi_twl_hold()` before each step, and `wifi_twl_resume()` handles what came in the
meantime. The driver also:

- sends a packet only when the Wi-Fi chip has room for it (it has 10 buffers and reports the free ones; DSWiFi does not look at them)
- ends every wait. After a stopped transfer it ignores the chip, `net.c` sees this, switches the radio off and on and joins again
- has a receive buffer for the longest message (a full packet with a status block was longer than the buffer)

The radio is off while a game runs, and long SD work waits until a Wi-Fi join has ended.

## 7. Telemetry Format

All logs use one line per event:

```
T=<ms since boot> <TAG> key=value key=value ...
```

| File | Tags |
|---|---|
| BOOT.LOG | BOOT, BOOT_DONE, NET, AUTORUN, AUTORUN_RESULT, NDS_BEGIN, NDS_HEADER, NDS_CLASS, NDS_STAGED, NDS_DLDI, NDS_WARN, NDS_DRYRUN, NDS_JUMP, NDS_FAIL, PREV_SESSION, NET_PUT |
| TRAP.LOG | SCREEN (DISPCNT, BGxCNT, MASTER_BRIGHT, BLDCNT, POWCNT), PALETTE (hash, uniform flag, color 0), GBA_* |
| CRASH.LOG | EXCEPTION, HANG, REGS (R0-R15, CPSR, SPSR), STACK (16 words), MEMMAP (MPU regions) |

## 8. Crash Handler and Watchdog

| Event | Detection | Data |
|---|---|---|
| ARM9 undefined instruction | BIOS vector 0x02FFFD9C (libnds entry) | R0-R15, CPSR, SPSR (0x02FFFD90), stack, MPU region |
| ARM9 data / prefetch abort | same | same (ARM946E-S has no fault address register: kind comes from the MPU region of PC) |
| ARM7 exception | ARM7 handler writes mailbox record | R0-R15, CPSR |
| ARM9 main-loop hang | timer 2 IRQ, 4 Hz, 3 s without a beat | IRQ return redirect -> full R0-R15 of the hung code |
| ARM7 hang | heartbeat in mailbox stops for 3 s | heartbeat value, stage |

Two rules from testing:
1. BlocksDS forbids file I/O in an IRQ ("Using TLS from IRQ"). The watchdog IRQ only reads state. It rewrites the BIOS IRQ return address to `hang_entry_*`. The reporter then runs in normal context.
2. The melonDS free BIOS does not call user exception vectors. Exception tests need real hardware.

## 9. Developer link

`src/tools/opendsi.py` runs on a computer and waits on TCP port 7777. The DSi connects to it when `/OpenDSi/host.cfg` exists:

```
host=<address of the computer>
port=7777
```

The tool can send and read files, start a program, restart the console and show the logs live. Users do not need it: without
`host.cfg` there is no link.

**Security:** the link has no password. Whoever answers at the host address can read, write and remove files on the SD card and
start code. Use it only in a network that you trust.

## 10. Upload mode

`upload.c` is a small web server. It runs only while the upload screen is open.

| Request | Answer |
|---|---|
| `GET /` | The page: one gzip file with its font and pictures, no internet needed |
| `GET /check?name=N&size=B` | The folder, if the file exists, and the free space; or an error |
| `PUT /file?name=N` | Stores the file and returns its CRC-32. The page compares it |
| `GET /list?dir=D` | The games, saves and folders of `D` with their sizes |
| `GET /file?path=P` | The file, to keep a copy |
| `POST /delete?path=P&save=1` | Deletes a file; `save=1`: also the save of this game |
| `POST /rename?path=P&to=N` | New name in the same folder. The save of a game gets it too |

- **Names:** the type of the file selects the folder (`/roms/gba`, `/roms/nds`; a save goes next to its game).
- **Limits:** all requests work only in these two folders and their subfolders, with `.gba`, `.nds` and `.sav` files.
- **List:** one pass over the folder reads the names and the sizes. `stat` for each file would search the folder again each time.
- **Broken uploads:** the file goes to `/OpenDSi/upload.part` and moves at the end. The old file stays until then.
- **Large folders:** one search in a folder with some hundred games takes 0.5 s, a new name needs about eight. So the name is made once.
- **Other websites** cannot change anything: each change needs the header `X-OpenDSi`, and the `Host` must be the address of the DSi.
- **No password:** everyone in the network can add and delete files while the screen is open.
- **Speed:** about 480 KB/s to the DSi, 510 KB/s from it. The TCP window is seven packets, as many as the 12 KB receive buffer of the Wi-Fi driver holds.

## 11. Source files

```
src/arm9/source/    ARM9: menu, loader, GBA translator, picture, sound
src/arm7/source/    ARM7: buttons, clock, battery, SD card, restart
src/gbacore/        GBA core: interpreter, memory, timers, sound
src/cardeng/        the two engines for commercial DS games
src/common/         shared definitions of ARM9 and ARM7
src/tools/          graphics of the menu, release package, developer link
third_party/        build script and patches for the Wi-Fi library
```

The menu has its own document: [UI.md](UI.md).
