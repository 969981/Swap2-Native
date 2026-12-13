#include "../vk_android/vka_prim_restart.h"
#include <assert.h>
#include <string.h>

int main(void) {
    // A marker outside the index type's range: the original buffer, whole triangles only (Banana Native #927 c984a803, MIT)
    assert(vka_tri_list_plain_count(8, UINT32_MAX, UINT16_MAX) == 6);
    assert(vka_tri_list_plain_count(8, UINT16_MAX, UINT16_MAX) == 0);
    assert(vka_tri_list_plain_count(8, UINT32_MAX, UINT32_MAX) == 0);
    assert(vka_tri_list_plain_count(8, 256, UINT8_MAX) == 6);
    assert(vka_tri_list_plain_count(2, UINT32_MAX, UINT16_MAX) == 0);
    uint32_t indices[] = {99, 8, 99, 1, 2, 3, 10, 11, 99, 99, 5, 6, 7, 12, 13, 14, 15};
    const uint32_t expected[] = {1, 2, 3, 5, 6, 7, 12, 13, 14};
    assert(vka_tri_list_restart(indices, sizeof indices / sizeof *indices, 99) == sizeof expected / sizeof *expected);
    assert(!memcmp(indices, expected, sizeof expected));
    uint32_t uninterrupted[] = {65535, 2, 3};
    assert(vka_tri_list_restart(uninterrupted, 3, UINT32_MAX) == 3 && uninterrupted[0] == 65535);
    uint32_t short_runs[] = {1, 255, 2, 3, 255, 4};
    assert(vka_tri_list_restart(short_runs, 6, 255) == 0);
    // Runs longer than the four-index scan, a marker inside a block and at the end
    uint32_t long_runs[] = {0, 1, 2, 3, 99, 4, 5, 6, 7, 8, 9, 10, 11, 99, 12, 13, 14};
    const uint32_t long_expected[] = {0, 1, 2, 4, 5, 6, 7, 8, 9, 12, 13, 14};
    assert(vka_tri_list_restart(long_runs, sizeof long_runs / sizeof *long_runs, 99) == sizeof long_expected / sizeof *long_expected);
    assert(!memcmp(long_runs, long_expected, sizeof long_expected));
    uint32_t tail_marker[] = {0, 1, 2, 3, 4, 5, 99};
    assert(vka_tri_list_restart(tail_marker, 7, 99) == 6 && tail_marker[5] == 5);
    // The same answers as the index-by-index compaction it replaced, over generated lists
    uint32_t seed = 1;
    for (int t = 0; t < 2000; t++) {
        uint32_t a[64], b[64], n = (uint32_t)(t % 64), end = 0, w = 0;
        for (uint32_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; a[i] = (seed >> 16) % 7 == 0 ? 7u : (seed >> 8) & 0xff; b[i] = a[i]; }
        for (uint32_t i = 0; i < n; i++) { if (b[i] == 7u) w = end; else { b[w++] = b[i]; if (w - end == 3) end = w; } }
        assert(vka_tri_list_restart(a, n, 7u) == end && !memcmp(a, b, end * sizeof *a));
    }
    return 0;
}
