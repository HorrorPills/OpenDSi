#!/bin/sh
# Builds the two card engines and arm9/source/nds_blobs.c (byte arrays). Run by the Makefile when a source is newer.
set -e
cd "$(dirname "$0")"; P=arm-none-eabi-; O=$(mktemp -d)
F="-ffreestanding -fno-builtin -nostdlib -fomit-frame-pointer -Wall -Wextra -std=gnu11 -I."
${P}gcc -mcpu=arm946e-s -marm -O2 $F -Wl,-Ttext=0x02F90000,-T,eng.ld -o $O/9.elf eng9.c
${P}gcc -mcpu=arm7tdmi -mthumb -mthumb-interwork -O2 $F -Wl,-Ttext=0x03700000,-T,eng.ld -o $O/7.elf eng7s.s eng7.c -lgcc
{ echo "// Made by cardeng/build.sh. Do not edit."; echo "#include <stdint.h>"
for n in 9 7; do ${P}objcopy -O binary $O/$n.elf $O/$n.bin; echo "const uint8_t nds_blob${n}[] __attribute__((aligned(4))) = {"; od -An -v -tu1 $O/$n.bin | grep '[0-9]' | tr -s ' ' ',' | sed 's/^,//; s/,*$/,/'; echo "};"; echo "const uint32_t nds_blob${n}_size = sizeof nds_blob${n};"; done; } > ../arm9/source/nds_blobs.c
${P}size $O/9.elf $O/7.elf; cp $O/9.elf $O/7.elf . ; mv 9.elf eng9.elf; mv 7.elf eng7.elf
