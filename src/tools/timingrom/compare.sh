#!/bin/bash
# Timing ROM: Mac interpreter (reference) vs melonDS (DSi build, translator on).
cd "$(dirname "$0")/../../.."
S=${TMPDIR:-/tmp}/odsi_timing; mkdir -p "$S"
IWDUMP=60 IWDUMPFILE="$S/host.bin" src/tools/gbaprobe/gbaprobe src/tools/timingrom/timing.gba 61 >/dev/null 2>&1
cp src/tools/timingrom/timing.gba emu/sd/roms/gba/timing.gba
pkill -9 -x melonDS
python3 -c "import os; p='emu/sd/OpenDSi/iwram.bin'; os.path.exists(p) and os.remove(p)"   # no stale dump
# DSi mode: the GBA core needs DSi NWRAM (nwcode.c, v22+).
EMU_DSI=1 CLEAN=1 AUTORUN="${EXTRA:+$EXTRA
}IWDUMP 60
GBAPROBE 61 /roms/gba/timing.gba" src/tools/emu_run.sh ${NDS:-src/OpenDSi.nds} 120 /dev/null
python3 - "$S/host.bin" emu/sd/OpenDSi/iwram.bin <<'PY'
import struct,sys
names="empty ldr_iw ldr_ew ldr_rom str pushpop mul shiftreg literal call ldmstm cond thumb_iw thumb_ew arm_iw arm_ew halfbyte rom_ldm lit_data hireg io long arm2 fwd plot bnext".split()
H=open(sys.argv[1],'rb').read(); D=open(sys.argv[2],'rb').read()
bad=0
for p in (0, 1):
    h=struct.unpack_from('<%dI'%len(names),H,128*p); d=struct.unpack_from('<%dI'%len(names),D,128*p)
    for n,a,b in zip(names,h,d):
        if a!=b: bad+=1
        print(f"{'hblank ' if p else ''}{n:10s} host={a:6d} dsi={b:6d} {'OK' if a==b else 'DIFF %+d'%(b-a)}")
print("marker", hex(struct.unpack_from('<I',D,0xFC)[0]), "plot sum host", hex(struct.unpack_from('<I',H,0xF8)[0]), "dsi", hex(struct.unpack_from('<I',D,0xF8)[0]))
print("ALL EXACT" if not bad else f"{bad} DIFF")
PY
