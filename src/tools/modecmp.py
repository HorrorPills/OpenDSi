#!/usr/bin/env python3
"""Exact mode vs fast mode, per ROM (two fastbench runs of the same build).

Usage: modecmp.py <exact.tsv> <fast.tsv> [--md]
  Exact fps + state CRC check (against the Mac reference: fastbench summary),
  fast fps, fast CPU share (emulated GBA CPU delivered, 100 % = full speed),
  frames over one DSi frame, and the gameplay check of the fast run's
  screenshot (<fast>.sheet.txt from shotsheet.py: colours in the picture).
  Fast mode passes when every frame's work fits one DSi frame (vsync % = frames
  with work time < 100 % of a DSi frame; v148e builds), for every ROM. Missing
  rows and crash rows are listed (MISSING / CRASH_<KIND>).
"""
import sys, os, statistics as st

def load(p):
    d = {}
    for l in open(p):
        if not l[:1].isdigit(): continue
        r = l.rstrip('\n').split('\t')
        e = dict(idx=int(r[0]), crc=r[1], fps=int(r[3]) / 10, stop=r[5],
            fast=len(r) > 13 and r[11] == '1', cpu=int(r[12]) / 10 if len(r) > 13 else 100.0,
            over=int(r[13]) if len(r) > 13 else 0, vsync=None, ftmax=None, stack=None)
        if len(r) > 15:                                 # v148e: frame work time histogram (% of a DSi frame)
            hh = [int(x) for x in r[14].split(',')]
            if sum(hh): e['vsync'] = 100 * sum(hh[:4]) / sum(hh)
            e['ftmax'] = int(r[15])
        if len(r) > 17: e['stack'] = int(r[17])
        if len(r) > 23: e['want'] = int(r[22]) / 10; e['busy'] = int(r[23])   # v148j: wanted CPU %, mean work time %
        k = os.path.basename(r[8])
        if k in d and not bad(d[k]) and e['stop'].startswith('crash_'):   # v148m: row written, then a hang (screenshot SD write)
            d[k]['hang_after'] = e['stop']; continue
        d[k] = e
    return d

def bad(x):                                             # crash row or stack overflow: no valid result
    return x['stop'].startswith('crash_') or x['stop'] == 'stack_overflow'

E, F = load(sys.argv[1]), load(sys.argv[2])
md = '--md' in sys.argv
sheet = sys.argv[2][:-4] + '.sheet.txt'
status = {}                                             # manual play status (playstatus.tsv) beats the screenshot check
for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'playstatus.tsv')):
    if l.strip() and not l.startswith('#'): k = l.rstrip('\n').split('\t'); status[k[0]] = k[1]
played = {}
if os.path.exists(sheet):
    for l in open(sheet):
        k = l.split()
        if len(k) >= 2:
            played[int(k[0])] = 'NO SHOT' if 'NO SHOT' in l else ('CHECK' if 'FEW' in l else 'yes')
rows = []
for n in sorted(set(E) | set(F)):                       # every ROM: a missing row is a result too
    e, f = E.get(n), F.get(n)
    rows.append((e['fps'] if e else -1, n, e, f))
rows.sort()
def cell(x, k, fmt):
    if x is None: return 'MISSING'
    if bad(x): return x['stop'].upper()
    v = x[k]
    return '-' if v is None else fmt.format(v)
if md:
    print('| ROM | Exact fps | Fast fps | Fast vsync % | Fast max frame % | Fast CPU % | Played |')
    print('|---|---|---|---|---|---|---|')
for _, n, e, f in rows:
    pl = status.get(n, played.get(f['idx'], '?')) if f else '-'
    if f and f.get('hang_after'): pl += f' (then {f["hang_after"]})'
    c = (cell(e, 'fps', '{:.1f}'), cell(f, 'fps', '{:.1f}'), cell(f, 'vsync', '{:.1f}'), cell(f, 'ftmax', '{}'), cell(f, 'cpu', '{:.0f}'))
    if md:
        print(f"| {n[:40]} | {' | '.join(c)} | {pl} |")
    else:
        print(f"{c[0]:>8} {c[1]:>8} vsync {c[2]:>6} max {c[3]:>5} cpu {c[4]:>4} {pl:7s} {n[:44]}")
ok = [(e, f) for _, n, e, f in rows if e and f and not bad(e) and not bad(f)]
ef = [e['fps'] for e, f in ok]; ff = [f['fps'] for e, f in ok]; fc = [f['cpu'] for e, f in ok]
fv = [f['vsync'] for e, f in ok if f['vsync'] is not None]
nbad = sum(1 for _, n, e, f in rows if not e or not f or bad(e) or bad(f))
if ok:
    print(f"\nROMs {len(rows)} (valid in both modes: {len(ok)}, missing or crashed: {nbad})  exact: mean {st.mean(ef):.1f} fps, >=60: {sum(x >= 60 for x in ef)}"
          f"  |  fast: mean {st.mean(ff):.1f} fps, min {min(ff):.1f}, >=59.8: {sum(x >= 59.8 for x in ff)}, mean CPU {st.mean(fc):.0f} %"
          + (f", vsync mean {st.mean(fv):.1f} %, vsync >= 99 %: {sum(v >= 99 for v in fv)} of {len(fv)}" if fv else ''))
