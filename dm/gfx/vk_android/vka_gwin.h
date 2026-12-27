// The guest window's bookkeeping (vka_mem.c "Guest window"), free of Vulkan so a unit test can check it (dm/host/tests/t_android_gwin.c)
#pragma once
#include <stdint.h>
typedef struct { uint64_t lo, hi, id; } gwin_seg;            // a placed segment: [lo, hi) and its id, unique for the process's life
typedef struct { uint64_t lo, hi; int seg; } gwin_op;        // [lo, hi) takes the memory of now[seg], or none (seg -1)
// What changes the window from the segments bound (b) to those placed now (n), both sorted by start and disjoint. The ops are disjoint, so their order does not matter: a
// segment gone is unbound only where no new one takes its place. Returns the ops, at most 2 * nn + nb of them (op's room)
static inline int vka_gwin_diff(const gwin_seg *b, int nb, const gwin_seg *n, int nn, gwin_op *op) {
    int k = 0;
    for (int i = 0, j = 0; j < nn; j++) {   // new ones
        while (i < nb && b[i].lo < n[j].lo) i++;
        if (i < nb && b[i].lo == n[j].lo && b[i].hi == n[j].hi && b[i].id == n[j].id) continue;
        op[k++] = (gwin_op){n[j].lo, n[j].hi, j};
    }
    for (int i = 0, j = 0; i < nb; i++) {   // gone ones, less what lies under a segment placed now
        uint64_t a = b[i].lo;
        while (j < nn && n[j].hi <= a) j++;
        if (j < nn && n[j].lo == b[i].lo && n[j].hi == b[i].hi && n[j].id == b[i].id) continue;
        for (int q = j; a < b[i].hi; q++) {
            uint64_t e = q < nn && n[q].lo < b[i].hi ? n[q].lo : b[i].hi;
            if (e > a) op[k++] = (gwin_op){a, e, -1};
            if (q >= nn || n[q].lo >= b[i].hi) break;
            a = n[q].hi;
        }
    }
    return k;
}
// The table's entries: consecutive segments of one window become one, from the first's start to the last's end, at the window's device address. on[i]: the window segment i
// lies in + 1 (window w starts at guest address base[w], device address win[w]), 0 = none: it keeps its own entry. The gaps between them hold no pool: the window has no
// memory there, so a read gives 0, as an address in no entry does. In place; returns the entries left
static inline int vka_gwin_runs(uint64_t *lo, uint64_t *hi, uint64_t *bda, const uint8_t *on, int k, const uint64_t *base, const uint64_t *win) {
    int o = 0, open = 0;
    for (int i = 0; i < k; i++) {
        if (on[i] && on[i] == open) { hi[o - 1] = hi[i]; continue; }
        uint64_t l = lo[i], h = hi[i], d = on[i] ? win[on[i] - 1] + (l - base[on[i] - 1]) : bda[i];
        lo[o] = l; hi[o] = h; bda[o] = d; o++;
        open = on[i];
    }
    return o;
}
