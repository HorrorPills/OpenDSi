# OpenDSi v1.0 release checklist

v1.0 = the first stable public build: correct, no crashes in the test library,
no speed regression, a clean SD package and current documentation. Full speed
on every game stays the long-term goal; it is not a v1.0 gate.

## Beta 0.5.0: state on 2026-12-25

| Item | State |
|---|---|
| Public source builds the tested program | PASS: same bytes as the tested build, only the header logo area differs |
| No Nintendo logo in the program file | PASS: starts from the Unlaunch menu on a real DSi (hand test 2026-12-25) |
| No secrets, no home network address, no game data in the source | PASS (scan of all files) |
| Package: program, licences, empty game folders only | script `src/tools/package.sh` |
| README, CHANGELOG, known issues, issue form, third-party licences | written |
| License | GPL-3.0 (owner decision 2026-12-25) |
| UI improvements | open: last step, owner input |
| First start with a new SD card | open: hand test |
| Publish | open: owner decision |

## Gates (all must pass on the real DSi)

| # | Gate | How | State |
|---|---|---|---|
| 1 | Library exact | `fastbench.sh` gameplay bench: 59/59 EXACT vs the Mac probe, no `WARNING` line | open |
| 2 | No speed loss | mean fps >= the v145b baseline (31.96-31.98), per-ROM losses within noise | open |
| 3 | Reference games exact | melonDS gate (`emu_games.sh`) and the DSi reference benches EXACT | open |
| 4 | No crash, no hang | the 59-ROM bench and a long soak run end without a crash log | open |
| 5 | Saves | EEPROM / SRAM / Flash: `compat.gba` exact; a save written on the DSi loads again | **PASS** 2026-12-11: Lazarus 128 KB Flash, DSi .sav = Mac save byte for byte, reload 131072/131072 (`src/tools/savetest.sh`, device_logs/savetest_055332) |
| 6 | DS homebrew | a homebrew `.nds` starts from the menu | open |
| 7 | Package | `dist/sd`: release `OpenDSi.nds` 1.0.0, `wifi.cfg` template only, no `host.cfg`, no test apps | open |
| 8 | Docs | README speeds from the gameplay bench, CHANGELOG, known issues | open |
| 9 | License | a LICENSE file (the owner chooses the license) | **PASS** GPL-3.0 |
| 10 | Branch | `main` fast-forwarded to the verified commit, tag `v1.0.0` | open |

## Not in v1.0

- Commercial DS games (in progress).
- 60 fps in every GBA game (current gameplay mean ~32 fps on the 59-ROM bench).
