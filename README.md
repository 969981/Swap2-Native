# Swap2-Native

[![Discord](https://img.shields.io/badge/Discord-Mamcjr%20Ports-5865F2?logo=discord&logoColor=white)](https://discord.gg/XvfThEkx8S)

Play your own copies of Nintendo Switch 2 games natively on Android phones.

It is not an emulator: the game's own ARM64 code runs directly on the phone's CPU (rewritten only where Android's kernel requires it), a host answers the Switch 2's system calls and services, the game's NVN2 graphics commands are replayed on Vulkan, and its shaders are translated to SPIR-V, offline on a computer or on the phone itself. The app is `com.swap2native`; one APK runs every game.

Forked from Banana Native v0.1.1 by moceure, itself built on nxnative by seedds (MIT).

> [!CAUTION]
> Only download the app from this repository's [Releases](https://github.com/mamcjr/Swap2-Native/releases). Copies elsewhere are not made here.

> [!IMPORTANT]
> Experimental. Most of this code was written with AI coding assistants and tested by hand on a few phones, mostly one POCO F7 Ultra. Expect bugs, heat and slowdowns.

## Games

Version 0.2.9-beta carries 217 game profiles, 91 of them for Switch 2 games. Opened on our phones so far: the 13 in this first table. The other 78 are [listed below](#profiles-not-tested-here-yet), 68 of them new in 0.2.8.

### Tested on the phone

Status on the phone and the frame rates measured there, from each game's note (POCO F7 Ultra, Snapdragon 8 Elite; 891.14 is Qualcomm's driver the app offers, Turnip the Mesa driver from its driver download):

| Game | Title ID | Version | Frame rate on the POCO F7 Ultra | Status on Android |
|---|---|---|---|---|
| [The Legend of Zelda: Ocarina of Time](dm/games/0400486024DEC000/README.md) | `0400486024DEC000` | update v131072 | about 30 fps in Kokiri Forest (the 30 fps cap); 24-28 fps walking in Hyrule Field, 19-23 in Castle Town (Swap2-Turnip) | **In bring-up, gets into gameplay**: Link's house, Kokiri Forest, Hyrule Field, Castle Town. Open: heavy scenes limited by the GPU, memory pressure |
| [Donkey Kong Bananza](dm/games/040074A01BF12000/README.md) | `040074A01BF12000` | update v458752 | 18-20 fps in the first level (Swap2-Turnip) | **Plays** the first level |
| [Mario Kart World](dm/games/0400C3F00006E000/README.md) | `0400C3F00006E000` | 1.8.0 | 26-51 fps in Time Trials (Turnip Gen8 V39) | **Plays** races with Turnip; Qualcomm 891.14 runs it too |
| [Pokémon Pokopia](dm/games/0400A3A01EE4C000/README.md) | `0400A3A01EE4C000` | updates v655360 (Ver. 2.0.1), v720896 (3.0.0) | 60 fps in the first area (891.14) | **Experimental**: the opening and the first area; a long pause while one shader compiles |
| [Hyrule Warriors: Age of Imprisonment](dm/games/04003F40232DE000/README.md) | `04003F40232DE000` | update v196608 | 60 fps in the opening, 30 fps in the first field (891.14) | **In bring-up**: the opening and the first field; battles not reached |
| [Splatoon Raiders](dm/games/0400380020056000/README.md) | `0400380020056000` | update v65536 | 60 fps in menus; 27-56 fps in the hub (Turnip Gen8 V39) | **In bring-up**: menus and the hub; use Turnip (the 3D scenes come out white on 891.14) |
| [Fire Emblem Fortune's Weave](dm/games/04007EF01F8AE000/README.md) | `04007EF01F8AE000` | v131072 | 30 fps, the game's own rate (891.14) | **In bring-up**: the opening's dialogue scenes; the opening movie is black |
| [Mario Tennis Fever](dm/games/0400D4201C6EA000/README.md) | `0400D4201C6EA000` | update v327680 (1.1.1) | 60 fps on the practice court (891.14 and Swap2-Turnip) | **In bring-up**: the title and the practice court; matches not checked yet. 0.2.6-beta to 0.2.8-beta could not prepare it on the phone (it stopped at 96 %); fixed in 0.2.8.1-beta |
| [Star Fox](dm/games/0400E88025B1A000/README.md) | `0400E88025B1A000` | update v131072 | 60 fps at the title and menus, 30 fps in cutscenes (891.14) | **In bring-up**: up to the first mission; its cutscenes were too bright in November, corrected since but not checked again |
| [Yoshi and the Mysterious Book](dm/games/0400245021D2C000/README.md) | `0400245021D2C000` | update v131072 (Ver. 1.0.2) | 52-60 fps at the title and the first chapter's opening (891.14 and Turnip) | **In bring-up**: the first chapter's opening, drawn right since 0.2.8 |
| [Resident Evil Requiem](dm/games/0400A58024718000/README.md) | `0400A58024718000` | v0 | 8-12 fps in the first street (Swap2-Turnip) | **Not playable yet**: the menus, the opening and the first street |
| [STREET FIGHTER 6](dm/games/040078001CCF6000/README.md) | `040078001CCF6000` | 1.0.17 | 28-60 fps in a Versus fight, lower once the phone is hot; 19-31 fps in World Tour (Swap2-Turnip) | **Plays** Versus against the console; World Tour opens, checked up to the start of its tutorial |
| [FINAL FANTASY VII REBIRTH](dm/games/04008BE0262BC000/README.md) | `04008BE0262BC000` | v262144 | 30 fps in the menus, 1-4 fps in the first 3D place (Swap2-Turnip) | **Not playable yet**: the menus, the opening movie and the first 3D scenes, with parts of the world missing |

### Profiles not tested here yet

These Switch 2 games have a profile in the app, taken from Banana Native or upstream nxnative, but nobody has run them on our phones: they may not start. The last column is what the source reported, on a Mac unless it says Android. Their shaders are made on the phone, which can take hours. **(new)** marks the profiles added in 0.2.8. If you own one of these games, reports are welcome in the [issues](https://github.com/mamcjr/Swap2-Native/issues).

<details>
<summary>79 games</summary>

| Game | Title ID | Version | Profile from | Reported there |
|---|---|---|---|---|
| [Animal Crossing: New Horizons – Nintendo Switch 2 Edition](dm/games/04006F8002326000/README.md) **(new)** | `04006F8002326000` | 3.0.3 | Banana Native | Mac bring-up |
| [Assassin's Creed Shadows](dm/games/04008150213A2000/README.md) **(new)** | `04008150213A2000` | 1.0.21 | Banana Native | Provisional profile |
| [Back to the Dawn](dm/games/040055202608A000/README.md) **(new)** | `040055202608A000` | V2.0.0.33-RC | Banana Native | Provisional profile |
| [Bravely Default Flying Fairy HD Remaster](dm/games/0400DC401FCE6000/README.md) **(new)** | `0400DC401FCE6000` | v131072 | nxnative | Mac: opening verified |
| [BRIGANDINE ABYSS](dm/games/040010002804A000/README.md) **(new)** | `040010002804A000` | 1.0.2 | nxnative | Mac: opening battle verified |
| [Cronos: The New Dawn](dm/games/040023502410A000/README.md) **(new)** | `040023502410A000` | v655360 | Banana Native | Provisional profile |
| [Cyberpunk 2077](dm/games/0400DDB020648000/README.md) **(new)** | `0400DDB020648000` | v262144 | nxnative | See its note |
| [DAVE THE DIVER – Nintendo Switch 2 Edition](dm/games/040097F018538001/README.md) **(new)** | `040097F018538001` | 1.0.5.1111 | nxnative | Mac: opening verified |
| [DELTARUNE](dm/games/0400303021AAC000/README.md) **(new)** | `0400303021AAC000` | v655360 | nxnative | Mac: Chapter 1 opening tested |
| [Devil May Cry 5](dm/games/0400CA902660C000/README.md) **(new)** | `0400CA902660C000` | 1.1.0 | nxnative | Mac: opening tested |
| [Dragon’s Dogma 2: Dark Arisen](dm/games/0400BB80271AE000/README.md) **(new)** | `0400BB80271AE000` | 1.4.20 | nxnative | Mac: Gaol gameplay verified |
| [DYNASTY WARRIORS: ORIGINS](dm/games/0400617024E42000/README.md) **(new)** | `0400617024E42000` | 1.0.6 | nxnative | Mac: opening verified |
| [EA SPORTS FC 26](dm/games/0400C460219B2000/README.md) **(new)** | `0400C460219B2000` | 1.8b.4f9d | nxnative | Mac: match tested |
| [EA SPORTS FC 27](dm/games/0400CE0025D42000/README.md) **(new)** | `0400CE0025D42000` | 1.8f.d0b6 | nxnative | Mac: match tested |
| [eFootball Kick-Off!](dm/games/0400984020BE8000/README.md) **(new)** | `0400984020BE8000` | v0 | nxnative | Mac: opening verified |
| [ELDEN RING Tarnished Edition](dm/games/0400F5802371E000/README.md) **(new)** | `0400F5802371E000` | v0 (1.0.1) | Banana Native | See its note |
| [Fallout 4 Anniversary Edition](dm/games/0400B7A02454A000/README.md) **(new)** | `0400B7A02454A000` | 1.11.290.0 | nxnative | Mac: opening verified |
| [Fast Fusion](dm/games/040041E0212AE000/README.md) | `040041E0212AE000` | v262144 | Banana Native | See its note |
| [FATAL FRAME II: Crimson Butterfly REMAKE](dm/games/04005550254B8000/README.md) **(new)** | `04005550254B8000` | 1.04.00 | Banana Native | Provisional profile |
| [FINAL FANTASY VII REMAKE INTERGRADE](dm/games/040093D0233B0000/README.md) **(new)** | `040093D0233B0000` | 1.0.1 | nxnative | Mac: opening verified |
| [Hades II – Nintendo Switch 2 Edition](dm/games/0400A00019DE0000/README.md) **(new)** | `0400A00019DE0000` | 1.0.132876 | Banana Native | Provisional profile |
| [Harvest Moon: Echoes of Teradea – Nintendo Switch 2 Edition](dm/games/0400839022642001/README.md) **(new)** | `0400839022642001` | 1.1.0 | nxnative | See its note |
| [High On Life 2](dm/games/0400410024C4E000/README.md) **(new)** | `0400410024C4E000` | 1.0.9 | nxnative | Mac: opening verified |
| [HITMAN World of Assassination – Signature Edition](dm/games/04006CC0223D2000/README.md) **(new)** | `04006CC0223D2000` | 1.0.12 | nxnative | Mac: offline prologue verified |
| [Hogwarts Legacy (Nintendo Switch 2)](dm/games/04009570209F8000/README.md) **(new)** | `04009570209F8000` | v0 | Banana Native | Mac: opening verified |
| [Hollow Knight: Silksong – Nintendo Switch 2 Edition](dm/games/040013C00E930000/README.md) **(new)** | `040013C00E930000` | 1.0.30000 | Banana Native | Mac: opening tested |
| [HOT WHEELS INFINITE RUSH](dm/games/0400DBB02626E000/README.md) **(new)** | `0400DBB02626E000` | 1.0.9 | nxnative | Mac: opening driving verified |
| [Indiana Jones and the Great Circle](dm/games/0400C11023B5A000/README.md) **(new)** | `0400C11023B5A000` | 1.0.3 | nxnative | Mac: Peru opening verified |
| [Kirby Air Riders](dm/games/040077201BE50000/README.md) | `040077201BE50000` | v458752 | Banana Native | See its note |
| [Kirby and the Forgotten Land - Nintendo Switch 2 Edition](dm/games/04004D300C5AE001/README.md) | `04004D300C5AE001` | 1.1.0 | Banana Native | See its note |
| [Kunitsu-Gami: Path of the Goddess](dm/games/04000470212CE000/README.md) **(new)** | `04000470212CE000` | 4.1.0 | nxnative | Mac: title + Mt. Kafuku Summit verified |
| [Lies of P: Complete Edition](dm/games/0400F0E024D46000/README.md) **(new)** | `0400F0E024D46000` | 1.13.0 | Banana Native | Provisional profile |
| [Mario Kart 8 Deluxe (Switch 2)](dm/games/0400152000022000/README.md) **(new)** | `0400152000022000` | 4.0.1 | Banana Native | Mac bring-up |
| [Metroid Prime 4: Beyond – Nintendo Switch 2 Edition](dm/games/040019A01E2F2001/README.md) **(new)** | `040019A01E2F2001` | 1.1.0 | nxnative | Mac: Tanamaar tested |
| [Mewgenics](dm/games/04009B802881A000/README.md) **(new)** | `04009B802881A000` | 1.1.21220 | Banana Native | See its note |
| [Mina the Hollower – Nintendo Switch 2 Edition](dm/games/0400DCD01F306000/README.md) **(new)** | `0400DCD01F306000` | 1.0.5 | nxnative | Mac: ship deck tested |
| [Minecraft: Nintendo Switch 2 Edition](dm/games/04008A90274EC000/README.md) **(new)** | `04008A90274EC000` | 26.60 | Banana Native | Provisional profile |
| [MONSTER HUNTER STORIES 3: TWISTED REFLECTION](dm/games/0400D1E0237CC000/README.md) **(new)** | `0400D1E0237CC000` | 1.1.10 | Banana Native | Provisional profile |
| [MOUSE: P.I. For Hire](dm/games/040094B02455C000/README.md) **(new)** | `040094B02455C000` | 1.2.2 | Banana Native | Provisional profile |
| [Nintendo Switch 2 Welcome Tour](dm/games/040057C02159A000/README.md) | `040057C02159A000` | v262144 | Banana Native | See its note |
| [Nintendo Switch Sports Resort](dm/games/04008E001F098000/README.md) | `04008E001F098000` | v65536 | Banana Native | See its note |
| [Orbitals](dm/games/040032B023CA4000/README.md) | `040032B023CA4000` | 1.1.2.0 | Banana Native | See its note |
| [Overcooked! 2 - Nintendo Switch 2 Edition](dm/games/04006FD0080B2001/README.md) **(new)** | `04006FD0080B2001` | 1.0.19 | Banana Native | See its note |
| [Persona 3 Reload (Nintendo Switch 2)](dm/games/040091C0232EE000/README.md) **(new)** | `040091C0232EE000` | v262144 | Banana Native | See its note |
| [Pikmin 4 – Nintendo Switch 2 Edition](dm/games/0400B7C00933A000/README.md) **(new)** | `0400B7C00933A000` | 2.0.0 | nxnative | See its note |
| [Pokémon Legends: Z-A – Nintendo Switch 2 Edition](dm/games/0400F43008C44001/README.md) **(new)** | `0400F43008C44001` | 2.0.2 | nxnative | See its note |
| [Pokémon Scarlet – Nintendo Switch 2 Edition](dm/games/0400A3D008C5C000/README.md) **(new)** | `0400A3D008C5C000` | 4.0.0 | nxnative | See its note |
| [PRAGMATA](dm/games/0400C76024710000/README.md) | `0400C76024710000` | v196608 | Banana Native | See its note |
| [RAIDOU Remastered: The Mystery of the Soulless Army](dm/games/04003FB022F4E000/README.md) **(new)** | `04003FB022F4E000` | 1.11 | nxnative | Mac: opening verified |
| [Red Dead Redemption: Nintendo Switch 2 Edition](dm/games/040000B0196AA000/README.md) **(new)** | `040000B0196AA000` | v458752 | Banana Native | Mac; Android on Turnip: Qualcomm 819.2 flickers to black |
| [Resident Evil 4](dm/games/0400569027BF4000/README.md) | `0400569027BF4000` | v131072 | Banana Native | See its note |
| [Resident Evil 7 Biohazard Gold Edition](dm/games/0400101024F7A000/README.md) **(new)** | `0400101024F7A000` | v0 | nxnative | Mac: opening tested |
| [Resident Evil Village Gold Edition](dm/games/0400B78024F7E000/README.md) **(new)** | `0400B78024F7E000` | 1.1.0 | Banana Native | Provisional profile |
| [SnowRunner](dm/games/0400B3E026C64000/README.md) **(new)** | `0400B3E026C64000` | 1.45.1 | nxnative | Mac: opening verified |
| [Sonic Frontiers Definitive Edition](dm/games/0400921025B32000/README.md) | `0400921025B32000` | v65536 | Banana Native | See its note |
| [Sonic Racing: CrossWorlds Nintendo Switch 2 Edition](dm/games/04006E001823C001/README.md) **(new)** | `04006E001823C001` | 2.01 | nxnative | Mac: opening and E-Stadium verified |
| [Star Wars Outlaws](dm/games/0400FED0215A4000/README.md) **(new)** | `0400FED0215A4000` | 1.0.6 | Banana Native | Provisional profile |
| [Starsand Island](dm/games/0400C3F0272EE000/README.md) **(new)** | `0400C3F0272EE000` | 1.0.0.15234.219951 | nxnative | Mac: opening verified |
| [Stellar Blade Complete Edition](dm/games/0400341027E14000/README.md) **(new)** | `0400341027E14000` | 1.0.0 | Banana Native | Mac: development opening |
| [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](dm/games/040015100B514001/README.md) | `040015100B514001` | 1.2.1 | Banana Native | See its note |
| [Super Mario Galaxy 2 – Nintendo Switch 2 Edition](dm/games/0400FD8022DAA000/README.md) **(new)** | `0400FD8022DAA000` | 1.4.0 | Banana Native | Provisional profile |
| [Super Mario Odyssey - Nintendo Switch 2 Edition](dm/games/0400000000010000/README.md) **(new)** | `0400000000010000` | 1.4.1 | Banana Native | Android experimental |
| [Super Mario Party Jamboree - Nintendo Switch 2 Edition + Jamboree TV](dm/games/0400965017338001/README.md) **(new)** | `0400965017338001` | 2.3.0 | Banana Native | See its note |
| [Super Meat Boy 3D](dm/games/040062C02722A000/README.md) **(new)** | `040062C02722A000` | 1.5.3 | nxnative | Mac: Level 1 verified |
| [The Adventures of Elliot: The Millennium Tales](dm/games/0400B6302227E000/README.md) **(new)** | `0400B6302227E000` | v196608 | nxnative | Mac: opening verified |
| [The Duskbloods Network Test](dm/games/0400D1D02399A000/README.md) | `0400D1D02399A000` | v0 | Banana Native | Provisional profile |
| [The Elder Scrolls IV: Oblivion Remastered](dm/games/0400A71024D16000/README.md) **(new)** | `0400A71024D16000` | 0.1 | nxnative | Mac: opening verified |
| [The Elder Scrolls V: Skyrim Anniversary Edition](dm/games/04008C6024BB4000/README.md) **(new)** | `04008C6024BB4000` | 1.7.86.0 | nxnative | Mac: opening tested |
| [The Legend of Zelda: Breath of the Wild – Nintendo Switch 2 Edition](dm/games/04007EF00011E001/README.md) **(new)** | `04007EF00011E001` | 1.9.0 | nxnative | Mac: opening tested |
| [The Legend of Zelda: Tears of the Kingdom – Nintendo Switch 2 Edition](dm/games/0400F2C0115B6001/README.md) **(new)** | `0400F2C0115B6001` | 1.4.3 | Banana Native | Android bring-up |
| [The Witcher 3: Wild Hunt — Nintendo Switch 2 Edition](dm/games/040012F028BC2000/README.md) **(new)** | `040012F028BC2000` | 5.01 | nxnative | Mac |
| [Wo Long Fallen Dynasty Complete Edition](dm/games/04009360204A8000/README.md) **(new)** | `04009360204A8000` | 1.0.1 | nxnative | Mac: opening verified |
| [Xenoblade Chronicles 2 - Nintendo Switch 2 Edition](dm/games/0400E95004038001/README.md) **(new)** | `0400E95004038001` | v1114112 | Banana Native | See its note |
| [Xenoblade Chronicles 3 - Nintendo Switch 2 Edition](dm/games/040074F013262001/README.md) **(new)** | `040074F013262001` | v786432 3.0.0 | Banana Native | See its note |
| [Xenoblade Chronicles X: Definitive Edition, Switch 2 Edition](dm/games/0400453019AA8001/README.md) **(new)** | `0400453019AA8001` | 2.0.0 | Banana Native | Plays on Android |
| [Xenoblade Chronicles: Definitive Edition – Nintendo Switch 2 Edition](dm/games/0400FF500E34A001/README.md) **(new)** | `0400FF500E34A001` | 2.0.0 | nxnative | See its note |
| [Yakuza 0 Director's Cut](dm/games/0400BBB020FF0000/README.md) **(new)** | `0400BBB020FF0000` | 1.15 | nxnative | Mac: opening verified |
| [Yakuza Kiwami (Switch 2)](dm/games/0400F65024266000/README.md) **(new)** | `0400F65024266000` | 2.12 | nxnative | Mac: opening verified |

</details>

### Other builds and Switch 1 games

A dump of another game build is refused by the build check, with a message that says which build the app needs. The [games table](dm/games/README.md#games) lists every profile in this tree, including 126 of Switch 1 games, kept from upstream for Apple platforms.

## Tested phones

| Phone | Chip | Tested with |
|---|---|---|
| POCO F7 Ultra | Snapdragon 8 Elite (Adreno 830) | Qualcomm system driver, [Swap2-Turnip](https://github.com/mamcjr/Swap2-Turnip/releases/latest), or Turnip Gen8 from the app's driver download |
| RedMagic 11 Air | Snapdragon 8 Elite (Adreno 830) | Zelda: Ocarina of Time at 15-30 fps (0.1.8.5-beta, Qualcomm 891.14); [video of 0.2.1-beta](https://www.youtube.com/watch?v=g0TKvO3oTgk) |
| Redmi Note 13 Pro | Snapdragon 7s Gen 2 (Adreno 710) | Pokémon Pokopia at about 14 fps in 540p, with Turnip drivers |
| Redmi Note 12 Pro+ | Dimensity 1080 (Mali-G68) | PanVK drivers: Pokémon Pokopia's world at 12-13 fps; Zelda only to its list of saves, as Hyrule Field runs out of memory |

Mali phones are experimental: they need a PanVK driver, and Arm's own driver has shown black-and-white pictures and GPU faults in Zelda. Settings › **Readiness check** says what a phone lacks before a game starts (for example a driver without placed memory maps, which some Qualcomm drivers lack: Settings › GPU driver installs a Turnip).

### Reports from the community

What players told us on [Discord](https://discord.gg/XvfThEkx8S) and in the [issues](https://github.com/mamcjr/Swap2-Native/issues), all with Zelda: Ocarina of Time. These are their results, not our measurements, on the version named; most are older than 0.2.8-beta. Thank you to everyone who tests and sends logs.

| Phone | Chip | Version and driver | What they saw | From |
|---|---|---|---|---|
| RedMagic 9 Pro | Snapdragon 8 Gen 3 (Adreno 750) | December 4, version not given | **Plays**: 20-30 fps in parts of the map | Discord |
| POCO X7 Pro, 12 GB | Dimensity 8400-Ultra (Mali-G720) | 0.2.7-beta, PanVK faux123 v2.1.0-beta-13 | **Plays slowly**, in 480p with foliage, mesh geometry and occlusion off: 14-17 fps in Hyrule Field, 1-6 fps in Kakariko, about 43 °C; some objects missing. The system driver goes dark once in the game | Discord |
| POCO F5, 12 GB | Snapdragon 7+ Gen 2 (Adreno 725) | 0.2.x, Turnip | Gets into the game at a low frame rate, then Android closes it for lack of memory | [#5](https://github.com/mamcjr/Swap2-Native/issues/5) |
| RedMagic 10 Pro, 16 GB | Snapdragon 8 Elite (Adreno 830) | 0.2.7-beta | The shader preparation got stuck after hours, and an earlier try had flickering scenery. 0.2.8-beta adds the quick preparation; no report on it yet | Discord |
| Xiaomi 15T Pro, 12 GB | Dimensity 9400+ (Mali-G925) | 0.2.7-beta, system driver | Opening and menus; wrong colours in the game, then out of memory | [#10](https://github.com/mamcjr/Swap2-Native/issues/10) |
| POCO X8 Pro Max, 12 GB | Dimensity 9500s (Mali-G925) | 0.2.x, PanVK faux123 | Runs until the player takes control of Link, then closes | [#11](https://github.com/mamcjr/Swap2-Native/issues/11) |
| POCO X8 Pro, 12 GB | Dimensity 8500 (Mali-G720) | 0.2.1-beta, system driver | The menu is right; the save loads at 1 fps with a dark scene, then closes | [#17](https://github.com/mamcjr/Swap2-Native/issues/17) |
| Motorola Edge 60 Pro, 12 GB | Mali-G615 | December 27, PanVK | Starts, then closes after the first scene | Discord |

Tried it on your phone? Tell us the phone, the app version, the driver and the frame rate in the server's **#device-results** channel or in an issue.

## What you need

- Android 13 or newer on a 64-bit phone, best with a Snapdragon (Adreno) GPU and 12-16 GB of RAM. Mali GPUs are experimental ([Tested phones](#tested-phones)).
- Your own game, dumped from your own console: a dump folder (`base/`, `updates/<version>/`, `dlc/<title ID>/<n>/`) or a `.nup` file ([android/NUP.md](android/NUP.md)). No keys or firmware are needed or used.
- Free space for the preparation: the dump is read in place; a game's pack and shader library take hundreds of MB to a few GB, and Prepare needs a few GB more while it runs.

## Install

1. Download the APK from [Releases](https://github.com/mamcjr/Swap2-Native/releases) and install it.
2. Open **Swap2-Native** and allow **All files access** (the app reads your games from shared storage).
3. Optional: Settings › **GPU driver** to pick the system driver or install a Turnip, and Settings › **Readiness check**. On Adreno, the Turnip we recommend is **[Swap2-Turnip](https://github.com/mamcjr/Swap2-Turnip/releases/latest)**, our own build of Mesa's driver. It compiles shaders that fail on other Turnip builds and has faster subgroup shuffles. Download its zip and pick it under GPU driver.

## Prepare a game

New to the app? **Getting started** explains file selection and preparation. Open it from the empty library, Add game, or Settings → About. For a `.nup`, select the file itself; do not extract it. If Recent or Downloads cannot locate it, browse through Internal storage to its local folder. The app explains import failures and offers another selection without changing your dump.

Each game is prepared once: its code is rewritten for Android and its shaders are translated for Vulkan. The app does this on the phone ([android/LIBRARY.md](android/LIBRARY.md)):

1. Copy your dump (folder or `.nup`) into `/sdcard/Switch2/Games` on the phone, directly or in a folder of its own there. The app makes `Switch2/Games` once All files access is on. Base and update must be in one dump: a `.nup` of the base alone is not combined with a separate update `.nup`. An update `.nup` that holds the whole game works on its own. A `.nup` over 4 GB needs an exFAT memory card; FAT32 cuts it.
2. Open the app (or return to it): games in `Switch2/Games` appear on their own, and **Refresh** looks again. A dump kept elsewhere is added with **Add game**. The app recognizes the games by title ID, uses the built-in profile for each and fetches its cover. A dump of a version the app does not support is refused when it is added, with the reason (Refresh shows it again).
3. Tap **Play** on a game. The first time, it prepares the game first: code rewrite, shader split and translation. It runs in the background with a notification and can be paused; keep the phone charging and the app exempt from battery optimization. Nothing is uploaded. The time depends on the game's shaders: from minutes to many hours for the largest (Pokémon Pokopia has 131,000, Hyrule Warriors 102,000, Zelda 43,000).
   Some games (Zelda, Donkey Kong Bananza, Mario Kart World, Pokémon Pokopia and others) have a **quick preparation**: only the first scenes' shaders are made before playing, and the rest while you play, so an object may appear a moment late the first time. **Prepare every shader now** makes them all first.
4. When it is done, **Play** starts the game. The first start with a GPU driver first shows a screen that prepares the game's graphics for it, for at most 5 minutes; **Play now** skips it.

A phone that should not translate shaders can import them instead: the game's ⋯ › **Import shaders…** takes a zip made by **Export shaders…** on another phone, and Prepare then only rewrites the code ([android/SHADERS.md](android/SHADERS.md#shader-zips)).

### The Switch2 folder

| Folder | What |
|---|---|
| `Switch2/Games/` | your games: dump folders and `.nup` files |
| `Switch2/Work/<title ID>/` | a game's work folder: Prepare's working files, and a pack made on a computer (`android-pack`) |
| `Switch2/Mods/<title ID>/` | the game's exefs mods (IPS, IPS32, `.pchtxt`) |
| `Switch2/Shaders/` | shader zips from Export shaders… |
| `Switch2/profiles/<title ID>/` | a profile for a game the APK does not carry |

Prepared packs and saves stay in the app's own storage (`Android/data/com.swap2native/files/packs` and `saves`); a game's ⋯ menu backs saves up to `Switch2/save-backups/<title ID>/` and exports or imports them. Details: [android/README.md, The Switch2 folder](android/README.md#the-switch2-folder).

A pack can also be made on a computer with `scripts/pack_android.py` and copied to `Switch2/Work/<title ID>/android-pack` ([android/README.md, Pack a game](android/README.md#pack-a-game)).

## Features

- Game settings per game: resolution (phone 1080p, 720p or the game's own), frame rate cap, GPU driver, extra environment lines.
- **Upscaling:** one Upscaler choice for every game: Original (the game's own), AMD FidelityFX FSR 1, Snapdragon GSR 2 (SGSR 2) or AMD FidelityFX FSR 3.1, in place of the games' DLSS and of agl's upscaler network (Zelda, Mario Kart World, Donkey Kong Bananza), with an Upscaler level (Quality 1080p, Balanced 720p, Performance 540p) and a sharpness. **S2NSR**, a small network of our own on the Snapdragon NPU, is offered in Zelda, Donkey Kong Bananza and Star Fox on phones whose NPU is supported. Zelda can also draw its 3D scene at 720p to 360p.
- **Scene options:** in Zelda: Ocarina of Time, Grass and plants (high to none) and Fog, changed while playing, and Occlusion culling; in Donkey Kong Bananza, Shadows and distant detail; in Mario Tennis Fever, the resolution of nearby shadows. All but the first two apply from the next start.
- **Frame generation (LSFG):** Lossless Scaling's frame generation, with your own `Lossless.dll` (not included).
- **S2NFG:** Swap2 Neural Frame Generation, our own frame generation, for Zelda: Ocarina of Time for now. It builds the extra frame from the game's own depth and camera, so it needs no `Lossless.dll`, and shows it after the real one, so it adds no frame of delay. Turn on Frame generation and choose S2NFG under Generator, in the game's settings or in the in-game panel (Auto takes it when there is no `Lossless.dll`). On the POCO F7 Ultra, walking in Hyrule Field, the screen showed 58 to 59 different frames a second from about 29 of the game. It runs on the GPU alone: the small network for the Snapdragon NPU is not good enough yet and stays off.
- On-screen controls with a layout editor, gamepads, exefs mods, save backups, pause on return, and a performance overlay.

## Known issues

- The phone gets hot, and the frame rate drops when it throttles.
- Some Android skins freeze the app in the background, which stops a preparation: exempt it from battery optimization or keep it in front.
- A new app version can need a game's shaders made again; the app says so and offers Prepare.
- Mario Tennis Fever cannot be prepared on the phone in 0.2.6-beta to 0.2.8-beta: update to 0.2.8.1-beta.
- Per-game issues are in each game's note (linked in [Games](#games)).

## Building

See [android/README.md, Build the APK](android/README.md#build-the-apk). Release keys are never in this repository.

## Support the project

Swap2-Native is a free, independent project. If you enjoy it and would like to support its development, you can
sponsor me on GitHub, Ko-fi, Buy Me a Coffee or via **Pix**. Your support helps me dedicate time to fixing bugs, improving performance and compatibility, and
working on future releases. Sponsorship is entirely optional: it does not unlock features or guarantee specific fixes.
Bug reports, device tests, and contributions are also greatly appreciated.

Current goal: buy a **POCO X7 Pro ($455)**, a test device equipped with a MediaTek Dimensity SoC and Mali GPU to improve testing and optimize performance across all our ports (BOTWRecompAndroid, TOTKDroid, LASRecompAndroid, and Swap2-Native). The badge below shows total donations received across all platforms; I update it by hand.

[![POCO X7 Pro goal](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2Fmamcjr%2FBOTWRecompAndroid%2Fmain%2F.github%2Fdonation-goal.json&query=%24.raised&prefix=%24&color=2EA043&logo=xiaomi&logoColor=white&label=POCO%20X7%20Pro%20goal&suffix=%20%2F%20%24455)](https://github.com/mamcjr/BOTWRecompAndroid/blob/main/.github/donation-goal.json)

[![Sponsor on GitHub](https://img.shields.io/badge/Sponsor-on%20GitHub-EA4AAA?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/mamcjr)
[![Ko-fi](https://img.shields.io/badge/Ko--fi-mamcjr-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/mamcjr)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20Me%20a%20Coffee-mamcjr-FFDD00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/mamcjr)
[![Pix](https://img.shields.io/badge/Pix-Random%20Key-32BCAD?logo=pix&logoColor=white)](#support-the-project)

> **Pix (Brazil only — random key):** `6c326b56-6caf-4c3a-bcf7-1fa8ad2abd16`

## Credits and licence

- **[Banana Native](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative)** by moceure: the direct upstream. Swap2-Native is a fork of its v0.1.1 (commit `d154da1`): the Android host and launcher.
- **[nxnative](https://github.com/seedds/nxnative)** by seedds (MIT), and everything it credits [below](docs/nxnative.md#acknowledgements).
- Mario Kart World findings from [kartnative](https://github.com/pahorema/kartnative) (pahorema) and [switch2mac](https://github.com/azmasm/switch2mac) (azmasm); task and mesh shader lowering from [Eglantine](https://github.com/djihads80/eglantine) via switch2mac; frame generation ported from [Eden](https://git.eden-emu.dev/eden-emu/eden) and [lsfg-vk](https://github.com/PancakeTAS/lsfg-vk); Zelda: Ocarina of Time findings from [Lichii](https://github.com/zortos293/Lichii) (ideas only).
- **AMD FidelityFX FSR 1** (MIT), [dm/third_party/fidelityfx-fsr1](dm/third_party/fidelityfx-fsr1/README.md).
- Other third-party code and its licences: [dm/third_party](dm/third_party/README.md).

The Android app is **GPL-3.0-or-later** as a whole ([android/NOTICE.md](android/NOTICE.md)); each release is built from its tagged commit. nxnative's own files keep their MIT licence ([LICENSE](LICENSE)).

Nintendo Switch, The Legend of Zelda, Mario Kart, Donkey Kong and Pokémon are trademarks of their owners; this project is not affiliated with or endorsed by Nintendo. It contains no game code, keys or assets: you need your own legally dumped games.

Problems: open an [issue](https://github.com/mamcjr/Swap2-Native/issues/new/choose) with the form. Questions and phone reports: [Discussions](https://github.com/mamcjr/Swap2-Native/discussions).

## Upstream

Swap2-Native keeps nxnative's Apple-platform code and tools (iPhone, iPad and Mac builds, Switch 1 games). Their documentation, nxnative's own README, is in [docs/nxnative.md](docs/nxnative.md).
