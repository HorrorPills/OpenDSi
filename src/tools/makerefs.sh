#!/bin/bash
# Makes src/tools/refs.txt (one line per test: "id frames crc") with the Mac
# probe. Run it again after every timing-model change (then rebuild the probe
# first: src/tools/gbaprobe/build.sh). dsibench.sh, frbench.sh and
# emu_games.sh read the table by id (src/tools/refs.sh: ref <id>).
# Usage: src/tools/makerefs.sh [id ...]   (no ids = all; ids = only those, others kept)
cd "$(dirname "$0")/../.."
P=src/tools/gbaprobe/gbaprobe
T="TEST_ROMS/gba"; H="TEST_ROMS/gba (custom romhack)"; HB=TEST_ROMS/public/homebrew; E=emu/sd/roms/gba
K="START@300/90*36:4,A@330/45*72:4"            # dsibench new-games keys
LZK="A@1900/40*253:4"                           # lzbench default (Lazarus)
FK="$(cat src/tools/frbench_keys.txt)"
# id | frames | rom (Mac path) | DSi key script ("" = none)
TESTS=(
"lazarus|12000|$H/Pokemon Lazarus v2.0.gba|$LZK"
"unbound|12000|$H/Pokemon Unbound.gba|$LZK"
"monomyth|12000|$H/Pokemon Monomyth.gba|$LZK"
"seaglass|12000|$H/Pokemon Seaglass.gba|$LZK"
"rred|8600|TEST_ROMS/hacks/radicalred41.gba|$FK"
"frlgplus|8600|TEST_ROMS/hacks/frlgplus.gba|$FK"
"aw2|3600|$T/Advance Wars 2 - Black Hole Rising (USA).gba|$K"
"gs2|3600|$T/Golden Sun - The Lost Age (USA, Europe).gba|$K"
"gs2p|3600|$T/Golden Sun - The Lost Age (USA, Europe).gba|START@300/90*4:4,A@330/45*8:4,B@690/45*3:4,A@900/30*100:4"   # no data transfer (B): the prologue scenes (gs2 = the password menu)
"fe8|3600|$T/Fire Emblem - The Sacred Stones (USA, Australia).gba|$K"
"fe6|3600|$T/Fire Emblem - The Binding Blade (T).gba|$K"
"mother3|3600|$E/mother3.gba|$K"
"emerald|3600|$T/Pokemon - Emerald Version (USA, Europe).gba|$K"
"ruby|3600|$T/Pokemon - Ruby Version (USA, Europe) (Rev 2).gba|$K"
"sapphire|3600|$T/Pokemon - Sapphire Version (USA, Europe) (Rev 2).gba|$K"
"mfusion|3600|$T/Metroid Fusion (USA).gba|$K"
"hmfomt|3600|$T/Harvest Moon - Friends of Mineral Town (USA).gba|$K"
"gaia|3600|$H/gaia_unzip/Pokemon_Gaia_v3.2.gba|$K"
"ghostgry|3600|$H/Pokémon_ Ghost Grey Version (1.0.5).gba|$K"
"aov|1800|$HB/Attack_on_Voxelburg.gba|A@99999:1"
"beatbeast|1800|$HB/BeatBeast.gba|A@99999:1"
"blindjump|1800|$HB/BlindJump.gba|A@99999:1"
"apotris|1800|$HB/Apotris.gba|A@99999:1"
"meteorain|1800|$HB/MeteoRain__GBA_Jam_2021.gba|A@99999:1"
"skyland|1800|$HB/Skyland.gba|A@99999:1"
"galquest|1800|$HB/Galactic_Quest.gba|A@99999:1"
"firered_bench|8600|$T/Pokemon - FireRed Version (USA).gba|$FK"
"stress|4800|$E/stress.gba|A@99999:1"
"sw0|600|$E/sw0.gba|" "sw1|600|$E/sw1.gba|" "sw2|600|$E/sw2.gba|" "sw3|600|$E/sw3.gba|"
"sw4|600|$E/sw4.gba|" "sw5|600|$E/sw5.gba|" "sw6|600|$E/sw6.gba|" "sw7|600|$E/sw7.gba|"
"lines|600|$E/lines.gba|"
"timing|600|$E/timing.gba|"
# melonDS crash-check set (emu_games.sh: id emu_<name>_<frames>, no keys)
"emu_waits_300|300|$E/waits.gba|" "emu_compat_60|60|$E/compat.gba|" "emu_iotest_120|120|$E/iotest.gba|"
"emu_unbound_900|900|$E/unbound.gba|" "emu_monomyth_900|900|$E/monomyth.gba|"
"emu_firered_300|300|$E/firered.gba|" "emu_lazarus_600|600|$E/lazarus.gba|"
"emu_sw4_600|600|$E/sw4.gba|" "emu_blindjmp_600|600|$E/blindjmp.gba|"
"emu_galquest_600|600|$HB/Galactic_Quest.gba|" "emu_mother3_600|600|$E/mother3.gba|"
)
R=src/tools/refs.txt; touch $R
for t in "${TESTS[@]}"; do
    IFS='|' read -r id frames rom keys <<< "$t"
    if [ $# -gt 0 ]; then case " $* " in *" $id "*) ;; *) continue;; esac; fi
    [ -f "$rom" ] || { echo "$id: MISSING ROM $rom" >&2; continue; }
    hk=""; [ -n "$keys" ] && hk="$(python3 src/tools/keys2host.py "$keys")"
    out=$(KEYS="$hk" $P "$rom" "$frames" 2>/dev/null)
    crc=$(echo "$out" | grep -o 'crc=[0-9a-f]*' | tail -1 | cut -d= -f2)
    stop=$(echo "$out" | grep -o 'stop=[a-z_]*' | tail -1)
    [ -n "$crc" ] || { echo "$id: NO CRC" >&2; continue; }
    python3 - "$R" "$id" "$frames" "$crc" <<'PY'
import sys
p,i,f,c=sys.argv[1:]
L=[l for l in open(p).read().splitlines() if l.split()[:1]!=[i]]
L.append(f"{i} {f} {c}")
open(p,'w').write("\n".join(L)+"\n")
PY
    echo "$id $frames $crc $stop"
done
