// The pipeline cache's in-game delta (dm/gfx/vk_android/vka_pcdelta.h; vka_pso.c pcd_open, save_now, pc_gfx): what the start does with a delta file, which files a save
// writes, and when slow main-cache tries turn the delta off. Simulated over runs: no pipeline is ever in neither file after a save, and the main file is written whole
// only at a fold or with the delta off
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_pcdelta.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// A toy of the two files and caches: sets of pipeline ids as bit masks (64 pipelines). main_f / delta_f the files, main_c / delta_c the caches of a run
typedef struct { unsigned long long main_f, delta_f; int main_writes, delta_writes; } disk;
// One run: starts (pcd_open), makes the pipelines of `want` (pc_gfx: a hit in the main cache adds nothing, else into the delta while it is on), then saves (save_now)
// with the main save failing when main_fails. Returns what the caches held
static unsigned long long run(disk *d, int on, size_t fold_bytes, unsigned long long want, int off_midway, int main_fails) {
    unsigned long long main_c = d->main_f, delta_c = 0; int fold = 0, has_delta = on, off = 0;
    size_t bytes = (size_t)__builtin_popcountll(d->delta_f);   // (one "byte" a pipeline)
    int act = vkpcd_start(on, d->delta_f ? bytes : 0, fold_bytes);
    if (act == VKPCD_MERGE) { main_c |= d->delta_f; fold = 1; }
    else if (act == VKPCD_SEPARATE) delta_c = d->delta_f;
    for (int i = 0; i < 64; i++) {
        unsigned long long b = 1ull << i;
        if (!(want & b)) continue;
        if (i == 32 && off_midway) off = 1;
        if (!has_delta || off) { if (!((main_c | delta_c) & b) || off) main_c |= b; }   // (off: made in the main cache, even one the delta has)
        else if (!(main_c & b)) delta_c |= b;
    }
    int plan = vkpcd_save_plan(has_delta, off, fold);
    if (plan & VKPCD_W_MAIN) {
        if (!main_fails) { d->main_f = main_c; d->main_writes++; if (fold) { fold = 0; if (plan & VKPCD_UNLINK_DELTA) d->delta_f = 0; } }
    }
    if ((plan & VKPCD_W_DELTA) && !fold) { d->delta_f = delta_c; d->delta_writes++; }
    return main_c | delta_c;
}

int main(void) {
    // The start
    CHECK(vkpcd_start(1, 0, 100) == VKPCD_NONE && vkpcd_start(0, 0, 100) == VKPCD_NONE, "no delta file: nothing to do");
    CHECK(vkpcd_start(1, 50, 100) == VKPCD_SEPARATE, "a small delta stays the delta cache");
    CHECK(vkpcd_start(1, 100, 100) == VKPCD_SEPARATE, "at the bound: kept");
    CHECK(vkpcd_start(1, 101, 100) == VKPCD_MERGE, "a large delta is folded");
    CHECK(vkpcd_start(0, 5, 100) == VKPCD_MERGE, "the delta off (DM_VK_PCACHE_DELTA=0, the warm, no cache control): any delta is folded");
    // The plans
    CHECK(vkpcd_save_plan(0, 0, 0) == VKPCD_W_MAIN, "one cache: the main file, as before");
    CHECK(vkpcd_save_plan(0, 0, 1) == (VKPCD_W_MAIN | VKPCD_UNLINK_DELTA), "one cache after a fold: the main file, then the delta file goes");
    CHECK(vkpcd_save_plan(1, 0, 0) == VKPCD_W_DELTA, "in play: the delta only");
    CHECK(vkpcd_save_plan(1, 0, 1) == (VKPCD_W_MAIN | VKPCD_W_DELTA), "a fold with a delta: the main file once, then the delta");
    CHECK(vkpcd_save_plan(1, 1, 0) == (VKPCD_W_MAIN | VKPCD_W_DELTA), "the delta off midway: both (each holds pipelines the other lacks)");
    // The slow rule
    CHECK(!vkpcd_slow(7, 7ull * 100000000ull), "too few misses to judge");
    CHECK(!vkpcd_slow(8, 8ull * 25000000ull), "25 ms each: not slow");
    CHECK(vkpcd_slow(8, 8ull * 25000000ull + 1), "over 25 ms each: slow");
    CHECK(!vkpcd_slow(1000, 1000ull * 300000ull), "0.3 ms each (a hash and a lookup): not slow");

    // Runs: whatever a run made is in a file after its save, and the main file is written only at folds
    disk d = {0};
    unsigned long long all = 0;
    for (int r = 0; r < 12; r++) {
        unsigned long long want = 0xFull << (r * 4);   // four new pipelines a run
        want |= 0x3ull;                                // and two old ones
        unsigned long long held = run(&d, 1, 10, want, 0, 0);
        all |= want;
        CHECK((d.main_f | d.delta_f) == all, "run %d: every pipeline made is in a file (%llx of %llx)", r, d.main_f | d.delta_f, all);
        CHECK((held & want) == want, "run %d: the run held its pipelines", r);
        CHECK(!(d.main_f & d.delta_f) || r == 0, "run %d: the delta holds only what the main file lacks", r);
    }
    CHECK(d.main_writes >= 1 && d.main_writes <= 5, "the main file written at the folds only: %d times in 12 runs", d.main_writes);
    CHECK(d.delta_writes == 12, "the delta written every run: %d", d.delta_writes);
    // A fold whose main save fails keeps the old delta: nothing lost, and the next run folds again
    disk f = {.main_f = 0x1, .delta_f = 0xFFFull << 4};
    run(&f, 1, 4, 0xFull << 20, 0, 1);
    CHECK(f.delta_f == 0xFFFull << 4 && f.main_f == 0x1, "a failed fold leaves both files as they were");
    run(&f, 1, 4, 0xFull << 20, 0, 0);
    CHECK((f.main_f & (0xFFFull << 4)) == 0xFFFull << 4 && f.delta_f == 0xFull << 20, "the next run folds it and writes its own delta: main %llx delta %llx", f.main_f, f.delta_f);
    // The delta turned off midway: both files written, nothing lost
    disk o = {.main_f = 0x1, .delta_f = 0x2};
    run(&o, 1, 100, ~0ull, 1, 0);
    CHECK((o.main_f | o.delta_f) == ~0ull, "off midway: every pipeline in a file");
    // DM_VK_PCACHE_DELTA=0 with a delta left: folded, the delta file removed
    disk z = {.main_f = 0x1, .delta_f = 0x6};
    run(&z, 0, 100, 0x8, 0, 0);
    CHECK(z.main_f == 0xF && z.delta_f == 0, "one cache: the old delta folded into the main file and removed (main %llx delta %llx)", z.main_f, z.delta_f);

    if (fails) { printf("t_android_pcdelta: %d failed\n", fails); return 1; }
    printf("t_android_pcdelta: ok\n");
    return 0;
}
