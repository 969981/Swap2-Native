// The task/mesh fallback's payload for indirect task draws (dm/gfx/vk_android/vka_meshpay.h; vka_mesh.inc DM_VK_MESH_PAYLOAD_LEARN, selftest/mesh_control.comp begin()):
// the tasks a draw is sized for, the tasks a block holds (never a word past it), the controller's clamp, and the overflow rule (a clamped draw sends the task shader back
// to 65535 for good, once)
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
    CHECK(run == 0 && flags == VKA_MESHPAY_REFUSED && asked == 0, "a count over 65535 was not refused (run %u flags %u asked %u)", run, flags, asked);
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

done:
    printf("t_android_meshpay: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
