// Which registered textures get their image before a shader reads them through the pool (vka_tex.c "Pool images ahead of their first read"). Pure, no Vulkan:
// dm/host/tests/t_android_poolahead.c
#pragma once
#include <stdint.h>
#define VKPA_MIB (1ull << 20)
#define VKPA_MAX (1024 * VKPA_MIB)
// The bytes images nobody read yet may hold: a 16th of the RAM, never more than half of what the cache may still grow by plus what they hold already (so they never fill the
// cache), 0 while memory is short, under pressure or saved. mb: DM_VK_POOL_AHEAD_MB (< 0: by itself, 0: off, else that many MiB instead of the 16th)
static inline uint64_t vkpa_budget(int mb, uint64_t mem_total, uint64_t limit, uint64_t images, uint64_t ahead, int tight) {
    if (!mb || tight || !limit) return 0;
    uint64_t b = mb > 0 ? (uint64_t)mb * VKPA_MIB : mem_total / 16, room = limit > images ? limit - images : 0, h = room / 2 + (ahead < images ? ahead : images) / 2;
    if (b > VKPA_MAX && mb < 0) b = VKPA_MAX;
    return b < h ? b : h;
}
// Whether one more of size bytes is made now: within the budget, and within an eighth of it a submission (sub: made in this one), so a level load does not upload it all at once
static inline int vkpa_take(uint64_t budget, uint64_t ahead, uint64_t sub, uint64_t size) {
    return size && ahead + size <= budget && (!sub || sub + size <= budget / 8);
}
// Whether the unread ones are counted again and the oldest let go: near the budget, or some registrations waited for room
static inline int vkpa_sweep(uint64_t budget, uint64_t ahead, int waiting, uint64_t frames) { return frames >= 8 && (ahead > budget - budget / 8 || (waiting && frames >= 30)); }
static inline uint64_t vkpa_target(uint64_t budget) { return budget - budget / 4; }   // the sweep leaves this much
