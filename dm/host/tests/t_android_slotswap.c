// Texture pool slots kept on the view they hold until a swapped image is filled (dm/gfx/vk_android/vka_slotswap.h; vka_tex.c "Pool slots keep the image the GPU still
// reads"): over a run of submissions with two in flight, no submission reads, through the table as it is when the GPU runs it, an image filled later than itself
#include <stdio.h>
#include "../../gfx/vk_android/vka_slotswap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// Submission n is recorded when n - LAG is done; a swap every period submissions makes an image filled by its own submission. bad: submissions that read an unfilled image
static int run(int lag, int period, int keep, int *late) {
    unsigned long long held = 1, want = 1; int bad = 0; *late = 0;   // (an image's name is the submission that fills it)
    for (unsigned long long n = 2; n < 400; n++) {
        unsigned long long done = n > (unsigned)lag ? n - (unsigned)lag - 1 : 0;
        if (n % (unsigned)period == 0) want = n;
        if (want != held && !(keep && vkss_keep(want, done, 1, 1))) held = want;
        for (unsigned long long f = done + 1; f < n; f++) bad += held > f;   // what the frames in flight see from now on
        *late += held != want;
    }
    return bad;
}
int main(void) {
    int late;
    CHECK(vkss_keep(5, 4, 1, 1), "an image not filled yet is not named");
    CHECK(!vkss_keep(5, 5, 1, 1), "a filled one is");
    CHECK(!vkss_keep(0, 0, 1, 1), "nothing pending: at once");
    CHECK(!vkss_keep(5, 4, 0, 1), "an empty slot has nothing to keep");
    CHECK(!vkss_keep(5, 4, 1, 0), "another texture registered: at once");
    CHECK(run(2, 7, 0, &late) > 0, "written at once, a frame in flight reads an unfilled image");
    for (int lag = 1; lag < 4; lag++) for (int period = lag + 2; period < 12; period++) { int b = run(lag, period, 1, &late); CHECK(!b, "lag %d period %d: %d bad reads", lag, period, b);
        CHECK(late > 0 && late < 400, "lag %d period %d: the swap comes (%d late)", lag, period, late); }
    if (!fails) printf("ok t_android_slotswap\n");
    return fails != 0;
}
