// The task/mesh fallback's payload for indirect task draws (dm/gfx/vk_android/vka_meshpay.h; vka_mesh.inc DM_VK_MESH_PAYLOAD_LEARN, selftest/mesh_control.comp begin()):
// the tasks a draw is sized for, the tasks a block holds (never a word past it), the controller's clamp, and the overflow rule (a clamped draw sends the task shader back
// to 65535 for good, once). The controller's limits and 3D records (x * y * z workgroups; a 3D draw without a task shader up to VKA_MESHGRP_MAX mesh groups, a 1D
// record and a task draw 65535), and the batches a GPU-counted draw is recorded for (vka_meshgrp_*, at most VKA_MESHGRP_BATCHES_MAX): FINAL FANTASY VII REBIRTH's 3D
// records of 88,793 to 89,063 x 1 x 1 were refused as over 65535
#include <stdio.h>
#include "../../gfx/vk_android/vka_meshpay.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// The block mesh_buffers makes for tasks at pw words a task: the need, at least 1 MiB (vka_mesh.inc MESH_PAYLOAD_MIN)
static uint64_t block(uint32_t pw, uint32_t tasks) { uint64_t n = (uint64_t)(pw ? pw : 1) * (tasks ? tasks : 1) * 4; return n < (1u << 20) ? (1u << 20) : n; }

int main(void) {
    // Sizing: 65535 until learned and once full; 4 times the largest count, at least 1, at most 65535
    CHECK(vka_meshpay_plan(0, 0, 0) == 65535, "an unlearned task shader was not sized for 65535");
    CHECK(vka_meshpay_plan(0, 0, 9) == 65535, "an entry not set was read");
    CHECK(vka_meshpay_plan(1, 1, 3) == 65535, "a full task shader was not sized for 65535");
    CHECK(vka_meshpay_plan(1, 0, 3) == 12, "3 tasks seen were not sized for 12 (%u)", vka_meshpay_plan(1, 0, 3));
    CHECK(vka_meshpay_plan(1, 0, 0) == 1, "0 tasks seen were not sized for 1 (%u)", vka_meshpay_plan(1, 0, 0));
    CHECK(vka_meshpay_plan(1, 0, 16383) == 65532, "16383 tasks were not sized for 65532 (%u)", vka_meshpay_plan(1, 0, 16383));
    CHECK(vka_meshpay_plan(1, 0, 16384) == 65535, "16384 tasks were not capped at 65535 (%u)", vka_meshpay_plan(1, 0, 16384));
    CHECK(vka_meshpay_plan(1, 0, 0xffffffffu) == 65535, "a huge count overflowed the sizing (%u)", vka_meshpay_plan(1, 0, 0xffffffffu));
    // Ocarina of Time's indirect 1,024-word task draws: 256 MiB for 65535 tasks, 1 MiB once a count of 8 is learned (32 tasks need 128 KiB)
    CHECK(block(1024, vka_meshpay_plan(0, 0, 0)) == 1024ull * 65535 * 4, "the unlearned block was not 256 MiB");
    CHECK(block(1024, vka_meshpay_plan(1, 0, 8)) == (1u << 20), "the learned block for 8 tasks was not 1 MiB (%llu)", (unsigned long long)block(1024, vka_meshpay_plan(1, 0, 8)));

    // Capacity: every task's words and the controller's read of word t * pw + 1 inside the block; never 0 for a block mesh_buffers made for at least one task
    CHECK(vka_meshpay_capacity(1u << 20, 1024) == 256, "1 MiB at 1024 words is not 256 tasks (%u)", vka_meshpay_capacity(1u << 20, 1024));
    CHECK(vka_meshpay_capacity(1024ull * 65535 * 4, 1024) == 65535, "the 65535-task block does not hold 65535 (%u)", vka_meshpay_capacity(1024ull * 65535 * 4, 1024));
    CHECK(vka_meshpay_capacity(1024ull * 65535 * 4 - 4, 1024) == 65534, "a block a word short held 65535 tasks");
    CHECK(vka_meshpay_capacity(1u << 20, 0) == 65535, "a payload of 0 words was limited (%u)", vka_meshpay_capacity(1u << 20, 0));
    CHECK(vka_meshpay_capacity(4, 0) == 0, "a one-word block held the controller's read of word 1");
    CHECK(vka_meshpay_capacity(8, 1) == 1, "two words at 1 word a task did not hold one task (%u)", vka_meshpay_capacity(8, 1));
    CHECK(vka_meshpay_capacity(12, 1) == 2, "three words at 1 word a task did not hold two tasks (%u)", vka_meshpay_capacity(12, 1));
    CHECK(vka_meshpay_capacity(4, 1) == 0, "one word at 1 word a task held a task whose word 1 is past it");
    CHECK(vka_meshpay_capacity(1u << 20, 1) == 65535, "1 MiB at 1 word a task was not capped at 65535");
    CHECK(vka_meshpay_capacity(100, 64) == 0, "a block under one task held one");
    for (uint32_t pw = 0; pw <= 1100; pw += pw < 4 ? 1 : 37)
        for (uint32_t t = 1; t <= 65535; t = t < 8 ? t + 1 : t * 3 + 1) {
            uint64_t b = block(pw, t); uint32_t cap = vka_meshpay_capacity(b, pw);
            CHECK(cap >= t, "a block made for %u tasks of %u words held only %u", t, pw, cap);
            if (cap && pw) {   // the last task's words and the controller's read in the block
                uint64_t last = (uint64_t)(cap - 1) * pw + (pw < 2 ? 2 : pw);
                CHECK(last * 4 <= b, "task %u of %u words reaches past a %llu-byte block", cap - 1, pw, (unsigned long long)b);
            }
            if (fails > 20) goto done;
        }

    // The controller's begin(): the clamp
    uint32_t run, flags, asked;
    vka_meshpay_begin(300, 0, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 256 && flags == VKA_MESHPAY_CLAMPED && asked == 300, "300 tasks over 256 were not clamped (run %u flags %u asked %u)", run, flags, asked);
    vka_meshpay_begin(256, 0, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 256 && flags == 0 && asked == 256, "256 tasks of 256 were clamped (flags %u)", flags);
    vka_meshpay_begin(300, 0, 2, 1, 256, &run, &flags, &asked);
    CHECK(run == 150 && flags == 0 && asked == 150, "keep 2 was not applied before the clamp (run %u flags %u asked %u)", run, flags, asked);
    vka_meshpay_begin(301, 0, 1, 0, 256, &run, &flags, &asked);
    CHECK(run == 301 && flags == 0, "a draw without a task shader (mesh groups) was clamped to the payload (run %u)", run);
    vka_meshpay_begin(5000, 0, 1, 1, 0, &run, &flags, &asked);
    CHECK(run == 5000 && flags == 0, "tasks_max 0 clamped (run %u)", run);
    vka_meshpay_begin(65536, 0, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED && asked == 0, "a task count over 65535 was not refused (run %u flags %u asked %u)", run, flags, asked);
    // A 1D {count, first} record keeps 65535 (NVIDIA's maxDrawMeshTasksCount) with or without a task shader
    vka_meshpay_begin(65535, 0, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 65535 && flags == 0, "65535 mesh groups of a 1D record were refused (flags %u)", flags);
    vka_meshpay_begin(65536, 0, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED && asked == 0, "65536 mesh groups of a 1D record were not refused (run %u flags %u)", run, flags);
    vka_meshpay_begin(88997, 0, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "88,997 mesh groups of a 1D record were not refused (run %u)", run);
    CHECK(vka_meshpay_limit(0, 0) == 65535 && vka_meshpay_limit(1, 0) == 65535 && vka_meshpay_limit(1, 1) == 65535 && vka_meshpay_limit(0, 1) == VKA_MESHGRP_MAX,
          "the CPU's limits differ from begin()'s");
    // A 3D draw without a task shader: mesh groups up to VKA_MESHGRP_MAX (the batches carry the rest), first + count still within 32 bits. A direct one's count is
    // x * y * z already (VKA_MESHPAY_3D_DIRECT), an indirect one's record is read whole (VKA_MESHPAY_3D_REC)
    vka_meshpay_begin3(88997, 0, 0, VKA_MESHPAY_3D_DIRECT, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 88997 && flags == 0 && asked == 88997, "88,997 mesh groups of a direct 3D draw were refused (run %u flags %u)", run, flags);
    vka_meshpay_begin3(88997, 1, 1, VKA_MESHPAY_3D_REC, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 88997 && flags == 0 && asked == 88997, "a 88,997 x 1 x 1 record was refused (run %u flags %u)", run, flags);
    vka_meshpay_begin3(VKA_MESHGRP_MAX, 0, 0, VKA_MESHPAY_3D_DIRECT, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == VKA_MESHGRP_MAX && flags == 0, "the limit itself was refused (flags %u)", flags);
    vka_meshpay_begin3(VKA_MESHGRP_MAX + 1, 0, 0, VKA_MESHPAY_3D_DIRECT, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "a count over VKA_MESHGRP_MAX was not refused (run %u)", run);
    vka_meshpay_begin3(100000, 0xffffffffu - 50000, 0, VKA_MESHPAY_3D_DIRECT, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "first + count past 32 bits was not refused without a task shader");
    vka_meshpay_begin3(100000, 0, 0, VKA_MESHPAY_3D_DIRECT, 2, 0, 0, &run, &flags, &asked);
    CHECK(run == 50000 && flags == 0, "keep 2 of 100,000 groups did not run 50,000 (%u)", run);
    vka_meshpay_begin3(88997, 0, 0, VKA_MESHPAY_3D_DIRECT, 1, 1, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "a direct 3D task draw of 88,997 tasks was not refused (run %u)", run);
    vka_meshpay_begin3(65535, 0, 0, VKA_MESHPAY_3D_DIRECT, 1, 1, 0, &run, &flags, &asked);
    CHECK(run == 65535 && flags == 0, "a direct 3D task draw of 65535 tasks was refused (flags %u)", flags);
    // 3D records: x * y * z in one dimension, first 0 whatever y is, refused past the limit without overflowing 32 bits
    uint32_t c3;
    CHECK(vka_meshpay_count3(88997, 1, 1, &c3) == 0 && c3 == 88997, "a 88,997 x 1 x 1 record was not 88,997 (%u)", c3);
    CHECK(vka_meshpay_count3(125, 3, 2, &c3) == 0 && c3 == 750, "125 x 3 x 2 was not 750 (%u)", c3);
    CHECK(vka_meshpay_count3(7, 0, 9, &c3) == 0 && c3 == 0, "a record with a 0 was not empty (%u)", c3);
    CHECK(vka_meshpay_count3(2048, 2048, 1, &c3) == 0 && c3 == VKA_MESHGRP_MAX, "2048 x 2048 x 1 was not the limit (%u)", c3);
    CHECK(vka_meshpay_count3(2048, 2048, 2, &c3) == 1 && c3 == 0, "2048 x 2048 x 2 was not refused");
    CHECK(vka_meshpay_count3(65536, 65536, 1, &c3) == 1, "65536 x 65536 (0 in 32 bits) was not refused");
    CHECK(vka_meshpay_count3(0x80000000u, 2, 1, &c3) == 1, "2^31 x 2 (0 in 32 bits) was not refused");
    CHECK(vka_meshpay_count3(VKA_MESHGRP_MAX + 1, 1, 1, &c3) == 1, "x over the limit was not refused");
    CHECK(vka_meshpay_count3(1, 1, 0xffffffffu, &c3) == 1, "z of 2^32 - 1 was not refused");
    for (uint32_t x = 1; x < 70000; x = x * 3 + 1)
        for (uint32_t y = 1; y < 70000; y = y * 5 + 2)
            for (uint32_t z = 1; z < 70000; z = z * 7 + 3) {
                uint64_t want = (uint64_t)x * y * z; int r = vka_meshpay_count3(x, y, z, &c3);
                CHECK(want <= VKA_MESHGRP_MAX ? (r == 0 && c3 == want) : (r == 1 && c3 == 0), "%u x %u x %u: %d, %u", x, y, z, r, c3);
                if (fails > 20) goto done;
            }
    vka_meshpay_begin3(125, 7, 3, VKA_MESHPAY_3D_REC, 1, 0, 0, &run, &flags, &asked);   // (y = 7 would have been the first workgroup in a {count, first} read)
    CHECK(run == 125 * 7 * 3 && flags == 0, "a 125 x 7 x 3 record did not run 2,625 groups (run %u flags %u)", run, flags);
    vka_meshpay_begin3(2048, 2048, 2, VKA_MESHPAY_3D_REC, 1, 0, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "a record over the limit was not refused (run %u)", run);
    vka_meshpay_begin3(300, 1, 1, VKA_MESHPAY_3D_REC, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 256 && flags == VKA_MESHPAY_CLAMPED && asked == 300, "a 3D task record of 300 over 256 was not clamped (run %u flags %u)", run, flags);
    vka_meshpay_begin3(70000, 1, 1, VKA_MESHPAY_3D_REC, 1, 1, 0, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "a 3D task record of 70,000 tasks was not refused");
    vka_meshpay_begin(2, 0xffffffffu, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED, "first + count past 32 bits was not refused (flags %u)", flags);
    vka_meshpay_begin(0, 0, 1, 1, 256, &run, &flags, &asked);
    CHECK(run == 0 && flags == 0 && asked == 0, "a count of 0 was flagged (flags %u)", flags);
    vka_meshpay_begin(65535, 0, 1, 1, 65535, &run, &flags, &asked);
    CHECK(run == 65535 && flags == 0, "a block sized for 65535 clamped 65535 tasks");
    // The clamp never fires where the sizing is the old one: a direct count's block, or 65535 tasks
    for (uint32_t pw = 1; pw <= 1100; pw += 61)
        for (uint32_t c = 0; c <= 65535; c = c < 4 ? c + 1 : c * 5 + 3) {
            vka_meshpay_begin(c, 0, 1, 1, vka_meshpay_capacity(block(pw, c), pw), &run, &flags, &asked);
            CHECK(run == c && !(flags & VKA_MESHPAY_CLAMPED), "a direct count of %u at %u words was clamped (run %u)", c, pw, run);
            vka_meshpay_begin(c, 0, 1, 1, vka_meshpay_capacity(block(pw, 65535), pw), &run, &flags, &asked);
            CHECK(run == c && !(flags & VKA_MESHPAY_CLAMPED), "an indirect count of %u at %u words sized for 65535 was clamped (run %u)", c, pw, run);
            if (fails > 20) goto done;
        }

    // Learning: the first count, the largest count, a clamp sends the shader to 65535 once
    uint32_t max = 0; uint8_t set = 0, full = 0; int v;
    CHECK(vka_meshpay_plan(set, full, max) == 65535, "a fresh entry was not sized for 65535");
    v = vka_meshpay_learn(&max, &set, &full, 0, 7);
    CHECK(v == VKA_MESHPAY_FIRST && set && !full && max == 7, "the first count was not learned (v %d, max %u)", v, max);
    CHECK(vka_meshpay_plan(set, full, max) == 28, "7 tasks were not sized for 28");
    v = vka_meshpay_learn(&max, &set, &full, 0, 5);
    CHECK(v == 0 && max == 7, "a smaller count lowered the largest (max %u, v %d)", max, v);
    v = vka_meshpay_learn(&max, &set, &full, 0, 20);
    CHECK(v == 0 && max == 20 && !full, "a larger count within the block was not learned (max %u)", max);
    v = vka_meshpay_learn(&max, &set, &full, VKA_MESHPAY_REFUSED, 0);
    CHECK(v == 0 && max == 20 && !full, "a refused count taught something");
    v = vka_meshpay_learn(&max, &set, &full, VKA_MESHPAY_GROUPS, 30);
    CHECK(v == 0 && max == 30 && !full, "a count whose groups were refused was not learned as a task count (max %u)", max);
    v = vka_meshpay_learn(&max, &set, &full, VKA_MESHPAY_CLAMPED, 500);
    CHECK(v == VKA_MESHPAY_OVER && full && max == 500, "a clamped draw did not send the shader to 65535 (v %d, full %u)", v, full);
    CHECK(vka_meshpay_plan(set, full, max) == 65535, "a full shader was not sized for 65535");
    v = vka_meshpay_learn(&max, &set, &full, VKA_MESHPAY_CLAMPED | VKA_MESHPAY_GROUPS, 600);
    CHECK(v == 0 && full, "a second clamped draw (in flight before the first was read) was reported again (v %d)", v);
    v = vka_meshpay_learn(&max, &set, &full, 0, 3);
    CHECK(v == 0 && full && vka_meshpay_plan(set, full, max) == 65535, "a full shader came back from 65535");

    // The batches of a GPU-counted draw (DM_VK_MESH_LEARN): as before up to 65535, followed past it
    CHECK(vka_meshgrp_plan(0, 0, 0) == 65535 && vka_meshgrp_plan(0, 1, 90000) == 65535, "an unlearned pair was not planned for 65535");
    CHECK(vka_meshgrp_plan(1, 0, 125) == 500, "125 groups were not planned for 500 (%u)", vka_meshgrp_plan(1, 0, 125));
    CHECK(vka_meshgrp_plan(1, 0, 0) == 1, "0 groups were not planned for 1");
    CHECK(vka_meshgrp_plan(1, 0, 20000) == 65535 && vka_meshgrp_plan(1, 1, 125) == 65535, "the old caps changed");
    CHECK(vka_meshgrp_plan(1, 0, 88997) == 133495 && vka_meshgrp_plan(1, 1, 88997) == 133495, "88,997 groups were not planned for 133,495 (%u)", vka_meshgrp_plan(1, 1, 88997));
    CHECK(vka_meshgrp_plan(1, 1, VKA_MESHGRP_MAX) == VKA_MESHGRP_MAX && vka_meshgrp_plan(1, 0, 3000000) == VKA_MESHGRP_MAX, "the plan passed the limit");
    uint32_t cover; uint32_t nb;
    nb = vka_meshgrp_batches(65535, 43240, &cover);   // (FF7's mesh edb840f7384dd61e: stride 1552, 64 MiB output, 43,240 groups a batch)
    CHECK(nb == 2 && cover == 86480, "65535 at 43,240 a batch was not 2 batches of 86,480 (%u, %u)", nb, cover);
    nb = vka_meshgrp_batches(133495, 43240, &cover);
    CHECK(nb == 4 && cover == 172960 && cover >= 88997, "133,495 at 43,240 was not 4 batches (%u, %u)", nb, cover);
    nb = vka_meshgrp_batches(0, 43240, &cover);
    CHECK(nb == 0 && cover == 0, "0 groups recorded a batch (%u)", nb);
    // The cap: at most VKA_MESHGRP_BATCHES_MAX batches a draw, the rest of the groups not drawn (vka_mesh.inc logs it)
    nb = vka_meshgrp_batches(VKA_MESHGRP_MAX, 1, &cover);
    CHECK(nb == VKA_MESHGRP_BATCHES_MAX && cover == VKA_MESHGRP_BATCHES_MAX, "the limit at 1 a batch was not cut at the cap (%u, %u)", nb, cover);
    nb = vka_meshgrp_batches(VKA_MESHGRP_MAX, 1552, &cover);
    CHECK(nb == VKA_MESHGRP_BATCHES_MAX && cover == VKA_MESHGRP_BATCHES_MAX * 1552u, "4,194,304 at 1,552 a batch was not cut at the cap (%u, %u)", nb, cover);
    nb = vka_meshgrp_batches(VKA_MESHGRP_MAX, 43240, &cover);
    CHECK(nb == 98 && cover >= VKA_MESHGRP_MAX, "4,194,304 at 43,240 a batch was not 98 batches (%u)", nb);
    nb = vka_meshgrp_batches(VKA_MESHGRP_BATCHES_MAX * 100u, 100, &cover);
    CHECK(nb == VKA_MESHGRP_BATCHES_MAX && cover == VKA_MESHGRP_BATCHES_MAX * 100u, "exactly the cap's groups were cut (%u, %u)", nb, cover);
    nb = vka_meshgrp_batches(0xffffffffu, 0x80000000u, &cover);
    CHECK(nb == 2 && cover == 0xffffffffu, "a cover past 32 bits was not held at 2^32 - 1 (%u, %u)", nb, cover);
    // Every planned total fits its batches up to the cap, and each batch is at most capacity (the device's maxComputeWorkGroupCount[0] bounds capacity)
    for (uint32_t cap = 1; cap <= 65535; cap = cap * 3 + 7)
        for (uint32_t t = 0; t <= VKA_MESHGRP_MAX; t = t * 2 + 1) {
            uint32_t plan = vka_meshgrp_plan(1, 0, t);
            nb = vka_meshgrp_batches(plan, cap, &cover);
            CHECK(nb <= VKA_MESHGRP_BATCHES_MAX && (uint64_t)nb * cap == cover, "a plan of %u at %u a batch: %u batches hold %u", plan, cap, nb, cover);
            if ((uint64_t)plan <= (uint64_t)VKA_MESHGRP_BATCHES_MAX * cap)
                CHECK(cover >= t && cover >= plan && cover - t < (uint64_t)3 * t + cap + (t > 65535 ? t : 65535), "a total of %u at %u a batch: %u batches hold %u", t, cap, nb, cover);
            else
                CHECK(nb == VKA_MESHGRP_BATCHES_MAX && cover < plan, "a plan of %u at %u a batch over the cap was not cut (%u batches)", plan, cap, nb);
            uint32_t drawn = t < cover ? t : cover, sum = 0;
            for (uint32_t base = 0; base < cover; base += cap) { uint32_t n = base < drawn ? (drawn - base < cap ? drawn - base : cap) : 0; CHECK(n <= cap, "a batch over capacity"); sum += n; }
            CHECK(sum == drawn, "the batches of %u at %u drew %u", t, cap, sum);
            if (fails > 20) goto done;
        }
    // FINAL FANTASY VII REBIRTH's pair (edb840f7384dd61e, 43,240 groups a batch), 3D records of 88,997 groups: a first draw with no report read yet gets the 65535
    // plan, 2 batches (86,480 groups: that draw is short), the draws after the first report 4 batches (133,495 planned, 172,960 held)
    max = 0; set = 0; full = 0; uint32_t c;
    nb = vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    CHECK(nb == 2 && c == 86480, "a first draw with no report was not 2 batches of 43,240 (%u, %u)", nb, c);
    v = vka_meshgrp_learn(&max, &set, &full, c, 88997, 0);
    CHECK(v == (VKA_MESHGRP_LOST | VKA_MESHGRP_FULL) && max == 88997, "88,997 over 86,480 was not lost (v %d)", v);
    nb = vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    CHECK(nb == 4 && c == 172960, "the draws after the first report were not 4 batches (%u, %u)", nb, c);
    v = vka_meshgrp_learn(&max, &set, &full, c, 89063, 0);
    CHECK(v == 0 && max == 89063, "89,063 within 4 batches was reported (v %d)", v);
    nb = vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    CHECK(nb == 4, "89,063 did not keep 4 batches (%u)", nb);
    // Learning the FF7 pattern: small first draws, then 88,997: one draw short and logged, then followed; a larger one later short again (counted), never full twice
    max = 0; set = 0; full = 0;
    vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    v = vka_meshgrp_learn(&max, &set, &full, c, 125, 0);
    CHECK(v == 0 && set && max == 125 && !full, "the first total was not learned (v %d)", v);
    vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    CHECK(c == 43240, "125 groups did not record one batch (%u)", c);
    v = vka_meshgrp_learn(&max, &set, &full, c, 88997, 0);
    CHECK(v == (VKA_MESHGRP_LOST | VKA_MESHGRP_FULL) && full && max == 88997, "88,997 over one batch was not lost and full (v %d)", v);
    vka_meshgrp_batches(vka_meshgrp_plan(set, full, max), 43240, &c);
    CHECK(c == 172960, "after 88,997 the batches did not hold 172,960 (%u)", c);
    v = vka_meshgrp_learn(&max, &set, &full, c, 89063, 0);
    CHECK(v == 0 && max == 89063, "89,063 within the batches was reported (v %d)", v);
    v = vka_meshgrp_learn(&max, &set, &full, c, 200000, 0);
    CHECK(v == VKA_MESHGRP_LOST && max == 200000, "200,000 over 172,960 was not lost once more without full (v %d)", v);
    v = vka_meshgrp_learn(&max, &set, &full, c, 0, 0);
    CHECK(v == 0 && max == 200000, "a refused draw (total 0) lowered the largest");
    // The old rule: a learned plan whose task draw's groups were refused goes full; at the full range it does not
    max = 0; set = 1; full = 0;
    v = vka_meshgrp_learn(&max, &set, &full, 43240, 0, 1);
    CHECK(v == VKA_MESHGRP_FULL && full, "refused groups under a learned plan did not go full (v %d)", v);
    max = 0; set = 1; full = 0;
    v = vka_meshgrp_learn(&max, &set, &full, 65535, 0, 1);
    CHECK(v == 0 && !full, "refused groups at the full range went full (v %d)", v);

done:
    printf("t_android_meshpay: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
