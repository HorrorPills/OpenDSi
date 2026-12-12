#!/bin/bash
# Fast DSi benchmark: every ROM of a list from a savestate, all in ONE boot
# (autorun BATCH1, main.c). ~300 measured frames of REAL GAMEPLAY per ROM.
#
# Usage: src/tools/fastbench.sh <label> <build.nds> [list]
#   list: SD ROM paths, one per line (default device_logs/library/prof_list.txt)
# Per ROM (src/tools/playkeys.tsv, checked with playcheck.py): key script and
# state frame S. The Mac probe makes the savestate at S (cached); the DSi runs
# S..S+420, fps counted from S+120 (the frames before warm the translator);
# the DSi state CRC at S+420 must equal the Mac's continuous run.
# OLDKEYS=1: the old global keys and S=1380 for every ROM (results before v144j).
# PCWIN AUTO: the PC/phase profile covers only each ROM's measure window (older builds: all frames).
# EXTRA="LINE;LINE": more autorun lines (A/B switches: same binary, same layout)
# Output: device_logs/fast/<label>.tsv (batch.tsv columns) and a summary.
# Only one DSi job at a time: a lock directory (device_logs/dsi.lock) guards it.
set -u
cd "$(dirname "$0")/../.."
LABEL=$1; NDS=$2; LIST=${3:-device_logs/library/prof_list.txt}
OUT=device_logs/fast; ST=device_logs/states/play; mkdir -p "$OUT" "$ST"
LOCK=device_logs/dsi.lock
mkdir "$LOCK" 2>/dev/null || { echo "DSi busy: $LOCK exists (remove it only if no DSi job runs)"; exit 3; }
trap 'python3 -c "import os;os.rmdir(\"$LOCK\")"' EXIT
T0=$(date +%s)
# 1. Mac: savestates at S and reference CRCs at S+420 (cached per ROM + keys + S)
python3 - "$LIST" "$ST" "$LABEL" <<'P' || exit 1
import sys, os, subprocess, hashlib
sys.path.insert(0, 'src/tools'); import playkeys
from concurrent.futures import ThreadPoolExecutor
lst, st, label = sys.argv[1:4]
T = playkeys.table(); old = os.environ.get('OLDKEYS') == '1'
roms = [l.rstrip('\n') for l in open(lst) if l.strip()]
def cfg(p):
    n = os.path.basename(p)
    k = 'START@300/90*36:4,A@330/45*72:4' if old else playkeys.keys_for(n, T)
    S = 1380 if old else playkeys.start_for(n, T)
    return n, k, S, hashlib.md5(f'{n}|{k}|{S}'.encode()).hexdigest()[:12]
def one(p):
    n, k, S, h = cfg(p); s = f'{st}/{h}.st'; r = f'{st}/{h}.ref'
    e = dict(os.environ, KEYS=playkeys.to_host(k))
    if not os.path.exists(s):
        subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(S)], capture_output=True, env=dict(e, SAVESTATE=s))
    if not os.path.exists(r):
        o = subprocess.run(['src/tools/gbaprobe/gbaprobe', 'GBA_NDS_ROMS_FOR_TESTING/GBA/' + n, str(S + 420)], capture_output=True, text=True, env=e).stdout
        c = [l.split('crc=')[1].split()[0] for l in o.splitlines() if l.startswith('STATE_HASH')]
        open(r, 'w').write(c[0] if c else 'none')
    return os.path.exists(s)
ok = list(ThreadPoolExecutor(8).map(one, roms))
with open(f'{st}/list_{label}.txt', 'w') as f, open(f'{st}/map_{label}.txt', 'w') as m:
    for p in roms:
        n, k, S, h = cfg(p)
        f.write(f'{p}\t/OpenDSi/states/p_{h}.st\t{S + 420}\t{k}\t{S + 120}\n'); m.write(f'{n}\t{h}\n')
print(f'states: {sum(ok)} of {len(roms)} ready')
sys.exit(0 if all(ok) else 1)
P
L="$ST/list_$LABEL.txt"
# 2. DSi: push the states not pushed yet, the build, the list, the autorun
PUSH=()
while IFS=$'\t' read -r rom sd end keys meas; do
  f="$ST/$(basename "$sd" | sed "s/^p_//")"
  grep -qxF "$sd" "$ST/pushed.txt" 2>/dev/null || PUSH+=("push:$f:$sd")
done < "$L"
{ printf 'WIFIOFF ON\nKEYS START@300/90*36:4,A@330/45*72:4\nMEASURE 1500\nPCWIN AUTO\n'; [ -n "${EXTRA:-}" ] && echo "$EXTRA" | tr ';' '\n'; printf 'BATCH1 1800 /OpenDSi/fast_list.txt\n'; } > "$OUT/autorun.txt"
: > "$OUT/empty.tsv"; printf '0\n' > "$OUT/pos0.txt"
python3 src/tools/opendsi.py --wait 400 ping > /dev/null || { echo "DSi not reachable (ping)"; exit 2; }
timeout 1200 python3 -u src/tools/opendsi.py --wait 300 ping mkdir:/OpenDSi/states ${PUSH[@]+"${PUSH[@]}"} push:"$NDS":/OpenDSi.nds push:"$NDS":/boot.nds \
    push:"$L":/OpenDSi/fast_list.txt push:"$OUT/empty.tsv":/OpenDSi/logs/batch.tsv \
    push:"$OUT/empty.tsv":/OpenDSi/logs/batchpcs.txt push:"$OUT/pos0.txt":/OpenDSi/batch.pos \
    push:"$OUT/autorun.txt":/OpenDSi/autorun.txt rm:/OpenDSi/batch.stop reboot > "$OUT/$LABEL.start.log" 2>&1 \
    || { echo "push failed: $OUT/$LABEL.start.log"; tail -3 "$OUT/$LABEL.start.log"; exit 2; }
cut -f2 "$L" >> "$ST/pushed.txt"; sort -u -o "$ST/pushed.txt" "$ST/pushed.txt"
T1=$(date +%s)
# 3. Wait for the end: the DSi reboots once after the last ROM and joins Wi-Fi.
N=$(wc -l < "$L"); got=0
for i in $(seq 1 ${WAITN:-220}); do
  sleep 20
  timeout 120 python3 -u src/tools/opendsi.py --wait 60 ping pull:/OpenDSi/logs/batch.tsv:"$OUT/$LABEL.tsv" \
      pull:/OpenDSi/logs/batchpcs.txt:"$OUT/$LABEL.pcs.txt" > "$OUT/$LABEL.pull.log" 2>&1 || continue
  got=$(grep -c . "$OUT/$LABEL.tsv" 2>/dev/null || echo 0)
  [ "$got" -ge "$N" ] && break
done
# SHOTS AUTO: one screenshot per ROM after its run (gameplay proof)
if echo "${EXTRA:-}" | grep -q "SHOTS AUTO"; then
  mkdir -p "$OUT/$LABEL.shots"; SH=()
  for i in $(seq 0 $((N-1))); do SH+=("pull:/OpenDSi/shots/$(printf b%03d $i).bmp:$OUT/$LABEL.shots/$(printf b%03d $i).bmp"); done
  timeout 900 python3 -u src/tools/opendsi.py --wait 120 ping "${SH[@]}" > "$OUT/$LABEL.shots.log" 2>&1
  python3 src/tools/shotsheet.py "$OUT/$LABEL.shots" "$OUT/$LABEL.tsv" "$OUT/$LABEL.sheet.png" || true
fi
T2=$(date +%s)
# 4. Summary
python3 - "$OUT/$LABEL.tsv" "$ST" "$LABEL" "$N" <<'P'
import sys, os, statistics as stt
tsv, st, label, n = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])
h = dict(l.rstrip('\n').split('\t') for l in open(f'{st}/map_{label}.txt'))
rows = [l.rstrip('\n').split('\t') for l in open(tsv) if l[:1].isdigit()]
ex = 0; f = []; crash = []; vs = []
for r in rows:
    ref = open(f'{st}/{h[os.path.basename(r[8])]}.ref').read().strip()
    fm = len(r) > 13 and r[11] == '1'                   # fast mode row: CPU share instead of the exact CRC
    bad = r[5].startswith('crash_') or r[5] == 'stack_overflow'
    if bad: crash.append(f'{os.path.basename(r[8])[:40]}: {r[5]} pc={r[6]}')
    ok = r[1] == ref; ex += ok; f.append(int(r[3]) / 10)
    tag = f'CPU{int(r[12])/10:5.1f}% over={r[13]}' if fm else ("EXACT" if ok else "DIFF ")
    if fm and len(r) > 14:                              # v148e: frame work time histogram -> vsync hit rate
        hh = [int(x) for x in r[14].split(',')]; nfr = sum(hh)
        if nfr: v = 100 * sum(hh[:4]) / nfr; vs.append(v); tag += f' vsync={v:5.1f}% max={r[15]}%'
    if len(r) > 17: tag += f' stack={r[17]}'
    print(f'{int(r[3])/10:6.1f} {int(r[4])/10:6.1f} {tag} {r[5]:12s} {os.path.basename(r[8])[:44]}')
fast = any(len(r) > 13 and r[11] == '1' for r in rows)
miss = n - len(rows)
if fast:
    vsl = f' vsync_mean={stt.mean(vs):.1f}% vsync>=99%={sum(v >= 99 for v in vs)}' if vs else ''
    print(f'FASTMODE rows={len(rows)} of {n} mean_fps={stt.mean(f) if f else 0:.2f} min_avg={min(f) if f else 0:.1f} avg>=59.8={sum(x >= 59.8 for x in f)}{vsl}')
else:
    print(f'FAST rows={len(rows)} of {n} EXACT={ex} mean_fps={stt.mean(f) if f else 0:.2f} avg>=60={sum(x >= 60 for x in f)}')
for c in crash: print('CRASH', c)
if miss: print(f'WARNING: {miss} ROMs without a row (no result, no crash row)')
pcs = tsv[:-4] + '.pcs.txt'                    # stubs out of ITCM: every ROM slower (v146b: -5 %)
if os.path.exists(pcs):
    none = sum(1 for l in open(pcs, errors='replace') if l.startswith('GBA_STUBS itcm_stubs=00000000'))
    if none: print(f'WARNING: stubs not in ITCM for {none} ROMs (ITCM full)')
P
# crash rows: pull the device logs now (the next bench boot may overwrite them)
# PULLLOGS=1: always pull them (DEV counter runs: GBA_JITA_IOHIT etc. are in TRAP.LOG)
if [ -n "${PULLLOGS:-}" ] || grep -q "	crash_" "$OUT/$LABEL.tsv" 2>/dev/null; then
  mkdir -p "$OUT/$LABEL.logs"
  timeout 180 python3 -u src/tools/opendsi.py --wait 60 ping logs:"$OUT/$LABEL.logs" > "$OUT/$LABEL.logs/pull.log" 2>&1 \
    && echo "crash logs: $OUT/$LABEL.logs" || echo "WARNING: crash logs not pulled"
fi
echo "time: mac+push $((T1-T0)) s, dsi run+pull $((T2-T1)) s"
