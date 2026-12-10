#!/usr/bin/env python3
"""Pin the code layout of the ARM9 build in the linker script.

The DSi caches are 4-way with 2 KB ways (a line's set: address bits 5-10). A
moved function changes which hot lines share sets; DSi A/Bs moved by 1-6 %
from such moves alone (TEST_LOG v142-v144). So:
  - NWRAM: every function (own section .nwram.text.<name>, GBA_NWS) gets a
    fixed slot in a fixed order,
  - main RAM: the hot functions (src/tools/hotsyms.txt) get fixed slots first
    in .text.
Slot = old size rounded up to 32 bytes + SLACK: a function may grow by up to
SLACK bytes without moving any other one. Larger growth moves the rest:
src/tools/layoutcheck.py reports it; then run this again (new baseline).
Usage: hotlayout.py ref.elf   (order and sizes from ref.elf; rewrites odsi_arm9.ld)
"""
import sys, subprocess, glob, os, re
SLACK = 64
ref = sys.argv[1]
here = os.path.dirname(os.path.abspath(__file__))
ld = os.path.join(here, '..', 'arm9', 'ld', 'odsi_arm9.ld')
nm = ([p for p in glob.glob(os.path.expanduser('~/Toolchains/*/bin/arm-none-eabi-nm'))] + ['arm-none-eabi-nm'])[0]
hot = {l.strip() for l in open(os.path.join(here, 'hotsyms.txt')) if l.strip() and not l.startswith('#')}
syms = []
for l in subprocess.run([nm, '-n', '-S', ref], capture_output=True, text=True).stdout.splitlines():
    f = l.split()
    if len(f) == 4 and f[2] in 'tT': syms.append((int(f[0], 16), int(f[1], 16), f[3]))
src = open(os.path.join(here, '..', 'gbacore', 'gba.h')).read()
nwnames = set()
for p in glob.glob(os.path.join(here, '..', 'arm9', 'source', '*.c')) + glob.glob(os.path.join(here, '..', 'gbacore', '*.c')):
    nwnames |= set(re.findall(r'GBA_NWS\((\w+)\)', open(p).read()))
nwnames.add('odsi_xl_io')                       # xl_io.s: .nwram.text.odsi_xl_io
LIB = {'__udivsi3': '*libgcc.a:_udivsi3.o(.text)', '__divsi3': '*libgcc.a:_divsi3.o(.text)',
       '__udivmoddi4': '*libgcc.a:_udivmoddi4.o(.text)'}      # libgcc: one plain .text per object
def slot(tag, sec, size):
    n = ((size + 31) & ~31) + SLACK
    return f'        . = ALIGN(32); {tag} = .; {sec} . = MAX(., {tag} + {n:#x});'
main = [(a, n, s) for a, n, s in syms if s in hot and (a >> 24) == 0x02]
nw = [(a, n, s.split('.')[0]) for a, n, s in syms if s.split('.')[0] in nwnames and (a >> 20) == 0x037]   # io_read_cpu.constprop.0: section of io_read_cpu
missing = sorted(nwnames - {s for _, _, s in nw})
L = ['        /* HOT_MAIN_BEGIN (src/tools/hotlayout.py: do not edit by hand) */', '        __hot_main_start = .;']
L += [slot(f'__hm_{i}', LIB.get(s, f'*(.text.{s})'), n) for i, (a, n, s) in enumerate(sorted(main))]
L += ['        . = ALIGN(32);', '        __hot_main_end = .;', '        /* HOT_MAIN_END */']
N = ['        /* NW_BEGIN (src/tools/hotlayout.py: do not edit by hand) */']
N += [slot(f'__nw_{i}', f'*(.nwram.text.{s})', n) for i, (a, n, s) in enumerate(sorted(nw))]
N += ['        /* NW_END */']
t = open(ld).read()
t = re.sub(r' *?/\* HOT_MAIN_BEGIN.*?HOT_MAIN_END \*/\n', '\n'.join(L) + '\n', t, flags=re.S)
if 'NW_BEGIN' in t:
    t = re.sub(r' *?/\* NW_BEGIN.*?NW_END \*/\n', '\n'.join(N) + '\n', t, flags=re.S)
else:
    a = t.index('        __nwram_start = ABSOLUTE(.);\n') + len('        __nwram_start = ABSOLUTE(.);\n')
    b = t.index('        *(.nwram .nwram.*)\n', a)
    t = t[:a] + '\n'.join(N) + '\n' + t[b:]
open(ld, 'w').write(t)
print(f'{len(main)} hot main-RAM functions, {len(nw)} NWRAM functions pinned (slack {SLACK} B); '
      f'NWRAM functions not in ref.elf (placed after the slots): {missing}')
