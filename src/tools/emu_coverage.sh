#!/bin/bash
# Translator exactness on many ROMs: Mac state hash vs melonDS DSi mode.
# Usage: src/tools/emu_coverage.sh [list-file]  (NDS= build, SECS=)
# List lines: <rom path> <frames> <keys|-> [extra autorun line ...]
# Default list: free test ROMs and homebrew (src/tools/fetch_test_roms.py).
cd "$(dirname "$0")/../.."
P=src/tools/gbaprobe/gbaprobe
K="START@200/120*6:4,A@260/60*14:4"
T=TEST_ROMS/public
LIST="$1"
if [ -z "$LIST" ]; then
    LIST=$(mktemp)
    {
        echo "$T/tests/fuzzarm/FuzzARM.gba 600 - XLHOT 1"
        echo "$T/tests/fuzzarm/THUMB_Any.gba 600 - XLHOT 1"
        echo "$T/tests/fuzzarm/ARM_Any.gba 600 - XLHOT 1"
        echo "$T/homebrew/Apotris.gba 1500 $K"
        echo "$T/homebrew/Skyland.gba 1500 $K"
        echo "$T/homebrew/BlindJump.gba 1500 $K"
        echo "$T/homebrew/Attack_on_Voxelburg.gba 900 $K"
        echo "$T/homebrew/BeatBeast.gba 900 $K"
        echo "$T/homebrew/The_purple_night.gba 1200 $K"
        echo "$T/homebrew/piuGBA__demo.gba 900 $K"
    } > "$LIST"
fi
bad=0
while read -r rom frames keys extra; do
    [ -f "$rom" ] || { echo "missing $rom"; continue; }
    k=""; [ "$keys" != "-" ] && k=$(python3 src/tools/keys2host.py "$keys")
    want=$(KEYS="$k" $P "$rom" "$frames" 2>/dev/null | grep -o 'STATE_HASH crc=[0-9a-f]*' | cut -d= -f2)
    cp "$rom" emu/sd/roms/gba/cov.gba
    auto=""
    [ "$keys" != "-" ] && auto="KEYS $keys
"
    [ -n "$extra" ] && auto="$auto$extra
"
    pkill -9 -x melonDS 2>/dev/null
    EMU_DSI=1 CLEAN=1 AUTORUN="${auto}GBAPROBE $frames /roms/gba/cov.gba" src/tools/emu_run.sh ${NDS:-src/OpenDSi.nds} ${SECS:-150} /dev/null >/dev/null 2>&1 < /dev/null
    crc=$(grep -ho 'state_crc=[0-9a-f]*' emu/sd/OpenDSi/logs/* 2>/dev/null | tail -1 | cut -d= -f2)
    note=$(grep -hoE 'XL_OVERSHOOT|EXCEPTION cpu=ARM9 kind=[A-Z_]+|STUBS_IN_MAIN_RAM|GBA_RUN_FAIL[^ ]*' emu/sd/OpenDSi/logs/* 2>/dev/null | sort | uniq -c | tr -s ' ' | tr '\n' ' ')
    if [ "$crc" = "$want" ] && [ -z "$note" ]; then r=EXACT; else r="DIFF (Mac $want) $note"; bad=1; fi
    echo "$(basename "$rom") $frames crc=${crc:-none} $r"
done < "$LIST"
python3 -c "import os; p='emu/sd/roms/gba/cov.gba'; os.path.exists(p) and os.remove(p)"
[ $bad = 0 ] && echo "COVERAGE EXACT" || echo "COVERAGE DIFF"
