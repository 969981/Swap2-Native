// The guest window's bookkeeping (dm/gfx/vk_android/vka_gwin.h): random sets of segments come and go; after each diff every page of a model window holds the memory of the
// segment placed there, or none, and the merged table finds the same memory for every address as one entry a segment does
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_gwin.h"
enum { PG = 400, MAXS = 200, WB = 230 };   // WB: where the second window starts
static uint64_t win[PG];                       // page: segment id * 1000 + page inside it, 0 = none
static int make(gwin_seg *s, const gwin_seg *old, int no, uint64_t *id) {
    int n = 0, p = rand() % 5;
    while (p < PG && n < MAXS) {
        int len = 1 + rand() % 6; if (p + len > PG) break;
        int kept = 0;
        for (int i = 0; i < no; i++) if (old[i].lo >= (uint64_t)p && old[i].lo < (uint64_t)p + 3 && rand() % 4) { s[n++] = old[i]; p = (int)old[i].hi; kept = 1; break; }
        if (!kept) { s[n++] = (gwin_seg){p, p + len, ++*id}; p += len; }
        if (rand() % 2) p += rand() % 5;
    }
    return n;
}
int main(void) {
    srand(7); gwin_seg a[MAXS], b[MAXS]; int na = 0; uint64_t id = 0; long ops = 0, merged = 0, all = 0;
    for (int r = 0; r < 20000; r++) {
        int nb = r % 50 == 49 ? 0 : make(b, a, na, &id);
        gwin_op op[3 * MAXS]; int k = vka_gwin_diff(a, na, b, nb, op); ops += k;
        assert(k <= 2 * nb + na);
        for (int i = 0; i < k; i++) for (int j = i + 1; j < k; j++) assert(op[i].hi <= op[j].lo || op[j].hi <= op[i].lo);
        for (int i = 0; i < k; i++) for (uint64_t p = op[i].lo; p < op[i].hi; p++) win[p] = op[i].seg < 0 ? 0 : b[op[i].seg].id * 1000 + (p - b[op[i].seg].lo);
        uint64_t want[PG] = {0}; for (int i = 0; i < nb; i++) for (uint64_t p = b[i].lo; p < b[i].hi; p++) want[p] = b[i].id * 1000 + (p - b[i].lo);
        assert(!memcmp(win, want, sizeof win));
        // the table: segments with their own address 1000000 + 1000 * i, some outside the window
        uint64_t lo[MAXS], hi[MAXS], bda[MAXS], own[MAXS]; uint8_t on[MAXS];
        for (int i = 0; i < nb; i++) { lo[i] = b[i].lo; hi[i] = b[i].hi; own[i] = bda[i] = 1000000 + 1000 * (uint64_t)i; on[i] = rand() % 8 == 0 ? 0 : hi[i] <= WB ? 1 : lo[i] >= WB ? 2 : 0; }
        int t = vka_gwin_runs(lo, hi, bda, on, nb, (uint64_t[]){0, WB}, (uint64_t[]){5000, 9000}); merged += t; all += nb;
        for (int i = 1; i < t; i++) assert(lo[i] >= hi[i - 1]);
        for (int p = 0; p < PG; p++) {
            int e = -1, s = -1; for (int i = 0; i < t; i++) if (lo[i] <= (uint64_t)p && (uint64_t)p < hi[i]) e = i;
            for (int i = 0; i < nb; i++) if (b[i].lo <= (uint64_t)p && (uint64_t)p < b[i].hi) s = i;
            uint64_t at = e < 0 ? 0 : bda[e] + ((uint64_t)p - lo[e]), got = !at ? 0 : at < 9000 ? win[at - 5000] : at < 1000000 ? win[at - 9000 + WB] : b[(at - 1000000) / 1000].id * 1000 + (at - 1000000) % 1000;
            assert(got == (s < 0 ? 0 : want[p]));
        }
        memcpy(a, b, sizeof *b * (size_t)nb); na = nb;
    }
    printf("guest window: %ld binds over 20000 changes, %ld segments in %ld table entries: PASS\n", ops, all, merged);
}
