// A pool's give-back waits for the GPU's last work that may use it (vka_mem.c unplace_at), one hang time (vka_hang_ns) at a try. A try that ends without the fence is a hang
// only when the GPU has the work: a fence the replay thread has not handed to the queue yet cannot be reached, however well the GPU runs. On a first run the replay thread makes
// a scene's pipelines inside one submission, for a minute and more, and each pool given back meanwhile waited one hang time, then kept its Vulkan memory until the process ended.
// So the wait goes on while the replay thread gets on (commands replayed, pipelines made, submissions handed over) or is inside one compile (891.17: 7.8 s for one compute
// program). It ends as before when nothing moved in a whole try (a deadlock with the caller) and when the GPU has had the work for a whole try
#pragma once
#include <stdint.h>
typedef struct { uint64_t moved; int queued; } vkbw_t;
static inline vkbw_t vkbw_begin(uint64_t moved, uint64_t queue_at, uint64_t fence) { return (vkbw_t){moved, queue_at >= fence}; }
// After a try that did not reach the fence. moved: a count that rises with whatever the replay thread gets done; making: the driver compiles a pipeline for it now;
// queue_at: the last fence handed to the queue. 1 = try again
static inline int vkbw_again(vkbw_t *w, uint64_t moved, int making, uint64_t queue_at, uint64_t fence, int hung) {
    int had = w->queued, went = moved != w->moved;
    w->moved = moved; w->queued = queue_at >= fence;
    return !hung && !had && (went || making || w->queued);
}
