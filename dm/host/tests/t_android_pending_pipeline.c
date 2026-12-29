// Exercise the actual production wait path without a Vulkan driver.
#include "../../gfx/vk_android/vka_pso.c"
#include <assert.h>
vka_dev V; vka_fns vk;
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
// The switches without vka_ctl.c, unless it is linked: read at each call
__attribute__((weak)) _Atomic uint32_t vka_env_gen = 1;
__attribute__((weak)) double vka_env_slow(vka_envc *c, const char *key, double def) { (void)c; const char *e = getenv(key); return e && *e ? strtod(e, NULL) : def; }
__attribute__((weak)) int vka_env_str(const char *key, char *out, size_t n) { const char *e = getenv(key); if (n) snprintf(out, n, "%s", e ? e : ""); return e && *e; }
static gval pipeline = {.busy=1};
static _Atomic int returned;
static void *draw(void *unused) {
    (void)unused; pthread_mutex_lock(&g_mu); busy_wait(&pipeline);
    assert(!pipeline.busy && (uintptr_t)pipeline.p == 123);
    atomic_store(&returned, 1); pthread_mutex_unlock(&g_mu); return NULL;
}
// The boot hold's limit with no pipeline call of the game after the one that started it (its clock stands still, so it asks for none): the hold still ends
static void hold_limit(void) {
    setenv("DM_VK_PREPARE_MAX_S", "1", 1);
    prep_start(); assert(atomic_load(&g_prep));
    for (int i = 0; i < 6000 && atomic_load(&g_prep); i++) usleep(1000);
    assert(!atomic_load(&g_prep) && !atomic_load(&g_prep_calls) && atomic_load(&g_prep_t1) - g_prep_t0 >= 1000000000ull);
    puts("boot hold: DM_VK_PREPARE_MAX_S ends it though no pipeline call waits");
}
static int g_opened;
static void opened(void) { g_opened++; }
// The closed-game warm: the cache is opened once for the process, Turnip compiles as many at once as the others, and the count holds the predicted programs too
static void warm(void) {
    pthread_once(&g_pc_once, opened); pc_open(NULL, 0); assert(g_opened == 1);
    V.driver_id = VK_DRIVER_ID_MESA_TURNIP; assert(gate_cap() == 1 && warm_limit(NULL) <= 1);
    g_warm_only = 1; assert(gate_cap() == VKPG_CAP);
    // The launcher's RAM saver: one at a time beside the game, not while the warm has the phone to itself
    setenv("DM_VK_RAM_SAVER", "1", 1); atomic_fetch_add(&vka_env_gen, 1);
    V.driver_id = VK_DRIVER_ID_QUALCOMM_PROPRIETARY; assert(gate_cap() == VKPG_CAP);
    g_warm_only = 0; assert(gate_cap() == 1); g_warm_only = 1;
    unsetenv("DM_VK_RAM_SAVER"); atomic_fetch_add(&vka_env_gen, 1); V.driver_id = VK_DRIVER_ID_MESA_TURNIP;
    unsigned p[2]; g_mp_n = 5; vka_pso_warm_progress(p); assert(!p[1]);   // (0 until the list is loaded)
    atomic_store(&g_warm_total, 10); atomic_store(&g_pw_fin, 10); atomic_store(&g_mp_made, 2); atomic_store(&g_mp_over, 1);
    vka_pso_warm_progress(p); assert(p[0] == 13 && p[1] == 15);
    // Known long compiles side by side in the warm, alone in the game or while a build noted at a kill is to be made again
    heavy_add(7, 0); heavy_add(8, 0); atomic_store(&g_gate_t, now_ns()); atomic_store(&g_gate_slots, 4); atomic_store(&g_gate_long, 3);
    int b = build_begin("a long one", 7, 0); assert(gate_closed() && !pw_heavy_hold(8, UINT64_MAX, 0) && pw_heavy_hold(7, UINT64_MAX, 0));   // (the same shader still waits)
    int t1 = gate_enter(0, 1), t2 = gate_enter(0, 1); assert(g_gate.heavy_busy == 2); gate_leave(t1); gate_leave(t2);
    atomic_store(&g_note_n, 1); assert(!gate_closed() && pw_heavy_hold(8, UINT64_MAX, 0)); atomic_store(&g_note_n, 0);
    g_warm_only = 0; assert(!gate_closed() && pw_heavy_hold(8, UINT64_MAX, 0));
    build_end(b, VK_NOT_READY); g_mp_n = 0;
    puts("closed-game warm: one opening of the cache, the slots without Turnip's cap, the predicted programs counted, long compiles side by side");
}
int main(void) {
    hold_limit(); warm();
    pthread_t worker; assert(!pthread_create(&worker, NULL, draw, NULL));
    for (int i = 0; i < 5000 && !atomic_load(&g_demand_waiters); i++) usleep(1000);
    assert(atomic_load(&g_demand_waiters) == 1 && !returned);
    pthread_mutex_lock(&g_mu); pipeline.p = (VkPipeline)(uintptr_t)123; pipeline.busy = 0;
    pthread_cond_broadcast(&g_busy_cv); pthread_mutex_unlock(&g_mu);
    assert(!pthread_join(worker, NULL) && returned && !atomic_load(&g_demand_waiters));
    puts("pending pipeline: native draw waits for a completed pipeline and clears demand priority without dropping the draw");
    return 0;
}
