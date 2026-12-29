// The index of vka_tbuf.c's images of buffer textures: which image holds a buffer texture read as an image (its address, element count, format and shape), found through
// a hash instead of a walk over every image, the memory each covers (for vka_tbuf_wrote), when each was last read, and which go when room is needed.
// An Unreal Engine game's vertex shaders read each mesh's data through buffer textures, and a frame can read more than the 256 images this used to keep: every draw then
// dropped one and made another, and a draw could drop the image an earlier draw of the same frame was bound to (Orbitals' first area at 1 to 3 fps on Android, the replay
// thread over 100 us a draw; Asterwake PR #94 and skoghostz/cherry-native#44 found it). Now up to TBI_MAX images are kept; from TBI_KEEP on, the ones not read for TBI_IDLE
// frames go before a new one is made, and past the limit the least recently read go. Images stay packed in 0..n-1: a dropped one's place is taken by the last.
// Plain C with no Vulkan, so the host tests take it (t_android_tbuf_index)
#pragma once
#include <stdint.h>
#include <string.h>

enum { TBI_MAX = 4096, TBI_BUCKETS = 8192, TBI_KEEP = 256, TBI_IDLE = 300, TBI_SWEEP = 60 };

typedef struct { uint64_t addr; uint32_t elems; int32_t format, is2d; } tbi_key;
typedef struct {
    tbi_key k[TBI_MAX];
    uint64_t lo[TBI_MAX], hi[TBI_MAX], last[TBI_MAX];   // each image's memory [lo, hi), the frame it was last read in
    int next[TBI_MAX];          // the next image in its bucket, + 1 (0: none)
    int head[TBI_BUCKETS];      // a bucket's first image, + 1
    int n;                      // images held, 0..n-1
    uint64_t swept;             // the frame of the last idle sweep
} tbi_t;

static inline int tbi_same(const tbi_key *a, const tbi_key *b) { return a->addr == b->addr && a->elems == b->elems && a->format == b->format && a->is2d == b->is2d; }
static inline int *tbi_bucket(tbi_t *x, const tbi_key *k) {
    uint64_t h = k->addr ^ (uint64_t)k->elems << 29 ^ (uint64_t)(uint32_t)k->format << 7 ^ (uint64_t)(k->is2d != 0);
    h *= 0x9E3779B97F4A7C15ull;
    return &x->head[h >> (64 - 13)];   // (TBI_BUCKETS = 1 << 13)
}
static inline int tbi_find(tbi_t *x, const tbi_key *k) {   // the image's index, -1 if none
    for (int i = *tbi_bucket(x, k); i; i = x->next[i - 1]) if (tbi_same(&x->k[i - 1], k)) return i - 1;
    return -1;
}
static inline void tbi_link(tbi_t *x, int i) { int *b = tbi_bucket(x, &x->k[i]); x->next[i] = *b; *b = i + 1; }
static inline void tbi_unlink(tbi_t *x, int i) {
    int *b = tbi_bucket(x, &x->k[i]);
    while (*b && *b != i + 1) b = &x->next[*b - 1];
    if (*b) *b = x->next[i];
}
// A new image at index n (the caller makes room first: tbi_room); its index, -1 when full
static inline int tbi_add(tbi_t *x, const tbi_key *k, uint64_t bytes, uint64_t frame) {
    if (x->n >= TBI_MAX) return -1;
    int i = x->n++;
    x->k[i] = *k; x->lo[i] = k->addr; x->hi[i] = k->addr + bytes; x->last[i] = frame;
    tbi_link(x, i);
    return i;
}
// Drops image i; the last image moves into its place. Returns the index that moved into i (the caller moves its own data from there), or -1 when i was the last
static inline int tbi_drop(tbi_t *x, int i) {
    int e = x->n - 1;
    tbi_unlink(x, i);
    if (i != e) {
        tbi_unlink(x, e);
        x->k[i] = x->k[e]; x->lo[i] = x->lo[e]; x->hi[i] = x->hi[e]; x->last[i] = x->last[e];
        tbi_link(x, i);
    }
    x->n = e;
    return i != e ? e : -1;
}
// Room for one more image under max (1..TBI_MAX). retire(ctx, i) is called for each image before it goes, move(ctx, to, from) after one took a dropped one's place
typedef void (*tbi_retire_fn)(void *ctx, int i);
typedef void (*tbi_move_fn)(void *ctx, int to, int from);
static inline void tbi_remove(tbi_t *x, int i, tbi_retire_fn retire, tbi_move_fn move, void *ctx) {
    retire(ctx, i);
    int from = tbi_drop(x, i);
    if (from >= 0) move(ctx, i, from);
}
static inline int tbi_room(tbi_t *x, uint64_t frame, int max, tbi_retire_fn retire, tbi_move_fn move, void *ctx) {   // the images dropped
    int dropped = 0;
    if (max < 1) max = 1;
    if (max > TBI_MAX) max = TBI_MAX;
    if (x->n >= TBI_KEEP && frame >= x->swept + TBI_SWEEP) {   // (at most every TBI_SWEEP frames: the walk is over every image)
        x->swept = frame;
        for (int i = x->n - 1; i >= 0; i--) if (x->last[i] + TBI_IDLE < frame) { tbi_remove(x, i, retire, move, ctx); dropped++; }
    }
    while (x->n > max - 1) {
        int o = 0;
        for (int i = 1; i < x->n; i++) if (x->last[i] < x->last[o]) o = i;
        tbi_remove(x, o, retire, move, ctx); dropped++;
    }
    return dropped;
}
// GPU writes into [addr, addr + n): calls hit(ctx, i) for each image over that memory
static inline void tbi_overlap(const tbi_t *x, uint64_t addr, uint64_t n, void (*hit)(void *ctx, int i), void *ctx) {
    for (int i = 0, e = x->n; i < e; i++) if (addr < x->hi[i] && x->lo[i] < addr + n) hit(ctx, i);
}
// Whether an image's copy still holds what its memory does, from a hash of the memory taken once a frame: a mesh's vertex tables seldom change, and a copy costs a break in the
// render pass and two barriers however small it is. A GPU write is seen only once it has landed, a frame or more after its submission was recorded, so memory that changed after its first
// copy (hash, or a write noted by tbs_moved) is copied every frame, in the GPU's order, until it has been the same for TBS_SETTLE frames; memory that never changed needs one copy
enum { TBS_SETTLE = 16, TBS_BYTES = 1 << 20 };   // (TBS_BYTES: larger tables are not hashed, and are copied once a frame)
typedef struct { uint64_t hash; uint32_t same; uint8_t known, moved; } tbs_t;
static inline int tbs_check(tbs_t *s, uint64_t hash) {   // once a frame: 1 = the copy made earlier is still right, 0 = copy
    if (s->known && s->hash == hash) { if (s->same < TBS_SETTLE) s->same++; return !s->moved || s->same >= TBS_SETTLE; }
    s->moved = s->known; s->known = 1; s->hash = hash; s->same = 0;
    return 0;
}
static inline void tbs_moved(tbs_t *s) { s->moved = 1; s->same = 0; }
