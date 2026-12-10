#!/bin/bash
# Fast DSi benchmark: every ROM of a list from a savestate, all in ONE boot
# (autorun BATCH1, main.c). Replaces the 1800-frame one-ROM-per-boot library
# run (~2.5 h) with ~300 measured frames per ROM and no reboots in between.
#
# Usage: src/tools/fastbench.sh <label> <build.nds> [list] [from=1380] [to=1800] [measure=1500]
#   list: SD ROM paths, one per line (default device_logs/library/prof_list.txt)
#   from: frame of the savestate (made once by the Mac probe, cached)
#   measure: fps counted from this frame (multiple of 60; the frames before warm the translator)
#   to:   last frame; the DSi state CRC there must equal the Mac's continuous run
# EXTRA="LINE;LINE": more autorun lines (A/B switches: same binary, same layout)
# Output: device_logs/fast/<label>.tsv (batch.tsv columns) and a summary:
#   EXACT count, mean fps of the measured frames, per-ROM fps.
# Only one DSi job at a time: a lock directory (device_logs/dsi.lock) guards it.
set -u
cd "$(dirname "$0")/../.."
LABEL=$1; NDS=$2; LIST=${3:-device_logs/library/prof_list.txt}; FROM=${4:-1380}; TO=${5:-1800}; MEAS=${6:-1500}
K="START@300/90*36:4,A@330/45*72:4"            # the Mac triage keys (libtriage.py)
OUT=device_logs/fast; ST=device_logs/states/f$FROM; mkdir -p "$OUT" "$ST"
LOCK=device_logs/dsi.lock
mkdir "$LOCK" 2>/dev/null || { echo "DSi busy: $LOCK exists (remove it only if no DSi job runs)"; exit 3; }
trap 'python3 -c "import os;os.rmdir(\"$LOCK\")"' EXIT
T0=$(date +%s)
# 1. Mac: savestates at FROM and reference CRCs at TO (cached per ROM)
KEYS=$(python3 src/tools/keys2host.py "$K") python3 - "$LIST" "$FROM" "$TO" "$ST" <<'P' || exit 1
import sys, os, subprocess, hashlib
from concurrent.futures import ThreadPoolExecutor
lst, fr, to, st = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4]
roms = [l.rstrip('\n') for l in open(lst) if l.strip()]
def local(p): return 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + os.path.basename(p)
def key(p): return hashlib.md5(os.path.basename(p).encode()).hexdigest()[:10]
def one(p):
    s = f'{st}/{key(p)}.st'; r = f'{st}/{key(p)}.ref{to}'
    if not os.path.exists(s):
        e = dict(os.environ, SAVESTATE=s)
        subprocess.run(['src/tools/gbaprobe/gbaprobe', local(p), fr], capture_output=True, env=e)
    if not os.path.exists(r):
        o = subprocess.run(['src/tools/gbaprobe/gbaprobe', local(p), to], capture_output=True, text=True).stdout
        c = [l.split('crc=')[1].split()[0] for l in o.splitlines() if l.startswith('STATE_HASH')]
        open(r, 'w').write(c[0] if c else 'none')
    return os.path.exists(s)
ok = list(ThreadPoolExecutor(8).map(one, roms))
with open(f'{st}/list_{to}.txt', 'w') as f:
    for p in roms: f.write(f'{p}\t/OpenDSi/states/f{fr}_{key(p)}.st\t{to}\n')
print(f'states: {sum(ok)} of {len(roms)} ready')
sys.exit(0 if all(ok) else 1)
P
# 2. DSi: push the states not pushed yet, the build, the list, the autorun
PUSH=()
while IFS=$'\t' read -r rom sd end; do
  f="$ST/$(basename "$sd" | sed "s/^f${FROM}_//")"
  grep -qxF "$sd" "$ST/pushed.txt" 2>/dev/null || PUSH+=("push:$f:$sd")
done < "$ST/list_$TO.txt"
{ printf 'WIFIOFF ON\nKEYS %s\nMEASURE %s\n' "$K" "$MEAS"; [ -n "${EXTRA:-}" ] && echo "$EXTRA" | tr ';' '\n'; printf 'BATCH1 %s /OpenDSi/fast_list.txt\n' "$TO"; } > "$OUT/autorun.txt"
: > "$OUT/empty.tsv"; printf '0\n' > "$OUT/pos0.txt"
python3 src/tools/opendsi.py --wait 400 ping > /dev/null || { echo "DSi not reachable (ping)"; exit 2; }
timeout 900 python3 -u src/tools/opendsi.py --wait 300 ping mkdir:/OpenDSi/states ${PUSH[@]+"${PUSH[@]}"} push:"$NDS":/OpenDSi.nds push:"$NDS":/boot.nds \
    push:"$ST/list_$TO.txt":/OpenDSi/fast_list.txt push:"$OUT/empty.tsv":/OpenDSi/logs/batch.tsv \
    push:"$OUT/empty.tsv":/OpenDSi/logs/batchpcs.txt push:"$OUT/pos0.txt":/OpenDSi/batch.pos \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt rm:/OpenDSi/batch.stop reboot > "$OUT/$LABEL.start.log" 2>&1 \
    || { echo "push failed: $OUT/$LABEL.start.log"; tail -3 "$OUT/$LABEL.start.log"; exit 2; }
cut -f2 "$ST/list_$TO.txt" >> "$ST/pushed.txt"; sort -u -o "$ST/pushed.txt" "$ST/pushed.txt"
T1=$(date +%s)
# 3. Wait for the end: the DSi reboots once after the last ROM and joins Wi-Fi.
N=$(wc -l < "$ST/list_$TO.txt"); got=0
for i in $(seq 1 120); do
  sleep 20
  timeout 120 python3 -u src/tools/opendsi.py --wait 60 ping pull:/OpenDSi/logs/batch.tsv:"$OUT/$LABEL.tsv" \
      pull:/OpenDSi/logs/batchpcs.txt:"$OUT/$LABEL.pcs.txt" > "$OUT/$LABEL.pull.log" 2>&1 || continue
  got=$(grep -c . "$OUT/$LABEL.tsv" 2>/dev/null || echo 0)
  [ "$got" -ge "$N" ] && break
  timeout 60 python3 -u src/tools/opendsi.py --wait 30 pull:/OpenDSi/batch.pos:"$OUT/$LABEL.pos" > /dev/null 2>&1 || true
done
T2=$(date +%s)
# 4. Summary
python3 - "$OUT/$LABEL.tsv" "$ST" "$TO" "$N" <<'P'
import sys, os, hashlib, statistics as stt
tsv, st, to, n = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
rows = [l.rstrip('\n').split('\t') for l in open(tsv) if l[:1].isdigit()]
ex = 0; f = []
for r in rows:
    k = hashlib.md5(os.path.basename(r[8]).encode()).hexdigest()[:10]
    ref = open(f'{st}/{k}.ref{to}').read().strip()
    ok = r[1] == ref; ex += ok; f.append(int(r[3]) / 10)
    print(f'{int(r[3])/10:6.1f} {int(r[4])/10:6.1f} {"EXACT" if ok else "DIFF "} {r[5]:12s} {os.path.basename(r[8])[:44]}')
print(f'FAST rows={len(rows)} of {n} EXACT={ex} mean_fps={stt.mean(f) if f else 0:.2f} avg>=60={sum(x >= 60 for x in f)}')
P
echo "time: mac+push $((T1-T0)) s, dsi run+pull $((T2-T1)) s"
