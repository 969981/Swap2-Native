# Asterwake 1.0.13 ports (2026-12-10, unattended)

The user asked (2026-12-10 20:50, in Portuguese): port everything Asterwake 1.0.13 did for Ocarina of Time's memory and GPU time, without waiting for
them; work that needs no phone first (the POCO is plugged in later); a scheduled task at 02:00 continues if this session stops.

Asterwake (https://github.com/Link-248/asterwake, tag v1.0.13, commit 3fe9a61002d0) is a **GPL-3.0** Banana Native fork tested on the AYN Thor
(Adreno 740). Port **ideas only**: read its code and commit messages through `gh api`, write our own code, never copy code. The two commits that
matter: `925483db` (memory, mesh prediction, half broadcast) and `63fab13a` (Texture detail, one RAM saver, lazy Turnip pipeline cache);
`gh api "repos/Link-248/asterwake/compare/v1.0.12...v1.0.13"` lists the files.

Rules: AGENTS.md and the user's memory. Uncommitted work stays uncommitted (the user commits or asks). No `git stash`. Phone tests only on
`com.swap2native.test`, through `D:\Projetos\Jogos\Android\POCO-FILA.md` (adb `-s <the POCO's serial>`), never on the user's saves (copies). Check free
space on D: before a build (the WSL vhdx fills it: memory d-drive-full-wsl).

## Heartbeat

The session working on this writes the time here at each step. A scheduled run that finds a heartbeat less than 40 minutes old exits: the
session is still working.

- heartbeat: stopped 2026-12-10 23:13 at the user's request; no scheduled run

## Items, in order

| # | Item | Their measure (Thor) | State |
|---|---|---|---|
| 1 | Half-subgroup broadcast: in a 64-lane library, a shuffle of lane `(lane & ~31) \| k` becomes two `OpGroupNonUniformBroadcast` (k, 32+k) and an `OpSelect` on `(lane & ~31) != 0`. Their `vka_spv_bcast.c`, `DM_VK_HALF_BCAST`, default on Turnip at 64 lanes. Ours: mesh/task modules (mesh-as-compute) never take `DMSH_VK_MOD_SHUFFLE_LDS` | -1.7 ms GPU a frame in Zelda (1,344 shuffles in 42 grass task/mesh modules) | done before them: Swap2 has it since 4858e7c0 (`vka_spv_shuffle_halves`, `DM_VK_SHUFFLE_HALVES`, default on Turnip; Kokiri mesh fallback 51.8 -> 20.0 ms) |
| 2 | Lazy pipeline cache: a private pNext on `VkPipelineCacheCreateInfo` promising the initial data stays mapped; Mesa's `vk_pipeline_cache` keeps raw entries pointing into it and deserializes on lookup (their `pcache-ref.patch`, 102 lines). Host: mmap the cache file instead of reading it | 593 MB cache: 685 MiB malloc, 252 MiB never used | code done 2026-12-10: turnip-swap2/patches/0007 (built: turnip-swap2/out/pcache/Swap2-Turnip-2648b2059f-p8.zip), host `DM_VK_PCACHE_MAP` in vka_pso.c pc_open (NDK syntax check ok), docs (memory.md entry, env_switches.tsv, Zelda note, turnip README). Phone test pending |
| 3 | Shader modules given back once their pipeline parts are built, also with graphics pipeline libraries (parts keyed on a hash of the module's SPIR-V: their `vka_modmap.h`). Ours: `DM_VK_MOD_IDLE_S` (30 s idle) trim in `vka_shader.c` | host malloc 1.9 -> 1.0 GiB, swap 1.1-1.6 -> 0.15 GB | mostly here already: our idle trim (47c7bb24, 59939f01) gives back modules 30 s after their last pipeline, with per-shader pins, and our pipeline library parts are keyed by module identity (vka_pso.c pstate.mid). Theirs compared against a build that kept every module. Possible follow-up: a shorter `DM_VK_MOD_IDLE_S`; measure held modules on the phone first |
| 4 | Image blocks drained: blocks with free space emptied by evicting or moving their images (`DM_VK_IMG_DRAIN_MB`, `DM_VK_IMG_MOVE_MB`). Ours has the 32 MiB blocks and the fullest-first fit already (`vka_imgmem.c`) | an area's blocks freed once it is left | todo |
| 5 | One mesh emulation arena shared instead of one each (`vka_memu.c`) | 640 -> 128 MiB | todo |
| 6 | Texture detail per game (Full / Softer / Softest: large block-compressed textures without their finest one or two levels), profile key `tex_soft`, Zelda and MKW default Softer; UI in all languages | 100 ms frames 77 -> 63 | todo |
| 7 | RAM saver as a process budget: 70 % of MemTotal (RssAnon + VmSwap + KGSL), the image cache capped at the budget less the memory outside it; a saver-evicted texture that comes back within 1,800 frames stays | no low-memory kill (the Redmagic 9 Pro report of 2026-12-08) | todo |
| 8 | Mesh compute pipelines predicted and built at boot (`pred_mesh_plan`, their `vka_prediction.inc`) | no 2.9-5.2 s first-visit stalls | todo |
| 9 | Phone tests on the POCO (Zelda Hyrule Field / Kokiri, GPU ms and memory, A/B each switch) | | needs the phone |

Not ported: their Turnip `oqnowfi.patch` (no wait for idle after an occlusion query end): our 0006 test of the same idea hung the GPU in 2 of 2
runs with no gain on the Adreno 830 (turnip-swap2 README, "Tried and dropped").

## Progress log

- 2026-12-10 20:55: plan written, 02:00 task scheduled.
- 2026-12-10 21:20: item 1 found already in Swap2; item 2 code and docs done (phone test pending); item 3 found mostly in Swap2; subagents designing items 4-8 (image drain, mesh arena, texture detail, RAM budget, mesh prediction).
- 2026-12-10 20:57: test APK with item 2 built: turnip-swap2/out/swap2-native-test-aw1.apk (scripts/build-apk-aw1.ps1); driver turnip-swap2/out/pcache/Swap2-Turnip-2648b2059f-p8.zip.
- 2026-12-10 21:15: designs saved in output/aw-designs/ (item4-5-image-drain-mesh-payload.md, item6-7-texture-detail-ram-budget.md). Subagents implementing item 4 (image drain: vka_imgmem.c, vka_tex.c, vka_exec.c, vka.h) and item 5 (task payload sized from learned task counts: vka_mesh.inc, mesh controller shader). Items 6-7 wait for item 4 (same files). Item 5's original idea (one shared arena) is already ours; the payload sizing is our own leftover found while comparing.
- 2026-12-10 21:09: item 5 done by subagent (DM_VK_MESH_PAYLOAD_LEARN, vka_meshpay.h, controller clamp via 4th push constant, header regenerated with NDK glslc, t_android_meshpay ok, lavapipe check ok). Notes: first indirect draw of a task shader still takes 65535; test_env_switches fails on unrelated stale switches (check if pre-existing); test_vk_rp_scope flagged vka_exec.c copy_t2t_blocks (item 4 agent's file: re-check after it finishes). Item 8 subagent implementing (vka_pso.c, vka_meshpred.h).
- 2026-12-10 21:12: item 8 done by subagent (DM_VK_MESH_PREDICT default 1 on Turnip/Qualcomm when mesh is emulated, MAX 128 compiles a start, HOLD_S 30; vka_meshpred.h; lane in pw_main after recorded keys; t_android_meshpred/psogate/deadly/pwlist ok). Phone run pending. Waiting for item 4 (image drain) before items 6-7.
- 2026-12-10 21:18: item 4 done by subagent (DM_VK_IMG_DRAIN_MB 128, DM_VK_IMG_MOVE_MB 32, DM_VK_IMG_MOVE_DS 1; moves only when vka_exec_quiet(); t_android_imgdrain/imgmem/texlimit ok). If the phone shows trouble: DM_VK_IMG_MOVE_DS=0, then DM_VK_IMG_MOVE_MB=0. test_vk_rp_scope: img_copy_all added to CALLER_TEX (reviewed); the remaining copy_t2t_blocks failure is pre-existing in HEAD (d3926c83). test_env_switches fails on many unrelated stale switches (pre-existing). Items 6-7 (+C) subagent implementing now.
- 2026-12-10 21:34: POCO connected. Item 2 phone A/B: mapped run OK (driver reads its 47 MB in place, 60 fps at the title, no new RED); first read run had an empty cache, repeating read/mapped x2 (turnip-swap2/out/aw-pcache-1210b.log). Test app has swap2-native-test-aw1.apk (versionCode 1, installed with -d) and driver Swap2-Turnip-pcache; test-pack re-copied from the official app's pack.
- 2026-12-10 21:40: items 6, 7 and C done by subagent, all off by default (DM_VK_TEX_SOFT / profile tex_soft unset everywhere, DM_VK_RAM_SAVER=1 only from the launcher's RAM saver toggle, DM_VK_IMG_FB_AVAIL with texture file-backed pools); launcher Texture detail row + 16 locales; latent upload-level bug (lv + im->base) fixed. Host tests softtex/texlimit/lowram/imgdrain/imgmem ok, gradle compile ok. Building turnip-swap2/out/swap2-native-test-aw2.apk (scripts/build-apk-aw2.ps1).
- 2026-12-10 21:52: item 2 measured (4 warm runs): malloc -140 MiB only until the prewarm has run the recorded keys, then equal (prewarm peak ~1.2 GB both, game ~490 MiB both); fps equal; memory.md Open updated. Next: aw2 APK on the test app (default run, then DM_VK_RAM_SAVER=1 + DM_VK_TEX_SOFT=1).
- 2026-12-10 22:03: aw2 on the POCO, Hyrule Field (user1117): def 25.8 fps, saver+soft 25.9 fps, no device loss, no new RED. Payload learning works (0-task indirect draws sized for 1); prediction planned 429 (MAX 128 compiles/start), 1 frame-path pipeline as before. RAM saver: KGSL unreadable from the app, falls back to VK_EXT_memory_budget; never binds on 16 GB. Drain: nothing to do (1 image block, Zelda's images are in placed pools). Soft textures: 0 made, Zelda packages only 87 textures -> added DM_VK_TEX_SOFT=2 (also unpackaged BC from storage), building aw3. Kokiri (test1121) + Castle Town (user1127) runs going (user's request), on aw2.
- 2026-12-10 22:25: the aw2 area runs were all in one place: the test app's env-0400486024DEC000.txt (left from the 12-05 NPU work) forced DM_SAVE=saves-test/npu-0400486024DEC000, so --save-ref was ignored (every Zelda run on the test app since 12-07 played that save). Removed that line (backup .bak-1210). Phone released to the queue (TOTK, BOTW, LAS waiting); a waiter (scratchpad myturn_aw.py) takes it back and runs turnip-swap2/scripts/phone-aw3-areas.sh (Kokiri test1121, Castle Town user1127, Hyrule Field user1117; def3 + soft3 = RAM saver + DM_VK_TEX_SOFT=2), log turnip-swap2/out/aw3-areas-1210.log. Mesh prediction: 2nd start onwards 429/429 already in the driver's cache in 1.5 s.
- 2026-12-10 23:13: stopped for the day at the user's request ("amanha continuamos"); the 02:00 scheduled task is disabled. aw3 on the POCO with the right saves:
  - Castle Town (user1127): 16.7 fps def and soft3, no hang. Hyrule Field (user1117): 25.6 / 25.8 fps, no hang.
  - **Kokiri Forest (test1121): GPU hang in both runs (def3 at frame 3403, soft3 at frame 3473)**: fence not reached in 6 s, a CPU gate pending on event 0x4226e38000 (wants == 1, holds 0). The drain is unlikely: def3 drained (126 images moved) long before its hang, soft3 never drained and hung too. Not yet known whether the cause is these ports or older (Kokiri with test1121 had not been run on the test app since 12-07, the env file forced the npu save).
  - Next: Kokiri isolation, which was interrupted before any result (turnip-swap2/scripts/phone-aw2-area.sh, AREA=kokiri): DRV=Swap2-Turnip (no 0007); DM_VK_MESH_PAYLOAD_LEARN=0; everything off (PAYLOAD_LEARN=0, MESH_PREDICT=0, IMG_DRAIN_MB=0, PCACHE_MAP=0); and the published 0.2.4.1 build if it hangs with everything off.
  - Soft textures: none made even with DM_VK_TEX_SOFT=2 (no "soft textures" line in any area). Next: find which vkst_candidate field fails for Zelda's textures (likely the first content mode: ST_ZERO / placed, or levels); a one-off count of the reasons would show it.
  - RAM saver: KGSL is not readable from the app (VK_EXT_memory_budget fallback); never binds on the 16 GB POCO.
  - Mesh prediction: 429/429 in the driver's cache from the 2nd start (1-2 s). Payload learning active. Pipeline cache mapping: no gain after the prewarm (memory.md updated).
  - Nothing committed.
- 2026-12-11 07:29: resumed (user: "continue de onde parou", then "veja a novidade nos ports tbm para ja incluirmos"). Kokiri isolation on aw3: all new items off + Swap2-Turnip-pcache -> hang; items on + Swap2-Turnip (p15 diag build) -> no hang 18.3 fps; payload learning off -> hang. So the hang follows the driver build, not the ports. Release driver (0001 0002 0004 0005, no 0007) installed as Swap2-Turnip-rel; its cold cache kept the game at the title for 4 runs (boot hold 90 s eats the keys at 35 s); rerunning with KS_OVR=100:A*6/4 ST_OVR=170. Soft textures: COMPRESSIBLE no longer excludes block formats + a log of the first 8 large BC textures left whole (aw4). Ports survey docs/ANALISE-PORTS-2026-12-11.md; ported by 3 subagents: encoder ring room, list restart w/o compaction, BC RT shadow table growth, DM_VK_OQ_RETIRE (default 1, segment-keyed), vblank pacing (Android host clock), svcExitProcess, WriteTexels regions + bands + edges (DM_VK_TEX_REGION/BANDS/TEX_EDGES default 1). Building aw5 with all. Needs the user's OK: Banana #903 FirstStoreHoist (chain bump).

### 2026-12-11 08:05: baseline vs working tree in Kokiri (POCO, Swap2-Turnip-rel, save test1121)

- Baseline APK = HEAD 528551b0 (0.2.4.1) built from a `git archive` export in `C:\swap2-base-0241` (nothing linked; deps copied),
  `turnip-swap2/out/swap2-native-test-base0241.apk`, script `scripts/build-apk-base0241.ps1`. Runs `basea`, `baseb`: 23.4 / 23.5 fps.
- **Two different failures, not one:**
  - **A, the queue stall (predates this work):** basea stopped at frame 6932 like def3/soft3/rel5: KGSL reset status 0 "no error" (not
    guilty, no fault), `GPU done to 41596`, fence 41597 (queue 5, 0 draws) never reached; one gate pending (6494, submission 41606) is a
    bystander: nothing at or before its `pre` (41602) waits on 41606's signals. 41597's parts wait ("held at once") on event signals
    of 41600, whose first part waits for gate 6493 (opened by its event 28.5 ms later). Open: why the GPU stops after that; same
    queue 1 / queue 5 part exchange as MKW's loss (memory mkw-device-loss), but here without a fault.
  - **B, GPU page faults (working tree only so far):** aw3 `alloff`, aw5a, aw5b: KGSL guilty, page-fault writes 0x9800-0x209200 past
    the end of the placed segment holding the mesh draws' indirect buffer (guest 0x438c0ee000-0x438c743000; the other frame's at
    0x438c744000). Not seen in def3/soft3/rel5/basea/baseb. Always-on code in aw3 (switches off): the mesh controller's tasks_max /
    info[23] change (MESH_INFO is 96 bytes: info[23] fits), vka_mesh.inc payload sizing. Next: diff the payload/output sizing in
    vka_mesh.inc against HEAD with DM_VK_MESH_PAYLOAD_LEARN=0; run aw5 with DM_VK_MESH_LOG=0 to rule out the log.
- aw5 also ran 13.0 fps in the fsr bench line vs 23.4 for the baseline: DM_VK_MESH_LOG=1 (489k log lines) likely; re-measure without it.
- Discord: kotobee's 0.2.4 "black and white" on the Mali-G720 is a Mali GROUP_ERROR_FATAL / MMU translation fault (status 0x2c1,
  read at 0x6083613000) on entering Kokiri, not a colour bug (output/discord-2026-12-11.md addendum).
- 08:20 four more runs: basec stalled (A) at frame ~6865, based ran clean; aw5c / aw5d (no DM_VK_MESH_LOG) ran clean, 244-256 s,
  22.7-23.6 fps (fsr bench 22.8 / 23.6 vs baseline 22.8-23.5): same fps, CPU recording 18.6-18.7 ms vs 22.2-23.1 ms on the baseline.
  Tally: stall A baseline 2/4, working tree 4/7 (def3, soft3, alloff-era rel5, plus the faulting ones end differently); faults B
  baseline 0/4, working tree 3/7 (alloff, aw5a, aw5b; aw5a/b had DM_VK_MESH_LOG=1). Too few runs to pin B on the working tree.
  POCO released 08:20 (aw5 left installed on the test app).
- 08:40-09:10 aw6 = aw5 + **GPU address ranges** (`DM_VK_ADDR_REPORT`, default 1; new `vka_addrmap.h`, test `t_android_addrmap` ok; vka_dev.c messenger
  on VK_EXT_debug_utils + VK_EXT_device_address_binding_report, `vka_mem_name_handle` in vka_mem.c; env_switches row). Turnip reports every BO bind/unbind
  (internal ones under the device), buffer and image binds; a KGSL page fault now adds "the driver's ranges: in image X / was memory Y unbound N ms before".
  Log line seen on the POCO ("the driver reports its binds"); fps unchanged (22.4-22.8). aw6a-d: no fault (B not reproduced), stalls A in aw6b / aw6d.
- Stall A signature (basea, aw6b, aw6d identical): queue serial 5 submission with 0 draws (compute, 3 ms recording) never done, KGSL reset status 0 "no error"
  (the context not reset: the GPU idle on a sync wait, not a spinning shader). Its parts wait on events of queue 1's gated submission (41600, gate 6493, opened
  by its event); hold mode (DM_VK_GATE_HOLD default 1) holds everything behind a gate in order, so no plain submission passes it; the present's copy goes
  straight to vkQueueSubmit (by queue order, DM_VK_PRESENT_ORDER). Added to the hang report (not yet on a phone): held count, the first held one's gate, gates
  opened to, the main timeline's last value really given to the driver (g_tl_sent) against the one counted as handed over. Next stall tells whether the stuck
  fence was still held by the host or in the driver.
- 09:25-10:10 aw7 (Swap2-Turnip-rel, Kokiri x8, MESH_LOG=1): page fault B in aw7a/b/f (3 of 8), stall A alone in aw7c/e, aw7g ran at 1.5 fps (to look at).
  B: every fault a **write permission** fault (type 0xa) in the 0x4045 band, between placed-segment buffers; no range the driver reported holds it or held it in
  its last 16384 unbinds (the nearest ones are placed-segment buffers, gaps 0x1200 to 0x48b400). Permission = something mapped read-only there. Turnip's only
  GPU-read-only BOs are reported (pipeline_suballoc, command streams); unreported: dma-buf imports (tu_bo_init_dmabuf), and KGSL's own guard pages past an
  allocation (KGSL_MEMFLAGS_GUARD_PAGE, read-only, up to the allocation's alignment) and a VBO's zero page. Zelda uses no sparse (0 MiB tile blocks).
  aw8 asks the kernel at the fault (IOCTL_KGSL_GPUMEM_GET_INFO by address, GPUOBJ_INFO for flags / va_len; nearest allocation below within 4 MiB) and says how far
  back the kept unbinds reach.
  A (aw7c): fence 42905 (q5 compute) never done, GPU idle, reset status 0; everything up to 42910 given to the driver (g_tl_sent = counted), 18 held behind gate
  6778 (42914, next frame, event 0x4226e38004 == 1 never set). In hold mode parts carry no semaphore waits (gate waits removed, no sparse), so the GPU is stuck on
  an event wait (WAIT_REG_MEM; KGSL does not reset it). q1 42908 and q5 42905 ping-pong over events 0x422d6c80xx (== waits). aw9 lists, at the hang, the traced
  GPU waits of submissions not done whose event word does not hold its value now (and flags an == wait whose word went past it).
- 10:50-11:40 891.17 compare (Qualcomm's driver, test app): base0241 Kokiri warm-up 26.6, k1 27.4, k2 26.6 fps (recording 19-21 ms, GPU ~35 ms), Castle Town b1
  16.6; no fault, stall or loss. aw9 crashed in the warm-up: SIGSEGV just below sp, two driver compiler frames alternating (deep recursion) on a prewarm thread
  making the predicted mesh-compute pipelines (item 8): bionic's default 1 MiB thread stack. aw10: the replay's compile threads (opt_main, pw_main, as_main) get
  `DM_VK_COMPILE_STACK_MB` (default 16; vka_pso.c compile_thread; env_switches row).
- 15:11-16:07 aw10: on 891.17 warm-up 27.0, k1 27.4, k2 27.2, b1 16.8 fps (no crash; same as base0241). Turnip Kokiri x6 (MESH_LOG=1): B in aw10tb and aw10td.
  **The kernel names the allocation:** every faulting address is inside a live KGSL allocation of 0x20000 bytes, kernel memory, GPU read-only (2756 in tb;
  2783, 2799, 2844 in td: five addresses over 6 MiB, 0x404522da00-0x404583d000). The only 128 KiB GPU-read-only allocations Turnip makes are its
  `pipeline_suballoc` BOs (tu_device.cc: shader code). So the GPU writes, through a stale address, into memory freed earlier whose range KGSL gave to new pipeline
  BOs (silent corruption whenever the range went to writable memory instead). Why the driver's ranges did not show them: Turnip reports an unbind each time a
  reference to a suballocated BO is let go (tu_bo_finish), so the live map dropped them and 95k-250k unbinds left 13 s in the ring.
  Not the drain of image blocks (item 4): aw5b and aw7b faulted with no drain pass and no live upscaler switch before the fault. The aw3/aw5 faults were past the
  end of the placed segment holding the mesh draws' indirect buffer; candidates now: the task/mesh payload block's resizing with DM_VK_MESH_PAYLOAD_LEARN
  (blocks given back and remade more often), something else that frees memory a later command still names.
  Stall A in tb/td is the fault's consequence (the waits on queue 1/5 events 19 and 38 values short: the GPU stopped mid-frame).
  aw11 (built 16:17): the application's unbinds in a ring apart from the driver's (vka_addrmap.h VKAM_GONE / VKAM_IGONE; t_android_addrmap updated, ok), and labels
  (vka_am_label: textures by serial and shape, image memory blocks, an image's own memory, zero-shared allocations, static blocks, the task/mesh payload block
  with its words x tasks and frame, placed segments) so the next fault says which object of ours held the address and how long ago it went.
- 16:40-17:22 aw11 (Turnip-rel, Kokiri x8, MESH_LOG=1): fps 22.7-23.7 (aw11c 2.2 and aw11g 3.9 to look at). B once, aw11g: three writes (0x4045285600,
  0x4045286200, 0x4045298200) in kernel allocation 2808 [0x4045284000, +0x20000), again a GPU read-only 128 KiB BO (shader code). **No object of ours ever held
  it:** the application's ring kept all 2170 of the run's unbinds (oldest 141 s before) and none covered it. The payload block only grew in that run (1 MiB, then
  256 MiB at frame 6253; no shrink), so the LEARN shrink is not B's cause. What held it was the driver's own memory, past the reach of its ring (8192 unbinds,
  20.5 s). Candidates in Turnip 2648b2059f1 that the GPU writes and frees while running: the visibility stream (tu_queue.cc resolve_vis_stream_patchpoints:
  remade larger at a submit, the device's reference let go; command buffers keep theirs until reset) and the shaders' private memory (tu_shader.cc
  tu_setup_pvtmem: remade larger for a shader that needs more; older shaders keep theirs). Stall A alone (no fault, reset status 0) in aw11d and aw11e.
  aw12 (built 17:3x): the driver's BOs of 256 KiB and up in a third ring, one entry a BO (a repeated unbind moves its time), searched at a fault, and each one's
  bind and first unbind logged ("the driver's own memory bound / unbound"); vkam_unbind says whether the range was live. t_android_addrmap ok. Queued 3rd.
- 18:02-18:45 aw12 (Kokiri x8): B in aw12c and aw12e, stall A alone in aw12h. Still no object, the driver's large BOs included (whole run), ever held the
  addresses. **The cause:** every run binds, early in the boot, the driver's private memory BO (shaders' spills; Turnip tu_setup_pvtmem) 24 MiB -> 48 MiB ->
  384 MiB, and the faults land just past its end: aw12c pvtmem [0x402ba73000, +384 MiB), writes at +408.0..408.1 MiB; aw12e [0x402ba2a000, +384 MiB), writes at
  +410.0 and +412.1 MiB. On the Adreno 830 Turnip sizes that BO num_sp_cores (= num_ccu = 6) x per_sp_size (64 MiB: 16 KiB a fiber x 4096 fibers), but the
  hardware puts SP ID s at base + s x TOTALPVTMEMSIZE (a6xx.xml) and writes SP ID 6's region at least: a GPU write past the BO into whatever KGSL put there next
  (read-only shader BOs: B; anything writable: silent corruption, likely stall A as well). Not ours, not the payload block, not the image drain.
  Probe (19:00, queued): mesa-pvt worktree (rel patches + TU_PVTMEM_PROBE=n: n x num_sp_cores regions, mapped, scanned at exit), tools/pvtmem_probe.comp
  (a local array in private memory over many workgroups), tu_compile TU_RUN_GROUPS; scripts/phone-pvtprobe.sh. It says which SP IDs the A830 uses: the fix
  (Swap2-Turnip patch: regions = the highest SP ID + 1) follows from it.
- 19:01-19:10 the probe (tu_compile + tools/pvtmem_probe.comp over 256-4096 workgroups, mesa-pvt driver with TU_PVTMEM_PROBE / IR3_PVT_PER_FIBER):
  - **per-wave layout (ir3's default for compute shaders on a6xx+)**: every size of the BO is overrun by half a per-SP region (6 x 16 MiB BO: SP region 6
    written to 8 MiB; 6 x 64 MiB: to 32 MiB; fibers_per_sp 6144 instead of 4096 still overruns), only half of each wave slot is written (64-wide waves in a
    128-fiber slot), and 1-35% of the words read back wrong even with room to spare (waves sharing a slot; the paired waves of a8xx's dual wave dispatch?).
  - **per-fiber layout**: exactly regions 0-5 written, full, nothing past the end, 0 words wrong in every run. ~8x slower in this probe (random index); its
    4096-group runs passed KGSL's ~2 s limit (device lost), 3072 groups took 1.9 s and passed.
  - So B is Turnip/ir3 on a8xx: compute shaders that spill (Ocarina of Time's mesh-as-compute) use the per-wave layout, which writes past the private memory
    BO and corrupts their own spills. The corruption is also a candidate for the foliage/shadow flicker seen on both Turnips and not on 891.x (Zelda note),
    and the writes past the BO for stall A. Fix: Swap2-Turnip patch 0008 (turnip-swap2/patches/0008-ir3-per-fiber-private-memory-on-a8xx.patch: per-wave
    only for gen 6-7), driver zip out/Swap2-Turnip-pvf.zip, installed in the test app as Swap2-Turnip-pvf; 6 Kokiri runs on the aw12 APK from 19:11.
- 19:11- Kokiri with Swap2-Turnip-pvf (per-fiber): pvfa-pvfd no fault, no stall, but 13.9 / 11.1 / 13.4 / 12.8 fps against aw12's 22.5-23.4 (GPU busy
  130-220 ms against 65-90): per-fiber is correct but far too slow for the spilling mesh-as-compute shaders. Not shippable as is. Next: map where the
  per-wave layout really puts each invocation's words (tools/pvtmem_map.comp + TU_PVTMEM_DUMP in mesa-pvt, tools/pvtmem_map.py) and program the BO
  size / stride to match, keeping per-wave's speed.
- 19:40 the cause, found in upstream Mesa (research, docs/ANALISE-A830-2026-12-11.md): 791d6d0faf (MR 46640, QCTDD10982019, 2026-11-24): a8xx gen1
  addresses per-wave slots as wave128, so the per-wave BO needs twice the per-SP area; our base 2648b2059f predates it. Probe with fibers_per_sp x2 (same
  per_sp_size): per-wave, 0 wrong words, exactly the 6 areas, fast. Patch 0008 replaced by turnip-swap2/patches/0008-a8xx-pvtmem-per-wave-twice-per-sp.patch
  (has_pvtmem_wave128_quirk on a8xx_gen1, per_sp_size *= 2 for the per-wave BO); zip out/Swap2-Turnip-pvw.zip, in the test app as Swap2-Turnip-pvw;
  6 Kokiri runs from 19:47 (scripts/phone-pvw.sh). Per-fiber (pvf) dropped.
- 19:45-20:18 Kokiri with Swap2-Turnip-pvw (6 runs, pvwa-pvwf): no fault, no stall, no device loss; 22.7-23.6 fps (aw12 on rel: 22.5-23.4 with 2 faults
  and 1 stall in 8). B (and very likely A) fixed by Swap2-Turnip patch 0008. Largest private memory BO 96 MiB (rel 384 MiB: rel lacks 0007 and
  deserializes every cached shader, one with 16 KiB a fiber). Open: ship a Swap2-Turnip with 0007 + 0008 (the user's call); Castle Town / Hyrule Field
  check; the host-side docs/reference entry and the Zelda note line. POCO released 20:19.
- 21:14-21:42 Castle Town (user1127), pvw / rel / pvw: 16.5 / 16.6 / 16.5 fps steady, no fault, no stall. But here the 16 KiB-a-fiber shader runs: pvw's
  per-wave BO is 768 MiB against rel's 384 (KGSL memory, not swappable): MemAvailable at the end 833 / 1282 / 507 MiB. The POCO left USB at ~21:35 (also at
  20:25; no reboot, uptime 35 h): the rest (Castle Town rel, Hyrule Field x4) is queued. Open: the private memory cost; ways to cut it (the BO sized
  for the waves an SP really runs, or the 16 KiB shader's spills).
- 22:01-22:26 the rest. Castle Town rel2 16.4 fps. Hyrule Field (user1117) pvw / rel / pvw / rel: 25.1 / 25.1 / 25.4 / 25.3 fps. No fault, stall, loss or
  crash in any of the 8. pvw's private memory BO 768 MiB in both areas (rel 384). Lowest MemAvailable per run: Castle Town pvw 833 / 507, rel 1111 / 803;
  Hyrule Field pvw 817 / 1052, rel 801 / 942 (noisy; Castle Town pvw lowest). Verdict: 0008 costs no fps anywhere, fixes B; costs up to 384 MiB more
  GPU memory where the 16 KiB-a-fiber shader runs.
