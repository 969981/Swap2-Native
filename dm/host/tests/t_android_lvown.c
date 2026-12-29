// vka_lvown.h: a texture whose small levels the GPU copied from another image and whose large ones are written into its storage takes both
#include <stdio.h>
#include "../../gfx/vk_android/vka_lvown.h"
static int fails, checks;
#define CHECK(c, s) do { checks++; if (!(c)) { fails++; printf("FAIL %s\n", s); } } while (0)
int main(void) {
    vlo_t o = {0}; uint32_t a, b;
    CHECK(!vlo_follows(0), "an image no copy wrote has no levels of its own");
    for (int l = 4; l < 11; l++) vlo_wrote(&o, l, 20);   // the resident tail, copied from the texture's smaller version
    CHECK(vlo_takes(&o, 0, 5) && vlo_takes(&o, 3, 30), "a level no copy wrote takes the storage's writes, before or after the copies");
    CHECK(!vlo_takes(&o, 4, 19), "a write recorded before the copy does not replace it");
    CHECK(vlo_takes(&o, 4, 20), "one recorded after the copy does");
    CHECK(vlo_storage(&o, 3) && !vlo_storage(&o, 4) && !vlo_storage(&o, 16), "the CPU's writes go into the levels no copy wrote");
    CHECK(vlo_any_storage(&o, 11), "the large levels are the storage's");
    { vlo_t c = {0}; vlo_wrote(&c, 0, 1); vlo_wrote(&c, 1, 2); CHECK(!vlo_any_storage(&c, 2) && vlo_any_storage(&c, 3), "none when every level was copied"); }
    CHECK(!vlo_takes(&o, 16, 99), "no level past the table");
    vlo_wrote(&o, -1, 40);
    CHECK(!vlo_follows(&o) && !vlo_takes(&o, 0, 50) && !vlo_storage(&o, 0), "after a draw, clear or store the content is the GPU's whole");
    // a level of 8 bands of 0x4000 bytes at 0x10000
    CHECK(vlo_bands(0x10000, 0x20000, 0x4000, 8, 0x10000, 0x30000, &a, &b) && a == 0 && b == 8, "a write over the level: every band");
    CHECK(vlo_bands(0x10000, 0x20000, 0x4000, 8, 0x17000, 0x19000, &a, &b) && a == 1 && b == 3, "a part: the bands it touches");
    CHECK(vlo_bands(0x10000, 0x20000, 0x4000, 8, 0, 0x10001, &a, &b) && a == 0 && b == 1, "a write that ends in the first band");
    CHECK(!vlo_bands(0x10000, 0x20000, 0x4000, 8, 0, 0x10000, &a, &b) && !vlo_bands(0x10000, 0x20000, 0x4000, 8, 0x30000, 0x40000, &a, &b), "beside the level: none");
    CHECK(vlo_bands(0x10000, 0x20000, 0x4000, 5, 0x10000, 0x30000, &a, &b) && a == 0 && b == 5, "bands of padding are left out");
    CHECK(!vlo_bands(0x10000, 0x20000, 0x4000, 5, 0x28000, 0x30000, &a, &b), "a write over the padding alone: none");
    CHECK(vlo_bands(0x10000, 0x20000, 0, 1, 0x20000, 0x20010, &a, &b) && a == 0 && b == 1, "a level without bands is uploaded whole");
    printf("t_android_lvown: %d checks, %s\n", checks, fails ? "FAILED" : "ok");
    return fails != 0;
}
