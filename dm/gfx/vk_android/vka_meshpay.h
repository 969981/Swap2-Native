// The task/mesh fallback's counts. The payload for indirect task draws (vka_mesh.inc DM_VK_MESH_PAYLOAD_LEARN): the tasks a draw's payload is sized for, the tasks a
// payload block holds, the controller's count and clamp (a C model of selftest/mesh_control.comp begin(), kept in step with it by hand) and what a report teaches. The
// mesh groups a GPU-counted draw's batches are recorded for (DM_VK_MESH_LEARN, vka_meshgrp_*). Pure, for dm/host/tests/t_android_meshpay.c.
// Why: a task draw whose count the GPU reads was sized for 65535 tasks, so Ocarina of Time's 1,024-word task payloads took 256 MiB of host-visible memory while its
// indirect task draws were drawn, where the counts its reports show are small. Found while comparing with Asterwake 1.0.13's shared mesh arena
#pragma once
#include <stdint.h>

enum {
    VKA_MESHPAY_ALL = 65535,       // the most tasks a draw can have (the controller refuses a count over it), the most mesh groups of a draw with a task shader, and the
                                   // most of a 1D {count, first} record (NVIDIA's maxDrawMeshTasksCount)
    VKA_MESHGRP_MAX = 4194304,     // the most mesh groups of a 3D draw without a task shader (NVIDIA's maxMeshWorkGroupTotalCount, 2^22; the controller refuses more)
    VKA_MESHGRP_BATCHES_MAX = 256, // the most output batches one draw records (vka_meshgrp_batches; vka_mesh.inc logs a draw cut there in red, once a pair)
    VKA_MESHPAY_1D = 0,            // vka_meshpay_begin3's dim (the controller's info[27]): a {count, first} record
    VKA_MESHPAY_3D_REC = 1,        //   a 3D record {x, y, z} the controller reads (an indirect nvnCommandBufferDrawMeshTasks3DIndirect)
    VKA_MESHPAY_3D_DIRECT = 2,     //   a direct 3D draw: {count, first} written by the CPU with count x * y * z
    VKA_MESHPAY_REFUSED = 1,       // the controller's flags (info[17]): the count refused (over its limit, a 3D record's x * y * z over VKA_MESHGRP_MAX, or first + count past 32 bits)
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

// selftest/mesh_control.comp begin()'s 3D record {x, y, z} (info[27]): *count = x * y * z, the workgroups in one dimension; 1 when that is over VKA_MESHGRP_MAX (refused,
// *count 0). A record with a 0 is 0 workgroups
static inline int vka_meshpay_count3(uint32_t x, uint32_t y, uint32_t z, uint32_t *count) {
    *count = 0;
    if (!x || !y || !z) return 0;
    if (y > VKA_MESHGRP_MAX / x || z > VKA_MESHGRP_MAX / (x * y)) return 1;
    *count = x * y * z;
    return 0;
}

// selftest/mesh_control.comp begin(): the record's count and first, keep (DM_VK_FOLIAGE: 1 = all), whether the draw has a task shader (info[16]) and tasks_max (its push
// constant; 0 = none). *run: the tasks dispatched (info[10]; mesh groups without a task shader), *flags: info[17], *asked: the count after keep and before the clamp
// (info[23]; 0 when refused). dim (info[27]): VKA_MESHPAY_1D, VKA_MESHPAY_3D_REC (count, first and z are then x, y and z: its count x * y * z and its first 0) or
// VKA_MESHPAY_3D_DIRECT (count is x * y * z). The limit: VKA_MESHGRP_MAX mesh groups for a 3D draw without a task shader, 65535 for every other (tasks, or a 1D record)
static inline void vka_meshpay_begin3(uint32_t count, uint32_t first, uint32_t z, int dim, uint32_t keep, int has_task, uint32_t tasks_max, uint32_t *run, uint32_t *flags, uint32_t *asked) {
    uint32_t refused = 0;
    if (dim == VKA_MESHPAY_3D_REC) { refused = (uint32_t)vka_meshpay_count3(count, first, z, &count); first = 0; }
    uint32_t limit = !has_task && dim != VKA_MESHPAY_1D ? (uint32_t)VKA_MESHGRP_MAX : (uint32_t)VKA_MESHPAY_ALL;
    uint32_t f = (refused || count > limit || (count != 0u && first > 0xffffffffu - (count - 1u))) ? VKA_MESHPAY_REFUSED : 0u;
    if (keep > 1u) count = (count + keep - 1u) / keep;
    *asked = f == 0u ? count : 0u;
    if (f == 0u && has_task && tasks_max != 0u && count > tasks_max) { count = tasks_max; f = VKA_MESHPAY_CLAMPED; }
    *run = (f & VKA_MESHPAY_REFUSED) == 0u ? count : 0u;
    *flags = f;
}
static inline void vka_meshpay_begin(uint32_t count, uint32_t first, uint32_t keep, int has_task, uint32_t tasks_max, uint32_t *run, uint32_t *flags, uint32_t *asked) {
    vka_meshpay_begin3(count, first, 0, VKA_MESHPAY_1D, keep, has_task, tasks_max, run, flags, asked);
}
// The limit of a direct draw the CPU checks (vka_mesh.inc mesh_cpu and the batches of a direct draw without a task shader), as begin() has it
static inline uint32_t vka_meshpay_limit(int has_task, int three) { return !has_task && three ? (uint32_t)VKA_MESHGRP_MAX : (uint32_t)VKA_MESHPAY_ALL; }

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

// ---------- The mesh groups a GPU-counted draw's batches are recorded for (vka_mesh.inc mesh_plan, DM_VK_MESH_LEARN) ----------
// The batches are recorded on the CPU, each at most capacity groups (the output block over the group stride, at most maxComputeWorkGroupCount[0]); the GPU's total is
// drawn up to them. VKA_MESHPAY_ALL until a report of the pair was read (set); then 4 times the largest total its reports showed, at least 1 and at most 65535, or 65535
// once a total went over its batches (full), as before 2026-12-28. A total over 65535 (a draw without a task shader, up to VKA_MESHGRP_MAX: FINAL FANTASY VII REBIRTH's
// 3D records of 88,793 to 89,063 groups) is followed with half as much again as the largest seen, at most VKA_MESHGRP_MAX, full or not: 4 times would record batches
// for 356,000 groups behind every draw of the program, 8 or 9 batches (pass breaks) where 3 hold it
static inline uint32_t vka_meshgrp_plan(int set, int full, uint32_t max) {
    if (!set) return VKA_MESHPAY_ALL;
    if (max > VKA_MESHPAY_ALL) { uint64_t w = (uint64_t)max + max / 2; return w < VKA_MESHGRP_MAX ? (uint32_t)w : VKA_MESHGRP_MAX; }
    if (full) return VKA_MESHPAY_ALL;
    uint64_t w = 4ull * max;
    return w < 1 ? 1 : w < VKA_MESHPAY_ALL ? (uint32_t)w : VKA_MESHPAY_ALL;
}
// The batches for a plan of groups at capacity groups a batch (none for 0 groups), at most VKA_MESHGRP_BATCHES_MAX; *cover: the groups they hold (nb * capacity), what
// a report's total is compared with (under groups when the cap cut the plan: vka_mesh.inc then logs the draw cut short)
static inline uint32_t vka_meshgrp_batches(uint32_t groups, uint32_t capacity, uint32_t *cover) {
    if (!capacity) { *cover = 0; return 0; }
    uint64_t nb = ((uint64_t)groups + capacity - 1) / capacity;
    if (nb > VKA_MESHGRP_BATCHES_MAX) nb = VKA_MESHGRP_BATCHES_MAX;
    uint64_t c = nb * capacity;
    *cover = c < 0xffffffffull ? (uint32_t)c : 0xffffffffu;
    return (uint32_t)nb;
}
// What a report teaches the pair's entry: the largest total; a total over the groups the batches held (cover: that draw lost the rest), or task draws' groups refused
// (groups, flags bit 2) under a learned plan, sets full. Returns VKA_MESHGRP_LOST when the draw lost groups, | VKA_MESHGRP_FULL when the entry became full there (once:
// the host logs it). A refused count (total 0) only marks the entry set
enum { VKA_MESHGRP_LOST = 1, VKA_MESHGRP_FULL = 2 };
static inline int vka_meshgrp_learn(uint32_t *max, uint8_t *set, uint8_t *full, uint32_t cover, uint32_t total, int groups) {
    int r = total > cover ? VKA_MESHGRP_LOST : 0;
    if ((total > cover || (groups && cover < VKA_MESHPAY_ALL)) && !*full) { *full = 1; r |= VKA_MESHGRP_FULL; }
    if (!*set || total > *max) *max = total;
    *set = 1;
    return r;
}
