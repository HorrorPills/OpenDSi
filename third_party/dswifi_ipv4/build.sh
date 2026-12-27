#!/bin/bash
# Build DSWiFi (BlocksDS tag v1.25.0-blocks, DSWiFi 0.4.2) with three changes:
# - ipv4_only.patch, ARM9: lwIP IPv4 only (OpenDSi does not use IPv6: -14 KB code) and a larger TCP window (uploads).
# - arm7_safe.patch, ARM7, DSi mode: the driver sends only what the Wi-Fi chip has room for, every wait has an end, the receive
#   buffer holds the longest message, and the program can keep the bus still while it uses the SD card.
# - lock_race.patch: a lock of the two processors could stay locked for ever.
# Output: third_party/dswifi_ipv4/lib/libdswifi9.a and libdswifi7.a (used by src/Makefile.arm9 and src/Makefile.arm7).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/../../env.sh"
WORK="$(mktemp -d)"
git clone -q https://github.com/blocksds/dswifi.git "$WORK/dswifi"
cd "$WORK/dswifi"
git checkout -q v1.25.0-blocks
git apply "$HERE/ipv4_only.patch" "$HERE/arm7_safe.patch" "$HERE/lock_race.patch"
make -f Makefile.arm9 -j8 ENABLE_LWIP=1
make -f Makefile.arm7 -j8
mkdir -p "$HERE/lib"
cp lib/libdswifi9.a lib/libdswifi7.a "$HERE/lib/"
echo "built: $HERE/lib/libdswifi9.a libdswifi7.a"
