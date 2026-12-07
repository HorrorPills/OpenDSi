#!/bin/bash
# Per-frame divergence check 1200-1206 (FireRed bench keys) vs the Mac core.
# Usage: src/tools/mh2run.sh "<extra autorun lines>" label   (DSi already has the build)
cd "$(dirname "$0")/../.."
OUT="device_logs/mh2_$(date +%H%M%S)_$2"; mkdir -p "$OUT"
printf 'WIFIOFF ON\n%bMEMHASH2 1200 1206\nKEYS %s\nGBAPROBE 1207 /roms/gba/Pokemon - FireRed Version (USA).gba\n' "$1" "$(cat src/tools/frbench_keys.txt)" > "$OUT/autorun.txt"
timeout 300 python3 -u src/tools/opendsi.py --wait 240 ping push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot ping > "$OUT/l1.txt" 2>&1
timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping logs:"$OUT/after" > "$OUT/l2.txt" 2>&1
python3 - "$OUT/after/TRAP.LOG" <<'PY'
import sys,re
L=open(sys.argv[1]).read().splitlines()
start=max(i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l)
pat=re.compile(r'frame=(\d+) (r=.*)')
dev={int(m.group(1)):m.group(2) for l in L[start:] if 'GBA_MH2' in l for m in [pat.search(l)] if m}
host={int(m.group(1)):m.group(2) for l in open('/private/tmp/claude-501/-Users-rafal/c5291473-095d-4bf9-a927-3b202ae7b5a7/scratchpad/mh2_host.txt') for m in [pat.search(l)] if m}
bad=[f for f in sorted(dev) if f in host and dev[f]!=host[f]]
print("frames",len(dev),"first diff",bad[0] if bad else None)
PY
