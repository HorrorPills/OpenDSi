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
  - __itcm_end (the free ITCM after it holds the memory stubs),
  - v148h: every data symbol (rodata / data / bss) of the GBA core and the
    translator (names from build/arm9.map next to the build .elf): its
    cache set (address mod 2 KB) and lines. v148f moved .rodata/.data by
    +0xB0/+0xEC with the code layout unchanged: exact mode 1.3 % slower.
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
# hot data: core and translator data input sections, by address from the maps
# (static names repeat across files: shift.0 is in gba_cpu.c and gba_audio.c)
def hot_map(elf_path):
    mp = os.path.join(os.path.dirname(os.path.abspath(elf_path)), 'arm9.map')
    if not os.path.exists(mp):                       # frozen builds: vNNN_rel.map next to vNNN_rel.elf
        mp = elf_path[:-4] + '.map'
    d = {}
    if not os.path.exists(mp): return d
    sec = None
    for l in open(mp, errors='replace'):
        f = l.split()
        if l.startswith(' .') and f and f[0].split('.')[1] in ('rodata', 'data', 'bss') and f[0].count('.') >= 2:
            sec = f[0]
            if len(f) >= 4: f = f[1:]
            else: continue
        if sec and len(f) == 3 and f[0].startswith('0x'):
            if ('gbacore/' in f[2] or 'xlate.c.o' in f[2]) and 'str1' not in sec and int(f[1], 16):
                d[(sec, f[2].split('/')[-1])] = int(f[0], 16)
            sec = None
    return d
HA, HB = hot_map(elf), hot_map(ref)
hotdata = set(HA) & set(HB)
moved_d = [f'{k[0]} ({k[1]}): set {(HB[k] & 0x7FF) >> 5} -> {(HA[k] & 0x7FF) >> 5} ({HB[k]:08x} -> {HA[k]:08x})'
           for k in sorted(hotdata) if (HA[k] & 0x7FF) != (HB[k] & 0x7FF)]
if moved_d:
    bad.append(f'hot data: {len(moved_d)} of {len(hotdata)} core/translator data sections changed cache set, e.g. ' + '; '.join(moved_d[:4]))
for s, mod in (('__bss_start', 0x1000),):
    if (A[s][0] % mod) != (B[s][0] % mod): bad.append(f'{s}: {B[s][0]:08x} -> {A[s][0]:08x} (mod {mod:#x} changed)')
if A['__itcm_end'][0] > B['__itcm_end'][0]:
    bad.append(f'__itcm_end: {B["__itcm_end"][0]:08x} -> {A["__itcm_end"][0]:08x} (less ITCM for the stubs)')
for i in info: print('  size: ' + i)
if bad:
    print(f'LAYOUT MOVED ({len(bad)} of {len(hot)} hot functions + bss/itcm):')
    for b in bad: print('  ' + b)
    sys.exit(1)
if not quiet: print(f'LAYOUT SAME ({len(hot)} hot functions, {len(hotdata)} hot data sections, bss, itcm)')
