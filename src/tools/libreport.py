#!/usr/bin/env python3
# Library report: DSi batch results (batch.tsv) against the Mac triage
# (gba_triage.tsv, libtriage.py). Verdict per ROM:
#   EXACT  same state CRC as the Mac after the same frames and keys
#   DIFF   ran to the end, other CRC (the DSi differs from the reference)
#   STOP   the DSi core stopped (reason in the line)
#   HANG   the DSi started the ROM (index < batch.pos) and wrote no result
#   todo   not reached yet
# Speed: avg = average fps; min = slowest 60-frame window (from frame 120).
# Usage: src/tools/libreport.py [batch.tsv] [gba_triage.tsv] [gba_list.txt] [batch.pos]
import os, sys
from collections import Counter

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
D = 'device_logs/library'
bt, tr, ls, ps = (sys.argv[1:] + [None] * 4)[:4]
bt = bt or f'{D}/batch.tsv'; tr = tr or f'{D}/gba_triage.tsv'
ls = ls or f'{D}/gba_list.txt'; ps = ps or f'{D}/batch.pos'
mac = {}
for l in open(tr).read().splitlines()[1:]:
    c = l.split('\t'); mac[c[0]] = c
lst = [l for l in open(ls).read().splitlines() if l]
pos = int(open(ps).read().split()[0]) if os.path.exists(ps) and open(ps).read().split() else 0
dsi = {}
for l in open(bt, errors='replace').read().splitlines():
    c = l.split('\t')
    if len(c) >= 9: dsi[int(c[0])] = c
rows = []
for i, p in enumerate(lst):
    name = os.path.basename(p)
    m = mac.get(name, [name, '?', '', '', '', '', '', ''])
    d = dsi.get(i)
    if d:
        crc, frames, avg, mn, reason = d[1], int(d[2]), int(d[3]) / 10, int(d[4]) / 10, d[5]
        if reason != 'frame_limit': v = 'STOP'
        elif crc == m[7]: v = 'EXACT'
        else: v = 'DIFF'
        prof = (d[9] + ' ' + d[10]) if len(d) >= 11 else ''
        rows.append((v, name, avg, mn, reason, m[1], m[4], prof))
    elif i < pos: rows.append(('HANG', name, 0, 0, '', m[1], m[4], ''))
    else: rows.append(('todo', name, 0, 0, '', m[1], m[4], ''))
c = Counter(r[0] for r in rows)
done = [r for r in rows if r[0] in ('EXACT', 'DIFF')]
full = sum(1 for r in done if r[2] >= 59.5)
print(f'{len(rows)} ROMs, reached {pos}:', dict(c.most_common()))
if done:
    print(f'speed (ran to the end, {len(done)}): avg >= 60 fps: {full} ({100 * full // len(done)} %), '
          f'min window >= 45: {sum(1 for r in done if r[3] >= 45)}')
out = f'{D}/gba_report.tsv'
with open(out, 'w') as f:
    f.write('verdict\trom\tavg_fps\tmin_fps\tdsi_stop\tmac_verdict\tsave\tprofile\n')
    for r in sorted(rows, key=lambda r: (r[0] != 'HANG', r[0] != 'STOP', r[0] != 'DIFF', r[2])):
        f.write('\t'.join(str(x) for x in r) + '\n')
for r in rows:
    if r[0] in ('HANG', 'STOP', 'DIFF'): print(f'  {r[0]:5} {r[1]} {r[4]} (Mac: {r[5]})')
slow = sorted((r for r in done if r[2] < 59.5 and r[7]), key=lambda r: r[2])
if slow:
    # profile columns (batch.tsv v101+): per mille phases interp,native,xl,transl,halt,sync,frame,sd,other
    # and PC regions itcm,arena,mainram,other
    print('slow ROMs (avg < 60), DSi time in %: interp native dispatch transl halt | pc: itcm arena mainram')
    for r in slow[:40]:
        ph, pc = r[7].split(' ')
        p = [int(x) / 10 for x in ph.split(',')]; q = [int(x) / 10 for x in pc.split(',')]
        print(f'  {r[2]:5.1f} {p[0]:5.1f} {p[1]:5.1f} {p[2]:5.1f} {p[3]:5.1f} {p[4]:5.1f} | {q[0]:5.1f} {q[1]:5.1f} {q[2]:5.1f}  {r[1]}')
print('out:', out)
