// The idle scratch blocks kept (dm/gfx/vk_android/vka_scrkeep.h) in a model of vka_dev.c's allocator: frames that take blocks, retired two frames later, 60 a second.
// Build and run: the t_android_scrkeep rule of the Makefile
#include <stdio.h>
#include "../../gfx/vk_android/vka_scrkeep.h"
static int fails; 
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("  x "); printf(__VA_ARGS__); printf("\n"); } } while (0)
static vksk k; static uint32_t fly[3], idle, made, freed, peak; static uint64_t now = 5000000000ull;
static uint32_t inuse(void) { return fly[0] + fly[1] + fly[2]; }
static void trim(uint64_t cap) {
    uint64_t keep = vksk_idle_keep(&k, now, inuse(), cap), hard = cap > VKSK_MIN ? cap : VKSK_MIN; int gone = 0;
    while (idle * VKSK_BLOCK > hard || (idle * VKSK_BLOCK > keep && !gone++)) { idle--; freed++; }
}
static void frame(uint32_t blocks, uint64_t cap) {
    idle += fly[2]; fly[2] = fly[1]; fly[1] = fly[0]; fly[0] = 0;   // the oldest frame is done
    for (uint32_t i = 0; i < blocks; i++) { if (idle) idle--; else made++; fly[0]++; trim(cap); vksk_use(&k, now, inuse()); if (inuse() + idle > peak) peak = inuse() + idle; }
    trim(cap); now += 16666667;
}
static void reset(void) { k = (vksk){0}; fly[0] = fly[1] = fly[2] = idle = made = freed = peak = 0; }
int main(void) {
    const uint64_t M = 1ull << 20;
    reset(); for (int i = 0; i < 600; i++) frame(i % 3 ? 7 : 2, 256 * M);   // uneven frames of up to 16 blocks in flight
    uint32_t warm = made; for (int i = 0; i < 600; i++) frame(i % 3 ? 7 : 2, 256 * M);
    CHECK(made == warm && !freed, "a steady scene makes %u and frees %u blocks after its first seconds", made - warm, freed); CHECK(peak <= 16, "%u blocks at most, 16 in use at once", peak);
    reset(); for (int i = 0; i < 600; i++) frame(i % 12 < 6 ? 5 : 1, 64 * M); CHECK(made > 200, "the fixed 64 MiB (%u made in 600 frames) churns in this model", made);
    uint32_t old = made; reset(); for (int i = 0; i < 600; i++) frame(i % 12 < 6 ? 5 : 1, 256 * M); CHECK(made <= 15 && !freed, "bursts: %u made, %u freed (%u with 64 MiB)", made, freed, old);
    for (int i = 0; i < 360; i++) frame(1, 256 * M);   // six seconds of a light scene
    CHECK(idle <= 4, "%u idle blocks left 6 s after a heavy scene", idle);
    reset(); for (int i = 0; i < 3; i++) frame(30, 256 * M);
    for (int i = 0; i < 3; i++) frame(0, 256 * M);
    CHECK(idle <= 16, "%u idle blocks after a load of 90: over the cap", idle);
    reset(); now = 0; CHECK(vksk_idle_keep(&k, 0, 0, 0) == VKSK_MIN, "the least kept"); CHECK(vksk_idle_keep(&k, 10 * VKSK_WINDOW_NS, 50, 256 * M) == VKSK_MIN, "more in use than the peak");
    printf("%s\n", fails ? "FAILED" : "all passed"); return fails != 0;
}
