#!/usr/bin/env python3
"""Interpreted instructions per ROM from a fast IPROF run.
Build: make DEV=1 IPROF=1; run: EXTRA="IPROF <lo> <hi>" fastbench.sh <label> <nds>.
Usage: iprofagg.py <label>.pcs.txt <label>.tsv [top_pcs=4]
Per ROM: fps, interpreted instructions per frame, causes (after a break =
I/O, IRQ, sync, BIOS call; after a native exit; after an interpreted taken
branch), and the top cause buckets (256-byte pc buckets of the entry pc)."""
import sys, os
pcs, tsv = sys.argv[1:3]
ntop = int(sys.argv[3]) if len(sys.argv) > 3 else 4
fps = {}
for l in open(tsv):
    if l[:1].isdigit():
        r = l.rstrip('\n').split('\t'); fps[r[8]] = int(r[3]) / 10
rows, cur = [], None
for l in open(pcs):
    if l.startswith('## '):
        cur = {'path': l.split(' ', 2)[2].strip(), 'cls': None, 'top': []}; rows.append(cur)
    elif l.startswith('GBA_IPROF_CLS') and cur:
        cur['cls'] = [int(x.split('=')[1]) for x in l.split()[1:]]
    elif l.startswith('GBA_IPROF ') and cur:
        cur['top'] = [(int(a, 16), int(b)) for a, b in (x.split(':') for x in l.split()[1:])]
FR = 300
rows = [r for r in rows if r['cls']]
rows.sort(key=lambda r: -sum(r['cls']))
tot = [0, 0, 0]
print(f'{"fps":>5} {"k ins/f":>8} {"brk%":>5} {"nat%":>5} {"br%":>5}  rom / top entry buckets (k ins/frame)')
for r in rows:
    c = r['cls']; s = sum(c) or 1
    for i in range(3): tot[i] += c[i]
    top = ' '.join(f'{a:08x}:{b / FR / 1000:.1f}' for a, b in r['top'][:ntop])
    print(f'{fps.get(r["path"], 0):5.1f} {s / FR / 1000:8.1f} {100*c[0]/s:5.1f} {100*c[1]/s:5.1f} {100*c[2]/s:5.1f}  {os.path.basename(r["path"])[:34]}\n{"":34}{top}')
s = sum(tot) or 1
print(f'\nALL: {s / FR / 1000 / max(len(rows), 1):.1f} k ins/frame/ROM; after break {100*tot[0]/s:.1f} %, after native exit {100*tot[1]/s:.1f} %, after interp branch {100*tot[2]/s:.1f} %')
