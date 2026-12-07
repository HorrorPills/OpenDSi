#!/bin/bash
# After safe_install.sh: A/B benches of the installed build on the DSi.
# Usage: after_install.sh <build.nds> <safe_install output file>
cd "$(dirname "$0")/../.."
NDS_B="$1"; IN="$2"
until grep -qE "INSTALLED|FAIL" "$IN" 2>/dev/null; do sleep 30; done
grep -q INSTALLED "$IN" || { echo "install failed: no benches"; exit 1; }
NDS="$NDS_B" src/tools/ab_series.sh "new_all" "new_noresume:XLNORESUME" "new_notskip:NOTSKIP" "new_segall:XLSEGALL" "new_nofe2:XLNOFE2" "new_hball:HBALL" "new_all2"
echo "== firered"
NDS="$NDS_B" src/tools/frbench.sh new_fr 2>&1 | grep -E "frames=|FAIL"
