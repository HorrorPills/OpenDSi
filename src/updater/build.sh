#!/bin/sh
# Builds the updater module: updater/fs/upd.bin (goes into the file system of OpenDSi.nds; update.c loads it). Run by the Makefile.
# The module can run at any address: it is linked twice, 64 KB apart. The words that differ hold addresses: their list goes into the file.
set -e
cd "$(dirname "$0")"; P=arm-none-eabi-; O=$(mktemp -d); B=../../third_party/bearssl
F="-march=armv5te -mtune=arm946e-s -mthumb-interwork -Os -ffreestanding -fno-builtin -ffunction-sections -fdata-sections -std=gnu11 -DBR_LE_UNALIGNED=0 -DBR_BE_UNALIGNED=0 -DBR_USE_UNIX_TIME=0 -DBR_USE_URANDOM=0 -I. -I$B/inc -I$B/src"
sed 's/for (i = 254; i >= 0; i --) {/void upd_rest(int); & upd_rest(i);/' $B/src/ec_c25519_m31.c > $O/ec_c25519_m31.c; [ $(grep -c "upd_rest(i)" $O/ec_c25519_m31.c) = 1 ]
for f in $B/src/*.c upd.c mem.c; do case $f in */ec_c25519_m31.c) f=$O/ec_c25519_m31.c;; esac
  x=; case $f in */i31_montmul.c) x=-Dbr_i31_montymul=mm_real;; esac         # upd.c has the function with a break before it
  case $f in *c25519*|*chacha20*|*poly1305*|*montmul*|*muladd*|*sha2small*) m=-marm;; *) m=-mthumb;; esac
  ${P}gcc $F $x $m -c $f -o $O/$(basename $f .c).o
done
for a in 0x10000 0x20000; do ${P}gcc -march=armv5te -mthumb -mthumb-interwork -nostdlib -Wl,--gc-sections,-T,upd.ld,--defsym=BASE=$a,-e,upd_main -o $O/$a.elf $O/*.o -lgcc; ${P}objcopy -O binary $O/$a.elf $O/$a.bin; done
mkdir -p fs; python3 - $O <<'P'
import sys, struct
O = sys.argv[1]; a, b = (open(f'{O}/{x}.bin', 'rb').read() for x in ('0x10000', '0x20000')); assert len(a) == len(b) and len(a) % 4 == 0
A, B = (struct.unpack(f'<{len(a) // 4}I', x) for x in (a, b)); R = [i for i in range(len(A)) if A[i] != B[i]]; assert all(B[i] - A[i] == 0x10000 for i in R) and len(A) < 65536
w = list(A)
for i in R: w[i] -= 0x10000
if len(R) & 1: R.append(0xFFFF)
d = struct.pack(f'<{len(w)}I', *w) + struct.pack(f'<{len(R)}H', *R); s = sum(struct.unpack(f'<{len(d) // 4}I', d)) & 0xFFFFFFFF
open('fs/upd.bin', 'wb').write(struct.pack('<4I', 0x31445055, len(w), len(R), s) + d); print('module', len(w) * 4, 'bytes,', len(R), 'addresses')
P
