// Virtual pool windows' bookkeeping (dm/gfx/vk_android/vka_vpool_plan.h): random map and unmap requests over a model pool cut in slices, random sets of placed
// segments that come, stay and go; after each want and diff every page of each model window holds the segment memory the page table and the segments give it, where the
// sparse block allows it, or nothing; and every page the window maps but does not bind is in its gaps (vpp_gaps: the lookups' fallback), every other page not.
// Then raw global memory's merge of segment entries and windows (vpp_merge), and a request over more slices than a fixed list holds
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../gfx/vk_android/vka_vpool_plan.h"
enum { LEN = 400, W = 64, NS = (LEN + W - 1) / W, PHYS = 900, MAXS = 300, MAXR = 512 };
static uint64_t pt[LEN];               // virtual page -> physical page (from 1), 0 = unmapped
static uint64_t win[NS][W];            // window page -> segment id * 10000 + page in it + 1, 0 = nothing bound
static vpp_run run[NS][MAXR]; static int nrun[NS];
static vpp_bind bound[NS][MAXR]; static int nb[NS];
static int make_segs(vpp_seg *s, const vpp_seg *old, int no, uint64_t *id) {   // disjoint, sorted; some kept from before
    int n = 0; uint64_t p = 1 + (uint64_t)(rand() % 7);
    while (p < PHYS && n < MAXS) {
        int kept = 0;
        for (int i = 0; i < no; i++) if (old[i].lo >= p && old[i].lo < p + 4 && rand() % 3) { s[n++] = old[i]; p = old[i].hi; kept = 1; break; }
        if (!kept) { uint64_t len = 1 + (uint64_t)(rand() % 40); if (p + len > PHYS) break; s[n++] = (vpp_seg){p, p + len, ++*id}; p += len; }
        if (rand() % 3 == 0) p += (uint64_t)(rand() % 9);
    }
    return n;
}
static void map(uint64_t voff, uint64_t n, uint64_t phys) {   // phys: the first physical page (from 1), 0 = unmap
    vpp_piece pc[16]; uint64_t beyond = 0; int k = vpp_cut(voff, n, W, LEN, pc, 16, &beyond);
    assert(k >= 0);
    uint64_t sum = 0, at = voff;
    for (int i = 0; i < k; i++) {
        assert(pc[i].lo + pc[i].n <= vpp_slice_len(pc[i].k, W, LEN) && (uint64_t)pc[i].k * W + pc[i].lo == at);
        uint64_t ph = phys ? phys + (at - voff) : 0;
        int m = vpp_apply(run[pc[i].k], nrun[pc[i].k], MAXR, pc[i].lo, pc[i].lo + pc[i].n, ph);
        assert(m >= 0); nrun[pc[i].k] = m; sum += pc[i].n; at += pc[i].n;
    }
    assert(sum + beyond == n && (voff >= LEN ? beyond == n : beyond == (voff + n > LEN ? voff + n - LEN : 0)));
    for (uint64_t p = voff; p < voff + n && p < LEN; p++) pt[p] = phys ? phys + (p - voff) : 0;
}
static void check_runs(void) {   // the runs are the page table, sorted, disjoint and joined wherever the physical pages continue
    for (int s = 0; s < NS; s++) {
        uint64_t got[W] = {0};
        for (int i = 0; i < nrun[s]; i++) {
            assert(run[s][i].lo < run[s][i].hi && run[s][i].hi <= vpp_slice_len((uint32_t)s, W, LEN));
            if (i) assert(run[s][i - 1].hi <= run[s][i].lo && !vpp_joins(&run[s][i - 1], &run[s][i]));
            for (uint64_t p = run[s][i].lo; p < run[s][i].hi; p++) got[p] = run[s][i].phys + (p - run[s][i].lo);
        }
        for (uint64_t p = 0; p < vpp_slice_len((uint32_t)s, W, LEN); p++) assert(got[p] == pt[(uint64_t)s * W + p]);
    }
}
static uint64_t expect(int s, uint64_t x, uint64_t al, const vpp_seg *g, int ng) {   // what window page x of slice s should hold
    uint64_t len = vpp_slice_len((uint32_t)s, W, LEN), b0 = x & ~(al - 1), q0 = x < len ? pt[(uint64_t)s * W + x] : 0;
    if (!q0) return 0;
    int k = vpp_seg_at(g, ng, q0); if (k < 0 || q0 >= g[k].hi) return 0;
    if (((q0 - g[k].lo) & (al - 1)) != (x & (al - 1))) return 0;
    for (uint64_t y = b0; y < b0 + al; y++) {   // the whole block: mapped, one segment, physical pages in order
        if (y >= len) return 0;
        uint64_t q = pt[(uint64_t)s * W + y];
        if (!q || q != q0 + y - x || q < g[k].lo || q >= g[k].hi) return 0;
    }
    return g[k].id * 10000 + (q0 - g[k].lo) + 1;
}
static void apply_ops(int s, const vpp_op *op, int k, const vpp_seg *g) {
    for (int i = 0; i < k; i++) {
        assert(op[i].lo < op[i].hi && op[i].hi <= W);
        for (int j = i + 1; j < k; j++) assert(op[i].hi <= op[j].lo || op[j].hi <= op[i].lo);
        for (uint64_t p = op[i].lo; p < op[i].hi; p++) win[s][p] = op[i].si < 0 ? 0 : g[op[i].si].id * 10000 + op[i].memoff + (p - op[i].lo) + 1;
    }
}
static void check_gaps(int s) {   // a page is in a gap exactly when the window maps it (the page table) and binds nothing there
    uint64_t gl[MAXR], gh[MAXR]; int n = vpp_gaps(run[s], nrun[s], bound[s], nb[s], gl, gh, MAXR); assert(n >= 0);
    uint8_t in[W] = {0};
    for (int i = 0; i < n; i++) {
        assert(gl[i] < gh[i] && gh[i] <= W); if (i) assert(gh[i - 1] < gl[i]);   // sorted, disjoint, adjacent ones joined
        for (uint64_t p = gl[i]; p < gh[i]; p++) in[p] = 1;
    }
    for (uint64_t x = 0; x < W; x++) {
        int mapped = x < vpp_slice_len((uint32_t)s, W, LEN) && pt[(uint64_t)s * W + x];
        assert(in[x] == (mapped && !win[s][x]));
    }
    if (n) assert(vpp_gaps(run[s], nrun[s], bound[s], nb[s], gl, gh, n - 1) == -1 || n == 1);
}
static void check_merge(void) {   // vpp_merge: entries first, cut at max; windows in the room left, in address order; the result sorted
    for (int r = 0; r < 3000; r++) {
        uint64_t sl[40], sh[40], sb[40], wl[40], wh[40], wb[40], lo[90], hi[90], bd[90]; int ns = 0, nw = 0;
        for (uint64_t a = 1; a < 2000 && (ns < 40 || nw < 40);) {
            uint64_t len = 1 + (uint64_t)(rand() % 30);
            if (rand() % 2 && ns < 40) { sl[ns] = a; sh[ns] = a + len; sb[ns] = 100000 + a; ns++; }
            else if (nw < 40) { wl[nw] = a; wh[nw] = a + len; wb[nw] = rand() % 9 ? 200000 + a : 0; nw++; }
            a += len + (uint64_t)(rand() % 5);
        }
        int max = 1 + rand() % 85, drop = 0, n = vpp_merge(sl, sh, sb, ns, wl, wh, wb, nw, lo, hi, bd, max, &drop);
        int es = ns < max ? ns : max, wv = 0, got_s = 0, got_w = 0; for (int i = 0; i < nw; i++) wv += wb[i] != 0;
        assert(n <= max);
        for (int i = 0; i < n; i++) { if (i) assert(hi[i - 1] <= lo[i]); if (bd[i] >= 200000) { got_w++; assert(bd[i] == 200000 + lo[i]); } else { assert(bd[i] == 100000 + lo[i]); got_s++; } }
        assert(got_s == es && got_w == (wv < max - es ? wv : max - es) && drop == wv - got_w);
        for (int i = 0, k = 0; i < n; i++) if (bd[i] < 200000) { assert(lo[i] == sl[k] && hi[i] == sh[k]); k++; }   // the first es entries, in order
        int k = 0; for (int i = 0; i < nw && k < got_w; i++) if (wb[i]) { int f = 0; for (int j = 0; j < n; j++) f |= lo[j] == wl[i] && bd[j] == wb[i]; assert(f); k++; }   // the first windows
    }
}
int main(void) {
    srand(11); vpp_seg a[MAXS], b[MAXS]; int na = 0; uint64_t id = 0; long ops = 0, binds = 0, aliased = 0, gone = 0, offblock = 0, ngaps = 0;
    for (int r = 0; r < 6000; r++) {
        uint64_t al = r % 3 == 2 ? 2 : r % 3 == 1 ? 4 : 1;   // the sparse block in pages
        for (int q = 0; q < 6; q++) {   // requests
            uint64_t voff = (uint64_t)(rand() % (LEN + 20)), n = 1 + (uint64_t)(rand() % (rand() % 4 ? 12 : 140));
            map(voff, n, rand() % 4 ? 1 + (uint64_t)(rand() % (PHYS - 150)) : 0);
        }
        if (r % 100 == 99) map(0, LEN, 0);
        if (r % 7 == 0) { uint64_t p = 1 + (uint64_t)(rand() % 300); map(10, 9, p); map(200, 9, p); }   // one physical range at two virtual offsets
        check_runs();
        int ng = r % 50 == 49 ? 0 : make_segs(b, a, na, &id);
        for (int s = 0; s < NS; s++) {
            vpp_bind want[MAXR]; uint64_t un = 0, mis = 0;
            int nw = vpp_want(run[s], nrun[s], b, ng, al, want, MAXR, &un, &mis); assert(nw >= 0);
            uint64_t mapped = 0, bnd = 0; for (int i = 0; i < nrun[s]; i++) mapped += run[s][i].hi - run[s][i].lo;
            for (int i = 0; i < nw; i++) { assert(!(want[i].lo & (al - 1)) && !(want[i].hi & (al - 1)) && !(want[i].memoff & (al - 1))); if (i) assert(want[i - 1].hi <= want[i].lo); bnd += want[i].hi - want[i].lo; }
            assert(bnd + un + mis == mapped); offblock += (long)mis;
            vpp_op op[3 * MAXR]; int k = vpp_diff(bound[s], nb[s], want, nw, op); assert(k <= 2 * nw + nb[s]); ops += k;
            apply_ops(s, op, k, b);
            for (int i = 0; i < k; i++) binds += op[i].si >= 0;
            memcpy(bound[s], want, (size_t)nw * sizeof *want); nb[s] = nw;
            for (uint64_t x = 0; x < W; x++) assert(win[s][x] == expect(s, x, al, b, ng));
            check_gaps(s); ngaps++;
        }
        if (r % 100 == 99) for (int s = 0; s < NS; s++) assert(!nb[s]);   // everything unmapped: nothing bound
        if (r % 7 == 0 && win[10 / W][10 % W] && win[10 / W][10 % W] == win[200 / W][200 % W]) aliased++;   // the same memory behind two window pages
        if (ng && r % 2) {   // a segment given back: its ranges leave every window at once
            uint64_t gid = b[rand() % ng].id; int any = 0;
            for (int s = 0; s < NS; s++) {
                vpp_op op[MAXR]; vpp_bind keep[MAXR]; int nk = nb[s]; memcpy(keep, bound[s], (size_t)nb[s] * sizeof *keep);
                int k = vpp_gone(bound[s], &nb[s], gid, op, MAXR); any += k;
                assert(vpp_gone(keep, &nk, gid, NULL, 0) == k && nk == nb[s] && !memcmp(keep, bound[s], (size_t)nk * sizeof *keep));   // (op NULL: the same ranges leave)
                for (int i = 0; i < k; i++) { assert(op[i].si < 0); for (uint64_t p = op[i].lo; p < op[i].hi; p++) { assert(win[s][p] / 10000 == gid); win[s][p] = 0; } }
                for (int i = 0; i < nb[s]; i++) assert(bound[s][i].seg != gid);
                for (uint64_t x = 0; x < W; x++) assert(!win[s][x] || win[s][x] / 10000 != gid);
                check_gaps(s);
            }
            gone += any;
        }
        memcpy(a, b, (size_t)ng * sizeof *b); na = ng;
    }
    vpp_piece pc[4]; uint64_t beyond;   // a request past the pool's end, one across slices
    assert(vpp_cut(LEN + 5, 10, W, LEN, pc, 4, &beyond) == 0 && beyond == 10);
    assert(vpp_cut(W - 2, 4, W, LEN, pc, 4, &beyond) == 2 && pc[0].k == 0 && pc[0].lo == W - 2 && pc[0].n == 2 && pc[1].k == 1 && pc[1].lo == 0 && pc[1].n == 2 && !beyond);
    assert(vpp_cut(0, LEN, W, LEN, pc, 4, &beyond) == -1);
    {   // a request over more slices than 64 (vka_vpool.c sizes its list from the request: span / W + 2)
        enum { BIG = 1000 }; uint64_t len = BIG * 16, voff = 5, n = len - 10, span = n; int need = (int)(span / 16) + 2;
        vpp_piece *big = malloc((size_t)need * sizeof *big); int k = vpp_cut(voff, n, 16, len, big, need, &beyond); assert(k > 64 && k <= need && !beyond);
        uint64_t at = voff; for (int i = 0; i < k; i++) { assert((uint64_t)big[i].k * 16 + big[i].lo == at); at += big[i].n; } assert(at == voff + n);
        free(big);
    }
    check_merge();
    assert(vpp_slice_size(NS - 1, W, LEN, 4) == ((LEN - (NS - 1) * W + 3) & ~3ull) && vpp_slice_size(NS, W, LEN, 4) == 0);
    assert(aliased > 0 && gone > 0 && offblock > 0);
    printf("t_android_vpool: ok (%ld ops, %ld binds, %ld rounds with aliased pages, %ld ranges unbound for segments gone, %ld pages off the block, %ld gap checks, 3000 merges)\n", ops, binds, aliased, gone, offblock, ngaps);
    return 0;
}
