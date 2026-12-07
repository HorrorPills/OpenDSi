#!/bin/bash
# Wait until the DSi answers, then run Lazarus benches: label:EXTRA ...
cd "$(dirname "$0")/../.."
until ping -c 1 -t 3 192.168.100.34 >/dev/null 2>&1; do sleep 30; done
sleep 20
for spec in "$@"; do
    label="${spec%%:*}"; extra="${spec#*:}"; [ "$extra" = "$spec" ] && extra=""
    echo "== $label ($extra)"
    EXTRA="$extra" src/tools/lzbench.sh "$label" ${REF:-bf3c8c5c} 2>&1 | grep -E "frames=|FAIL" | head -2
done
