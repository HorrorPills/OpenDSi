# OpenDSi SD Card Audit

Date: 2026-11-24
Volume: `/Volumes/DSI` (FAT32, 30 GB, 1.5 GB used)
Backup: `~/Documents/OpenDSi/backup/sd_2026-11-24/`
Backup check: `rsync` copy. `diff -rq` found no differences. 956 files, 702 MB.

The backup excludes `.Spotlight-V100`, `.fseventsd`, and `.Trashes`. macOS made these folders.

## 1. Directory Map

```
/Volumes/DSI
├── boot.nds ................ akmenu-next (game code "AKMENU..NEXT"). Unlaunch starts this file.
├── akmenu-next.dsi ......... The same file as boot.nds (805376 bytes).
├── GBARunner3.nds .......... Third-party GBA loader. Reference only.
├── rom.sav ................. Orphan save file (32 KB). No owner ROM.
├── snemul.cfg .............. SNES emulator settings.
├── version.txt ............. "TWiLight Menu++ v27.16.0, nds-bootstrap v2.7.2"
├── _nds/
│   ├── akmenunext/ ......... Menu themes, fonts, cheats, languages.
│   └── nds-bootstrap/ ...... Third-party retail loader + pagefile.sys + patch cache.
├── _gba/
│   ├── bios.bin ............ GBA BIOS dump (16 KB). OpenDSi does not use it.
│   ├── gbarunner3.json
│   ├── configs/ ............ 264 per-game JSON files (GBARunner3).
│   ├── borders/, frames/ ... BMP image files.
├── roms/
│   ├── nds/ ................ 8 retail .nds + 2 homebrew .nds
│   │   ├── saves/ .......... 4 .sav files
│   │   └── terraria/ ....... Homebrew data (music .RAW, .pak)
│   ├── dsi/ ................ 2 DSiWare .nds (Flipnote Studio, Rayman)
│   └── gba/ ................ 4 .gba + 4 .sav
├── Emulators/
│   └── gbar3-frontend.nds
├── NDSi-Shop/cache/
└── title/00030004/53524c41/ . SD title "SRLA" (00000000.app + title.tmd)
```

## 2. ROM Inventory

| File | Game code | Unit | Size | Type |
|---|---|---|---|---|
| Mario Kart DS | AMCE | 00 (NDS) | - | Retail NDS |
| Advance Wars - Dual Strike | AWRE | 00 | - | Retail NDS |
| Chrono Trigger | YQUE | 00 | - | Retail NDS |
| Hotel Dusk - Room 215 | AWIE | 00 | - | Retail NDS |
| Zelda - Phantom Hourglass | AZEE | 00 | - | Retail NDS |
| Pokemon HeartGold | IPKE | 00 | - | Retail NDS |
| Flipnote Studio | KGUE | 03 (DSi) | - | DSiWare |
| Rayman | KRME | 03 (DSi) | - | DSiWare |
| terraria_v0.4.3 | #### | 02 (hybrid) | - | Homebrew |
| DSi-Shop | #### | 02 | - | Homebrew |
| Golden Sun | AGSE | GBA | 8 MB | Retail GBA |
| Zelda - The Minish Cap | BZMP | GBA | 16 MB | Retail GBA |
| Pokemon FireRed | BPRE | GBA | 16 MB | Retail GBA |
| "Pokemon - Sword & Shield" | BPRE | GBA | **32 MB** | FireRed ROM hack |

## 3. Findings

1. The card has **no** New Super Mario Bros. file. The test plan names this game.
2. The card has **no** Pokémon Unbound file. The test plan names this game.
3. Substitute test candidates:
   - NDS: Mario Kart DS (AMCE). It is a retail game with a save file.
   - GBA: "Pokemon - Sword & Shield" (32 MB FireRed hack). It is a modern large ROM hack, like Unbound.
4. The 32 MB GBA ROM is **larger than the 16 MB DSi RAM**. A loader must stream ROM pages from the SD card.
5. The card has no hiyaCFW `sys/` folder. The DSi uses Unlaunch from NAND. Unlaunch starts `boot.nds`.
6. Third-party loaders (nds-bootstrap, GBARunner3, akmenu-next) are present. OpenDSi treats them as reference data only. OpenDSi does not read their code.

## 4. Boot Chain (current)

```
[Power on] -> [Unlaunch (NAND)] -> [boot.nds = akmenu-next] -> [nds-bootstrap / GBARunner3]
                    |
                    +-- hold a button --> other .nds file (Unlaunch setting)
```

OpenDSi plan: install as `/OpenDSi.nds`. Start it from akmenu-next or from an Unlaunch button slot. Do not replace `boot.nds`.
