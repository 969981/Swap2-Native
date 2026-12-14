// The mesh compute prediction's plan (dm/gfx/vk_android/vka_meshpred.h; vka_pso.c mp_*): nothing with native mesh, the candidates it leaves out and why (no fallback
// module, the device's shared memory with a task program's payload, the .deadly list, the prewarm list's compute and mesh records), its order (known long compiles,
// then the largest modules, then the key), duplicates, the per-start compile budget and the frame path's reasons
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_meshpred.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static vkmp_cand cand(uint64_t key, int stage, uint32_t size, uint64_t shared, int heavy) {
    vkmp_cand c; memset(&c, 0, sizeof c);
    c.key = key; c.stage = (uint8_t)stage; c.mod_size = size; c.shared = shared; c.heavy = (uint8_t)heavy; c.fallback = 1;
    return c;
}
// The callbacks: keys listed in ctx (recorded), a fixed deadly key
typedef struct { const uint64_t *rec; int nrec; uint64_t deadly; } ctx_t;
static int rec_cb(uint64_t k, void *p) { const ctx_t *c = p; for (int i = 0; i < c->nrec; i++) if (c->rec[i] == k) return 1; return 0; }
static int dead_cb(uint64_t k, void *p) { const ctx_t *c = p; return c->deadly && k == c->deadly; }

int main(void) {
    const int TS = DMSH_VK_STAGE_TS, MS = DMSH_VK_STAGE_MS;
    // Native mesh: no compute forms, nothing planned
    {
        vkmp_cand c[2] = {cand(1, MS, 100, 0, 0), cand(2, TS, 100, 0, 0)}; vkmp_counts k;
        CHECK(vkmp_plan(c, 2, 1, 32768, NULL, NULL, NULL, &k) == 0 && k.n == 2 && k.by[VKMP_PLANNED] == 0, "native mesh plans nothing");
    }
    // The workgroup memory of the compute form: a task program's payload counts when emulated, as cs_obtain counts it
    CHECK(vkmp_shared(TS, DMSH_VK_F_MESH_FALLBACK, 1000, 0x00050000u | 100u, 1) == 1400, "a task program's payload words count (100 words, 400 bytes)");
    CHECK(vkmp_shared(TS, DMSH_VK_F_MESH_FALLBACK, 1000, 100u, 0) == 1000, "not with native mesh");
    CHECK(vkmp_shared(MS, DMSH_VK_F_MESH_FALLBACK, 1000, 100u, 1) == 1000, "a mesh program has no payload of its own");
    CHECK(vkmp_shared(TS, 0, 1000, 100u, 1) == 1000, "no fallback flag, no payload");
    CHECK(!vkmp_is_mesh_stage(DMSH_VK_STAGE_CS) && !vkmp_is_mesh_stage(DMSH_VK_STAGE_VS) && vkmp_is_mesh_stage(TS) && vkmp_is_mesh_stage(MS), "candidate stages");
    // Filters and their counts
    {
        const uint64_t rec[2] = {0x50, 0x60};
        ctx_t cx = {rec, 2, 0x40};
        vkmp_cand c[9] = {
            cand(0x10, MS, 5000, 0, 0),                                   // planned
            cand(0x20, MS, 0, 0, 0),                                      // no fallback module
            cand(0x30, TS, 4000, vkmp_shared(TS, DMSH_VK_F_MESH_FALLBACK, 32000, 2000, 1), 0),   // 32,000 + 8,000 payload: over 32 KiB
            cand(0x40, MS, 3000, 0, 0),                                   // deadly
            cand(0x50, MS, 9000, 0, 1),                                   // a compute record of it
            cand(0x60, TS, 9000, 0, 0),                                   // named by a mesh record (task shader)
            cand(0x70, DMSH_VK_STAGE_CS, 9000, 0, 0),                     // not a task / mesh program
            cand(0x80, TS, 2000, vkmp_shared(TS, DMSH_VK_F_MESH_FALLBACK, 30000, 500, 1), 0),    // 30,000 + 2,000: just under
            cand(0x90, MS, 6000, 0, 0),
        };
        c[1].fallback = 1; c[6].fallback = 1;
        vkmp_cand nf = cand(0xa0, MS, 7000, 0, 0); nf.fallback = 0;
        vkmp_cand all[10]; memcpy(all, c, sizeof c); all[9] = nf;
        vkmp_counts k;
        unsigned np = vkmp_plan(all, 10, 0, 32768, rec_cb, dead_cb, &cx, &k);
        CHECK(np == 3 && k.n == 10, "three planned of ten (%u)", np);
        CHECK(k.by[VKMP_NOMOD] == 3 && k.by[VKMP_SHARED] == 1 && k.by[VKMP_DEADLY] == 1 && k.by[VKMP_RECORDED] == 2 && k.by[VKMP_DUP] == 0 && k.by[VKMP_PLANNED] == 3,
              "reasons: nomod %u shared %u deadly %u recorded %u planned %u", k.by[VKMP_NOMOD], k.by[VKMP_SHARED], k.by[VKMP_DEADLY], k.by[VKMP_RECORDED], k.by[VKMP_PLANNED]);
        CHECK(all[0].key == 0x90 && all[1].key == 0x10 && all[2].key == 0x80, "largest modules first: %llx %llx %llx",
              (unsigned long long)all[0].key, (unsigned long long)all[1].key, (unsigned long long)all[2].key);
        int seen = 0;
        for (unsigned i = np; i < 10; i++) { CHECK(all[i].reason != VKMP_PLANNED, "only planned ones in front"); seen |= all[i].key == 0x30 && all[i].reason == VKMP_SHARED; }
        CHECK(seen, "the task program over the shared memory with its payload is left out");
        for (unsigned i = 0; i < 10; i++) CHECK(all[i].state == VKMP_PENDING, "every state starts pending");
        // No shared memory limit known (0): the over one is planned too
        memcpy(all, c, sizeof c); all[9] = nf;
        CHECK(vkmp_plan(all, 10, 0, 0, rec_cb, dead_cb, &cx, &k) == 4 && k.by[VKMP_SHARED] == 0, "no limit: nothing over it");
        // Without the callbacks: the recorded and deadly ones are planned
        memcpy(all, c, sizeof c); all[9] = nf;
        CHECK(vkmp_plan(all, 10, 0, 32768, NULL, NULL, NULL, &k) == 6, "no callbacks: six planned");
    }
    // Order: known long compiles first whatever their size, then size, then the key
    {
        vkmp_cand c[5] = {cand(0x05, MS, 100, 0, 0), cand(0x04, MS, 100, 0, 0), cand(0x03, MS, 50, 0, 1), cand(0x02, TS, 900, 0, 0), cand(0x01, MS, 10, 0, 1)};
        unsigned np = vkmp_plan(c, 5, 0, 32768, NULL, NULL, NULL, NULL);
        uint64_t want[5] = {0x03, 0x01, 0x02, 0x04, 0x05};
        int ok = np == 5; for (int i = 0; i < 5 && ok; i++) ok = c[i].key == want[i];
        CHECK(ok, "heavy (largest first), then largest, then key: %llx %llx %llx %llx %llx", (unsigned long long)c[0].key, (unsigned long long)c[1].key,
              (unsigned long long)c[2].key, (unsigned long long)c[3].key, (unsigned long long)c[4].key);
    }
    // Duplicates: one stays planned
    {
        vkmp_cand c[4] = {cand(0x7, MS, 100, 0, 0), cand(0x8, MS, 300, 0, 0), cand(0x7, MS, 100, 0, 0), cand(0x7, MS, 200, 0, 0)}; vkmp_counts k;
        unsigned np = vkmp_plan(c, 4, 0, 0, NULL, NULL, NULL, &k);
        CHECK(np == 2 && k.by[VKMP_DUP] == 2 && k.by[VKMP_PLANNED] == 2, "two planned, two duplicates (%u, %u)", np, k.by[VKMP_DUP]);
        CHECK(c[0].key == 0x8 && c[1].key == 0x7 && c[1].mod_size == 200, "the first of a key in the plan's order stays");
    }
    // The budget: compiles a start, a cache hit costs none (the lane counts only compiles)
    CHECK(vkmp_may_compile(0, 128) && vkmp_may_compile(127, 128) && !vkmp_may_compile(128, 128), "128 compiles a start");
    CHECK(!vkmp_may_compile(0, 0) && !vkmp_may_compile(0, -1), "a budget of 0: none");
    {   // as mp_one runs it: hits pass, compiles count; once over, the rest are left
        int hit[6] = {1, 0, 1, 0, 0, 1}; unsigned started = 0, compiled = 0, hits = 0, over = 0; int full = 0;
        for (int i = 0; i < 6; i++) {
            if (full) { over++; continue; }
            if (hit[i]) { hits++; continue; }
            if (!vkmp_may_compile(started++, 2)) { full = 1; over++; continue; }
            compiled++;
        }
        CHECK(compiled == 2 && hits == 2 && over == 2, "budget 2: %u compiled, %u hits, %u left", compiled, hits, over);
    }
    // The frame path's reasons
    {
        vkmp_cand c[3] = {cand(0x1, MS, 100, 0, 0), cand(0x2, MS, 0, 0, 0), cand(0x3, MS, 50, 0, 0)};
        const uint64_t rec[1] = {0x3}; ctx_t cx = {rec, 1, 0};
        unsigned np = vkmp_plan(c, 3, 0, 0, rec_cb, NULL, &cx, NULL);
        CHECK(np == 1, "one planned");
        CHECK(strstr(vkmp_frame_why(c, 3, 0x1), "not reached"), "pending: %s", vkmp_frame_why(c, 3, 0x1));
        c[0].state = VKMP_OVER; CHECK(strstr(vkmp_frame_why(c, 3, 0x1), "DM_VK_MESH_PREDICT_MAX"), "over the budget");
        c[0].state = VKMP_HIT; CHECK(strstr(vkmp_frame_why(c, 3, 0x1), "cache"), "a cache hit");
        CHECK(strstr(vkmp_frame_why(c, 3, 0x2), "no fallback"), "no module");
        CHECK(strstr(vkmp_frame_why(c, 3, 0x3), "prewarm list"), "recorded");
        CHECK(strstr(vkmp_frame_why(c, 3, 0x9), "not one of"), "unknown key");
    }
    if (fails) { printf("t_android_meshpred: %d failed\n", fails); return 1; }
    printf("t_android_meshpred: ok\n");
    return 0;
}
