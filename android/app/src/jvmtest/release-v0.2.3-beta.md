# Swap2-Native 0.2.3-beta

**S2NSR** (Swap2-Neural Super Resolution), a new upscaler that runs on the Snapdragon NPU, and DroidPlay Core's memory search fixes.

**Install over 0.2.2-beta.** Games, packs, mods and saves are kept, and the games are not prepared again. The shader libraries do not change. The APK is larger (about 116 MB): it carries Qualcomm's NPU runtime for S2NSR.

## New

- **S2NSR (NPU)** in Game settings › Graphics › Upscaler, for **Zelda: Ocarina of Time, Donkey Kong Bananza and Star Fox**. These games upscale with a neural network of their own that is slow on a phone's GPU. S2NSR runs a small network trained on that network's output on the Hexagon NPU instead, beside the GPU, at about 1 ms a frame, and the GPU only adds its result. The picture is close to the game's own upscaler at nearly the speed of FSR 1:
  - Zelda: Ocarina of Time, Hyrule Field: 21.7 fps, against 17.3 with the game's network and 22 with FSR 1.
  - Donkey Kong Bananza: about 45 fps, against about 27 with the game's network.
  - Star Fox: 30 fps, as with the game's network.

  The option appears only on **Snapdragon 8 Gen 2, 8 Gen 3, 8 Elite and 8 Elite Gen 5** and only for these three games. The Automatic diagnosis report says whether it is offered and why not. If the NPU cannot start, the game uses FSR 1.
- **The temporal upscaler in these games' slot** (SGSR 2): the scene's jitter and Donkey Kong Bananza's camera are used, and the history is kept when the dynamic resolution changes.
- From **DroidPlay Core**: an index of the memory ranges the game wrote, a page map for shaders that search raw memory, and float atomic adds summed within a subgroup first (a little less GPU time in Zelda).

## Tested

On a POCO F7 Ultra with Swap2-Turnip: S2NSR in Zelda: Ocarina of Time (Hyrule Field), Donkey Kong Bananza (the first level) and Star Fox (the opening), with the picture checked against the game's own upscaler; the option checked in the signed app.

## Known issues

- **Mario Kart World** and the other games that do not use that network have no S2NSR option.
- **Mario Kart World** can lose the GPU in a race when the GPU clock floor is forced to the highest clock with `DM_VK_GPU_FLOOR=100` in `env.txt`.
- **Yoshi and the Mysterious Book:** some scenes are still black.
- **A game that closes, or the shader update that does not finish:** run the **Automatic diagnosis** (Game settings › General) and send its report.

Everything else is as in [0.2.2-beta](https://github.com/mamcjr/Swap2-Native/releases/tag/v0.2.2-beta).

## Licenses

Qualcomm's NPU runtime (QNN, from the Qualcomm AI Engine Direct SDK 2.47) is proprietary and ships under the Qualcomm AI Stack License, whose text is in the APK (`assets/qnn/QNN-LICENSE.pdf`). It is loaded only by `libs2nsr.so` (MIT), in a process of its own; the rest of Swap2-Native never loads it. See `android/NOTICE.md` in the sources.

## Thanks

**moceure and the Banana Native contributors**, **the nxnative and peanuts-native authors**, **Peiikai** (TOTKRecompAndroid, BOTWRecomp), **StevenMXZ**, **enjoyerofslop / DroidPlay Core**, **Sergii "iOrange" Kudlai** (bcdec), **erickmendes22** and **EddizEge / AnkaNative**. Licenses and attribution are included in the sources.

