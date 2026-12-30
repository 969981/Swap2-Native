// The NVN → Vulkan replay on Android: what the launcher calls (android/PORTING.md "NVN → Vulkan replay").
#pragma once
#include <stdint.h>

struct ANativeWindow;

// The surface to present to: the launcher calls it from any thread, before or after nxhost_main, again with every new surface (surfaceCreated / surfaceChanged) and with NULL when the
// surface goes (surfaceDestroyed, before it returns). The replay holds its own reference (ANativeWindow_acquire) until the next call. Without a window, presents are counted and dropped
__attribute__((visibility("default"))) void nxhost_set_window(struct ANativeWindow *w);
// No game needed: sets the window, then clears a texture in placed guest memory to a colour through the NVN replay (records, submit, fence), reads two texels back through a
// texture→buffer copy, and presents it for frames frames (the colour goes round the hues every 6 s). Returns 0 when every step worked; the log lines start with "[vk] selftest".
// Also run when NXHOST_VK_SELFTEST=<frames> is set at the first nxhost_set_window, on a thread of its own
__attribute__((visibility("default"))) int nxhost_vk_selftest(struct ANativeWindow *w, int frames);
// The overlay's frame rate (vka_fps.c), for the launcher to draw over the game: out[0] game frames presented a second, out[1] images presented a second (with frame generation
// on, the game's and the generated ones), out[2] the game's frame time in ms, out[3] frame generation (0 off, 1 generating, 2 on and not generating, -1 unavailable),
// out[4] images per game frame, out[5] the GPU's busy time a game frame in ms, averaged over recent frames (-1: no GPU timestamps; only computed when n > 5).
// out[6] the 1% Low: the frame rate of the slowest 1 % of the game's own frames over the last 10 s (vka_low1.h), NAN while nxhost_low1_set is not 1 or under 100 frames.
// n is out's length (at most 7 are written). 1 = fresh numbers, 0 = no present for 2.5 s (the rates are 0 then)
__attribute__((visibility("default"))) int nxhost_fps(float *out, int n);
// The 1% Low's state, from the launcher: 0 off (nothing kept), 1 counting, 2 held (paused, in the background, under the in-game panel, the overlay not drawn). Every change
// starts its window over; the frame rate cap, the resolution and the frame pacing are not touched
__attribute__((visibility("default"))) void nxhost_low1_set(int state);
// Frame generation (Lossless Scaling's LSFG, vka_framegen.c): on / off, images per game frame (2..4), a target output rate (0 = the fixed multiplier), the optical flow's
// resolution in % of the game's (0 = auto: 100 %), taken from the next frame. The status: 0 off, 1 generating, 2 on and not generating, -1 unavailable; buf gets the reason
__attribute__((visibility("default"))) void nxhost_framegen_set(int on, int multiplier, int target_rate, int flow_pct);
// The shader set: 1 quality (lsfg-vk's v3.1: more channels, about four times the GPU time and a fifth more working memory: Donkey Kong Bananza at 1080p, flow 50 %, on Turnip 8.5 against 1.9 ms, 28.7 against 24.1 MiB), 0 performance (the default). Without the quality set in the
// DLL, performance (the status says so). Taken from the next frame (the chain is made again)
__attribute__((visibility("default"))) void nxhost_framegen_quality(int quality);
// The generator, live: 1 S2NFG (vka_s2nfg.c: from the game's own depth and camera, one generated frame a game frame, no Lossless.dll; on whatever nxhost_framegen_set says),
// 0 LSFG. Before the first call: DM_S2NFG
__attribute__((visibility("default"))) void nxhost_framegen_s2nfg(int on);
__attribute__((visibility("default"))) int nxhost_framegen_status(char *buf, int n);
// Where the letterboxed picture sits in the window's free space, never scaled or cropped: x 0 = left, 1 = right; y 0 = top, 1 = bottom (as the user sees it); 0.5 = centred,
// the default. Taken from the next present; values outside 0..1 are clamped
__attribute__((visibility("default"))) void nxhost_picture_place(float x, float y);
// The readiness check (vka_readiness.c): what the Vulkan device and driver report, as "key=value" lines in buf (n bytes, at least 64), on the driver the replay would load
// (DM_VK_DRIVER, read at the first call in the process: set it before). Its own instance, no device; callable before nxhost_main. 0 = facts written, 1 = an "error=" line
// says why the facts stop there, -1 = no buffer
__attribute__((visibility("default"))) int nxhost_vk_readiness(char *buf, int n);
// The pipeline warm (vka_warm.c): the pack's profile read, the Vulkan device brought up and the game's prewarm list made into its pipeline cache, with no game (set the
// game's environment first: DM_TEMP names the cache, DM_VK_DRIVER the driver). Blocks until done; out: compiled, there already, dropped, the list's length (n of them).
// 0 = done, 1 = no Vulkan device, 2 = no pack or profile, 3 = no shader library, NXHOST_WARM_HOLDS = done after a sample (DM_VK_WARM_CHECK): the driver's cache already
// holds what the last complete warm made. Its own process: the device stays up until the process ends
#define NXHOST_WARM_HOLDS 4   // (Warm.HOLDS in the launcher)
__attribute__((visibility("default"))) int nxhost_vk_warm(const char *pack, unsigned *out, int n);
// Its progress, from another thread: keys taken so far and the list's length (0 until it is loaded)
__attribute__((visibility("default"))) void nxhost_vk_warm_progress(unsigned *done, unsigned *total);
// Ends a warm under way early: its threads finish the compiles they are in, and nxhost_vk_warm saves what was made and returns
__attribute__((visibility("default"))) void nxhost_vk_warm_stop(void);
