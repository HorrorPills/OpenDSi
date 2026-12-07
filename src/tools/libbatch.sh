#!/bin/bash
# DSi library batch (autorun BATCH, main.c): one ROM per boot, results in
# /OpenDSi/logs/batch.tsv on the SD.
# Usage:
#   src/tools/libbatch.sh start <build.nds> <list.txt> [frames=1800]
#       list.txt: SD paths, one per line (e.g. /roms/gba/library/X.gba).
#       Pushes the build, the list, an empty batch.tsv and the autorun, then
#       reboots; then keeps a link listener running (the boot gate waits for
#       the link, max 60 s: without a listener each ROM costs 60 s more).
#   src/tools/libbatch.sh stop     push batch.stop in a boot window, pull the results
#   src/tools/libbatch.sh resume   the autorun again (batch.pos on the SD keeps the place)
# Only one DSi job at a time: stop the listener (stop) before other DSi work.
# start deletes an old batch.stop (a stop pushed after BATCH_DONE stays on
# the SD and would end the next batch at its first item).
cd "$(dirname "$0")/../.."
OUT=device_logs/library; mkdir -p "$OUT"
PIDF="$OUT/listener.pid"
K="START@300/90*36:4,A@330/45*72:4"            # the Mac triage keys (libtriage.py)
listener() {
    nohup bash -c 'while :; do timeout 1000 python3 -u src/tools/opendsi.py --wait 900 ping >/dev/null 2>&1; sleep 1; done' >/dev/null 2>&1 &
    echo $! > "$PIDF"
}
unlisten() { [ -f "$PIDF" ] && { pkill -P "$(cat "$PIDF")" 2>/dev/null; kill "$(cat "$PIDF")" 2>/dev/null; python3 -c "import os;os.remove('$PIDF')"; }; pkill -f "opendsi.py --wait 900 ping" 2>/dev/null; true; }
case "$1" in
start)
    NDS="$2"; LIST="$3"; FR="${4:-1800}"
    unlisten
    printf 'WIFIOFF ON\nKEYS %s\nBATCH %s /OpenDSi/batch_list.txt\n' "$K" "$FR" > "$OUT/autorun.txt"
    : > "$OUT/empty.tsv"; printf '0\n' > "$OUT/pos0.txt"
    timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"$NDS":/OpenDSi.nds push:"$NDS":/boot.nds \
        push:"$LIST":/OpenDSi/batch_list.txt push:"$OUT/empty.tsv":/OpenDSi/logs/batch.tsv push:"$OUT/empty.tsv":/OpenDSi/logs/batchpcs.txt \
        push:"$OUT/pos0.txt":/OpenDSi/batch.pos push:"$OUT/autorun.txt":/OpenDSi/autorun.txt \
        rm:/OpenDSi/batch.stop reboot \
        > "$OUT/start.log" 2>&1
    tail -2 "$OUT/start.log"
    listener; echo "listener pid $(cat "$PIDF")";;
resume)
    unlisten
    timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"$OUT/autorun.txt":/OpenDSi/autorun.txt reboot > "$OUT/resume.log" 2>&1
    tail -1 "$OUT/resume.log"; listener;;
stop)
    unlisten
    : > "$OUT/stop.txt"
    timeout 600 python3 -u src/tools/opendsi.py --wait 500 ping push:"$OUT/stop.txt":/OpenDSi/batch.stop > "$OUT/stop.log" 2>&1
    sleep 8     # the DSi reads batch.stop at the end of its 4 s window
    timeout 300 python3 -u src/tools/opendsi.py --wait 200 ping pull:/OpenDSi/logs/batch.tsv:"$OUT/batch.tsv" \
        pull:/OpenDSi/logs/batchpcs.txt:"$OUT/batchpcs.txt" pull:/OpenDSi/batch.pos:"$OUT/batch.pos" >> "$OUT/stop.log" 2>&1
    cp "$OUT/batch.tsv" "$OUT/batch_$(date +%Y%m%d_%H%M).tsv"; [ -f "$OUT/batchpcs.txt" ] && cp "$OUT/batchpcs.txt" "$OUT/batchpcs_$(date +%Y%m%d_%H%M).txt"     # keep every pull (a later start empties the SD copy)
    tail -3 "$OUT/stop.log"; wc -l "$OUT/batch.tsv";;
*) sed -n 2,14p "$0";;
esac
