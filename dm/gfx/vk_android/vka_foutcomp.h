// The components of each colour output a pixel shader writes, read from its SPIR-V module. On Maxwell / Ampere the shader header's OMAP names the components of
// each render target the shader writes, and the hardware leaves the target's other components as they were. The translator declares every colour output as a vec4
// and stores only the components the OMAP enables (one access chain per component, or the whole vector), so in Vulkan the components it does not store are
// undefined: with them in the pipeline's colour write mask, a target the game reads back gets garbage there (an alpha a later pass blends with, a channel a
// post effect samples). vka_draw.c ANDs the write mask of each target with this answer. In one dump of 1175 pixel shaders, 23 store part of an output: R only,
// RGB without A, G and B. After Ounce2NX's 0.1.5 (MIT), which masks the hardware's unwritten channels the same way. Pure C (dm/tools/tests/test_foutcomp.py)
#pragma once
#include <stdint.h>
#include <stdlib.h>

enum { FC_OpEntryPoint = 15, FC_OpTypeInt = 21, FC_OpTypeFloat = 22, FC_OpTypeVector = 23, FC_OpTypePointer = 32, FC_OpConstant = 43, FC_OpFunction = 54,
       FC_OpFunctionCall = 57, FC_OpVariable = 59, FC_OpStore = 62, FC_OpCopyMemory = 63, FC_OpCopyMemorySized = 64, FC_OpAccessChain = 65,
       FC_OpInBoundsAccessChain = 66, FC_OpPtrAccessChain = 67, FC_OpInBoundsPtrAccessChain = 70, FC_OpDecorate = 71, FC_OpAtomicFirst = 227, FC_OpAtomicLast = 242,
       FC_DecLocation = 30, FC_DecIndex = 32, FC_SCOutput = 3 };
#ifndef VKA_FOUT_COMP_ALL
#define VKA_FOUT_COMP_ALL 0xffffffffu
#endif

// 4 bits per colour location 0..7 (bit 0 R .. bit 3 A, as VkColorComponentFlags): the components the module stores. A location it has no output for, or one whose
// stores it cannot follow (a pointer passed to a function or copied, an index not a constant, an output that is not a scalar or vector), or one never stored, keeps
// all four (the write mask as the game set it, as before). The second output of dual-source blending (Index 1) is left out. VKA_FOUT_COMP_ALL for no module
static inline uint32_t vka_fout_comp(const uint32_t *w, size_t nw) {
    if (!w || nw < 5 || w[0] != 0x07230203u || !w[3] || w[3] > (1u << 22)) return VKA_FOUT_COMP_ALL;
    uint32_t bound = w[3];
    // per id: info = location + 1 (bits 0-7) | Index 1 (bit 8) | an Output variable (bit 9) | component count of its pointee (bits 10-12) | the pointer type's
    // pointee is an Output (bit 13, on pointer types); val = a constant's value, a type's component count, a pointer type's pointee, an access chain's variable;
    // comp = an access chain's component + 1 (5: all), a variable's stored components (bits 0-3) and whether it is not followable (bit 4)
    uint32_t *info = calloc((size_t)bound * 3, sizeof *info); if (!info) return VKA_FOUT_COMP_ALL;
    uint32_t *val = info + bound, *comp = info + 2 * (size_t)bound;
    uint32_t r = VKA_FOUT_COMP_ALL;
    enum { LOC = 0xff, IDX1 = 1u << 8, OUTV = 1u << 9, NSH = 10, OUTP = 1u << 13, CHAIN = 1u << 14, ISCONST = 1u << 15 };
    for (size_t i = 5; i < nw;) {
        uint32_t op = w[i] & 0xffff, len = w[i] >> 16;
        if (!len || i + len > nw) goto out;
        const uint32_t *a = w + i;
        if (op == FC_OpDecorate && len >= 4 && a[1] < bound) {
            if (a[2] == FC_DecLocation && a[3] < 255) info[a[1]] = (info[a[1]] & ~LOC) | (a[3] + 1);
            else if (a[2] == FC_DecIndex && a[3] == 1) info[a[1]] |= IDX1;
        }
        else if ((op == FC_OpTypeFloat || op == FC_OpTypeInt) && len >= 3 && a[1] < bound) val[a[1]] = 1;
        else if (op == FC_OpTypeVector && len >= 4 && a[1] < bound) val[a[1]] = a[3] >= 2 && a[3] <= 4 && a[2] < bound && val[a[2]] == 1 ? a[3] : 0;
        else if (op == FC_OpTypePointer && len >= 4 && a[1] < bound && a[2] == FC_SCOutput) { info[a[1]] |= OUTP; val[a[1]] = a[3]; }
        else if (op == FC_OpConstant && len >= 4 && a[2] < bound) { info[a[2]] |= ISCONST; val[a[2]] = a[3]; }
        else if (op == FC_OpVariable && len >= 4 && a[3] == FC_SCOutput && a[1] < bound && a[2] < bound && (info[a[1]] & OUTP)) {
            uint32_t pt = val[a[1]], n = pt < bound ? val[pt] : 0;
            info[a[2]] |= OUTV | (n & 7) << NSH;
        }
        else if ((op == FC_OpAccessChain || op == FC_OpInBoundsAccessChain) && len >= 4 && a[2] < bound && a[3] < bound) {
            uint32_t base = a[3];
            if (info[base] & OUTV) {
                info[a[2]] |= CHAIN; val[a[2]] = base;
                comp[a[2]] = len == 5 && a[4] < bound && (info[a[4]] & ISCONST) && val[a[4]] < 4 ? val[a[4]] + 1 : 5;
            } else if (info[base] & CHAIN) { info[a[2]] |= CHAIN; val[a[2]] = val[base]; comp[a[2]] = 5; }   // (a chain of a chain: not one component)
        }
        else if (op == FC_OpStore && len >= 3 && a[1] < bound) {
            uint32_t p = a[1];
            if (info[p] & OUTV) comp[p] |= 0xf;
            else if (info[p] & CHAIN) { uint32_t v = val[p], c = comp[p]; comp[v] |= c >= 1 && c <= 4 ? 1u << (c - 1) : 0xf; }
        }
        else if (op != FC_OpEntryPoint && op != FC_OpDecorate) {
            // other ways a pointer to an output can be written through: such an output is not followed
            size_t from = op == FC_OpCopyMemory || op == FC_OpCopyMemorySized ? 1 : op == FC_OpPtrAccessChain || op == FC_OpInBoundsPtrAccessChain ? 3
                        : op == FC_OpFunctionCall ? 4 : op >= FC_OpAtomicFirst && op <= FC_OpAtomicLast ? 3 : 0;
            size_t to = op == FC_OpCopyMemory || op == FC_OpCopyMemorySized ? 2 : op == FC_OpPtrAccessChain || op == FC_OpInBoundsPtrAccessChain ? 4
                      : op == FC_OpFunctionCall ? len : op >= FC_OpAtomicFirst && op <= FC_OpAtomicLast ? 4 : 0;
            for (size_t k = from; k < to && k < len; k++) {
                uint32_t p = a[k];
                if (p >= bound) continue;
                if (info[p] & OUTV) comp[p] |= 16;
                else if (info[p] & CHAIN) comp[val[p]] |= 16;
            }
        }
        i += len;
    }
    r = 0;
    uint32_t seen = 0;
    for (uint32_t id = 0; id < bound; id++) {
        if (!(info[id] & OUTV) || !(info[id] & LOC) || (info[id] & IDX1)) continue;
        uint32_t l = (info[id] & LOC) - 1, n = info[id] >> NSH & 7;
        if (l >= 8) continue;
        uint32_t m = comp[id] & 0xf;
        if (!n || (comp[id] & 16) || !m) m = 0xf;   // not followed, or never stored: all four, as before
        else m &= (1u << n) - 1;                    // components past the output's own (a float or vec2 output) are not written either
        if (!m) m = 0xf;
        r |= m << 4 * l; seen |= 1u << l;   // (two variables at one location: the union)
    }
    for (uint32_t l = 0; l < 8; l++) if (!(seen >> l & 1)) r |= 0xfu << 4 * l;
out:
    free(info);
    return r;
}
