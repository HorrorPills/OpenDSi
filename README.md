<p align="center">
  <img src="docs/img/opendsi_banner4.svg" alt="OpenDSi. Your DSi, Modernized. Minimal, fast, light, open source." width="100%">
</p>

<p align="center">
  <img src="docs/img/opendsi_cards4.svg" alt="GBA and DS games and romhacks; fast native ARM translator; light, no bloat; free and open; science-backed" width="100%">
</p>

## What is OpenDSi?

OpenDSi is a small, fast loader for the Nintendo DSi with **one job: play Game Boy Advance and Nintendo DS games
as efficiently as possible.** Put your games on the SD card, pick one, and play.

- **Minimal and light.** No themes, no extras, no bloat. Every byte and every millisecond goes to the game.
- **Fast.** A custom translator turns game code into native ARM code for the DSi's processor. Big fan-made romhacks included.
- **Open.** Free, open source, and written from scratch.
- **Science-backed.** The translator is built on the latest research papers on ARM code translation ([reading list](RESEARCH_PAPERS/research.md)).

The DSi has no slot for GBA games, so OpenDSi plays them in software. Your progress is saved on the SD card.

## How well does it run?

Tested on a real DSi. Anything at 60 fps or more plays at full speed.

**Nintendo DS:** homebrew `.nds` games start and run ✅. Commercial DS games: 🛠️ in progress.

**Game Boy Advance:**

| Game | Speed | |
|---|---|---|
| Pokémon FireRed | 96 fps | ✅ Full speed |
| Pokémon Lazarus *(romhack)* | 82 fps | ✅ Full speed |
| Mother 3 | 76 fps | ✅ Full speed |
| Fire Emblem: The Sacred Stones | 66 fps | ✅ Full speed (a few slow scenes) |
| Fire Emblem: The Binding Blade | 62 fps | ✅ Full speed (a few slow scenes) |
| Advance Wars 2 | 47 fps | 🛠️ Not yet, in progress |
| Golden Sun: The Lost Age | 39 fps | 🛠️ Not yet, in progress |

OpenDSi is still in development. It gets faster every week.

## Get started

1. Copy the `dist/sd/` folder to your DSi's SD card.
2. Put your own `.gba` and `.nds` files in the `/roms` folder (subfolders are fine).
3. Start OpenDSi on the DSi and pick a game. To leave a GBA game, press **L + R + START + SELECT**.

GBA progress is saved next to the game as a `.sav` file.

### Settings (press START in the file list)

| Setting | Values | What it does |
|---|---|---|
| Speed | **EXACT** (default) / FAST | EXACT runs the full GBA CPU, as on the real console: heavy scenes can be slower than 60 fps. FAST always shows 60 fps: in heavy scenes the game logic slows down (as on a busy GBA), the picture, music and sound stay smooth. |
| Volume | 0–100 % | Sound volume. |

Settings are saved in `/OpenDSi/settings.cfg` and `/OpenDSi/volume.cfg`.

> OpenDSi does not include any games. Use copies of games that you own.

## For developers: what makes it fast

- **Native code:** hot GBA code (ARM and Thumb) is translated into DSi ARM9 code in linked blocks.
- **Fast memories:** the busiest emulator code runs from ITCM (zero-wait memory) and the DSi's extra WRAM.
- **Lean timing model:** deterministic, with events (scanlines, timers, sound DMA) checked at branches only.
- **Idle-loop skip:** wait loops are detected and skipped, with the exact same result as running them.
- **Inline fast paths:** stack push/pop, button reads and common hardware registers without a call into C.
- **Hardware output:** the picture uses the DS 2D engine; the CPU does not draw pixels.
- **Verified:** every DSi result is checked bit-for-bit against a reference run on a computer.
- **Modern tools:** built with [BlocksDS](https://blocksds.skylyrac.net/) in DSi mode (134 MHz, 16 MB); new builds
  go to the DSi over Wi-Fi and logs come back the same way; crash handler with exact registers.

**Build** (macOS, Wonderful toolchain + BlocksDS):

```sh
source env.sh
cd src && make        # makes OpenDSi.nds
```

**Clean-room:** our own code, no code from GBARunner2/3, TWiLight Menu++, nds-bootstrap, hiyaCFW, mGBA or other emulators.
BlocksDS provides the SD, FAT and Wi-Fi drivers. Design: [ARCHITECTURE.md](ARCHITECTURE.md) · Plan: [PLAN_MAGIC.md](PLAN_MAGIC.md) · Measurements: [TEST_LOG.md](TEST_LOG.md)
