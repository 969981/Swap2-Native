// Pool images made ahead of their first read (dm/gfx/vk_android/vka_poolahead.h; vka_tex.c "Pool images ahead of their first read"): the budget and its turns
#include <stdio.h>
#include "../../gfx/vk_android/vka_poolahead.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define M VKPA_MIB
int main(void) {
    CHECK(vkpa_budget(-1, 8192 * M, 4000 * M, 700 * M, 0, 0) == 512 * M, "8 GB with room: a 16th");
    CHECK(vkpa_budget(-1, 16384 * M, 4000 * M, 700 * M, 0, 1) == 0, "tight memory: none");
    CHECK(vkpa_budget(0, 16384 * M, 4000 * M, 700 * M, 0, 0) == 0, "off");
    CHECK(vkpa_budget(-1, 16384 * M, 0, 700 * M, 0, 0) == 0, "no limit measured yet: none");
    CHECK(vkpa_budget(-1, 16384 * M, 1000 * M, 1000 * M, 0, 0) == 0, "the cache full: none");
    CHECK(vkpa_budget(-1, 16384 * M, 1000 * M, 2000 * M, 0, 0) == 0, "over the limit: none");
    CHECK(vkpa_budget(-1, 65536ull * M, 60000 * M, 0, 0, 0) == VKPA_MAX, "capped");
    CHECK(vkpa_budget(2000, 16384 * M, 9000 * M, 0, 0, 0) == 2000 * M, "asked for");
    // What it holds already counts on both sides: the budget settles instead of closing on itself
    uint64_t a = 0, base = 700 * M; for (int i = 0; i < 64; i++) { uint64_t b = vkpa_budget(-1, 16384 * M, 1200 * M, base + a, a, 0); a = b; }
    CHECK(a > 200 * M && a < 500 * M, "settles under the room left: %llu MiB", (unsigned long long)(a / M));
    CHECK(vkpa_take(512 * M, 0, 0, 100 * M), "one large one goes alone");
    CHECK(!vkpa_take(512 * M, 100 * M, 60 * M, 5 * M), "an eighth a submission");
    CHECK(!vkpa_take(512 * M, 510 * M, 0, 4 * M) && !vkpa_take(0, 0, 0, 1) && !vkpa_take(512 * M, 0, 0, 0), "within the budget; none without one; no empty one");
    CHECK(vkpa_sweep(512 * M, 500 * M, 0, 8) && !vkpa_sweep(512 * M, 500 * M, 0, 7) && !vkpa_sweep(512 * M, 100 * M, 0, 100) && vkpa_sweep(512 * M, 100 * M, 1, 30), "when to count again");
    CHECK(vkpa_sweep(0, 1, 0, 8) && !vkpa_sweep(0, 0, 0, 100) && vkpa_target(0) == 0, "no budget: the unread ones all go");
    if (!fails) printf("ok t_android_poolahead\n");
    return fails != 0;
}
