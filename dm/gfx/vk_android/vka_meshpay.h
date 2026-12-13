// The task/mesh fallback's payload for indirect task draws (vka_mesh.inc DM_VK_MESH_PAYLOAD_LEARN): the tasks a draw's payload is sized for, the tasks a payload
// block holds, the controller's clamp (a C model of selftest/mesh_control.comp begin(), kept in step with it by hand) and what a report teaches. Pure, for
// dm/host/tests/t_android_meshpay.c.
// Why: a task draw whose count the GPU reads was sized for 65535 tasks, so Ocarina of Time's 1,024-word task payloads took 256 MiB of host-visible memory while its
// indirect task draws were drawn, where the counts its reports show are small. Found while comparing with Asterwake 1.0.13's shared mesh arena
#pragma once
#include <stdint.h>

enum {
    VKA_MESHPAY_ALL = 65535,       // the most tasks a draw can have (the controller refuses a count over it)
    VKA_MESHPAY_REFUSED = 1,       // the controller's flags (info[17]): the count refused (over 65535, or first + count past 32 bits)
    VKA_MESHPAY_GROUPS = 2,        //   the mesh groups the tasks ask for are over 65535 (refused)
    VKA_MESHPAY_CLAMPED = 4,       //   more tasks than the payload holds: the dispatch was clamped to it, the rest not drawn
    VKA_MESHPAY_FIRST = 1,         // vka_meshpay_learn: the task shader's first count
    VKA_MESHPAY_OVER = 2,          //   its first clamped draw (the shader is sized for 65535 from then on)
};

// The tasks an indirect draw of a task shader is sized for: 65535 until a report of it was read (set) and again for good once one was clamped (full); otherwise 4 times
// the largest count its reports asked for, at least 1 (the block is at least 1 MiB: vka_mesh.inc mesh_buffers)
static inline uint32_t vka_meshpay_plan(int set, int full, uint32_t max) {
    if (!set || full) return VKA_MESHPAY_ALL;
    uint64_t w = 4ull * max;
    return w < 1 ? 1 : w < VKA_MESHPAY_ALL ? (uint32_t)w : VKA_MESHPAY_ALL;
}

// The tasks a payload block of bytes holds at pw words a task (the controller's tasks_max): task t's compute writes words t * pw to t * pw + pw - 1 (the translated
// task module's payload index, vk_android_mesh.py: workgroup x info[11]) and the controller reads word t * pw + 1 (its mesh group count, groups()). At most 65535
static inline uint32_t vka_meshpay_capacity(uint64_t bytes, uint32_t pw) {
    uint64_t words = bytes / 4, reach = pw < 2 ? 2 : pw, n;
    if (words < reach) return 0;
    n = pw ? (words - reach) / pw + 1 : VKA_MESHPAY_ALL;
    return n < VKA_MESHPAY_ALL ? (uint32_t)n : VKA_MESHPAY_ALL;
}

// selftest/mesh_control.comp begin(): the record's count and first, keep (DM_VK_FOLIAGE: 1 = all), whether the draw has a task shader (info[16]) and tasks_max (its push
// constant; 0 = none). *run: the tasks dispatched (info[10]), *flags: info[17], *asked: the count after keep and before the clamp (info[23]; 0 when refused)
static inline void vka_meshpay_begin(uint32_t count, uint32_t first, uint32_t keep, int has_task, uint32_t tasks_max, uint32_t *run, uint32_t *flags, uint32_t *asked) {
    uint32_t f = (count > 65535u || (count != 0u && first > 0xffffffffu - (count - 1u))) ? VKA_MESHPAY_REFUSED : 0u;
    if (keep > 1u) count = (count + keep - 1u) / keep;
    *asked = f == 0u ? count : 0u;
    if (f == 0u && has_task && tasks_max != 0u && count > tasks_max) { count = tasks_max; f = VKA_MESHPAY_CLAMPED; }
    *run = (f & VKA_MESHPAY_REFUSED) == 0u ? count : 0u;
    *flags = f;
}

// What a report of an indirect draw of the task shader teaches its entry (max, set, full: vka_mesh.inc mesh_seen): the largest count asked for; a clamped draw sends the
// shader back to 65535 for good. A refused count teaches nothing. Returns VKA_MESHPAY_FIRST for the shader's first count, VKA_MESHPAY_OVER for its first clamped draw
// (the host logs each once), 0 otherwise
static inline int vka_meshpay_learn(uint32_t *max, uint8_t *set, uint8_t *full, uint32_t flags, uint32_t asked) {
    if (flags & VKA_MESHPAY_REFUSED) return 0;
    int r = 0;
    if (!*set) r = VKA_MESHPAY_FIRST;
    if (!*set || asked > *max) *max = asked;
    *set = 1;
    if ((flags & VKA_MESHPAY_CLAMPED) && !*full) { *full = 1; r = VKA_MESHPAY_OVER; }
    return r;
}
