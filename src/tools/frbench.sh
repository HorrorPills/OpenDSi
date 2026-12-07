#!/bin/bash
# FireRed gameplay benchmark on the DSi (scripted intro + Oak + bedroom walk,
# 8600 frames, no speed cap). Expected state CRC: ${2:-refs.txt firered_bench}.
# Usage: src/tools/frbench.sh [label] [ref]   (NDS= binary, default src/OpenDSi.nds = DEV build; EXTRA= autorun lines)
cd "$(dirname "$0")/../.."
. src/tools/refs.sh
REF="${2:-$(ref firered_bench)}"
# One restart per run (build and autorun pushed first): DSi hangs happen at restarts.
OUT="device_logs/frbench_$(date +%H%M%S)_${1:-run}"; mkdir -p "$OUT"
printf "WIFIOFF ON\nAFTERRUN REBOOT\n${EXTRA:+$EXTRA\n}" > "$OUT/autorun.txt"; : > "$OUT/empty.log";   # empty TRAP logs on the DSi: a finished run in them is this one (the Mac keeps every pulled log)
 printf 'KEYS %s\nGBAPROBE 8600 /roms/gba/Pokemon - FireRed Version (USA).gba\n' "$(cat src/tools/frbench_keys.txt)" >> "$OUT/autorun.txt"
timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"${NDS:-src/OpenDSi.nds}":/OpenDSi.nds push:"${NDS:-src/OpenDSi.nds}":/boot.nds \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt push:"$OUT/empty.log":/OpenDSi/logs/TRAP.OLD push:"$OUT/empty.log":/OpenDSi/logs/TRAP.LOG \
    reboot ping > "$OUT/l1.txt" 2>&1
timeout 900 python3 -u src/tools/opendsi.py --wait 850 ping logs:"$OUT/after" pull:/OpenDSi/logs/TRAP.OLD:"$OUT/after/TRAP.OLD" > "$OUT/l2.txt" 2>&1
python3 - "$OUT/after/TRAP.LOG" "$REF" <<'PY'
import sys,re,os
def run_of(path):   # the last FireRed run in the log, only if it ended (else None)
    if not os.path.exists(path): return None
    L=open(path,errors='replace').read().splitlines()
    s=[i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l and 'FireRed' in l]
    if not s: return None
    L=L[s[-1]:]
    return L if any('GBA_RUN_END' in l for l in L) else None
note=''
L=run_of(sys.argv[1])
if L is None:   # a restart after the run (AFTERRUN REBOOT, log rotation): the run is in TRAP.OLD
    L=run_of(sys.argv[1][:-3]+'OLD'); note=' (TRAP.OLD)'
if L is None:
    print("NO_RESULT (no finished FireRed run in TRAP.LOG / TRAP.OLD)"); sys.exit(0)
end=[l for l in L if 'GBA_RUN_END' in l][-1]
g=lambda k,l: int(re.search(k+r'=(\d+)',l).group(1))
crc=re.search(r'state_crc=([0-9a-f]+)',end).group(1)
start=max(i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l)
fr=[l for l in L[start:] if 'GBA_FRAME' in l]
w=[]
for a,b in zip(fr,fr[1:]):
    dt=g('real_ms',b)-g('real_ms',a); w.append(60000/dt if dt else 0)
w.sort()
print(f"frames={g('frames',end)} real_ms={g('real_ms',end)} avg_fps={g('fps_x10',end)/10} min={w[0]:.1f} p10={w[len(w)//10]:.1f} median={w[len(w)//2]:.1f} full60={sum(x>=59 for x in w)*100//len(w)}% misses={g('page_misses',end)} miss_ms={g('miss_ms',end)} crc={crc} {'EXACT' if crc==sys.argv[2] else 'DIFF'}{note}")
PY
echo "$OUT"
