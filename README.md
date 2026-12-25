<p align="center">
  <img src="docs/img/opendsi_banner4.svg" alt="OpenDSi. Your DSi, Modernized. Minimal, fast, light, open source." width="100%">
</p>

<p align="center">
  <b><a href="https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip">Download</a></b> ·
  <a href="https://horrorpills.github.io/OpenDSi/">Website</a> ·
  <a href="https://horrorpills.github.io/OpenDSi/install.html">Installation</a> ·
  <a href="https://horrorpills.github.io/OpenDSi/manual.html">Manual</a> ·
  <a href="COMPATIBILITY.md">Game list</a>
</p>

**The open-source game loader made for the DSi.** GBA and DS games from your SD card, in one program with its own GBA engine, DS loader and menu.

<p align="center">
  <img src="docs/img/ui_screens.png" alt="Home screen, game list, settings, first setup" width="100%">
</p>

## Install

You need a Nintendo DSi with [Unlaunch](https://dsi.cfw.guide/) and an SD card. The DSi XL and the 3DS are not tested.
This is a beta: back up your saves.

1. Unpack [OpenDSi.zip](https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip) to the top folder of the SD card.
2. Copy games to `/roms/gba` and `/roms/nds`.
3. Hold **A + B** while you turn on the DSi, and select **OpenDSi**.

To leave a game, hold **L + R + START + SELECT**.

## What makes it different

- **GBA games run as DSi code.** [GBARunner2](https://github.com/Gericom/GBARunner2) is a hypervisor that runs in DS mode. OpenDSi translates the game to native DSi code while you play, and uses the full 133 MHz of the DSi.
- **All in one program.** [TWiLight Menu++](https://github.com/DS-Homebrew/TWiLightMenu) starts separate programs for DS and GBA games. In OpenDSi the menu and both engines are one file, smaller than 1 MB.
- **Based on research.** The translator uses methods from papers on code translation: [fast jumps on ARM](https://doi.org/10.1145/2866573), [the busiest code in the fastest memory](https://doi.org/10.1145/2362336.2399178) and [a small code cache](https://doi.org/10.1145/1162690.1162692).
- **Loads faster than a cartridge.** A typical loading in a DS game takes about half the time from the SD card. [How we calculated it](docs/dev/ARCHITECTURE.md#loading-time)
- **No GBA BIOS file.** OpenDSi has its own BIOS functions. You do not have to find or copy one.
- **Your game files do not change.** OpenDSi patches DS games in memory. There is nothing to patch or set up for each game.

Written from public hardware documents, without code from other loaders or emulators.

More: [architecture](docs/dev/ARCHITECTURE.md) · [hardware facts](docs/dev/HARDWARE.md) · [user interface](docs/dev/UI.md) · [changes](CHANGELOG.md)

Found a problem? [Open an issue](https://github.com/HorrorPills/OpenDSi/issues/new/choose). Do not add game files.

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

Copyright (C) 2026 HorrorPills and the OpenDSi contributors. OpenDSi is free software under the
[GNU General Public License, version 3](LICENSE). There is no warranty. Parts from other projects keep their own licenses:
[THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

Nintendo DSi, Nintendo DS and Game Boy Advance are trademarks of Nintendo. OpenDSi is not connected with Nintendo.
