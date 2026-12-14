// Draining image memory blocks (vka_imgmem.c, vka_tex.c img_drain_blocks): which blocks one pass empties, by evicting the images in them that nothing uses or moving them
// into other blocks, and the fullest-first choice of a block for a new image with the blocks being drained left out. Pure (no Vulkan, no locking: the callers'), so
// dm/host/tests/t_android_imgdrain.c runs it on any host. The idea from Asterwake 1.0.13, GPL-3.0: our own code.
// Why: a block goes back only when its last image goes (vka_imem_free), and images live as long as the game keeps their textures, so a block that kept two small images
// kept its 32 MiB. Placing new images in the fullest block with room (take_any, 2026-11-30) halved what Ocarina of Time left free in blocks in Hyrule Field (546 -> 258 MiB
// of 1,216 on the POCO F7 Ultra, docs/reference/memory.md "Image memory blocks that do not drain"), but nothing emptied a block whose few images stayed. A pass here picks
// whole blocks only: every image in the block is either evictable (the image cache may evict it: not GPU content, unused for the keep window) or movable (copied into another
// block and swapped in place), and the block's own count of images matches the images found in it (an image on its way out, or a block of another user, leaves it alone).
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vka_extents.h"

enum { VKID_STAY = 0, VKID_EVICT = 1, VKID_MOVE = 2, VKID_USED = 3, VKID_GPU = 4 };   // an image's class (vkid_img.cls) and what the pass does with it (act)
// A block's fate (bact): emptied by this pass; qualified but over a cap, left to the next pass; qualified but its moves wait for an idle GPU (lim.mvcap 0). The caller keeps
// new images out of the first two, and of the third while it waits
enum { VKID_B_DRAIN = 1, VKID_B_DEFER = 2, VKID_B_WAIT = 3 };
#define VKID_TYPES 32                        // (VK_MAX_MEMORY_TYPES)
#define VKID_SPARE_MIN (16ull << 20)         // vka_imem_free keeps one empty block of a type while its occupied blocks have less than this free

// One image in a block: its block (an index into the blocks), the bytes it takes there (its units), its class: VKID_EVICT (may go: the cache would evict it), VKID_MOVE (in use
// but may be copied elsewhere), VKID_USED (held, in a submission's hands, or of a kind that is never moved), VKID_GPU (GPU content of a kind that is never moved)
typedef struct { uint32_t blk; uint8_t cls; uint64_t bytes; } vkid_img;
// One block as the allocator sees it: its size, the bytes its images take, how many images it holds, its memory type
typedef struct { uint64_t size, used; uint32_t images, type; } vkid_blk;
// mark: the pass stops once the free space in blocks is at most this (DM_VK_IMG_DRAIN_MB); step: the most image bytes one pass evicts and moves (a first block larger than it
// still goes alone); mvcap, mvmax: the most bytes and images one pass moves (0: no moves, a block that needs one waits)
typedef struct { uint64_t mark, step, mvcap; uint32_t mvmax; } vkid_lim;
typedef struct {
    int drained, deferred, wait, roomless;   // blocks emptied, left for the next pass (over a cap), waiting for moves, refused for want of room for their moves
    int kept_gpu, kept_use, mismatch;        // blocks kept: by a GPU-written image that is never moved, by one in use or held; whose count did not match the images found
    int evicted, moved;                      // images
    uint64_t free0, ev_bytes, mv_bytes, freed;   // free bytes in blocks before; bytes evicted and moved; block bytes given back (a block that stays as its type's empty one: none)
} vkid_res;

static inline int vkid_by_fill_(const vkid_blk *b, const int *ord, int i, int j) {   // ord[i] before ord[j]: the emptier block first, then the lower index
    return b[ord[i]].used < b[ord[j]].used || (b[ord[i]].used == b[ord[j]].used && ord[i] < ord[j]);
}
// The pass: act[i] for each image (VKID_STAY, VKID_EVICT, VKID_MOVE) and bact[k] for each block (0, VKID_B_DRAIN, VKID_B_DEFER); the blocks emptied. Emptiest blocks first,
// while the free space in blocks is over lim->mark. A block whose images all may go is evicted whatever its fill; one that needs moves must be more than half free (moving
// most of a block to free it costs as much copying as it gives back), and its moves must fit in 7/8 of the free space of the other blocks of its type that stay open (the rest
// left to fragmentation and alignment). A block that would become its type's kept empty block (no empty one yet, little free space left) gives nothing back but still empties,
// so the next one does
static inline int vkid_select(const vkid_img *im, int n, const vkid_blk *b, int nb, const vkid_lim *lim, uint8_t *act, uint8_t *bact, vkid_res *r) {
    memset(r, 0, sizeof *r);
    for (int i = 0; i < n; i++) act[i] = VKID_STAY;
    for (int k = 0; k < nb; k++) bact[k] = 0;
    if (nb <= 0) return 0;
    typedef struct { uint32_t found, mvn; uint64_t evb, mvb; uint8_t bad; } agg;   // bad: 1 an image in use, 2 a GPU-written one that is never moved
    agg *a = (agg *)calloc((size_t)nb, sizeof *a); int *ord = (int *)malloc((size_t)nb * sizeof *ord);
    if (!a || !ord) { free(a); free(ord); return 0; }
    for (int i = 0; i < n; i++) {
        if (im[i].blk >= (uint32_t)nb) continue;
        agg *x = &a[im[i].blk]; x->found++;
        if (im[i].cls == VKID_EVICT) x->evb += im[i].bytes;
        else if (im[i].cls == VKID_MOVE) { x->mvb += im[i].bytes; x->mvn++; }
        else x->bad |= im[i].cls == VKID_GPU ? 2 : 1;
    }
    uint64_t freeb = 0, room[VKID_TYPES] = {0}; uint8_t empty[VKID_TYPES] = {0};   // room: free bytes in the blocks of a type that new images may take
    for (int k = 0; k < nb; k++) {
        uint64_t f = b[k].size > b[k].used ? b[k].size - b[k].used : 0;
        freeb += f;
        if (b[k].type < VKID_TYPES) { room[b[k].type] += f; if (!b[k].images && !b[k].used) empty[b[k].type] = 1; }
    }
    r->free0 = freeb;
    int nc = 0;
    if (freeb > lim->mark)
        for (int k = 0; k < nb; k++) {
            if (!b[k].images || b[k].type >= VKID_TYPES || b[k].used > b[k].size) continue;   // (an empty block is the allocator's to keep or give back)
            if (a[k].found != b[k].images) { r->mismatch++; continue; }
            if (a[k].bad) { if (a[k].bad & 2) r->kept_gpu++; else r->kept_use++; continue; }
            if (a[k].mvn && b[k].used * 2 >= b[k].size) continue;
            ord[nc++] = k;
        }
    for (int i = 1; i < nc; i++) for (int j = i; j > 0 && vkid_by_fill_(b, ord, j, j - 1); j--) { int t = ord[j]; ord[j] = ord[j - 1]; ord[j - 1] = t; }
    uint64_t step = 0, mvb = 0; uint32_t mvn = 0;
    for (int j = 0; j < nc && freeb > lim->mark; j++) {
        int k = ord[j]; const agg *x = &a[k]; uint32_t t = b[k].type; uint64_t f = b[k].size - b[k].used, other = room[t] > f ? room[t] - f : 0;
        if (x->mvn && !lim->mvcap) { r->wait++; bact[k] = VKID_B_WAIT; room[t] = other; continue; }   // (a block left for later takes no new image: not room)
        if (x->mvn && x->mvb > other - other / 8) { r->roomless++; continue; }
        if ((step && step + x->evb + x->mvb > lim->step) || (x->mvn && (mvb + x->mvb > lim->mvcap || mvn + x->mvn > lim->mvmax))) { r->deferred++; bact[k] = VKID_B_DEFER; room[t] = other; continue; }
        bact[k] = VKID_B_DRAIN; r->drained++;
        step += x->evb + x->mvb; mvb += x->mvb; mvn += x->mvn; r->ev_bytes += x->evb; r->mv_bytes += x->mvb;
        room[t] = other > x->mvb ? other - x->mvb : 0;   // its free space is no one's now, and its moved images take room in the others
        if (!empty[t] && room[t] < VKID_SPARE_MIN) { empty[t] = 1; room[t] += b[k].size; freeb += x->evb; }   // kept empty: its evicted bytes become free space in blocks
        else { uint64_t g = f + x->mvb; freeb = freeb > g ? freeb - g : 0; r->freed += b[k].size; }
    }
    for (int i = 0; i < n; i++)
        if (im[i].blk < (uint32_t)nb && bact[im[i].blk] == VKID_B_DRAIN) { act[i] = im[i].cls; if (im[i].cls == VKID_EVICT) r->evicted++; else r->moved++; }
    free(a); free(ord);
    return r->drained;
}

// The block a new image of n units at alignment al (a power of two) takes: the fullest of the nb blocks with room, avoid[i] set left out (blocks being drained), the blocks of one
// fill tried together, then the next fill down (vka_imgmem.c take_any; a block of the right fill may still lack an aligned run). The units are taken (vke_alloc): the first
// unit and *at the block's index, or -1 (avoid may be NULL)
static inline int64_t vkid_take_fullest(vke_list *const *l, const uint8_t *avoid, int nb, uint32_t n, uint32_t al, int *at) {
    uint32_t below = UINT32_MAX;
    for (;;) {
        uint32_t top = 0; int any = 0;
        for (int i = 0; i < nb; i++) if ((!avoid || !avoid[i]) && l[i]->used < below && (!any || l[i]->used > top)) { top = l[i]->used; any = 1; }
        if (!any) return -1;
        for (int i = 0; i < nb; i++) {
            if ((avoid && avoid[i]) || l[i]->used != top || l[i]->units - top < n) continue;
            int64_t u = vke_alloc(l[i], n, al);
            if (u >= 0) { *at = i; return u; }
        }
        below = top;
    }
}
