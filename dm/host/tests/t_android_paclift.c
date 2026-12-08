// Pointer authentication lifted from game code on a CPU without it (pac_lift.h, the Android loader's map_image): every PAuth form, assembled by clang -march=armv8.5-a, against
// the instruction it becomes, assembled the same way (the forms in the order of the comment in pac_lift.h; the plain instructions at the end stay as they are)
#include "pac_lift.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// retaa, retab, braaz x3, brabz x17, blraaz x8, blrabz x30, braa x5, x6, brab x9, sp, blraa x10, x11, blrab x12, x13; pacia x1, x2 ... xpacd x23 (18);
// pacga x24, x25, x26, pacga xzr, x1, x2; ldraa / ldrab: [x1], [x1, #8], [x3, #4088], [x5, #-8], [sp, #-256], [x8, #-264], [x10, #-4096], [x12, #16]!, [sp, #-256]!,
// [x15, #248]!, [x17, #256]!, [x19, #-264]!; pacia1716 ... autibsp (12 hints); xpaclri, bti c, ret, br x3, ldr x0, [x1, #8], ldadd x0, x1, [x2], nop
static const uint32_t in[] = {
    0xd65f0bffu, 0xd65f0fffu, 0xd61f087fu, 0xd61f0e3fu, 0xd63f091fu, 0xd63f0fdfu, 0xd71f08a6u, 0xd71f0d3fu, 0xd73f094bu, 
    0xd73f0d8du, 0xdac10041u, 0xdac10630u, 0xdac10be3u, 0xdac10ca4u, 0xdac110e6u, 0xdac11528u, 0xdac1196au, 0xdac11dacu, 
    0xdac123eeu, 0xdac127efu, 0xdac12bf0u, 0xdac12ff1u, 0xdac133f2u, 0xdac137f3u, 0xdac13bf4u, 0xdac13ff5u, 0xdac143f6u, 
    0xdac147f7u, 0x9ada3338u, 0x9ac2303fu, 0xf8200420u, 0xf8201420u, 0xf8bff462u, 0xf87ff4a4u, 0xf8fe07e6u, 0xf87df507u, 
    0xf8600549u, 0xf8202d8bu, 0xf8fe0fedu, 0xf821fdeeu, 0xf8220e30u, 0xf8fdfe72u, 0xd503211fu, 0xd503215fu, 0xd503219fu, 
    0xd50321dfu, 0xd503231fu, 0xd503233fu, 0xd503235fu, 0xd503237fu, 0xd503239fu, 0xd50323bfu, 0xd50323dfu, 0xd50323ffu, 
    0xd50320ffu, 0xd503245fu, 0xd65f03c0u, 0xd61f0060u, 0xf9400420u, 0xf8200041u, 0xd503201fu, 
};
// ret, ret, br x3, br x17, blr x8, blr x30, br x5, br x9, blr x10, blr x12; nop (18); mov x24, #0, nop; ldr x0, [x1], ldr x0, [x1, #8], ldr x2, [x3, #4088], ldur x4, [x5, #-8],
// ldur x6, [sp, #-256], (ldraa x7, [x8, #-264] and ldraa x9, [x10, #-4096]: no plain load holds them), ldr x11, [x12, #16]!, ldr x13, [sp, #-256]!, ldr x14, [x15, #248]!,
// (ldraa x16, [x17, #256]! and ldrab x18, [x19, #-264]!: none either); nop (12); the rest as it is
static const uint32_t out[] = {
    0xd65f03c0u, 0xd65f03c0u, 0xd61f0060u, 0xd61f0220u, 0xd63f0100u, 0xd63f03c0u, 0xd61f00a0u, 0xd61f0120u, 0xd63f0140u, 
    0xd63f0180u, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 
    0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 
    0xd503201fu, 0xd2800018u, 0xd503201fu, 0xf9400020u, 0xf9400420u, 0xf947fc62u, 0xf85f80a4u, 0xf85003e6u, 0xf87df507u, 
    0xf8600549u, 0xf8410d8bu, 0xf8500fedu, 0xf84f8deeu, 0xf8220e30u, 0xf8fdfe72u, 0xd503201fu, 0xd503201fu, 0xd503201fu, 
    0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 
    0xd50320ffu, 0xd503245fu, 0xd65f03c0u, 0xd61f0060u, 0xf9400420u, 0xf8200041u, 0xd503201fu, 
};

int main(void) {
    enum { N = sizeof in / sizeof *in };
    CHECK(N == sizeof out / sizeof *out, "%d words in, %zu out", N, sizeof out / sizeof *out);
    uint32_t w[N]; memcpy(w, in, sizeof w);
    pac_lift_n c = {0};
    pac_lift(w, N, 1, 1, &c);
    for (int i = 0; i < N; i++) CHECK(w[i] == out[i], "word %d: %08x became %08x, not %08x", i, in[i], w[i], out[i]);
    CHECK(c.ret == 2 && c.br == 8 && c.nop == 18 && c.pacga == 2 && c.ldra == 8 && c.ldra_far == 4 && c.hint == 12,
          "counts: ret %llu br %llu nop %llu pacga %llu ldra %llu far %llu hint %llu", (unsigned long long)c.ret, (unsigned long long)c.br, (unsigned long long)c.nop,
          (unsigned long long)c.pacga, (unsigned long long)c.ldra, (unsigned long long)c.ldra_far, (unsigned long long)c.hint);
    // The generic key alone (a CPU with the address keys but not PACGA): PACGA lifted, the rest as it is; the address keys alone: PACGA stays
    memcpy(w, in, sizeof w); pac_lift_n g = {0}; pac_lift(w, N, 0, 1, &g);
    for (int i = 0; i < N; i++) CHECK(w[i] == ((in[i] & 0xffe0fc00u) == 0x9ac03000u ? out[i] : in[i]), "generic only, word %d: %08x became %08x", i, in[i], w[i]);
    memcpy(w, in, sizeof w); pac_lift_n a = {0}; pac_lift(w, N, 1, 0, &a);
    for (int i = 0; i < N; i++) CHECK(w[i] == ((in[i] & 0xffe0fc00u) == 0x9ac03000u ? in[i] : out[i]), "address only, word %d: %08x became %08x", i, in[i], w[i]);
    // A word changes exactly when it is counted as one of the forms: the plain loads and stores, branches, atomics, hints and system instructions around them stay (every third
    // word of the opcode bytes the lift looks at)
    uint64_t changed = 0;
    static const uint32_t top[] = {0xd5, 0xd6, 0xd7, 0xda, 0xf8, 0x9a};
    for (int b = 0; b < 6; b++) for (uint32_t lo = 0; lo < 1u << 24; lo += 3) {
        uint32_t v = top[b] << 24 | lo, t = v; pac_lift_n s = {0}; pac_lift(&t, 1, 1, 1, &s);
        uint64_t hits = s.ret + s.br + s.nop + s.hint + s.pacga + s.ldra;
        CHECK((t != v) == (hits != 0), "%08x became %08x with %llu forms counted", v, t, (unsigned long long)hits);
        changed += t != v;
    }
    printf("%s (%d forms, %llu sampled words changed)\n", fails ? "FAILED" : "ok", N, (unsigned long long)changed);
    return fails != 0;
}
