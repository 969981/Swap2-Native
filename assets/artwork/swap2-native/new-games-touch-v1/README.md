# New-game touch layouts v1

Five approved visual layouts for the additional Android games listed in the public 0.2.0 release and the repository README. **Updated 2026-11-25: transparent runtime artwork is generated and measured; integration by Claude is pending.** The layout previews are concepts, not screenshots of working controls. No application code, installed APK, input handling or existing user layouts changed.

| Profile | Title ID | Preview | Visual direction |
| --- | --- | --- | --- |
| Splatoon Raiders | `0400380020056000` | [Preview](splatoon-raiders-layout-v1.png) | Smoky rubber, lime/violet ink accents; larger right-stick starting size |
| Star Fox | `0400E88025B1A000` | [Preview](star-fox-layout-v1.png) | Gunmetal, ice blue, amber; cockpit-style calibration rings |
| Fire Emblem Fortune's Weave | `04007EF01F8AE000` | [Preview](fire-emblem-fortunes-weave-layout-v1.png) | Midnight navy, antique gold, woven trim; larger D-pad starting size |
| Mario Tennis Fever | `0400D4201C6EA000` | [Preview](mario-tennis-fever-layout-v1.png) | Court green, tennis yellow, red/blue trim; emphasized A/B |
| Yoshi and the Mysterious Book | `0400245021D2C000` | [Preview](yoshi-mysterious-book-layout-v1.png) | Paper, pistachio, ivory and coral; emphasized A |

## Files and scope

- Five PNG previews: complete opaque presentation images, with dark center backgrounds. They are **not transparent button sprites or runtime atlases**. Do not draw a preview over gameplay or extract rectangles while assuming its background is transparent.
- `layouts-v1.json`: machine-readable starting coordinates, reference dimensions, title IDs, theme colors and the existing controller ABI masks. Each profile includes the complete controller, plus an app settings control. Preview artwork is approximate; the JSON is an implementation starting point, not measured sprite bounds.
- `prompts.json`: full prompts used with built-in image generation, one separate generation per game.
- `runtime/`: five transparent **1254 × 1254 RGBA PNG atlases**, with 25 sprites each (125 total). Each has a measured `*-sprites-v1.json` manifest and a `*-rects-java.txt` array in the existing renderer's sprite order. Use these atlases, not the opaque previews, in the APK.
- [`runtime/integration-index.json`](runtime/integration-index.json): explicit title-to-skin bindings, suggested Android drawable names, manifest paths, measured cap ratios and initial pressed-state parameters.
- [`runtime/validation.json`](runtime/validation.json): dimensions, alpha measurements, non-overlapping source rectangles, stick-hole checks and SHA-256 checksums. These are asset checks; device rendering/input validation remains to be done.
- `runtime/generation-prompts.json`: runtime artwork generation/edit instructions and provenance.

## Runtime artwork ready for integration

| Profile | Transparent atlas | Measured rectangles |
| --- | --- | --- |
| Splatoon Raiders | [PNG](runtime/splatoon-raiders-atlas-v1.png) | [JSON](runtime/splatoon-raiders-sprites-v1.json) |
| Star Fox | [PNG](runtime/star-fox-atlas-v1.png) | [JSON](runtime/star-fox-sprites-v1.json) |
| Fire Emblem Fortune's Weave | [PNG](runtime/fire-emblem-fortunes-weave-atlas-v1.png) | [JSON](runtime/fire-emblem-fortunes-weave-sprites-v1.json) |
| Mario Tennis Fever | [PNG](runtime/mario-tennis-fever-atlas-v1.png) | [JSON](runtime/mario-tennis-fever-sprites-v1.json) |
| Yoshi and the Mysterious Book | [PNG](runtime/yoshi-mysterious-book-atlas-v1.png) | [JSON](runtime/yoshi-mysterious-book-sprites-v1.json) |

The atlas order matches `TouchProfile.SPRITE_IDS`: `x, y, a, b, plus, minus, l, zl, r, zr, l3, r3, up, down, left, right, capture, home, c, visibility, left_stick_base, left_stick_cap, right_stick_base, right_stick_cap, settings`. All pieces have been visually checked for the correct symbol/order. Both stick bases are empty rings; caps are independent discs. D-pad directions are four individual pieces.

Source rectangles are measured, not uniform cells: generated wide shoulder buttons and larger stick rings do not fit an assumed 5 × 5 slicing grid. Manifests use Android's exclusive right/bottom rectangle convention, with 3 px padding around connected silhouettes measured at alpha > 32. Padding does not alter the source pixels. Read each atlas's own manifest; their rectangles differ.

### Alpha and pressed-state handling

The PNGs have genuine alpha channels and transparent exteriors. Generated almost-transparent residue can contain bright RGB values with alpha 1–3; a viewer that ignores alpha can display misleading colored specks. Preserve alpha, and use Android's normal premultiplied `ARGB_8888` bitmap decoding and the existing `Canvas.drawBitmap` path. Do not reinterpret the PNG as opaque RGB, flatten onto black/white, or set `inPremultiplied=false`. No color-key removal is needed. Check the actual decoded result over both light and dark gameplay; do not use an RGB-only thumbnail to judge transparency.

Only normal-state artwork is supplied. **Pressed feedback uses the existing `Skin.pressed`, `pressedAlpha` and `TouchControls.drawSprite` SRC_IN tint over the same source alpha**. This avoids a second, slightly misaligned generated atlas. The integration index supplies theme-based starting colors and opacity 0.24; verify visibility on the phone, especially Yoshi's ivory faces. Preserve the user's global opacity and scale controls.

## Input coverage

The Nintendo arrangement stays X above, Y left, A right, B below. Every proposal includes both sticks, L3/R3, L/R, ZL/ZR, four D-pad directions, Plus and Minus. Settings opens the application panel and sends no guest button. Do not invent host bits for Home, Capture or C, and do not duplicate controls to simulate an unverified action.

The button-to-guest ABI follows `TouchProfile.spriteIdFor`: A=1, B=2, X=4, Y=8, L3=16, R3=32, L=64, R=128, ZL=256, ZR=512, Plus=1024, Minus=2048; D-pad left/up/right/down=4096/8192/16384/32768. Stick 0 is left, stick 1 right. These are controller inputs, **not verified in-game action names**.

The game notes do not establish a complete action map for these five Android builds. Keep letters visible until each game's Controls screen/tutorial is checked. Yoshi's upstream note records left-stick movement and A jumping; this alone does not validate every Android action. Do not infer Splatoon fire/ink actions, Star Fox flight maneuvers, Fire Emblem commands or tennis shot types from the franchise's older games. Motion, mouse or other special input needs a separate verification; this design does not implement gyro or touch-to-aim.

## Integration guidance for Claude

1. Copy each `runtime/*-atlas-v1.png` to `android/app/src/main/res/drawable-nodpi/<suggested_drawable>.png`, using `runtime/integration-index.json`. PNG is already a supported format; retain it losslessly and preserve alpha. Do not put only the full layout preview in resources. Decode once per active skin, not once per frame, and confirm its actual dimensions equal 1254 × 1254. Five resident ARGB atlases would use about 30 MiB; retain only what the current renderer needs and release replaced bitmaps safely.
2. In `TouchProfile.java`, add the five profile constants/title IDs, the measured rectangle arrays and immutable `Skin` definitions. Extend `resolve`, `choices` and `skin` for each explicit profile and Auto selection, retaining Classic fallback. In `TouchControls.java`, extend the existing atlas resource selection/loader (currently selecting standard vs Zelda40 artwork) for all five skin IDs. Merely adding rectangles or copying PNGs is insufficient: without this resource mapping, a game can show the wrong atlas or text fallback. Add localized profile labels where the settings selector displays them. Do not change DK, Mario Kart, Zelda or generic behavior.
3. Preserve established saved layouts. Give new skins a distinct layout namespace; offer Reset to adopt new defaults rather than overwriting a user's positions.
4. Use JSON coordinates relative to the safe landscape viewport. Anchor left and right clusters independently and keep the center unobstructed. Do not stretch controls when the aspect ratio changes. Keep at least 48 dp hit targets and enlarge the hit target independently of decorative art; clamp whole hit bounds inside cutout-safe areas without overlapping neighboring controls.
5. Treat title text, background motifs, presentation borders and the Swap2 wordmark in the previews as presentation only. They must not become a frame, center watermark or persistent game overlay. The runtime should show only functional controls and small app access affordances.
6. Support opacity/scale and the layout editor. Keep controller-connected hide behavior, app-panel input suspension and touch cancellation. No macros, timers, automatic firing, inferred game state or gameplay remapping is introduced by this design.
7. Build the new `StandardItem` arrays from `layouts-v1.json`, converting normalized centers with its 2000 × 1000 reference canvas and preserving left/right anchors. Map `face_a/b/x/y` to sprites `a/b/x/y`, `shoulder_left/right` to `l/r`, `trigger_left/right` to `zl/zr`, `left_click/right_click` to `l3/r3`, `move/camera` to the corresponding stick bases. App settings has no guest input. D-pad draw order is up/right/down/left; obtain those sprites by ID, not by assuming their atlas indices are contiguous in that order. Keep texture aspect ratios when drawing the rectangular directional pieces. Use separate base/cap sprites with the measured ratio in the integration index and starting travel 0.20 of the base half extent; confirm thumb travel visually in the editor.
8. Capture, Home and C artwork is supplied for parity with the existing 25-sprite skin contract but is not enabled by these game layouts. Do not send invented guest masks or expose nonfunctional controls. The visibility sprite is used by the app's existing show/hide affordance; settings opens the app panel. Decorative center motifs, titles and perimeter borders remain excluded.

## Verification before shipping

- Confirm all 16 digital inputs, both stick axes and app settings. Test held/released states, dragging outside a control, app backgrounding, simultaneous movement/camera/buttons and cancellation without stuck input.
- Check Nintendo ABXY positions, readable labels, circular proportions, selected/pressed contrast and no collisions at minimum/default/maximum scale.
- Check 16:9, 20:9 and the connected phone, including both cutout orientations, large font settings and reduced opacity. Reposition as needed; generated artwork is not a geometry test.
- Validate action names separately in each game's own tutorial/settings before replacing letter labels with icons. Record the game build and verified mappings with its profile.
- Confirm existing custom layouts and the Classic fallback remain available. No gameplay validation has been performed for these proposals.
