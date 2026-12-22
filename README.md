# Swap2-Native

[![Discord](https://img.shields.io/badge/Discord-Mamcjr%20Ports-5865F2?logo=discord&logoColor=white)](https://discord.gg/XvfThEkx8S)

Play your own copies of Nintendo Switch 2 games natively on Android phones.

It is not an emulator: the game's own ARM64 code runs directly on the phone's CPU (rewritten only where Android's kernel requires it), a host answers the Switch 2's system calls and services, the game's NVN2 graphics commands are replayed on Vulkan, and its shaders are translated to SPIR-V, offline on a computer or on the phone itself. The app is `com.swap2native`; one APK runs every game.

Forked from Banana Native v0.1.1 by moceure, itself built on nxnative by seedds (MIT).

> [!CAUTION]
> Only download the app from this repository's [Releases](https://github.com/mamcjr/Swap2-Native/releases). Copies elsewhere are not made here.

> [!IMPORTANT]
> Experimental. Most of this code was written with AI coding assistants and tested by hand on two phones. Expect bugs, heat and slowdowns.

## Games

Status on the phone and the frame rates measured there, from each game's note (POCO F7 Ultra, Snapdragon 8 Elite; 891.14 is Qualcomm's driver the app offers, Turnip the Mesa driver from its driver download):

| Game | Title ID | Version | Frame rate on the POCO F7 Ultra | Status on Android |
|---|---|---|---|---|
| [The Legend of Zelda: Ocarina of Time](dm/games/0400486024DEC000/README.md) | `0400486024DEC000` | update v131072 | about 30 fps in Kokiri Forest (the 30 fps cap); 17-18 fps in its heaviest views (Qualcomm 891.14) | **In bring-up, gets into gameplay**: Link's house, Kokiri Forest, Hyrule Field. Open: heavy scenes limited by the GPU, memory pressure |
| [Donkey Kong Bananza](dm/games/040074A01BF12000/README.md) | `040074A01BF12000` | update v458752 | about 30 fps in the first level (measured on an Adreno 840 phone; not yet measured on the POCO) | **Plays** the first level |
| [Mario Kart World](dm/games/0400C3F00006E000/README.md) | `0400C3F00006E000` | 1.8.0 | 26-51 fps in Time Trials (Turnip Gen8 V39) | **Plays** races with Turnip; Qualcomm's 891.x drivers crash in it |
| [Pokémon Pokopia](dm/games/0400A3A01EE4C000/README.md) | `0400A3A01EE4C000` | updates v655360 (Ver. 2.0.1), v720896 (3.0.0) | 60 fps in the first area (891.14) | **Experimental**: the opening and the first area; a long pause while one shader compiles |
| [Hyrule Warriors: Age of Imprisonment](dm/games/04003F40232DE000/README.md) | `04003F40232DE000` | update v196608 | 60 fps in the opening, 30 fps in the first field (891.14) | **In bring-up**: the opening and the first field; battles not reached |
| [Splatoon Raiders](dm/games/0400380020056000/README.md) | `0400380020056000` | update v65536 | 60 fps in menus; 27-56 fps in the hub (Turnip Gen8 V39) | **In bring-up**: menus and the hub; use Turnip (the 3D scenes come out white on 891.14) |
| [Fire Emblem Fortune's Weave](dm/games/04007EF01F8AE000/README.md) | `04007EF01F8AE000` | v131072 | 30 fps, the game's own rate (891.14) | **In bring-up**: the opening's dialogue scenes; the opening movie is black |
| [Mario Tennis Fever](dm/games/0400D4201C6EA000/README.md) | `0400D4201C6EA000` | update v327680 (1.1.1) | 60 fps on the practice court (891.14) | **In bring-up**: the title and the practice court; matches not checked yet |
| [Star Fox](dm/games/0400E88025B1A000/README.md) | `0400E88025B1A000` | update v131072 | 60 fps at the title and menus, 30 fps in cutscenes (891.14) | **In bring-up**: up to the first mission; the picture is too bright |
| [Yoshi and the Mysterious Book](dm/games/0400245021D2C000/README.md) | `0400245021D2C000` | update v131072 (Ver. 1.0.2) | 52-60 fps at the title and the first chapter's opening (891.14 and Turnip) | **In bring-up**: the first chapter's opening; colours over-exposed |

A dump of another game build is refused by the build check, with a message that says which build the app needs. The [games table](dm/games/README.md#games) lists every profile in this tree, most of them nxnative's Switch 1 games for Apple platforms.

## Tested phones

| Phone | Chip | Tested with |
|---|---|---|
| POCO F7 Ultra | Snapdragon 8 Elite (Adreno 830) | Qualcomm system driver, [Swap2-Turnip](https://github.com/mamcjr/Swap2-Turnip/releases/latest), or Turnip Gen8 from the app's driver download |
| RedMagic 11 Air | Snapdragon 8 Elite (Adreno 830) | used to prepare Zelda: Ocarina of Time (2026-11-07); driver not recorded |

Other phones are untested. Settings › **Readiness check** says what a phone lacks before a game starts (for example a driver without placed memory maps, which some Qualcomm drivers lack: Settings › GPU driver installs a Turnip).

## What you need

- Android 13 or newer on a 64-bit phone with a Snapdragon (Adreno) GPU and 12-16 GB of RAM.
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
3. Tap **Play** on a game. The first time, it prepares the game first: code rewrite, shader split and translation. It runs in the background with a notification and can be paused; keep the phone charging and the app exempt from battery optimization. Nothing is uploaded. Zelda's 42,000 shaders take the longest.
4. When it is done, **Play** starts the game.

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
- **Upscaling:** one Upscaler choice for every game: Original (the game's own), AMD FidelityFX FSR 1, Snapdragon GSR 2 (SGSR 2) or AMD FidelityFX FSR 3.1, in place of the games' DLSS and of agl's upscaler network (Zelda, Mario Kart World, Donkey Kong Bananza), with an Upscaler level (Quality 1080p, Balanced 720p, Performance 540p) and a sharpness. Zelda can also draw its 3D scene at 720p to 360p.
- **Scene options:** Grass and plants (high to none) and Fog on or off in Zelda: Ocarina of Time, both changed while playing.
- **Frame generation (LSFG):** Lossless Scaling's frame generation, with your own `Lossless.dll` (not included).
- On-screen controls with a layout editor, gamepads, exefs mods, save backups, pause on return, and a performance overlay.

## Known issues

- The phone gets hot, and the frame rate drops when it throttles.
- Some Android skins freeze the app in the background, which stops a preparation: exempt it from battery optimization or keep it in front.
- A new app version can need a game's shaders made again; the app says so and offers Prepare.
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
