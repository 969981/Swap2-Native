// Unreal console variables found by their registered names: the texture streaming pool the profile's ue_texture_pool raises, and the variables its ue_set rows hold.
// The rewriter finds each TAutoConsoleVariable the host may write in main (dm/tools/ue_cvar.py: its static constructor's registration, in any Unreal 4 / 5 build) and names it in main's
// fixups (UE_CVAR:<name>); the object holds at +0x10 the pointer to the variable's value, the game thread's copy, then the render thread's. Called on every present (hle_nvn.c)
#include "hle.h"

static int rd(uint64_t a, void *out, size_t n) { return a >= 0x1000 && !plat_mem_read(a, out, n); }

// main's offset of the TAutoConsoleVariable registered under `name`, 0 if the rewriter found none (not an Unreal main, not one of ue_cvar.py's NAMES, or registered at two objects)
uint64_t dm_ue_cvar(const char *name) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main"))
        for (int k = 0; k < g_mod[i].n_ue_cvar; k++) if (!strcmp(g_mod[i].ue_cvar[k].name, name)) return g_mod[i].ue_cvar[k].off;
    return 0;
}

// ue_texture_pool: r.Streaming.PoolSize, the megabytes Unreal's texture streamer keeps resident; past it the streamer drops the top mips of the textures in view. The game's
// device profile sets it (DRAGON QUEST VII Reimagined: 200 on the Switch, 1000 on Windows) and the streaming manager reads it again whenever it changes. The host raises a smaller
// value the game sets to the target, whenever the game sets it back; a larger one, or -1 (no pool size: the engine sizes its pool otherwise), stays. The profile key applies on the
// Mac; on iOS only DM_UE_TEXTURE_POOL turns it on (Documents/env.txt), until an iPhone run shows the memory fits. DM_UE_TEXTURE_POOL=0 leaves the game's value
void dm_ue_cvar_tick(void) {
    static int state = -1, target, nlog; static uint64_t obj_off; static const char *src;
    if (!state) return;
    if (state < 0) {
        state = 0;
        const char *e = getenv("DM_UE_TEXTURE_POOL");
        target = e ? atoi(e) : PLAT_IOS ? 0 : DM_GAME_UE_TEXTURE_POOL; src = e ? "DM_UE_TEXTURE_POOL" : "game profile ue_texture_pool";
        if (target <= 0) { if (DM_GAME_UE_TEXTURE_POOL) LOG("main: Unreal r.Streaming.PoolSize left as the game sets it (%s)", e ? src : "iOS without DM_UE_TEXTURE_POOL"); return; }
        obj_off = dm_ue_cvar("r.Streaming.PoolSize");
        if (!obj_off) { LOG("[RED] main: Unreal r.Streaming.PoolSize not found in main by the rewriter (ue_cvar.py; %s %d MB not applied)", src, target); return; }
        LOG("main: Unreal r.Streaming.PoolSize at main+%#llx, raised to %d MB (%s)", (unsigned long long)obj_off, target, src);
        state = 1;
    }
    uint8_t *base = NULL;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) base = g_mod[i].base;
    uint64_t val;
    if (!base || !rd((uint64_t)(uintptr_t)(base + obj_off + 0x10), &val, sizeof val) || !val) return;   // not created yet
    for (int c = 0; c < 2; c++) {
        int32_t cur, *p = (int32_t *)(uintptr_t)(val + 4 * (uint64_t)c);
        if (!rd((uint64_t)(uintptr_t)p, &cur, sizeof cur) || cur <= 0 || cur >= target) continue;
        dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, target, __ATOMIC_RELAXED);
        if (nlog < 8) { nlog++; LOG("main: Unreal r.Streaming.PoolSize (%s thread) %d → %d MB (%s)", c ? "render" : "game", cur, target, src); }
    }
}

// ue_set (game.tsv): console variables held at a value, both copies, whenever the game sets another. A row with an environment variable applies when it is 1 at the start (the
// launcher's Game resolution: one switch a scene size, DM_UE_RES_<W>X<H>); of several rows on one variable the last one on holds. A value with a decimal point is a float, else an
// int. The rows of one switch go in together or not at all: a pack prepared before the rewriter named every variable (or a main without one) would otherwise get only the lower
// bound, say, which can raise the game's resolution. After Banana Native's dm_ue_set_tick (MIT; 942f8c97), which also reads the switches live
typedef struct { const char *name, *value, *env; } ue_set_row;
typedef struct { const ue_set_row *row; uint64_t off; uint32_t bits; int nlog; } ue_held;
#ifdef DM_GAME_RUNTIME
#define UE_SET_ROWS ((const ue_set_row *)dm_game.ueset)
_Static_assert(sizeof(ue_set_row) == sizeof dm_game.ueset[0], "ue_set rows: game_profile.h dm_game_ueset is ue_set_row");
#else
static const ue_set_row k_ue_set[] = DM_GAME_UE_SET;
#define UE_SET_ROWS k_ue_set
#endif
enum { UE_HELD_MAX = 16 };

// The rows to hold from the start on: their number in held
static int ue_set_pick(const ue_set_row *rows, int n, ue_held *held) {
    int nh = 0;
    for (int i = 0; i < n; i++) {
        const ue_set_row *r = &rows[i];
        const char *e = *r->env ? getenv(r->env) : "1";
        if (!e || strcmp(e, "1")) continue;
        const char *gone = NULL;
        for (int j = 0; j < n && !gone; j++) if ((j == i || (*r->env && !strcmp(rows[j].env, r->env))) && !dm_ue_cvar(rows[j].name)) gone = rows[j].name;
        if (gone) {
            LOG("[RED] main: Unreal %s not found in main by the rewriter: %s %s not applied (%s; a pack from before the rewriter looked for it needs Prepare again)", gone, r->name, r->value,
                *r->env ? r->env : "game profile ue_set");
            continue;
        }
        int h = 0; while (h < nh && strcmp(held[h].row->name, r->name)) h++;
        if (h == UE_HELD_MAX) { LOG("[RED] main: more than %d Unreal variables held: %s not applied", UE_HELD_MAX, r->name); continue; }
        if (h == nh) nh++;
        held[h] = (ue_held){r, dm_ue_cvar(r->name), 0, 0};
        if (strchr(r->value, '.')) { float f = strtof(r->value, NULL); memcpy(&held[h].bits, &f, 4); } else { int32_t v = (int32_t)strtol(r->value, NULL, 10); memcpy(&held[h].bits, &v, 4); }
    }
    for (int h = 0; h < nh; h++) LOG("main: Unreal %s at main+%#llx, held at %s (%s)", held[h].row->name, (unsigned long long)held[h].off, held[h].row->value,
                                     *held[h].row->env ? held[h].row->env : "game profile ue_set");
    return nh;
}

void dm_ue_set_tick(void) {
    static int nh = -1; static ue_held held[UE_HELD_MAX];
    if (nh < 0) nh = ue_set_pick(UE_SET_ROWS, DM_GAME_NUE_SET, held);
    if (!nh) return;
    uint8_t *base = NULL;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) base = g_mod[i].base;
    if (!base) return;
    for (int h = 0; h < nh; h++) {
        uint64_t val; uint32_t cur[2];
        if (!rd((uint64_t)(uintptr_t)(base + held[h].off + 0x10), &val, sizeof val) || !val || !rd(val, cur, sizeof cur)) continue;   // not created yet
        for (int c = 0; c < 2; c++) {
            if (cur[c] == held[h].bits) continue;
            uint32_t *p = (uint32_t *)(uintptr_t)(val + 4 * (uint64_t)c);
            dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, held[h].bits, __ATOMIC_RELAXED);
            if (held[h].nlog < 8) { held[h].nlog++; float f; memcpy(&f, &cur[c], 4);
                LOG("main: Unreal %s (%s thread) %g / %d → %s", held[h].row->name, c ? "render" : "game", f, (int32_t)cur[c], held[h].row->value); }
        }
    }
}
