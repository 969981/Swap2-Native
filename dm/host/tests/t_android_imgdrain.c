// Draining image memory blocks (dm/gfx/vk_android/vka_imgdrain.h; vka_tex.c img_drain_blocks, vka_imgmem.c take_any): a pass empties whole blocks only, skips one whose
// count does not match the images found, moves only out of a block more than half free and only with room in the other blocks of its type, goes emptiest first, leaves
// what is over its caps (or waits for an idle GPU) to later, stops at the mark, counts the empty block a type keeps; a new image takes the fullest block with room, the
// avoided ones left out. The idea from Asterwake 1.0.13, GPL-3.0: our own code
#include <stdio.h>
#include "../../gfx/vk_android/vka_imgdrain.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define MIB (1ull << 20)
#define BLK (32 * MIB)

static vkid_blk B[16]; static vkid_img I[64]; static int nb, ni;
static uint8_t act[64], bact[16]; static vkid_res R;
static void reset(void) { nb = ni = 0; }
static int blk(uint32_t type) { B[nb] = (vkid_blk){BLK, 0, 0, type}; return nb++; }
static int img(int b, uint8_t cls, uint64_t mib) { I[ni] = (vkid_img){(uint32_t)b, cls, mib * MIB}; B[b].used += mib * MIB; B[b].images++; return ni++; }
static int run(uint64_t mark, uint64_t step, uint64_t mvcap, uint32_t mvmax) { vkid_lim l = {mark, step, mvcap, mvmax}; return vkid_select(I, ni, B, nb, &l, act, bact, &R); }

int main(void) {
    // Whole blocks only: one in-use or GPU-written image keeps its block, with what may go beside it
    reset();
    int a = blk(0), b = blk(0), c = blk(0), f = blk(0);
    int a0 = img(a, VKID_EVICT, 2), a1 = img(a, VKID_EVICT, 2), b0 = img(b, VKID_EVICT, 2), b1 = img(b, VKID_USED, 2); img(c, VKID_GPU, 4); img(f, VKID_USED, 20);
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 1 && bact[a] == VKID_B_DRAIN && !bact[b] && !bact[c], "only the block whose images all may go (%d: %d %d %d)", R.drained, bact[a], bact[b], bact[c]);
    CHECK(act[a0] == VKID_EVICT && act[a1] == VKID_EVICT && act[b0] == VKID_STAY && act[b1] == VKID_STAY, "its images evicted, the others' stay");
    CHECK(R.kept_use == 2 && R.kept_gpu == 1 && R.evicted == 2 && R.ev_bytes == 4 * MIB, "kept: %d in use, %d GPU-written; %d evicted", R.kept_use, R.kept_gpu, R.evicted);
    // A block whose count does not match the images found (an image on its way out, or another user's) is left alone
    reset();
    a = blk(0); f = blk(0); img(a, VKID_EVICT, 1); img(a, VKID_EVICT, 1); B[a].images = 3; img(f, VKID_USED, 8);
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 0 && R.mismatch == 1 && !bact[a], "count mismatch skipped (%d)", R.mismatch);
    // Moves only out of a block more than half free, and only with room for them in the other blocks of its type
    reset();
    a = blk(0); b = blk(0); f = blk(0);
    img(a, VKID_MOVE, 16); img(a, VKID_EVICT, 1);   // 17 MiB of 32: not more than half free
    int m0 = img(b, VKID_MOVE, 6), e0 = img(b, VKID_EVICT, 2);
    img(f, VKID_USED, 4);
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 1 && !bact[a] && bact[b] == VKID_B_DRAIN, "moves only out of a block more than half free (%d %d)", bact[a], bact[b]);
    CHECK(act[m0] == VKID_MOVE && act[e0] == VKID_EVICT && R.moved == 1 && R.mv_bytes == 6 * MIB, "the movable one moved, the other evicted");
    reset();
    a = blk(0); f = blk(1); img(a, VKID_MOVE, 10); img(f, VKID_USED, 1);   // room only in another memory type
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 0 && R.roomless == 1, "no room for the moves in its type: left (%d)", R.roomless);
    // Emptiest first, and the pass stops at the mark
    reset();
    a = blk(0); b = blk(0); c = blk(0);
    img(a, VKID_EVICT, 8); img(b, VKID_EVICT, 2); img(c, VKID_EVICT, 4);
    CHECK(run(80 * MIB, 64 * MIB, 32 * MIB, 128) == 1 && bact[b] == VKID_B_DRAIN && !bact[a] && !bact[c], "the emptiest block first, then the mark stops it (%d %d %d)", bact[a], bact[b], bact[c]);
    CHECK(R.free0 == 82 * MIB && R.freed == BLK, "82 MiB free before (%llu), one block given back", (unsigned long long)(R.free0 / MIB));
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 3 && R.freed == 2 * BLK, "without a mark, all three; the last stays as the type's empty one (%d, %llu MiB)", R.drained, (unsigned long long)(R.freed / MIB));
    CHECK(run(82 * MIB, 64 * MIB, 32 * MIB, 128) == 0 && R.free0 == 82 * MIB, "free space at the mark: no pass");
    // The step and the move caps leave blocks for the next pass (the caller avoids them); a first block over the step still goes alone
    reset();
    a = blk(0); b = blk(0); c = blk(0); img(a, VKID_EVICT, 6); img(b, VKID_EVICT, 6); img(c, VKID_EVICT, 7);
    CHECK(run(0, 8 * MIB, 32 * MIB, 128) == 1 && bact[a] == VKID_B_DRAIN && bact[b] == VKID_B_DEFER && bact[c] == VKID_B_DEFER && R.deferred == 2, "step cap: one block, two deferred (%d %d %d)", bact[a], bact[b], bact[c]);
    CHECK(run(0, 4 * MIB, 32 * MIB, 128) == 1 && bact[a] == VKID_B_DRAIN, "a first block over the step goes alone");
    reset();
    a = blk(0); b = blk(0); f = blk(0); img(a, VKID_MOVE, 3); img(b, VKID_MOVE, 2); img(b, VKID_MOVE, 2); img(f, VKID_USED, 1);
    CHECK(run(0, 64 * MIB, 4 * MIB, 128) == 1 && bact[a] == VKID_B_DRAIN && bact[b] == VKID_B_DEFER, "move cap in bytes defers (%d %d)", bact[a], bact[b]);
    CHECK(run(0, 64 * MIB, 32 * MIB, 2) == 1 && bact[a] == VKID_B_DRAIN && bact[b] == VKID_B_DEFER, "move cap in images defers (%d %d)", bact[a], bact[b]);
    CHECK(run(0, 64 * MIB, 0, 128) == 0 && bact[a] == VKID_B_WAIT && bact[b] == VKID_B_WAIT && R.wait == 2, "no moves now: both wait for an idle GPU (%d)", R.wait);
    // The empty block a type keeps: counted in the free space, never chosen; without one, the first block emptied stays as it (gives nothing back) when little is free
    reset();
    a = blk(0); f = blk(0); img(a, VKID_EVICT, 1); img(f, VKID_USED, 31);
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 1 && R.freed == 0, "the first block emptied stays as the type's empty one (%llu MiB freed)", (unsigned long long)(R.freed / MIB));
    int z = blk(0);
    CHECK(run(0, 64 * MIB, 32 * MIB, 128) == 1 && R.freed == BLK && !bact[z] && R.free0 == 64 * MIB, "with an empty one already, the block goes back; the empty one counted (%llu MiB), not chosen",
          (unsigned long long)(R.free0 / MIB));
    CHECK(run(40 * MIB, 64 * MIB, 32 * MIB, 128) == 1, "the kept empty block's free space counts toward the mark");
    CHECK(run(64 * MIB, 64 * MIB, 32 * MIB, 128) == 0, "and can hold the pass back alone");
    // A new image: the fullest block with room, avoided blocks left out (take_any)
    vke_list L[3]; vke_list *lp[3] = {&L[0], &L[1], &L[2]}; uint8_t av[3] = {0, 0, 0}; int at = -1;
    for (int i = 0; i < 3; i++) CHECK(vke_init(&L[i], 1024), "init");
    vke_alloc(&L[0], 100, 1); vke_alloc(&L[1], 500, 1); vke_alloc(&L[2], 300, 1);
    int64_t u = vkid_take_fullest(lp, av, 3, 10, 1, &at);
    CHECK(u == 500 && at == 1, "the fullest block (%lld in %d)", (long long)u, at);
    av[1] = 1; u = vkid_take_fullest(lp, av, 3, 10, 1, &at);
    CHECK(u == 300 && at == 2, "the fullest one not avoided (%lld in %d)", (long long)u, at);
    u = vkid_take_fullest(lp, NULL, 3, 720, 1, &at);
    CHECK(u == 100 && at == 0, "a block without room for it skipped (%lld in %d)", (long long)u, at);
    av[0] = av[2] = 1; u = vkid_take_fullest(lp, av, 3, 1, 1, &at);
    CHECK(u < 0, "every block avoided: none (a new block)");
    av[0] = av[1] = av[2] = 0; u = vkid_take_fullest(lp, av, 3, 16, 64, &at);
    CHECK(u == 832 && at == 0, "alignment kept, in the fullest block now (%lld in %d)", (long long)u, at);   // (the 720 units above made it the fullest)
    for (int i = 0; i < 3; i++) vke_fini(&L[i]);
    printf("t_android_imgdrain: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
