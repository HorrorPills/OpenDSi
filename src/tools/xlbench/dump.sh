#!/bin/bash
# Dump the ARM code the translator emits for one GBA block, with the register
# values the game has when it first reaches it after frame 600.
# Usage: src/tools/xlbench/dump.sh <rom.gba> <frames> <pc hex, bit 0 = Thumb> [out-dir]
# Output (out-dir, default /tmp/xldump): block.txt (translation), src.txt (GBA
# code, RAM blocks), stubs.txt. Needs the Wonderful ARM toolchain.
set -e
H="$(cd "$(dirname "$0")" && pwd)"; R="$H/../.."; O="${4:-/tmp/xldump}"; mkdir -p "$O"
sed -e 's/__attribute__((section("[^"]*"), target("arm"), noinline))/__attribute__((noinline))/' \
    -e 's/__attribute__((long_call, noinline))/__attribute__((noinline))/' \
    -e 's/__attribute__((target("arm"), noinline))/__attribute__((noinline))/' \
    -e 's/asm volatile("mcr p15[^;]*;//' -e 's/asm volatile("" : "+r"([a-z]*));//' \
    -e 's/^_Static_assert(.*//' -e 's/^#define XL_ITCM_SMALL .*/#define XL_ITCM_SMALL/' -e 's/hi = 0x01008000;/hi = 0;/' \
    -e 's/extern char __itcm_end\[\];/static char __itcm_end[4];/' \
    "$R/arm9/source/xlate.c" > "$O/xlate_host.c"
cat "$H/harness.inc" "$H/dump.inc" >> "$O/xlate_host.c"
clang -O1 -w -I"$H" -I"$R/gbacore" -include "$H/nds.h" -DXLB_HOST -o "$O/xld" "$H/dump_main.c" "$O/xlate_host.c" \
    "$R/gbacore/gba_mem.c" "$R/gbacore/gba_cpu.c" "$R/gbacore/gba_bios.c" "$R/gbacore/gba_ppu.c" "$R/gbacore/gba_rtc.c" "$R/gbacore/gba_m4a.c"
"$O/xld" "$1" "$2" "$3" "$O/dump.bin"
python3 -I - "$O" "$3" <<'PY'
import struct, sys
o, key = sys.argv[1], int(sys.argv[2], 16)
d = open(o + '/dump.bin', 'rb').read()
code_at, nwords, stubs, maxc = struct.unpack('<4I', d[:16])
w = d[16:]
blk = w[code_at * 4:(code_at + nwords) * 4]
open(o + '/blk.bin', 'wb').write(blk)
open(o + '/stubs.bin', 'wb').write(w[:stubs * 4])
PY
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
$T-objdump -D -b binary -marm "$O/blk.bin" | awk -F'\t' 'NR>7{print $1, $3, $4}' > "$O/block.txt"
$T-objdump -D -b binary -marm "$O/stubs.bin" | awk -F'\t' 'NR>7{print $1, $3, $4}' > "$O/stubs.txt"
echo "$O/block.txt $(wc -l < "$O/block.txt") lines (the last words are literals and the GBA source copy)"
