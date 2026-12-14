// Soft textures (dm/gfx/vk_android/vka_softtex.h; vka_tex.c "Soft textures"): which textures qualify (the size edges, 2 levels, linear, sparse, GPU-written, not packaged,
// uncompressed), how many levels go (DM_VK_TEX_SOFT_LEVELS clamped, always 2 levels left), a view's texture levels as the image's, and the set of storages made whole again
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_softtex.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    const vkst_tex base = {1, 1, 4, 1, 1, 10, 1024, 512, 0, 0, 0};   // a 1024x512 BC texture of 10 levels, an asset
    CHECK(vkst_candidate(&base), "a large packaged block-compressed 2D texture qualifies");
    vkst_tex t = base; t.w = 512; t.h = 256; CHECK(vkst_candidate(&t), "512 x 256: the edges qualify");
    t = base; t.w = 511; t.h = 512; CHECK(vkst_candidate(&t), "511 x 512: the long side 512, the short 511: qualifies");
    t = base; t.w = 511; t.h = 300; CHECK(!vkst_candidate(&t), "511 x 300: the long side under 512");
    t = base; t.w = 2048; t.h = 255; CHECK(!vkst_candidate(&t), "2048 x 255: the short side under 256");
    t = base; t.w = 256; t.h = 512; CHECK(vkst_candidate(&t), "256 x 512 (tall): qualifies");
    t = base; t.levels = 2; CHECK(!vkst_candidate(&t), "2 levels: no");
    t = base; t.levels = 3; CHECK(vkst_candidate(&t), "3 levels: yes");
    t = base; t.linear = 1; CHECK(!vkst_candidate(&t), "linear: no");
    t = base; t.sparse_pool = 1; CHECK(!vkst_candidate(&t), "a sparse pool's: no");
    t = base; t.gpu_flags = 1; CHECK(!vkst_candidate(&t), "a shader image or compressible: no");
    t = base; t.packaged = 0; CHECK(!vkst_candidate(&t), "not packaged: no");
    t = base; t.from_storage = 0; CHECK(!vkst_candidate(&t), "not from guest storage (cleared, GPU content): no");
    t = base; t.block_w = 1; CHECK(!vkst_candidate(&t), "uncompressed: no");
    t = base; t.is_2d = 0; CHECK(!vkst_candidate(&t), "3D, cube or buffer: no");
    t = base; t.samples = 4; CHECK(!vkst_candidate(&t), "multisampled: no");

    CHECK(vkst_levels(1, 10) == 1 && vkst_levels(2, 10) == 2 && vkst_levels(3, 10) == 3, "1-3 levels as asked");
    CHECK(vkst_levels(0, 10) == 1 && vkst_levels(-5, 10) == 1 && vkst_levels(9, 10) == VKST_MAX_DROP, "clamped to 1..3");
    CHECK(vkst_levels(3, 3) == 1 && vkst_levels(3, 4) == 2 && vkst_levels(1, 2) == 0 && vkst_levels(1, 1) == 0, "always 2 levels left; under 3 levels nothing goes");

    uint32_t l0 = 0, nl = 10;
    CHECK(vkst_view(1, &l0, &nl) == 1 && l0 == 0 && nl == 9, "a whole view of a texture missing level 0: image levels 0..8");
    l0 = 3; nl = 2; CHECK(vkst_view(1, &l0, &nl) == 0 && l0 == 2 && nl == 2, "a view from level 3: image level 2");
    l0 = 0; nl = 1; CHECK(vkst_view(2, &l0, &nl) == 1 && l0 == 0 && nl == 1, "a view of level 0 alone: image level 0, one level");
    l0 = 1; nl = 3; CHECK(vkst_view(2, &l0, &nl) == 1 && l0 == 0 && nl == 2, "a view from level 1 of a texture missing 2 levels: image levels 0..1");
    l0 = 5; nl = 1; CHECK(vkst_view(0, &l0, &nl) == 0 && l0 == 5 && nl == 1, "a whole image: unchanged");

    vkst_set s = {0};
    CHECK(!vkst_has(&s, 0x1000), "an empty set");
    CHECK(vkst_add(&s, 0) && s.n == 0, "address 0 is not recorded");
    for (uint64_t a = 1; a <= 1000; a++) CHECK(vkst_add(&s, a * 0x10000), "add %llu", (unsigned long long)a);
    CHECK(s.n == 1000 && s.cap >= 1334 && (s.cap & (s.cap - 1)) == 0, "1,000 storages: grown to %u (a power of two, under three quarters full)", s.cap);
    CHECK(vkst_add(&s, 7 * 0x10000) && s.n == 1000, "an address already there: not counted again");
    int all = 1; for (uint64_t a = 1; a <= 1000; a++) all &= vkst_has(&s, a * 0x10000);
    CHECK(all && !vkst_has(&s, 1001 * 0x10000) && !vkst_has(&s, 0x10001), "every address found after growth, no other");
    vkst_free(&s); CHECK(!s.k && !s.cap && !s.n && !vkst_has(&s, 0x10000), "freed");

    if (!fails) printf("t_android_softtex: ok\n");
    return fails != 0;
}
