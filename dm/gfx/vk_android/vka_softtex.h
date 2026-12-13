// Soft textures (vka_tex.c "Soft textures", DM_VK_TEX_SOFT; the idea from Asterwake 1.0.12, GPL-3.0: our own code): a large packaged block-compressed texture's image leaves
// out its finest levels, the way a sparse texture's image starts at its finest mapped level (vka_img.base). Free of Vulkan so the Mac's unit test
// (dm/host/tests/t_android_softtex.c) can check it: which textures qualify, how many levels go, texture levels in a view as the image's, and the set of storages a copy
// made whole again (their later textures stay whole)
#ifndef VKA_SOFTTEX_H
#define VKA_SOFTTEX_H
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

// What qualifies, as vka_tex.c's caller sees the texture: its first content from guest storage (ST_TRACK / ST_FILL) with a packaged layout (nvnTextureBuilderSetPackagedTextureLayout:
// an asset the game loaded, never something the GPU writes), block-compressed (blocks 2 or more texels wide), 2D or a 2D array, single-sampled, not linear, not in a sparse pool,
// not GPU-written by its flags (a shader image; compressible counts only for an uncompressed format, vka_tex.c soft_base), at least VKST_MIN_LEVELS levels, the long side at least VKST_MIN_LONG texels and the short one VKST_MIN_SHORT
enum { VKST_MIN_LEVELS = 3, VKST_MIN_LONG = 512, VKST_MIN_SHORT = 256, VKST_MAX_DROP = 3 };
typedef struct {
    int from_storage;      // first content from guest storage (ST_TRACK / ST_FILL)
    int packaged;          // a packaged layout (tex_t.has_layout)
    uint32_t block_w;      // the format's block width in texels (1: uncompressed)
    int is_2d;             // NVN target 2D or 2D array
    uint32_t samples, levels, w, h;
    int linear, sparse_pool, gpu_flags;   // LINEAR / LINEAR_RENDER_TARGET; a sparse virtual pool's; IMAGE (COMPRESSIBLE only when uncompressed)
} vkst_tex;
static inline int vkst_candidate(const vkst_tex *t) {
    uint32_t lo = t->w < t->h ? t->w : t->h, hi = t->w < t->h ? t->h : t->w;
    return t->from_storage && t->packaged && t->block_w >= 2 && t->is_2d && t->samples <= 1 && !t->linear && !t->sparse_pool && !t->gpu_flags
        && t->levels >= VKST_MIN_LEVELS && hi >= VKST_MIN_LONG && lo >= VKST_MIN_SHORT;
}
// The finest levels left out: want (DM_VK_TEX_SOFT_LEVELS, clamped to 1..VKST_MAX_DROP) but never fewer than 2 levels left in the image; 0 when nothing can go
static inline uint32_t vkst_levels(int want, uint32_t levels) {
    uint32_t w = want < 1 ? 1 : want > VKST_MAX_DROP ? VKST_MAX_DROP : (uint32_t)want;
    if (levels < VKST_MIN_LEVELS) return 0;
    return w > levels - 2 ? levels - 2 : w;
}
// A view's texture levels [*l0, *l0 + *nl) as levels of an image that starts at texture level base: a start among the left-out levels starts at the image's level 0 (the
// finest it has) with the levels that were left out taken off its count (at least 1). Returns 1 when the start was a left-out level
static inline int vkst_view(uint32_t base, uint32_t *l0, uint32_t *nl) {
    if (*l0 < base) { uint32_t cut = base - *l0; *nl = *nl > cut ? *nl - cut : 1; *l0 = 0; return 1; }
    *l0 -= base; return 0;
}

// The storages whose soft image a copy made whole again (vka_tex.c soft_whole): a texture made later over one of them is whole from the start. Open addressing on the
// storage address (never 0), grown at three quarters full; a failed growth keeps the table as it is (the address then not recorded: a later texture there is soft again)
typedef struct { uint64_t *k; uint32_t cap, n; } vkst_set;
static inline uint64_t vkst_mix(uint64_t a) { a ^= a >> 33; a *= 0xff51afd7ed558ccdull; a ^= a >> 33; return a; }
static inline int vkst_has(const vkst_set *s, uint64_t a) {
    if (!a || !s->cap) return 0;
    for (uint32_t i = (uint32_t)vkst_mix(a) & (s->cap - 1);; i = (i + 1) & (s->cap - 1)) { if (s->k[i] == a) return 1; if (!s->k[i]) return 0; }
}
static inline int vkst_put_(uint64_t *k, uint32_t cap, uint64_t a) {   // 1 = added, 0 = there already
    for (uint32_t i = (uint32_t)vkst_mix(a) & (cap - 1);; i = (i + 1) & (cap - 1)) { if (k[i] == a) return 0; if (!k[i]) { k[i] = a; return 1; } }
}
// 1 = recorded (or there already); 0 = no memory
static inline int vkst_add(vkst_set *s, uint64_t a) {
    if (!a) return 1;
    if ((s->n + 1) * 4 > s->cap * 3) {
        uint32_t nc = s->cap ? s->cap * 2 : 64; uint64_t *nk = (uint64_t *)calloc(nc, sizeof *nk);
        if (!nk) return 0;
        for (uint32_t i = 0; i < s->cap; i++) if (s->k[i]) vkst_put_(nk, nc, s->k[i]);
        free(s->k); s->k = nk; s->cap = nc;
    }
    s->n += (uint32_t)vkst_put_(s->k, s->cap, a);
    return 1;
}
static inline void vkst_free(vkst_set *s) { free(s->k); s->k = NULL; s->cap = s->n = 0; }
#endif
