// Pointer authentication on a CPU without it (Android, the loader's map_image): Switch 2 code is built for a CPU with FEAT_PAuth (ARMv8.3) and uses its non-hint
// instructions, which are UNDEFINED on an ARMv8.2 CPU (Cortex-A78 / A77 / A76: Dimensity 1080, Snapdragon 888 and older), so the game stops on the first one with SIGILL.
// The hint forms (PACIBSP, AUTIBSP, PACIASP...) are NOPs there by the architecture (and become NOPs here too): such a CPU signs nothing, every pointer stays as it is, and each non-hint instruction becomes
// what it does on an unsigned pointer, one word for one:
//   RETAA / RETAB → RET; BRAA(Z) / BRAB(Z) → BR Xn; BLRAA(Z) / BLRAB(Z) → BLR Xn (the branch without the check)
//   PACIA / PACIB / PACDA / PACDB / AUTIA ... / PACIZA ... / AUTDZB / XPACI / XPACD Xd → NOP (signing, checking or stripping leaves an unsigned pointer as it is)
//   PACGA Xd, Xn, Xm → MOVZ Xd, #0 (a generic code nobody signs: the same value wherever it is computed and compared, as Horizon's own checks do)
//   LDRAA / LDRAB Xt, [Xn, #off]{!} → LDR Xt, [Xn, #off] (unsigned offset), LDUR, or LDR pre-index; an offset none of these holds stays and is counted (ldra_far)
// Without FEAT_PAuth the CPU has neither the address keys nor the generic key (HWCAP_PACA and HWCAP_PACG come together), but the two are lifted separately on the flags.
// Measured on Zelda: Ocarina of Time, Splatoon Raiders, Star Fox, Hyrule Warriors: Age of Imprisonment, Mario Tennis Fever and PPP (2026-12-07): RETAB in every module
// (patch_nso.py key_b turns RETAA into it on Android), PACIB / AUTIB Xd (the fibers), XPACI and PACGA in sdk; no LDRAA / LDRAB, BRAA or BLRAA, and none in the patch areas
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { uint64_t ret, br, nop, hint, pacga, ldra, ldra_far; } pac_lift_n;

#define PAC_LIFT_NOP 0xd503201fu

// The word w lifted (w itself when it is not one of them); addr: the instructions that need the address keys, gen: PACGA (the generic key)
static inline uint32_t pac_lift_word(uint32_t w, int addr, int gen, pac_lift_n *c) {
    if (addr) {
        if (w == 0xd65f0bffu || w == 0xd65f0fffu) { c->ret++; return 0xd65f03c0u; }   // RETAA / RETAB → RET
        if ((w & 0xfffff01fu) == 0xd503201fu) {   // the hint forms: PACIA1716 / PACIB1716 / AUTIA1716 / AUTIB1716 (CRm 1, op2 even), PACIAZ ... AUTIBSP (CRm 3)
            uint32_t crm = w >> 8 & 15, op2 = w >> 5 & 7;   // NOPs already on a CPU without PAuth; lifted so that DM_PAC_LIFT=1 on a CPU with it signs nothing either
            if ((crm == 1 && !(op2 & 1)) || crm == 3) { c->hint++; return PAC_LIFT_NOP; }
            return w;
        }
        uint32_t rn = w >> 5 & 31;
        if ((w & 0xfffff81fu) == 0xd61f081fu) { c->br++; return 0xd61f0000u | rn << 5; }   // BRAAZ / BRABZ Xn → BR Xn
        if ((w & 0xfffff81fu) == 0xd63f081fu) { c->br++; return 0xd63f0000u | rn << 5; }   // BLRAAZ / BLRABZ Xn → BLR Xn
        if ((w & 0xfffff800u) == 0xd71f0800u) { c->br++; return 0xd61f0000u | rn << 5; }   // BRAA / BRAB Xn, Xm → BR Xn
        if ((w & 0xfffff800u) == 0xd73f0800u) { c->br++; return 0xd63f0000u | rn << 5; }   // BLRAA / BLRAB Xn, Xm → BLR Xn
        if ((w & 0xffff0000u) == 0xdac10000u && (w >> 10 & 0x3f) <= 0x11) { c->nop++; return PAC_LIFT_NOP; }   // PAC* / AUT* / XPACI / XPACD Xd (opcode 0x00-0x11)
        if ((w & 0xff200400u) == 0xf8200400u) {   // LDRAA / LDRAB Xt, [Xn, #simm10 × 8]{!}
            c->ldra++;
            int32_t off = (int32_t)((w >> 22 & 1) << 9 | (w >> 12 & 0x1ff)); if (off & 0x200) off -= 0x400; off *= 8;
            uint32_t rt = w & 31;
            if (w >> 11 & 1) {   // pre-index, Xn written back
                if (off >= -256 && off <= 255) return 0xf8400c00u | ((uint32_t)off & 0x1ff) << 12 | rn << 5 | rt;
            } else {
                if (off >= 0) return 0xf9400000u | (uint32_t)(off / 8) << 10 | rn << 5 | rt;   // LDR Xt, [Xn, #off]: up to 4088, in range
                if (off >= -256) return 0xf8400000u | ((uint32_t)off & 0x1ff) << 12 | rn << 5 | rt;   // LDUR Xt, [Xn, #off]
            }
            c->ldra--; c->ldra_far++; return w;
        }
    }
    if (gen && (w & 0xffe0fc00u) == 0x9ac03000u) { c->pacga++; return (w & 31) == 31 ? PAC_LIFT_NOP : 0xd2800000u | (w & 31); }   // PACGA Xd → MOVZ Xd, #0 (XZR: a NOP)
    return w;
}

// Lifts n words in place; the counts add up in c
static inline void pac_lift(uint32_t *p, size_t n, int addr, int gen, pac_lift_n *c) {
    for (size_t i = 0; i < n; i++) {
        uint32_t w = p[i];
        if (w >> 24 != 0xd5 && w >> 24 != 0xd6 && w >> 24 != 0xd7 && w >> 24 != 0xda && w >> 24 != 0xf8 && w >> 24 != 0x9a) continue;   // (the opcode bytes of every form above)
        uint32_t l = pac_lift_word(w, addr, gen, c);
        if (l != w) p[i] = l;
    }
}
