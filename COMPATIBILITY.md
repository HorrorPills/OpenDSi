# OpenDSi GBA compatibility

Generated 2026-12-07 by `src/tools/compatlist.py` from DSi test runs.

Test: each ROM runs 1800 GBA frames (30 s) on a real DSi with a fixed key script
(START, then A). "Works" means the DSi ends in the same state as the reference
core on the Mac (same state checksum). Speed: average fps / fps of the slowest
60-frame window (60 fps = full speed). The first 30 s are often menus and intros:
speed in later gameplay can differ.

## Summary

| Result | ROMs |
|---|---|
| Works | 409 |
| Stops | 1 |
| Works (differs from the reference) | 1 |
| Does not start | 1 |

| Speed (ROMs that work) | ROMs |
|---|---|
| Full speed, slow scenes | 130 |
| Slow | 111 |
| Full speed | 103 |
| Playable, below full speed | 66 |

## ROMs

| Game | Code | Result | Speed | fps avg / min | Note |
|---|---|---|---|---|---|
| 1942 | PNES | Works | Slow | 22.0 / 19.4 |  |
| 1943 | PNES | Works | Slow | 26.0 / 20.4 |  |
| 3 Games in 1 - Candy land + Chutes and ladders + memory (U) | BC4E | Works | Playable, below full speed | 51.1 / 40.9 |  |
| 4 Fantasticos - Flame On | BH4E | Works | Full speed | 101.5 / 56.5 |  |
| 4 Fantasticos | BF4P | Works | Playable, below full speed | 41.5 / 31.6 |  |
| Action Replay GBX |  | Works | Full speed, slow scenes | 78.7 / 37.1 |  |
| Advance GTA | AG7J | Works | Slow | 38.0 / 21.1 |  |
| Advance Wars 2 [E] | AW2P | Works | Playable, below full speed | 52.3 / 25.6 |  |
| Advance Wars [E] | AWRP | Works | Slow | 26.9 / 19.0 |  |
| Alien Hominid [E] | BAHP | Works | Full speed | 129.5 / 69.5 |  |
| Alienators - Evolution Continues | AEVE | Works | Full speed, slow scenes | 126.5 / 42.3 |  |
| American Bass Challenge | AABE | Works | Full speed, slow scenes | 118.0 / 41.0 |  |
| Animaniacs - Lights, Camera, Action! [E] | ANIP | Works | Full speed, slow scenes | 64.0 / 38.7 |  |
| Army Men - Operation Green [E] | AMEE | Works | Full speed | 77.7 / 47.2 |  |
| Army Men - Operation Green | AMEE | Works | Full speed | 77.8 / 47.3 |  |
| Army Men - Turf Wars | AY3E | Works | Slow | 31.7 / 25.4 |  |
| Army Men Advance [E] | ASAE | Works | Full speed, slow scenes | 59.8 / 35.1 |  |
| Astroboy - Omega Factor [E] | BTAP | Works | Full speed, slow scenes | 66.0 / 38.3 |  |
| Atlantis - The Lost Empire | ATLE | Works | Full speed, slow scenes | 82.7 / 42.6 |  |
| Avatar - The Burning Earth | BBWE | Works | Full speed, slow scenes | 80.8 / 44.5 |  |
| Avatar - The Last Airbender | BQZE | Works | Full speed, slow scenes | 65.2 / 26.7 |  |
| Avatar - The Legend of Aang | BQZP | Works | Full speed, slow scenes | 75.7 / 32.7 |  |
| Banjo Kazooie - Grunty's Revenge [E] | BKZS | Works | Slow | 29.1 / 24.1 |  |
| Banjo Pilot [E] | BAJP | Works | Full speed, slow scenes | 63.9 / 23.8 |  |
| Batman Begins [E] | BBGE | Works | Playable, below full speed | 46.7 / 20.5 |  |
| Batman Vengeance | ABTE | Works | Full speed, slow scenes | 75.9 / 28.5 |  |
| Beyblade G-Revolution [E] | BB2P | Works | Full speed, slow scenes | 146.7 / 35.3 |  |
| Beyblade V-Force - Ultimate Blader Jam [E] | BEYP | Works | Full speed | 131.2 / 75.4 |  |
| Boktai - The sun is in your hand [E] | U3IP | Stops | - |  | bad_pc; same on the reference core |
| Boktai 2 - Solar Boy Django [E] | U32P | Works | Slow | 13.7 / 10.9 |  |
| Bomberman Tournament | ABSE | Works | Full speed, slow scenes | 139.6 / 39.7 |  |
| Breath of Fire [E] | ABFE | Works | Full speed | 178.0 / 101.3 |  |
| Breath Of Fire | ABFE | Works | Full speed, slow scenes | 94.6 / 43.3 |  |
| Britney's Dance Beat | ABYE | Works | Full speed | 171.1 / 73.8 |  |
| Broken Sword [E] | ABJE | Works | Full speed, slow scenes | 88.5 / 30.9 |  |
| Bruce Lee - Return Of The Legend [E] | ALEP | Works | Slow | 35.2 / 16.9 |  |
| Buffy - The Vampire Slayer | AVYE | Works | Slow | 27.3 / 19.1 |  |
| Buscando a Nemo + Buscando a Nemo -  The Contuining Adventures [E] | BFWZ | Works | Slow | 38.3 / 25.3 |  |
| Bust a Move | DEMO | Works | Full speed | 264.7 / 164.3 |  |
| Caesar's Palace Advance | ACPE | Works | Full speed | 104.7 / 50.0 |  |
| Carrera Power [E] | AEDP | Works | Full speed, slow scenes | 77.0 / 30.7 |  |
| Cars | BCAD | Works | Full speed, slow scenes | 66.1 / 29.6 |  |
| Cartoon Network - Block Party | AC9E | Works | Slow | 17.4 / 15.2 |  |
| Cartoon Network - Speedway | ANRE | Works | Full speed, slow scenes | 74.8 / 41.4 |  |
| Castlevania - Aria Of Sorrow | A2CE | Works | Full speed | 68.6 / 46.0 |  |
| Castlevania - Harmony Of Dissonance [E] | ACHP | Works | Full speed | 78.4 / 54.0 |  |
| Castlevania Aria of Sorrow [E] | A2CP | Works | Full speed, slow scenes | 74.1 / 42.7 |  |
| Castlevania Circle of the Moon | AAMP | Works | Playable, below full speed | 48.4 / 33.0 |  |
| Catwoman [E] | BCWE | Works | Full speed, slow scenes | 69.4 / 30.4 |  |
| Charlie And The Chocolate Factory [E] | BCFP | Works | Full speed, slow scenes | 79.4 / 34.6 |  |
| Chessmaster [E] | ACYP | Works | Slow | 26.6 / 20.4 |  |
| Chu Chu Rocket [E] | ACRE | Works | Full speed, slow scenes | 60.7 / 9.9 |  |
| CIMA The Enemy [E] | BCME | Works | Slow | 38.0 / 27.3 |  |
| Code Breaker |  | Works | Playable, below full speed | 42.4 / 34.5 |  |
| Colin McRae Rally 2.0 | ACMP | Works | Slow | 36.2 / 21.2 |  |
| Columns Crown [E] | ACGP | Works | Full speed | 143.3 / 100.0 |  |
| Comix Zone [E] | ACZP | Works | Full speed, slow scenes | 74.5 / 30.0 |  |
| CONTRA Advance Alen Wars EX | AAWE | Works | Slow | 28.3 / 21.9 |  |
| Crash Bandicoot - Fusion [E] | BD4P | Works | Slow | 35.5 / 21.6 |  |
| Crash Bandicoot - Purple Ripto's Rampage | BD4E | Works | Slow | 35.8 / 22.3 |  |
| Crash Bandicoot - The Huge Adventure | ACQE | Works | Playable, below full speed | 48.3 / 34.0 |  |
| Crash Bandicoot 2 - Ntranced | AC8E | Works | Playable, below full speed | 42.7 / 20.7 |  |
| Crash Bandicoot 2 N-Tranced [E] | AC8P | Works | Playable, below full speed | 42.1 / 22.8 |  |
| Crash Bandicoot Fusion [E] | BD4P | Works | Slow | 35.5 / 21.6 |  |
| Crash Bandicoot XS [E] | ACQP | Works | Playable, below full speed | 49.0 / 34.2 |  |
| Crash Bandicoot | ACQE | Works | Playable, below full speed | 48.2 / 33.7 |  |
| Crash Nitro Kart [E] | BCNP | Works | Slow | 29.6 / 15.3 |  |
| Crazy Taxi - Catch a Ride [E] | A3CP | Works | Playable, below full speed | 50.2 / 29.0 |  |
| Creatures [E] | ACTY | Works | Slow | 33.2 / 24.5 |  |
| Cruis'n Velocity | ACFE | Works | Slow | 25.4 / 18.8 |  |
| CT Special Forces 2 - Back To Hell [E] | A9CP | Works | Full speed | 97.3 / 46.4 |  |
| CT Special Forces 3 - Bio Terror [E] | BC3P | Works | Full speed | 135.1 / 60.4 |  |
| CT Special Forces [E] | AC7P | Works | Playable, below full speed | 52.5 / 36.6 |  |
| Danny Phantom - Urban Jungle | BQYE | Works | Full speed | 189.7 / 66.4 |  |
| Daredevil [E] | AVLX | Works | Slow | 9.4 / 3.7 |  |
| Darius R | A2DJ | Works | Full speed, slow scenes | 89.5 / 33.9 |  |
| Dave Mirra Freestyle BMX 2 | AX2E | Works | Playable, below full speed | 51.4 / 23.8 |  |
| David Beckham Soccer [E] | ABQP | Works | Playable, below full speed | 57.6 / 49.9 |  |
| Denki Blocks [E] | ADBP | Works | Slow | 18.4 / 15.8 |  |
| Dexter's Lab - Deesaster Strikes [E] | ADLE | Works | Full speed | 66.8 / 45.8 |  |
| Digimon - Battle spirit 1 | A8SP | Works | Full speed, slow scenes | 73.4 / 17.1 |  |
| Digimon - Battle Spirit 2 [E] | BDSE | Works | Slow | 29.2 / 9.9 |  |
| Digimon - Battle Spirit 2 | BDSE | Works | Slow | 29.1 / 9.9 |  |
| Digimon - Battle Spirit [E] | A8SP | Works | Full speed, slow scenes | 73.5 / 17.1 |  |
| Digimon Racing [E] | BDGP | Works | Full speed | 83.1 / 63.9 |  |
| Donald Duck Advance [E] | ADKP | Works | Full speed | 115.9 / 69.7 |  |
| Donkey Kong - King of Swing [E] | BBKP | Works | Slow | 38.6 / 21.8 |  |
| Donkey Kong Country 1  [E] | A5NP | Works | Playable, below full speed | 58.9 / 30.3 |  |
| Donkey Kong Country 2  [E] | B2DP | Works | Slow | 38.1 / 22.7 |  |
| Donkey Kong Country 3  [E] | BDQP | Works | Slow | 17.4 / 13.3 |  |
| Doom 2 | A9DE | Works | Playable, below full speed | 49.9 / 12.1 |  |
| Doom | ADME | Works | Full speed, slow scenes | 62.9 / 23.7 |  |
| Double Dragon Advance | BDDE | Works (differs from the reference) | Full speed, slow scenes | 60.9 / 27.3 |  |
| Dr. Mario & Puzzle League | BZPE | Works | Playable, below full speed | 47.4 / 27.0 |  |
| Dragon Ball GT - Transformation | BT4E | Works | Playable, below full speed | 48.8 / 25.7 |  |
| Dragon Ball Z (juego de cartas) | ADZE | Works | Playable, below full speed | 57.4 / 35.9 |  |
| Dragon Ball Z - Advance adventure  [E] | BDVP | Works | Slow | 36.7 / 25.5 |  |
| Dragon Ball Z - Bukuu Tougeki | AZJJ | Works | Full speed, slow scenes | 67.5 / 31.4 |  |
| Dragon Ball Z - Buu's Fury | BG3E | Works | Playable, below full speed | 49.6 / 34.9 |  |
| Dragon Ball Z - Supersonic Warriors [E] | AZJP | Works | Full speed, slow scenes | 88.5 / 32.3 |  |
| Dragon Ball Z - Taiketsu | BDBE | Works | Slow | 31.1 / 17.0 |  |
| Dragon Ball Z - The Legacy of Goku II [E] | ALFP | Works | Playable, below full speed | 42.7 / 22.7 |  |
| Dragon Ball Z Supersonic Warriors | AZJE | Works | Full speed, slow scenes | 71.5 / 34.1 |  |
| DragonBall Z Taiketsu [E] | BDBP | Works | Slow | 34.5 / 27.0 |  |
| Driven [E] | ADVE | Works | Full speed, slow scenes | 75.4 / 40.4 |  |
| Driver 2 Advance [E] | ADUP | Works | Slow | 37.2 / 12.9 |  |
| Duel Masters - Kaijudo showdown [E] | BD6P | Works | Full speed, slow scenes | 62.1 / 33.7 |  |
| Duel Masters - Sempai Legends | AA9P | Works | Full speed, slow scenes | 60.6 / 27.6 |  |
| Dynasty Warriors Advance [E] | B36P | Works | Slow | 28.2 / 16.8 |  |
| Earthworm Jim | AEJE | Works | Full speed | 91.0 / 50.2 |  |
| Ecks vs Sever [E] | AESE | Works | Full speed, slow scenes | 108.9 / 26.6 |  |
| Eragon [E] | BENP | Works | Playable, below full speed | 56.4 / 23.0 |  |
| ESPN Final Round Golf 2002 | AGRE | Works | Full speed, slow scenes | 74.8 / 30.9 |  |
| ESPN Great Outdoor Games Bass 2002 | AMGE | Works | Full speed, slow scenes | 91.0 / 42.2 |  |
| ESPN X Games Skateboarding | AXSE | Works | Full speed, slow scenes | 60.2 / 23.0 |  |
| ET The Extra Terrestrial | AETE | Works | Full speed, slow scenes | 141.9 / 40.2 |  |
| European Super League [E] | AELP | Works | Full speed, slow scenes | 65.3 / 43.2 |  |
| Extreme Ghostbusters - Code Ecto-1 [E] | AEGP | Works | Full speed | 110.0 / 57.4 |  |
| F-14 Tomcat | AFTE | Works | Full speed, slow scenes | 97.2 / 29.1 |  |
| F-24 Stealth Fighter | BYAE | Works | Full speed | 150.8 / 54.6 |  |
| F-Zero - Maximum Velocity | AFZE | Works | Full speed, slow scenes | 71.4 / 34.1 |  |
| F-Zero GP Legend | BFZE | Works | Playable, below full speed | 54.8 / 23.4 |  |
| FA-18F Super Hornet | BF8E | Works | Slow | 35.4 / 15.7 |  |
| FIFA 06 [E] | BF6E | Works | Full speed, slow scenes | 85.6 / 25.5 |  |
| FIFA 2005 [E] | BF5E | Works | Full speed, slow scenes | 114.0 / 16.6 |  |
| Fifa Word Cup Germany 2006 [E] | B6WE | Works | Full speed, slow scenes | 69.1 / 19.8 |  |
| Final Fantasy I y II [E] | BFFP | Works | Full speed, slow scenes | 62.8 / 16.7 |  |
| Final Fantasy Tactics [E] | AFXP | Works | Playable, below full speed | 51.2 / 28.9 |  |
| Final Fantasy V Advance [E] | BZ5P | Works | Slow | 37.3 / 19.4 |  |
| Final Fantasy VI Advance [E] | BZ6P | Works | Slow | 32.1 / 17.7 |  |
| Final Fight One | AFFP | Works | Full speed | 65.5 / 50.0 |  |
| Fire Emblem - Fuuin no Tsurugi [E] | AFEJ | Works | Playable, below full speed | 52.2 / 20.7 |  |
| Fire Emblem - The Sacred Stones [E] | BE8P | Works | Full speed, slow scenes | 64.8 / 20.6 |  |
| Fire Pro Wrestling | AFPE | Works | Full speed, slow scenes | 63.9 / 9.2 |  |
| Fortress | AFOE | Works | Full speed | 123.2 / 57.7 |  |
| Froggers Adventures - Temple of the Frog [E] | AFRE | Works | Playable, below full speed | 41.7 / 2.3 |  |
| Game Shark GBA [E] |  | Works | Full speed, slow scenes | 64.9 / 37.1 |  |
| Gekido [E] | AGEP | Works | Full speed | 141.9 / 73.0 |  |
| Ghost Rider [E] | BR8E | Works | Playable, below full speed | 50.5 / 29.4 |  |
| Ghouls'n Ghosts | AG5E | Works | Full speed, slow scenes | 72.4 / 40.8 |  |
| GO! Go! Beckham [E] | AGQP | Works | Playable, below full speed | 53.0 / 33.4 |  |
| Godzilla Domination | AG4E | Works | Full speed | 85.6 / 68.7 |  |
| Golden Sun 1 [E] | AGSS | Works | Full speed, slow scenes | 76.8 / 31.4 |  |
| Golden Sun 2 - La edad perdida [E] | AGFS | Works | Playable, below full speed | 45.0 / 31.8 |  |
| Gradius Advance | AGAP | Works | Slow | 22.0 / 16.9 |  |
| Gradius Galaxies | AGAE | Works | Slow | 21.0 / 18.9 |  |
| Grand Theft Auto Advance [E] | BGTP | Works | Full speed, slow scenes | 128.4 / 32.2 |  |
| Grim Adventures Of Billy & Mandy | BIEE | Works | Full speed | 110.3 / 48.8 |  |
| GT Advance - Championship Racing | ATCX | Works | Full speed | 132.8 / 91.7 |  |
| GT Advance 2 - Rally Racing | A2GJ | Works | Slow | 33.7 / 19.2 |  |
| GT Advance 3 - Pro Concept Racing | A2GE | Works | Full speed, slow scenes | 65.4 / 18.9 |  |
| GT Racers | BJAP | Works | Slow | 35.3 / 20.7 |  |
| Guilty Gear X [E] | AGXP | Works | Playable, below full speed | 46.8 / 21.1 |  |
| Gunstar Future Heroes [E] | BHGP | Works | Playable, below full speed | 49.6 / 29.4 |  |
| Harry Potter I - Piedra Filosofal [E] | AHRE | Works | Full speed | 169.7 / 117.6 |  |
| Harry Potter II - Camara Secreta [E] | A7HE | Works | Full speed, slow scenes | 63.5 / 34.7 |  |
| Harry Potter III - El Pricioner de Azkabam [E] | BHTE | Works | Full speed, slow scenes | 61.1 / 33.6 |  |
| Harry Potter IV - El Caliz del Fuego [E] | BH8E | Works | Playable, below full speed | 48.9 / 34.4 |  |
| Harry Potter V - La Orden del Fenix [E] | BJXE | Works | Full speed, slow scenes | 85.2 / 27.3 |  |
| Harvest Moon Friends of Mineral Town | A4NE | Works | Full speed | 96.5 / 45.1 |  |
| High Heat Baseball 2002 [E] | ASSE | Works | Full speed, slow scenes | 89.8 / 42.9 |  |
| Hombres de Negro - the series | AMIP | Works | Full speed | 210.8 / 52.2 |  |
| Hot Potato | AHPE | Works | Full speed | 220.3 / 93.8 |  |
| Hot Wheels Burnin Rubber | AHWE | Works | Full speed, slow scenes | 90.1 / 22.1 |  |
| Ice Age [E] | AIAP | Works | Playable, below full speed | 46.1 / 32.8 |  |
| Inspector Gadget [E] | AIGP | Works | Full speed | 95.5 / 48.7 |  |
| Inspector Gadget Racing [E] | AIRP | Works | Slow | 27.9 / 16.9 |  |
| International Karate Advanced | AIKP | Works | Full speed | 69.3 / 61.1 |  |
| International Superstar Soccer (E) | AISP | Works | Slow | 20.1 / 18.1 |  |
| Iridion 3D | AI3E | Works | Slow | 27.2 / 13.3 |  |
| Jackie Chan Adventures - Legend Of The Dark Hand | AJCE | Works | Full speed, slow scenes | 63.5 / 36.5 |  |
| Jimmy Neutron - Boy Genius | AJNE | Works | Slow | 33.7 / 18.3 |  |
| Jurassic Park 3 - DNA Factor [E] | ADNP | Works | Slow | 26.4 / 21.1 |  |
| Jurassic Park 3 - Island Attack [E] | AJQE | Works | Slow | 38.7 / 26.8 |  |
| Jurassic Park 3 - Park Builder [E] | AJ3E | Works | Slow | 20.5 / 15.6 |  |
| Justice League - Chronicles | BJLE | Works | Slow | 22.1 / 12.2 |  |
| Justice League - Injustice For All [E] | AJLP | Works | Slow | 25.4 / 19.8 |  |
| Justice League Heroes - The Flash [E] | BJHP | Works | Full speed, slow scenes | 73.9 / 31.9 |  |
| Kao The Kangaroo [E] | AKKE | Works | Slow | 35.9 / 26.9 |  |
| King Kong - The 8th Wonder Of The World [E] | BKQE | Works | Full speed, slow scenes | 79.9 / 36.6 |  |
| Kingdom Hearts - Chain of Memories [E] | B8CP | Works | Playable, below full speed | 58.1 / 18.0 |  |
| Kirby  Nightmare in Dreamland | A7KE | Works | Slow | 27.6 / 26.9 |  |
| Kirby & The Amazing Mirror [E] | B8KP | Works | Playable, below full speed | 41.4 / 27.5 |  |
| Kirby Star Fountain of Dream [J] | A7KJ | Works | Full speed, slow scenes | 68.8 / 27.3 |  |
| Klonoa - Empire of Dreams [E] | AKLE | Works | Full speed, slow scenes | 88.7 / 27.0 |  |
| Klonoa Heroes - Densetsu no Star Medal [J] | AK7J | Works | Slow | 26.4 / 20.3 |  |
| Konami Collector's Series - Arcade Classics [E] | AKCP | Works | Full speed | 130.2 / 90.0 |  |
| Krazy Racers | AKWP | Works | Full speed | 62.6 / 48.3 |  |
| Kuru Kuru Kururin | AKRP | Works | Full speed, slow scenes | 62.4 / 37.1 |  |
| Lego Bionicle | ALBE | Works | Full speed | 115.3 / 78.1 |  |
| Lego Island 2 | AL2E | Works | Full speed, slow scenes | 95.2 / 43.6 |  |
| Los Sims - Bustin' Out [E] | ASIE | Works | Full speed | 79.9 / 45.1 |  |
| Los Sims 2 [E] | B46E | Works | Full speed, slow scenes | 65.2 / 37.3 |  |
| Los Sims en la ciudad [E] | BOCE | Works | Full speed, slow scenes | 62.5 / 28.8 |  |
| Lucky Luke - Wanted! [E] | ALLP | Works | Full speed, slow scenes | 77.7 / 30.5 |  |
| Lunar Legend | ALNE | Works | Playable, below full speed | 44.3 / 37.4 |  |
| M&M's Blast! | AMLE | Works | Slow | 32.7 / 25.9 |  |
| M-Type |  | Works | Full speed | 63.6 / 57.6 |  |
| Madden 2002 | A2ME | Works | Slow | 14.5 / 6.2 |  |
| Magi Nation [J] | A2IJ | Works | Slow | 33.1 / 30.1 |  |
| Mario & Luigi Superstar Saga [E] | A88P | Works | Playable, below full speed | 51.4 / 33.3 |  |
| Mario Golf - Advance Tour [E] | BMGS | Works | Playable, below full speed | 47.3 / 16.5 |  |
| Mario Kart - Super Circuit [E] | AMKP | Works | Playable, below full speed | 52.1 / 20.0 |  |
| Mario Party Advance [E] | B8MP | Works | Full speed | 108.9 / 96.7 |  |
| Mario Tennis Power Tour [E] | BTME | Works | Full speed | 155.9 / 141.8 |  |
| Marvel - Ultimate Alliance | B4MP | Works | Playable, below full speed | 46.6 / 26.2 |  |
| Mat Hoffman's Pro BMX [Frances] | AHOX | Works | Full speed | 91.1 / 60.0 |  |
| Medabots - Metabee Version | A8BP | Works | Playable, below full speed | 52.0 / 14.5 |  |
| Medabots AX - Metabee Version [E] | AK8P | Works | Full speed, slow scenes | 80.6 / 42.0 |  |
| Medabots AX - Rokusho Version [E] | AK9P | Works | Full speed, slow scenes | 80.1 / 42.4 |  |
| Medal Of Honor - Infiltrator | BMHE | Works | Slow | 29.4 / 22.2 |  |
| Medal Of Honor Underground | AUGE | Works | Playable, below full speed | 59.0 / 40.3 |  |
| Megaman & Bass | A6ME | Works | Full speed | 69.4 / 48.7 |  |
| MegaMan Battle Network 1 | AREE | Works | Slow | 22.0 / 20.4 |  |
| MegaMan Battle Network 2 | AM2P | Works | Slow | 20.9 / 15.1 |  |
| Megaman Zero 1 [E] | AZCE | Works | Full speed | 81.6 / 54.2 |  |
| Megaman Zero 1 | AZCE | Works | Full speed | 81.6 / 54.9 |  |
| Megaman Zero 2 [E] | A62E | Works | Playable, below full speed | 44.2 / 26.9 |  |
| Megaman Zero 2 | A62E | Works | Playable, below full speed | 43.6 / 25.6 |  |
| MegaMan Zero 3 [E] | BZ3P | Works | Playable, below full speed | 53.5 / 34.9 |  |
| MegaMan Zero 3 | BZ3P | Works | Playable, below full speed | 51.3 / 31.2 |  |
| MegaMan Zero 4 [E] | B4ZP | Works | Playable, below full speed | 58.2 / 19.2 |  |
| MegaMan Zero 4 | B4ZP | Works | Playable, below full speed | 58.2 / 19.1 |  |
| Metal Slug Advance [E] | BSMP | Works | Full speed, slow scenes | 75.4 / 41.0 |  |
| Metroid - Zero Mission [E] | BMXP | Works | Full speed, slow scenes | 71.6 / 41.0 |  |
| Metroid Fusion [E] | AMTP | Works | Full speed | 103.1 / 59.8 |  |
| Midnight Club Street Racing | AMQE | Works | Full speed | 101.9 / 67.7 |  |
| Midway Arcade Hits | AM3E | Works | Full speed | 209.9 / 72.7 |  |
| Mission Impossible - Operation Surma [E] | AIHP | Works | Full speed, slow scenes | 83.0 / 44.9 |  |
| Monster House [E] | BQ7X | Works | Playable, below full speed | 40.3 / 25.4 |  |
| Monster Maker 4 - Flash Card [J] | AA4J | Works | Full speed | 91.7 / 56.9 |  |
| Monster Rancher Advance | AMFE | Works | Full speed, slow scenes | 91.2 / 42.6 |  |
| Monsters Inc | AMXE | Works | Playable, below full speed | 51.1 / 42.1 |  |
| Mortal Kombat Deadly Alliance | AXDE | Works | Slow | 27.6 / 27.0 |  |
| Motoracer Advance [E] | A9MP | Works | Slow | 26.6 / 11.1 |  |
| Nancy Drew - Message in a Haunted Mansion | ANDE | Works | Full speed | 88.1 / 60.0 |  |
| Narnia - El leon la bruja y el armario [E] | B2WE | Works | Full speed, slow scenes | 68.6 / 33.1 |  |
| Naruto - Konoha Senki [J] | AUEJ | Works | Full speed | 128.9 / 80.2 |  |
| Naruto - Ninja Council 2 | BN2E | Works | Slow | 22.7 / 17.2 |  |
| Naruto - Ninja Council | A7AE | Works | Full speed | 118.2 / 64.7 |  |
| Naruto - Uketsugareshi Hi No Ishi [J] | BNRJ | Works | Full speed | 103.2 / 64.5 |  |
| Naruto- Ninja council 2 [E] | BN2E | Works | Slow | 22.4 / 16.9 |  |
| Need for Speed - Most Wanted [E] | BNWE | Works | Slow | 14.3 / 9.0 |  |
| Need for Speed Carbon - Own The City [E] | BN7E | Works | Slow | 20.0 / 9.0 |  |
| Need for Speed Most Wanted | BNWE | Works | Slow | 14.3 / 9.0 |  |
| Need For Speed Underground 1 | BNSE | Works | Playable, below full speed | 55.7 / 28.7 |  |
| Need for Speed Underground 2 [E] | BNFE | Works | Playable, below full speed | 48.6 / 18.3 |  |
| NFL Blitz 2002 | ABZE | Works | Full speed | 177.6 / 86.5 |  |
| No Rules - Get Phat [E] | AGPE | Works | Full speed, slow scenes | 91.6 / 33.9 |  |
| Pac-Man Collection | APCE | Works | Playable, below full speed | 46.6 / 23.9 |  |
| Pac-Man | ANME | Works | Full speed | 165.7 / 89.2 |  |
| Phalanx - The Enforce Fighter A-144 [E] | APXP | Works | Slow | 32.2 / 20.8 |  |
| Phil Of The Future | BFXE | Works | Full speed, slow scenes | 69.0 / 31.6 |  |
| Pinball Advance [E] | APZP | Works | Slow | 30.9 / 19.4 |  |
| Pinball hardcore | AH6E | Works | Full speed | 90.6 / 51.3 |  |
| Pinobee - Wings of Adventure | APBE | Works | Full speed | 96.8 / 50.8 |  |
| Piratas del Caribe - El cofre del hombre muerto [E] | B8QE | Works | Full speed, slow scenes | 78.2 / 28.5 |  |
| Pitfall - The Mayan Adventure | APFE | Works | Full speed | 99.9 / 52.3 |  |
| Planet Monsters [E] | APME | Works | Full speed, slow scenes | 92.2 / 42.6 |  |
| Planet of the Apes [E] | AYNP | Works | Full speed | 71.2 / 47.3 |  |
| Pocket Monsters - Ruby (Japan) | AXVJ | Works | Full speed | 119.8 / 71.8 |  |
| Pocket Monsters - Sapphire (Japan) | AXPJ | Works | Full speed | 119.0 / 67.8 |  |
| Pokemon - Emerald Version (USA, Europe) | BPEE | Works | Full speed, slow scenes | 99.4 / 35.7 |  |
| Pokemon - LeafGreen Version (USA, Europe) (Rev 1) | BPGE | Works | Full speed, slow scenes | 95.6 / 40.6 |  |
| Pokemon Esmeralda [E] | BPES | Works | Full speed, slow scenes | 101.5 / 36.1 |  |
| Pokemon Mundo misterioso [E] | B24P | Works | Playable, below full speed | 56.9 / 43.6 |  |
| Pokemon Pinball RZ [E] | BPPP | Works | Full speed, slow scenes | 60.7 / 30.9 |  |
| Pokemon Rubi [E] | AXVS | Works | Full speed | 116.6 / 71.1 |  |
| Pok∙mon - Chaos Black Version | BPRE | Works | Full speed, slow scenes | 94.8 / 40.7 |  |
| Pok∙mon Verde hoja [E] | BPGS | Works | Full speed, slow scenes | 95.3 / 41.6 |  |
| Pok∙mon Zafiro [E] | AXPS | Works | Full speed | 116.8 / 71.6 |  |
| Power Rangers Time Force | APRE | Works | Full speed | 66.3 / 52.0 |  |
| Prehistorik Man | APHE | Works | Playable, below full speed | 55.5 / 24.9 |  |
| Prince of Persia - The Sands of Time [E] | BPYP | Works | Full speed, slow scenes | 60.6 / 37.2 |  |
| Punch King - Arcade Boxing | APGE | Works | Full speed | 69.2 / 50.9 |  |
| Puyo Pop Fever [E] | BPFP | Works | Full speed, slow scenes | 142.6 / 27.5 |  |
| Quieres Ser Millonario [E] | A55S | Works | Full speed | 73.8 / 60.4 |  |
| Racing Gears Advance [E] | BRAP | Works | Full speed, slow scenes | 75.2 / 28.3 |  |
| Rainbow Six - Rogue Spear [E] | AR6P | Works | Playable, below full speed | 54.8 / 44.8 |  |
| Rampage Puzzle Attack | ARXE | Works | Full speed, slow scenes | 68.6 / 29.1 |  |
| Rave Master - Special Attack Force! | BRME | Works | Slow | 32.6 / 22.1 |  |
| Rayman - Hoodlums Revenge [E] | BRYP | Works | Playable, below full speed | 45.2 / 19.0 |  |
| Rayman 10th Anniversary - Rayman Advance + Rayman 3 [E] | BX5P | Works | Playable, below full speed | 46.4 / 23.7 |  |
| RayMan Advance [E] | ARYP | Works | Slow | 39.8 / 23.0 |  |
| Rayman Raving Rabbids [E] | BQ3P | Works | Slow | 24.7 / 15.1 |  |
| Razor Freestyle Scooter | ARFE | Works | Full speed | 72.8 / 45.3 |  |
| Ready 2 Rumble Boxing - Round 2 | AR2E | Works | Full speed, slow scenes | 87.9 / 37.8 |  |
| Rebelstar Tactical Command [E] | BRLP | Works | Slow | 34.3 / 22.8 |  |
| Reign Of Fire [E] | AR9E | Works | Full speed, slow scenes | 63.7 / 36.1 |  |
| Robot Wars - Advanced Destruction [E] | ARWP | Works | Full speed | 123.4 / 62.5 |  |
| Robotech - The Macross Saga [E] | ARBE | Works | Full speed, slow scenes | 61.8 / 29.8 |  |
| Robots [E] | BRTP | Works | Full speed, slow scenes | 63.4 / 29.0 |  |
| Rocket Power Dream Scheme | ARKE | Works | Slow | 38.7 / 25.7 |  |
| Rocky [E] | AR8E | Works | Full speed, slow scenes | 96.5 / 30.9 |  |
| Rugrats - Castle Capers | ARGE | Works | Full speed, slow scenes | 66.1 / 29.1 |  |
| Sabrewulf | AWUP | Works | Full speed, slow scenes | 59.8 / 23.4 |  |
| Samurai Jack - The Amulet Of Time | AJTE | Works | Full speed, slow scenes | 61.8 / 27.1 |  |
| Scooby-Doo and the Cyber Chase | ASDE | Works | Full speed | 90.0 / 45.6 |  |
| Shaman King - Legacy Of The Spirits - Soaring Hawk | BHLE | Works | Full speed | 129.3 / 49.9 |  |
| Shaman King - Legacy Of The Spirits - Sprinting Wolf | BWSE | Works | Full speed | 129.1 / 49.9 |  |
| Shaman King - Master Of Spirits 2 | B2MP | Works | Slow | 31.5 / 20.4 |  |
| Shaman King - Master Of Spirits | BSOE | Works | Slow | 33.1 / 23.2 |  |
| Shaman King 3 - Cho Senji Ryakketsu 3 [J] | AL3J | Works | Full speed, slow scenes | 104.9 / 39.8 |  |
| Shinchan Aventuras en Cineland [E] | BKCS | Works | Full speed, slow scenes | 79.8 / 22.0 |  |
| Shinchan contra los mu¤ecos de Shock Gan [E] | BC2S | Works | Full speed, slow scenes | 69.0 / 17.4 |  |
| Shining Force [E] | AF5P | Works | Full speed, slow scenes | 68.7 / 39.8 |  |
| Shining Soul [E] | AHUP | Works | Full speed | 142.5 / 60.2 |  |
| Shining Soul II [E] | AU2P | Works | Full speed | 108.0 / 58.4 |  |
| Shrek - Hassle At The Castle | AH4E | Works | Full speed | 125.2 / 62.5 |  |
| Shrek - Smash N' Crash Racing [E] | B4IP | Works | Full speed, slow scenes | 83.6 / 38.2 |  |
| Shrek - Super Slam [E] | B4UE | Works | Full speed | 88.3 / 58.3 |  |
| Shrek - Swamp Kart [E] | AS4E | Works | Slow | 17.8 / 12.3 |  |
| Shrek 2 - Beg For Mercy | BSIE | Works | Slow | 31.3 / 15.8 |  |
| Silent Hill - Play Novels [J] | ASHJ | Works | Full speed | 196.2 / 92.0 |  |
| Silent Scope | AIPP | Works | Full speed, slow scenes | 59.5 / 35.2 |  |
| Sim City 2000 | A5CE | Works | Full speed | 165.4 / 105.8 |  |
| Snood | ASQE | Works | Full speed | 139.1 / 77.6 |  |
| Sonic Advance 1 | ASOE | Works | Full speed | 66.4 / 60.9 |  |
| Sonic Advance 2 [E] | A2NJ | Works | Full speed | 65.8 / 56.2 |  |
| Sonic Advance 2 | A2NP | Works | Full speed | 65.5 / 55.7 |  |
| Sonic Advance 3 | B3SE | Works | Playable, below full speed | 51.7 / 22.7 |  |
| Sonic Battle [E] | BSBP | Works | Full speed | 132.4 / 47.3 |  |
| Spider-Man Battle for New York [E] | BC9P | Works | Full speed, slow scenes | 62.6 / 27.2 |  |
| Spiderman - Mysterio's Menace | ASEE | Works | Playable, below full speed | 46.8 / 29.0 |  |
| Spiderman 3 [E] | BI3S | Works | Slow | 39.7 / 24.3 |  |
| Spiderman | AKXE | Works | Full speed, slow scenes | 74.8 / 41.8 |  |
| Sponge Bob Square Pants - SuperSponge | ASPE | Works | Full speed, slow scenes | 185.3 / 38.6 |  |
| Sports Illustrated For Kids - Football | AKFE | Works | Full speed | 243.2 / 122.1 |  |
| Sports Illustrated For Kids Baseball | AKBE | Works | Playable, below full speed | 56.1 / 40.4 |  |
| Spyro - Season of Ice [E] | ASYE | Works | Full speed, slow scenes | 61.4 / 21.4 |  |
| Spyro Fusion [E] | BSTP | Works | Slow | 24.2 / 8.8 |  |
| SSX Tricky | AXYE | Works | Slow | 21.7 / 9.3 |  |
| Star Wars - The new droid army [E] | A2WP | Works | Slow | 24.2 / 11.2 |  |
| Star Wars Episode II - Attack of the Clones [E] | AS2X | Works | Full speed, slow scenes | 68.0 / 22.7 |  |
| Star Wars Episode III - Revenge of the Sith [E] | BE3P | Works | Full speed | 97.6 / 45.3 |  |
| Star Wars Trilogy - Apprentice of the Force [E] | BCKP | Works | Full speed | 103.8 / 47.0 |  |
| StarWars- Jedi Power Battles | ASWE | Works | Full speed, slow scenes | 110.0 / 35.7 |  |
| Street Fighter Zero 3 Upper [J] | AZUJ | Works | Full speed, slow scenes | 66.5 / 36.6 |  |
| Stuntman | AUXE | Works | Slow | 28.1 / 16.4 |  |
| Super Bust-A-Move [E] | ABMP | Works | Full speed | 242.6 / 112.1 |  |
| Super Dodgeball Advance | ADFE | Works | Full speed | 97.8 / 46.2 |  |
| Super Ghouls'n Ghosts | AG5E | Works | Full speed, slow scenes | 72.7 / 41.4 |  |
| Super Mario Advance 1 | AMZE | Works | Full speed | 65.9 / 49.3 |  |
| Super Mario Advance 2 - Super Mario World | AA2E | Works | Slow | 32.4 / 19.9 |  |
| Super Mario Advance 3 - Yoshi's Island [E] | A3AP | Works | Slow | 23.9 / 2.7 |  |
| Super Mario Advance 3 - Yoshi's Island | A3AE | Works | Full speed, slow scenes | 163.9 / 36.8 |  |
| Super Monkey Ball Jr [E] | ALUP | Works | Slow | 22.6 / 8.4 |  |
| Super Monkey Ball Jr | ALUE | Works | Slow | 22.5 / 8.4 |  |
| Super Street Fighter II Turbo Revival | AXRP | Works | Slow | 19.7 / 15.1 |  |
| Supercampeones [J] | AKYJ | Works | Playable, below full speed | 51.4 / 24.0 |  |
| Sword of Mana [E] | AVSY | Works | Slow | 28.5 / 14.6 |  |
| Tactics Ogre | ATOE | Works | Slow | 37.2 / 25.0 |  |
| Tales of Phantasia [E] | AN8P | Works | Full speed, slow scenes | 66.5 / 33.5 |  |
| Tang Tang | ATAE | Works | Slow | 33.1 / 25.3 |  |
| Teen Titans | BBLE | Works | Slow | 28.1 / 20.7 |  |
| Teenage Mutant Ninja Turtles [E] | BNTP | Works | Full speed, slow scenes | 79.5 / 24.9 |  |
| Tekken Advance | ATKE | Works | Slow | 30.5 / 18.2 |  |
| Tetris Worlds | ATWE | Works | Full speed, slow scenes | 67.6 / 29.2 |  |
| The Chevrolet Corvette 50th Anniversary | AVCE | Works | Slow | 20.8 / 11.0 |  |
| The Incredible Hulk [E] | AHLP | Works | Full speed | 125.9 / 56.2 |  |
| The Incredible Hulk | AHLE | Works | Full speed | 122.0 / 50.2 |  |
| The Incredibles - Rise Of The Underminer | BIQE | Works | Slow | 38.0 / 21.6 |  |
| The Incredibles | BICE | Works | Full speed, slow scenes | 62.9 / 30.0 |  |
| The Invincible Iron Man | AIOE | Works | Full speed, slow scenes | 65.9 / 33.9 |  |
| The King Of Fighters EX - Neo Blood | AKOP | Works | Full speed, slow scenes | 65.4 / 22.5 |  |
| The King Of Fighters EX 2 - Howling Blood | AEXE | Works | Full speed | 80.2 / 51.5 |  |
| The Lord of the Rings - The Fellowship of the Ring [E] | ALOP | Works | Slow | 31.2 / 11.1 |  |
| The Lord of the Rings - The Hobbit [E] | AH9P | Works | Slow | 28.3 / 24.7 |  |
| The Lord of the Rings - The Return Of The King [E] | BLRE | Works | Full speed | 62.1 / 48.2 |  |
| The Lord of the Rings - The Third Age [E] | B3AE | Works | Full speed, slow scenes | 65.8 / 38.6 |  |
| The Lord Of The Rings - The Two Towers [E] | ALPE | Works | Full speed, slow scenes | 103.5 / 44.8 |  |
| The PowerPuff Girls - Him And Seek | AP5E | Works | Full speed, slow scenes | 59.6 / 26.9 |  |
| The Powerpuff Girls - Mojo Jojo A-Go-Go [E] | APTE | Works | Slow | 25.1 / 20.8 |  |
| The Scorpion King - Sword Of Osiris | ASZE | Works | Full speed, slow scenes | 66.4 / 44.4 |  |
| The Simpsons - Road Rage | A4AE | Works | Playable, below full speed | 47.6 / 16.7 |  |
| The Wild Thornberrys - Chimp Chase | AWTE | Works | Full speed, slow scenes | 67.9 / 26.5 |  |
| Thunderbirds - International Rescue | ATNP | Works | Full speed | 208.6 / 129.0 |  |
| Tir Et But [Frances] | ATVP | Works | Full speed, slow scenes | 106.6 / 28.9 |  |
| Tom and Jerry - The Magic Ring [E] | ATJE | Works | Full speed, slow scenes | 60.4 / 43.4 |  |
| Tomb Raider The Prophecey | AL9P | Does not start | - |  | undefined_instruction |
| Tony Hawk Pro Skater 4 | AT6E | Works | Slow | 33.8 / 22.0 |  |
| Tony Hawk's Pro Skater 2 | ATHD | Works | Slow | 39.9 / 17.9 |  |
| Tony Hawk's Pro Skater 3 | AT3E | Works | Slow | 32.8 / 17.3 |  |
| Tony Hawks Downhill Jam [E] | BXSP | Works | Slow | 37.0 / 21.3 |  |
| Top Gear GT Championship | ATCP | Works | Full speed | 133.0 / 91.8 |  |
| Top Gear Rally [E] | BTGX | Works | Slow | 25.9 / 8.7 |  |
| Total Soccer de Steven Gerrard 2002 [E] | ATUP | Works | Full speed | 108.3 / 63.6 |  |
| Total Soccer Manager [E] | ATFP | Works | Full speed | 104.9 / 47.5 |  |
| Tweety and the Magic Gems | ATMP | Works | Full speed | 138.2 / 91.1 |  |
| V-Rally 3 [E] | AVRP | Works | Slow | 30.8 / 14.5 |  |
| Van Helsing | BANE | Works | Slow | 23.7 / 16.9 |  |
| Virtual Kasparov | AVKP | Works | Slow | 39.1 / 24.1 |  |
| Wakeboarding Unleashed | AWDE | Works | Slow | 31.2 / 20.5 |  |
| Wario Land 4 | AWAE | Works | Full speed, slow scenes | 95.5 / 42.1 |  |
| Wario Ware-inc | AZWE | Works | Playable, below full speed | 53.6 / 33.2 |  |
| Woody Woodpecker In Crazy Castle 5 | AWWP | Works | Slow | 34.8 / 11.7 |  |
| Worms Blast [E] | AWBP | Works | Playable, below full speed | 45.5 / 31.6 |  |
| WrestleMania | AW8E | Works | Slow | 27.8 / 25.2 |  |
| WWF Road to Wrestlemania | AWFE | Works | Full speed | 137.0 / 74.1 |  |
| X-Men - The Official Game [E] | B3XP | Works | Full speed, slow scenes | 85.5 / 35.2 |  |
| X-Men- Reign of Apocalypse | AXME | Works | Full speed, slow scenes | 92.1 / 34.9 |  |
| Xploder Advance [E] |  | Works | Slow | 8.0 / 6.2 |  |
| Yoshi's Universal Gravitation [E] | KYGP | Works | Full speed | 120.1 / 73.1 |  |
| Yu Yu Hakusho - Ghostfiles - Tournament Tactics [E] | BRGE | Works | Full speed | 150.5 / 66.0 |  |
| Yu-Gi-Oh! - Las cartas sagradas [E] | AY7P | Works | Full speed | 117.4 / 71.6 |  |
| Yu-Gi-Oh! - Ultimate Masters Edition [E] | BY6P | Works | Slow | 23.6 / 19.8 |  |
| Yu-Gi-Oh! Destiny Board Traveler [E] | BYDP | Works | Full speed | 107.1 / 73.9 |  |
| Yu-Gi-Oh! Dungeondice Monsters [J] | AYDJ | Works | Slow | 31.9 / 22.5 |  |
| Yu-Gi-Oh! GX - Duel Academy | BYGE | Works | Slow | 28.4 / 23.8 |  |
| Zelda - A Link To The Past [E] | AZLP | Works | Full speed | 96.5 / 71.4 |  |
| Zelda - The Minish Cap [E] | BZMP | Works | Full speed | 79.3 / 59.0 |  |
| Zoids Legacy | AZ2E | Works | Full speed, slow scenes | 79.2 / 19.7 |  |
