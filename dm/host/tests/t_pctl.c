// pctl free communication offline policy (hle_misc.c, from PR #38): the hooks are looked up by their mangled names in the real swforce registrations, so a missing or misspelled
// takeover fails; no guest module, IPC session or system applet exists in this test
#include <dirent.h>
static struct dirent *aoc_readdir(DIR *d);   // the add-on content scan's readdir: a step of the test comes before its first entry
#define readdir aoc_readdir
#include "../hle_misc.c"
#undef readdir
void dm_applet_enter(const char *name) { (void)name; }   // hle_oe.c: the shop and error stand-ins hold the game out of focus
void dm_applet_leave(void) {}
#include <fcntl.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <unistd.h>

static int unexpected, checks, fails;
void *guest_sym(const char *name) { (void)name; unexpected++; return NULL; }
module_t *module_of(const void *p) { (void)p; unexpected++; return NULL; }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; unexpected++; }
uint32_t dm_sf_host_session(const char *name) { (void)name; unexpected++; return 0; }   // hle_sf.c: the camera library's context (h_cam_Context), not reached here
// The big-stack take-overs' stubs (HLE_FORCE_BIG) jump here with the implementation in x16; off a guest stack the real entry calls it straight
__asm__(".text\n.p2align 2\n.globl _dm_bigstack_enter\n_dm_bigstack_enter:\n    br x16\n");
extern const struct mach_header_64 _mh_execute_header;
#define CHECK(c, msg) do { checks++; if (!(c)) { fails++; fprintf(stderr, "FAIL: %s\n", msg); } } while (0)
static void *hook(const char *name) {
    unsigned long bytes = 0;
    const hle_force_ent *e = (const hle_force_ent *)getsectiondata(&_mh_execute_header, "__DATA", "swforce", &bytes);
    void *fn = NULL; unsigned count = 0;
    for (size_t i = 0; e && i < bytes / sizeof *e; i++) {
        if (strcmp(e[i].name, name)) continue;
        count++; fn = (void *)e[i].fn;
        CHECK(e[i].why && e[i].why[0], "takeover has a reason");
    }
    CHECK(count == 1 && fn, name);
    return count == 1 ? fn : NULL;
}
// Add-on content: a second thread that asks while the first query still reads DM_AOC_DIR gets the whole list, not an empty or half-filled one (after nxnative 685b7007)
typedef struct { pthread_t th; int list, n, out[8]; _Atomic int asking, done; } aoc_asker;
static aoc_asker aoc_late[2] = {{.list = 0}, {.list = 1}};
static int aoc_hold;   // the next readdir starts them
static int (*aoc_count)(void), (*aoc_list)(int *, int, int);
static void *aoc_ask(void *p) { aoc_asker *a = p; a->asking = 1; a->n = a->list ? aoc_list(a->out, 0, 8) : aoc_count(); a->done = 1; return NULL; }
// The scan goes on only once each of them has its answer or sleeps in its call, waiting for the scan: the order is the same in every run
static struct dirent *aoc_readdir(DIR *d) {
    if (aoc_hold) {
        aoc_hold = 0;
        for (int i = 0; i < 2; i++) if (pthread_create(&aoc_late[i].th, NULL, aoc_ask, &aoc_late[i])) abort();
        for (int i = 0; i < 2; i++) for (int ms = 0; ms < 1000 && !aoc_late[i].done; ms++) {
            thread_basic_info_data_t b; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT;
            if (aoc_late[i].asking && !thread_info(pthread_mach_thread_np(aoc_late[i].th), THREAD_BASIC_INFO, (thread_info_t)&b, &n) && b.run_state == TH_STATE_WAITING) break;
            usleep(1000);
        }
    }
    return readdir(d);
}
static void aoc_checks(void) {
    aoc_count = hook("_ZN2nn3aoc17CountAddOnContentEv"); aoc_list = hook("_ZN2nn3aoc16ListAddOnContentEPiii");
    if (!aoc_count || !aoc_list) return;
    char dir[] = "/tmp/t_aoc.XXXXXX", path[1100]; if (!mkdtemp(dir)) { CHECK(0, "aoc: temp dir"); return; }
    static const int idx[] = {3, 1, 2000, 2};
    for (int i = 0; i < 4; i++) { snprintf(path, sizeof path, "%s/%d.img", dir, idx[i]); int fd = open(path, O_CREAT | O_WRONLY, 0644); CHECK(fd >= 0, "aoc: entry made"); if (fd >= 0) close(fd); }
    setenv("DM_AOC_DIR", dir, 1); unsetenv("DM_AOC_OWNED"); aoc_hold = 1;
    static const int want[] = {1, 2, 3, 2000};
    CHECK(aoc_count() == 4, "aoc: the first query counts every entry");
    CHECK(!aoc_hold, "aoc: the first query read DM_AOC_DIR");
    for (int i = 0; i < 2 && !aoc_hold; i++) {
        aoc_asker *a = &aoc_late[i]; pthread_join(a->th, NULL);
        CHECK(a->n == 4 && (!a->list || !memcmp(a->out, want, sizeof want)), a->list ? "aoc: a list asked for during the scan is whole" : "aoc: a count asked for during the scan is whole");
    }
    int out[8] = {0}; CHECK(aoc_list(out, 0, 8) == 4 && !memcmp(out, want, sizeof want), "aoc: sorted, each once");
    for (int i = 0; i < 4; i++) { snprintf(path, sizeof path, "%s/%d.img", dir, idx[i]); unlink(path); }
    rmdir(dir); unsetenv("DM_AOC_DIR");
}
int main(void) {
    aoc_checks();
    // bool arguments are widened as hle.h requires (only the low 8 bits count); the returns are bools in w0, not nn::Result
    unsigned (*check)(unsigned) = hook("_ZN2nn4pctl32CheckFreeCommunicationPermissionEb");
    unsigned (*begin)(unsigned) = hook("_ZN2nn4pctl25TryBeginFreeCommunicationEb");
    unsigned (*available)(void) = hook("_ZN2nn4pctl28IsFreeCommunicationAvailableEv");
    void (*end)(void) = hook("_ZN2nn4pctl20EndFreeCommunicationEv");
    unsigned (*stereo)(unsigned) = hook("_ZN2nn4pctl27CheckStereoVisionPermissionEb");
    const unsigned args[] = {0, 1, 0x100, 0x101, ~0u};
    if (available) CHECK(available() == 0, "communication unavailable before any permission query");
    for (size_t i = 0; i < sizeof args / sizeof *args; i++) {
        if (check) CHECK(check(args[i]) == 0, "permission query denies communication, with or without UI");
        if (begin) CHECK(begin(args[i]) == 0, "begin agrees with the permission query");
        if (stereo) CHECK(stereo(args[i]) == 0, "stereoscopic 3D not permitted: no VR display, as pl::BeginVrMode answers");
        if (end) end();
        if (check) CHECK(check(args[i]) == 0, "ending communication does not grant permission");
        if (available) CHECK(available() == 0, "permission queries do not make communication available");
    }
    CHECK(unexpected == 0, "no guest symbol lookup or event binding");
    printf("pctl and aoc: %d checks, %d failed\n", checks, fails);
    return fails != 0;
}
