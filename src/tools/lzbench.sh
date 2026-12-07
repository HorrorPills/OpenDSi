#!/bin/bash
# Lazarus gameplay benchmark on the DSi: scripted A every 40 frames from 1900
# (intro, overworld, indoor scenes, starter), 12000 frames, no speed cap.
# Expected state CRC: see TEST_LOG 1r (Mac core, with sound DMA).
cd "$(dirname "$0")/../.."
# One restart per run (build and autorun pushed first): DSi hangs happen at restarts.
OUT="device_logs/lzbench_$(date +%H%M%S)_${1:-run}"; mkdir -p "$OUT"
printf "WIFIOFF ON\nAFTERRUN REBOOT\n${EXTRA:+$EXTRA\n}" > "$OUT/autorun.txt"; : > "$OUT/empty.log";   # empty TRAP logs on the DSi: a finished run in them is this one (the Mac keeps every pulled log)
 # ROM= (name in /roms/gba), FRAMES=, KEYS=: other games with the same scripted run (defaults: the Lazarus bench).
printf 'KEYS %s\nGBAPROBE %s /roms/gba/%s\n' "${KEYS:-A@1900/40*253:4}" "${FRAMES:-12000}" "${ROM:-Pokemon Lazarus v2.0.gba}" >> "$OUT/autorun.txt"
timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"${NDS:-src/OpenDSi.nds}":/OpenDSi.nds push:"${NDS:-src/OpenDSi.nds}":/boot.nds \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt push:"$OUT/empty.log":/OpenDSi/logs/TRAP.OLD push:"$OUT/empty.log":/OpenDSi/logs/TRAP.LOG \
    reboot ping > "$OUT/l1.txt" 2>&1
timeout 900 python3 -u src/tools/opendsi.py --wait 850 ping logs:"$OUT/after" pull:/OpenDSi/logs/TRAP.OLD:"$OUT/after/TRAP.OLD" > "$OUT/l2.txt" 2>&1
python3 - "$OUT/after/TRAP.LOG" "$2" "${ROM:-Pokemon Lazarus v2.0.gba}" <<'PY'
import sys,re,os
def run_of(path):   # the last run of this ROM in the log, only if it ended (else None)
    if not os.path.exists(path): return None
    L=open(path,errors='replace').read().splitlines()
    s=[i for i,l in enumerate(L) if 'GBA_RUN_BEGIN' in l and l.split('path=')[-1].split(' size=')[0].endswith('/'+sys.argv[3])]
    if not s: return None
    L=L[s[-1]:]
    return L if any('GBA_RUN_END' in l for l in L) else None
note=''
L=run_of(sys.argv[1])
if L is None:   # a restart after the run (AFTERRUN REBOOT, log rotation): the run is in TRAP.OLD
    L=run_of(sys.argv[1][:-3]+'OLD'); note=' (TRAP.OLD)'
if L is None:
    print("NO_RESULT (no finished run of this ROM in TRAP.LOG / TRAP.OLD)"); sys.exit(0)
start=0
end=[l for l in L[start:] if 'GBA_RUN_END' in l][-1]
g=lambda k,l: int(re.search(k+r'=(\d+)',l).group(1))
fr=[l for l in L[start:] if 'GBA_FRAME' in l]
w=sorted(60000/(g('real_ms',b)-g('real_ms',a)) for a,b in zip(fr,fr[1:]) if g('real_ms',b)>g('real_ms',a))
crc=re.search(r'state_crc=([0-9a-f]+)',end).group(1)
warn=' WARN_STUBS_IN_MAIN_RAM' if any('STUBS_IN_MAIN_RAM' in l for l in L[start:]) else ''
print(f"frames={g('frames',end)} avg_fps={g('fps_x10',end)/10} min={w[0]:.1f} p10={w[len(w)//10]:.1f} median={w[len(w)//2]:.1f} full60={sum(x>=59 for x in w)*100//len(w)}% crc={crc} {'EXACT' if crc==sys.argv[2] else 'DIFF'}{warn}{note}")
PY
echo "$OUT"
