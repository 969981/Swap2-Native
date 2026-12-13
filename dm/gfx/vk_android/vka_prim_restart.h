#pragma once
#include <stdint.h>
#include <string.h>

// The replay compares zero-extended indices with the full restart marker. A marker outside the index type's range (0xffffffff with 16-bit indices) cannot match,
// so the draw needs only its complete triangles: the original index buffer, with any incomplete last triangle left out (0: the marker can match, compact instead).
// From Banana Native #927 c984a803 (MIT)
static inline uint32_t vka_tri_list_plain_count(uint32_t count, uint32_t marker, uint32_t max_index) {
    return marker > max_index ? count - count % 3 : 0;
}

// A restart discards the incomplete primitive at the end of each run.
// Compact in place to preserve the assembled triangles without Vulkan list restart. Most runs are long: they are scanned four indices at a time, and a run of
// complete triangles is moved only when earlier removals changed its place (Banana Native #927 c984a803, MIT)
static inline uint32_t vka_tri_list_restart(uint32_t *indices, uint32_t count, uint32_t marker) {
    uint32_t read = 0, write = 0;
    while (read < count) {
        uint32_t start = read;
        while (count - read >= 4) {
            unsigned matches = (indices[read] == marker) + (indices[read + 1] == marker) + (indices[read + 2] == marker) + (indices[read + 3] == marker);
            if (matches) break;
            read += 4;
        }
        while (read < count && indices[read] != marker) read++;
        uint32_t length = read - start;
        length -= length % 3;
        if (length && write != start) memmove(indices + write, indices + start, (size_t)length * sizeof *indices);
        write += length;
        if (read < count) read++;   // (the marker)
    }
    return write;
}
