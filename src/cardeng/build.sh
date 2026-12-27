#!/bin/sh
# Builds the two card engines and arm9/source/nds_blobs.c (byte arrays). Run by the Makefile when a source is newer.
set -e
cd "$(dirname "$0")"; P=arm-none-eabi-; O=$(mktemp -d)
F="-ffreestanding -fno-builtin -nostdlib -fomit-frame-pointer -Wall -Wextra -std=gnu11 -I."
${P}gcc -mcpu=arm946e-s -marm -O2 $F -Wl,-Ttext=0x02F90000,-T,eng.ld -o $O/9.elf eng9.c
${P}gcc -mcpu=arm7tdmi -mthumb -mthumb-interwork -O2 $F -Wl,-Ttext=0x03700000,-T,eng.ld -o $O/7.elf eng7s.s eng7.c -lgcc
{ echo "// Made by cardeng/build.sh. Do not edit."; echo "#include <stdint.h>"
${P}objcopy -O binary $O/9.elf $O/9all.bin; ${P}objcopy -O binary $O/7.elf $O/7.bin; head -c 4764 $O/9all.bin > $O/9.bin; tail -c +4765 $O/9all.bin > $O/9b.bin
for n in 9 7 9b; do a=""; [ $n = 9b ] && a=", section(\".twl.rodata\")"; echo "const uint8_t nds_blob${n}[] __attribute__((aligned(4)$a)) = {"; od -An -v -tu1 $O/$n.bin | grep '[0-9]' | tr -s ' ' ',' | sed 's/^,//; s/,*$/,/'; echo "};"; [ $n = 9b ] && a=" __attribute__((section(\".twl.rodata\")))" || a=""; echo "const uint32_t nds_blob${n}_size$a = sizeof nds_blob${n};"; done; } > ../arm9/source/nds_blobs.c
${P}size $O/9.elf $O/7.elf; cp $O/9.elf $O/7.elf . ; mv 9.elf eng9.elf; mv 7.elf eng7.elf
