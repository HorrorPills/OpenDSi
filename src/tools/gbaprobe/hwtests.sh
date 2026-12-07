#!/bin/bash
# Hardware accuracy check: jsmolka gba-tests (MIT, github.com/jsmolka/gba-tests)
# in TEST_ROMS/hwtests/src. Each ROM puts the number of the first failed test
# in r12 (0 = all passed). Fetch: git clone --depth 1 https://github.com/jsmolka/gba-tests.git TEST_ROMS/hwtests/src
cd "$(dirname "$0")/../../.."
fail=0
for t in arm/arm thumb/thumb memory/memory bios/bios save/flash128 save/flash64 save/sram save/none; do
    r=$(src/tools/gbaprobe/gbaprobe "TEST_ROMS/hwtests/src/$t.gba" 200 2>/dev/null | grep -oE 'r12=[0-9a-f]+' | cut -d= -f2)
    n=$((16#${r:-ffffffff}))
    if [ "$n" = 0 ]; then echo "PASS $t"; else echo "FAIL $t (test $n)"; fail=1; fi
done
exit $fail
