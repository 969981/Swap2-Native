// The lookup hints of raw global memory's table (vka_draw.c gmem_map; dm/gfx/tools/vk_android_spv.py _cached_load_fn reads them): words 6 and 7 of table entry
// (chunk & (VKA_GMEM_MAP_ENTRIES - 1)), chunk = guest address >> 21, say where the search for an address of that 2 MiB chunk starts instead of the whole table's 13
// steps: word 6 = chunk << 13 | entry, the last entry that starts at or below the chunk's start (0: the empty entry, whose start is 0); word 7 = 1 << 31 | step, the
// first step of the binary search over the entries that start inside the chunk (0: none does, so the entry is the answer's only candidate). Every address of the chunk
// has its answer among them, so the search from there finds what the search of the whole table finds. No hint (words 0): a chunk no entry touches, one whose slot
// another chunk took, or one at 2^40 and above; the shader then searches the whole table. The words of unused entries are zero in a table with hints.
// Pure code, compiled into the host test too (dm/host/tests/t_gmem_hint.c). lo, hi: the entries' [start, end) in address order, entry i + 1 of the table
#pragma once
#include <stdint.h>
enum { GMEM_HINT_SHIFT = 21, GMEM_HINT_VALID = (int)0x80000000u };
// tab: entries of 8 words, words 6 and 7 of all of them zero before; nent: the table's entries, a power of two (8192); k: the entries used (1 .. k)
static inline void vka_gmem_hints(uint32_t *tab, uint32_t nent, const uint64_t *lo, const uint64_t *hi, int k) {
    int p = 0;   // the entries that start at or below the chunk's start (entry p of the table is the last of them, 0 none), as the chunks go up
    uint64_t last = ~0ull;
    for (int i = 0; i < k; i++) {
        if (hi[i] <= lo[i]) continue;
        for (uint64_t c = lo[i] >> GMEM_HINT_SHIFT; c <= (hi[i] - 1) >> GMEM_HINT_SHIFT; c++) {
            if (c == last) continue;   // (the chunk's first entry wrote it)
            last = c;
            if (c >= 1ull << 19) return;   // (addresses go up: the rest is above too)
            uint64_t cs = c << GMEM_HINT_SHIFT, ce = cs + (1ull << GMEM_HINT_SHIFT);
            while (p < k && lo[p] <= cs) p++;
            int q = p; while (q < k && lo[q] < ce) q++;
            uint32_t n = (uint32_t)(q - p), step = 0;
            if (n) { step = 1; while (step * 2 <= n) step *= 2; }
            if ((uint64_t)p + (step ? 2ull * step - 1 : 0) >= nent) continue;   // (a search that could leave the table: none)
            uint32_t *w = tab + (c & (nent - 1)) * 8 + 6;
            if (w[1]) continue;   // another chunk has the slot
            w[0] = (uint32_t)c << 13 | (uint32_t)p; w[1] = (uint32_t)GMEM_HINT_VALID | step;
        }
    }
}
