# Overcooked! 2 - Nintendo Switch 2 Edition (`04006FD0080B2001`)

Version 1.0.19, SDK 20.5.14 (Ounce). Unity IL2CPP, FMOD.

The NX contains a standalone program 1 update at version 0. Program 0 is Overcooked! 2 version 1.0.15 (v983040). Use `--program 1` with the Android packer to select the Edition. Its own RomFS contains Unity bundles under `Data/`. The archive also has six add-ons.

## Android bring-up (open)

The Android host compiled and the code packer rewrote `main` and `sdk`. On an AYN Thor (Android 13), both the system driver and Turnip rendered the L+R title prompt with on-demand shaders. Gameplay remains unverified.

The full split scanned the original RomFS first, then program 1 and the add-ons. Of 133,197 unique keys, 117,850 first appeared in program 1 (the `/0/Data/` prefix comes from its update version). The split completed without unreadable files. Checking the control sections gives 110,221 NVN2 keys, matching the [upstream port](https://github.com/seedds/nxnative/commit/d217d469352e12c59b225ea08be421c1c8811bd5). The other 22,976 keys belong to the original Switch architecture.

## Found on this game

- [Unity 6000.0 FMOD Switch 2 OutputStream spawns two mixer threads](../../../docs/reference/audio.md#unity-60000-fmod-switch-2-outputstream-spawns-two-mixer-threads) (`OutputAudioStream::init` at `main+0x234502c` in 1.0.19, matched offline upstream; the engine-wide rule applies here).
- [Loose Unity assets skipped before the second pass](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/src/commit/01177aef25de94c0a6c76e6c1905391097a11fa1/docs/reference/shaders.md#loose-unity-assets-skipped-before-the-second-pass) (resolved).
