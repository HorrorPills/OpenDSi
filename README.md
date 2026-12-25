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

OpenDSi is a small, fast loader for the Nintendo DSi with one job: play Game Boy Advance and Nintendo DS games from the
SD card. Copy your games to the card, pick one, and play.

<p align="center">
  <img src="docs/img/opendsi_cards4.svg" alt="GBA and DS games and romhacks; fast native ARM translator; light, no bloat; free and open; plug and play" width="100%">
</p>

<p align="center">
  <img src="docs/img/ui_screens.png" alt="OpenDSi: home screen, game browser, settings, first setup" width="100%">
</p>

## Features

- **Game Boy Advance:** a translator turns the game's code into native code for the DSi processor. Romhacks work too.
- **Nintendo DS:** commercial games and homebrew start from the SD card. OpenDSi prepares each game on the console.
  You do not patch games on a computer.
- **Saves:** progress is stored next to the game as a `.sav` file.
- **First setup:** at the first start, OpenDSi makes its folders, asks for your region and tests the speed of your SD card.
- **Game browser:** letters, favorites and recently played games.
- **Optional Wi-Fi:** only to set the clock from the Internet. It is off until you turn it on.

## Quick start

You need a Nintendo DSi with [Unlaunch](https://dsi.cfw.guide/) and an SD card.

1. [Download OpenDSi.zip](https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip) and unpack it.
2. Copy everything in it to the top folder of the SD card.
3. Copy your games to `/roms/gba` and `/roms/nds`. Subfolders are fine.
4. Hold **A + B** while you turn on the DSi. Select **OpenDSi**.

To leave a GBA game, press **L + R + START + SELECT**. The [installation guide](https://horrorpills.github.io/OpenDSi/install.html)
shows each step, and how to start OpenDSi automatically.

> OpenDSi does not include any games. Use copies of games that you own.

## This is a beta

Most tested GBA games run at full speed. Some have slow scenes: see the [game list](COMPATIBILITY.md). Please know before you start:

- OpenDSi was tested on one Nintendo DSi. The DSi XL and the 3DS family are not tested.
- We saw one freeze in our tests and did not find the cause. If it happens, hold the power button to turn the DSi off.
- In DS games, film scenes, long play and multiplayer are not fully tested.
- Make a copy of your `.sav` files before you use the beta.

**Found a problem?** Open an [issue](https://github.com/HorrorPills/OpenDSi/issues/new/choose). Tell us the game, what you did and what you saw.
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
