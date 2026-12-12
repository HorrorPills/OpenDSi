#!/usr/bin/env python3
"""Verdict of an interleaved A/B repeat (abrepeat.sh): device_logs/fast/<label>_A1..AN, _B1..BN.

Per ROM: mean fps of A and B, change in %, the repeat spread (largest
max-min of A or B in % of the mean), verdict: SLOWER / FASTER when |change|
is larger than the spread, else noise. Summary: median change, the ROMs
with a verdict, and the mean of all ROMs with its own spread.
Usage: abcmp.py <label> <rounds>
"""
import sys, os, statistics as st
L, N = sys.argv[1], int(sys.argv[2])
def load(p):
    d = {}
    for l in open(p):
        if not l[:1].isdigit(): continue
        r = l.rstrip('\n').split('\t')
        if int(r[3]): d[os.path.basename(r[8])] = int(r[3]) / 10
    return d
A = [load(f'device_logs/fast/{L}_A{i}.tsv') for i in range(1, N + 1)]
B = [load(f'device_logs/fast/{L}_B{i}.tsv') for i in range(1, N + 1)]
names = sorted(set.intersection(*[set(x) for x in A + B]))
rows = []
for n in names:
    a = [x[n] for x in A]; b = [x[n] for x in B]
    ma, mb = st.mean(a), st.mean(b)
    ch = 100 * (mb - ma) / ma
    spread = max(100 * (max(a) - min(a)) / ma, 100 * (max(b) - min(b)) / mb)
    v = 'SLOWER' if ch < -spread else 'FASTER' if ch > spread else 'noise'
    rows.append((ch, ma, mb, spread, v, n))
rows.sort()
for ch, ma, mb, sp, v, n in rows:
    print(f'{ma:6.1f} {mb:6.1f} {ch:+6.1f}%  spread {sp:4.1f}%  {v:6s} {n[:40]}')
ch = [r[0] for r in rows]
ma = [st.mean(x[n] for n in names) for x in A]; mb = [st.mean(x[n] for n in names) for x in B]
print(f'\nROMs {len(rows)}, rounds {N}: median change {st.median(ch):+.2f}%, SLOWER {sum(r[4] == "SLOWER" for r in rows)}, FASTER {sum(r[4] == "FASTER" for r in rows)}')
print(f'mean fps per round A {" ".join(f"{x:.2f}" for x in ma)} | B {" ".join(f"{x:.2f}" for x in mb)}'
      f'  -> {"B SLOWER" if max(mb) < min(ma) else "B FASTER" if min(mb) > max(ma) else "no clear difference (rounds overlap)"}')
