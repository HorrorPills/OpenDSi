#!/usr/bin/env python3
# Makes COMPATIBILITY.md from DSi library batch results (batch.tsv + the list
# it ran) and the Mac reference triage (libtriage.py). Later runs win over
# earlier ones for the same ROM.
# Usage: src/tools/compatlist.py <triage.tsv> [--md old.md] <batch.tsv>:<list.txt> [...] [--fixed name=note ...]
#   --note: one more line for the header (for example the builds tested).
#   --md: an earlier COMPATIBILITY.md; its rows stand for ROMs with no batch row here.
#   --fixed: a ROM fixed after its last DSi run (melonDS checked), with a note.
import os, sys, datetime

os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
args = sys.argv[1:]
fixed = {}
if '--fixed' in args:
    i = args.index('--fixed')
    for a in args[i + 1:]:
        k, v = a.split('=', 1); fixed[k] = v
    args = args[:i]
note_txt = ''
if '--note' in args:
    i = args.index('--note'); note_txt = args[i + 1]; del args[i:i + 2]
old = {}
if '--md' in args:
    i = args.index('--md')
    for l in open(args[i + 1]):
        c = [x.strip() for x in l.split('|')]
        if len(c) == 8 and c[1] not in ('Game', '---'): old[c[1]] = c[1:7]
    del args[i:i + 2]
tri = {l.split('\t')[0]: l.split('\t') for l in open(args[0]).read().splitlines()[1:]}
best = {}
for spec in args[1:]:
    bt, ls = spec.split(':')
    L = [l for l in open(ls).read().splitlines() if l]
    for l in open(bt, errors='replace').read().splitlines():
        c = l.split('\t')
        if len(c) >= 9:
            best[os.path.basename(L[int(c[0])])] = c

def speed(avg, mn):
    if avg >= 59.5 and mn >= 45: return 'Full speed'
    if avg >= 59.5: return 'Full speed, slow scenes'
    if avg >= 40: return 'Playable, below full speed'
    return 'Slow'

rows, cnt = [], {}
for name in sorted(tri, key=str.lower):
    t = tri[name]; c = best.get(name)
    note = ''
    if name in fixed:
        st, sp, avg = 'Works (fixed, DSi run pending)', '-', ''
        note = fixed[name]
    elif not c and name[:-4] in old and not old[name[:-4]][2].startswith('Works (fixed'):
        _, _, st, sp, avg, note = old[name[:-4]]
    elif not c:
        st, sp, avg = 'Not tested yet', '-', ''
    elif c[5] != 'frame_limit':
        st, sp, avg = 'Does not start' if int(c[2]) < 60 else 'Stops', '-', ''
        note = c[5]
    else:
        a, m = int(c[3]) / 10, int(c[4]) / 10
        st = 'Works' if c[1] == t[7] else 'Works (differs from the reference)'
        sp, avg = speed(a, m), f'{a:.1f} / {m:.1f}'
    if t[1].startswith('stop') and st.startswith('Stops'):
        note = (note + '; ' if note else '') + 'same on the reference core'
    cnt[st] = cnt.get(st, 0) + 1
    rows.append((name[:-4], t[6], st, sp, avg, note))

sp_cnt = {}
for r in rows:
    if r[3] != '-': sp_cnt[r[3]] = sp_cnt.get(r[3], 0) + 1
out = ['# OpenDSi GBA compatibility', '',
       f'Generated {datetime.date.today()} by `src/tools/compatlist.py` from DSi test runs.', '',
       'Test: each ROM runs 1800 GBA frames (30 s) on a real DSi with a fixed key script',
       '(START, then A). "Works" means the DSi ends in the same state as the reference',
       'core on the Mac (same state checksum). Speed: average fps / fps of the slowest',
       '60-frame window (60 fps = full speed). The first 30 s are often menus and intros:',
       'speed in later gameplay can differ.', ''] + ([note_txt, ''] if note_txt else []) + [
       '## Summary', '', '| Result | ROMs |', '|---|---|']
out += [f'| {k} | {v} |' for k, v in sorted(cnt.items(), key=lambda x: -x[1])]
out += ['', '| Speed (ROMs that work) | ROMs |', '|---|---|']
out += [f'| {k} | {v} |' for k, v in sorted(sp_cnt.items(), key=lambda x: -x[1])]
out += ['', '## ROMs', '', '| Game | Code | Result | Speed | fps avg / min | Note |', '|---|---|---|---|---|---|']
out += ['| ' + ' | '.join(str(x).replace('|', '/') for x in r) + ' |' for r in rows]
open('COMPATIBILITY.md', 'w').write('\n'.join(out) + '\n')
print('COMPATIBILITY.md:', len(rows), 'ROMs', cnt)
