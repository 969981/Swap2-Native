// Unreal console variables named in main's fixups (dm_ue_cvar: the rewriter's ue_cvar.py finds them; dm/tools/tests/test_ue_cvar.py tests the search) and the texture pool raise
// (dm_ue_cvar_tick): the values the host raises, keeps and leaves, and a main without the variable; the profile's ue_set rows (ue_set_pick)
#include "../hle_uecvar.c"
#include <assert.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static module_t test_modules[1];
module_t *g_mod = test_modules;
int g_nmod;
static int writes;
void dm_guest_write_prepare(void *p, size_t n) { (void)p; assert(n == 4); writes++; }

enum { SIZE = 0x30000 };
static void cvar(const char *name, uint64_t off) { strcpy(g_mod[0].ue_cvar[g_mod[0].n_ue_cvar].name, name); g_mod[0].ue_cvar[g_mod[0].n_ue_cvar++].off = off; }

static void check(int which) {
    uint8_t *base = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; g_mod[0].size = SIZE;
    uint64_t obj = 0x205c8;
    cvar("t.MaxFPS", 0x20100);
    if (which != 1) cvar("r.Streaming.PoolSize", obj);                  // 1: the rewriter found no such variable (not registered, or registered twice)
    int32_t vals[2] = {200, 200};
    *(uintptr_t *)(base + obj + 0x10) = (uintptr_t)vals;
    setenv("DM_UE_TEXTURE_POOL", which == 2 ? "0" : "1000", 1);
    if (which == 1) { assert(!dm_ue_cvar("r.Streaming.PoolSize")); dm_ue_cvar_tick(); assert(vals[0] == 200 && writes == 0); return; }
    if (which == 2) { dm_ue_cvar_tick(); assert(vals[0] == 200 && vals[1] == 200 && writes == 0); return; }
    assert(dm_ue_cvar("r.Streaming.PoolSize") == obj && dm_ue_cvar("t.MaxFPS") == 0x20100);
    assert(!dm_ue_cvar("r.Streaming.LimitPoolSizeToVRAM"));            // not named
    dm_ue_cvar_tick(); assert(vals[0] == 1000 && vals[1] == 1000 && writes == 2);
    dm_ue_cvar_tick(); assert(writes == 2);                            // already raised
    vals[0] = vals[1] = 200; dm_ue_cvar_tick(); assert(vals[0] == 1000 && writes == 4);   // the game set its device profile again
    vals[0] = 2000; vals[1] = -1; dm_ue_cvar_tick(); assert(vals[0] == 2000 && vals[1] == -1 && writes == 4);   // a larger pool and no pool size stay
    munmap(base, SIZE);
}

// ue_set: a switch's rows held together and written again when the game sets its own, a later row on the same variable over an earlier one, none with the switch off or not 1, and
// none of a switch's rows when the pack names only some of its variables
static void check_set(int which) {
    uint8_t *base = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; g_mod[0].size = SIZE;
    static const ue_set_row rows[] = {{"r.ScreenPercentage", "83.3333", "DM_UE_RES_A"}, {"r.DynamicRes.MinScreenPercentage", "83.3333", "DM_UE_RES_A"},
                                      {"r.ScreenPercentage", "50.0", "DM_UE_RES_B"}, {"r.Streaming.PoolSize", "7", ""}};
    cvar("r.DynamicRes.MinScreenPercentage", 0x20200); cvar("r.Streaming.PoolSize", 0x20300);
    if (which != 1) cvar("r.ScreenPercentage", 0x20400);
    unsetenv("DM_UE_RES_A"); unsetenv("DM_UE_RES_B");
    ue_held h[UE_HELD_MAX];
    if (which == 0) { setenv("DM_UE_RES_A", "0", 1); assert(ue_set_pick(rows, 4, h) == 1 && h[0].bits == 7); assert(ue_set_pick(rows, 3, h) == 0 && ue_set_pick(rows, 0, h) == 0); return; }
    setenv("DM_UE_RES_A", "1", 1);
    if (which == 1) { assert(ue_set_pick(rows, 4, h) == 1 && h[0].bits == 7); return; }   // an earlier pack: not the lower bound alone
    assert(ue_set_pick(rows, 4, h) == 3); float f; memcpy(&f, &h[0].bits, 4); assert(f == 83.3333f && h[0].off == 0x20400);
    setenv("DM_UE_RES_B", "1", 1); assert(ue_set_pick(rows, 4, h) == 3); memcpy(&f, &h[0].bits, 4); assert(f == 50);
}
// The rows of the profile this test is built with, through the tick itself (Yoshi's: GAME=0400245021D2C000)
static void check_tick(void) {
    if (strcmp(k_ue_set[0].env, "DM_UE_RES_1536X864")) return;   // (the empty placeholder of a profile without rows, or another game's)
    uint8_t *base = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(base != MAP_FAILED);
    g_nmod = 1; strcpy(g_mod[0].name, "main"); g_mod[0].base = base; g_mod[0].size = SIZE;
    float v[3][2] = {{75, 75}, {40, 40}, {100, 100}};
    cvar("r.ScreenPercentage", 0x20200); cvar("r.DynamicRes.MinScreenPercentage", 0x20300); cvar("r.DynamicRes.MaxScreenPercentage", 0x20400);
    setenv("DM_UE_RES_960X540", "1", 1);
    dm_ue_set_tick(); assert(writes == 0);   // the objects not created yet
    for (int i = 0; i < 3; i++) *(uintptr_t *)(base + 0x20200 + 0x100 * i + 0x10) = (uintptr_t)v[i];
    dm_ue_set_tick(); assert(writes == 6); for (int i = 0; i < 6; i++) assert(v[i / 2][i % 2] == 62.5f);
    dm_ue_set_tick(); assert(writes == 6);
    v[0][0] = 50; dm_ue_set_tick(); assert(writes == 7 && v[0][0] == 62.5f);   // a level's load set it
}

int main(void) {
    // Each process starts the one-time lookup with fresh state
    for (int i = 0; i < 7; i++) {
        pid_t p = fork(); assert(p >= 0);
        if (!p) { if (i < 3) check(i); else if (i < 6) check_set(i - 3); else check_tick(); _exit(0); }
        int status; assert(waitpid(p, &status, 0) == p); assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
    puts("Unreal console variables: named by the rewriter, the texture pool raised, kept and left as set, a missing variable left alone, ue_set rows held");
}
