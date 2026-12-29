# Changelog

## 0.5.8

- Fixed missing text and graphics in some GBA games.
- Improved GBA sound accuracy and volume.
- Improved GBA graphics accuracy.

## 0.5.7

- Fixed Mario & Luigi: Bowser's Inside Story.
- Fixed Pokémon Dash and Tropix! Your Island Getaway.
- Fixed black screens in several newer Nintendo DS games.
- Fixed a rare freeze while connecting to Wi-Fi.
- Smoother GBA games from the second start on.
- Faster start and shorter loading times in Nintendo DS games.
- The exit buttons now also work when a Nintendo DS game has frozen.
- Clearer messages for files that cannot run.
- More complete problem reports.

## 0.5.6

- Fixed DK: King of Swing: stuck world map and incomplete bosses.
- Fixed wrong colours in The Lord of the Rings: The Fellowship of the Ring and Digimon Battle Spirit 1 and 2.
- Fixed sleep mode in Yoshi's Island and Dr. Mario.
- Smoother play in large Game Boy Advance games, with shorter pauses in new scenes.
- Improved DS saves, with support for 1 MB saves.
- Existing saves in a "saves" folder are found automatically.
- Fixed homebrew programs that did not start because of their game code.

## 0.5.5

- Crash reports now cover Nintendo DS games.
- Crash reports now include games that fail to start.
- Improved SD card error recovery in DS games.
- Improved exit from frozen DS games.

## 0.5.4

**Game Boy Advance**
- **No more bars beside the picture.** In many games, the narrow strips left and right of the picture showed a bright colour or wrong tiles. They are black now.
- **The clock works in more romhacks,** for example in Pokémon Unbound: no warning at the start, and day and night follow the clock of your DSi.
- Large romhacks have fewer short stops.
- Shorter pauses when a game reads its save, for example in Jurassic Park III: Park Builder.

**Crash reports (new, off until you say yes)**
- OpenDSi asks one time if it may send a short report after a crash. It has the OpenDSi version, the title of the game and the place of the crash. It never has files, saves or Wi-Fi data. You can turn it off in Settings. Details are in the [manual](https://horrorpills.github.io/OpenDSi/manual.html#reports).

## 0.5.3

**Nintendo DS**
- **More of the newer DS games start.** Games made with version 5 of the DS library showed a white screen, unless they were also made for the DSi. Examples: Plants vs. Zombies, Zuma's Revenge, Bookworm, Bejeweled 3.
- Bejeweled 3 can read its save.

**Game Boy Advance**
- Bubble Bobble Old & New starts (it showed an empty screen).
- James Pond Codename Robocod no longer stays black after the language choice.
- Shorter pauses when a game unpacks or copies data, for example in Army Men Advance, Atlantis, Bomberman Tournament and Super Monkey Ball Jr.
- A little faster in busy scenes, for example in Final Fantasy VI.

**Menu**
- **Delete a game on the DSi:** press Y in the game list. If the game has a save, OpenDSi asks if you want to keep it.

## 0.5.2

- **Dark mode:** Settings, Dark mode: Off, On, or At night (19:00 to 7:00).
- Settings, Look for updates: On or Off.
- The menu no longer stops for a moment when OpenDSi looks for an update.

## 0.5.1

- **Updates from the console.** With Wi-Fi on, OpenDSi looks for a new version at each start. If there is one, a button with a red mark appears on the home screen. OpenDSi loads the new version, checks its signature, installs it and restarts. Your games and saves stay.
- **Pokémon Black, White, Black 2 and White 2 start** and save. They use a newer library than the other DS games, and their cartridges are larger than 128 MB.

## 0.5.0 (first public beta)

**Game Boy Advance**
- Much faster: most tested games now run at full speed.
- Sound: the left and right channels no longer go out of step. This made a buzz in many games.
- Picture: no more flickering line at the edge of the screen in several games.
- A long folder of games no longer delays saving. This made some games freeze.
- After you leave a game, the console restarts into OpenDSi, no matter how you started it (Unlaunch).

**Nintendo DS**
- Commercial games start from the SD card and save to it. OpenDSi prepares each game on the console: no patching on a computer.

**Menu**
- New, clearer look. It moves at 60 frames per second, also in long game lists.
- First setup: makes the folders, asks for your region, tests the SD card and offers Wi-Fi.
- Upload: add, download, rename and delete games and saves by Wi-Fi. The DSi shows an address, and you open its page in your browser.
- Settings: volume, brightness, Wi-Fi with an on-screen keyboard, region with automatic summer time, SD card test.

**System**
- The SD card driver repeats a failed read or write and never waits forever.
- The Wi-Fi driver sends only what the Wi-Fi chip has room for, takes turns with the SD card and never waits forever. Wi-Fi together with SD card reads could freeze the console before.
- Wi-Fi is off until you turn it on.
