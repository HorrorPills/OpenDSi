<p align="center">
  <img src="docs/img/banner.svg" alt="OpenDSi. The open-source game loader made for the DSi. GBA and DS games from your SD card." width="100%">
</p>

<p align="center">
  <b><a href="https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip">Download</a></b> ·
  <a href="https://horrorpills.github.io/OpenDSi/">Website</a> ·
  <a href="https://horrorpills.github.io/OpenDSi/install.html">Installation</a> ·
  <a href="https://horrorpills.github.io/OpenDSi/manual.html">Manual</a> ·
  <a href="COMPATIBILITY.md">Game list</a>
</p>

GBA and DS games from your SD card, in one program with its own GBA engine, DS loader and menu.

<p align="center">
  <img src="docs/img/ui_screens.png" alt="Home screen, game list, upload, settings" width="100%">
</p>

## Install

You need a Nintendo DSi with [Unlaunch](https://dsi.cfw.guide/) and an SD card. The DSi XL and the 3DS are not tested.
This is a beta: back up your saves.

1. Unpack [OpenDSi.zip](https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip) to the top folder of the SD card.
2. Copy games to `/roms/gba` and `/roms/nds`, or add them later by Wi-Fi.
3. Hold **A + B** while you turn on the DSi, and select **OpenDSi**.

To leave a game, hold **L + R + START + SELECT**.

## What makes it different

- **GBA games run as DSi code.** OpenDSi translates the game to native DSi code while you play, and uses the full 133 MHz of the DSi.
- **All in one program.** The menu, the GBA engine and the DS loader are one file, smaller than 1 MB.
- **Based on research.** The translator uses methods from more than 20 years of research, for example [flags that stay in the CPU](https://doi.org/10.1109/tmc.2026.3718184) (Yen et al., 2026), [an interpreter and a translator as a team](https://doi.org/10.1145/3798246) (Xu and Kjolstad, 2026) and [a list of used code for the next start](https://doi.org/10.1109/cgo51591.2021.9370314) (Ottoni and Liu, 2021). [All papers and authors](docs/dev/ARCHITECTURE.md#research)
- **Loads faster than a cartridge.** DS games typically load about 2× faster from the SD card.
- **Your games by Wi-Fi.** Open Upload on the DSi to add, rename, delete and back up games and saves in your browser. The SD card stays in the console.
- **Nothing to patch.** OpenDSi has its own GBA BIOS functions and prepares DS games in memory. You need no BIOS file, and your game files do not change.

Written from public hardware documents. No code is copied from other loaders or emulators.

More: [architecture](docs/dev/ARCHITECTURE.md) · [hardware facts](docs/dev/HARDWARE.md) · [user interface](docs/dev/UI.md) · [changes](CHANGELOG.md)

Found a problem? [Open an issue](https://github.com/HorrorPills/OpenDSi/issues/new/choose). Do not add game files.
Crash reports are off until you turn them on: [what a report has](https://horrorpills.github.io/OpenDSi/manual.html#reports).

## Build it yourself

You need the [Wonderful toolchain](https://wonderful.asie.pl/) with [BlocksDS](https://blocksds.skylyrac.net/).

```sh
source env.sh                      # paths of the toolchain
third_party/dswifi_ipv4/build.sh   # one time: the Wi-Fi library
cd src && make                     # makes OpenDSi.nds
```

## Credits and license

Hardware facts: [GBATEK](https://problemkaputt.de/gbatek.htm) by Martin Korth. The SD card, file system and Wi-Fi drivers come from
[BlocksDS](https://blocksds.skylyrac.net/). The font is [Nunito](src/tools/ui_assets/Nunito-OFL.txt).

The code is written with AI (mainly Claude). HorrorPills leads the project and tests it on a real DSi.

Copyright (C) 2026 HorrorPills and the OpenDSi contributors. OpenDSi is free software under the
[GNU General Public License, version 3](LICENSE). There is no warranty. Parts from other projects keep their own licenses:
[THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

Nintendo DSi, Nintendo DS and Game Boy Advance are trademarks of Nintendo. OpenDSi is not connected with Nintendo.
