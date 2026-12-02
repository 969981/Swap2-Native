# Downloadable profiles and shader deltas

The launcher downloads each game's `game.tsv` and shader delta manifest (`vk_delta.tsv`) from the public repository's data-only `profiles` branch. If the download fails, it uses the copy the APK carries. So a game's delta, or a fix to its launcher keys, reaches phones without a new APK. A release no longer waits for every shader library: a game that ships without a delta gets one later. Pokopia and Fire Emblem shipped without one in 0.2.0.

## What is downloaded

All of it is data the app already reads at run time. None of it is code:

| File | What counts from it | When it counts |
|---|---|---|
| `games/<title ID>/<inputs>/game.tsv` | The launcher's keys: Game resolution, Scene resolution and its presets, Upscaler default, foliage levels and programs, Advanced graphics effects, frame hold, low-RAM keys, release date (`Profile.launcherKeys`) | Its build rows are the APK profile's |
| `games/<title ID>/<inputs>/vk_delta-<chain>.tsv` | The delta's `from` rows (Prepare's estimate), its `stamp` rows (restamp) and the whole manifest for the shader step (`vk_android_build.py`'s delta and its final check) | Its `version`, `game` and `inputs` rows are this APK's `DMSH_VK_CHAIN`, title ID and inputs digest |

`<inputs>` is the profile's shader inputs digest (`dmsh_chain.py --inputs`: the shader tables and the `nvn_*` / `shader_*` keys). An APK takes only the files of its own games, inputs and chain.

The APK's copy always stays in charge of these:
- the shader tables and keys, because they are library inputs: a change there makes other shaders, which needs an APK;
- the rewriter's inputs (`patches.py`, and `game.tsv` as the pack key reads it);
- everything Prepare writes into a pack.

A downloaded `game.tsv` changes only the launcher's keys.

## How it is checked

1. `manifest.tsv` lists every file with its SHA-256 and size. The app keeps a file only when both match. Only the two names above can be written, under `filesDir/profiles`.
2. The manifest is written last, so a fetch that stops part way leaves the previous complete copy.
3. A file that does not fit this APK is ignored, with a `[RED] profiles:` line in logcat, and the APK's copy counts. This covers other builds, another version or game, and other inputs.
4. The delta still guards itself on the phone: the shader step checks every entry's hash against it at the end, so a wrong delta only makes more shaders translate.

## When

- **The fetch.** The launcher runs it when it opens, at most once every 6 hours, on its own thread (`ProfileUpdate`). It never waits for the network and never asks.
- **The request.** It is an anonymous `GET` of fixed paths under `BuildConfig.NX_PROFILE_URL` (`https://raw.githubusercontent.com/mamcjr/Swap2-Native/profiles/` by default), over https only. Nothing about the user or the phone is sent.
- **The shader step.** It reads the profiles again when it starts. It then puts the delta that counts at `dm/games/<id>/vk_delta.tsv` in the unpacked tools (`ProfileFetch.useDelta`). The APK's file is kept beside it as `vk_delta.tsv.apk`, or `vk_delta.tsv.none` when the APK has none, so a withdrawn download brings the APK's back.
- **Turning it off.** `-PnxProfileUrl=` builds an APK that never downloads.

## Publishing

```sh
git worktree add ../swap2-profiles profiles          # once: a checkout of the data branch
python3 scripts/profiles_publish.py ../swap2-profiles   # every Switch 2 profile, or name title IDs
git -C ../swap2-profiles add -A && git -C ../swap2-profiles commit -m "Profiles: …" && git -C ../swap2-profiles push swap2 profiles
```

- The script writes each profile's `game.tsv` and, when it is of this tree's version, game and inputs, its delta. It runs `vk_android_delta.py`'s leak check, and refuses a `game.tsv` that holds a path.
- It then rewrites `manifest.tsv` over every file in the folder. Files of earlier inputs and chains stay, so older APKs keep theirs.
- What ends up public is hashes and our own keys. The translated libraries (`dmsh_vk.lib`) are derived from the game's shaders and never go there.
