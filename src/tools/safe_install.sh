#!/bin/bash
# Install a new build as /boot.nds with a way back.
# Usage: safe_install.sh <new.nds> <known-good.nds> [label]
# 1. wait for the DSi, pull its logs (what happened before);
# 2. copy the known-good build to /OpenDSi_prev.nds (recovery: hold A+B while
#    powering on, Unlaunch menu, start OpenDSi_prev.nds);
# 3. push the new build to /OpenDSi.nds and /boot.nds, restart, and check that
#    it wrote its boot lines.
cd "$(dirname "$0")/../.."
NEW="$1"; GOOD="$2"; OUT="device_logs/install_$(date +%m%d_%H%M)_${3:-new}"; mkdir -p "$OUT"
for f in "$NEW" "$GOOD"; do [ -f "$f" ] || { echo "FAIL: no such file $f"; exit 1; }; done
dsi() { timeout 400 python3 -u src/tools/opendsi.py --wait 300 "$@"; }
last_boot() { python3 -c "import sys; s=open(sys.argv[1],errors='replace').read(); print(s[s.rfind(' BOOT version='):])" "$1"; }
until ping -c1 -t3 192.168.100.34 >/dev/null 2>&1; do sleep 30; done
echo "DSi up $(date)"; sleep 30
dsi ping logs:"$OUT/before" push:"$GOOD":/OpenDSi_prev.nds > "$OUT/l1.txt" 2>&1 || { echo "FAIL: step 1/2, nothing changed (see $OUT/l1.txt)"; exit 1; }
dsi ping push:"$NEW":/OpenDSi.nds push:"$NEW":/boot.nds reboot > "$OUT/l2.txt" 2>&1 || { echo "FAIL: step 3 push (see $OUT/l2.txt): check boot.nds before any restart"; exit 1; }
sleep 40
if dsi ping logs:"$OUT/boot" > "$OUT/l3.txt" 2>&1 && last_boot "$OUT/boot/BOOT.LOG" | grep -q " HEAP "; then
    echo "INSTALLED: /boot.nds = $NEW ($(date))"
else
    echo "FAIL: the new build did not come back ($(date)). Recovery: power off, hold A+B, power on, start OpenDSi_prev.nds"
fi
