#!/bin/bash
# Interleaved sweep of autorun variants on ONE binary (no layout noise):
# rounds x variants, exact mode bench of one ROM list, then per-variant
# mean fps per round and the per-ROM change against variant 1.
# Usage: src/tools/varsweep.sh <label> <build.nds> <list> <rounds> "<EXTRA 1>" "<EXTRA 2>" ...
#   EXTRA: autorun lines separated by ';' (e.g. "HEAPOFF 0,0,0"); "-" = none.
set -u
cd "$(dirname "$0")/../.."
L=$1; NDS=$2; LIST=$3; N=$4; shift 4
V=("$@")
for r in $(seq 1 "$N"); do
  for i in "${!V[@]}"; do
    x=${V[$i]}; [ "$x" = "-" ] && x=""
    T="${L}_v$((i+1))r$r"
    for try in 1 2 3; do                     # a run lost to the lock (another job took it) is retried, not skipped
      while [ -d device_logs/dsi.lock ]; do sleep 30; done
      EXTRA="$x" src/tools/fastbench.sh "$T" "$NDS" "$LIST" 2>&1 | grep -E "^FAST |CRASH|WARNING|lock"
      [ -s "device_logs/fast/$T.tsv" ] && break
      echo "WARNING: $T no result (try $try)"
    done
  done
done
python3 - "$L" "$N" "${#V[@]}" "$@" <<'P'
import sys, statistics
L, N, K = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]); names = sys.argv[4:]
def load(p):
    d = {}
    for l in open(p):
        f = l.rstrip('\n').split('\t')
        if len(f) > 8 and f[5] == 'frame_limit': d[f[8].split('/')[-1]] = int(f[3]) / 10
    return d
import os
miss = [(v, r) for v in range(1, K + 1) for r in range(1, N + 1) if not os.path.exists(f'device_logs/fast/{L}_v{v}r{r}.tsv')]
if miss: print('WARNING: missing runs (variant, round):', miss, '- means use the rounds that exist')
R = {(v, r): load(f'device_logs/fast/{L}_v{v}r{r}.tsv') for v in range(1, K + 1) for r in range(1, N + 1) if (v, r) not in miss}
RN = {v: [r for r in range(1, N + 1) if (v, r) in R] for v in range(1, K + 1)}
roms = sorted(set.intersection(*[set(x) for x in R.values()]))
base = {n: statistics.mean(R[(1, r)][n] for r in RN[1]) for n in roms}
print(f'ROMs {len(roms)}, rounds {N}')
for v in range(1, K + 1):
    means = [statistics.mean(R[(v, r)][n] for n in roms) for r in RN[v]]
    ch = [statistics.mean(R[(v, r)][n] for r in RN[v]) / base[n] - 1 for n in roms]
    print(f'variant {v} [{names[v-1]}]: mean fps per round ' + ' '.join(f'{m:.2f}' for m in means) +
          f' | per-ROM change vs 1: median {100*statistics.median(ch):+.2f} %, mean {100*statistics.mean(ch):+.2f} %')
P
