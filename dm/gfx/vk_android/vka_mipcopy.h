// Pure C layout planning, host reference packing and ownership rules for GPU-written
// tiled 2D color mip chains copied through guest pool memory or published for CPU reads.
// Free of Vulkan headers so host unit tests (dm/host/tests/t_android_mipcopy.c) exercise
// the exact same geometry, padding preservation and rejection logic as vka_tex.c.
// Independent MIT implementation; motivated by Asterwake v1.3.3/v1.3.4 findings.
#ifndef VKA_MIPCOPY_H
#define VKA_MIPCOPY_H

#include <stdint.h>
#include <stddef.h>
#include "../tex/nvn_deswizzle.h"

enum { VKA_MIP_MAX_LEVELS = 16, VKA_MIP_MAX_BYTES = 256u << 20 };

typedef struct {
    uint32_t w, h;
    uint32_t row_bytes;    // valid texel bytes per row (w * bpb)
    uint32_t row_texels;   // VkBufferImageCopy.bufferRowLength (row_texels * bpb is 4-byte aligned)
    uint32_t pitch_words;  // uint32_t stride per row in linear staging buffer
    uint32_t gobs_x;       // GOB columns laid out for this level
    uint32_t tile_h;       // log2(block height in GOBs)
    uint32_t staging_off;  // byte offset of this level in linear staging buffer (16-byte aligned)
    uint32_t dst_off;      // byte offset of this level in block-linear storage (4-byte aligned)
} vka_mip_level;

typedef struct {
    uint32_t levels, bpb, switch2;
    uint32_t dst_size;      // total block-linear storage size (L->size)
    uint32_t staging_size;  // total linear staging bytes across all levels (16-byte aligned)
    vka_mip_level lv[VKA_MIP_MAX_LEVELS];
} vka_mip_plan;

// Push constant block matching dm/gfx/vk_android/selftest/gobpack.comp
typedef struct {
    uint32_t src_word_base;
    uint32_t src_pitch_words;
    uint32_t dst_byte_base;
    uint32_t row_bytes;
    uint32_t rows;
    uint32_t gobs_x;
    uint32_t tile_h;
    uint32_t switch2;
    uint32_t dst_size_words;
} vka_gobpack_pc;

static inline int vka_mip_range_overlaps(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) {
    if (!an || !bn) return 0;
    if (an > UINT64_MAX - a) an = UINT64_MAX - a;
    if (bn > UINT64_MAX - b) bn = UINT64_MAX - b;
    return a < b + bn && b < a + an;
}

// Validate a tiled 2D uncompressed color mip chain and compute its per-level linear staging
// and block-linear packing plan. Returns 1 on success, 0 if unsupported.
static inline int vka_mip_build_plan(const nvn_texdesc *d, const nvn_texlayout *L,
                                     uint32_t bpb, int bw, int bh, int kind, int dec,
                                     vka_mip_plan *out) {
    if (!d || !L || !out) return 0;
    if (d->target != 1) return 0;                                    // NVN_TEXTURE_TARGET_2D only
    if (d->flags & (0x10u | 0x40u | 0x20u)) return 0;                // reject LINEAR, LINEAR_RT, SPARSE
    if (d->samples > 1 || (d->depth != 0 && d->depth != 1) || L->layers != 1) return 0;
    if (d->levels < 2 || d->levels > VKA_MIP_MAX_LEVELS) return 0;
    if (kind != 0 || bw != 1 || bh != 1 || dec) return 0;            // uncompressed color only
    if (bpb != 1 && bpb != 2 && bpb != 4 && bpb != 8 && bpb != 16) return 0;
    if (L->size < 4 || (L->size & 3) || L->size > VKA_MIP_MAX_BYTES) return 0;

    out->levels = d->levels;
    out->bpb = bpb;
    out->switch2 = nvn_gob_order(d) ? 1u : 0u;
    out->dst_size = (uint32_t)L->size;

    uint64_t stag = 0;
    uint32_t texel_align = bpb < 4u ? (4u / bpb) : 1u;
    for (uint32_t l = 0; l < d->levels; l++) {
        uint32_t row_bytes = 0, rows = 0, slices = 0, gbpb = 0;
        uint64_t base = 0;
        unsigned th = 0, td = 0;
        if (nvn_deswizzle_geom(d, l, 0, &row_bytes, &rows, &slices, &base, &th, &td, &gbpb)) return 0;
        if (slices != 1 || td != 0 || gbpb != bpb || !row_bytes || !rows) return 0;
        if ((base & 3) || base >= L->size) return 0;

        uint32_t mw = d->width >> l ? d->width >> l : 1u;
        uint32_t mh = d->height >> l ? d->height >> l : 1u;
        if (row_bytes != mw * bpb || rows != mh) return 0;

        uint32_t lb = nvn_tex_level_gobs(d, l) * 64u;
        if (lb < row_bytes) lb = row_bytes;
        uint32_t gobs_x = (lb + 63u) / 64u;
        uint32_t block_h_rows = 8u << th;
        uint64_t blocks_y = ((uint64_t)rows + block_h_rows - 1u) / block_h_rows;
        uint64_t level_bytes = blocks_y * (uint64_t)gobs_x * (512ull << th);
        if (level_bytes > L->size - base) return 0;

        uint32_t row_texels = (mw + texel_align - 1u) & ~(texel_align - 1u);
        uint32_t pitch_bytes = row_texels * bpb;
        if ((pitch_bytes & 3u) || pitch_bytes < row_bytes) return 0;
        uint64_t lin_bytes = (uint64_t)pitch_bytes * mh;
        stag = (stag + 15ull) & ~15ull;
        if (lin_bytes > VKA_MIP_MAX_BYTES || stag > VKA_MIP_MAX_BYTES - lin_bytes) return 0;

        out->lv[l] = (vka_mip_level){
            .w = mw, .h = mh,
            .row_bytes = row_bytes,
            .row_texels = row_texels,
            .pitch_words = pitch_bytes >> 2u,
            .gobs_x = gobs_x,
            .tile_h = th,
            .staging_off = (uint32_t)stag,
            .dst_off = (uint32_t)base,
        };
        stag += lin_bytes;
    }
    stag = (stag + 15ull) & ~15ull;
    if (!stag || stag > VKA_MIP_MAX_BYTES) return 0;
    out->staging_size = (uint32_t)stag;
    return 1;
}

// Host reference matching gobpack.comp word-for-word, including partial-word padding preservation.
static inline void vka_mip_pack_level_ref(const vka_gobpack_pc *pc, const uint32_t *src_words, uint32_t *dst_words) {
    uint32_t words_x = (pc->row_bytes + 3u) >> 2u;
    uint32_t block_bytes = 512u << pc->tile_h;
    uint32_t block_row_h = 8u << pc->tile_h;
    for (uint32_t y = 0; y < pc->rows; y++) {
        uint32_t block_y = y / block_row_h;
        uint32_t in_block_y = y & (block_row_h - 1u);
        uint32_t gob_y = in_block_y >> 3u;
        uint32_t y_in_gob = y & 7u;
        for (uint32_t wx = 0; wx < words_x; wx++) {
            uint32_t x = wx * 4u;
            uint32_t block_x = x >> 6u;
            uint32_t x_in_gob = x & 63u;
            uint32_t goff;
            if (pc->switch2) {
                goff = ((x_in_gob >> 5u) << 8u)
                     + ((y_in_gob >> 2u) << 7u)
                     + (((x_in_gob >> 4u) & 1u) << 6u)
                     + (((y_in_gob >> 1u) & 1u) << 5u)
                     + ((y_in_gob & 1u) << 4u)
                     + (x_in_gob & 15u);
            } else {
                goff = ((x_in_gob >> 5u) << 8u)
                     + ((y_in_gob >> 1u) << 6u)
                     + (((x_in_gob >> 4u) & 1u) << 5u)
                     + ((y_in_gob & 1u) << 4u)
                     + (x_in_gob & 15u);
            }
            uint32_t dst_byte = pc->dst_byte_base
                              + block_y * pc->gobs_x * block_bytes
                              + block_x * block_bytes
                              + gob_y * 512u
                              + goff;
            uint32_t dst_wi = dst_byte >> 2u;
            if (dst_wi >= pc->dst_size_words) continue;
            uint32_t src_word = src_words[pc->src_word_base + y * pc->src_pitch_words + wx];
            uint32_t valid = pc->row_bytes - x;
            if (valid >= 4u) {
                dst_words[dst_wi] = src_word;
            } else {
                uint32_t mask = (1u << (valid * 8u)) - 1u;
                dst_words[dst_wi] = (dst_words[dst_wi] & ~mask) | (src_word & mask);
            }
        }
    }
}

static inline void vka_mip_pack_ref(const vka_mip_plan *p, const uint32_t *src_words, uint32_t *dst_words) {
    uint32_t dst_size_words = p->dst_size >> 2u;
    for (uint32_t l = 0; l < p->levels; l++) {
        const vka_mip_level *lv = &p->lv[l];
        vka_gobpack_pc pc = {
            .src_word_base = lv->staging_off >> 2u,
            .src_pitch_words = lv->pitch_words,
            .dst_byte_base = lv->dst_off,
            .row_bytes = lv->row_bytes,
            .rows = lv->h,
            .gobs_x = lv->gobs_x,
            .tile_h = lv->tile_h,
            .switch2 = p->switch2,
            .dst_size_words = dst_size_words,
        };
        vka_mip_pack_level_ref(&pc, src_words, dst_words);
    }
}

// Decision rule for accepting an explicit GPU buffer copy from a tiled GPU-written mip chain.
// Rejects partial ranges, dead/recycled pool generations, ambiguous competing GPU writers,
// newer GPU buffer writes over the source, and intervening CPU edits after publication.
enum {
    VKA_MIP_OK = 0,
    VKA_MIP_PARTIAL = 1,
    VKA_MIP_POOL_DEAD = 2,
    VKA_MIP_AMBIGUOUS = 3,
    VKA_MIP_NEWER_GPU_WRITE = 4,
    VKA_MIP_CPU_EDITED = 5,
};

static inline int vka_mip_copy_decision(uint64_t copy_src, uint64_t copy_len,
                                        uint64_t img_addr, uint64_t img_size,
                                        int pool_dead, int competing_gpu_writer,
                                        int newer_gpu_write, int intervening_cpu_edit) {
    if (pool_dead) return VKA_MIP_POOL_DEAD;
    if (copy_src != img_addr || copy_len != img_size) return VKA_MIP_PARTIAL;
    if (competing_gpu_writer) return VKA_MIP_AMBIGUOUS;
    if (newer_gpu_write) return VKA_MIP_NEWER_GPU_WRITE;
    if (intervening_cpu_edit) return VKA_MIP_CPU_EDITED;
    return VKA_MIP_OK;
}

// Whether a parked GPU-written image must be discarded instead of revived because the CPU
// edited its storage after publication (or marked the new texture object CPU-written).
static inline int vka_mip_parked_stale(int refs, int gpu_owned, int cpuw_marked,
                                       uint64_t wb_fence, int wb_pending, uint64_t done,
                                       int cpu_dirty_since_stamp) {
    if (refs != 0 || !gpu_owned) return 0;
    if (cpuw_marked) return 1;
    return wb_fence && !wb_pending && done >= wb_fence && cpu_dirty_since_stamp;
}

#endif
