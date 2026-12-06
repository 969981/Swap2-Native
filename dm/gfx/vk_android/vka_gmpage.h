// Raw global memory's page map: a word per 4 KiB guest page after the pool table (vka_draw.c gmem_map), and the library modules' table searches made to read it first.
// The library's raw helpers (dm/gfx/tools/vk_android_spv.py loop_pool_search, _cached_load_fn) keep the pool entry of their last access; any other address searches the
// table in a loop of 13 dependent steps, two table reads each (no chunk hint: the hint words vka_gmem_hint.h writes are read by no library). In Ocarina of Time every
// invocation's first access through each helper misses, so most raw accesses search. The page map's word for page p (by its low VKA_GMPAGE_BITS bits) holds the entry that
// search answers for every address of the page, tagged with the page's high bits: entry | (p >> VKA_GMPAGE_BITS) << 13, 0 = none. At module load (vka_shader.c
// spv_module) each search loop's start is rewritten: where the word's tag matches, the loop starts at that entry with step 0, so it runs once and its one step takes the
// entry (its start is at or below the address); else it starts at entry 0 with the first step, as built. The search's result is the same either way, so nothing else in
// the module changes and no library is rebuilt. After DroidPlay Core d5d9f69f (MIT; its helpers have chunk hints and a different form, so this is written for ours):
// 152,000 of 177,000 misses a frame searched there in Kokiri Forest, GPU p50 25.22 -> 25.02 ms. Pure C, no Vulkan (dm/tools/tests/test_gmpage.py)
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// A page is 1 << shift bytes (vka_draw.c: DM_VK_GMEM_PAGE_KB, 16 KiB by default: Ocarina of Time places 1,887 MiB, 121,000 such pages, which 4 KiB pages would make
// 483,000 for the map's 262,144 words). The page number must fit 32 bits, so only addresses below 2^(32 + shift) are looked up (high word below 1 << shift)
enum { VKA_GMPAGE_BITS = 18, VKA_GMPAGE_IBITS = 13 };   // 2^18 words; 13 entry bits (vka_draw.c VKA_GMEM_MAP_ENTRIES)
#define VKA_GMPAGE_BYTES (4u << VKA_GMPAGE_BITS)

// The page map pm (VKA_GMPAGE_BYTES) of a table whose entries 1..k hold [lo[i], hi[i]) sorted by start (entry i + 1 = lo[i]). A page is mapped to entry i + 1 when it lies
// wholly in [lo[i], hi[i]) and below the next entry's start: the search, which takes the last entry starting at or below an address, then answers i + 1 for each of its
// addresses. A page whose word another page took first is left to the search (its tag differs). Returns the pages mapped; *lost: those left for a taken word
static inline int vka_gmpage_fill(uint32_t *pm, const uint64_t *lo, const uint64_t *hi, int k, int shift, int *lost) {
    memset(pm, 0, VKA_GMPAGE_BYTES);
    int got = 0; *lost = 0;
    const uint64_t pmax = 1ull << 32;   // the first page the shader does not look up
    for (int i = 0; i < k && i + 1 < (1 << VKA_GMPAGE_IBITS); i++) {
        uint64_t end = hi[i]; if (i + 1 < k && lo[i + 1] < end) end = lo[i + 1];
        uint64_t p = (lo[i] + (1ull << shift) - 1) >> shift, last = end >> shift;
        if (last > pmax) last = pmax;
        for (; p < last; p++) {
            uint32_t *w = &pm[p & ((1u << VKA_GMPAGE_BITS) - 1)];
            if (*w) { (*lost)++; continue; }
            *w = (uint32_t)(p >> VKA_GMPAGE_BITS) << VKA_GMPAGE_IBITS | (uint32_t)(i + 1); got++;
        }
    }
    return got;
}
// The entry the rewritten search takes for address a (the shader's arithmetic): the word's entry when its tag matches, else 0 (the loop then searches as built)
static inline uint32_t vka_gmpage_entry(const uint32_t *pm, uint64_t a, int shift) {
    uint32_t y = (uint32_t)(a >> 32), x = (uint32_t)a, pg = y << (32 - shift) | x >> shift, w = pm[pg & ((1u << VKA_GMPAGE_BITS) - 1)];
    uint32_t e = w & ((1u << VKA_GMPAGE_IBITS) - 1);
    return e && w >> VKA_GMPAGE_IBITS == pg >> VKA_GMPAGE_BITS && y < 1u << shift ? e : 0;
}

enum { GP_OpTypeInt = 21, GP_OpConstant = 43, GP_OpFunction = 54, GP_OpLoad = 61, GP_OpAccessChain = 65, GP_OpBitcast = 124, GP_OpIAdd = 128, GP_OpLogicalOr = 166,
       GP_OpLogicalAnd = 167, GP_OpSelect = 169, GP_OpIEqual = 170, GP_OpINotEqual = 171, GP_OpULessThan = 176, GP_OpULessThanEqual = 178, GP_OpShiftRightLogical = 194,
       GP_OpShiftLeftLogical = 196, GP_OpBitwiseOr = 197, GP_OpBitwiseAnd = 199, GP_OpPhi = 245, GP_OpLoopMerge = 246, GP_OpLabel = 248, GP_OpBranch = 249 };
enum { GP_MAX = 64, GP_NC = 9, GP_LOOKUP = 120 };   // loops rewritten at most in a module; constants used; words the lookup adds per loop at most (99)
typedef struct { size_t br, ia, ib; uint32_t ity, T, bty, tab, acty, c0, wty, X, Y, init0, init1, pre, s0c, st0, aty; } gp_loop;   // br: the pre-header's OpBranch; ia, ib: the index and step phis; s0c, st0: their new starts

// id with the bit casts that make it taken off (a few at most): the value whose bits it is
static inline uint32_t gp_peel(const uint32_t *w, const uint32_t *def, uint32_t bound, uint32_t id) {
    for (int k = 0; k < 4 && id < bound && def[id] && (w[def[id] - 1] & 0xffff) == GP_OpBitcast && (w[def[id] - 1] >> 16) == 4; k++) id = w[def[id] - 1 + 3];
    return id;
}
// The module w (nw words) with each search loop of the library's form starting from the page map at table word base (VKA_GMEM_MAP_ENTRIES * 8): malloc'd, *out_nw words,
// *nloops the loops rewritten; NULL when there is none (*nloops 0) or a loop of the right start is not of the form (*nloops -1, the module is left as built)
static inline uint32_t *vka_gmpage_spv(const uint32_t *w, size_t nw, uint32_t base, int shift, size_t *out_nw, int *nloops) {
    *nloops = 0; *out_nw = 0;
    if (nw < 5 || w[0] != 0x07230203u || shift < 12 || shift > 20) return NULL;
    uint32_t bound = w[3];
    uint32_t *def = calloc((size_t)bound * 2, sizeof *def); if (!def) return NULL;   // def[id]: its defining instruction's word + 1; cv[id]: a 32-bit constant's value + 1
    uint32_t *cv = def + bound;
    size_t i_fn = 0;
    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (!n || i + n > nw) { free(def); return NULL; }
        if (op == GP_OpFunction && !i_fn) i_fn = i;
        if (op == GP_OpTypeInt && n == 4 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i + 1;
        else if (op == GP_OpLabel && n == 2 && w[i + 1] < bound) def[w[i + 1]] = (uint32_t)i + 1;
        else if (n >= 3 && w[i + 2] < bound && (op == GP_OpConstant || op == 55 || op == 81 || op == 83 || op == GP_OpLoad || op == GP_OpAccessChain || op == GP_OpBitcast || (op >= GP_OpIAdd && op <= 200) || op == GP_OpPhi)) def[w[i + 2]] = (uint32_t)i + 1;
        if (op == GP_OpConstant && n == 4 && w[i + 2] < bound) cv[w[i + 2]] = w[i + 3] + 1;
        i += n;
    }
    #define GP_D(id) ((id) < bound && def[id] ? w + def[id] - 1 : NULL)
    #define GP_C(id, v) ((id) < bound && cv[id] == (uint32_t)(v) + 1)
    gp_loop L[GP_MAX]; int nl = 0, bad = 0;
    for (size_t i = i_fn; i_fn && i < nw && !bad; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != GP_OpLoopMerge || (w[i] >> 16) != 4 || !(w[i + 3] & 2)) continue;   // DontUnroll
        // the header: OpLabel, two OpPhi, OpLoopMerge
        size_t ib = i - 7, ia = ib - 7;
        if (ia < 7 || w[ia] != (7u << 16 | GP_OpPhi) || w[ib] != (7u << 16 | GP_OpPhi) || w[ia - 2] != (2u << 16 | GP_OpLabel)) continue;
        uint32_t cont = w[i + 2], hdr = w[ia - 1];
        // each phi: (init, pre), (back, cont) in either order
        int ka = w[ia + 4] == cont ? 5 : 3, kb = w[ib + 4] == cont ? 5 : 3;
        uint32_t pre = w[ia + ka + 1], a0 = w[ia + ka], b0 = w[ib + kb], aback = w[ia + (ka == 3 ? 5 : 3)], bback = w[ib + (kb == 3 ? 5 : 3)];
        if (w[ia + (ka == 3 ? 6 : 4)] != cont || w[ib + kb + 1] != pre || w[ib + (kb == 3 ? 6 : 4)] != cont || w[ia + 1] != w[ib + 1]) continue;
        if (GP_C(a0, 4096) && GP_C(b0, 0)) { size_t t = ia; ia = ib; ib = t; int tk = ka; ka = kb; kb = tk; uint32_t u = a0; a0 = b0; b0 = u; u = aback; aback = bback; bback = u; }
        if (!GP_C(a0, 0) || !GP_C(b0, 4096)) continue;   // not a table search
        uint32_t idx = w[ia + 2], st = w[ib + 2], ity = w[ia + 1];
        // idx's back value: Select(cmp, idx + st, idx); st's: st >> 1
        const uint32_t *sel = GP_D(aback), *shr = GP_D(bback);
        if (!sel || sel[0] != (6u << 16 | GP_OpSelect) || sel[5] != idx || !shr || (shr[0] & 0xffff) != GP_OpShiftRightLogical || shr[3] != st) { bad = 1; break; }
        const uint32_t *nx = GP_D(sel[4]);
        if (!nx || nx[0] != (5u << 16 | GP_OpIAdd) || !((nx[3] == idx && nx[4] == st) || (nx[3] == st && nx[4] == idx))) { bad = 1; break; }
        // cmp = start(nx) <= (Y:X): Or(ULessThan(s1, Y), And(IEqual(s1, Y), ULessThanEqual(s0, X))), s0 / s1 table words of the loop
        const uint32_t *orr = GP_D(sel[3]);
        if (!orr || orr[0] != (5u << 16 | GP_OpLogicalOr)) { bad = 1; break; }
        const uint32_t *lt = NULL, *an = NULL;
        for (int q = 0; q < 2; q++) { const uint32_t *x = GP_D(orr[3 + q]); if (x && (x[0] & 0xffff) == GP_OpULessThan) lt = x; else if (x && (x[0] & 0xffff) == GP_OpLogicalAnd) an = x; }
        if (!lt || !an) { bad = 1; break; }
        const uint32_t *eq = NULL, *le = NULL;
        for (int q = 0; q < 2; q++) { const uint32_t *x = GP_D(an[3 + q]); if (x && (x[0] & 0xffff) == GP_OpIEqual) eq = x; else if (x && (x[0] & 0xffff) == GP_OpULessThanEqual) le = x; }
        if (!eq || !le) { bad = 1; break; }
        // the operands seen through bit casts (the translator's helper compares the words read as floats, cast to integers: loop_pool_search keeps its form)
        uint32_t l3 = gp_peel(w, def, bound, lt[3]), l4 = gp_peel(w, def, bound, lt[4]), e3 = gp_peel(w, def, bound, eq[3]), e4 = gp_peel(w, def, bound, eq[4]);
        uint32_t s0id = gp_peel(w, def, bound, le[3]), X = gp_peel(w, def, bound, le[4]), Y = l4;
        if (!((e3 == l3 && e4 == l4) || (e3 == l4 && e4 == l3))) { bad = 1; break; }
        const uint32_t *s1 = GP_D(l3), *s0 = GP_D(s0id);
        if (!s1 || !s0 || (s1[0] & 0xffff) != GP_OpLoad || (s0[0] & 0xffff) != GP_OpLoad || s1[1] != s0[1]) { bad = 1; break; }
        const uint32_t *ac = GP_D(s0[3]);
        if (!ac || ac[0] != (6u << 16 | GP_OpAccessChain)) { bad = 1; break; }
        // X and Y: 32-bit integers of one type, the table word's type or one cast from it
        const uint32_t *xd = GP_D(X), *yd = GP_D(Y);
        if (!xd || !yd || xd[1] != yd[1]) { bad = 1; break; }
        const uint32_t *tt = GP_D(xd[1]), *it = GP_D(ity), *wt = GP_D(s0[1]);
        if (!tt || tt[0] != (4u << 16 | GP_OpTypeInt) || tt[2] != 32 || !it || it[0] != (4u << 16 | GP_OpTypeInt) || it[2] != 32 || !wt || wt[0] != (4u << 16 | GP_OpTypeInt) || wt[2] != 32) { bad = 1; break; }
        // the pre-header ends in OpBranch to the header
        const uint32_t *pl = GP_D(pre); if (!pl) { bad = 1; break; }
        size_t br = 0;
        for (size_t j = (size_t)(pl - w) + 2; j < nw; j += w[j] >> 16) { uint32_t op = w[j] & 0xffff; if (op == GP_OpLabel || op == 56) break; br = j; }
        if (!br || w[br] != (2u << 16 | GP_OpBranch) || w[br + 1] != hdr) { bad = 1; break; }
        if (nl == GP_MAX) { bad = 1; break; }
        const uint32_t *ix = GP_D(ac[5]); uint32_t aity = ix ? ix[1] : ity;
        L[nl++] = (gp_loop){br, ia, ib, ity, xd[1], orr[1], ac[3], ac[1], ac[4], s0[1], X, Y, a0, b0, pre, 0, 0, aity};
    }
    if (bad || !nl) { free(def); *nloops = bad ? -1 : 0; return NULL; }
    for (int k = 1; k < nl; k++) if (L[k].wty != L[0].wty) { free(def); *nloops = -1; return NULL; }
    // the constants of the table word's type T (every lookup computes in it): the module's own, else new
    uint32_t T = L[0].wty, cval[GP_NC] = {32 - (uint32_t)shift, (uint32_t)shift, (1u << VKA_GMPAGE_BITS) - 1, base, (1u << VKA_GMPAGE_IBITS) - 1, VKA_GMPAGE_IBITS, VKA_GMPAGE_BITS, 0, 1u << shift};
    uint32_t cs[GP_NC] = {0}, nb = bound;
    for (size_t i = 5; i < i_fn; i += w[i] >> 16)
        if (w[i] == (4u << 16 | GP_OpConstant) && w[i + 1] == T) for (int c = 0; c < GP_NC; c++) if (!cs[c] && w[i + 3] == cval[c]) cs[c] = w[i + 2];
    int newc = 0; for (int c = 0; c < GP_NC; c++) if (!cs[c]) { cs[c] = nb++; newc++; }
    size_t cap = nw + 4 * (size_t)newc + (size_t)nl * GP_LOOKUP;
    uint32_t *o = malloc(cap * 4); if (!o) { free(def); *nloops = -1; return NULL; }
    for (int q = 0; q < nl; q++) { L[q].s0c = nb++; L[q].st0 = nb++; }
    size_t k = 0;
    for (int q = 0; q < 5; q++) o[k++] = w[q];
    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16;
        if (i == i_fn) for (int c = 0; c < GP_NC; c++) if (cs[c] >= bound) { o[k++] = 4u << 16 | GP_OpConstant; o[k++] = T; o[k++] = cs[c]; o[k++] = cval[c]; }
        for (int q = 0; q < nl; q++) if (L[q].br == i) {   // before the pre-header's branch: page = Y << (32 - shift) | X >> shift; word = table[base + (page & mask)];
            const gp_loop *f = &L[q]; uint32_t U = T, B = f->bty, X = f->X, Y = f->Y;   // ok = its entry is not 0, its tag is page >> 18 and Y < 1 << shift
            if (f->T != U) { X = nb++; Y = nb++; o[k++] = 4u << 16 | GP_OpBitcast; o[k++] = U; o[k++] = X; o[k++] = f->X; o[k++] = 4u << 16 | GP_OpBitcast; o[k++] = U; o[k++] = Y; o[k++] = f->Y; }
            uint32_t yh = nb++, xl = nb++, pg = nb++, sl = nb++, wi = nb++, wix = nb++, pp = nb++, pv = nb++, pvu = nb++, pe = nb++, pt = nb++, tg = nb++, k1 = nb++, k2 = nb++,
                     k3 = nb++, hc = nb++, ok = nb++, pei = nb++;
            o[k++] = 5u << 16 | GP_OpShiftLeftLogical; o[k++] = U; o[k++] = yh; o[k++] = Y; o[k++] = cs[0];
            o[k++] = 5u << 16 | GP_OpShiftRightLogical; o[k++] = U; o[k++] = xl; o[k++] = X; o[k++] = cs[1];
            o[k++] = 5u << 16 | GP_OpBitwiseOr; o[k++] = U; o[k++] = pg; o[k++] = yh; o[k++] = xl;
            o[k++] = 5u << 16 | GP_OpBitwiseAnd; o[k++] = U; o[k++] = sl; o[k++] = pg; o[k++] = cs[2];
            o[k++] = 5u << 16 | GP_OpIAdd; o[k++] = U; o[k++] = wi; o[k++] = sl; o[k++] = cs[3];
            if (U != f->aty) { o[k++] = 4u << 16 | GP_OpBitcast; o[k++] = f->aty; o[k++] = wix; o[k++] = wi; } else wix = wi;
            o[k++] = 6u << 16 | GP_OpAccessChain; o[k++] = f->acty; o[k++] = pp; o[k++] = f->tab; o[k++] = f->c0; o[k++] = wix;
            o[k++] = 4u << 16 | GP_OpLoad; o[k++] = f->wty; o[k++] = pv; o[k++] = pp;
            pvu = pv;
            o[k++] = 5u << 16 | GP_OpBitwiseAnd; o[k++] = U; o[k++] = pe; o[k++] = pvu; o[k++] = cs[4];
            o[k++] = 5u << 16 | GP_OpShiftRightLogical; o[k++] = U; o[k++] = pt; o[k++] = pvu; o[k++] = cs[5];
            o[k++] = 5u << 16 | GP_OpShiftRightLogical; o[k++] = U; o[k++] = tg; o[k++] = pg; o[k++] = cs[6];
            o[k++] = 5u << 16 | GP_OpINotEqual; o[k++] = B; o[k++] = k1; o[k++] = pe; o[k++] = cs[7];
            o[k++] = 5u << 16 | GP_OpIEqual; o[k++] = B; o[k++] = k2; o[k++] = pt; o[k++] = tg;
            o[k++] = 5u << 16 | GP_OpLogicalAnd; o[k++] = B; o[k++] = k3; o[k++] = k1; o[k++] = k2;
            o[k++] = 5u << 16 | GP_OpULessThan; o[k++] = B; o[k++] = hc; o[k++] = Y; o[k++] = cs[8];
            o[k++] = 5u << 16 | GP_OpLogicalAnd; o[k++] = B; o[k++] = ok; o[k++] = k3; o[k++] = hc;
            if (U != f->ity) { o[k++] = 4u << 16 | GP_OpBitcast; o[k++] = f->ity; o[k++] = pei; o[k++] = pe; } else pei = pe;
            o[k++] = 6u << 16 | GP_OpSelect; o[k++] = f->ity; o[k++] = f->s0c; o[k++] = ok; o[k++] = pei; o[k++] = f->init0;   // the start index: the page's entry, else 0
            o[k++] = 6u << 16 | GP_OpSelect; o[k++] = f->ity; o[k++] = f->st0; o[k++] = ok; o[k++] = f->init0; o[k++] = f->init1;   // the start step: 0 (one pass), else as built
        }
        for (uint32_t q = 0; q < n; q++) o[k + q] = w[i + q];
        for (int q = 0; q < nl; q++) {   // the phis' operands from the pre-header: the new starts
            const gp_loop *f = &L[q];
            if (i == f->ia || i == f->ib) for (int p = 3; p < 7; p += 2) if (w[i + p + 1] == f->pre) o[k + p] = i == f->ia ? f->s0c : f->st0;
        }
        k += n; i += n;
    }
    #undef GP_D
    #undef GP_C
    free(def);
    o[3] = nb; *out_nw = k; *nloops = nl;
    return o;
}
