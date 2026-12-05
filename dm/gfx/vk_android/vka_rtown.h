// The replay's own copies of fixed-size records (vka_exec.c rt_own: the texture objects a SET_RT names), free of Vulkan so the unit test
// (dm/host/tests/t_android_rtown.c) can check it. From peanuts-native 8dc042be (MIT). A record is copied the first time its bytes are seen and the same bytes give the same
// copy after, whatever memory they were read from: the copy stays when the game reuses that memory. A full table starts again when reset is asked (the copies of the table
// before stay valid until the next start, since a pass and the queue state still point into them), else answers with the record itself
#ifndef VKA_RTOWN_H
#define VKA_RTOWN_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { VKRO_CHUNK = 1024, VKRO_MAXCHUNK = 64 };
enum { VKRO_STARTED = 1, VKRO_FULL = 2 };   // vkro_get's events
typedef struct {
    size_t sz; uint32_t cap, n; unsigned fills;   // record size; capacity (a power of two, a multiple of VKRO_CHUNK, at most VKRO_CHUNK * VKRO_MAXCHUNK)
    uint8_t *ch[VKRO_MAXCHUNK], *old[VKRO_MAXCHUNK]; uint32_t *idx;   // the copies, the table before the last start, an open-addressed index of 2 * cap (copy + 1)
} vkro;
static inline void vkro_init(vkro *t, size_t sz, uint32_t cap) { memset(t, 0, sizeof *t); t->sz = sz; t->cap = cap; }
static inline void vkro_free(vkro *t) { for (int i = 0; i < VKRO_MAXCHUNK; i++) { free(t->ch[i]); free(t->old[i]); } free(t->idx); vkro_init(t, t->sz, t->cap); }
static inline uint64_t vkro_hash(const void *r, size_t sz) { uint64_t h = 1469598103934665603ull; const uint8_t *b = r; for (size_t i = 0; i < sz; i++) h = (h ^ b[i]) * 1099511628211ull; return h; }
// The copy of rec (NULL for NULL). reset: what a full table does (start again, or answer rec). *ev: VKRO_STARTED when it started again, VKRO_FULL when rec is the answer
static inline const void *vkro_get(vkro *t, const void *rec, int reset, int *ev) {
    *ev = 0;
    if (!rec) return NULL;
    uint32_t mask = 2 * t->cap - 1;
    if (!t->idx && !(t->idx = calloc((size_t)mask + 1, sizeof *t->idx))) return rec;
    uint64_t h = vkro_hash(rec, t->sz);
    for (uint32_t k = (uint32_t)h & mask;; k = (k + 1) & mask) {
        uint32_t e = t->idx[k];
        if (!e) break;
        const uint8_t *x = t->ch[(e - 1) / VKRO_CHUNK] + (size_t)((e - 1) % VKRO_CHUNK) * t->sz;
        if (!memcmp(x, rec, t->sz)) return x;
    }
    if (t->n >= t->cap && reset) {
        for (int i = 0; i < VKRO_MAXCHUNK; i++) { free(t->old[i]); t->old[i] = t->ch[i]; t->ch[i] = NULL; }
        memset(t->idx, 0, ((size_t)mask + 1) * sizeof *t->idx); t->n = 0; t->fills++; *ev = VKRO_STARTED;
    }
    if (t->n >= t->cap) { *ev = VKRO_FULL; return rec; }
    uint32_t n = t->n;
    if (!t->ch[n / VKRO_CHUNK] && !(t->ch[n / VKRO_CHUNK] = malloc(VKRO_CHUNK * t->sz))) return rec;
    uint8_t *x = t->ch[n / VKRO_CHUNK] + (size_t)(n % VKRO_CHUNK) * t->sz; memcpy(x, rec, t->sz); t->n = n + 1;
    for (uint32_t k = (uint32_t)h & mask;; k = (k + 1) & mask) if (!t->idx[k]) { t->idx[k] = n + 1; break; }
    return x;
}
#endif
