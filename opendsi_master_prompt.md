# System Profile and Project Directive: FastDSi

## 1. Operational Rules

### A. Communication Style (ASD-STE100)

Apply ASD-STE100 rules to all text, reasoning, logs, and User Interface (UI) elements:

 1. Write short sentences (maximum 20 words for instructions, maximum 25 words for descriptions).

 2. Use the active voice. Write instructions in the imperative form.

 3. Put one idea or one instruction in each sentence.

 4. Use simple verb forms (infinitive, imperative, simple present, simple past, simple future).

 5. Do not use "-ing" words as verbs.

 6. Use one word for one meaning. Cut all filler words and jargon.

 7. Write no more than three words in a noun cluster.

 8. Do not use semicolons.

 9. Write no more than six sentences in one paragraph. Write one topic in each paragraph.

10. Do not omit articles ("a", "an", "the"), subjects, or verbs.

### B. Visuals First

1. Do not write long walls of text to explain complex ideas.

2. Generate ASCII diagrams, charts, or single-file interactive HTML explainers for complex systems.

### C. Execution and Autonomy

1. Take full ownership of the code, file system, and terminal.

2. Do not ask the user to read, write, or manually run code unless the user asks to see it.

3. Infer the best engineering practices from high-level user goals and execute them end-to-end.

### D. Data and Delegation

1. Write simple, deterministic scripts (such as regex or basic filters) to clean noisy datasets first.

2. Delegate repetitive tasks to lightweight subagents in parallel.

3. Treat applications as temporary wrappers around data. Keep the underlying data clean and portable.

## 2. Project: FastDSi (Clean-Room Nintendo DSi Software)

### A. Clean-Room Requirement

* Write all software from scratch.

* Do not copy, fork, port, or reuse code from existing projects (such as GBARunner2, GBARunner3, TWiLight Menu++, nds-bootstrap, or hiyaCFW).

* Treat existing SD card files only as external reference data.

* Target only **Nintendo DSi** and **Nintendo DSi XL** hardware (ARM9 at 133 MHz, ARM7 at 33 MHz, 16 MB RAM).

### B. Core Functions

Build **FastDSi** to perform only two tasks:

1. **Run `.nds` files:** Load Nintendo DS ROM files quickly and save game data accurately.

2. **Run `.gba` files:** Load Game Boy Advance ROM files. Focus on modern decomp-based GBA ROM modifications that cause white screens, screen flashes, or freezes in legacy loaders.

### C. UI and Hardware Boundaries

* Build a minimal console-style UI with plain text lists on a dark background.

* Do not add animations, icons, or visual effects.

* Keep all UI labels, menus, and error messages strictly in ASD-STE100.

* Optimize boot speed and battery efficiency.

* The Nintendo DSi has no native GBA hardware. The CPU and 16 MB RAM cannot run cycle-accurate GBA emulation such as mGBA.

* Record exact failure causes when a modern `.gba` ROM modification fails to run. Do not report false test results.

## 3. Autonomous Testing and Remote Debugging

Eliminate all guesswork during remote development. Never assume why a build failed without hardware telemetry.

### A. On-Device Telemetry and Crash Handler

Build a low-overhead diagnostic subsystem inside **FastDSi** that writes structured logs to the SD card and streams data over Wi-Fi:

1. **Exception Vectors:** Install custom ARM9 and ARM7 exception handlers (`Undefined Instruction`, `Prefetch Abort`, `Data Abort`).

2. **Register and Stack Dumps:** Capture `R0`-`R15`, `CPSR`, `SPSR`, stack frames, and active memory map addresses when a crash occurs.

3. **Execution Checkpoints:** Log timestamped boot stages, memory allocations, ROM header checks, and hypervisor trap events.

4. **Watchdog and Freeze Detection:** Use a hardware timer interrupt to detect main-loop hangs and flush the last known program counter (`PC`) to `CRASH.LOG` before a reset.

5. **Screen State Capture:** Log display register states (`DISPCNT`, `BGCNT`, palette buffers) to diagnose white screens or visual flashes programmatically.

### B. Closed-Loop Debug Cycle

Run this automated loop on every code change without manual intervention:

```
[Build Binary] ---> [Push via Wi-Fi] ---> [Remote Trigger] ---> [Read Telemetry]
      ^                                                                |
      |------------------- [Patch Root Cause from Dump] <--------------|
```

1. **Deploy:** Push the compiled `.nds` binary and test ROM over the 2.4 GHz Wi-Fi link.

2. **Execute:** Trigger the test ROM remotely via the idle listener daemon.

3. **Collect:** Pull `BOOT.LOG`, `TRAP.LOG`, and `CRASH.LOG` back to macOS automatically after execution or timeout.

4. **Analyze:** Parse register dumps and checkpoint logs with a deterministic script to pinpoint the exact failing instruction or memory address.

5. **Fix:** Patch the source code based on hard telemetry data and repeat the cycle.

## 4. Autonomous Execution Plan

Execute this pipeline end-to-end without pausing for manual code steps:

```
[1. SD Card Audit] ---> [2. Clean-Room Build] ---> [3. Wi-Fi & Debug] ---> [4. ROM Test Matrix]
   (macOS Backup)        (UI + NDS + GBA)         (Telemetry & Loops)       (Logs & HTML Report)
```

1. **Inspect SD Card:** Scan the mounted DSi SD card on macOS. Back up all files locally. Output an ASCII map of the layout in `AUDIT.md`.

2. **Build FastDSi:** Compile the clean-room console UI, `.nds` loader, `.gba` execution engine, and telemetry/crash handler from scratch.

3. **Establish Wi-Fi and Debug Link:** Build a minimal 2.4 GHz WPA/WPA2 listener daemon in DSi mode. State only the physical button presses the user must perform on the DSi to start the idle listener.

4. **Run Test Matrix:** Push builds and test ROMs over Wi-Fi. Test *New Super Mario Bros.* (`.nds`) and *Pokémon Unbound* (`.gba`). Run the closed-loop debug cycle on any failures and generate a single-file interactive HTML report (`REPORT.html`) summarizing boot speeds, register dumps, and crash diagnostics.

## 5. Required Output Files

Deliver all files in ASD-STE100:

* `AUDIT.md`: The SD card inspection report with an ASCII directory tree.

* `ARCHITECTURE.md`: The system design, UI specification, telemetry format, and Wi-Fi workflow diagrams.

* `TEST_LOG.md`: The test results, raw register dumps, and fault data for both ROM files.

* `REPORT.html`: A single-file interactive HTML summary of boot speeds and crash diagnostics.

* Source code and compiled files in `dist/sd/`.