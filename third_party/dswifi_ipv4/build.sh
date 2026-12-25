#!/bin/bash
# Build DSWiFi (BlocksDS tag v1.25.0-blocks, DSWiFi 0.4.2) ARM9 library with
# lwIP IPv4 only (OpenDSi does not use IPv6: -14 KB code) and a larger TCP window (uploads). The ARM7 library
# stays the one from BlocksDS (same tag; the IP stack is ARM9-only).
# Output: third_party/dswifi_ipv4/lib/libdswifi9.a (used by src/Makefile.arm9).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/../../env.sh"
WORK="$(mktemp -d)"
git clone -q https://github.com/blocksds/dswifi.git "$WORK/dswifi"
cd "$WORK/dswifi"
git checkout -q v1.25.0-blocks
git apply "$HERE/ipv4_only.patch"
make -f Makefile.arm9 -j8 ENABLE_LWIP=1
mkdir -p "$HERE/lib"
cp lib/libdswifi9.a "$HERE/lib/"
echo "built: $HERE/lib/libdswifi9.a"
