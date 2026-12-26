#!/bin/bash
# Makes the release package from src/OpenDSi.nds: package.sh VERSION -> dist/OpenDSi.zip (one name for all versions: the link of the website stays the same)
# No boot.nds: it would replace the start menu that a user already has.
# The package has the program, the empty game folders, the licences and a short guide. It has no settings and no test files.
set -euo pipefail
cd "$(dirname "$0")/../.."; V=${1:?version}; N=src/OpenDSi.nds; O=$(mktemp -d)
[ "$(dd if=$N bs=1 skip=192 count=156 2>/dev/null | tr -d '\0' | wc -c | tr -d ' ')" = 0 ] || { echo "FAIL: the header logo area is not empty"; exit 1; }
grep -qa "$V" $N || { echo "FAIL: version $V is not in $N"; exit 1; }
mkdir -p "$O/roms/gba" "$O/roms/nds" "$O/OpenDSi" dist
cp $N "$O/OpenDSi.nds"; cp THIRD_PARTY_LICENSES.txt "$O/OpenDSi/"
[ -f LICENSE ] || { echo "FAIL: no LICENSE file"; exit 1; }
cp LICENSE "$O/OpenDSi/LICENSE.txt"
for d in gba nds; do echo "Put your .$d games here." > "$O/roms/$d/put_games_here.txt"; done
Z="$PWD/dist/OpenDSi.zip"; [ ! -e "$Z" ] || { echo "FAIL: $Z exists"; exit 1; }
(cd "$O" && zip -qrX "$Z" .); unzip -l "$Z"; shasum -a 256 "$Z"
# The signed file for the updater of the console (the key is not in the repository)
[ -z "${KEY:-}" ] || python3 src/tools/mkupd.py "$KEY" "$V" "$N" dist/OpenDSi.upd
