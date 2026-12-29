// Sparse bind batches while the phone has next to no free memory (vka_sparse.c), free of Vulkan so the unit test (dm/host/tests/t_android_sparsebatch.c) runs the same code.
// A bind takes kernel memory at once: KGSL (Adreno) copies the batch's ranges into one kvcalloc'd list with __GFP_NORETRY, which gives up after one try at freeing pages, and
// Turnip answers any error of that call with a lost device, which ends the game. The failure and the cure (wait for free pages, smaller batches, the same kernel call again) were found by 3decker-NX
// on Mario Kart World (4 of 6 starts lost on a 12 GB phone; GPL-3.0: no code taken)
#ifndef VKA_SPARSEBATCH_H
#define VKA_SPARSEBATCH_H
#include <stdint.h>
// The end of the piece that starts at bind done of total: at most max binds (0: all of them)
static inline uint32_t vksb_end(uint32_t done, uint32_t total, uint32_t max) { return max && total - done > max ? done + max : total; }
// How long a batch may wait for free memory. have, want: free and wanted MiB (have < 0: not known). At most max_ms of waiting in a window of 2 s, and each window
// that used it all makes the next one twice as long, up to 16 s: a phone that stays short of memory (its free pages rest near the kernel's low mark while the page cache is
// still there to take) is not held up batch after batch for pages that do not come
#define VKSB_WINDOW_NS 2000000000ull
typedef struct { uint64_t from, win; uint32_t spent; } vksb_room;   // the window's start and length, and the ms waited in it
static inline uint32_t vksb_wait_ms(vksb_room *r, uint64_t now, int have, int want, uint32_t max_ms) {
    if (!r->from || now - r->from >= r->win) {
        r->win = !r->from || r->spent < max_ms || !max_ms ? VKSB_WINDOW_NS : r->win < 8 * VKSB_WINDOW_NS ? 2 * r->win : r->win;
        r->from = now; r->spent = 0;
    }
    return have < 0 || have >= want || r->spent >= max_ms ? 0 : max_ms - r->spent;
}
// The pause before try number n (1 = the first one again) of a kernel call or a batch refused for memory, 0 = no more tries: 2, 4 … 64 ms, at most max_ms in all
static inline uint32_t vksb_nap_ms(uint32_t n, uint32_t spent, uint32_t max_ms) {
    uint32_t t = n >= 6 ? 64 : 1u << n;
    return spent >= max_ms ? 0 : t < max_ms - spent ? t : max_ms - spent;
}
#endif
