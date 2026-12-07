#!/bin/bash
# Build iotest.gba (OpenDSi translator I/O test ROM). Needs the Wonderful ARM toolchain.
cd "$(dirname "$0")"
T=~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi
$T-as -mcpu=arm7tdmi -o iotest.o iotest.s && \
$T-ld -Ttext=0x08000000 -e _start -o iotest.elf iotest.o && \
$T-objcopy -O binary iotest.elf iotest.gba && \
python3 - <<'PY'
d=bytearray(open('iotest.gba','rb').read())
d[0xA0:0xAC]=b'OPENDSI IOTS'; d[0xAC:0xB0]=b'ODIO'; d[0xB0:0xB2]=b'01'; d[0xB2]=0x96
d[0xBD]=(-(sum(d[0xA0:0xBD])+0x19))&0xFF
d+=b'\xff'*((-len(d))%0x10000)
open('iotest.gba','wb').write(d)
print("iotest.gba", len(d), "bytes")
PY
