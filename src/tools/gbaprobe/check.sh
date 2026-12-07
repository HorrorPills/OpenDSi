#!/bin/bash
# Exactness + speed check of the GBA core on the Mac. Compare with ref.txt.
cd "$(dirname "$0")/../../.."
for spec in "FR|TEST_ROMS/gba/Pokemon - FireRed Version (USA).gba" "SG|TEST_ROMS/gba (custom romhack)/Pokemon Seaglass.gba"; do
  for fr in 300 1800; do
    n=${spec%%|*}; f=${spec#*|}
    t0=$(python3 -c 'import time;print(time.time())')
    out=$(${PAGED:+env PAGED=1} src/tools/gbaprobe/gbaprobe "$f" $fr 2>&1)
    t1=$(python3 -c 'import time;print(time.time())')
    ins=$(echo "$out" | grep -o 'instructions=[0-9]*' | head -1)
    h=$(echo "$out" | grep -o 'STATE_HASH crc=[0-9a-f]* cycles=[0-9]*')
    printf "%s %5d %s %s  %.2fs\n" $n $fr "$ins" "$h" $(python3 -c "print($t1-$t0)")
  done
done
