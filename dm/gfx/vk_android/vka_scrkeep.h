// How many idle scratch blocks vka_dev.c keeps ("Scratch memory"). Pure (no Vulkan, no clock, no locking: the caller's), so dm/host/tests/t_android_scrkeep.c runs it on any host.
// Making and freeing a block is the driver's most expensive call on the replay thread: a 16 MiB block is 2.8 ms and 0.7 ms in KGSL on the Adreno 830. With a fixed 64 MiB of idle blocks kept,
// a game whose frames in flight take more than that made and freed 9 blocks a frame (STREET FIGHTER 6's World Tour, 2026-12-30: 34 ms of its 43 ms frames). So the idle blocks kept are
// what recent demand took: with the blocks in use they add up to the most that were in use at once in the last one to two windows, and to 64 MiB of idle blocks at least. The peak
// of the process does not grow by it: it was reached with every one of those blocks in use. `cap` bounds the idle ones, for a load's burst of uploads
#pragma once
#include <stdint.h>
#define VKSK_BLOCK (16ull << 20)            // the standard block
#define VKSK_MIN (64ull << 20)              // idle blocks always kept
#define VKSK_WINDOW_NS 2000000000ull
typedef struct { uint64_t t0; uint32_t cur, prev; } vksk;   // the current window's start and its peak of standard blocks in use, the window's before it
static inline void vksk_roll(vksk *k, uint64_t now) {
    if (now - k->t0 < VKSK_WINDOW_NS) return;
    k->prev = now - k->t0 < 2 * VKSK_WINDOW_NS ? k->cur : 0; k->cur = 0; k->t0 = now;
}
static inline void vksk_use(vksk *k, uint64_t now, uint32_t inuse) { vksk_roll(k, now); if (inuse > k->cur) k->cur = inuse; }   // a block was taken: this many standard blocks are in use, it included
static inline uint64_t vksk_idle_keep(vksk *k, uint64_t now, uint32_t inuse, uint64_t cap) {   // bytes of idle standard blocks to keep while `inuse` are in use
    vksk_roll(k, now);
    uint32_t peak = k->cur > k->prev ? k->cur : k->prev; uint64_t w = peak > inuse ? (peak - inuse) * VKSK_BLOCK : 0;
    if (w > cap) w = cap;
    return w > VKSK_MIN ? w : VKSK_MIN;
}
