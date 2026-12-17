// Host unit test for dm/gfx/vk_android/vka_mipcopy.h:
// verifies GOB-layout packing plan, partial 32-bit word padding preservation against
// nvn_swizzle/nvn_deswizzle, unsupported layout rejection, and copy/park ownership rules.
#include "../../gfx/vk_android/vka_mipcopy.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, fails;
#define CHECK(cond, fmt, ...) do { checks++; if (!(cond)) { fails++; fprintf(stderr, "FAIL line %d: " fmt "\n", __LINE__, ##__VA_ARGS__); } } while (0)

static uint32_t mipd(uint32_t s, unsigned l) { s >>= l; return s ? s : 1u; }

static void test_pack_roundtrip(const char *name, const nvn_texdesc *d, uint32_t bpb) {
    nvn_texlayout L;
    nvn_tex_layout(d, &L);
    vka_mip_plan plan;
    CHECK(vka_mip_build_plan(d, &L, bpb, 1, 1, 0, 0, &plan), "%s: build_plan failed", name);
    if (!plan.levels) return;

    const uint8_t pad = 0xa5;
    uint8_t *dst = malloc(L.size), *oracle = malloc(L.size), *staging = malloc(plan.staging_size);
    uint8_t *lin = malloc((size_t)d->width * d->height * bpb), *unpacked = malloc((size_t)d->width * d->height * bpb);
    CHECK(dst && oracle && staging && lin && unpacked, "%s: alloc failed", name);
    if (!dst || !oracle || !staging || !lin || !unpacked) exit(1);

    memset(dst, pad, L.size);
    memset(oracle, pad, L.size);
    memset(staging, 0x5c, plan.staging_size);   // deliberate poison in unused linear row padding

    for (uint32_t l = 0; l < d->levels; l++) {
        uint32_t w = mipd(d->width, l), h = mipd(d->height, l), rb = w * bpb;
        uint32_t pitch = plan.lv[l].pitch_words * 4u;
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < rb; x++) {
                uint8_t v = (uint8_t)(37u * l + 13u * x + 7u * y + 1u);
                lin[(size_t)y * rb + x] = v;
                staging[plan.lv[l].staging_off + (size_t)y * pitch + x] = v;
            }
        }
        CHECK(!nvn_swizzle(d, l, 0, lin, rb, oracle), "%s: nvn_swizzle level %u failed", name, l);
    }

    vka_mip_pack_ref(&plan, (const uint32_t *)staging, (uint32_t *)dst);
    CHECK(!memcmp(dst, oracle, L.size), "%s: packed bytes or padding differ from nvn_swizzle oracle", name);

    // Unpack every level back from packed dst and verify texel bytes
    for (uint32_t l = 0; l < d->levels; l++) {
        uint32_t w = mipd(d->width, l), h = mipd(d->height, l), rb = w * bpb;
        CHECK(!nvn_deswizzle(d, l, 0, dst, unpacked, rb), "%s: deswizzle level %u failed", name, l);
        for (uint32_t y = 0; y < h; y++) {
            for (uint32_t x = 0; x < rb; x++) {
                uint8_t want = (uint8_t)(37u * l + 13u * x + 7u * y + 1u);
                if (unpacked[(size_t)y * rb + x] != want) {
                    CHECK(0, "%s: level %u (%u,%u) got %#x want %#x", name, l, x, y, unpacked[(size_t)y * rb + x], want);
                    goto next_lv;
                }
            }
        }
next_lv:;
    }

    free(unpacked); free(lin); free(staging); free(oracle); free(dst);
}

int main(void) {
    // 1. Zelda 260x260 RG8 9-mip minimally-tiled (Switch 2 GOB order): includes 65x65 (130-byte row) and 1x1 (2-byte row)
    {
        nvn_texdesc d = {.target = 1, .format = 0x0d, .flags = 0x200, .width = 260, .height = 260, .depth = 1, .levels = 9, .gob_order = 2};
        test_pack_roundtrip("Zelda 260x260 RG8 9-mip S2", &d, 2);
        d.gob_order = 1;
        test_pack_roundtrip("Zelda 260x260 RG8 9-mip X1", &d, 2);
    }
    // 2. Small minimally-tiled RG8 chains (16x16, 20x20, 9x9)
    {
        nvn_texdesc d = {.target = 1, .format = 0x0d, .flags = 0x200, .width = 20, .height = 20, .depth = 1, .levels = 5, .gob_order = 2};
        test_pack_roundtrip("Small 20x20 RG8 5-mip S2", &d, 2);
        d.width = 9; d.height = 9; d.levels = 4;
        test_pack_roundtrip("Odd 9x9 RG8 4-mip S2", &d, 2);
    }
    // 3. R8 (1-byte texels: valid = 1, 2, 3 partial-word tails!)
    {
        nvn_texdesc d = {.target = 1, .format = 0x01, .flags = 0x200, .width = 19, .height = 17, .depth = 1, .levels = 5, .gob_order = 2};
        test_pack_roundtrip("Odd 19x17 R8 5-mip S2", &d, 1);
        d.gob_order = 1;
        test_pack_roundtrip("Odd 19x17 R8 5-mip X1", &d, 1);
    }
    // 4. RGBA8 (4 bpb), RGBA16F (8 bpb), RGBA32F (16 bpb)
    {
        nvn_texdesc d4 = {.target = 1, .format = 0x25, .flags = 0, .width = 37, .height = 29, .depth = 1, .levels = 6, .gob_order = 2};
        test_pack_roundtrip("37x29 RGBA8 6-mip S2", &d4, 4);
        nvn_texdesc d8 = {.target = 1, .format = 0x2d, .flags = 0x200, .width = 18, .height = 14, .depth = 1, .levels = 5, .gob_order = 2};
        test_pack_roundtrip("18x14 RGBA16F 5-mip S2", &d8, 8);
        nvn_texdesc d16 = {.target = 1, .format = 0x30, .flags = 0x200, .width = 12, .height = 10, .depth = 1, .levels = 4, .gob_order = 2};
        test_pack_roundtrip("12x10 RGBA32F 4-mip S2", &d16, 16);
    }
    // 5. Unsupported layouts rejected
    {
        nvn_texdesc base = {.target = 1, .format = 0x0d, .flags = 0x200, .width = 16, .height = 16, .depth = 1, .levels = 5, .gob_order = 2};
        nvn_texlayout L; nvn_tex_layout(&base, &L); vka_mip_plan p;
        nvn_texdesc t = base; t.levels = 1; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "single-level rejected");
        t = base; t.flags = 0x10; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "linear rejected");
        t = base; t.flags = 0x40; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "linear RT rejected");
        t = base; t.flags = 0x20; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "sparse rejected");
        t = base; t.target = 4; t.depth = 2; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "2D array rejected");
        t = base; t.target = 2; t.depth = 4; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "3D rejected");
        t = base; t.samples = 4; nvn_tex_layout(&t, &L);
        CHECK(!vka_mip_build_plan(&t, &L, 2, 1, 1, 0, 0, &p), "MSAA rejected");
        nvn_tex_layout(&base, &L);
        CHECK(!vka_mip_build_plan(&base, &L, 2, 4, 4, 0, 0, &p), "compressed rejected");
        CHECK(!vka_mip_build_plan(&base, &L, 2, 1, 1, 3, 0, &p), "depth/stencil rejected");
        CHECK(!vka_mip_build_plan(&base, &L, 2, 1, 1, 0, 1, &p), "CPU-decoded BC rejected");
    }
    // 6. Decision rules: positive, partial, dead pool, ambiguous competing writer, newer GPU write, intervening CPU edit, parked image stale
    {
        CHECK(vka_mip_copy_decision(0x1000, 0x400, 0x1000, 0x400, 0, 0, 0, 0) == VKA_MIP_OK, "positive match");
        CHECK(vka_mip_copy_decision(0x1000, 0x200, 0x1000, 0x400, 0, 0, 0, 0) == VKA_MIP_PARTIAL, "partial len rejected");
        CHECK(vka_mip_copy_decision(0x1100, 0x300, 0x1000, 0x400, 0, 0, 0, 0) == VKA_MIP_PARTIAL, "partial start rejected");
        CHECK(vka_mip_copy_decision(0x1000, 0x400, 0x1000, 0x400, 1, 0, 0, 0) == VKA_MIP_POOL_DEAD, "recycled pool rejected");
        CHECK(vka_mip_copy_decision(0x1000, 0x400, 0x1000, 0x400, 0, 1, 0, 0) == VKA_MIP_AMBIGUOUS, "ambiguous competing writer rejected");
        CHECK(vka_mip_copy_decision(0x1000, 0x400, 0x1000, 0x400, 0, 0, 1, 0) == VKA_MIP_NEWER_GPU_WRITE, "newer GPU write rejected");
        CHECK(vka_mip_copy_decision(0x1000, 0x400, 0x1000, 0x400, 0, 0, 0, 1) == VKA_MIP_CPU_EDITED, "intervening CPU edit rejected");

        // Parked image staleness
        CHECK(!vka_mip_parked_stale(1, 1, 1, 10, 0, 12, 1), "live image is not parked");
        CHECK(!vka_mip_parked_stale(0, 0, 1, 10, 0, 12, 1), "non-gpu_owned not parked stale");
        CHECK(vka_mip_parked_stale(0, 1, 1, 0, 0, 12, 0), "parked image with cpuw_marked is stale");
        CHECK(!vka_mip_parked_stale(0, 1, 0, 10, 0, 9, 1), "parked image before wb_fence done is not stale yet");
        CHECK(!vka_mip_parked_stale(0, 1, 0, 10, 1, 12, 1), "parked image with wb_pending is not stale");
        CHECK(!vka_mip_parked_stale(0, 1, 0, 10, 0, 12, 0), "parked image without CPU edit is reusable");
        CHECK(vka_mip_parked_stale(0, 1, 0, 10, 0, 12, 1), "parked image edited by CPU after wb_fence is stale");

        // Range overlap overflow safety
        CHECK(vka_mip_range_overlaps(0x1000, 0x400, 0x13ff, 1), "overlap tail");
        CHECK(!vka_mip_range_overlaps(0x1000, 0x400, 0x1400, 0x100), "adjacent no overlap");
        CHECK(vka_mip_range_overlaps(UINT64_MAX - 10, 20, UINT64_MAX - 5, 5), "overflow-safe overlap");
    }

    printf("t_android_mipcopy: %s (%d/%d checks passed)\n", fails ? "FAILED" : "ok", checks - fails, checks);
    return fails ? 1 : 0;
}
