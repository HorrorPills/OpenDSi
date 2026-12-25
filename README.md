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

OpenDSi plays Game Boy Advance and Nintendo DS games from the SD card of your Nintendo DSi.

<p align="center">
  <img src="docs/img/opendsi_cards4.svg" alt="GBA and DS games and romhacks; fast native ARM translator; light, no bloat; free and open; plug and play" width="100%">
</p>

<p align="center">
  <img src="docs/img/ui_screens.png" alt="OpenDSi: home screen, game browser, settings, first setup" width="100%">
</p>

## Features

- **GBA games and romhacks:** 365 of 400 tested games run at full speed. See the [game list](COMPATIBILITY.md).
- **DS games:** copy the file and play. No patching on a computer. A game starts in about 0.4 seconds.
- **Saves:** normal `.sav` files next to the game.
- **First setup:** makes the folders, sets your region and tests your SD card.
- **Wi-Fi:** optional, only sets the clock.

## Quick start

You need a Nintendo DSi with [Unlaunch](https://dsi.cfw.guide/) and an SD card.

1. [Download OpenDSi.zip](https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip) and unpack it.
2. Copy everything in it to the top folder of the SD card.
3. Copy your games to `/roms/gba` and `/roms/nds`. Subfolders are fine.
4. Hold **A + B** while you turn on the DSi. Select **OpenDSi**.

To leave a game, hold **L + R + START + SELECT**. More: [installation guide](https://horrorpills.github.io/OpenDSi/install.html) · [manual](https://horrorpills.github.io/OpenDSi/manual.html)

Games are not included.

## Before you start

- This is a beta. Copy your save files to your computer first.
- Tested on the Nintendo DSi only, not on the DSi XL or the 3DS family.
- Multiplayer is not tested.
- If the console freezes, hold the power button. Then [report the problem](https://github.com/HorrorPills/OpenDSi/issues/new/choose).
  Do not add game files.

## Build it yourself

You need the [Wonderful toolchain](https://wonderful.asie.pl/) with [BlocksDS](https://blocksds.skylyrac.net/).

```sh
source env.sh                      # paths of the toolchain
third_party/dswifi_ipv4/build.sh   # one time: the Wi-Fi library
cd src && make                     # makes OpenDSi.nds
```

More for developers: [architecture](docs/dev/ARCHITECTURE.md) · [user interface](docs/dev/UI.md) ·
[GBA and DSi hardware facts](docs/dev/HARDWARE.md) · [changes](CHANGELOG.md)

## Credits and license

OpenDSi is our own code, written from public hardware documents, above all [GBATEK](https://problemkaputt.de/gbatek.htm) by Martin Korth.
It has no code from other loaders or emulators. The SD card, file system and Wi-Fi drivers come from
[BlocksDS](https://blocksds.skylyrac.net/). The font is [Nunito](src/tools/ui_assets/Nunito-OFL.txt).

Copyright (C) 2026 HorrorPills and the OpenDSi contributors. OpenDSi is free software under the
[GNU General Public License, version 3](LICENSE). There is no warranty. Parts from other projects keep their own licenses:
[THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

Nintendo DSi, Nintendo DS and Game Boy Advance are trademarks of Nintendo. OpenDSi is not connected with Nintendo.
