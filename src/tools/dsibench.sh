#!/bin/bash
# DSi benchmark sets with the Mac reference CRCs. Each run: one restart of the
# DSi (lzbench.sh), then one line "== <label>_<game>" + the lzbench result
# (avg fps, slowest window, share of 60-frame windows >= 59 fps, EXACT/DIFF)
# + the DSi time split by category (release PC sampler, pcscat.py).
#
# Usage: src/tools/dsibench.sh <label> <build.nds> <set> [<set> ...]
#   sets: core (Lazarus 12000, FireRed bench, stress 4800 + phases)
#         slow (Advance Wars 2, Golden Sun TLA, Fire Emblem 8 + 6, Mother 3)
#         fast (Emerald, Ruby, Sapphire, Metroid Fusion, Harvest Moon, Gaia, Ghost Grey)
#         hacks (Unbound, Monomyth, Radical Red, FRLG+)
#         homebrew (7 homebrew games, 1800 frames)
#         or single game ids (aw2, gs2, ...; see the table below)
# The .elf of the build must sit next to the .nds (same name) for the split.
# Never stop this script while opendsi.py pushes (a half-written boot.nds
# can break the DSi boot): wait for the run to end.
cd "$(dirname "$0")/../.."
LABEL="$1"; NDS="$2"; shift 2
ELF="${NDS%.nds}.elf"
K="START@300/90*36:4,A@330/45*72:4"            # new-games keys (Mac refs made with these)
FK="$(cat src/tools/frbench_keys.txt)"
. src/tools/refs.sh
# id | ROM name on the DSi SD (/roms/gba) | frames | keys ("" = lzbench default: Lazarus keys) | (reference CRC: src/tools/refs.txt by id, made by makerefs.sh)
GAMES='
lazarus|Pokemon Lazarus v2.0.gba|12000||
unbound|Pokemon Unbound.gba|12000||
monomyth|Pokemon Monomyth.gba|12000||
seaglass|Pokemon Seaglass.gba|12000||
rred|rred.gba|8600|FK|
frlgplus|frlgplus.gba|8600|FK|
aw2|Advance Wars 2 - Black Hole Rising (USA).gba|3600|K|
gs2|Golden Sun - The Lost Age (USA, Europe).gba|3600|K|
gs2p|Golden Sun - The Lost Age (USA, Europe).gba|3600|GK|
fe8|Fire Emblem - The Sacred Stones (USA, Australia).gba|3600|K|
fe6|Fire Emblem - The Binding Blade (T).gba|3600|K|
mother3|mother3.gba|3600|K|
emerald|Pokemon - Emerald Version (USA, Europe).gba|3600|K|
ruby|Pokemon - Ruby Version (USA, Europe) (Rev 2).gba|3600|K|
sapphire|Pokemon - Sapphire Version (USA, Europe) (Rev 2).gba|3600|K|
mfusion|Metroid Fusion (USA).gba|3600|K|
hmfomt|Harvest Moon - Friends of Mineral Town (USA).gba|3600|K|
gaia|Pokemon_Gaia_v3.2.gba|3600|K|
ghostgry|ghostgry.gba|3600|K|
aov|Attack_on_Voxelburg.gba|1800|NONE|
beatbeast|BeatBeast.gba|1800|NONE|
blindjump|BlindJump.gba|1800|NONE|
apotris|Apotris.gba|1800|NONE|
meteorain|MeteoRain__GBA_Jam_2021.gba|1800|NONE|
skyland|Skyland.gba|1800|NONE|
galquest|Galactic_Quest.gba|1800|NONE|
'
time_split() {   # DSi time split of the last run (one line)
    local d="$1" f="$1/after/TRAP.LOG"
    [ -f "$f" ] || return
    tr -d '\r' < "$f" | grep -aq GBA_RUN_END || f="$d/after/TRAP.OLD"
    [ -f "$ELF" ] && python3 src/tools/pcscat.py "$f" "$ELF" 2>/dev/null | head -7 | \
        python3 -c 'import sys; print("   split: " + ", ".join(" ".join(l.split()[:-1]) + "%" for l in sys.stdin if l.strip()))'
}
run_game() {
    local line; line=$(printf '%s\n' "$GAMES" | grep "^$1|") || { echo "unknown game id $1"; return; }
    IFS='|' read -r id rom frames keys _ <<< "$line"
    local ref; ref=$(ref "$id")
    case "$keys" in K) keys="$K";; GK) keys="START@300/90*4:4,A@330/45*8:4,B@690/45*3:4,A@900/30*100:4";; FK) keys="$FK";; NONE) keys="A@99999:1";; esac
    echo "== ${LABEL}_$id $(date +%H:%M)"
    local out; out=$(EXTRA="${EXTRA-}" KEYS="$keys" FRAMES="$frames" ROM="$rom" NDS="$NDS" src/tools/lzbench.sh "${LABEL}_$id" "$ref" 2>&1 | tail -2)
    echo "$out" | head -1
    time_split "$(echo "$out" | tail -1)"
}
for set in "$@"; do
    case "$set" in
    core)
        run_game lazarus
        echo "== ${LABEL}_firered $(date +%H:%M)"
        NDS="$NDS" src/tools/frbench.sh "fr_${LABEL}" "$(ref firered_bench)" 2>&1 | grep -E "frames=|FAIL"
        echo "== ${LABEL}_stress $(date +%H:%M)"
        out=$(EXTRA="" KEYS="A@99999:1" FRAMES=4800 ROM=stress.gba NDS="$NDS" src/tools/lzbench.sh "${LABEL}_stress" "$(ref stress)" 2>&1 | tail -2)
        echo "$out" | head -1
        d=$(echo "$out" | tail -1); [ -f "$d/after/TRAP.LOG" ] && python3 src/tools/stressphases.py "$d/after/TRAP.LOG" "   phases"
        ;;
    slow) for g in aw2 gs2p fe8 fe6 mother3; do run_game $g; done ;;
    fast) for g in emerald ruby sapphire mfusion hmfomt gaia ghostgry; do run_game $g; done ;;
    hacks) for g in unbound monomyth rred frlgplus; do run_game $g; done ;;
    homebrew) for g in aov beatbeast blindjump apotris meteorain skyland galquest; do run_game $g; done ;;
    *) run_game "$set" ;;
    esac
done
echo "== DSIBENCH ${LABEL} DONE $(date +%H:%M)"
