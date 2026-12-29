// The replay's SPIR-V rewrites ported from Banana Native 1c64793b and 1d98fac4 (MIT; the module builder and cases are its t_android_spv_kill_demote.c's): lanes that return between
// workgroup barriers made to reach them all (vka_spv_reduction_barriers), if-blocks that assign one value made selects (vka_spv_local_selects), and EarlyFragmentTests on a pixel
// shader that discards and does nothing else (vka_spv_early_bounds), refused for a memory write, an exported depth, a lane-dependent operation, a pool read. Optional spirv-val
#include "../../gfx/vk_android/vka_spvpatch.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails, have_val;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define ADD(...) do { const uint32_t a_[] = {__VA_ARGS__}; memcpy(w + n, a_, sizeof a_); n += sizeof a_ / sizeof *a_; } while (0)
#define OP(op, len) ((uint32_t)(len) << 16 | (op))
enum { V13 = 0x00010300, V16 = 0x00010600, BOUND = 128 };
enum { STORE = 1, OUT_STORE = 2, PHI = 4, NO_DERIV = 8, SUBGROUP = 16, CALL = 32, HAS_CAP = 64, COMPUTE = 128, HELPER_BI = 256, SWITCH = 512, CALL_ENTRY = 1024,
       TERM_INV = 2048, IS_HELPER = 4096, UNSAFE_AFTER = 8192 };
// Ids: types and constants below 20, globals 20-22, main 30 with its entry block 31 (c = %35 from the input's x, c2 = %37 from its y), blocks from 40, values from 60
enum { T_VOID = 1, T_FN, T_FLOAT, T_V2, T_V4, T_BOOL, P_IN_V2, P_OUT_V4, T_IMG, T_SIMG, P_UC_SIMG, P_FN_V4, T_UINT, C0, C_HALF, C_SCOPE, C_ZERO4,
       UV = 20, OUT, TEX, MAIN = 30, ENTRY, FV, UVL, X, C, Y, C2, K = 40, B, L2, L3, L4, L5, SUB = 90, SUB_L };

static const char ext_name[36] = "SPV_EXT_demote_to_helper_invocation";

// The module up to the entry block's condition (the entry block stays open)
static size_t head(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = 0;
    ADD(0x07230203, ver, 0, BOUND, 0);
    ADD(OP(17, 2), 1);                                                    // Shader
    if (flags & (SUBGROUP | UNSAFE_AFTER)) ADD(OP(17, 2), 61);            // GroupNonUniform
    if (flags & (HAS_CAP | IS_HELPER)) ADD(OP(17, 2), 5379);              // DemoteToHelperInvocation
    if (flags & (HAS_CAP | IS_HELPER) && ver < V16) { ADD(OP(10, 10)); memcpy(w + n, ext_name, sizeof ext_name); n += 9; }
    ADD(OP(14, 3), 0, 1);                                                 // Logical GLSL450
    if (flags & COMPUTE) { ADD(OP(15, 5), 5, MAIN, 0x6e69616d, 0); ADD(OP(16, 6), MAIN, 17, 1, 1, 1); }
    else if (ver >= 0x00010400) { ADD(OP(15, 8), 4, MAIN, 0x6e69616d, 0, UV, OUT, TEX); ADD(OP(16, 3), MAIN, 7); }
    else { ADD(OP(15, 7), 4, MAIN, 0x6e69616d, 0, UV, OUT); ADD(OP(16, 3), MAIN, 7); }   // Fragment "main", OriginUpperLeft
    ADD(OP(71, 4), UV, 30, 0); ADD(OP(71, 4), OUT, 30, 0);                // Location 0
    ADD(OP(71, 4), TEX, 34, 0); ADD(OP(71, 4), TEX, 33, 0);               // DescriptorSet 0, Binding 0
    if (flags & HELPER_BI) ADD(OP(71, 4), 23, 11, 23);                    // BuiltIn HelperInvocation
    ADD(OP(19, 2), T_VOID); ADD(OP(33, 3), T_FN, T_VOID);
    ADD(OP(22, 3), T_FLOAT, 32); ADD(OP(23, 4), T_V2, T_FLOAT, 2); ADD(OP(23, 4), T_V4, T_FLOAT, 4); ADD(OP(20, 2), T_BOOL);
    ADD(OP(32, 4), P_IN_V2, 1, T_V2); ADD(OP(32, 4), P_OUT_V4, 3, T_V4);
    ADD(OP(25, 9), T_IMG, T_FLOAT, 1, 0, 0, 0, 1, 0);                    // 2D sampled float image
    ADD(OP(27, 3), T_SIMG, T_IMG); ADD(OP(32, 4), P_UC_SIMG, 0, T_SIMG); ADD(OP(32, 4), P_FN_V4, 7, T_V4);
    ADD(OP(21, 4), T_UINT, 32, 0);
    ADD(OP(43, 4), T_FLOAT, C0, 0); ADD(OP(43, 4), T_FLOAT, C_HALF, 0x3f000000); ADD(OP(43, 4), T_UINT, C_SCOPE, 3);
    ADD(OP(44, 7), T_V4, C_ZERO4, C0, C0, C0, C0);
    ADD(OP(59, 4), P_IN_V2, UV, 1); ADD(OP(59, 4), P_OUT_V4, OUT, 3); ADD(OP(59, 4), P_UC_SIMG, TEX, 0);
    ADD(OP(54, 5), T_VOID, MAIN, 0, T_FN);
    ADD(OP(248, 2), ENTRY);
    ADD(OP(59, 4), P_FN_V4, FV, 7);                                       // a Function variable
    ADD(OP(61, 4), T_V2, UVL, UV);
    ADD(OP(81, 5), T_FLOAT, X, UVL, 0); ADD(OP(184, 5), T_BOOL, C, X, C_HALF);   // c = uv.x < 0.5
    ADD(OP(81, 5), T_FLOAT, Y, UVL, 1); ADD(OP(184, 5), T_BOOL, C2, Y, C_HALF);  // c2 = uv.y < 0.5
    if (flags & IS_HELPER) ADD(OP(5381, 3), T_BOOL, 69);                           // OpIsHelperInvocationEXT
    if (flags & CALL_ENTRY) ADD(OP(57, 4), T_VOID, 70, SUB);                       // a call ahead of the selection
    return n;
}
// The end of main, and the function it calls (CALL, CALL_ENTRY)
static size_t tail(uint32_t *w, size_t n, unsigned flags) {
    ADD(OP(56, 1));
    if (flags & (CALL | CALL_ENTRY)) { ADD(OP(54, 5), T_VOID, SUB, 0, T_FN); ADD(OP(248, 2), SUB_L); ADD(OP(253, 1)); ADD(OP(56, 1)); }
    return n;
}
// A kill block: a store to the Function variable (STORE) or to the output (OUT_STORE), then OpKill (or OpTerminateInvocation with TERM_INV)
static size_t kill_block(uint32_t *w, size_t n, uint32_t label, unsigned flags) {
    ADD(OP(248, 2), label);
    if (flags & STORE) ADD(OP(62, 3), FV, C_ZERO4);
    if (flags & OUT_STORE) ADD(OP(62, 3), OUT, C_ZERO4);
    ADD(OP(flags & TERM_INV ? 4416 : 252, 1));
    return n;
}
// A sample of the texture at the input (explicit LOD 0 with NO_DERIV) stored to the output; results from id r
static size_t sample(uint32_t *w, size_t n, uint32_t r, unsigned flags) {
    ADD(OP(61, 4), T_SIMG, r, TEX);
    if (flags & NO_DERIV) ADD(OP(88, 7), T_V4, r + 1, r, UVL, 2, C0); else ADD(OP(87, 5), T_V4, r + 1, r, UVL);
    ADD(OP(62, 3), OUT, r + 1);
    return n;
}
// The body block: the sample (in a case of a switch with SWITCH), returning
static size_t body_block(uint32_t *w, size_t n, unsigned flags) {
    ADD(OP(248, 2), B);
    if (flags & PHI) ADD(OP(245, 5), T_FLOAT, 60, C_HALF, ENTRY);
    if (flags & SUBGROUP) ADD(OP(333, 4), T_BOOL, 61, C_SCOPE);           // OpGroupNonUniformElect
    if (flags & CALL) ADD(OP(57, 4), T_VOID, 62, SUB);
    if (flags & SWITCH) {
        ADD(OP(109, 4), T_UINT, 63, X);                                   // OpConvertFToU
        ADD(OP(247, 3), L3, 0); ADD(OP(251, 5), 63, L3, 1, L2);           // switch (u) { case 1: L2 } merge L3
        ADD(OP(248, 2), L2); n = sample(w, n, 64, flags); ADD(OP(249, 2), L3);
        ADD(OP(248, 2), L3); ADD(OP(253, 1));
        return n;
    }
    n = sample(w, n, 64, flags);
    if (flags & UNSAFE_AFTER) {
        ADD(OP(249, 2), L2);
        ADD(OP(248, 2), L2); ADD(OP(333, 4), T_BOOL, 61, C_SCOPE);        // OpGroupNonUniformElect in a block reached after the derivative
    }
    ADD(OP(253, 1));
    return n;
}
// Shape A: merge at the body, kill first. Shape B: merge at the kill block, the body first and the kill block at the end (shape C: B without the store)
static size_t shape_a(uint32_t *w, uint32_t ver, unsigned flags) {
    size_t n = head(w, ver, flags);
    ADD(OP(247, 3), B, 0); ADD(OP(250, 4), C, K, B);
    n = kill_block(w, n, K, flags);
    n = body_block(w, n, flags);
    return tail(w, n, flags);
}
static void validate(const uint32_t *w, size_t n) {
    if (!have_val) return;
    char path[128], cmd[256];
    snprintf(path, sizeof path, "/tmp/t_spv_kill_demote_%d.spv", (int)getpid());
    FILE *f = fopen(path, "wb"); CHECK(f != NULL, "create validator input"); if (!f) return;
    CHECK(fwrite(w, 4, n, f) == n, "write validator input"); fclose(f);
    snprintf(cmd, sizeof cmd, "spirv-val --target-env %s %s", w[1] >= V16 ? "vulkan1.3" : "vulkan1.1", path);
    CHECK(system(cmd) == 0, "spirv-val"); remove(path);
}
// Two conditional exits around a shared reduction. The next predicate
// depends on a lane index computed in the first round.
static void reduction(void) {
    uint32_t w[256]; size_t n = 0, on = 0;
    ADD(0x07230203, V13, 0, BOUND, 0, OP(17,2),1, OP(14,3),0,1);
    ADD(OP(15,6),5,MAIN,0x6e69616d,0,20, OP(16,6),MAIN,17,32,1,1);
    ADD(OP(71,4),20,11,29, OP(19,2),1, OP(33,3),2,1, OP(20,2),3, OP(21,4),4,32,0);
    ADD(OP(32,4),5,1,4, OP(59,4),5,20,1, OP(43,4),4,6,2, OP(43,4),4,7,264);
    ADD(OP(54,5),1,MAIN,0,2, OP(248,2),ENTRY, OP(61,4),4,32,20, OP(171,5),3,33,32,6);
    ADD(OP(247,3),36,0, OP(250,4),33,35,36, OP(248,2),35, OP(253,1), OP(248,2),36);
    size_t mul = n;
    ADD(OP(132,5),4,37,32,6, OP(171,5),3,38,37,6, OP(128,5),4,39,37,6, OP(224,4),6,6,7);
    ADD(OP(247,3),42,0, OP(250,4),38,41,42, OP(248,2),41, OP(253,1), OP(248,2),42);
    ADD(OP(224,4),6,6,7, OP(128,5),4,43,37,6, OP(253,1), OP(56,1));
    uint32_t *r = vka_spv_reduction_barriers(w, n, &on);
    CHECK(r && on, "reduction rewrite");
    if (r) {
        validate(r, on);
        int barriers = 0, returns = 0, combined = 0;
        for (size_t j = 5; j < on; j += r[j] >> 16) {
            barriers += (r[j] & 65535) == 224;
            returns += (r[j] & 65535) == 253;
            combined += (r[j] & 65535) == 166;
        }
        CHECK(barriers == 2 && returns == 1 && combined == 1, "all barriers and accumulated retirement");
        size_t again; uint32_t *other = vka_spv_reduction_barriers(r, on, &again);
        CHECK(!other && !again, "already convergent"); free(other); free(r);
    }
    {   // The second exit's predicate read from a function variable right before its branch (the translator's form of a shader with calls)
        uint32_t v[256]; size_t k = 0, vn;
        for (size_t j = 5; j < n; j += w[j] >> 16) {
            if (j == 5) { memcpy(v, w, 20); k = 5; }
            if ((w[j] & 65535) == 54) { v[k++] = OP(32,4); v[k++] = 50; v[k++] = 7; v[k++] = 3; }      // pointer to a function's bool
            memcpy(v + k, w + j, (w[j] >> 16) * 4); k += w[j] >> 16;
            if (w[j] == OP(248,2) && w[j+1] == ENTRY) { v[k++] = OP(59,4); v[k++] = 50; v[k++] = 51; v[k++] = 7; }
            if (w[j] == OP(171,5) && w[j+2] == 38) { v[k++] = OP(62,3); v[k++] = 51; v[k++] = 38; }     // the predicate stored in its round
            if (w[j] == OP(224,4) && w[j + 4] == OP(247,3)) {                                          // and loaded after the barrier
                v[k++] = OP(61,4); v[k++] = 3; v[k++] = 52; v[k++] = 51;
            }
            if (w[j] == OP(250,4) && w[j+1] == 38) v[k - 3] = 52;
        }
        vn = k; validate(v, vn);
        r = vka_spv_reduction_barriers(v, vn, &on);
        CHECK(r && on, "a predicate in a function variable");
        if (r) { validate(r, on); int ret = 0, bar = 0; for (size_t j = 5; j < on; j += r[j] >> 16) { ret += (r[j] & 65535) == 253; bar += (r[j] & 65535) == 224; } CHECK(ret == 1 && bar == 2, "one return, both barriers"); free(r); }
        for (size_t j = 5; j < vn; j += v[j] >> 16) if (v[j] == OP(59,4) && v[j+2] == 51) v[j+3] = 4;    // the same variable shared by the workgroup
        r = vka_spv_reduction_barriers(v, vn, &on); CHECK(!r && !on, "a predicate in shared memory is refused"); free(r);
    }
    w[mul] = OP(128,5);   // a dependency outside the hoist whitelist
    r = vka_spv_reduction_barriers(w,n,&on);
    CHECK(!r && !on, "cannot hoist next predicate"); free(r);
}

static void local_selects(void) {
    uint32_t w[128]; size_t n = 0, on;
    ADD(0x07230203,V13,0,BOUND,0, OP(17,2),1, OP(14,3),0,1);
    ADD(OP(15,5),5,MAIN,0x6e69616d,0, OP(16,6),MAIN,17,1,1,1);
    ADD(OP(19,2),1, OP(33,3),2,1, OP(20,2),3, OP(21,4),4,32,0);
    ADD(OP(32,4),5,7,4, OP(43,4),4,6,2, OP(43,4),4,7,9, OP(41,3),3,8);
    ADD(OP(54,5),1,MAIN,0,2, OP(248,2),ENTRY, OP(59,4),5,20,7, OP(62,3),20,6);
    size_t i = n;
    ADD(OP(247,3),36,0, OP(250,4),8,35,36, OP(248,2),35, OP(62,3),20,7);
    ADD(OP(249,2),36, OP(248,2),36, OP(61,4),4,37,20, OP(253,1), OP(56,1));
    validate(w,n);
    uint32_t *r = vka_spv_local_selects(w,n,&on);
    CHECK(r && on == n-7, "flatten local assignment");
    if (r) {
        validate(r,on);
        CHECK(r[i+4] == OP(169,6) && r[i+7] == 8 && r[i+8] == 7 &&
              r[i+9] == BOUND && r[i+12] == 37, "select new value on true and keep the store");
        free(r);
    }
    w[i+19] = 21;
    CHECK(!vka_spv_local_selects(w,n,&on), "different load");
    w[i+19] = 20; w[i-4] = 4;
    CHECK(!vka_spv_local_selects(w,n,&on), "never speculate workgroup accesses");
}

// The round-robin request (vka_spv_cs_fair): the extension, the quirks import and OpExtInst %void %quirks 15 before the first function; once only
static void cs_fair(void) {
    uint32_t w[256]; size_t n = 0, on = 0;
    ADD(0x07230203, V13, 0, BOUND, 0, OP(17,2),1, OP(14,3),0,1);
    ADD(OP(15,6),5,MAIN,0x6e69616d,0,20, OP(16,6),MAIN,17,32,1,1);
    ADD(OP(71,4),20,11,29, OP(19,2),1, OP(33,3),2,1, OP(20,2),3, OP(21,4),4,32,0);
    ADD(OP(32,4),5,1,4, OP(59,4),5,20,1);
    size_t fn = n;
    ADD(OP(54,5),1,MAIN,0,2, OP(248,2),ENTRY, OP(253,1), OP(56,1));
    uint32_t *r = vka_spv_cs_fair(w, n, &on);
    CHECK(r && on == n + 8 + 10 + 5, "cs fair: three instructions added (%zu -> %zu)", n, on);
    if (r) {
        CHECK(r[3] == BOUND + 2, "cs fair: two new ids");
        CHECK(r[fn + 18] == OP(12,5) && r[fn + 19] == 1 && r[fn + 21] == BOUND && r[fn + 22] == 15, "cs fair: OpExtInst void quirks 15 before the function");
        CHECK(r[fn + 23] == OP(54,5), "cs fair: the function follows");
        validate(r, on);
        size_t again; uint32_t *other = vka_spv_cs_fair(r, on, &again);
        CHECK(!other && !again, "cs fair: asked once only"); free(other); free(r);
    }
    r = vka_spv_cs_fair(w, fn, &on); CHECK(!r && !on, "cs fair: no function, nothing to do"); free(r);
}
int main(void) {
    have_val = system("spirv-val --version >/dev/null 2>&1") == 0;   // NOLINT(bugprone-command-processor): the test runs spirv-val from the PATH, on fixed arguments
    local_selects();
    reduction();
    cs_fair();
    {   // The read-only depth-bounds variant keeps discard and adds exactly one execution mode.
        uint32_t w[512]; size_t nw = shape_a(w, V13, 0), on = 0;
        uint32_t *out = vka_spv_early_bounds(w, nw, &on);
        CHECK(out && on == nw + 3, "early bounds variant");
        if (out) {
            validate(out, on);
            size_t again;
            uint32_t *other = vka_spv_early_bounds(out, on, &again);
            CHECK(!other && !again, "already early");
            free(other); free(out);
        }
        const unsigned excluded[] = {COMPUTE, SUBGROUP, HELPER_BI, IS_HELPER, UNSAFE_AFTER};
        for (size_t i = 0; i < sizeof excluded / sizeof *excluded; i++) {
            nw = shape_a(w, V13, excluded[i]);
            out = vka_spv_early_bounds(w, nw, &on);
            CHECK(!out && !on, "early bounds refused for flags %u", excluded[i]);
            free(out);
        }
    }
    {   // Refused: a storage buffer write, an exported depth, a read of the texture pool (set 1), no discard, two entry points; a plain descriptor of set 0 is not a pool
        uint32_t w[512]; size_t nw = shape_a(w, V13, 0), on = 0; uint32_t *out;
        for (size_t i = 5; i < nw; i += w[i] >> 16) if (w[i] == OP(71, 4) && w[i + 1] == TEX && w[i + 2] == 34) w[i + 3] = 1;
        out = vka_spv_early_bounds(w, nw, &on); CHECK(!out && !on, "a pool read is refused"); free(out);
        nw = shape_a(w, V13, 0);
        for (size_t i = 5; i < nw; i += w[i] >> 16) if (w[i] == OP(71, 4) && w[i + 1] == OUT && w[i + 2] == 30) { w[i + 2] = 11; w[i + 3] = 22; }
        out = vka_spv_early_bounds(w, nw, &on); CHECK(!out && !on, "an exported depth is refused"); free(out);
        nw = shape_a(w, V13, 0);
        for (size_t i = 5; i < nw; i += w[i] >> 16) if ((w[i] & 65535) == 252) w[i] = OP(253, 1);
        out = vka_spv_early_bounds(w, nw, &on); CHECK(!out && !on, "no discard: nothing to do"); free(out);
        nw = shape_a(w, V13, 0); w[nw - 1] = OP(56, 9);
        out = vka_spv_early_bounds(w, nw, &on); CHECK(!out && !on, "a cut module is refused"); free(out);
    }
    if (!fails) printf("t_android_spv_rewrites: ok%s\n", have_val ? "" : " (no spirv-val)");
    return fails != 0;
}
