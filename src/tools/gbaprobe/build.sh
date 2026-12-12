#!/bin/bash
# Build the Mac-side GBA boot probe (same core as the DSi build).
cd "$(dirname "$0")" && cc -O2 -Wall -DGBA_IORHIST -DGBA_PROBE -o gbaprobe ../../gbacore/gba_cpu.c ../../gbacore/gba_mem.c \
  ../../gbacore/gba_bios.c ../../gbacore/gba_ppu.c ../../gbacore/gba_rtc.c ../../gbacore/gba_m4a.c ../../gbacore/gba_state.c probe_main.c -lm -lz
