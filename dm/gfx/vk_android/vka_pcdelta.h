// The pipeline cache's in-game delta (vka_pso.c "The in-game delta"), its decisions only, header-only (tested by dm/host/tests/t_android_pcdelta.c). The idea is
// Peanuts Native 85a3a7cc's (MIT), there for its shader parts cache: once the game runs, the main cache (vk_pipelines-….bin) is only read, every pipeline it lacks
// compiles into a small second cache saved alone (<file>.delta), so a save no longer copies and writes the whole main cache (hundreds of MB on Turnip) while
// pipelines are looked up in it. The next start folds the delta into the main cache once it is large.
#ifndef VKA_PCDELTA_H
#define VKA_PCDELTA_H
#include <stddef.h>
#include <stdint.h>

// At the start, the delta file read (delta_bytes, 0 = none or not readable): what becomes of it. on: the delta is used this run (DM_VK_PCACHE_DELTA, the device's
// pipelineCreationCacheControl, a game running). fold_bytes: a delta larger than this is merged into the main cache, which is then saved whole once
enum { VKPCD_NONE, VKPCD_SEPARATE, VKPCD_MERGE };
static inline int vkpcd_start(int on, size_t delta_bytes, size_t fold_bytes) {
    if (!delta_bytes) return VKPCD_NONE;
    if (!on || delta_bytes > fold_bytes) return VKPCD_MERGE;   // (without a delta this run the main file must take it: the next main save writes it)
    return VKPCD_SEPARATE;                                       // (the delta cache starts from it: its saves keep it)
}

// At a save: which files are written. has_delta: the delta cache exists; off: it took no more pipelines this run (vkpcd_slow); fold: a merged delta waits for its main save.
// The main file is written whole when a fold waits or the delta is off (new pipelines then go into the main cache); the delta whenever it exists, but only after the
// fold's main save succeeded (else it would overwrite the old delta the main file does not hold yet: the caller checks). Without a delta cache a fold's main save
// removes the delta file it took
enum { VKPCD_W_MAIN = 1, VKPCD_W_DELTA = 2, VKPCD_UNLINK_DELTA = 4 };
static inline int vkpcd_save_plan(int has_delta, int off, int fold) {
    if (!has_delta) return VKPCD_W_MAIN | (fold ? VKPCD_UNLINK_DELTA : 0);
    return VKPCD_W_DELTA | (fold || off ? VKPCD_W_MAIN : 0);
}

// The delta costs one try more per pipeline the main cache lacks: a create with VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT on the main cache first. A
// driver that compiles before it answers VK_PIPELINE_COMPILE_REQUIRED would compile every miss twice: once at least VKPCD_SLOW_N misses average more than
// VKPCD_SLOW_MS each, the delta is turned off for the run (new pipelines into the main cache, saved whole as before)
enum { VKPCD_SLOW_N = 8, VKPCD_SLOW_MS = 25 };
static inline int vkpcd_slow(uint64_t misses, uint64_t miss_ns) {
    return misses >= VKPCD_SLOW_N && miss_ns > misses * (uint64_t)VKPCD_SLOW_MS * 1000000ull;
}
#endif
