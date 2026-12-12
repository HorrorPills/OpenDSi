#!/bin/bash
# Save round trip on the DSi (release gate 5). Needs a DEV build (GBAPLAY).
# 1. Play Lazarus 12000 frames (lzbench keys; the game saves at ~10,500-10,800)
#    from an erased 128 KB Flash save, on a copy of the ROM (/roms/test/, never
#    the player's own .sav). The .sav the DSi writes must equal the Mac probe's
#    save memory at the same frame, byte for byte.
# 2. Play the same copy 300 frames: the DSi must load the full .sav.
# Usage: src/tools/savetest.sh <dev.nds>
cd "$(dirname "$0")/../.."
NDS="${1:?usage: savetest.sh <dev.nds>}"
ROM="TEST_ROMS/gba (custom romhack)/Pokemon Lazarus v2.0.gba"
KEYS="A@1900/40*253:4"; FRAMES=12000
OUT="device_logs/savetest_$(date +%H%M%S)"; mkdir -p "$OUT"
python3 -c "open('$OUT/erased.sav','wb').write(b'\xff'*131072)"
: > "$OUT/empty.log"
# Mac reference save
KEYS="$(python3 src/tools/keys2host.py "$KEYS")" SAVDUMP="$OUT/mac.sav" src/tools/gbaprobe/gbaprobe "$ROM" $FRAMES > "$OUT/mac.txt" 2>&1
python3 -c "import sys; b=open('$OUT/mac.sav','rb').read(131072); sys.exit(0 if any(x != 0xFF for x in b) else 1)" \
    || { echo "SAVETEST FAIL: the Mac run did not save"; exit 1; }
# phase 1
printf 'WIFIOFF ON\nKEYS %s\nGBAPLAY %s /roms/test/lzsave.gba\n' "$KEYS" "$FRAMES" > "$OUT/autorun1.txt"
timeout 900 python3 -u src/tools/opendsi.py --wait 300 ping mkdir:/roms/test push:"$ROM":/roms/test/lzsave.gba \
    push:"$OUT/erased.sav":/roms/test/lzsave.sav push:"$NDS":/OpenDSi.nds push:"$NDS":/boot.nds \
    push:"$OUT/autorun1.txt":/OpenDSi/autorun.txt push:"$OUT/empty.log":/OpenDSi/logs/TRAP.OLD \
    push:"$OUT/empty.log":/OpenDSi/logs/TRAP.LOG reboot ping > "$OUT/p1a.txt" 2>&1 || { echo "SAVETEST FAIL: push (see $OUT/p1a.txt)"; exit 1; }
timeout 1200 python3 -u src/tools/opendsi.py --wait 1100 ping pull:/roms/test/lzsave.sav:"$OUT/dsi.sav" \
    pull:/OpenDSi/logs/TRAP.OLD:"$OUT/trap1.old" pull:/OpenDSi/logs/TRAP.LOG:"$OUT/trap1.log" > "$OUT/p1b.txt" 2>&1
r1=$(python3 - "$OUT" <<'PY'
import sys
o = sys.argv[1]
try: d = open(o + '/dsi.sav', 'rb').read()
except OSError: print('FAIL no .sav pulled'); sys.exit()
m = open(o + '/mac.sav', 'rb').read(131072)
diff = [i for i in range(min(len(d), len(m))) if d[i] != m[i]]
print('PASS' if len(d) == 131072 and not diff else f'FAIL size={len(d)} diff_bytes={len(diff)} first={diff[:1]}')
PY
)
echo "phase 1 (DSi .sav = Mac save): $r1"
# phase 2: the save loads
printf 'WIFIOFF ON\nGBAPLAY 300 /roms/test/lzsave.gba\n' > "$OUT/autorun2.txt"
timeout 400 python3 -u src/tools/opendsi.py --wait 300 ping push:"$OUT/autorun2.txt":/OpenDSi/autorun.txt \
    push:"$OUT/empty.log":/OpenDSi/logs/TRAP.OLD push:"$OUT/empty.log":/OpenDSi/logs/TRAP.LOG reboot ping > "$OUT/p2a.txt" 2>&1
timeout 600 python3 -u src/tools/opendsi.py --wait 500 ping pull:/OpenDSi/logs/TRAP.OLD:"$OUT/trap2.old" \
    pull:/OpenDSi/logs/TRAP.LOG:"$OUT/trap2.log" > "$OUT/p2b.txt" 2>&1
r2=$(cat "$OUT"/trap2.* 2>/dev/null | grep -o 'GBA_SAVE_LOAD path=[^ ]*lzsave.sav bytes=131072 loaded=[0-9]*' | tail -1)
case "$r2" in *loaded=131072) r2="PASS ($r2)";; *) r2="FAIL (${r2:-no GBA_SAVE_LOAD line})";; esac
echo "phase 2 (the .sav loads): $r2"
case "$r1$r2" in PASS*PASS*) echo "SAVETEST PASS";; *) echo "SAVETEST FAIL";; esac
echo "$OUT"
