#!/bin/bash
# PSG mapping check on the Mac: ./run.sh [rom.gba frames]
cd "$(dirname "$0")" && cc -O2 -Wall -Wno-unused -I../../gbacore -I../../arm9/source -o psgtest psgtest.c ../../arm9/source/psg.c \
  ../../gbacore/gba_cpu.c ../../gbacore/gba_mem.c ../../gbacore/gba_bios.c ../../gbacore/gba_ppu.c ../../gbacore/gba_rtc.c -lm -lz && ./psgtest "$@"
