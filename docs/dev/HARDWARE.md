# GBA and DSi hardware reference for OpenDSi

Every number here has a source:

| Tag | Source |
|---|---|
| **[GT]** | GBATEK 3.06 (Martin Korth), https://problemkaputt.de/gbatek.htm |
| **[TRM946]** | ARM946E-S Technical Reference Manual, ARM DDI 0155A |
| **[TRM9E]** | ARM9E-S Technical Reference Manual, ARM DDI 0165B, chapter 8 |
| **[M]** | Our own measurement on a DSi |

A value without a tag is not a fact.

---

## 1. The two machines in one table

| Item | GBA | DSi (ARM9, DSi mode) | Source |
|---|---|---|---|
| CPU | ARM7TDMI, ARMv4T, ARM + Thumb | ARM946E-S (ARM9E-S core), ARMv5TE, ARM + Thumb | [GT] GBA/DS Technical Data |
| CPU clock | 16,777,216 Hz (2^24) | 134,055,928 Hz (SCFG_CLK bit 0 = 1) | [GT] GBA Technical Data; DSi SCFG ("0=NITRO/67.03MHz, 1=TWL/134.06MHz") |
| Pipeline | no cache (ARM7TDMI) | 5 stages: Fetch, Decode, Execute, Memory, Write; separate I and D buses | [TRM9E] ch. 1 |
| Caches | none | I-cache 8 KB, D-cache 4 KB, 4-way, 32-byte lines | [GT] DS Technical Data; [TRM946] 3.1 |
| Tightly coupled RAM | none | ITCM 32 KB, DTCM 16 KB, single cycle | [GT]; [TRM946] ch. 5 |
| Fast on-chip RAM | IWRAM 32 KB, 32-bit, 1 cycle | DSi NWRAM: WRAM-A/B/C, 256 KB each | [GT] GBA Memory Map; DSi New Shared WRAM |
| Main RAM | EWRAM 256 KB, 16-bit, 3/3/6 cycles (8/16/32-bit) | 16 MB, 16-bit bus at 33.5 MHz, behind the caches | [GT] |
| Bus clock | = CPU clock | 33,513,982 Hz; ARM9 = 4 x bus in DSi mode | [GT] DS Memory Timings |
| Display | 240 x 160, 59.7275 Hz | 2 x 256 x 192, 59.8261 Hz | [GT] LCD timings |
| Second CPU | Z80/8080-style 8-bit CPU, only for GB/GBC cartridges | ARM7TDMI 33.51 MHz | [GT] GBA / DS Technical Data |

### Frame budget (the central correlation)

| Quantity | Value | How |
|---|---|---|
| GBA cycles per frame | 280,896 | 1232 cycles/line x 228 lines [GT] GBA LCD |
| GBA frame rate | 59.7275 Hz | 16,777,216 / 280,896 |
| DSi ARM9 cycles per DS frame | 2,240,770 | 134,055,928 / 59.8261 |
| **ARM9 cycles per GBA cycle at full speed** | **7.98** | 2,240,770 / 280,896 |
| ARM9 cycles per guest instruction at full speed | 2,240,770 / (guest instructions per frame) | 18.8 for the heaviest game of our test set, 42.7 median |

The DSi has 8 ARM9 cycles for each GBA cycle. Raw speed is not the limit. The
limit is what each emulated GBA instruction costs on the ARM9.

---

## 2. GBA facts (what we emulate)

### 2.1 Memory map, bus width and access cycles [GT] GBA Memory Map

| Region | Address | Size | Bus | Cycles 8/16/32-bit | Note |
|---|---|---|---|---|---|
| BIOS | 00000000 | 16 KB | 32 | 1/1/1 | read-protected outside BIOS |
| EWRAM | 02000000 | 256 KB | 16 | 3/3/6 | 2 waits |
| IWRAM | 03000000 | 32 KB | 32 | 1/1/1 | hot code + data of most games |
| I/O | 04000000 | 1 KB | 32 | 1/1/1 | |
| Palette | 05000000 | 1 KB | 16 | 1/1/2 | +1 if the PPU accesses it at the same time |
| VRAM | 06000000 | 96 KB | 16 | 1/1/2 | +1 likewise |
| OAM | 07000000 | 1 KB | 32 | 1/1/1 | +1 likewise |
| ROM WS0/1/2 | 08/0A/0C000000 | max 32 MB | 16 | 5/5/8 default | WAITCNT; typical 4317h (WS0 3/1 waits, prefetch on) |
| SRAM | 0E000000 | max 64 KB | 8 | 5 | 8-bit access only |

WAITCNT [GT] GBA System Control: access time = 1 + waits. ROM 32-bit access =
two 16-bit accesses (second one sequential). Non-sequential timing is forced at
each 128 KB ROM boundary.

### 2.2 Game Pak prefetch [GT] GBA GamePak Prefetch

8 x 16-bit buffer. Only for **opcodes** fetched from ROM. It fills while the CPU
does not use the bus (internal cycles, RAM data accesses). A hit costs 0 waits.
OpenDSi uses a fixed, simplified model (ROM opcode fetch = 1 cycle per halfword
with prefetch on). "Exact" in OpenDSi means: the translator gives the same
results as the OpenDSi interpreter with this model.

### 2.3 Video timing [GT] GBA LCD Video Controller

| Item | Value |
|---|---|
| Dots per line | 308 (240 visible + 68 HBlank), 4 cycles per dot |
| Cycles per line | 1232 (960 + 272) |
| Lines | 228 (160 visible + 68 VBlank) |
| Events per frame | VBlank start, 228 x HBlank, VCOUNT match, plus timers/DMA |

### 2.4 DMA [GT] GBA DMA Transfers

4 channels (DMA0 highest priority). Time for n units: 2N + 2(n-1)S + xI,
x = 2 (4 if source and destination are both in Game Pak memory). Start modes:
immediate, VBlank, HBlank, special (sound FIFO for DMA1/2, video capture DMA3).
The CPU stops while a DMA runs.

### 2.5 Timers, sound, IRQ [GT]

- 4 x 16-bit timers, prescaler 1/64/256/1024, count-up cascade, IRQ on overflow.
- Sound: 4 PSG channels + 2 DMA sound FIFOs (A, B; 8-bit PCM, 32-byte FIFO,
  refilled by DMA1/2 when a timer overflows).
- IRQ: IE/IF/IME; BIOS IRQ handler reads the user vector at 03007FFC.

### 2.6 ARM7TDMI cycle basics [GT] ARM CPU Instruction Cycle Times

Data op 1S (+1I register shift, +1S+1N if R15 written). LDR 1S+1N+1I.
STR 2N. LDM nS+1N+1I. STM (n-1)S+2N. B/BL 2S+1N. MUL 1S+mI (m = 1..4 by
operand bits). S/N cost depends on the region (2.1). A typical GBA game runs
1 instruction per 2-4 cycles (ROM waits, loads), so 70k-140k instructions in
280,896 cycles when the CPU never halts.

---

## 3. DSi ARM9 facts (what we run on)

### 3.1 ARM9E-S instruction timings [TRM9E] Table 8-2 (cache hit / TCM)

| Instruction | Cycles | Note |
|---|---|---|
| Data processing | 1 | 2 with register-controlled shift; 3 (4) if PC is written |
| LDR (word) | 1 | **+1 if the next instruction uses the result** (load-use interlock) |
| LDRB / LDRH / unaligned LDR | 1 | **+2 interlock** if the next uses it (byte rotate in Write stage) |
| LDR into PC | 5 | |
| STR | 1 | |
| LDRD / STRD | 2 | |
| LDM n regs (n > 1) | n | +1 if the next uses the last word; n + 4 if PC loaded |
| STM n regs | n | 2 for one register |
| SWP | 2 | |
| **B, BL, BX, BLX** | **3** | no branch prediction |
| MUL, MLA | 2 | 3 if the next instruction uses the result |
| MRS | 2 | |
| MSR | 1 flags only / 3 other fields | |
| MCR / MRC (CP15) | b + 1 | b = busy-wait cycles |
| PLD | 1 | hint; data cache preload |

Correlation: a translated GBA instruction that needs a branch to a helper and
back costs at least 3 + 3 = 6 cycles for the two branches alone (= 0.75 of the
7.98-cycle budget per GBA cycle). Interlocks after LDRB/LDRH cost 2 more cycles
unless the code schedules an independent instruction after the load.

### 3.2 Caches [TRM946] ch. 3, ch. 6

| Fact | Value | Source |
|---|---|---|
| Organization | 4-way set associative, 8 words (32 bytes) per line | [TRM946] 3.1 |
| Sizes on DS/DSi | I 8 KB (64 sets), D 4 KB (32 sets): **1 KB per D way** | [GT] DS Technical Data |
| Allocation | **read-miss only**; a store miss does not allocate | [TRM946] 3.2, 3.3 |
| Line fill | 8 words, starts at word 0 of the line | [TRM946] 3.2.2 |
| Streaming | the core gets the requested word during the fill | [TRM946] 2.3.15 (test bits 11/12 disable it) |
| D write policy | per MPU region: write-back (C+B) or write-through (C only) | [TRM946] 6.5 Table 6-2 |
| Write buffer | 16 entries (address or data) | [TRM946] 6.5 |
| **D-cache fill drains the write buffer first** | yes | [TRM946] 6.5.1 |
| Replacement | CP15 c1 bit 14: 1 = round-robin, 0 = pseudo-random (reset 0) | [TRM946] 2.3 control register |
| Lockdown | per way (CP15 c9), locked lines never evicted | [TRM946] 3.4 |
| I-cache line prefetch | MCR p15,0,Rd,c7,c13,1 (address in Rd) | [TRM946] 2.3.10 |
| Drain write buffer | MCR p15,0,Rd,c7,c10,4 (stalls until empty) | [TRM946] 2.3.10 |

### 3.3 Memory access times [GT] DS Memory Timings (33.5 MHz bus units; ARM9 cycles at 134 MHz = x4)

| Access (ARM9) | Bus cycles | ARM9 cycles @134 MHz | Our DSi measurement [M] |
|---|---|---|---|
| TCM or cache hit | 0.5 (NDS 66 MHz) | 1 | D-hit main RAM = DTCM speed |
| **D-cache miss, main RAM (line fill)** | **23** | **92** | **93.0**; 694 ns |
| D-cache miss, BIOS | 11 | 44 | - |
| Uncached main RAM data N32 / S32 | 10 / 2 | 40 / 8 | - |
| Uncached WRAM/I/O data N32 / S32 | 4 / 1 | 16 / 4 | NWRAM uncached load **20.1** |
| Cached NWRAM line fill | (WRAM class: 4 + 7 x 1 = 11) | 44 (derived) | **40.3** per miss |
| Code fetch outside cache/TCM | always N32 + 3 waits | - | NWRAM uncached code **12.1** cycles/instruction |
| I-cache miss, main RAM, straight code | - | - | **9.78** cycles/instruction = ~78 per 8-instr. line |
| I-cache miss, cached NWRAM | - | - | **4.37** cycles/instruction = ~35 per line |

Notes [GT]: a 3-cycle penalty applies to every non-sequential access outside
cache/TCM. Data and code buses work in parallel only for data in another
region than the code (not for LDM, not for data in ITCM).

Correlation (checked): GBATEK 23 bus cycles x 4 = 92 vs. measured 93.0. The
NWRAM fill matches the GBATEK "WRAM" class (11 bus cycles = 44 vs. 40.3
measured). GBATEK has no DSi NWRAM table: the NWRAM rows are measured facts,
the GBATEK column there is our derivation.

### 3.4 DSi NWRAM [GT] DSi New Shared WRAM

Three blocks of 256 KB: WRAM-A (4 x 64 KB), WRAM-B and WRAM-C (8 x 32 KB each).
OpenDSi uses WRAM-B and WRAM-C for translated game code and for its own hot code.
The region is set cachable for code and data.

### 3.5 Clock facts [GT]

ARM9: SCFG_CLK bit 0 (67.03 / 134.06 MHz, "TCM/Cache"). The bus stays
33.51 MHz: only TCM and cache hits get faster at 134 MHz. Timers and DMA in
DSi mode can run from 134 MHz (SCFG, "for Timer 0, SIO, DMA").
