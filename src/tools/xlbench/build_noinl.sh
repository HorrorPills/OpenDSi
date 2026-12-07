#!/bin/bash
# Host benchmark of the block translator (xlate.c): translation speed only
# (the emitted ARM code is not run on the host). Usage: ./build.sh && ./xlbench rom.gba frames
cd "$(dirname "$0")"
sed -e 's/__attribute__((section("[^"]*"), target("arm"), noinline))/__attribute__((noinline))/' \
    -e 's/__attribute__((long_call, noinline))/__attribute__((noinline))/' \
    -e 's/__attribute__((target("arm"), noinline))/__attribute__((noinline))/' \
    -e 's/asm volatile("mcr p15[^;]*;//' \
    -e 's/asm volatile("" : "+r"([a-z]*));//' \
    -e 's/^_Static_assert(.*//' -e 's/^#define XL_ITCM_SMALL .*/#define XL_ITCM_SMALL/' \
    -e 's/hi = 0x01008000;/hi = 0;/' \
    -e 's/extern char __itcm_end\[\];/static char __itcm_end[4];/' \
    ../../arm9/source/xlate.c > xlate_host.c
cat harness.inc >> xlate_host.c
clang -O2 -g -fno-inline-functions -fno-inline -I. -I../../gbacore -include nds.h -DXLB_HOST -o xlbench xlb_main.c xlate_host.c \
    ../../gbacore/gba_mem.c ../../gbacore/gba_cpu.c ../../gbacore/gba_bios.c ../../gbacore/gba_ppu.c ../../gbacore/gba_rtc.c 2>&1 | grep -E "error" | head
