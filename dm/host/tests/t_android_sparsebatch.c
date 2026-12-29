// Sparse bind batches while memory is short (dm/gfx/vk_android/vka_sparsebatch.h), on the Mac: the pieces of a batch cover it once and in order, the wait for free memory keeps to its
// budget, the pauses between tries stay within theirs. Build: clang -I.. t_android_sparsebatch.c
#include "../../gfx/vk_android/vka_sparsebatch.h"
#include <stdio.h>
static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
int main(void) {
    const uint32_t total[] = {1, 127, 128, 129, 1024}, max[] = {0, 1, 128, 5000};
    for (unsigned t = 0; t < 5; t++) for (unsigned m = 0; m < 4; m++) {
        uint32_t done = 0, n = 0;
        while (done < total[t] && n < 5000) { uint32_t e = vksb_end(done, total[t], max[m]); CHECK(e > done && e <= total[t] && (!max[m] || e - done <= max[m]), "%u of %u, max %u: %u", done, total[t], max[m], e); if (e <= done) break; done = e; n++; }
        CHECK(done == total[t] && n == (max[m] ? (total[t] + max[m] - 1) / max[m] : 1), "%u binds, max %u: %u in %u pieces", total[t], max[m], done, n);
    }
    vksb_room r = {0}; uint64_t s = 1000000000ull;
    CHECK(!vksb_wait_ms(&r, s, 80, 80, 400) && !vksb_wait_ms(&r, s, -1, 80, 400), "no wait with enough free memory, or an unknown amount");
    CHECK(vksb_wait_ms(&r, s, 20, 80, 400) == 400, "short: the whole budget");
    r.spent += 300; CHECK(vksb_wait_ms(&r, s + 1, 20, 80, 400) == 100, "what is left of it");
    r.spent += 100; CHECK(!vksb_wait_ms(&r, s + s, 20, 80, 400), "none left in this window");
    CHECK(vksb_wait_ms(&r, s + VKSB_WINDOW_NS, 20, 80, 400) == 400, "a new window");
    CHECK(!vksb_wait_ms(&r, s + VKSB_WINDOW_NS, 20, 80, 0), "budget 0: never");
    uint64_t at = s + VKSB_WINDOW_NS, waited = 0;   // memory that never comes: the windows grow (the one before was used up: 4 s), 400 ms in 16 s at the end
    for (uint64_t t = at; t < at + 160 * s; t += s / 10) { uint32_t w = vksb_wait_ms(&r, t, 20, 80, 400); r.spent += w; waited += w; }
    CHECK(waited >= 4000 && waited <= 5600, "160 s short of memory: %llu ms waited", (unsigned long long)waited);
    CHECK(!vksb_wait_ms(&r, at + 200 * s, 90, 80, 400) && vksb_wait_ms(&r, at + 217 * s, 20, 80, 400) == 400 && r.win == VKSB_WINDOW_NS, "enough again: back to the short window");
    uint32_t spent = 0, n = 0, ms, last = 0;
    while ((ms = vksb_nap_ms(++n, spent, 1000)) && n < 100) { CHECK(ms <= 64 && (ms >= last || spent + ms == 1000), "pause %u: %u ms after %u", n, ms, last); last = ms; spent += ms; }
    CHECK(spent == 1000 && n < 30, "the pauses add up to the limit: %u ms in %u", spent, n);
    CHECK(vksb_nap_ms(1, 0, 1000) == 2 && !vksb_nap_ms(1, 0, 0), "the first pause, and none with limit 0");
    printf("t_android_sparsebatch: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
