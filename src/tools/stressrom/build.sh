#!/bin/bash
# Build stress.gba (OpenDSi stress ROM: romhack-like workloads). Wonderful ARM toolchain.
cd "$(dirname "$0")"
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
CF="-mcpu=arm7tdmi -mthumb -mthumb-interwork -O2 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns -Wall"
$T-gcc $CF -c main.c -o main.o && \
$T-gcc $CF -c divmod.c -o divmod.o && \
$T-gcc -mcpu=arm7tdmi -c crt0.s -o crt0.o && \
$T-gcc -mcpu=arm7tdmi -c iwram.s -o iwram.o && \
$T-gcc -mcpu=arm7tdmi -mthumb -nostartfiles -nostdlib -T gba.ld crt0.o iwram.o main.o divmod.o -lgcc -o stress.elf && \
$T-objcopy -O binary stress.elf stress.gba && \
python3 - <<'PY'
d=bytearray(open('stress.gba','rb').read())
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('stress.gba','wb').write(d)
print("stress.gba", len(d), "bytes")
PY
# lines.gba: per-line effects test (wave, HBlank IRQ scroll, window circle, fade, mode 7 floor)
$T-gcc $CF -c lines.c -o lines.o && \
$T-gcc -mcpu=arm7tdmi -mthumb -nostartfiles -nostdlib -T gba.ld crt0.o lines.o divmod.o -lgcc -o lines.elf && \
$T-objcopy -O binary lines.elf lines.gba && \
python3 - <<'PY'
d=bytearray(open('lines.gba','rb').read())
d[0xA0:0xAC]=b'ODSI LINES  '; d[0xAC:0xB0]=b'ODLN'
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('lines.gba','wb').write(d)
print("lines.gba", len(d), "bytes")
PY
