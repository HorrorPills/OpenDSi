#!/usr/bin/env python3
"""Compare fast DSi runs (src/tools/fastbench.sh output, device_logs/fast/<label>.tsv).

Usage: fastcmp.py A.tsv B.tsv [A2.tsv]
  Per ROM: fps of A and B, change in %, CRC state. With A2 (a repeat of A):
  the run-to-run noise per ROM and in the mean, so a change can be judged
  (same binary + A/B switch: no layout noise; what is left is the DSi itself).
"""
import sys, os, statistics as st
def load(p):
    d = {}
    for l in open(p):
        if not l[:1].isdigit(): continue
        r = l.rstrip('\n').split('\t')
        d[os.path.basename(r[8])] = (int(r[3]) / 10, r[1], r[5])
    return d
A, B = load(sys.argv[1]), load(sys.argv[2])
A2 = load(sys.argv[3]) if len(sys.argv) > 3 else None
rows = []
for n in A:
    if n not in B or not A[n][0] or not B[n][0]: continue
    a, b = A[n][0], B[n][0]
    d = 100 * (b - a) / a
    noise = 100 * abs(A2[n][0] - a) / a if A2 and n in A2 and A2[n][0] else None
    crc = 'same' if A[n][1] == B[n][1] else 'CRC DIFFERS'
    rows.append((d, a, b, noise, crc, n))
rows.sort()
for d, a, b, noise, crc, n in rows:
    print(f'{a:6.1f} {b:6.1f} {d:+6.1f}%' + (f'  noise {noise:4.1f}%' if noise is not None else '') + f'  {crc:5s} {n[:40]}')
ds = [r[0] for r in rows]
print(f'\nROMs {len(rows)}  mean change {st.mean(ds):+.2f}%  median {st.median(ds):+.2f}%  '
      f'better>1%: {sum(d > 1 for d in ds)}  worse<-1%: {sum(d < -1 for d in ds)}')
if A2:
    nz = [r[3] for r in rows if r[3] is not None]
    common = [n for n in A if n in A2 and A[n][0] and A2[n][0]]
    mean_rep = st.mean(100 * (A2[n][0] - A[n][0]) / A[n][0] for n in common)
    print(f'noise (A vs A2): per ROM median {st.median(nz):.2f}%  max {max(nz):.2f}%  mean shift {mean_rep:+.2f}%')
print(f'mean fps A {st.mean(r[1] for r in rows):.2f}  B {st.mean(r[2] for r in rows):.2f}')
