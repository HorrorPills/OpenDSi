#!/bin/bash
# Build waits.gba (OpenDSi timer-wait test ROM). Needs the Wonderful ARM toolchain.
cd "$(dirname "$0")"
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
$T-as -mcpu=arm7tdmi -o waits.o waits.s && \
$T-ld -Ttext=0x08000000 -e _start -o waits.elf waits.o && \
$T-objcopy -O binary waits.elf waits.gba && \
python3 - <<'PY'
d=bytearray(open('waits.gba','rb').read())
d[0xA0:0xAC]=b'OPENDSI WAIT'; d[0xAC:0xB0]=b'ODWT'; d[0xB0:0xB2]=b'01'; d[0xB2]=0x96
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('waits.gba','wb').write(d)
print("waits.gba", len(d), "bytes")
PY
