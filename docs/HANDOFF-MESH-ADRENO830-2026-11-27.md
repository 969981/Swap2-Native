# Hand-off: Ocarina of Time's mesh fallback on the Adreno 830 (2026-11-27)

This note picks up the work of the Swap2-Turnip session. The user deleted that session on 2026-11-27, and its transcript is gone, so it covers:
- what that session left uncommitted in this tree (the mesh diagnostics);
- where it was saved;
- where Ocarina of Time's frame rate stands on the POCO F7 Ultra (Adreno 830);
- how to go on testing.

The goal (the user, 2026-11-21) has not changed: **30 fps in Kokiri Forest and Hyrule Field with every mesh draw on.**

## The uncommitted diagnostics

They are all off by default, change nothing without their switch, and are still in the working tree today:

| Switch | Where | What it does |
|---|---|---|
| `DM_VK_MESH_TWICE=<k>` | `vka_mesh.inc`, `selftest/mesh_packcheck.comp` and its SPIR-V `vka_mesh_packcheck_spv.h` | Every k-th task/mesh fallback dispatch (unpacked, no guest writes) runs twice on the same inputs. The two runs start from different sentinels, and the words they write are compared. A mismatch is a `[RED] task/mesh twice:` line: a race between invocations, or a read of an output word before it is written. |
| `DM_VK_MESH_DUMP=<n>[,<n>…]`, `DM_VK_MESH_DUMP_DIR` | `vka_mesh.inc` | The frame's n-th emulated draws write what the fallback computed into `f<frame>_d<n>_<what>.bin`, with an `index.txt`. That covers the task payload, each batch's info block and mesh output, the mesh and task programs' guest input buffers (`in_*`, `tin_*`) and each stage's c0 (`c0`, `tc0`). It works in the game and in `nxreplay`, to compare two drivers word by word on one capture. |
| `DM_VK_BUF_WHOLE=1` | two hunks of `vka_draw.c` | Uniform and storage buffers are bound to the end of their placed segment instead of the guest's declared size. It is an A/B for shaders that read past the declared size. |

The rows of these four switches are in `docs/env_switches.tsv`, also uncommitted.

**A copy:** `output/wip/mesh-diag-2026-11-27/` (git-ignored, on D:) holds:
- `1-mesh-files.patch`: the three mesh files whole;
- `2-vka_draw-buf_whole.patch`: only the two `DM_VK_BUF_WHOLE` hunks of `vka_draw.c`. That file also carries other uncommitted work: EDS3, buffer textures and the depth/stencil pass;
- `3-env_switches-rows.tsv`;
- `BASE.txt`.

To bring them back onto a tree that lost them: `git apply --3way output/wip/mesh-diag-2026-11-27/1-mesh-files.patch` (and likewise the second patch), then add the rows to `docs/env_switches.tsv`.

**Rules for committing them:**
- They are diagnostics with a cost, and none is ever set by a profile.
- Commit them on their own, with `git add` on the three mesh files and `git add -p` for the two `vka_draw.c` hunks.
- Until then, release builds stash the three mesh files (`git stash push -- <the three files>`, then `git stash pop`), as the 0.2.0.3 test builds did. The two `vka_draw.c` hunks stay in those builds, off.

## What they found (scripts and logs in `D:\Projetos\Jogos\Android\turnip-swap2`)

The scripts are `scripts/phone-twice*.sh`, `phone-meshdump*.sh` and `phone-robust.sh`, plus the tools `tools/meshdump_cmp.py` and `tools/meshdump_inputs.py`. The method: capture Kokiri frame 4500 on 891.14 from the test save, replay it with `nxreplay` on 891.14 and on Swap2-Turnip, and pull the logs and dumps to `out/zelda/`.

- **`DM_VK_MESH_TWICE`** (`out/zelda/tw2_*.log`, `twice-*`):
  - The mesh programs are deterministic on both drivers: no `twice` line for a mesh stage.
  - The task payloads differ between runs on both drivers: `f75708d176bb6591` (83 workgroups, about 6,000-8,800 of 84,992 words) and `a5288d0a6c4971fd`. A task program that compacts its visible groups with atomics writes them in another order each run, so this is expected and not a bug.
  - So the fallback's own result is not where Turnip and 891.14 part.
- **`DM_VK_BUF_WHOLE`** (`out/zelda/rb_*.log`): on Swap2-Turnip the replayed frame differs from the live one just as much with it as without it (largest byte difference 236 over the whole frame in both). 891.14 with and without `DM_VK_ROBUST_DIAG` stays close (15-20). Reads past a buffer's declared size are not the cause of Turnip's wrong picture.
- **`DM_VK_MESH_DUMP`** (`out/zelda/dumplive`, earlier `meshdump*` runs): the comparison between drivers that led to the findings in the game's note, "Found on this game" and "Open", which list each one.

## Where the frame rate stands (POCO F7 Ultra, Adreno 830)

The full table is in [the game's note](../dm/games/0400486024DEC000/README.md#open), and the list of what was tried is in `turnip-swap2/README.md`, "Next version (to do)".

- **Hyrule Field:** 20.7-23.1 fps.
  - The GPU takes 32-37 ms a frame, plus 4-5 ms a frame of idle outside its work.
  - Swap2-Turnip, Turnip V39 and 891.14 are within about 1 ms of GPU of each other on one APK, so the driver is not the gap.
  - The grass level option (`DM_VK_FOLIAGE`) gives 25.1 fps without the grass.
- **Kokiri Forest:** about 22-23 fps on 891.14 and about 12 fps on either Turnip. Turnip is about twice as slow in every part of the profiled frame (passes 46-50 ms against 22.9; the mesh fallback compute 21 ms against 8.5).
- **Tried and dropped, all measured:**
  - ir3 register caps;
  - the wait-for-idle work;
  - isam for read-only storage buffers;
  - the autotuner's modes;
  - `DM_VK_TL_POLL`;
  - `DM_VK_MESH_FUSE_TASK`;
  - `DM_VK_MESH_HOIST`, whose code was deleted;
  - the cooperative pool search.
- **Measured:** the raw global memory pool search costs about 2.6 ms of GPU a frame.

## Leads for the next tests, in order

1. **The 4-5 ms a frame the GPU waits outside its work.** It is one wait a frame for the game's frame, the same on 891.14, so it is the game's and host's frame sync, not the driver (`DM_VK_SYNCLOG`, the parked GPU waits). Since the Banana scheduler port (2026-11-24) the parks are released differently, so measure this again first.
2. **The mesh fallback's own compute:** 7.2 ms with the grass. `3fa631a86435d3e8` takes 1.26 ms and `edeefae4c37b0257` 1.16 ms, one dispatch each. It is latency-bound: 48 registers, 4 waves, half of each 64-lane wave idle. The ideas left are a smaller, indexed output per group and fewer raw reads per invocation.
3. **A per-invocation cache of more than one pool entry** for the raw search, which cuts its misses without subgroup operations. Not tried.
4. **Kokiri on Turnip:**
   - The costliest draws are vertex shader `b1f06157308e3b22` with pixel shaders `560bba8ac990993d` / `5684f5e658eda176`: 16 draws, 18.4 ms on Turnip, next to nothing on 891.14.
   - The mesh programs' subgroup shuffles: the workgroup-memory rewrite made Turnip's mesh compute 2.7 times faster but broke the picture on 891.14, cause open.
5. **The two optional things in the 0.2.0.3 test build:**
   - EDS3 is on with Turnip: count the pipelines and frame-path misses with and without `DM_VK_EDS3=0`.
   - KGSL's clock floor beat (peanuts `abe679e3`, `docs/ANALISE-PORTS-2026-11-27.md` item 4) is not ported yet. It took Adreno 7xx clocks from 401 to 680 MHz.

## First tests of this round (2026-11-27, Castle Town)

The user reported that on Turnip the plants on Castle Town's first balconies flicker. The setup:
- **Scripts:** `turnip-swap2/scripts/phone-burgo.sh`, `phone-burgo-ab.sh` and `phone-burgo-ab2.sh`.
- **Save:** a copy of the user's own save, `s2bench/0400486024DEC000-user1127`. Link stands at the market entrance looking up the street.
- **Pack:** a copy of the signed app's pack, in `Switch2/Work/0400486024DEC000/test-pack`, because the test app had none.
- **Results:** in `turnip-swap2/out/zelda/burgo*-1127-*`.

**Flicker**, measured with `tools/flicker.py` on 8-10 s recordings of the still scene (the mean share of pixels that flicker per frame triple):

| Run | Flicker | Where |
|---|---|---|
| Swap2-Turnip | 0.169-0.175 % (8,800-10,500 pixels flicker at least twice) | the balcony flowers and plants, both sides of the street (`burgo-1127-1358/tu/flick-heat.png`) |
| Swap2-Turnip, `DM_VK_MESH_DRAWS=0` live in the same run | 0.0068 % | — |
| 891.14 | 0.0059 % | — |

So these plants are drawn by the emulated task/mesh path, and only Turnip flickers there. This is the same bug as Kokiri's fern shadows: not sync (`DM_VK_MESH_BARRIERS=0` was tried), and the mesh dispatches are deterministic (`DM_VK_MESH_TWICE`). The task payloads differ run to run on both drivers, which puts the compacted groups, and so the primitives, in another order.

**Next step:** capture a Castle Town frame (`DM_NVN_CAPTURE`) and replay it on both drivers with `DM_NVN_CAPTURE_IMAGES=1` to find the first pass that differs. The `phone-meshdump*` scripts did the same for Kokiri frame 4500. Then dump that pass's emulated draws (`DM_VK_MESH_DUMP`) and compare them with `meshdump_cmp.py` / `meshdump_inputs.py`.

A lead to check there: whether the plants' pass depends on primitive order, as an equal-depth test or blending would. Turnip's atomics may reorder the compacted groups far more often than 891.14's, even though both vary.

**The capture (2026-11-27 15:30-15:59, `phone-burgo-cap.sh`, results in `turnip-swap2/out/zelda/burgocap-1127-1529/`):**
- **The capture:** one Castle Town frame, captured live on 891.14: frame 4608, 7.3 GB at `Switch2/Work/0400486024DEC000/captures/burgo.nvncap`, still on the phone.
- **The replayer:** `nxreplay` built from this tree into `turnip-swap2/replay-build-1127`. It replayed the frame in separate processes, twice on each driver, with every GPU-written colour image dumped (`--dump-gpu`).
- **891.14 against the live frame:** 11-216 pixels differ.
- **Swap2-Turnip against the live frame:** about 330,000 pixels differ.
- **Run to run** (`turnip-swap2/tools/dumpcmp.py`, new; masks and side-by-sides in `cmp/`): 891.14's two replays match in every one of the 231 images. Turnip's two replays differ in 15 of them:
  - the scene and its upscaled targets;
  - a 976x549 RGBA8 target (`g126007`, normal-like colours) and others at 976x549 and 488x274, among them three R8 ones (`g125997`-`g125999`).
- **What differs in `g126007`:** whole plant clumps on the balconies, present in one replay and absent in the other (`cmp/g126007_976x549_f37_b12.png`, `cmp/side_g126007_976x549_f37.png`). Since the mesh programs' result is deterministic, the set of mesh groups the task stage hands on probably varies on Turnip: plants dropped by the task stage's culling or compaction. One of this frame's task programs is `a5288d0a6c4971fd`, whose payload `DM_VK_MESH_TWICE` already found varying.
- **Next:** replay with `DM_VK_MESH_DUMP` over a sample of the frame's emulated draws (`1,2,3,5,8,12,16,20,25,30,40,50,60`), twice on Turnip and once on 891.14. Then compare each draw's info block, word 18 being the generated groups (`meshdump_cmp.py`). If the counts differ between Turnip runs, it is the task stage. Then look in its translated module for what Turnip schedules differently: shared memory without a barrier, a subgroup-size assumption (64-lane subgroups in this library), or an atomic compaction. This step was cut when the phone left USB at 15:59.

**The live dump (2026-11-27 16:27-16:45):** the replay of `burgo.nvncap` with `DM_VK_MESH_DUMP` needs more memory than the POCO has free. One such replay drove the phone into swap, a black screen and a restart of Android's UI; two more were stopped by a MemAvailable watchdog at 1.1 GB and 0.78 GB. So the dump was taken in the game instead (`phone-md-live.sh`):
- **Method:** the switch was on for about 1 s while Link stood still in Castle Town, which dumped 3 frames on Swap2-Turnip and 5 on 891.14. The results are in `turnip-swap2/out/zelda/burgomd-1127-1627/`.
- **Draw numbers shift from frame to frame**, so draws were matched by their programs and indirect-count address (from `index.txt`).
- **Result:** the foliage mesh program `d98076e4148db34f` (family F25a000, task-less, its group count read indirectly from a buffer the game's own compute writes) had 250 groups in one Turnip frame and 228 two frames later. On 891.14 the same draw had 246 in each of three frames. The other matched draws stayed constant on both drivers.

So the count the game's culling compute writes varies frame to frame on Turnip, and plants vanish with it. The suspect is now that compute dispatch, the one that writes the indirect buffer at `0x438e97b000` in that run, rather than the task stage.

**Next:**
1. Name the dispatch that writes the indirect buffer: `DM_VK_DISPATCH_LOG`, the indirect address, and the program key.
2. Read its translated module for a subgroup-size assumption: this library is built for 64-lane subgroups, so check whether Turnip runs it at that size or at wave128, and whether `DM_VK_SUBGROUP_PIN` applies to it. Also look for shared-memory atomics and a missing barrier.
3. Run it twice with the same inputs to confirm. `DM_VK_MESH_TWICE` covers only the fallback's own dispatches, so this needs a twice-run for game dispatches.

**Offline, the same evening (the phone was away), what the culling compute could be:**
- **Not the subgroup size.** Turnip reports 64-64 lanes, as 891.14 does and as the library assumes.
- **Not the atomics' scope.** The foliage computes of `FoliageShader.sharcb` were extracted from the v-706d library into `D:\Games\ZORCT ROM\0400486024DEC000-work\v706d\spv-foliage`. There are 31 with shared memory, workgroups of 64, 96 or 128, ballots and shuffles. Their global `AtomicIAdd` / `AtomicMax` are Device scope on storage buffers.
- **No barrier was dropped by the translator.** The translator's notes for four of them, from a re-translation in WSL (`v706d/xlate-foliage.sh`), have no "Invalid barrier mode"; the base modules simply have no `OpControlBarrier`.
- **The lead: Turnip runs these computes in their `MOD_SHUFFLE_LDS` form.** `DM_VK_SHUFFLE_LDS` defaults to 1 there (`vka_shader.c` shuffle_plan; the game log says `compute subgroup shuffles: through workgroup memory`), while 891.14 uses the shuffle instruction. That rewrite (`vk_android_spv.py` shuffle_lds) is the one that broke Kokiri's picture on 891.14 when it was tried there (cause open, the game note's "Open").
- **Where it is used here.** In `09557e3eda60648e`'s LDS module, a warp-aggregated atomic broadcasts its base this way: all lanes store their value to their slot of a row, then a subgroup-scope `OpControlBarrier`, then they read the slot of `lane & mask`. That code sits in the culling's conditional paths. A subgroup-scope control barrier in non-uniform control flow is undefined in SPIR-V, and a lane that is inactive there never stores, so a read of its slot gets a stale value. The value is the one that becomes the indirect group count.
- **The phone test is ready:** `turnip-swap2/scripts/phone-burgo-lds.sh`. It runs Turnip as it is, Turnip with `DM_VK_SHUFFLE_LDS=0`, and 891.14 with `DM_VK_SHUFFLE_LDS=1`, recording each for `flicker.py`. If the flicker leaves Turnip with 0 and comes to 891.14 with 1, the rewrite is the cause. Then fix it at its root, in the rewrite: keep the exchange's store, barrier and read in uniform control flow only, or keep the native shuffle for exchanges inside non-uniform flow. The mesh fallback's speed on Turnip depends on the LDS form, so measure it again too.

**Confirmed (2026-11-27 18:42-19:00, `phone-burgo-lds.sh`, `turnip-swap2/out/zelda/burgolds-1127-1841/`):**

| Run | Flicker |
|---|---|
| Swap2-Turnip as it is (`MOD_SHUFFLE_LDS`) | 0.16 % |
| Swap2-Turnip, `DM_VK_SHUFFLE_LDS=0` (the shuffle instruction) | 0.0018 % |
| 891.14, `DM_VK_SHUFFLE_LDS=1` | the GPU stopped responding: "a frame did not finish in time", and the game closed |

So the Castle Town plants flicker comes from the compute shuffles rewritten through workgroup memory. Qualcomm's driver hangs on the same modules, as an undefined subgroup-scope control barrier in non-uniform control flow may.

The fix belongs in `vk_android_spv.py` shuffle_lds, a chain change that rebuilds every library. One option is to rewrite only the shuffles in uniform control flow, keeping the instruction elsewhere. Another is to make the exchange legal in divergent flow: a subgroup-scope `OpMemoryBarrier` instead of the control barrier, provided the reads stay those of active lanes.

A stopgap without a chain change would be `DM_VK_SHUFFLE_LDS=0` on Turnip, by default or in Ocarina's profile. It costs the speed the rewrite was made for (agl's upscaler networks on Donkey Kong Bananza: 10.7 against 2.0 ms a dispatch on the Adreno 840); Ocarina's cost on Turnip is not measured yet.

**The fix (2026-11-27 evening, uncommitted):**
- **The code:** `vk_android_spv.py` `subgroup_uniform_shuffles` and `shuffle_lds` exchange only the shuffles in subgroup-uniform control flow. The reference entry is [Compute shuffles through workgroup memory where some lanes are not there](reference/shaders.md#compute-shuffles-through-workgroup-memory-where-some-lanes-are-not-there).
- **The chain:** DMSH_VK_CHAIN goes from `706d0c7262fa` to `b103fbe53956` (`dmsh_chain_vk.h` regenerated).
- **The tests:** `dm/gfx/tests/test_vk_shuffle_lds.py` was updated and extended, and passes in WSL.
- **Ocarina's library:** rebuilding in WSL (`output/build/zelda-vklib-lds.sh` into `/home/junio/zelda-vklib-lds`, about 85 min).
- **Next:**
  1. Copy the library to the test pack as `shaders/v-b103fbe53956/dmsh_vk.lib`.
  2. Build a test APK of this tree and run `phone-burgo-lds.sh`: Turnip should now give about 0.002 % with no switch.
  3. Measure Turnip's frame rate in Kokiri and Hyrule Field against the old library: fewer exchanges, so possibly slower.
  4. Rebuild every other game's library and their `vk_delta.tsv` manifests before a release.

**Frame rate in Castle Town:** Swap2-Turnip 12.9-13.6 fps, 891.14 13.6 fps. Both are about the same, so the street is not driver-bound; memory was tight (images 1.6 GB, placed pools 1.8 GB, MemAvailable under 1 GB in the hot runs). The CPU reached 86-89 °C in back-to-back runs, so the rounds need a cool-down. `android_bench.py` wrote no fps columns: `frames.tsv` had only its header line, so read the `[vk] fps:` lines instead (open).

**Turnip's boot hold:** 90 s on the first launch after the new APK (2,156-2,788 pipelines made, 131-164 in the cache), then 8 s once its pipeline cache was warm (3,254 made in 8 s). `MESA_SHADER_CACHE_DIR` (Mesa's own disk cache, in the test app's cache folder) left 3.5 KB there and changed nothing.

## How to measure

- **The tool:** `dm/tools/android_bench.py`, with the test app (`com.swap2native.test`) only, never the user's `com.swap2native`. Use one APK for A B A B with the phone cool, and a 60 s window with the variant `DM_VK_MESH_DRAWS=1`.
- **The saves:** copies on the phone in `/data/local/tmp/s2bench/` (`0400486024DEC000-*`: `user1117` and `user1123` for Hyrule Field, plus `hf`, `test1121` and others). The Kokiri captures above used the test app's own save. The phone scripts pick a save through the test app's `folder_save_` preference and put the old one back after.
- **Phone rules:**
  - Log every use in `D:\Projetos\Jogos\Android\POCO-FILA.md`.
  - The user comes first: wait if a game is open.
  - With adb, use `MSYS_NO_PATHCONV=1` for `/sdcard/…` and `/data/…` paths, because Git Bash rewrites them otherwise.
- **The numbers:** they go into the game note's table, before and after each change.
