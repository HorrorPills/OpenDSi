#!/bin/bash
# Build timing.gba (OpenDSi timing test ROM). Needs the Wonderful ARM toolchain.
cd "$(dirname "$0")"
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
$T-as -mcpu=arm7tdmi -o timing.o timing.s && \
$T-ld -Ttext=0x08000000 -e _start -o timing.elf timing.o && \
$T-objcopy -O binary timing.elf timing.gba && \
python3 - <<'PY'
d=bytearray(open('timing.gba','rb').read())
d[0xA0:0xAC]=b'OPENDSI TIME'; d[0xAC:0xB0]=b'ODTM'; d[0xB0:0xB2]=b'01'; d[0xB2]=0x96
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('timing.gba','wb').write(d)
print("timing.gba", len(d), "bytes")
PY
