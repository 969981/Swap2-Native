// How the Android replay makes a texture-to-texture copy (dm/gfx/vk_android/vka_t2tpath.h, after Banana Native a4a64a03): a plain copy, a blit, or a drawn depth copy
// where the driver has no blit for the formats (the Adreno 830's system driver has no BLIT_DST for its depth formats). Build: clang -I.. t_android_t2tpath.c
#include "../../gfx/vk_android/vka_t2tpath.h"
#include <stdio.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void) {
    // exact copies are copies whatever the formats' features
    CHECK(vka_t2t_path(1, 3, 3, 0, 0, 0, 0) == VKA_T2T_COPY, "an exact depth copy without blit features is a copy");
    CHECK(vka_t2t_path(1, 1, 1, 1, 1, 0, 0) == VKA_T2T_COPY, "an exact integer, compressed, multisampled copy is a copy");
    // a scaled copy with both blit features is a blit (colour and depth)
    CHECK(vka_t2t_path(0, 0, 0, 0, 0, 1, 1) == VKA_T2T_BLIT, "scaled colour with blit features");
    CHECK(vka_t2t_path(0, 3, 3, 0, 0, 1, 1) == VKA_T2T_BLIT, "scaled depth with blit features");
    CHECK(vka_t2t_path(0, 5, 5, 0, 0, 1, 1) == VKA_T2T_BLIT, "scaled depth-stencil with blit features");
    // no blit destination (or source): a depth destination is drawn, the others are not done
    CHECK(vka_t2t_path(0, 3, 3, 0, 0, 1, 0) == VKA_T2T_DEPTH_DRAW, "depth without BLIT_DST is drawn");
    CHECK(vka_t2t_path(0, 3, 3, 0, 0, 0, 1) == VKA_T2T_DEPTH_DRAW, "depth without BLIT_SRC is drawn");
    CHECK(vka_t2t_path(0, 5, 5, 0, 0, 1, 0) == VKA_T2T_NONE, "depth-stencil without BLIT_DST is not done (no stencil from a fragment shader)");
    CHECK(vka_t2t_path(0, 4, 4, 0, 0, 1, 0) == VKA_T2T_NONE, "stencil without BLIT_DST is not done");
    CHECK(vka_t2t_path(0, 0, 0, 0, 0, 1, 0) == VKA_T2T_NONE, "colour without BLIT_DST is not done (rather than an invalid blit)");
    // what never blits
    for (int k = 1; k <= 2; k++) CHECK(vka_t2t_path(0, k, k, 0, 0, 1, 1) == VKA_T2T_NONE, "integer kind %d is not blitted", k);
    CHECK(vka_t2t_path(0, 0, 3, 0, 0, 1, 1) == VKA_T2T_NONE, "colour into depth is not done");
    CHECK(vka_t2t_path(0, 3, 5, 0, 0, 1, 1) == VKA_T2T_NONE, "depth into depth-stencil is not done");
    CHECK(vka_t2t_path(0, 0, 0, 1, 0, 1, 1) == VKA_T2T_NONE, "compressed is not blitted");
    CHECK(vka_t2t_path(0, 3, 3, 0, 1, 1, 0) == VKA_T2T_NONE, "multisampled depth is not drawn");
    // a plain copy's region cut to both levels
    uint32_t w = 0, h = 0;
    CHECK(vka_t2t_clamp(0, 0, 0, 0, 1920, 1080, 960, 540, 960, 540, &w, &h) && w == 960 && h == 540, "past both levels: cut to 960x540 (%ux%u)", w, h);
    CHECK(vka_t2t_clamp(0, 0, 0, 0, 1920, 1080, 1920, 1080, 480, 270, &w, &h) && w == 480 && h == 270, "past the destination: cut to 480x270 (%ux%u)", w, h);
    CHECK(vka_t2t_clamp(100, 50, 200, 100, 500, 400, 400, 300, 600, 400, &w, &h) && w == 300 && h == 250, "an offset copy: what is left of the source (%ux%u)", w, h);
    CHECK(vka_t2t_clamp(0, 0, 0, 0, 64, 64, 64, 64, 64, 64, &w, &h) && w == 64 && h == 64, "a region inside both stays (%ux%u)", w, h);
    CHECK(!vka_t2t_clamp(960, 0, 0, 0, 100, 100, 960, 540, 960, 540, &w, &h), "an offset past the source");
    CHECK(!vka_t2t_clamp(-1, 0, 0, 0, 100, 100, 960, 540, 960, 540, &w, &h), "a negative offset");
    CHECK(!vka_t2t_clamp(0, 0, 0, 0, 0, 100, 960, 540, 960, 540, &w, &h), "no width");
    // a block-compressed copy's extent in each image: whole blocks, or the rest of a level whose edge block is partial
    CHECK(vka_t2t_block_extent(0, 1020, 1020, 8) == 1020, "the source copy ends at its level's right edge");
    CHECK(vka_t2t_block_extent(0, 1020, 1024, 8) == 1024, "the same blocks inside the destination level are whole");
    CHECK(vka_t2t_block_extent(0, 358, 358, 8) == 358 && vka_t2t_block_extent(0, 358, 1024, 8) == 360, "source and destination heights differ at the edge");
    CHECK(vka_t2t_block_extent(16, 7, 23, 8) == 7 && vka_t2t_block_extent(16, 7, 40, 8) == 8, "the padding takes the room after the offset");
    CHECK(!vka_t2t_block_extent(4, 8, 24, 8) && !vka_t2t_block_extent(16, 9, 24, 8), "an offset inside a block, and a region past the level");
    // staging alignment: a multiple of the texel block and of 16
    CHECK(vka_t2t_scratch_align(1) == 16 && vka_t2t_scratch_align(4) == 16 && vka_t2t_scratch_align(8) == 16 && vka_t2t_scratch_align(16) == 16, "power-of-two texels: 16");
    CHECK(vka_t2t_scratch_align(12) == 48 && vka_t2t_scratch_align(6) == 48 && vka_t2t_scratch_align(3) == 48, "RGB texels: 48");
    printf("t_android_t2tpath: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
