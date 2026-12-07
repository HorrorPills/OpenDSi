#!/bin/bash
# One-command DSi test session (run on the Mac, then power the DSi on).
#  1. waits for the DSi, pulls all logs (also from a frozen earlier run)
#  2. installs src/OpenDSi.nds as /OpenDSi.nds and /boot.nds, reboots
#  3. runs FireRed + Seaglass 300 frames (autorun), streams the live log
#  4. pulls the logs and prints: boot timings, fps, state CRC check
# Expected state CRCs (host reference): FireRed 2fe9d890, Seaglass 7c666d41 (with sound DMA, 2026-11-25).
# Usage: src/tools/device_session.sh [wait_seconds]   (default 3 hours)
set -u
cd "$(dirname "$0")/../.."
WAIT="${1:-10800}"
STAMP="$(date +%Y%m%d_%H%M%S)"
OUT="device_logs/session_$STAMP"
mkdir -p "$OUT"
printf 'GBAPROBE 300 /roms/gba/Pokemon - FireRed Version (USA).gba\nGBAPROBE 300 /roms/gba/Pokemon Seaglass.gba\n' > "$OUT/autorun.txt"
python3 -u src/tools/opendsi.py --wait "$WAIT" \
    ping logs:"$OUT/before" \
    push:src/OpenDSi.nds:/OpenDSi.nds push:src/OpenDSi.nds:/boot.nds reboot \
    ping push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot \
    ping wait:90 logs:"$OUT/after" > "$OUT/link.txt" 2>&1
echo "== session $STAMP"
grep -hE "\[link\]" "$OUT/link.txt" | cut -c1-110
echo "== boot (last boots)"
grep -hE " BOOT | BOOT_DONE " "$OUT/after/BOOT.LOG" 2>/dev/null | tail -4 | cut -c1-140
echo "== GBA runs"
grep -h "GBA_RUN_END" "$OUT/after/TRAP.LOG" 2>/dev/null | tail -2 | \
    grep -oE "frames=[0-9]+|real_ms=[0-9]+|fps_x10=[0-9]+|state_crc=[0-9a-f]+" | paste - - - -
for c in 2fe9d890 7c666d41; do
    grep -q "state_crc=$c" "$OUT/after/TRAP.LOG" 2>/dev/null && echo "CRC $c: EXACT" || echo "CRC $c: MISSING/DIFFERENT"
done
echo "== crash log (last lines)"
tail -3 "$OUT/after/CRASH.LOG" 2>/dev/null | cut -c1-140
echo "logs: $OUT"
