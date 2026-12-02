// NVN2's shading rate palettes in Vulkan's terms (vka_vrs.c, dm/host/tests/t_android_vrs.c): pure, no Vulkan types
#pragma once
#include <stdint.h>
// A rate of the hardware (0 culls, 1-4 several a pixel, 5 one a pixel, 6 2x1, 7 1x2, 8 2x2, 9 4x2, 10 2x4, 11 4x4) as an attachment texel of VK_KHR_fragment_shading_rate:
// log2 of the fragment's width << 2 | log2 of its height. What is not coarser than a pixel, and an unknown value, is 0 (one a pixel)
static inline uint32_t vrs_rate(int32_t r) {
    static const uint8_t t[12] = {0, 0, 0, 0, 0, 0, 1 << 2, 1, 1 << 2 | 1, 2 << 2 | 1, 1 << 2 | 2, 2 << 2 | 2};
    return r >= 0 && r < 12 ? t[r] : 0;
}
// n entries of a palette packed 4 bits each (entries past n: one a pixel); 1 when one is coarser than a pixel
static inline int vrs_palette(const int32_t *p, int n, uint32_t out[2]) {
    out[0] = out[1] = 0; int coarse = 0;
    for (int i = 0; i < n && i < 16; i++) { uint32_t v = vrs_rate(p[i]); out[i >> 3] |= v << ((i & 7) * 4); coarse |= v != 0; }
    return coarse;
}
