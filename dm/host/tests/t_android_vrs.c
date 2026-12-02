// vka_vrs.h: NVN2's shading rate palettes as attachment texels of VK_KHR_fragment_shading_rate
#include "../../gfx/vk_android/vka_vrs.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c) do { if (!(c)) { printf("t_android_vrs: FAILED at line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

int main(void) {
    for (int r = -1; r <= 5; r++) CHECK(vrs_rate(r) == 0);          // culled, finer than a pixel, one a pixel
    CHECK(vrs_rate(6) == 4 && vrs_rate(7) == 1);                    // 2x1: log2 w 1; 1x2: log2 h 1
    CHECK(vrs_rate(8) == 5 && vrs_rate(9) == 9 && vrs_rate(10) == 6 && vrs_rate(11) == 10);
    CHECK(vrs_rate(12) == 0 && vrs_rate(0x7fffffff) == 0);          // unknown values
    uint32_t o[2];
    int32_t full[16]; for (int i = 0; i < 16; i++) full[i] = 5;
    CHECK(!vrs_palette(full, 16, o) && !o[0] && !o[1]);             // nothing coarser: no attachment
    int32_t p[16] = {5, 8, 6, 7, 5, 5, 5, 11, 9, 5, 5, 5, 5, 5, 5, 10};
    CHECK(vrs_palette(p, 16, o) && o[0] == 0xa0001450u && o[1] == 0x60000009u);
    CHECK(vrs_palette(p, 2, o) && o[0] == 0x50 && !o[1]);           // entries past the count: one a pixel
    CHECK(!vrs_palette(p, 0, o) && !vrs_palette(p, 1, o));
    CHECK(vrs_palette(p, 99, o) && o[1] == 0x60000009u);            // 16 entries at most
    printf("t_android_vrs: ok\n");
    return 0;
}
