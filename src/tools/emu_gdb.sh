#!/bin/bash
# Start melonDS with a ROM, wait N s, attach GDB to the ARM9 stub (port 3333),
# run the GDB command file, then quit melonDS.
# Usage: emu_gdb.sh <rom> <seconds> <elf> <gdb-cmds-file>
source "$(dirname "$0")/../../env.sh"
pkill -x melonDS 2>/dev/null; sleep 1
"$MELONDS" "$1" >/tmp/melonds_opendsi.log 2>&1 &
sleep "$2"
arm-none-eabi-gdb -q -batch -ex "set pagination off" -ex "target remote localhost:3333" -x "$4" "$3" 2>&1 | grep -v '^warning: No executable'
osascript -e 'quit app "melonDS"' 2>/dev/null
for i in $(seq 1 20); do pgrep -x melonDS >/dev/null || break; sleep 0.5; done
pkill -x melonDS 2>/dev/null; true
