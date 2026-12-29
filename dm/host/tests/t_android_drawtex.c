// The pixels DrawTexture draws (dm/gfx/vk_android/vka_drawtexrect.h) and the row stride of a linear texture (dm/gfx/nvn/nvn_tex.c nvn_tex_linear_stride), on the Mac.
// Build: clang -I.. t_android_drawtex.c ../../gfx/nvn/nvn_tex.c
#include "../../gfx/nvn/nvn_tex.h"
#include "../../gfx/vk_android/vka_drawtexrect.h"
#include <stdio.h>
static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int is(const vkdt_rect *r, int x, int y, unsigned w, unsigned h) { return r->x == x && r->y == y && r->w == w && r->h == h; }
int main(void) {
    vkdt_rect r, sc = {100, 50, 200, 100};
    CHECK(vkdt_pixels(0, 0, 1920, 1080, NULL, 1920, 1080, &r) && is(&r, 0, 0, 1920, 1080), "the whole target");
    CHECK(vkdt_pixels(1920, 1080, 0, 0, NULL, 1920, 1080, &r) && is(&r, 0, 0, 1920, 1080), "corners the other way round");
    CHECK(vkdt_pixels(-10, -10, 5000, 5000, &sc, 1920, 1080, &r) && is(&r, 100, 50, 200, 100), "inside the scissor");
    CHECK(vkdt_pixels(0.5f, 0.49f, 2.5f, 2.51f, NULL, 8, 8, &r) && is(&r, 0, 0, 2, 3), "pixel centres: %d,%d %ux%u", r.x, r.y, r.w, r.h);
    CHECK(!vkdt_pixels(3, 3, 3.4f, 9, NULL, 8, 8, &r), "no pixel centre inside");
    CHECK(!vkdt_pixels(9, 0, 12, 4, NULL, 8, 8, &r) && !vkdt_pixels(0, 0, NAN, 4, NULL, 8, 8, &r), "outside the target, or not a number");
    CHECK(!vkdt_pixels(0, 0, 50, 50, &sc, 1920, 1080, &r), "outside the scissor");
    // The stride a linear texture is laid out with (GetStorageSize's rows): the builder's, else the row padded to 32 bytes, 128 for a linear render target
    const struct { int fmt, flags; uint32_t w, stride, want; const char *tag; } t[] = {
        {0x25, 0x10, 100, 0, 416, "RGBA8 100 wide"}, {0x25, 0x10, 100, 512, 512, "RGBA8 100 wide, stride 512"}, {0x25, 0x10, 64, 0, 256, "RGBA8 64 wide"},
        {0x25, 0x40, 16, 0, 128, "RGBA8 render target 16 wide"}, {0x1, 0x10, 33, 0, 64, "R8 33 wide"},
    };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        nvn_texdesc d = {.target = 1, .format = t[i].fmt, .flags = t[i].flags, .width = t[i].w, .height = 10, .depth = 1, .levels = 1, .stride = t[i].stride};
        nvn_texlayout L; nvn_tex_layout(&d, &L);
        CHECK(nvn_tex_linear_stride(&d) == t[i].want && L.size == (uint64_t)t[i].want * 10, "%s: %u bytes a row, %llu in all", t[i].tag, nvn_tex_linear_stride(&d), (unsigned long long)L.size);
    }
    printf("t_android_drawtex: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail != 0;
}
