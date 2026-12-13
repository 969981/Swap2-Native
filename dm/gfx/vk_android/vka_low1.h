// The performance overlay's "1% Low" (vka_fps.c, nxhost_fps out[6]; PerformanceOverlay): the frame rate of the slowest 1 % of the game's own frames over the last
// 10 s, 1000 / the mean of their times in ms (their count rounded up), from VKA_LOW1_MIN frames on. It drops with the stutters an average of 30 fps hides (a Discord
// player's report, 2026-12-13: stutters while the counter read 28-30). Free of Vulkan so the unit test (dm/host/tests/t_android_low1.c) can check it.
// Only the game's own frames are timed: frame generation's images never reach it (vka_fps_note's "generated"), so they cannot hide a stutter.
// The logic follows TOTKRecompAndroid's runtime/ui/low1.h (2026-12-13); this is its own code.
#ifndef VKA_LOW1_H
#define VKA_LOW1_H
#include <math.h>
#include <stdint.h>

#define VKA_LOW1_CAP 2048                   // frame times kept (10 s up to ~200 fps; past that the window is shorter)
#define VKA_LOW1_WINDOW_NS 10000000000ull   // the moving window: 10 s
#define VKA_LOW1_MIN 100                    // frames in the window before it has a value
#define VKA_LOW1_GAP_NS 2500000000ull       // no game frame for this long (a load, the app in the background): the window starts over (nxhost_fps's own "stale")
#define VKA_LOW1_K_MAX ((VKA_LOW1_CAP + 99) / 100)

typedef struct {
    uint64_t end_ns[VKA_LOW1_CAP];   // each frame's end
    float ms[VKA_LOW1_CAP];          // and its time
    int next, count;
    uint64_t last_ns;                // the previous game frame's end (0: none: the next frame only starts the run)
    int gen;                         // frame generation on (1) or off (0) when the previous frame was timed
} vka_low1;

static inline void vka_low1_reset(vka_low1 *w) { w->next = w->count = 0; w->last_ns = 0; }

static inline void vka_low1_add(vka_low1 *w, uint64_t end_ns, float ms) {
    w->end_ns[w->next] = end_ns; w->ms[w->next] = ms;
    w->next = (w->next + 1) % VKA_LOW1_CAP;
    if (w->count < VKA_LOW1_CAP) w->count++;
}

// A game frame ended at t_ns, frame generation on (gen 1) or off: its time since the previous one goes into the window when the two follow on from each other.
// The window starts over when frame generation was switched on or off, or after a gap of VKA_LOW1_GAP_NS or more. Returns 1 when it started over
static inline int vka_low1_frame(vka_low1 *w, uint64_t t_ns, int gen) {
    int over = 0;
    if (w->last_ns && t_ns > w->last_ns && gen == w->gen && t_ns - w->last_ns < VKA_LOW1_GAP_NS)
        vka_low1_add(w, t_ns, (float)((t_ns - w->last_ns) / 1e6));
    else if (w->last_ns) { over = w->count > 0; vka_low1_reset(w); }
    w->last_ns = t_ns; w->gen = gen;
    return over;
}

// The 1% low of the frames that ended in the VKA_LOW1_WINDOW_NS up to now_ns; NAN with fewer than VKA_LOW1_MIN of them. The k slowest are kept in a short array
// sorted slowest first (k <= 21), so no copy of the window and no sort
static inline float vka_low1_fps(const vka_low1 *w, uint64_t now_ns) {
    int n = 0;
    for (int i = 0; i < w->count; i++) {   // (newest first, back to the window's start)
        int j = (w->next - 1 - i + VKA_LOW1_CAP) % VKA_LOW1_CAP;
        if (now_ns > w->end_ns[j] && now_ns - w->end_ns[j] > VKA_LOW1_WINDOW_NS) break;
        n++;
    }
    if (n < VKA_LOW1_MIN) return NAN;
    int k = (n + 99) / 100, have = 0;   // (1 % of them, rounded up)
    float top[VKA_LOW1_K_MAX];
    for (int i = 0; i < n; i++) {
        float v = w->ms[(w->next - 1 - i + VKA_LOW1_CAP) % VKA_LOW1_CAP];
        if (have == k && v <= top[k - 1]) continue;
        int p = have < k ? have++ : k - 1;
        while (p > 0 && top[p - 1] < v) { top[p] = top[p - 1]; p--; }
        top[p] = v;
    }
    double sum = 0;
    for (int i = 0; i < k; i++) sum += top[i];
    return sum > 0 ? (float)(1000.0 * k / sum) : NAN;
}
#endif
