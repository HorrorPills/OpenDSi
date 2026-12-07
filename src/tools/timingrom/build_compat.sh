#!/bin/bash
# Build compat.gba (OpenDSi compatibility test ROM: EEPROM, BIOS filters). Needs the Wonderful ARM toolchain.
cd "$(dirname "$0")"
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
$T-as -mcpu=arm7tdmi -o compat.o compat.s && \
$T-ld -Ttext=0x08000000 -e _start -o compat.elf compat.o && \
$T-objcopy -O binary compat.elf compat.gba && \
python3 - <<'PY'
d=bytearray(open('compat.gba','rb').read())
d[0xA0:0xAC]=b'OPENDSI CMPT'; d[0xAC:0xB0]=b'ODCT'; d[0xB0:0xB2]=b'01'; d[0xB2]=0x96
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('compat.gba','wb').write(d)
print("compat.gba", len(d), "bytes")
PY
