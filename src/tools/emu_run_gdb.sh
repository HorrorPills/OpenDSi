#!/bin/bash
# Run a ROM in melonDS for N seconds, take a screenshot, quit melonDS cleanly
# (the clean quit makes melonDS write the SD image back to emu/sd/).
# Usage: emu_run_gdb.sh <rom.nds> <seconds> <screenshot.png>   (GDBCMDS, GDBELF)
source "$(dirname "$0")/../../env.sh"
ROM="$1"; SECS="${2:-8}"; SHOT="${3:-/dev/null}"
# Optional: AUTORUN="<cmd>" writes /OpenDSi/autorun.txt; CLEAN=1 clears logs.
EMU_SD="$(dirname "$0")/../../emu/sd"
python3 - "$EMU_SD" "${CLEAN:-0}" "${AUTORUN:-}" <<'PY'
import os, sys, glob
sd, clean, cmd = sys.argv[1], sys.argv[2], sys.argv[3]
if clean == "1":
    for f in glob.glob(os.path.join(sd, "OpenDSi/logs/*")):
        os.remove(f)
if cmd:
    os.makedirs(os.path.join(sd, "OpenDSi"), exist_ok=True)
    open(os.path.join(sd, "OpenDSi/autorun.txt"), "w").write(cmd + "\n")
PY
pkill -x melonDS 2>/dev/null; sleep 1
# EMU_DSI=1: DSi mode with the user's own console dumps (BIOS, firmware, a
# working copy of the NAND; DSI_DUMPS = folder, git-ignored). The SD card is
# the same emu/sd folder. melonDS rewrites its config on quit: restored after.
CFG="$HOME/Library/Preferences/melonDS/melonDS.toml"
if [ "${EMU_DSI:-0}" = 1 ]; then
    DUMPS="${DSI_DUMPS:-$(dirname "$0")/../../DSI_HARWARE_DUMPS/dsidump_2026-11-26}"
    DUMPS="$(cd "$DUMPS" && pwd)"
    WORK="$(cd "$(dirname "$0")/../.." && pwd)/emu/dsi"
    mkdir -p "$WORK"
    [ -f "$WORK/nand.bin" ] || cp "$DUMPS/nand.bin" "$WORK/nand.bin"
    cp "$CFG" "$WORK/melonDS.toml.ds"
    python3 - "$CFG" "$DUMPS" "$WORK" "$(cd "$EMU_SD" && pwd)" <<'PY'
import sys, re
cfg, dumps, work, sd = sys.argv[1:5]
s = open(cfg).read()
def setkey(section, key, val):
    global s
    m = re.search(r'(?m)^\[' + re.escape(section) + r'\]\n', s)
    if not m:
        s += '\n[%s]\n' % section
        m = re.search(r'(?m)^\[' + re.escape(section) + r'\]\n', s)
    end = re.search(r'(?m)^\[', s[m.end():])
    body_end = m.end() + (end.start() if end else len(s) - m.end())
    body = s[m.end():body_end]
    line = '%s = %s\n' % (key, val)
    if re.search(r'(?m)^' + re.escape(key) + r' = ', body):
        body = re.sub(r'(?m)^' + re.escape(key) + r' = .*\n', line, body)
    else:
        body = line + body
    s = s[:m.end()] + body + s[body_end:]
q = lambda p: '"%s"' % p
setkey('Emu', 'ConsoleType', '1')
setkey('Emu', 'ExternalBIOSEnable', 'true')
setkey('DS', 'BIOS9Path', q(dumps + '/bios9.bin'))
setkey('DS', 'BIOS7Path', q(dumps + '/bios7.bin'))
setkey('DS', 'FirmwarePath', q(dumps + '/dsfirmware.bin'))
setkey('DSi', 'BIOS9Path', q(dumps + '/bios9i.bin'))
setkey('DSi', 'BIOS7Path', q(dumps + '/bios7i.bin'))
setkey('DSi', 'FirmwarePath', q(dumps + '/dsfirmware.bin'))
setkey('DSi', 'NANDPath', q(work + '/nand.bin'))
setkey('DSi', 'FullBIOSBoot', 'false')
setkey('DSi.SD', 'Enable', 'true')
setkey('DSi.SD', 'FolderSync', 'true')
setkey('DSi.SD', 'FolderPath', q(sd))
setkey('DSi.SD', 'ImagePath', q(work + '/dsisd.bin'))
setkey('DSi.SD', 'ImageSize', '0')
setkey('DSi.SD', 'ReadOnly', 'false')
open(cfg, 'w').write(s)
PY
fi
"$MELONDS" "$ROM" >/tmp/melonds_opendsi.log 2>&1 &
sleep "$SECS"
# GDBCMDS: gdb command file run against the ARM9 stub (GDBELF: symbols), then quit.
if [ -n "$GDBCMDS" ]; then
    arm-none-eabi-gdb -q -batch -ex "set pagination off" -ex "target remote localhost:3333" -x "$GDBCMDS" ${GDBELF:-} 2>&1 | grep -v '^warning: No executable'
fi
screencapture -x "$SHOT" 2>/dev/null
osascript -e 'quit app "melonDS"' 2>/dev/null
for i in $(seq 1 20); do pgrep -x melonDS >/dev/null || break; sleep 0.5; done
pkill -x melonDS 2>/dev/null
if [ "${EMU_DSI:-0}" = 1 ] && [ -f "$(dirname "$0")/../../emu/dsi/melonDS.toml.ds" ]; then
    cp "$(dirname "$0")/../../emu/dsi/melonDS.toml.ds" "$CFG"     # back to DS mode
fi
# melonDS (DSi mode) copies the booted .nds to the SD root: remove it, or the
# 256 MB SD folder fills up and the next runs get no logs (no checksum).
python3 -c "import glob,os,sys; [os.remove(f) for f in glob.glob(os.path.join(sys.argv[1], '*.nds'))]" "$EMU_SD"
true
