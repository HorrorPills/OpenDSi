# User interface: notes for developers

![Home, game browser, upload, settings](../img/ui_screens.png)

## Design

| Item | Rule |
|---|---|
| Colors | From the logo: white, cyan `#33B1D8`, charcoal `#3C3C3C` for text, pale aqua. |
| Style | Clean, light Frutiger Aero: soft bubbles, a wave, a little gloss. |
| Cards | White with a thin line = normal. Cyan = selected. The same on every screen. |
| Text | Nunito, bold. Sizes that give whole pixels for the letter heights. |
| Motion | 60 frames per second. The selection fades in three frames. |

## Files

| File | What it holds |
|---|---|
| `src/arm9/source/ui.c` | Drawing, start animation, home screen, game browser |
| `src/arm9/source/ui_setup.h` | Lists, questions, keyboard, settings, Wi-Fi, SD card test, first setup |
| `src/arm9/source/ui_upload.h` | The screen of the upload mode; Y in the game list: delete a game |
| `src/arm9/source/upload.c`, `upload_page.c` | The web server of the upload mode and its page. `src/tools/mkupload.py` makes the page from `src/tools/ui_assets/upload.html` |
| `src/arm9/source/ui_gfx.c`, `ui_gfx.h` | Logo, icons, fonts and jingle. Made by `src/tools/mkui.py` from `src/tools/ui_assets/`: do not edit |
| `src/arm9/source/clock.c` | Internet clock (NTP), regions and summer time |
| `src/arm9/source/net.c` | Wi-Fi: scan, join, and the developer link |

## Files on the SD card (`/OpenDSi/`)

| File | Content |
|---|---|
| `setup.cfg` | Its presence means: the first setup is done. Delete it to see the first setup again |
| `favorites.txt`, `recent.txt` | Favorite games, the three most recent games |
| `volume.cfg`, `dsihw.cfg` | Game volume; DSi volume and brightness |
| `clock.cfg` | Region: `tz=<minutes east of UTC> dst=<eu, us, au, nz or none>` |
| `wifi.cfg` | `wifi=on` or `off`, `ssid=`, `pass=` (plain text) |
| `upload.part` | A file that arrives in the upload mode. It moves to its folder when it is complete |
| `logs/` | Text logs; `CRASH.LOG` helps with a problem report |

## Rules for speed

- Measure on a real DSi. Emulators do not model the ARM9 cache.
- One picture has 16.7 ms. Draw in RAM, copy only the changed rows in the vertical blank.
- Work that does not fit goes to the next picture (`l_draw`) or to a thread (the folder list).
- No SD card access between two pictures. Settings are saved when the player leaves the screen.
- No divisions per pixel: the ARM9 has no divide instruction.
