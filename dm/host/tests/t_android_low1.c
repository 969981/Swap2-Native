// The performance overlay's 1% Low (dm/gfx/vk_android/vka_low1.h): the slowest 1 % of the game's frames over 10 s, from 100 frames on; and when the window starts over
// (a gap of 2.5 s or more, frame generation switched on or off). The first eight cases are TOTKRecompAndroid's (docs/LOW1-TEST-2026-12-13.cpp), the rest this host's
#include <stdio.h>
#include <stdlib.h>
#include "../../gfx/vk_android/vka_low1.h"

static int fails;
static vka_low1 w;
static uint64_t t;

static void frames(int n, double ms) {   // n frames of ms each, added straight to the window
    for (int i = 0; i < n; i++) { t += (uint64_t)(ms * 1e6); vka_low1_add(&w, t, (float)ms); }
}
static void timed(int n, double ms, int gen) {   // n frames ending ms apart, through vka_low1_frame (as vka_fps.c times them)
    for (int i = 0; i < n; i++) { t += (uint64_t)(ms * 1e6); vka_low1_frame(&w, t, gen); }
}
static void check(const char *name, float got, float want, float tol) {
    int ok = isnan(want) ? isnan(got) : fabsf(got - want) <= tol;
    printf("%-52s 1%% low %7.2f  (want %7.2f)  %s\n", name, got, want, ok ? "ok" : "FAIL");
    if (!ok) fails++;
}

int main(void) {
    // 1. steady at 30: the 1% low stays at the average
    vka_low1_reset(&w); t = 0; frames(300, 1000.0 / 30);
    check("steady 33.3 ms, 300 frames", vka_low1_fps(&w, t), 30.0f, 0.05f);

    // 2. the same with spikes: the average stays near 30 (29.4), the 1% low drops
    vka_low1_reset(&w); t = 0;
    for (int b = 0; b < 3; b++) { frames(99, 1000.0 / 30); frames(1, 100); }
    check("3 spikes of 100 ms in 300 frames (k = 3)", vka_low1_fps(&w, t), 10.0f, 0.05f);

    // 3. under 100 frames: no value
    vka_low1_reset(&w); t = 0; frames(99, 1000.0 / 30);
    check("99 frames", vka_low1_fps(&w, t), NAN, 0);
    frames(1, 1000.0 / 30);
    check("100 frames", vka_low1_fps(&w, t), 30.0f, 0.05f);

    // 4. the count rounded up: 150 frames -> the 2 slowest (100 and 50 ms: mean 75 -> 13.33)
    vka_low1_reset(&w); t = 0; frames(148, 1000.0 / 30); frames(1, 100); frames(1, 50);
    check("150 frames, the 2 slowest averaged", vka_low1_fps(&w, t), 1000.0f / 75, 0.05f);

    // 5. the window moves: a stutter more than 10 s ago is gone
    vka_low1_reset(&w); t = 0; frames(1, 500); frames(330, 1000.0 / 30);
    check("500 ms frame 11 s ago, then steady", vka_low1_fps(&w, t), 30.0f, 0.05f);

    // 6. more frames than the ring holds (250 fps: 2048 frames = 8.2 s): still a value, from the frames kept
    vka_low1_reset(&w); t = 0; frames(3000, 4);
    check("3000 frames at 4 ms (ring full)", vka_low1_fps(&w, t), 250.0f, 0.5f);

    // 7. a reset (background, the in-game panel, pause) empties it
    vka_low1_reset(&w);
    check("after a reset", vka_low1_fps(&w, t), NAN, 0);

    // 8. 60 fps with a run of hitches (a shader compile): 6 frames of 50 ms in 600
    vka_low1_reset(&w); t = 0; frames(594, 1000.0 / 60); frames(6, 50);
    check("60 fps, 6 frames of 50 ms in 600", vka_low1_fps(&w, t), 20.0f, 0.05f);

    // 9. timed frames: the first only starts the run, a 2 s hitch counts (it is a stutter), a 3 s gap starts the window over
    vka_low1_reset(&w); t = 0; timed(200, 1000.0 / 30, 0);
    check("200 timed frames at 30 (199 intervals)", vka_low1_fps(&w, t), 30.0f, 0.05f);
    timed(1, 2000, 0);
    check("then one of 2 s (200 frames, k = 2: 2000 and 33.3 ms)", vka_low1_fps(&w, t), 2000.0f / (2000 + 1000.0f / 30), 0.05f);
    timed(1, 3000, 0);
    check("then a gap of 3 s: starts over", vka_low1_fps(&w, t), NAN, 0);
    timed(100, 1000.0 / 30, 0);
    check("100 frames after the gap", vka_low1_fps(&w, t), 30.0f, 0.05f);

    // 10. frame generation switched on: starts over (the frame that switched is not timed), then counts again
    timed(50, 1000.0 / 30, 1);
    check("frame generation on, 50 frames", vka_low1_fps(&w, t), NAN, 0);
    timed(51, 1000.0 / 30, 1);
    check("frame generation on, 101 frames", vka_low1_fps(&w, t), 30.0f, 0.05f);
    int over = vka_low1_frame(&w, t + 33000000, 0);
    if (!over) { printf("frame generation off did not start over  FAIL\n"); fails++; }

    printf(fails ? "%d FAILED\n" : "all passed\n", fails);
    return fails != 0;
}
