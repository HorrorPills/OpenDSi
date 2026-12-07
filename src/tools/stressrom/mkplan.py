#!/usr/bin/env python3
# Make a stress ROM with another phase plan: mkplan.py in.gba out.gba 3 [4 ...]
# Workloads: 0 logic, 1 mixer, 2 self-patching mixer, 3 Thumb<->ARM calls,
# 4 HBlank IRQ, 5 DMA, 6 Flash save, 7 all. Missing entries repeat the last.
import sys
d = bytearray(open(sys.argv[1], 'rb').read())
i = d.index(b'ODSIPLAN') + 8
w = [int(x) for x in sys.argv[3:]][:8]
d[i:i + 8] = bytes(w + [0xFF] * (8 - len(w)))
d[0xBD] = (-(sum(d[0xA0:0xBD]) + 0x19)) & 0xFF
open(sys.argv[2], 'wb').write(d)
