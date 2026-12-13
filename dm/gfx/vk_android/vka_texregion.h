// WriteTexels region copies and band-granular re-uploads of tracked textures (vka_tex.c mtl_tex_write_region, reg_drain, upload_bands_tracked, img_edges_take /
// img_edges_clean): the decisions, pure (no Vulkan, no locking: the callers'), so dm/host/tests/t_android_texregion.c runs them on any host. Ported from Banana Native
// 818f6317 / 3ea0031f / 65b10898 / 62b528df (2026-11-09) and dd29c702 / 0455ee9d (#922, 2026-12-10), MIT; the soft-texture level mapping and the block alignment are ours.
#pragma once
#include <stddef.h>
#include <stdint.h>

// What a region write does to an image: copied into image level *il; nothing (a soft texture's left-out level: the image does not hold it, the storage the write went to
// does, and soft_whole reads it when a copy names that level); or the whole image uploaded again from its storage (anything a buffer-to-image copy of the raw bytes cannot
// take: a level the image does not hold for another reason, layers past its own, a rectangle outside the level, or one Vulkan's block alignment refuses)
enum { VKTR_COPY = 0, VKTR_SKIP = 1, VKTR_WHOLE = 2 };
// The image: its level 0 is texture level base (a soft or sparse texture leaves its finest levels out), w x h texels there; levels and layers its own; bw x bh the texel block
typedef struct { uint32_t base, levels, layers, w, h, bw, bh; uint8_t soft; } vktr_img;
// The region: texture level, first layer and how many, the texel rectangle
typedef struct { uint32_t level, layer, nlayers; int32_t x, y; uint32_t w, h; } vktr_reg;

static inline int vktr_plan(const vktr_img *m, const vktr_reg *r, uint32_t *il) {
    if (r->level < m->base) return m->soft ? VKTR_SKIP : VKTR_WHOLE;
    uint32_t l = r->level - m->base;
    if (l >= m->levels || l >= 32 || !r->nlayers || r->layer >= m->layers || r->nlayers > m->layers - r->layer) return VKTR_WHOLE;
    if (r->x < 0 || r->y < 0 || !r->w || !r->h || !m->bw || !m->bh) return VKTR_WHOLE;
    uint32_t lw = m->w >> l ? m->w >> l : 1, lh = m->h >> l ? m->h >> l : 1;
    uint64_t x1 = (uint64_t)(uint32_t)r->x + r->w, y1 = (uint64_t)(uint32_t)r->y + r->h;
    if (x1 > lw || y1 > lh) return VKTR_WHOLE;
    // (a block-compressed image: the offset a multiple of the block, the extent too unless it ends at the level's edge, VkBufferImageCopy's rules)
    if ((uint32_t)r->x % m->bw || (uint32_t)r->y % m->bh || (r->w % m->bw && x1 != lw) || (r->h % m->bh && y1 != lh)) return VKTR_WHOLE;
    *il = l;
    return VKTR_COPY;
}

// Two region writes into one image that touch the same texels (the same texture level and layer, overlapping rectangles): copies recorded in one submission need a
// barrier between them, a write-after-write between transfer commands has no order of its own (Banana Native 3ea0031f)
static inline int vktr_overlap(const vktr_reg *a, const vktr_reg *b) {
    if (a->level != b->level || a->layer >= b->layer + b->nlayers || b->layer >= a->layer + a->nlayers) return 0;
    return (int64_t)a->x < (int64_t)b->x + b->w && (int64_t)b->x < (int64_t)a->x + a->w && (int64_t)a->y < (int64_t)b->y + b->h && (int64_t)b->y < (int64_t)a->y + a->h;
}

// The storage [a, e) against the dirty tracker's blocks of pg bytes (a power of two): r[0] its bytes in the block it shares at its start, r[1] those in the block it shares
// at its end ([0, 0) when none), *ia..*ie the whole blocks between (empty when it lies within two blocks: then r[0] is all of it). A write beside it into a shared block
// marks the block written; its own bytes there tell whether it changed (Banana Native 818f6317 img_edges_take)
static inline void vktr_edges(uintptr_t a, uintptr_t e, uintptr_t pg, uintptr_t r[2][2], uintptr_t *ia, uintptr_t *ie) {
    uintptr_t lo = (a + pg - 1) & ~(pg - 1), hi = e & ~(pg - 1);
    if (hi <= lo) { r[0][0] = a; r[0][1] = e; r[1][0] = r[1][1] = 0; *ia = *ie = 0; return; }
    r[0][0] = a; r[0][1] = lo; r[1][0] = hi; r[1][1] = e; *ia = lo; *ie = hi;
}

// Band k of a level and layer of len bytes cut in bands of band_bytes (0: the whole level is one band): its offset and length (0 past the end)
static inline void vktr_band(uint64_t len, uint64_t band_bytes, uint32_t k, uint64_t *bo, uint64_t *bl) {
    if (!band_bytes) { *bo = 0; *bl = k ? 0 : len; return; }
    *bo = (uint64_t)k * band_bytes;
    *bl = *bo < len ? (len - *bo < band_bytes ? len - *bo : band_bytes) : 0;
}
// A run of written bands from band k (bst[k] set) of nb: the band past its end. It takes the written bands that follow while the run holds at most 16 MiB of texels (one
// band at least); without bands (banded 0) the whole level
static inline uint32_t vktr_run_end(const uint8_t *bst, uint32_t k, uint32_t nb, uint32_t band_rows, size_t pitch, int banded) {
    if (!banded) return nb;
    size_t one = (size_t)band_rows * pitch, maxrun = (size_t)16 << 20;
    if (maxrun < one) maxrun = one;
    uint32_t k1 = k + 1;
    while (k1 < nb && (size_t)(k1 + 1 - k) * one <= maxrun && bst[k1]) k1++;
    return k1;
}
