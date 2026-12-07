#!/usr/bin/env python3
"""Map the DEV pc sampler histograms (GBA_PCS_FINE / GBA_PCS_MAIN in a
TRAP.LOG) to arm9.elf symbols. Usage: pcmap.py TRAP.LOG [arm9.elf]"""
import re, subprocess, sys, glob, os
log = sys.argv[1]
elf = sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(__file__), '..', 'build', 'arm9.elf')
nm = (glob.glob(os.path.expanduser('~/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-nm')) + ['arm-none-eabi-nm'])[0]
syms = []
for l in subprocess.run([nm, '-n', '-S', elf], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 4 and f[2] in 'tTwW': syms.append((int(f[0], 16), int(f[1], 16), f[3]))
lines = open(log, errors='replace').read().splitlines()
start = max([i for i, l in enumerate(lines) if 'GBA_RUN_BEGIN' in l] or [0])
lines = lines[start:]
stub = None
for l in lines:
    m = re.search(r'itcm_stubs=([0-9a-f]+)-([0-9a-f]+)', l)
    if m: stub = (int(m.group(1), 16), int(m.group(2), 16))
def name(a):
    if stub and stub[0] <= a < stub[1]: return '[stubs]'
    for s, sz, n in syms:
        if s <= a < s + max(sz, 1): return n
    return '?'
agg = {}; tot = 0
for l in lines:
    for tag, base, step in (('GBA_PCS_FINE', 0x01000000, 64), ('GBA_PCS_MAIN', 0x02000000, 1024), ('GBA_PCS_MR256', 0x02000000, 256), ('GBA_PCS_NW256', 0x03700000, 256)):
        if tag in l:
            for o, c in re.findall(r'([0-9a-f]+):(\d+)', l.split(tag, 1)[1]):
                a = base + int(o, 16)
                # split the bucket by the symbols it overlaps (by byte share)
                parts = {}
                for k in range(0, step, 16): parts[name(a + k)] = parts.get(name(a + k), 0) + 1
                for n, w in parts.items(): agg[n] = agg.get(n, 0) + int(c) * w / (step // 16)
                tot += int(c)
for l in lines:
    if re.search(r'GBA_PCS itcm=', l): print(l.split('GBA_PCS', 1)[1].strip())
for n, c in sorted(agg.items(), key=lambda t: -t[1])[:30]:
    print('%8.0f  %s' % (c, n))
