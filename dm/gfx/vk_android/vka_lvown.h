// Which levels of an image the GPU's own copies wrote, and which its storage gives (vka_tex.c "Images filled level by level"): the decisions, pure (no Vulkan, no
// locking: the caller's), so dm/host/tests/t_android_lvown.c runs them on any host.
#pragma once
#include <stdint.h>

// lv[l]: the write sequence number (vka_tex.c g_gwseq, from 1) that follows the last copy into image level l, 0 = no copy wrote it. all: the same for a write that
// names no level (a draw, a clear, a shader store): from then on the image's content is the GPU's whole, as before
enum { VLO_LEVELS = 16 };
// start: the image is not followed yet (vka_tex.c lvo_scan)
typedef struct vlo_t_ { uint64_t all, lv[VLO_LEVELS]; int start; } vlo_t;

static inline void vlo_wrote(vlo_t *o, int lv, uint64_t seq) { if (lv < 0 || lv >= VLO_LEVELS) o->all = seq; else o->lv[lv] = seq; }
static inline int vlo_follows(const vlo_t *o) { return o && !o->all; }
// Does level lv take a write into its storage numbered wseq: only one recorded after the last copy into that level
static inline int vlo_takes(const vlo_t *o, uint32_t lv, uint64_t wseq) { return vlo_follows(o) && lv < VLO_LEVELS && wseq >= o->lv[lv]; }
// Is level lv its storage's, no copy having written it: only such a level takes the CPU's writes, whose order against the copies is not known
static inline int vlo_storage(const vlo_t *o, uint32_t lv) { return vlo_follows(o) && lv < VLO_LEVELS && !o->lv[lv]; }
static inline int vlo_any_storage(const vlo_t *o, uint32_t levels) { for (uint32_t l = 0; l < levels; l++) if (vlo_storage(o, l)) return 1; return 0; }

// The bands (of band_bytes; 0: the level is one band) of a level and layer at [off, off + len) of the storage that a write over [lo, hi) of it touches: *k0..*k1, at most nb.
// 0 = none
static inline int vlo_bands(uint64_t off, uint64_t len, uint64_t band_bytes, uint32_t nb, uint64_t lo, uint64_t hi, uint32_t *k0, uint32_t *k1) {
    if (!len || !nb || hi <= off || lo >= off + len || lo >= hi) return 0;
    if (!band_bytes) { *k0 = 0; *k1 = nb; return 1; }
    uint64_t a = lo > off ? lo - off : 0, b = hi < off + len ? hi - off : len, x = a / band_bytes, y = (b + band_bytes - 1) / band_bytes;
    if (x >= nb) return 0;   // (padding past the last row of blocks)
    *k0 = (uint32_t)x; *k1 = y > nb ? nb : (uint32_t)y;
    return 1;
}
