// Virtual pool windows' bookkeeping (vka_vpool.c), free of Vulkan so a unit test can check it (dm/host/tests/t_android_vpool.c).
// A window is one sparse buffer over a slice of an NVN virtual (sparse) pool's address range. What the game maps into the slice is kept as runs: [lo, hi) of the window
// (bytes from its start) -> the host address of the physical pool's byte at lo; adjacent runs whose physical addresses continue are one. What the window binds follows
// from the runs and the placed segments (vka_mem.c): each run is cut where its physical bytes change segment, and a piece is bound at its segment's memory offset when
// the device's sparse block allows it (the piece's start, end and memory offset multiples of the block, or the whole blocks inside it when its start and its memory offset
// are the same distance into a block). Physical bytes no segment holds yet are not bound (counted). Two virtual offsets over one physical page are two binds of one memory
// (sparseResidencyAliased).
#pragma once
#include <stdint.h>
typedef struct { uint64_t lo, hi, phys; } vpp_run;                // window [lo, hi) -> host address of the physical byte at lo
typedef struct { uint64_t lo, hi, id; } vpp_seg;                  // a placed segment: host [lo, hi), its id (unique for the process's life)
typedef struct { uint64_t lo, hi, seg, memoff; int si; } vpp_bind;   // window [lo, hi) bound to segment seg's memory at memoff; si: the segment's index in the list vpp_want was given
typedef struct { uint64_t lo, hi, memoff; int si; } vpp_op;       // bind window [lo, hi) to segs[si]'s memory at memoff, or unbind it (si -1)
typedef struct { uint32_t k; uint64_t lo, n; } vpp_piece;         // a request's part in slice k: [lo, lo + n) of the slice

// Slice k of a pool of len bytes in slices of W: its window's size, rounded up to the sparse block al (a power of two). Only [0, min(W, len - k * W)) is ever bound
static inline uint64_t vpp_slice_len(uint32_t k, uint64_t W, uint64_t len) { uint64_t lo = (uint64_t)k * W; return lo >= len ? 0 : len - lo < W ? len - lo : W; }
static inline uint64_t vpp_slice_size(uint32_t k, uint64_t W, uint64_t len, uint64_t al) { uint64_t n = vpp_slice_len(k, W, len); return (n + al - 1) & ~(al - 1); }

// A request [voff, voff + n) of a pool of len bytes cut at slice edges; *beyond: its bytes at or past len (not in any window). → pieces, -1 more than max
static inline int vpp_cut(uint64_t voff, uint64_t n, uint64_t W, uint64_t len, vpp_piece *out, int max, uint64_t *beyond) {
    *beyond = 0;
    if (voff >= len) { *beyond = n; return 0; }
    if (n > len - voff) { *beyond = n - (len - voff); n = len - voff; }
    int k = 0;
    while (n) {
        uint32_t s = (uint32_t)(voff / W); uint64_t in = voff - (uint64_t)s * W, t = W - in < n ? W - in : n;
        if (k == max) return -1;
        out[k++] = (vpp_piece){s, in, t}; voff += t; n -= t;
    }
    return k;
}

static inline int vpp_joins(const vpp_run *a, const vpp_run *b) { return a->hi == b->lo && a->phys + (a->hi - a->lo) == b->phys; }   // b continues a
// Maps [lo, hi) to phys (phys 0: unmaps it) in the sorted, disjoint runs r[0, n): the runs it covers are cut or replaced, and neighbours whose physical bytes continue
// are joined. → the new count, -1 when it would pass cap (nothing changed)
static inline int vpp_apply(vpp_run *r, int n, int cap, uint64_t lo, uint64_t hi, uint64_t phys) {
    if (hi <= lo) return n;
    int a = 0, b; { int z = n; while (a < z) { int m = (a + z) / 2; if (r[m].hi <= lo) a = m + 1; else z = m; } }   // the first run ending after lo
    for (b = a; b < n && r[b].lo < hi; b++) {}                                                                      // [a, b): the runs it overlaps
    vpp_run put[3]; int np = 0;
    if (a < b && r[a].lo < lo) put[np++] = (vpp_run){r[a].lo, lo, r[a].phys};
    if (phys) put[np++] = (vpp_run){lo, hi, phys};
    if (a < b && r[b - 1].hi > hi) put[np++] = (vpp_run){hi, r[b - 1].hi, r[b - 1].phys + (hi - r[b - 1].lo)};
    int m = 0; for (int q = 0; q < np; q++) { if (m && vpp_joins(&put[m - 1], &put[q])) put[m - 1].hi = put[q].hi; else put[m++] = put[q]; }
    np = m;
    if (np && a > 0 && vpp_joins(&r[a - 1], &put[0])) { put[0].lo = r[a - 1].lo; put[0].phys = r[a - 1].phys; a--; }
    if (np && b < n && vpp_joins(&put[np - 1], &r[b])) { put[np - 1].hi = r[b].hi; b++; }
    int nn = n - (b - a) + np;
    if (nn > cap) return -1;
    int sh = a + np - b;   // the runs after the change move by sh
    if (sh > 0) for (int q = n - 1; q >= b; q--) r[q + sh] = r[q];
    else if (sh < 0) for (int q = b; q < n; q++) r[q + sh] = r[q];
    for (int q = 0; q < np; q++) r[a + q] = put[q];
    return nn;
}

static inline int vpp_seg_at(const vpp_seg *s, int ns, uint64_t a) {   // the last segment starting at or below a, -1 none
    int lo = 0, hi = ns - 1, hit = -1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (s[m].lo <= a) { hit = m; lo = m + 1; } else hi = m - 1; }
    return hit;
}
// What the window should bind: the runs r[0, n) over the placed segments s[0, ns) (sorted by lo, disjoint), with blocks of al bytes (a power of two). Pieces of one
// segment whose window range and memory offset both continue are one bind. *unplaced / *misaligned grow by the mapped bytes left out (no segment / off the block).
// → binds in out (sorted, disjoint), -1 more than max
static inline int vpp_want(const vpp_run *r, int n, const vpp_seg *s, int ns, uint64_t al, vpp_bind *out, int max, uint64_t *unplaced, uint64_t *misaligned) {
    int k = 0;
    for (int i = 0; i < n; i++)
        for (uint64_t at = r[i].lo; at < r[i].hi;) {
            uint64_t p = r[i].phys + (at - r[i].lo), end = r[i].hi;
            int q = vpp_seg_at(s, ns, p);
            if (q < 0 || p >= s[q].hi) {   // no segment: up to the next one's start
                if (q + 1 < ns && s[q + 1].lo - p < end - at) end = at + (s[q + 1].lo - p);
                *unplaced += end - at; at = end; continue;
            }
            if (s[q].hi - p < end - at) end = at + (s[q].hi - p);
            uint64_t mo = p - s[q].lo, alo = (at + al - 1) & ~(al - 1), ahi = end & ~(al - 1);
            if ((mo & (al - 1)) != (at & (al - 1)) || ahi <= alo) { *misaligned += end - at; at = end; continue; }
            *misaligned += (alo - at) + (end - ahi);
            uint64_t amo = mo + (alo - at);
            if (k && out[k - 1].hi == alo && out[k - 1].seg == s[q].id && out[k - 1].memoff + (out[k - 1].hi - out[k - 1].lo) == amo) out[k - 1].hi = ahi;
            else { if (k == max) return -1; out[k++] = (vpp_bind){alo, ahi, s[q].id, amo, q}; }
            at = end;
        }
    return k;
}
static inline int vpp_same(const vpp_bind *a, const vpp_bind *b) { return a->lo == b->lo && a->hi == b->hi && a->seg == b->seg && a->memoff == b->memoff; }
// From what is bound (b) to what is wanted (w), both sorted and disjoint: binds of what is new, unbinds of what went, less what a new bind covers anyway (a bind
// replaces what was bound there). The ops are pairwise disjoint, so their order in a batch does not matter. → ops, at most 2 * nw + nb (op's room)
static inline int vpp_diff(const vpp_bind *b, int nb, const vpp_bind *w, int nw, vpp_op *op) {
    int k = 0;
    for (int i = 0, j = 0; j < nw; j++) {
        while (i < nb && b[i].lo < w[j].lo) i++;
        if (i < nb && vpp_same(&b[i], &w[j])) continue;
        op[k++] = (vpp_op){w[j].lo, w[j].hi, w[j].memoff, w[j].si};
    }
    for (int i = 0, j = 0; i < nb; i++) {
        uint64_t a = b[i].lo;
        while (j < nw && w[j].hi <= a) j++;
        if (j < nw && vpp_same(&w[j], &b[i])) continue;
        for (int q = j; a < b[i].hi; q++) {
            uint64_t e = q < nw && w[q].lo < b[i].hi ? w[q].lo : b[i].hi;
            if (e > a) op[k++] = (vpp_op){a, e, 0, -1};
            if (q >= nw || w[q].lo >= b[i].hi) break;
            if (w[q].hi > a) a = w[q].hi;
        }
    }
    return k;
}
// Segment id goes: unbinds of every range bound to it (at most max; the rest stay in b), which leave b. op NULL: they only leave b (all of them; the caller made the
// unbinds first, and drops them from b once the batch was handed over). → ops (op NULL: ranges dropped)
static inline int vpp_gone(vpp_bind *b, int *nb, uint64_t id, vpp_op *op, int max) {
    int k = 0, m = 0;
    for (int i = 0; i < *nb; i++) {
        if (b[i].seg == id && (!op || k < max)) { if (op) op[k] = (vpp_op){b[i].lo, b[i].hi, 0, -1}; k++; continue; }
        b[m++] = b[i];
    }
    *nb = m;
    return k;
}
// What the game maps into the window that the window does not bind: the runs r[0, n) less the binds b[0, nb) (both sorted, disjoint), as ranges [lo, hi) of the window,
// adjacent ones joined. The GPU's lookups do not answer from the window there (vka_mem.c vw_gap_hit): those bytes go through the page table to their physical run, as
// without windows. → ranges, -1 more than max
static inline int vpp_gaps(const vpp_run *r, int n, const vpp_bind *b, int nb, uint64_t *lo, uint64_t *hi, int max) {
    int k = 0, j = 0;
    for (int i = 0; i < n; i++) {
        uint64_t a = r[i].lo;
        while (j < nb && b[j].hi <= a) j++;
        for (int q = j; a < r[i].hi; q++) {
            uint64_t e = q < nb && b[q].lo < r[i].hi ? b[q].lo : r[i].hi;
            if (e > a) {
                if (k && hi[k - 1] == a) hi[k - 1] = e;
                else { if (k == max) return -1; lo[k] = a; hi[k] = e; k++; }
            }
            if (q >= nb || b[q].lo >= r[i].hi) break;
            if (b[q].hi > a) a = b[q].hi;
        }
    }
    return k;
}
// Raw global memory's table (vka_mem.c vka_mem_chunks): entries ns of (sl, sh, sb) and windows nw of (wl, wh, wb), each list sorted and the two disjoint, merged by
// address into (lo, hi, bda), at most max. The entries come first: they are what the table held before windows (cut at max as then); windows fill the room left, in
// address order, and those past it (or with no device address) are left out. *dropped: windows left out for room. → the count
static inline int vpp_merge(const uint64_t *sl, const uint64_t *sh, const uint64_t *sb, int ns, const uint64_t *wl, const uint64_t *wh, const uint64_t *wb, int nw,
                            uint64_t *lo, uint64_t *hi, uint64_t *bda, int max, int *dropped) {
    int es = ns < max ? ns : max, room = max - es, n = 0, i = 0, w = 0, took = 0;
    *dropped = 0;
    while (i < es || w < nw) {
        if (w < nw && (i >= es || wl[w] < sl[i])) {
            if (wb[w]) { if (took < room) { lo[n] = wl[w]; hi[n] = wh[w]; bda[n] = wb[w]; n++; took++; } else ++*dropped; }
            w++; continue;
        }
        lo[n] = sl[i]; hi[n] = sh[i]; bda[n] = sb[i]; n++; i++;
    }
    return n;
}
