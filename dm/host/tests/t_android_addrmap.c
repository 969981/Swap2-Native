// GPU address ranges the driver reports (dm/gfx/vk_android/vka_addrmap.h; vka_dev.c DM_VK_ADDR_REPORT): what a page fault's address is in, or was in.
// Checked: a live memory object and the image bound in it (the smallest first), an unbound range named with its age (a use after free), the driver's own memory,
// an address nothing held, many binds and unbinds against a reference list (the backward-shift deletion keeps every live entry findable), the full-table count, the
// namer's text, and the two unbind rings (the driver's many internal unbinds do not push the application's out).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_addrmap.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static vkam_map g_m;
static const uint64_t MS = 1000000ull;

static void namer(uint32_t otype, uint64_t handle, uint64_t gone, char *out, size_t n) {
    if (otype == 10 && handle == 0x77) snprintf(out, n, "texture serial 42%s", gone ? ", gone" : "");
}
static int live_has(const vkam_map *m, uint64_t base, uint64_t handle) {   // a lookup by the probe the table itself uses
    uint32_t i = vkam_slot(base, handle);
    while (m->live[i].used) { if (m->live[i].base == base && m->live[i].handle == handle) return 1; i = (i + 1) & (VKAM_LIVE - 1); }
    return 0;
}

int main(void) {
    char d[1024];
    vkam_map *m = &g_m; memset(m, 0, sizeof *m);
    // a memory object of 64 MiB, an image in it, and the driver's own BO
    vkam_bind(m, 0x4040000000ull, 64 << 20, 8, 0x11, 0, 100 * MS);
    vkam_bind(m, 0x4040100000ull, 1 << 20, 10, 0x77, 0, 110 * MS);
    vkam_bind(m, 0x4050000000ull, 1 << 16, 3, 0x1, 1, 120 * MS);
    vkam_describe(m, 0x4040100200ull, 200 * MS, namer, d, sizeof d);
    CHECK(strstr(d, "in image 0x77") && strstr(d, "texture serial 42") && strstr(d, "; in memory 0x11") && strstr(d, "at +0x200") && strstr(d, "bound 90 ms before"), "%s", d);
    CHECK(strstr(d, "in image") < strstr(d, "in memory"), "the smallest range first: %s", d);
    vkam_describe(m, 0x4050000010ull, 200 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "in the driver's own memory 0x1") && !strstr(d, "internal the driver"), "%s", d);
    // the image unbound, then the memory freed: a write there later is a use after free, named with its age
    vkam_unbind(m, 0x4040100000ull, 1 << 20, 10, 0x77, 0, 300 * MS);
    vkam_unbind(m, 0x4040000000ull, 0, 8, 0x11, 0, 310 * MS);   // (size 0: taken from the live entry)
    CHECK(m->nlive == 1 && !m->nmiss, "live %u miss %llu", m->nlive, (unsigned long long)m->nmiss);
    vkam_describe(m, 0x4040100200ull, 1310 * MS, namer, d, sizeof d);
    CHECK(strstr(d, "was memory 0x11") && strstr(d, "unbound 1000 ms before") && strstr(d, "earlier, image 0x77") && strstr(d, "unbound 1010 ms before") && !strstr(d, "in memory"), "%s", d);
    CHECK(strstr(d, "texture serial 42, gone") != NULL, "the namer told the unbind time: %s", d);
    vkam_describe(m, 0x4060000000ull, 1310 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "no range the driver reported holds it") != NULL, "%s", d);
    vkam_bind(m, 0x4061000000ull, 0x2000, 3, 0x1, 1, 1400 * MS);   // a range above the gap
    vkam_describe(m, 0x4060000000ull, 1500 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "below: the driver's own memory 0x1 [0x4050000000, +0x10000) ends 0xfff0000 before") && strstr(d, "above: the driver's own memory 0x1 [0x4061000000, +0x2000) starts 0x1000000 after"), "%s", d);
    // an unbind of something never bound: counted, kept in the ring
    vkam_unbind(m, 0x4070000000ull, 4096, 9, 0x99, 0, 1400 * MS);
    CHECK(m->nmiss == 1, "miss %llu", (unsigned long long)m->nmiss);
    // a large BO of the driver's (its shaders' private memory), let go reference by reference: one entry in the large ring, its time the latest unbind
    vkam_bind(m, 0x40a0000000ull, 4 << 20, 3, 0x1, 1, 1450 * MS);
    CHECK(vkam_unbind(m, 0x40a0000000ull, 4 << 20, 3, 0x1, 1, 1460 * MS) == 1, "the first unbind of a live range");
    for (int i = 0; i < 4; i++) CHECK(vkam_unbind(m, 0x40a0000000ull, 4 << 20, 3, 0x1, 1, (1470 + i) * MS) == 0, "a repeated unbind");
    CHECK(m->ibig_next == 1, "one entry a BO: %u", m->ibig_next);
    // the driver's internal unbinds (one per reference let go of a suballocated BO) fill their own ring: the application's memory unbound above is still named
    for (int i = 0; i < 3 * VKAM_IGONE; i++) vkam_unbind(m, 0x4090000000ull, 0x20000, 3, 0x1, 1, 1500 * MS);
    vkam_describe(m, 0x4040100200ull, 2310 * MS, namer, d, sizeof d);
    CHECK(strstr(d, "was memory 0x11") && strstr(d, "unbound 2000 ms before"), "%s", d);
    vkam_describe(m, 0x4090000100ull, 2310 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "was the driver's own memory 0x1 [0x4090000000, +0x20000)") != NULL, "%s", d);
    vkam_describe(m, 0x4060000000ull, 2310 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "in its last 3 unbinds of the application's objects, 8192 of its own and 1 of its own large BOs") && strstr(d, "the application's oldest kept 2010 ms before") && strstr(d, "the driver's 810 ms before")
          && strstr(d, "its large BOs' 837 ms before"), "%s", d);
    // the large BO is still named once the ring of the driver's others has turned over many times
    vkam_describe(m, 0x40a0012000ull, 2310 * MS, NULL, d, sizeof d);
    CHECK(strstr(d, "was the driver's own memory 0x1 [0x40a0000000, +0x400000) at +0x12000 unbound 837 ms before") && !strstr(d, "earlier,"), "%s", d);

    // many binds and unbinds against a reference list: every live entry stays findable through the deletions
    memset(m, 0, sizeof *m);
    enum { N = 30000 }; static uint64_t ref_base[N]; static int ref_live[N]; uint32_t s = 1;
    for (int i = 0; i < N; i++) { ref_base[i] = 0x4000000000ull + (uint64_t)i * 0x10000; vkam_bind(m, ref_base[i], 0x8000, 8, 0x1000 + (uint64_t)i, 0, (uint64_t)i); ref_live[i] = 1; }
    for (int r = 0; r < 200000; r++) {
        s = s * 1103515245u + 12345u; int i = (int)((s >> 8) % N);
        if (ref_live[i]) { vkam_unbind(m, ref_base[i], 0x8000, 8, 0x1000 + (uint64_t)i, 0, 1); ref_live[i] = 0; }
        else { vkam_bind(m, ref_base[i], 0x8000, 8, 0x1000 + (uint64_t)i, 0, 1); ref_live[i] = 1; }
    }
    int bad = 0, nl = 0;
    for (int i = 0; i < N; i++) { nl += ref_live[i]; if (live_has(m, ref_base[i], 0x1000 + (uint64_t)i) != ref_live[i]) bad++; }
    CHECK(!bad && (int)m->nlive == nl && !m->nmiss && !m->nlost, "bad %d live %u/%d miss %llu lost %llu", bad, m->nlive, nl, (unsigned long long)m->nmiss, (unsigned long long)m->nlost);
    // the same base under two handles (a memory object and a buffer at its start) are two entries
    memset(m, 0, sizeof *m);
    vkam_bind(m, 0x4100000000ull, 0x10000, 8, 0x5, 0, 0); vkam_bind(m, 0x4100000000ull, 0x1000, 9, 0x6, 0, 0);
    vkam_unbind(m, 0x4100000000ull, 0x1000, 9, 0x6, 0, 0);
    CHECK(m->nlive == 1 && live_has(m, 0x4100000000ull, 0x5), "live %u", m->nlive);
    // a full table: binds past 7/8 are counted as lost and said so
    memset(m, 0, sizeof *m);
    for (uint32_t i = 0; i < VKAM_LIVE; i++) vkam_bind(m, 0x5000000000ull + (uint64_t)i * 0x1000, 0x1000, 8, i, 0, 0);
    CHECK(m->nlost == VKAM_LIVE / 8 && m->nlive == VKAM_LIVE - VKAM_LIVE / 8, "lost %llu live %u", (unsigned long long)m->nlost, m->nlive);
    vkam_describe(m, 0x5000000800ull, 0, NULL, d, sizeof d);
    CHECK(strstr(d, "the table was full") != NULL, "%s", d);
    // a short output buffer stays terminated
    char small[16]; vkam_describe(m, 0x5000000800ull, 0, NULL, small, sizeof small);
    CHECK(strlen(small) < sizeof small, "%zu", strlen(small));

    printf("%s: %d failure%s\n", fails ? "FAIL" : "ok", fails, fails == 1 ? "" : "s");
    return fails != 0;
}
