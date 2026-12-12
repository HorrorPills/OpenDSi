#!/bin/bash
# Exactness check in melonDS DSi mode (translator on): Unbound 900,
# Monomyth 900, FireRed 300, Lazarus 600, the timer-wait ROM; state_crc vs the Mac
# references. Usage: src/tools/emu_games.sh   (runs src/OpenDSi.nds; EXTRA =
# autorun lines, e.g. "ROMSLOTS 24" for ROM page misses; SECS; GAMES="g:frames[:crc] ..."; crc from refs.txt)
cd "$(dirname "$0")/../.."
. src/tools/refs.sh
bad=0
cp src/tools/timingrom/waits.gba emu/sd/roms/gba/waits.gba      # timer-wait skip test (Mac: 8ee64f21)
cp src/tools/timingrom/compat.gba emu/sd/roms/gba/compat.gba    # EEPROM + BIOS filters (Mac: 3ab5a0fd)
cp src/tools/timingrom/iotest.gba emu/sd/roms/gba/iotest.gba    # translated I/O, video, Flash accesses (Mac: 3c590bfa)
for spec in ${GAMES:-waits:300 compat:60 iotest:120 unbound:900 monomyth:900 firered:300 lazarus:600}; do
    IFS=: read g n want <<< "$spec"
    [ -n "$want" ] || want=$(ref "emu_${g}_${n}")   # g:n -> refs.txt id emu_<g>_<n>
    # melonDS writes the SD folder back only when it quits: the run time is fixed.
    # Default per game: 90 s (boot, Wi-Fi gate wait) + frames / 8 (melonDS >= 8 fps);
    # no result -> one retry at 600 s (a short time can only fail, never pass).
    for secs in ${SECS:-$((90 + n / 8)) 600}; do
        pkill -9 -x melonDS 2>/dev/null
        EMU_DSI=1 CLEAN=1 AUTORUN="${EXTRA:+$EXTRA
}GBAPROBE $n /roms/gba/$g.gba" src/tools/emu_run.sh ${NDS:-src/OpenDSi.nds} $secs /dev/null >/dev/null 2>&1
        crc=$(grep -ho 'state_crc=[0-9a-f]*' emu/sd/OpenDSi/logs/* 2>/dev/null | tail -1 | cut -d= -f2)
        [ -n "$crc" ] && break
        [ -z "$SECS" ] && echo "  ($g: no result in $secs s, retry)"
    done
    [ "$crc" = "$want" ] && r=EXACT || { r="DIFF (want $want)"; bad=1; }
    # a translated run past its cycle budget, or a crash, even with a matching checksum
    extra=$(grep -hoE 'XL_OVERSHOOT|XL_VERIFY |EXCEPTION cpu=ARM9 kind=[A-Z_]+' emu/sd/OpenDSi/logs/* 2>/dev/null | sort | uniq -c | tr -s ' ' | tr '\n' ' ')
    [ -n "$extra" ] && { r="$r WARN:$extra"; bad=1; }
    unk=$(grep -ho 'AUTORUN_RESULT cmd="[^"]*" msg="ERR unknown' emu/sd/OpenDSi/logs/BOOT.LOG 2>/dev/null | cut -d'"' -f2 | tr '\n' ',')
    [ -n "$unk" ] && { r="$r INVALID: unknown autorun command(s) $unk"; bad=1; }
    echo "$g $n crc=${crc:-none} $r"
done
[ $bad = 0 ] && echo "GAMES EXACT" || echo "GAMES DIFF"
