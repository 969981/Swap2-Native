// WriteTexels region copies and band re-uploads (dm/gfx/vk_android/vka_texregion.h; vka_tex.c mtl_tex_write_region, reg_drain, upload_bands_tracked, img_edges_take /
// img_edges_clean; Banana Native 818f6317 / 3ea0031f / dd29c702, MIT): a region maps to the image's level (a soft texture's left-out level skipped, a sparse image's or one
// past the image's levels and layers uploaded whole), a block-compressed region must keep Vulkan's block alignment unless it ends at the level's edge, overlapping writes
// are told apart from neighbours, a storage's shared end blocks and its whole blocks between, the bands of a level and their runs under 16 MiB
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_texregion.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int plan(vktr_img m, vktr_reg r, uint32_t *il) { *il = 99; return vktr_plan(&m, &r, il); }

int main(void) {
    uint32_t il;
    // A whole RGBA8 texture, 256x128 with 9 levels and 2 layers
    vktr_img rgba = {0, 9, 2, 256, 128, 1, 1, 0};
    CHECK(plan(rgba, (vktr_reg){0, 0, 1, 0, 0, 256, 128}, &il) == VKTR_COPY && il == 0, "the whole level 0 (%u)", il);
    CHECK(plan(rgba, (vktr_reg){3, 1, 1, 5, 7, 3, 2}, &il) == VKTR_COPY && il == 3, "a 3x2 texel at level 3, layer 1 (%u)", il);
    CHECK(plan(rgba, (vktr_reg){8, 0, 2, 0, 0, 1, 1}, &il) == VKTR_COPY && il == 8, "the 1x1 last level, both layers");
    CHECK(plan(rgba, (vktr_reg){9, 0, 1, 0, 0, 1, 1}, &il) == VKTR_WHOLE, "a level past the image's");
    CHECK(plan(rgba, (vktr_reg){0, 1, 2, 0, 0, 1, 1}, &il) == VKTR_WHOLE, "layers past the image's");
    CHECK(plan(rgba, (vktr_reg){0, 0, 0, 0, 0, 1, 1}, &il) == VKTR_WHOLE, "no layer");
    CHECK(plan(rgba, (vktr_reg){1, 0, 1, 120, 0, 9, 1}, &il) == VKTR_WHOLE, "past the level's width (128 at level 1)");
    CHECK(plan(rgba, (vktr_reg){1, 0, 1, 0, 60, 1, 5}, &il) == VKTR_WHOLE, "past the level's height (64 at level 1)");
    CHECK(plan(rgba, (vktr_reg){0, 0, 1, -1, 0, 1, 1}, &il) == VKTR_WHOLE, "a negative origin");
    CHECK(plan(rgba, (vktr_reg){0, 0, 1, 0, 0, 0, 1}, &il) == VKTR_WHOLE, "an empty region");
    CHECK(plan(rgba, (vktr_reg){0, 0, 1, 0x7fffffff, 0, 0xffffffffu, 1}, &il) == VKTR_WHOLE, "no overflow at the extremes");

    // A soft BC7 texture (4x4 blocks): 1024x512 with 11 levels, the finest left out (image level 0 = texture level 1, 512x256)
    vktr_img soft = {1, 10, 1, 512, 256, 4, 4, 1};
    CHECK(plan(soft, (vktr_reg){0, 0, 1, 0, 0, 16, 16}, &il) == VKTR_SKIP && il == 99, "a write into the left-out level is skipped");
    CHECK(plan(soft, (vktr_reg){1, 0, 1, 16, 32, 64, 8}, &il) == VKTR_COPY && il == 0, "texture level 1 is image level 0 (%u)", il);
    CHECK(plan(soft, (vktr_reg){10, 0, 1, 0, 0, 1, 1}, &il) == VKTR_COPY && il == 9, "the last level, a 1x1 block at the edge (%u)", il);
    CHECK(plan(soft, (vktr_reg){11, 0, 1, 0, 0, 1, 1}, &il) == VKTR_WHOLE, "past the texture's levels");
    // The same image made whole (soft_whole between the write and its copy): the entry's texture level maps again
    vktr_img whole = {0, 11, 1, 1024, 512, 4, 4, 0};
    CHECK(plan(whole, (vktr_reg){0, 0, 1, 0, 0, 16, 16}, &il) == VKTR_COPY && il == 0, "made whole: level 0 is held again");
    CHECK(plan(whole, (vktr_reg){1, 0, 1, 16, 32, 64, 8}, &il) == VKTR_COPY && il == 1, "made whole: texture level 1 is image level 1");
    // A sparse texture's image also starts at a finer level, without the soft mark: what it leaves out is not left out on purpose, the whole upload maps it
    vktr_img sparse = {2, 4, 1, 256, 256, 1, 1, 0};
    CHECK(plan(sparse, (vktr_reg){1, 0, 1, 0, 0, 4, 4}, &il) == VKTR_WHOLE, "a sparse image's left-out level: whole");
    CHECK(plan(sparse, (vktr_reg){2, 0, 1, 0, 0, 4, 4}, &il) == VKTR_COPY && il == 0, "a sparse image's held level");

    // Block alignment (BC, 4x4): the offset a multiple of the block, the extent too unless it ends at the level's edge
    vktr_img bc = {0, 3, 1, 30, 18, 4, 4, 0};   // level 0: 30x18 (8x5 blocks, the last ones partial), level 1: 15x9, level 2: 7x4
    CHECK(plan(bc, (vktr_reg){0, 0, 1, 4, 8, 8, 4}, &il) == VKTR_COPY, "aligned blocks inside the level");
    CHECK(plan(bc, (vktr_reg){0, 0, 1, 2, 8, 8, 4}, &il) == VKTR_WHOLE, "an x offset inside a block");
    CHECK(plan(bc, (vktr_reg){0, 0, 1, 4, 6, 8, 4}, &il) == VKTR_WHOLE, "a y offset inside a block");
    CHECK(plan(bc, (vktr_reg){0, 0, 1, 4, 8, 6, 4}, &il) == VKTR_WHOLE, "a partial block that does not reach the edge");
    CHECK(plan(bc, (vktr_reg){0, 0, 1, 28, 16, 2, 2}, &il) == VKTR_COPY, "a partial block at the level's corner");
    CHECK(plan(bc, (vktr_reg){1, 0, 1, 12, 8, 3, 1}, &il) == VKTR_COPY && il == 1, "level 1 (15x9): its last partial block");
    CHECK(plan(bc, (vktr_reg){2, 0, 1, 0, 0, 7, 4}, &il) == VKTR_COPY && il == 2, "level 2 (7x4) whole");

    // Overlap: the same level and layer, rectangles sharing a texel
    vktr_reg a = {0, 0, 1, 0, 0, 16, 16}, b = {0, 0, 1, 15, 15, 4, 4}, c = {0, 0, 1, 16, 0, 16, 16}, d = {1, 0, 1, 0, 0, 16, 16}, e = {0, 1, 1, 0, 0, 16, 16}, f = {0, 0, 2, 8, 8, 1, 1};
    CHECK(vktr_overlap(&a, &b) && vktr_overlap(&b, &a), "a shared corner texel");
    CHECK(!vktr_overlap(&a, &c) && !vktr_overlap(&c, &a), "side by side");
    CHECK(!vktr_overlap(&a, &d), "another level");
    CHECK(!vktr_overlap(&a, &e), "another layer");
    CHECK(vktr_overlap(&e, &f) && vktr_overlap(&a, &f), "a two-layer region over either layer");

    // Edges: tracker blocks of 4 KiB (and 64 KiB)
    uintptr_t r[2][2], ia, ie;
    vktr_edges(0x10100, 0x13f00, 0x1000, r, &ia, &ie);
    CHECK(r[0][0] == 0x10100 && r[0][1] == 0x11000 && r[1][0] == 0x13000 && r[1][1] == 0x13f00 && ia == 0x11000 && ie == 0x13000, "both ends shared, two whole blocks between");
    vktr_edges(0x10000, 0x14000, 0x1000, r, &ia, &ie);
    CHECK(r[0][1] == r[0][0] && r[1][1] == r[1][0] && ia == 0x10000 && ie == 0x14000, "aligned: no shared bytes, all whole blocks");
    vktr_edges(0x10100, 0x10f00, 0x1000, r, &ia, &ie);
    CHECK(r[0][0] == 0x10100 && r[0][1] == 0x10f00 && r[1][0] == 0 && r[1][1] == 0 && ia == 0 && ie == 0, "inside one block: all of it one edge");
    vktr_edges(0x10100, 0x11f00, 0x1000, r, &ia, &ie);
    CHECK(r[0][0] == 0x10100 && r[0][1] == 0x11f00 && ia == ie, "across one boundary, no whole block: one edge");
    vktr_edges(0x1f000, 0x61000, 0x10000, r, &ia, &ie);
    CHECK(r[0][0] == 0x1f000 && r[0][1] == 0x20000 && r[1][0] == 0x60000 && r[1][1] == 0x61000 && ia == 0x20000 && ie == 0x60000, "64 KiB blocks");

    // Bands: 8192x8192 BC (2048 block rows of 16 KiB), bands of 128 block rows (2 MiB): a level of 4 MiB less one byte
    uint64_t bo, bl;
    vktr_band(4 << 20, 2 << 20, 0, &bo, &bl); CHECK(bo == 0 && bl == (2 << 20), "band 0");
    vktr_band((4 << 20) - 1, 2 << 20, 1, &bo, &bl); CHECK(bo == (2 << 20) && bl == (2 << 20) - 1, "the last band, short");
    vktr_band(4 << 20, 2 << 20, 2, &bo, &bl); CHECK(bl == 0, "past the end");
    vktr_band(1000, 0, 0, &bo, &bl); CHECK(bo == 0 && bl == 1000, "no bands: one of the whole level");
    vktr_band(1000, 0, 1, &bo, &bl); CHECK(bl == 0, "no bands: nothing after it");
    // Runs: written bands joined while under 16 MiB, an unwritten one ends a run
    uint8_t bst[16] = {1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 1};
    CHECK(vktr_run_end(bst, 0, 16, 128, 16384, 1) == 3, "a run of three stops at the clean band (%u)", vktr_run_end(bst, 0, 16, 128, 16384, 1));
    CHECK(vktr_run_end(bst, 4, 16, 128, 16384, 1) == 12, "8 bands of 2 MiB fill 16 MiB (%u)", vktr_run_end(bst, 4, 16, 128, 16384, 1));
    CHECK(vktr_run_end(bst, 12, 16, 128, 16384, 1) == 13, "the rest from there (%u)", vktr_run_end(bst, 12, 16, 128, 16384, 1));
    CHECK(vktr_run_end(bst, 15, 16, 128, 16384, 1) == 16, "the last band alone");
    CHECK(vktr_run_end(bst, 4, 16, 4096, 16384, 1) == 5, "a band over 16 MiB runs alone (%u)", vktr_run_end(bst, 4, 16, 4096, 16384, 1));
    CHECK(vktr_run_end(bst, 0, 1, 2048, 16384, 0) == 1, "no bands: the whole level");

    printf("%s (%d failures)\n", fails ? "FAIL" : "ok: t_android_texregion", fails);
    return fails != 0;
}
