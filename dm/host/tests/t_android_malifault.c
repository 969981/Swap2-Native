// The GPU faults Arm's Mali driver prints (dm/gfx/vk_android/vka_mali_fault.h; vka_dev.c mali_fault_main): the driver's lines found among the log's, whatever pieces they
// are read in, the status word's meaning, and the count by address (reported at the 1st, 10th, 100th fault). The lines are a Mali-G925's (r49p1, GitHub issue #10).
#include <stdio.h>
#include <string.h>
#include "../../gfx/vk_android/vka_mali_fault.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static struct { uint64_t a[16]; uint32_t s[16]; int n; } g;
static void got(uint64_t a, uint32_t s, void *u) { (void)u; if (g.n < 16) { g.a[g.n] = a; g.s[g.n] = s; } g.n++; }

int main(void) {
    static const char L[] =
        "[107241.724311] (mali-event-hand) BASE: basep_event_dump_error <unknown>\n"
        "==>[WARN] Received a GROUP_ERROR_FATAL error on group(0)\n"
        "[107241.724364] (mali-event-hand) BASE: basep_event_dump_error <unknown>\n"
        "==>[WARN] sideband(0x60639b8000), status(0x30002c1)\n"
        "[dm] [vk] the driver's own memory bound [0x5e62e7e000, +1540 KiB)\n"
        "==>[WARN] sideband(0x5f8120f000), status(0xb0002c2)\n"
        "==>[WARN] sideband(0x5f8120f000), status(oops)\n"
        "sideband(0x12\n"
        "==>[WARN] sideband(0x5f8120f000), status(0x2f0002c2)";   // no newline yet
    for (size_t step = 1; step <= sizeof L; step = step < 8 ? step + 1 : step * 3) {   // the same faults in any pieces
        vkmf_scan s = {0}; g.n = 0;
        for (size_t i = 0; i < sizeof L - 1; i += step) vkmf_feed(&s, L + i, i + step < sizeof L - 1 ? step : sizeof L - 1 - i, got, NULL);
        CHECK(g.n == 2 && g.a[0] == 0x60639b8000ull && g.s[0] == 0x30002c1 && g.a[1] == 0x5f8120f000ull && g.s[1] == 0xb0002c2, "step %zu: %d faults", step, g.n);
        vkmf_feed(&s, "\n", 1, got, NULL); CHECK(g.n == 3 && g.s[2] == 0x2f0002c2, "step %zu: the last line once it ends: %d", step, g.n);
    }
    // a line longer than the buffer is passed over, and the one after it is read
    { vkmf_scan s = {0}; char x[1000]; memset(x, 'x', sizeof x); g.n = 0;
      vkmf_feed(&s, x, sizeof x, got, NULL); vkmf_feed(&s, "\n==>[WARN] sideband(0x1000), status(0x3c3)\n", 43, got, NULL); CHECK(g.n == 1 && g.a[0] == 0x1000, "%d", g.n); }
    char d[160];
    vkmf_status(0x30002c1, d, sizeof d); CHECK(!strcmp(d, "read, translation fault (nothing mapped there), level 1, source 0x300 (status 0x30002c1)"), "%s", d);
    vkmf_status(0x3ca, d, sizeof d); CHECK(strstr(d, "write, permission fault, level 2") != NULL, "%s", d);
    vkmf_status(0x40, d, sizeof d); CHECK(strstr(d, "not a memory fault: exception 0x40") != NULL, "%s", d);
    CHECK(vkmf_is_memory(0x2c1) && vkmf_is_memory(0xef) && !vkmf_is_memory(0x40) && !vkmf_is_memory(0xf0), "memory exceptions");
    // 316 faults at one address: three reports; another access there is another entry; the source does not count
    static vkmf_table t; int r = 0;
    for (uint32_t i = 0; i < 316; i++) { uint32_t c = vkmf_count(&t, 0x5f8120f000ull, i << 16 | 0x2c2); if (c) { r++; CHECK(c == 1 || c == 10 || c == 100, "%u", c); } }
    CHECK(r == 3 && t.used == 1 && t.all == 316, "%d reports, %u entries", r, t.used);
    CHECK(vkmf_count(&t, 0x5f8120f000ull, 0x3c2) == 1 && t.used == 2, "a write at the same address");
    for (uint64_t a = 1; a <= 100; a++) vkmf_count(&t, a << 12, 0x2c1);
    CHECK(t.used == VKMF_ADDRS && t.other == 100 - (VKMF_ADDRS - 2) && t.e[0].n == 316, "%u entries, %u past the table", t.used, t.other);
    if (!fails) printf("t_android_malifault: ok\n");
    return fails != 0;
}
