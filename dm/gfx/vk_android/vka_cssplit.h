// A compute program whose workgroup has more invocations than the device takes, run in parts. The Switch gives a workgroup 1,024 invocations; Arm's Mali takes 512
// (maxComputeWorkGroupInvocations), and a pipeline over the limit is invalid usage: Machlator (K1rAQu, MIT) found a scene black on a Mali-G68 behind such an exposure
// program. Where the invocations of a workgroup neither wait for each other nor share workgroup memory, a workgroup is only a way to count them, so the same groups can
// be dispatched once for each part of the workgroup, each part a pipeline of the same module: its LocalSize is the part's, and the invocation's place in the group gets
// the invocations of the parts before it added (the specialization constant VKCS_SPEC_FIRST). The idea is Machlator's (metal_runtime_group_rules.hpp split_group, which
// cuts x); the code is ours and cuts the last dimension that is not 1, so that a part's invocations are a run of the group's in LocalInvocationIndex order and its
// subgroups hold the invocations they held in the whole group.
// A program with a barrier or workgroup memory is left (its answer says why): it is made whole only where the driver says that a core holds its workgroup (vkcs_holds),
// else not at all. docs/reference/shaders.md "Compute workgroups over the device's invocations". Pure C (dm/tools/tests/test_cs_split.py)
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { VKCS_SPEC_FIRST = 0x5350, VKCS_PARTS_MAX = 16 };   // (the library's modules have no specialization constants)

// How many parts a workgroup of l invocations goes in: 1, it fits; 0, no such cut of its last dimension fits. *axis: the dimension cut
static inline uint32_t vkcs_parts(const uint32_t l[3], uint32_t max_inv, const uint32_t max_size[3], int *axis) {
    int a = l[2] > 1 ? 2 : l[1] > 1 ? 1 : 0; *axis = a;
    for (uint32_t n = 1; n <= VKCS_PARTS_MAX; n++) {
        if (l[a] % n) continue;
        uint32_t p[3] = {l[0], l[1], l[2]}; p[a] /= n;
        if ((uint64_t)p[0] * p[1] * p[2] <= max_inv && p[0] <= max_size[0] && p[1] <= max_size[1] && p[2] <= max_size[2]) return n;
    }
    return 0;
}

// The invocations of one program a Mali core holds at once, by PanVK's own numbers: core = VK_ARM_shader_core_builtins' shaderWarpsPerCore (which Mesa counts for a program
// with all 64 registers) * the subgroup size; threads = the pipeline's statistic "Threads" (2: at most 32 registers, twice the invocations fit). A workgroup that waits at a
// barrier needs all of its invocations on the core at once: over this number the GPU hangs until the kernel ends the job; up to it, it runs, though over the limit the driver
// gives (maxComputeWorkGroupInvocations, what a core holds of a program with every register). 0: the driver does not say
static inline uint32_t vkcs_holds(uint32_t core, uint64_t threads) { return threads > 16 ? 0 : core * (uint32_t)threads; }

typedef struct { uint32_t *w; size_t n, cap; int bad; } vkcs_out;
static inline void vkcs_put(vkcs_out *o, const uint32_t *x, size_t n) {
    if (o->n + n > o->cap) { size_t c = (o->n + n) * 2; uint32_t *p = realloc(o->w, c * 4); if (!p) { o->bad = 1; return; } o->w = p; o->cap = c; }
    memcpy(o->w + o->n, x, n * 4); o->n += n;
}

// The module with its workgroup cut in parts along axis: LocalSize divided there, and every read of LocalInvocationId's axis component and of LocalInvocationIndex moved
// by VKCS_SPEC_FIRST invocations along the axis. NULL with *why set when it cannot be: it has a barrier, workgroup memory, or reads the group in a form not known here
static inline uint32_t *vkcs_split(const uint32_t *w, size_t nw, uint32_t parts, int axis, size_t *on, const char **why) {
    *why = "not a SPIR-V module"; *on = 0;
    if (nw < 5 || w[0] != 0x07230203u || w[3] > nw * 4 || parts < 2 || axis < 0 || axis > 2) return NULL;
    uint32_t bound = w[3], id_loc = 0, id_idx = 0, uint_t = 0, size[3] = {0, 0, 0}; int entries = 0, sizes = 0; size_t deco = 0, func = 0;
    uint32_t *def = calloc(bound, 4), *ct = calloc(bound, 4); uint8_t *isc = calloc(bound, 1);   // def: an access chain's place + 1; isc: 1 = OpConstant of 32 bits, its value in ct
    vkcs_out o = {0}; const char *bad = NULL;
    if (!def || !ct || !isc) { bad = "out of memory"; goto out; }
    for (size_t i = 5; i < nw && !bad;) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16; const uint32_t *x = w + i;
        if (!n || i + n > nw) { bad = "malformed SPIR-V"; break; }
        switch (op) {
        case 15: entries++; if (n < 3 || x[1] != 5) bad = "not a compute module"; break;                      // OpEntryPoint, GLCompute
        case 16: case 331: if (n >= 6 && x[2] == 17) { sizes++; memcpy(size, x + 3, 12); } else if (n >= 3 && x[2] == 38) bad = "a LocalSizeId"; break;
        case 71:                                                                                            // OpDecorate
            if (!deco) deco = i;
            if (n >= 4 && x[2] == 1) bad = "specialization constants of its own";
            if (n >= 4 && x[2] == 11) {
                if (x[3] == 27) { if (id_loc) bad = "two LocalInvocationId variables"; id_loc = x[1]; }
                else if (x[3] == 29) { if (id_idx) bad = "two LocalInvocationIndex variables"; id_idx = x[1]; }
                else if (x[3] == 25) bad = "it reads WorkgroupSize";
                else if (x[3] == 28) bad = "it reads GlobalInvocationId";
                else if (x[3] == 38 || x[3] == 40) bad = "it reads its subgroup's place in the workgroup";
            }
            break;
        case 21: if (n >= 4 && x[2] == 32 && !x[3]) uint_t = x[1]; break;                                     // OpTypeInt 32 0
        case 43: if (n == 4 && x[2] < bound) { isc[x[2]] = 1; ct[x[2]] = x[3]; } break;                       // OpConstant
        case 54: if (!func) func = i; break;
        case 59: if (n >= 4 && x[3] == 4) bad = "it has workgroup memory"; break;                             // OpVariable Workgroup
        case 224: bad = "it has a barrier"; break;                                                          // OpControlBarrier
        default: break;
        }
        i += n;
    }
    if (!bad && (entries != 1 || sizes != 1 || !deco || !func || !uint_t)) bad = "a module of another form";
    if (!bad && size[axis] % parts) bad = "its LocalSize is not the library entry's";
    if (bad) goto out;
    // Every use of the two built-ins: an access chain of a constant component, loads of those chains and of the variables, and the declarations. Anything else is refused
    for (size_t i = 5; i < nw && !bad; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16; const uint32_t *x = w + i;
        if ((op == 65 || op == 66) && n >= 4 && id_loc && x[3] == id_loc) {
            if (n != 5 || x[4] >= bound || !isc[x[4]] || ct[x[4]] > 2 || x[2] >= bound) { bad = "it indexes LocalInvocationId by a value"; break; }
            def[x[2]] = (uint32_t)i + 1; continue;
        }
        if (op == 61 && n >= 4) continue;                          // OpLoad: rewritten below
        if (op < 54 && op != 12) continue;                         // names, the entry point's interface, types, constants
        if (op == 59 || op == 71 || op == 72) continue;
        // (a literal equal to an id is refused too: the shader is then not split and says so, never cut wrong)
        for (uint32_t k = 1; k < n; k++) if (x[k] && (x[k] == id_loc || x[k] == id_idx || (x[k] < bound && def[x[k]]))) {
            if (op == 248 || op == 249 || op == 250 || op == 246 || op == 247) break;   // labels and branches name blocks
            int typed = op != 62 && op != 63 && op != 64 && op != 99 && op != 228 && op != 254;   // x[2] is the result where there is a type: made here, not used
            if ((typed && k == 2) || (op == 12 && k == 4)) continue;                    // (OpExtInst's word 4 is the instruction's number)
            bad = "it uses LocalInvocationId other than by loads"; break;
        }
    }
    if (bad) goto out;
    uint32_t next = bound, first = next++, part = size[axis] / parts, stride = axis == 0 ? 1 : axis == 1 ? size[0] : size[0] * size[1];
    uint32_t c_stride = next++, first_idx = next++;
    vkcs_put(&o, w, 5);
    for (size_t i = 5; i < nw && !o.bad && !bad; i += w[i] >> 16) {
        uint32_t op = w[i] & 0xffff, n = w[i] >> 16; const uint32_t *x = w + i;
        if (i == deco) { uint32_t d[4] = {4u << 16 | 71, first, 1, VKCS_SPEC_FIRST}; vkcs_put(&o, d, 4); }
        if (i == func) {   // the first invocation of the part along the axis, and in LocalInvocationIndex
            uint32_t c[4 + 4 + 6] = {4u << 16 | 50, uint_t, first, 0, 4u << 16 | 43, uint_t, c_stride, stride, 6u << 16 | 52, uint_t, first_idx, 132, first, c_stride};
            vkcs_put(&o, c, id_idx ? 14 : 4);
        }
        if (op == 16 && x[2] == 17) { uint32_t m[6]; memcpy(m, x, 24); m[3 + axis] = part; vkcs_put(&o, m, 6); continue; }
        if (op == 61 && n >= 4 && (x[3] == id_loc || x[3] == id_idx || (x[3] < bound && def[x[3]])) && x[3]) {
            int whole = x[3] == id_loc && id_loc, index = x[3] == id_idx && id_idx;
            int comp = whole || index ? -1 : (int)ct[w[def[x[3]] - 1 + 4]];
            if (!whole && !index && comp != axis) { vkcs_put(&o, x, n); continue; }
            if (!whole && x[1] != uint_t) { bad = "it reads LocalInvocationId as another type"; break; }
            uint32_t raw = next++, ld[16]; if (n > 16) { bad = "malformed SPIR-V"; break; }
            memcpy(ld, x, n * 4); ld[2] = raw; vkcs_put(&o, ld, n);
            if (whole) {
                uint32_t e = next++, s = next++;
                uint32_t v[5 + 5 + 6] = {5u << 16 | 81, uint_t, e, raw, (uint32_t)axis, 5u << 16 | 128, uint_t, s, e, first, 6u << 16 | 82, x[1], x[2], s, raw, (uint32_t)axis};
                vkcs_put(&o, v, 16);
            } else { uint32_t a[5] = {5u << 16 | 128, uint_t, x[2], raw, index ? first_idx : first}; vkcs_put(&o, a, 5); }
            continue;
        }
        vkcs_put(&o, x, n);
    }
    // (a program that never reads its place along the axis does the same work in every part, as its invocations did)
    if (o.bad) bad = "out of memory";
    if (!bad) o.w[3] = next;
out:
    free(def); free(ct); free(isc);
    if (bad) { free(o.w); *why = bad; return NULL; }
    *why = NULL; *on = o.n; return o.w;
}
