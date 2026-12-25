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

The DSi has no GBA slot. OpenDSi runs GBA games and romhacks from the SD card, and DS games too.

<p align="center">
  <img src="docs/img/ui_screens.png" alt="Home screen, game list, settings, first setup" width="100%">
</p>

## What works

| | |
|---|---|
| **GBA games** | 365 of 400 tested games run at full speed. 34 have slow scenes, 1 does not start. [See your game](COMPATIBILITY.md) |
| **Romhacks** | Lazarus, Unbound, Seaglass, Monomyth, Radical Red and Gaia run. |
| **DS games** | 400 of 400 tested games start on a real DSi. You do not patch anything. |
| **Saves** | Normal `.sav` files next to the game. |

## What does not

- **Not tested yet:** DS games from start to end, multiplayer, online play, DSi XL, 3DS.
- **Not included:** cheats, save states, themes, emulators for other consoles.
- **Known problem:** one freeze in our tests, cause not found. Back up your saves.

## Install

You need a Nintendo DSi with [Unlaunch](https://dsi.cfw.guide/) and an SD card.

1. Unpack [OpenDSi.zip](https://github.com/HorrorPills/OpenDSi/releases/latest/download/OpenDSi.zip) to the top folder of the SD card.
2. Copy games to `/roms/gba` and `/roms/nds`.
3. Hold **A + B** while you turn on the DSi, and select **OpenDSi**.

To leave a game, hold **L + R + START + SELECT**.

## How it works

- GBA code is translated to native ARM9 code while the game runs.
- Each release is compared with an interpreter: 59 test games must end in exactly the same state.
- No patches for single games. No GBA BIOS file.
- DS games are patched in memory. The files on your card do not change.
- Written from public hardware documents, without code from other loaders or emulators.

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
