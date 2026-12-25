# Changelog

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
