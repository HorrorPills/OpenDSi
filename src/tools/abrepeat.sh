#!/bin/bash
# Interleaved A/B exact bench with a noise band: A B A B ... (N rounds) on one
# ROM list, then abcmp.py: per ROM the mean of each build, the spread of the
# repeats, and a verdict (SLOWER / FASTER only when the gap is larger than the
# repeat spread). Answers "real change or DSi noise?" without guessing.
# Usage: src/tools/abrepeat.sh <label> <A.nds> <B.nds> <list> [rounds=2]
set -u
cd "$(dirname "$0")/../.."
L=$1; A=$2; B=$3; LIST=$4; N=${5:-2}
for i in $(seq 1 "$N"); do
  for x in A B; do
    nds=$A; [ $x = B ] && nds=$B
    while [ -d device_logs/dsi.lock ]; do sleep 30; done
    src/tools/fastbench.sh "${L}_${x}$i" "$nds" "$LIST" 2>&1 | grep -E "^FAST |CRASH|WARNING"
  done
done
python3 src/tools/abcmp.py "$L" "$N"
