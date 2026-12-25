<p align="center">
  <img src="docs/img/opendsi_banner4.svg" alt="OpenDSi. Your DSi, Modernized. Minimal, fast, light, open source." width="100%">
</p>

<p align="center">
  <img src="docs/img/opendsi_cards4.svg" alt="GBA and DS games and romhacks; fast native ARM translator; light, no bloat; free and open; science-backed" width="100%">
</p>

## What is OpenDSi?

OpenDSi is a small, fast loader for the Nintendo DSi with **one job: play Game Boy Advance and Nintendo DS games
as efficiently as possible.** Put your games on the SD card, pick one, and play.

- **Minimal and light.** One clean UI, no bloat. Every byte and every millisecond goes to the game.
- **Fast.** A custom translator turns game code into native ARM code for the DSi's processor. Big fan-made romhacks included.
- **Open.** Free, open source, and written from scratch.
- **Science-backed.** The translator is built on the latest research papers on ARM code translation ([reading list](RESEARCH_PAPERS/research.md)).

The DSi has no slot for GBA games, so OpenDSi plays them in software. Your progress is saved on the SD card.

<p align="center">
  <img src="docs/img/ui_screens.png" alt="OpenDSi on the DSi: home screen, game browser, settings" width="100%">
</p>
<p align="center"><sub>Home · Game browser · Settings (top and bottom screen)</sub></p>

## How well does it run?

> **This is the first public beta.** It was tested on **one** Nintendo DSi. Your reports help: see [Known issues](#known-issues).

### Game Boy Advance

Measured on a real DSi in **exact mode**: each result is the same, bit for bit, as the reference run on a computer.
The test has 59 games, each played from the same saved moment. The speed limit is off, so a number above 60 is spare speed.

| 59-game test | 16 Dec 2026 | Beta |
|---|---|---|
| Exact | 59 / 59 | **59 / 59** |
| Median speed | 45.5 fps | **84.7 fps** |
| Games at 60 fps or more | 16 | **56** |

| Game | 16 Dec 2026 | Beta | |
|---|---|---|---|
| Mega Man Zero 4 | 45.6 fps | **81.6 fps** | ✅ Full speed |
| Mario Kart: Super Circuit | 41.1 fps | **68.3 fps** | ✅ Full speed |
| Donkey Kong Country 2 | 40.8 fps | **83.4 fps** | ✅ Full speed |
| Super Mario World (SMA2) | 32.2 fps | **66.8 fps** | ✅ Full speed |
| Doom II | 18.2 fps | **44.8 fps** | 🛠️ Slow in large rooms |

In a cycle model of the DSi, 372 of 410 GBA files ran at full speed in all measured scenes. The others have slower scenes.
All games: [COMPATIBILITY.md](COMPATIBILITY.md).

### Nintendo DS

DS games run directly on the DSi's own processor. **400 commercial DS games started and ran** on our test console.
Only a few of them were played for longer (for example Mario Kart DS, Super Mario 64 DS and Yoshi Touch & Go).
OpenDSi prepares each game in memory on the console: you never patch a game on a computer. Homebrew `.nds` files start too.

## Known issues

- **Slow scenes:** Doom II (large rooms), Need for Speed, Madden 2002, Star Wars: The New Droid Army, Corvette and Super Monkey Ball Jr. can be slower than 60 fps.
  The sound of a GBA game can crackle when its speed is below 60 fps.
- **Rare freeze:** we saw one freeze in our tests and did not find the cause. Hold the power button to turn the DSi off.
- **DS games:** film scenes, long play and multiplayer are not fully tested.
- **Hardware:** the DSi XL and 3DS family are not tested.
- **Make a copy of your save files** (`.sav`) before you use the beta.

**Report a problem:** open an [issue](https://github.com/HorrorPills/OpenDSi/issues). Write the name of the game, what you did, what you saw and your console model.
If there is a file `/OpenDSi/logs/CRASH.LOG` on the SD card, add it. Do not add game files.

## Get started

You need a DSi that can start homebrew from the SD card (we test with Unlaunch).

1. Download the beta package and copy its contents to your DSi's SD card.
2. Put your own games in `/roms/gba` and `/roms/nds` (subfolders are fine).
3. Start OpenDSi on the DSi. Pick **GBA**, **NDS** or **SD Card** on the home screen, then a game.
   To leave a GBA game, press **L + R + START + SELECT**.

GBA progress is saved next to the game as a `.sav` file.

**Clock:** OpenDSi shows the time of your DSi. **Wi-Fi is off** in the beta: OpenDSi does not connect to anything.

> OpenDSi does not include any games. Use copies of games that you own.

## For developers: what makes it fast

- **Native code:** hot GBA code (ARM and Thumb) is translated into DSi ARM9 code in linked blocks.
- **Fast memories:** the busiest emulator code runs from ITCM (zero-wait memory) and the DSi's extra WRAM.
- **Lean timing model:** deterministic, with events (scanlines, timers, sound DMA) checked at branches only.
- **Idle-loop skip:** wait loops are detected and skipped, with the exact same result as running them.
- **Inline fast paths:** stack push/pop, button reads and common hardware registers without a call into C.
- **Hardware output:** the game picture uses the DS 2D engine; the CPU does not draw game pixels.
- **Verified:** every DSi result is checked bit-for-bit against a reference run on a computer.
- **Modern tools:** built with [BlocksDS](https://blocksds.skylyrac.net/) in DSi mode (134 MHz, 16 MB); new builds
  go to the DSi over Wi-Fi and logs come back the same way; crash handler with exact registers.

**Build** (macOS, Wonderful toolchain + BlocksDS):

```sh
source env.sh
third_party/dswifi_ipv4/build.sh   # one time: the Wi-Fi library
cd src && make                      # makes OpenDSi.nds
```

**Clean-room:** our own code, no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW, mGBA or other emulators.
BlocksDS provides the SD, FAT and Wi-Fi drivers. UI font: [Nunito](src/tools/ui_assets/Nunito-OFL.txt) (SIL Open Font License 1.1). Design: [ARCHITECTURE.md](ARCHITECTURE.md) · UI: [docs/UI.md](docs/UI.md) · Plan: [PLAN_MAGIC.md](PLAN_MAGIC.md) · Measurements: [TEST_LOG.md](TEST_LOG.md)

## License

Copyright (C) 2026 HorrorPills and the OpenDSi contributors. OpenDSi is free software under the [GNU General Public License, version 3](LICENSE):
you may use, change and share it. If you share a changed version, you must share its source code under the same license.
There is no warranty. The parts from other projects keep their own licenses: [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
