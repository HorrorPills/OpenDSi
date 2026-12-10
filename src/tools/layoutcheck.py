#!/usr/bin/env python3
"""Layout guard: did a build move hot code or data in the DSi caches?

The ARM946E-S caches are 4-way with 2 KB ways: a line's set is address bits
5-10. A function that moves by other than a multiple of 2 KB changes the
lines it shares with other hot code; DSi A/Bs moved by 1-6 % from such
moves alone (TEST_LOG v142-v144). This tool compares a build with a
reference build:
  - each hot function (src/tools/hotsyms.txt) in main RAM / NWRAM:
    start mod 2 KB and length in cache lines,
  - __bss_start mod 4 KB (hot tables in the BSS),
  - __itcm_end (the free ITCM after it holds the memory stubs).
Usage: layoutcheck.py build.elf ref.elf [--quiet] [--allow sym,sym]. Exit 1 if anything
moved (--allow: functions changed on purpose, e.g. a new version of them).
"""
import sys, subprocess, glob, os
elf, ref = sys.argv[1], sys.argv[2]
quiet = '--quiet' in sys.argv
allow = set(sys.argv[sys.argv.index('--allow') + 1].split(',')) if '--allow' in sys.argv else set()
nm = ([p for p in glob.glob(os.path.expanduser('~/Toolchains/*/bin/arm-none-eabi-nm'))] + ['arm-none-eabi-nm'])[0]
here = os.path.dirname(os.path.abspath(__file__))
hot = [l.strip() for l in open(os.path.join(here, 'hotsyms.txt')) if l.strip() and not l.startswith('#')]

def syms(path):
    d = {}
    for l in subprocess.run([nm, '-n', '-S', path], capture_output=True, text=True).stdout.splitlines():
        f = l.split()
        if len(f) == 4: d[f[3]] = (int(f[0], 16), int(f[1], 16))
        elif len(f) == 3: d.setdefault(f[2], (int(f[0], 16), 0))
    return d

def sets(a, n):                       # first set, number of lines
    return (a & 0x7FF) >> 5, ((a + max(n, 1) - 1) >> 5) - (a >> 5) + 1

A, B = syms(elf), syms(ref)
bad, info = [], []
for s in hot:
    if s in allow or (s not in A and s not in B): continue
    if s not in A or s not in B:
        bad.append(f'{s}: missing in {"build" if s not in A else "reference"}'); continue
    (a, n), (b, m) = A[s], B[s]
    if (a >> 24) != (b >> 24): bad.append(f'{s}: region {b:08x} -> {a:08x}'); continue
    if (a >> 24) == 0x01: continue    # ITCM: no cache
    if (a & 0x7FF) != (b & 0x7FF):
        bad.append(f'{s}: start set {(b & 0x7FF) >> 5} -> {(a & 0x7FF) >> 5} ({b:08x} -> {a:08x}, moved {a - b:+#x})')
    elif sets(a, n) != sets(b, m):
        info.append(f'{s}: own size {m:#x} -> {n:#x} (its lines {sets(b, m)[1]} -> {sets(a, n)[1]}; nothing else moves)')
for s, mod in (('__bss_start', 0x1000),):
    if (A[s][0] % mod) != (B[s][0] % mod): bad.append(f'{s}: {B[s][0]:08x} -> {A[s][0]:08x} (mod {mod:#x} changed)')
if A['__itcm_end'][0] > B['__itcm_end'][0]:
    bad.append(f'__itcm_end: {B["__itcm_end"][0]:08x} -> {A["__itcm_end"][0]:08x} (less ITCM for the stubs)')
for i in info: print('  size: ' + i)
if bad:
    print(f'LAYOUT MOVED ({len(bad)} of {len(hot)} hot functions + bss/itcm):')
    for b in bad: print('  ' + b)
    sys.exit(1)
if not quiet: print(f'LAYOUT SAME ({len(hot)} hot functions, bss, itcm)')
