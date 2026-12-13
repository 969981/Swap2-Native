// The frame rate the launcher's overlay shows (nxhost_fps, vk_android.h): the present thread counts each image it hands to the swapchain (vka_fps_note), the game's own
// frames apart from frames the frame generation made (vka_framegen.c), and publishes the counts once a second. Nothing is drawn here: the launcher reads the numbers through JNI
// and draws them in an Android view over the SurfaceView, so the counter costs no GPU work. The log gets the same numbers every 15 s ("[vk] fps: ...")
#if defined(__ANDROID__)
#include <stdio.h>
#include "vka.h"
#include "vk_android.h"
#include "vka_low1.h"

static uint64_t g_win_t0, g_base_n, g_out_n, g_base_ns_sum, g_last_base, g_log_t;   // present thread only
static _Atomic uint32_t g_pub_base, g_pub_out, g_pub_ft;   // published: fps x 100, fps x 100, frame time in µs
static _Atomic uint64_t g_pub_t;                          // when they were published (now_ns)
static _Atomic int g_fg_state, g_fg_mult;                 // frame generation: 0 off, 1 generating, 2 on but not generating (warming up, paced out), -1 unavailable; frames per game frame

void vka_fps_fg(int state, int mult) { atomic_store(&g_fg_state, state); atomic_store(&g_fg_mult, mult); }

// The overlay's 1% Low (vka_low1.h; its own item, off by default): the launcher says whether it counts (nxhost_low1_set: 0 off, 1 counting, 2 held while the game is
// paused, in the background or under the in-game panel, or the overlay is not drawn). Each change of that state bumps g_low1_seq, and the present thread starts the window
// over when it sees a new one: no frame across a pause or a time hidden is timed, even when no frame was presented in between. Off, it costs two atomic loads a game frame
static _Atomic int g_low1_state;
static _Atomic uint32_t g_low1_seq, g_pub_low1;   // published: the 1% low x 100, 0 = none yet
static vka_low1 g_low1;                           // present thread only
static uint32_t g_low1_seen;

void nxhost_low1_set(int state) {
    if (atomic_exchange(&g_low1_state, state) != state) atomic_fetch_add(&g_low1_seq, 1);
}

static void low1_note(uint64_t t) {
    uint32_t seq = atomic_load(&g_low1_seq);
    if (seq != g_low1_seen) { g_low1_seen = seq; vka_low1_reset(&g_low1); atomic_store(&g_pub_low1, 0); }
    if (atomic_load(&g_low1_state) != 1) return;
    if (vka_low1_frame(&g_low1, t, atomic_load(&g_fg_state) >= 1)) atomic_store(&g_pub_low1, 0);
}

void vka_fps_note(int shown, int generated) {
    if (!shown) return;
    uint64_t t = now_ns();
    if (!g_win_t0) g_win_t0 = t;
    g_out_n++;
    if (!generated) {
        if (g_last_base && t - g_last_base < 1000000000ull) g_base_ns_sum += t - g_last_base;
        g_last_base = t; g_base_n++;
        low1_note(t);
    }
    uint64_t dt = t - g_win_t0;
    if (dt < 1000000000ull) return;
    double s = dt / 1e9;
    atomic_store(&g_pub_base, (uint32_t)(g_base_n / s * 100 + 0.5));
    atomic_store(&g_pub_out, (uint32_t)(g_out_n / s * 100 + 0.5));
    atomic_store(&g_pub_ft, g_base_n ? (uint32_t)(g_base_ns_sum / g_base_n / 1000) : 0);
    atomic_store(&g_pub_t, t);
    float low1 = NAN;   // once a second, as the other numbers
    if (atomic_load(&g_low1_state) == 1 && g_low1_seen == atomic_load(&g_low1_seq)) {
        low1 = vka_low1_fps(&g_low1, t);
        atomic_store(&g_pub_low1, isfinite(low1) && low1 > 0 ? (uint32_t)(low1 * 100 + 0.5f) : 0);
    }
    if (t - g_log_t >= 15000000000ull) {
        g_log_t = t;
        int st = atomic_load(&g_fg_state);
        char l1[48] = "";
        if (atomic_load(&g_low1_state) == 1) snprintf(l1, sizeof l1, ", 1%% low %.1f (%d frames)", isfinite(low1) ? low1 : 0.0f, g_low1.count);
        VLOG("fps: %.1f game frames a second (%.1f ms), %.1f presented%s%s", g_base_n / s, g_base_n ? g_base_ns_sum / g_base_n / 1e6 : 0.0, g_out_n / s,
             st == 1 ? " (frame generation on)" : st == 2 ? " (frame generation on, not generating)" : st < 0 ? " (frame generation unavailable)" : "", l1);
    }
    g_win_t0 = t; g_base_n = g_out_n = g_base_ns_sum = 0;
}

// The GPU's busy time a frame, averaged over up to 32 recent frames whose time is in (vka_exec.c reads two timestamps per submission; a frame's time is in 8 frames
// later): only when the overlay asks (twice a second), a few atomic loads a frame. -1 without GPU timestamps
uint64_t vka_frame(void); double mtl_gpu_ms(uint64_t f);
static float gpu_ms(void) {
    uint64_t f = vka_frame(); double sum = 0; int n = 0;
    for (uint64_t i = f > 41 ? f - 41 : 0; i + 9 <= f; i++) { double g = mtl_gpu_ms(i); if (g >= 0) { sum += g; n++; } }
    return n ? (float)(sum / n) : -1;
}

int nxhost_fps(float *out, int n) {
    float v[7];
    uint64_t t = atomic_load(&g_pub_t);
    int fresh = t && now_ns() - t < 2500000000ull;   // no present for 2.5 s (a load, the app in the background): nothing to show
    v[0] = fresh ? atomic_load(&g_pub_base) / 100.0f : 0;
    v[1] = fresh ? atomic_load(&g_pub_out) / 100.0f : 0;
    v[2] = fresh ? atomic_load(&g_pub_ft) / 1000.0f : 0;
    v[3] = (float)atomic_load(&g_fg_state);
    v[4] = (float)atomic_load(&g_fg_mult);
    v[5] = fresh && n > 5 ? gpu_ms() : -1;
    uint32_t l1 = atomic_load(&g_pub_low1);   // the 1% Low (nxhost_low1_set): NAN while off, held or under 100 frames
    v[6] = fresh && l1 && atomic_load(&g_low1_state) == 1 ? l1 / 100.0f : NAN;
    for (int i = 0; i < n && i < 7; i++) out[i] = v[i];
    return fresh;
}
#endif
