// A compute shader's integer atomic adds to workgroup memory grouped by address across the subgroup first, so the invocations that add to the same word make one
// add between them. NVN's ATOMS.ADD is an OpAtomicIAdd on the shared array, one per invocation; in a histogram the invocations of a subgroup mostly fall in a few
// bins, and the adds to one word wait for each other (Pokopia's luminance histogram 2118ab534fac88c6, 64 bins, four adds of 1 per invocation: 13.6 ms of a 15 ms
// frame on an Adreno 830 in light areas, Banana Native's measurement). Here an add whose old value nothing reads, into a workgroup variable through one index,
// runs in up to VKA_ISUM_ROUNDS rounds: the subgroup takes the first remaining invocation's index (OpGroupNonUniformBroadcastFirst), the invocations with that
// index sum their values (OpGroupNonUniformIAdd Reduce) and the one OpGroupNonUniformElect picks makes the add; the invocations left after the last round add as
// before. Integer adds, so every word gets the same total. The rounds bound the extra work where a subgroup's indices are all different. The rewrite is right
// whichever invocations the driver runs together in a round (a round adds the sum of the invocations that are there and only those leave). After Ounce2NX
// (MIT), games/pokopia/custom_shaders/18a0cf8da9fd2fb4.glsl, which does this by hand for that one shader. Pure C (dm/tools/tests/test_isum.py)
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { IS_OpCapability = 17, IS_OpTypeBool = 20, IS_OpTypeInt = 21, IS_OpTypePointer = 32, IS_OpConstant = 43, IS_OpFunction = 54, IS_OpFunctionEnd = 56,
       IS_OpVariable = 59, IS_OpAccessChain = 65, IS_OpInBoundsAccessChain = 66, IS_OpIEqual = 170, IS_OpAtomicIAdd = 234, IS_OpPhi = 245, IS_OpLoopMerge = 246,
       IS_OpSelectionMerge = 247, IS_OpLabel = 248, IS_OpBranch = 249, IS_OpBranchConditional = 250, IS_OpGroupNonUniformElect = 333,
       IS_OpGroupNonUniformBroadcastFirst = 338, IS_OpGroupNonUniformIAdd = 349, IS_OpEntryPoint = 15 };
enum { IS_MAXSITE = 64, VKA_ISUM_ROUNDS_MAX = 4, IS_PER_ROUND = 57 };   // sites rewritten at most in a module; rounds at most; words a round adds at most (53, and 4 to close it)

// The module w (nw words) with each such add rewritten in `rounds` rounds (1..VKA_ISUM_ROUNDS_MAX): malloc'd, *out_nw words, *nsites the adds; NULL when there is
// none (or not a compute module, or a module without what the rewrite needs)
static inline uint32_t *vka_isum_spv(const uint32_t *w, size_t nw, int rounds, size_t *out_nw, int *nsites) {
    *nsites = 0; *out_nw = 0;
    if (rounds < 1) return NULL;
    if (rounds > VKA_ISUM_ROUNDS_MAX) rounds = VKA_ISUM_ROUNDS_MAX;
    if (nw < 5 || w[0] != 0x07230203u || w[1] < 0x10300) return NULL;   // the group operations need SPIR-V 1.3
    uint32_t bound = w[3];
    uint32_t *def = calloc((size_t)bound * 3, sizeof *def); if (!def) return NULL;
    uint32_t *cls = def + bound, *ityp = def + 2 * (size_t)bound;   // cls: a variable's storage class + 1; ityp: an OpTypeInt's width (32 only) + 1
    size_t i_fn = 0, i_cap = 0; uint32_t uty = 0, bty = 0, c3 = 0; int has61 = 0, has63 = 0, has64 = 0, compute = 1, entries = 0;
    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = w + i;
        if (!n || i + n > nw) { free(def); return NULL; }
        if (op == IS_OpCapability && n == 2) { if (!i_cap) i_cap = i; if (x[1] == 61) has61 = 1; if (x[1] == 63) has63 = 1; if (x[1] == 64) has64 = 1; }
        if (op == IS_OpEntryPoint) { entries++; if (x[1] != 5) compute = 0; }   // GLCompute only
        if (op == IS_OpFunction && !i_fn) i_fn = i;
        if (op == IS_OpTypeInt && n == 4 && x[1] < bound) { if (x[2] == 32) ityp[x[1]] = 33; if (x[2] == 32 && x[3] == 0 && !uty) uty = x[1]; }
        if (op == IS_OpTypeBool && n == 2 && !bty) bty = x[1];
        if (op >= 19 && op <= 39 && n >= 2 && x[1] < bound) def[x[1]] = (uint32_t)i + 1;
        else if (op == IS_OpLabel && n == 2 && x[1] < bound) def[x[1]] = (uint32_t)i + 1;
        else if (n >= 3 && x[2] < bound && ((op >= 41 && op <= 46) || op == 54 || op == 55 || op == 57 || op == 59 || op == 61 || op == 65 || op == 66 ||
                 (op >= 77 && op <= 83) || (op >= 109 && op <= 202) || (op >= 227 && op <= 242) || op == 245 || (op >= 333 && op <= 366))) def[x[2]] = (uint32_t)i + 1;
        if (op == IS_OpVariable && n >= 4 && x[2] < bound) cls[x[2]] = x[3] + 1;
        if (op == IS_OpConstant && n == 4 && x[1] == uty && uty && x[3] == 3 && !c3) c3 = x[2];
        i += n;
    }
    if (!compute || !entries || !i_fn || !uty || !bty || !i_cap) { free(def); return NULL; }
    #define IS_D(id) ((id) < bound && def[id] ? w + def[id] - 1 : NULL)
    // the adds: 32-bit integer, old value unread, into a workgroup variable through an access chain of one index (a 32-bit integer), not in a loop header's block
    // or a continue target
    size_t at[IS_MAXSITE]; uint32_t sidx[IS_MAXSITE]; int ns = 0;
    size_t fs0 = 0, fe0 = 0;
    for (size_t i = i_fn; i < nw && ns < IS_MAXSITE; i += w[i] >> 16) {
        if ((w[i] & 0xffff) == IS_OpFunction) { fs0 = i; for (fe0 = i; fe0 < nw && (w[fe0] & 0xffff) != IS_OpFunctionEnd; fe0 += w[fe0] >> 16) {} }
        if (w[i] != (7u << 16 | IS_OpAtomicIAdd)) continue;
        uint32_t rty = w[i + 1], r = w[i + 2], p = w[i + 3];
        if (rty >= bound || ityp[rty] != 33) continue;
        const uint32_t *ac = IS_D(p);
        if (!ac || ((ac[0] & 0xffff) != IS_OpAccessChain && (ac[0] & 0xffff) != IS_OpInBoundsAccessChain) || (ac[0] >> 16) != 5) continue;
        const uint32_t *base = IS_D(ac[3]);
        if (!base || (base[0] & 0xffff) != IS_OpVariable || cls[ac[3]] != 4 + 1) continue;   // Workgroup
        uint32_t ix = ac[4]; const uint32_t *ixd = IS_D(ix);
        if (!ixd || (ixd[0] >> 16) < 3 || ixd[1] >= bound || ityp[ixd[1]] != 33) continue;   // a 32-bit integer value (its result type)
        int used = 0;   // r anywhere in a function (operands are not decoded: a literal equal to r counts too, which only leaves an add as it was)
        for (size_t j = i_fn; j < nw && !used; j += w[j] >> 16) { if (j == i) continue; for (uint32_t k = 1; k < (w[j] >> 16); k++) if (w[j + k] == r) { used = 1; break; } }
        if (used) continue;
        size_t lb = 0; for (size_t j = fs0; j < i; j += w[j] >> 16) if ((w[j] & 0xffff) == IS_OpLabel) lb = j;
        int hdr = 0; for (size_t j = i; j < fe0; j += w[j] >> 16) { uint32_t op = w[j] & 0xffff; if (op == IS_OpLabel) break; if (op == IS_OpLoopMerge) hdr = 1; }
        for (size_t j = fs0; j < fe0 && !hdr && lb; j += w[j] >> 16) if ((w[j] & 0xffff) == IS_OpLoopMerge && w[j + 2] == w[lb + 1]) hdr = 1;   // a continue target
        if (hdr || !lb) continue;
        at[ns] = i; sidx[ns++] = ix;
    }
    if (!ns) { free(def); return NULL; }
    uint32_t nb = bound, k3 = c3 ? c3 : nb++;
    size_t cap = nw + 12 + (size_t)ns * (size_t)rounds * IS_PER_ROUND;
    uint32_t *o = malloc(cap * 4);
    uint32_t *ren = calloc(bound, sizeof *ren);   // a block label whose end moved into a new block → that block
    if (!o || !ren) { free(o); free(ren); free(def); return NULL; }
    size_t k = 0; uint32_t cur = 0;
    for (int q = 0; q < 5; q++) o[k++] = w[q];
    int si = 0;
    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i == i_cap) {
            if (!has61) { o[k++] = 2u << 16 | IS_OpCapability; o[k++] = 61; }
            if (!has63) { o[k++] = 2u << 16 | IS_OpCapability; o[k++] = 63; }
            if (!has64) { o[k++] = 2u << 16 | IS_OpCapability; o[k++] = 64; }
        }
        if (i == i_fn && !c3) { o[k++] = 4u << 16 | IS_OpConstant; o[k++] = uty; o[k++] = k3; o[k++] = 3; }
        if (op == IS_OpLabel) cur = w[i + 1];
        if (si < ns && i == at[si]) {
            uint32_t rty = w[i + 1], ptr = w[i + 3], scope = w[i + 4], sem = w[i + 5], val = w[i + 6], ix = sidx[si];
            uint32_t ixty = IS_D(ix)[1];
            uint32_t merge[VKA_ISUM_ROUNDS_MAX];
            for (int r = 0; r < rounds; r++) {
                uint32_t f = nb++, eq = nb++, s = nb++, el = nb++, t = nb++, add = nb++, a = nb++, e = nb++, m = nb++, old = nb++;
                merge[r] = m;
                o[k++] = 5u << 16 | IS_OpGroupNonUniformBroadcastFirst; o[k++] = ixty; o[k++] = f; o[k++] = k3; o[k++] = ix;
                o[k++] = 5u << 16 | IS_OpIEqual; o[k++] = bty; o[k++] = eq; o[k++] = ix; o[k++] = f;
                o[k++] = 3u << 16 | IS_OpSelectionMerge; o[k++] = m; o[k++] = 0;
                o[k++] = 4u << 16 | IS_OpBranchConditional; o[k++] = eq; o[k++] = t; o[k++] = e;
                o[k++] = 2u << 16 | IS_OpLabel; o[k++] = t;                                   // the invocations with that index: their sum, added by one of them
                o[k++] = 6u << 16 | IS_OpGroupNonUniformIAdd; o[k++] = rty; o[k++] = s; o[k++] = k3; o[k++] = 0; o[k++] = val;   // Reduce
                o[k++] = 4u << 16 | IS_OpGroupNonUniformElect; o[k++] = bty; o[k++] = el; o[k++] = k3;
                o[k++] = 3u << 16 | IS_OpSelectionMerge; o[k++] = a; o[k++] = 0;
                o[k++] = 4u << 16 | IS_OpBranchConditional; o[k++] = el; o[k++] = add; o[k++] = a;
                o[k++] = 2u << 16 | IS_OpLabel; o[k++] = add;
                o[k++] = 7u << 16 | IS_OpAtomicIAdd; o[k++] = rty; o[k++] = old; o[k++] = ptr; o[k++] = scope; o[k++] = sem; o[k++] = s;
                o[k++] = 2u << 16 | IS_OpBranch; o[k++] = a;
                o[k++] = 2u << 16 | IS_OpLabel; o[k++] = a;
                o[k++] = 2u << 16 | IS_OpBranch; o[k++] = m;
                o[k++] = 2u << 16 | IS_OpLabel; o[k++] = e;                                   // the others: the next round, or their own adds after the last
            }
            for (uint32_t q = 0; q < n; q++) o[k++] = w[i + q];
            for (int r = rounds - 1; r >= 0; r--) {
                o[k++] = 2u << 16 | IS_OpBranch; o[k++] = merge[r];
                o[k++] = 2u << 16 | IS_OpLabel; o[k++] = merge[r];
            }
            if (cur < bound) ren[cur] = merge[0];   // the input block's end is now in the outer merge (the last one made from it)
            si++; i += n; continue;
        }
        for (uint32_t q = 0; q < n; q++) o[k++] = w[i + q];
        i += n;
    }
    for (size_t j = 5; j < k; j += o[j] >> 16) {   // phis naming a split block as their parent name the block its end went to
        if ((o[j] & 0xffff) != IS_OpPhi) continue;
        for (uint32_t p = 4; p < (o[j] >> 16); p += 2) { uint32_t b = o[j + p]; if (b < bound && ren[b]) o[j + p] = ren[b]; }
    }
    #undef IS_D
    o[3] = nb; *out_nw = k; *nsites = ns;
    free(ren); free(def);
    return o;
}
