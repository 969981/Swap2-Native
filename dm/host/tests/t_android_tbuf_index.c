// vka_tbuf_index.h: images of buffer textures found by a hash, kept packed, the idle ones dropped first and the least recently read past the limit
#include <stdio.h>
#include <stdlib.h>
#include "../../gfx/vk_android/vka_tbuf_index.h"
static int fails, checks;
#define CHECK(c, s) do { checks++; if (!(c)) { fails++; printf("FAIL %s\n", s); } } while (0)
static uint64_t own[TBI_MAX];   // the caller's data per image: here the address it was made for
static int retired;
static int hits[TBI_MAX];
static void mark(void *ctx, int i) { (void)ctx; hits[i]++; }
static void retire(void *ctx, int i) { (void)ctx; (void)i; retired++; }
static void move(void *ctx, int to, int from) { (void)ctx; own[to] = own[from]; }
static tbi_key key(uint64_t a) { tbi_key k = {0x10000000 + a * 0x100, 64, 109, 1}; return k; }
static int consistent(tbi_t *x) {   // every image is found at its own index, and holds its own data
    for (int i = 0; i < x->n; i++) if (tbi_find(x, &x->k[i]) != i || own[i] != x->k[i].addr) return 0;
    return 1;
}
static int add(tbi_t *x, uint64_t a, uint64_t fr, int max) {
    tbi_room(x, fr, max, retire, move, NULL);
    tbi_key k = key(a); int i = tbi_add(x, &k, 0x100, fr);
    if (i >= 0) own[i] = k.addr;
    return i;
}
int main(void) {
    tbi_t *x = calloc(1, sizeof *x);
    // 1000 images in one frame: all kept (the old limit was 256), each found
    for (int a = 0; a < 1000; a++) add(x, a, 10, TBI_MAX);
    CHECK(x->n == 1000 && consistent(x), "1000 images in a frame are all kept and found");
    tbi_key other = key(5); other.format = 110;
    CHECK(tbi_find(x, &other) < 0, "another format of the same memory is another image");
    other = key(5); other.is2d = 0;
    CHECK(tbi_find(x, &other) < 0, "another shape is another image");
    // reads keep images: 0..99 read at frame 400, the rest idle; an image made at frame 400 drops the idle ones
    for (int a = 0; a < 100; a++) { tbi_key k = key(a); x->last[tbi_find(x, &k)] = 400; }
    retired = 0; add(x, 5000, 400, TBI_MAX);
    CHECK(x->n == 101 && retired == 900 && consistent(x), "images unread for TBI_IDLE frames go before a new one is made");
    { int ok = 1; for (int a = 0; a < 100; a++) { tbi_key k = key(a); ok &= tbi_find(x, &k) >= 0; } CHECK(ok, "the images read recently stay"); }
    // no sweep again within TBI_SWEEP frames
    for (int i = 0; i < x->n; i++) x->last[i] = 0;
    retired = 0; add(x, 5001, 420, TBI_MAX);
    CHECK(retired == 0 && x->n == 102, "the idle sweep runs at most every TBI_SWEEP frames");
    // the limit: past it, the least recently read go
    memset(x, 0, sizeof *x);
    for (int a = 0; a < 8; a++) add(x, a, (uint64_t)a, 8);
    retired = 0; add(x, 100, 9, 8);
    tbi_key k0 = key(0), k1 = key(1);
    CHECK(x->n == 8 && retired == 1 && tbi_find(x, &k0) < 0 && tbi_find(x, &k1) >= 0 && consistent(x), "past the limit the least recently read goes");
    retired = 0; add(x, 101, 10, 4);
    CHECK(x->n == 4 && retired == 5 && consistent(x), "a lower limit (DM_VK_TBUF_IMAGES) drops down to it");
    // writes mark the images over that memory
    memset(x, 0, sizeof *x);
    for (int a = 0; a < 4; a++) add(x, a, 1, TBI_MAX);   // [0x10000000 + a*0x100, + 0x100)
    memset(hits, 0, sizeof hits);
    tbi_overlap(x, 0x10000150, 0x100, mark, NULL);   // [0x...150, 0x...250): images 1 and 2
    CHECK(!hits[0] && hits[1] && hits[2] && !hits[3], "a GPU write marks exactly the images over its memory");
    // full: tbi_add refuses once TBI_MAX are held
    memset(x, 0, sizeof *x);
    for (int a = 0; a < TBI_MAX; a++) { tbi_key k = key(a); own[tbi_add(x, &k, 0x100, 1)] = k.addr; }
    tbi_key kf = key(TBI_MAX);
    CHECK(tbi_add(x, &kf, 0x100, 1) < 0 && consistent(x), "a full index refuses another image");
    // random drops keep the hash chains and the packing right
    srand(7);
    for (int r = 0; r < 3000; r++) { int i = rand() % x->n; retire(NULL, i); int from = tbi_drop(x, i); if (from >= 0) own[i] = own[from]; }
    CHECK(x->n == TBI_MAX - 3000 && consistent(x), "dropping at random keeps every image found at its own index");
    // whether a copy still holds (tbs_check, once a frame)
    { tbs_t t = {0};
      CHECK(!tbs_check(&t, 7) && tbs_check(&t, 7) && tbs_check(&t, 7), "memory that never changed is copied once");
      CHECK(!tbs_check(&t, 8), "changed memory is copied");
      int c = 0; for (int f = 0; f < TBS_SETTLE - 1; f++) c += !tbs_check(&t, 8);
      CHECK(c == TBS_SETTLE - 1 && tbs_check(&t, 8), "and then every frame until it has settled");
      tbs_moved(&t); CHECK(!tbs_check(&t, 8), "a GPU write noted over it starts that again, the hash not changed yet");
      tbs_t g = {0}; tbs_check(&g, 1); c = 0; for (uint64_t f = 2; f < 60; f++) c += !tbs_check(&g, f / 3);   // written by the GPU each frame, landing three frames at a time
      CHECK(c == 58, "memory in motion is copied every frame, those too in which nothing new has landed"); }
    printf(fails ? "t_android_tbuf_index: %d of %d FAILED\n" : "t_android_tbuf_index: %d checks OK\n", fails ? fails : checks, checks);
    free(x); return fails != 0;
}
