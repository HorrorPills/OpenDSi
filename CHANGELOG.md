# Changelog

## 0.5.0 beta (not published yet)

First public beta.

**Game Boy Advance**
- Much faster: the median of the 59-game test went from 45.5 to 84.7 fps. All results are still exact.
- Sound fault corrected: in many games the left and right sound data could go out of step. This made a buzz (for example in the Sword of Mana title; hand test on the DSi: the buzz is gone).
- The flickering line at the edge of the picture is gone in Donkey Kong Country 3 and GT Advance 2.
- Games with a save no longer freeze when the game folder is large.

**Nintendo DS**
- Commercial DS games start from the SD card. OpenDSi prepares each game in memory on the console. You do not patch games on a computer.
- DS games save to the SD card.

**System**
- The SD card driver does not wait forever after a lost event, and it repeats a read or write that failed.
- The fast mode is removed. OpenDSi is always exact.
- The package has no network settings and no test programs. Wi-Fi is off.
