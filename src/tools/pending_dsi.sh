#!/bin/bash
# Pending DSi measurements after the night of 2026-11-26 (run after a power
# cycle): Lazarus with ARM LDM/STM + short-backward hook, hotness threshold
# variants, FireRed bench, then the release build back on the DSi.
cd "$(dirname "$0")/../.."
source env.sh >/dev/null 2>&1
(cd src && make DEV=1 2>&1 | grep -iE " error" )
echo "== Lazarus (default threshold 12)"; src/tools/lzbench.sh night_default 1cee621f
for t in 6 13; do
    OUT="device_logs/lzbench_$(date +%H%M%S)_hot$t"; mkdir -p "$OUT"
    printf 'WIFIOFF ON\nXLHOT %s\nKEYS A@1900/40*253:4\nGBAPROBE 12000 /roms/gba/Pokemon Lazarus v2.0.gba\n' "$t" > "$OUT/autorun.txt"
    timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot ping > "$OUT/l1.txt" 2>&1
    timeout 900 python3 -u src/tools/opendsi.py --wait 850 ping logs:"$OUT/after" > "$OUT/l2.txt" 2>&1
    echo "== Lazarus XLHOT $t: $(grep -h GBA_RUN_END "$OUT/after/TRAP.LOG" | tail -1 | grep -oE 'fps_x10=[0-9]+|state_crc=[0-9a-f]+' | paste -sd' ' -)"
done
echo "== FireRed"; src/tools/frbench.sh night
(cd src && make 2>&1 | grep -iE " error")
timeout 300 python3 -u src/tools/opendsi.py --wait 200 ping push:src/OpenDSi.nds:/OpenDSi.nds push:src/OpenDSi.nds:/boot.nds 2>&1 | grep -E "CRC OK|FAIL"
echo "release build installed"
