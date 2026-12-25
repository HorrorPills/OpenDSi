# OpenDSi Architecture

Version: 0.1.0 (2026-11-24). Core and loader rows checked against v152 (ODSI_VERSION 0.4.0, 2026-12-14).
Target: Nintendo DSi and DSi XL (ARM9 133 MHz, ARM7 33 MHz, 16 MB RAM).

## 1. Code Policy (Hybrid)

| Part | Origin |
|---|---|
| Loader, boot stubs, DLDI patcher, GBA module, UI, telemetry, crash handler, watchdog, link protocol, Mac tools | OpenDSi clean-room code |
| SD driver, FAT, IRQ/FIFO core, Wi-Fi driver (DSWiFi + lwIP), crt0, ndstool | BlocksDS SDK 1.25.0 |

OpenDSi does not contain code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, or hiyaCFW. The only hardware reference is the public GBATEK document and the public DLDI specification.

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
Since v152e the stub is linked in main RAM (section `.boot9`) and copied into the free ITCM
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

Retail `.nds` files: OpenDSi has **no** card-read patch and **no** save redirection. The game reads slot-1 and stops. BOOT.LOG records `NDS_WARN ... expect=hang_at_first_card_read` before the jump. On the next boot, `PREV_SESSION result=no_return_after_jump` records that the last jump did not come back.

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
| Saves | save type from the ROM tag (Flash 128/64 KB, SRAM, serial EEPROM: 8 KB slot, 512-byte chips use its start); 8-bit save bus semantics; the .sav is replaced through .sav.new / .sav.old, never truncated in place (v152c) |
| Input | KEYINPUT from `g->keys` (frontend) |
| Accuracy | jsmolka gba-tests: arm, thumb, memory, bios, flash128, flash64, sram, none pass |

### 6.2 Block translator (src/arm9/source/xlate.c, DSi only)

| Part | Design |
|---|---|
| Front ends | ARM and Thumb, from RAM and ROM; one record per instruction: an equivalent ARM instruction or a special kind (PUSH/POP/LDM/STM via one range check, BL pair, ROM literal as constant) |
| Registers | ARM blocks: the 10 most used GBA registers in host r0-r9; Thumb blocks: fixed map r0-r7 -> r0-r7, SP -> r8, LR -> r9, shared entry/exit; r10 = counts, r11/lr scratch, r12 = g |
| Flags | GBA NZCV in the host CPSR (the ARM9 computes the same flags for every translated instruction) |
| Memory | stubs (in free ITCM) map IWRAM, EWRAM and loaded ROM pages, flags kept; selected video, save and I/O accesses are handled in the stubs or by `gba_xl_io`; anything else exits before the instruction. A store into the running block's own code (also through a RAM mirror: v152b) exits before the store. Code at a RAM mirror address is not translated (v152e), so the block range is canonical |
| Timing | extra cycles as the interpreter; a sequential run can pass an event deadline, taken exits and I/O checks keep the interpreter's synchronization points; loops check the budget at backward branches without touching the flags (computed jump) |
| Hook | after taken branches (Thumb incl. short backward ones, ARM into RAM) and `jit_resume` after interpreter breaks; a 1 KB tagged hotness filter in DTCM keeps the hook to one byte load per branch |
| Code memory | 2 MB FIFO ring in main RAM: the oldest 64 KB chunk is evicted (all blocks that overlap it are forgotten); hot blocks move to a tier in NWRAM; 8 K-slot block table; translator memory is allocated before the ROM cache |
| RAM code | page marks and generations skip the source compare when no store touched the page; else source words compared at entry; changed code uses a saved variant or is translated again (a periodic sweep can clear refusals) |

**Exactness rule.** The interpreter is the reference. `tools/gbaprobe/check.sh` (FireRed/Seaglass 300/1800 frames, paged and flat), `frbench.sh` (FireRed gameplay, 656b1297), `lzbench.sh` (Lazarus gameplay, 1cee621f) and the DSi state CRC must match. DEV tools for divergences: `MEMHASH`, `MEMHASH2`, `IWDUMP`, `TRACEW`, `XLMASK`, phase sampler, `IPROF` (TEST_LOG 1q-1s).

### 6.3 Frontend (src/arm9/source: gba_run.c, gba_video.c, gba_audio.c)

| Part | Design |
|---|---|
| Picture | tile modes 0-2 on DS engine A: changed 1 KB VRAM blocks (core dirty bits), palette, OAM and translated registers; staged and applied in the DS VBlank IRQ; 240x160 centered, black bars (VCount IRQ master brightness); bitmap modes: software renderer |
| Sound | played FIFO bytes -> two 8 KB rings -> DS channels 0/1 (ARM7 via mailbox); pitch = GBA rate; the emulator refills the buffer by skipping the VBlank wait for early frames (audio-driven pacing) |
| Pacing | one GBA frame per DS VBlank: early = sleep (`cothread_yield_irq`), late = no wait, no catch-up |
| Play mode | DS buttons -> KEYINPUT; exit L+R+START+SELECT; `<rom>.sav` loaded, written after 60 quiet frames and at exit (only if the CRC changed); Wi-Fi radio off while a game runs |
| Stack | the run uses a 32 KB main-RAM stack (DMA -> I/O -> event recursion needs 9.2 KB; the DTCM stack has 8.6 KB) |
| Logging | deferred during runs, flushed once per frame (no SD writes from deep core callbacks) |

**Wi-Fi rule.** SD reads together with Wi-Fi traffic have stopped the ARM7 several times (twice reproduced with evidence). During GBA runs the radio is off (release) and test scripts never pull logs while a game runs.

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

## 9. Wi-Fi Debug Link

```
 Mac (opendsi.py, TCP :7777)  <──── DSi dials (host.cfg) ────  OpenDSi net.c
      PING / LS / GET / PUT(+CRC32) / RM / RUN / CRASH / SCREEN / REBOOT / BYE
      <──── LOG lines mirrored live ────
```

`/OpenDSi/host.cfg`:
```
host=192.168.1.2
port=7777
ssid=        (optional: else the DSi saved Wi-Fi settings are used)
pass=
```

Trust model: the link is a development tool. It starts only if `/OpenDSi/host.cfg`
exists (the release package has none). The DSi only dials out; it opens no port. The
protocol has no authentication: whoever answers at host:port can read, write and remove
SD files and start code. Use it only on a trusted network (review S1, 2026-12-14).

Closed loop:
```
make ─> opendsi.py push:OpenDSi.nds ─> run:/OpenDSi.nds ─> reconnect ─> run:<test> ─> logs ─> fix
```

## 10. UI

Top screen: version, mode, SD state, Wi-Fi state, time, key help, last result.
Bottom screen: folder path and a plain list (`/` marks folders, `>` marks the cursor).

| Key | Action |
|---|---|
| A | Start the file / open the folder |
| B | Go up one folder |
| X | Examine the file (no start) |
| Y | Tools (screen capture, crash tests) |
| L / R | Page up / page down |

## 11. Files

```
src/common/odsi_shared.h     mailbox, FIFO commands
src/arm9/source/*.c, hang.s  ARM9 program
src/arm7/source/main.c       ARM7 program
src/arm7/source/boot7.s      ARM7 boot stub
src/testapp/                 handoff test app
src/tools/opendsi.py         Mac link tool
src/tools/fake_dsi.py        protocol test peer
src/tools/emu_run.sh         melonDS run + log sync
src/tools/emu_gdb.sh         melonDS + GDB register capture
dist/sd/                     files for the SD card root
env.sh                       toolchain paths (no sudo)
```
