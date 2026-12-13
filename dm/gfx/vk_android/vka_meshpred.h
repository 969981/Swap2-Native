// The task/mesh fallback's compute pipelines made ahead (vka_pso.c "Mesh compute prediction"), free of Vulkan so the unit test (dm/host/tests/t_android_meshpred.c)
// can check it: which of the library's task and mesh programs are planned, in what order, and the per-start compile budget. The idea from Asterwake 1.0.13
// (GPL-3.0): our own code. Without VK_EXT_mesh_shader each task or mesh program runs as a compute pipeline of its DMSH_VK_MOD_MESH_COMPUTE module, which the frame
// path made the first time a draw needed it: on Turnip 1.5-11 s each (Ocarina of Time: 1,803 and 1,467 ms with the boot hold's 3,532 keys done; one warm run made ten
// for 39.8 s, 4c7d6be5a7717c8d alone 11.1 s), so a first visit to an area froze. A program enters the prewarm list only once a draw made it, and the library has 520
// of them (500 mesh, 20 task) in Ocarina of Time. The plan takes them from the library itself: every task or mesh program with the fallback module, less those the
// prewarm list already makes, those the device cannot run (shared memory) and those on the .deadly list; known long compiles (.heavy) first, then the largest modules
#ifndef VKA_MESHPRED_H
#define VKA_MESHPRED_H
#include <stdint.h>
#include <stdlib.h>
#include "../nvn/dmsh_abi_vk.h"

// Why a candidate is or is not planned (counted by vkmp_plan)
enum { VKMP_PLANNED, VKMP_NOMOD, VKMP_SHARED, VKMP_DEADLY, VKMP_RECORDED, VKMP_DUP, VKMP_NREASON };
// A planned candidate's state in the lane (vka_pso.c mp_one; read by the frame path's line, so one byte written whole)
enum { VKMP_PENDING, VKMP_TAKEN, VKMP_MADE, VKMP_HIT, VKMP_HAD, VKMP_OVER, VKMP_FAILED };

typedef struct {
    uint64_t key;          // the program's library key
    uint64_t shared;       // workgroup memory its compute form takes (vkmp_shared)
    uint32_t mod_size;     // its DMSH_VK_MOD_MESH_COMPUTE module's SPIR-V bytes (0: no such module)
    uint8_t stage;         // DMSH_VK_STAGE_TS or DMSH_VK_STAGE_MS
    uint8_t fallback;      // DMSH_VK_F_MESH_FALLBACK in its flags
    uint8_t heavy;         // in the .heavy list (a long compile on this driver before)
    uint8_t reason;        // VKMP_* reason (vkmp_plan)
    uint8_t state;         // VKMP_PENDING ... (the lane)
} vkmp_cand;

typedef struct { unsigned n, by[VKMP_NREASON]; } vkmp_counts;

// Whether a library entry is a task or mesh program (a candidate at all)
static inline int vkmp_is_mesh_stage(int stage) { return stage == DMSH_VK_STAGE_TS || stage == DMSH_VK_STAGE_MS; }

// The workgroup memory of a task or mesh program's compute form, as vka_pso.c cs_obtain counts it against maxComputeSharedMemorySize: the guest's own shared memory,
// and for an emulated task program its payload (TaskPayloadWorkgroupEXT becomes one more Workgroup uint array; the entry's reserved low 16 bits are its words)
static inline uint64_t vkmp_shared(int stage, uint32_t flags, uint32_t shared, uint32_t reserved, int emulated) {
    uint64_t s = shared;
    if (emulated && stage == DMSH_VK_STAGE_TS && (flags & DMSH_VK_F_MESH_FALLBACK)) s += (uint64_t)(reserved & 65535u) * 4u;
    return s;
}

// Known long ones first (the boot hold or an idle moment pays for them instead of a draw), then the largest modules (a compile grows with its SPIR-V), the key last
static inline int vkmp_before(const vkmp_cand *a, const vkmp_cand *b) {
    if (a->heavy != b->heavy) return a->heavy > b->heavy;
    if (a->mod_size != b->mod_size) return a->mod_size > b->mod_size;
    return a->key < b->key;
}
static inline int vkmp_cmp_(const void *x, const void *y) {
    const vkmp_cand *a = (const vkmp_cand *)x, *b = (const vkmp_cand *)y;
    return vkmp_before(a, b) ? -1 : vkmp_before(b, a) ? 1 : 0;
}

// The plan over c[0..n): each candidate's reason set, the planned ones moved to the front in the order they are made, *counts by reason. native_mesh: the device has
// VK_EXT_mesh_shader (no compute forms: nothing planned). smax: the device's maxComputeSharedMemorySize (0: no limit). recorded(key): the prewarm list makes it already
// (a compute record of it, or a mesh record naming it as mesh or task shader); excluded(key): on the .deadly list. Either may be NULL. Returns the planned count
static inline unsigned vkmp_plan(vkmp_cand *c, unsigned n, int native_mesh, uint64_t smax, int (*recorded)(uint64_t, void *), int (*excluded)(uint64_t, void *), void *ctx,
                                 vkmp_counts *counts) {
    vkmp_counts k = {0, {0}};
    k.n = n;
    if (native_mesh) { k.by[VKMP_NOMOD] = n; for (unsigned i = 0; i < n; i++) c[i].reason = VKMP_NOMOD; if (counts) *counts = k; return 0; }
    unsigned np = 0;
    for (unsigned i = 0; i < n; i++) {
        vkmp_cand *x = &c[i]; x->state = VKMP_PENDING;
        if (!vkmp_is_mesh_stage(x->stage) || !x->fallback || !x->mod_size) x->reason = VKMP_NOMOD;
        else if (smax && x->shared > smax) x->reason = VKMP_SHARED;
        else if (excluded && excluded(x->key, ctx)) x->reason = VKMP_DEADLY;
        else if (recorded && recorded(x->key, ctx)) x->reason = VKMP_RECORDED;
        else x->reason = VKMP_PLANNED;
        if (x->reason == VKMP_PLANNED) { if (np != i) { vkmp_cand t = c[np]; c[np] = *x; c[i] = t; } np++; }
    }
    if (np > 1) qsort(c, np, sizeof *c, vkmp_cmp_);
    // The same key twice (a candidate list made of two libraries' entries): the first stays planned, the others go behind it as duplicates
    unsigned w = 0;
    for (unsigned i = 0; i < np; i++) {
        int dup = 0;
        for (unsigned j = 0; j < w && !dup; j++) dup = c[j].key == c[i].key;
        if (dup) { c[i].reason = VKMP_DUP; continue; }
        if (w != i) { vkmp_cand t = c[w]; c[w] = c[i]; c[i] = t; }
        w++;
    }
    for (unsigned i = 0; i < n; i++) k.by[c[i].reason]++;
    if (counts) *counts = k;
    return w;
}

// The lane's budget: a compile may start while fewer than max have started in this start (a pipeline the driver's cache holds costs none). max <= 0: none
static inline int vkmp_may_compile(unsigned started, int max) { return max > 0 && started < (unsigned)max; }

// What the frame path's line says of a task or mesh program it made itself (vka_pso.c mp_frame_note): c[0..n) the plan's candidates (planned first)
static inline const char *vkmp_frame_why(const vkmp_cand *c, unsigned n, uint64_t key) {
    for (unsigned i = 0; i < n; i++) {
        if (c[i].key != key) continue;
        switch (c[i].reason) {
        case VKMP_PLANNED: {
            uint8_t s = __atomic_load_n(&c[i].state, __ATOMIC_RELAXED);
            return s == VKMP_OVER ? "planned, over this start's DM_VK_MESH_PREDICT_MAX: left for a later start"
                 : s == VKMP_HIT ? "planned, found in the driver's pipeline cache (a cache hit, not a compile)"
                 : s == VKMP_FAILED ? "planned, its build failed ahead"
                 : s == VKMP_PENDING || s == VKMP_TAKEN ? "planned but not reached yet"
                 : "planned and made ahead (made again here: another layout?)";
        }
        case VKMP_RECORDED: return "not planned: the prewarm list makes it (not reached yet)";
        case VKMP_SHARED: return "not planned: over the device's shared memory";
        case VKMP_DEADLY: return "not planned: on the .deadly list";
        case VKMP_DUP: return "not planned: a duplicate";
        default: return "not planned: no fallback compute module";
        }
    }
    return "not planned: not one of the library's task/mesh programs";
}
#endif
