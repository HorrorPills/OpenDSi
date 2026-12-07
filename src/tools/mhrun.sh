#!/bin/bash
# Divergence search: FireRed bench keys, 8600 frames, state hash every 60
# frames on the DSi, compared with the Mac core (scratch mh_host.txt).
# Usage: src/tools/mhrun.sh label   (installs src/OpenDSi.nds)
cd "$(dirname "$0")/../.."
OUT="device_logs/mh_$(date +%H%M%S)_$1"; mkdir -p "$OUT"
printf 'WIFIOFF ON\nMEMHASH\nKEYS %s\nGBAPROBE 8600 /roms/gba/Pokemon - FireRed Version (USA).gba\n' "$(cat src/tools/frbench_keys.txt)" > "$OUT/autorun.txt"
timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:src/OpenDSi.nds:/OpenDSi.nds push:src/OpenDSi.nds:/boot.nds reboot ping \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot ping > "$OUT/link1.txt" 2>&1
timeout 900 python3 -u src/tools/opendsi.py --wait 800 ping logs:"$OUT/after" > "$OUT/link2.txt" 2>&1
python3 - "$OUT/after/TRAP.LOG" "$2" <<'PY'
import sys,re
L=open(sys.argv[1]).read().splitlines()
start=max(i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l)
dev={int(m.group(1)):m.group(2) for l in L[start:] for m in [re.search(r'GBA_MH frame=(\d+) mh=([0-9a-f]+)',l)] if m}
host={int(m.group(1)):m.group(2) for l in open('/private/tmp/claude-501/-Users-rafal/c5291473-095d-4bf9-a927-3b202ae7b5a7/scratchpad/mh_host.txt') for m in [re.search(r'MH frame=(\d+) mh=([0-9a-f]+)',l)] if m}
first=next((f for f in sorted(host) if f in dev and dev[f]!=host[f]),None)
end=[l for l in L[start:] if 'GBA_RUN_END' in l]
print("compared",sum(1 for f in host if f in dev),"first divergence",first, re.search(r'state_crc=\w+',end[-1]).group(0) if end else "no end")
PY
