// The Android replay's SPIR-V rewrite of vertex inputs fed integer formats (dm/gfx/vk_android/vka_spvpatch.c), on the Mac: the graphics selftest's vertex shader
// (a component read through an access chain at location 0, whole loads at location 1) retyped as uint / int, checked by structure and, when spirv-val is on the PATH,
// by validation. DM_VK_SPV_DIR=<folder of .spv vertex modules> also rewrites each of those (every vec4 input as uint) and validates it. DM_VK_GS_SPV=<a geometry module
// that writes memory> puts its writes under a per-primitive claim (vka_spv_gs_claim, after the one-invocation subgroup rewrite) and validates it. The storage image retype
// (vka_spv_img_retype) runs on t_android_spvpatch_img.h's modules, on every float storage image of format Unknown in DM_VK_SPV_DIR's modules (as uint, then as int)
// and on each of their float sampled images. The texture pool reads' rewrite (vka_spv_pool_fb, Banana Native v0.3.11) runs on t_android_spvpatch_pfb.h's pixel shaders and,
// with DM_VK_PFB_SPV_DIR=<folder of .spv modules>, on each of those that reads the pool. Build: clang -I.. t_android_spvpatch.c ../../gfx/vk_android/vka_spvpatch.c
#include "../../gfx/vk_android/vka_spvpatch.h"
#include "../../gfx/vk_android/vka_selftest_spv.h"
#include "t_android_spvpatch_img.h"
#include "t_android_spvpatch_pfb.h"
#include "t_android_spvpatch_es.h"
#include "t_android_spvpatch_gs.h"
#include "t_android_spvpatch_shx.h"
#include "t_android_spvpatch_shh.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c, ...) do { if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static int have_val(void) { return system("spirv-val --version >/dev/null 2>&1") == 0; }   // NOLINT(bugprone-command-processor): the test runs spirv-val from the PATH, on fixed arguments
static int validate(const uint32_t *w, size_t n, const char *tag) {
    char path[256]; snprintf(path, sizeof path, "/tmp/t_spvpatch_%d.spv", (int)getpid());
    FILE *f = fopen(path, "wb"); if (!f) return 0; fwrite(w, 4, n, f); fclose(f);
    char cmd[400]; snprintf(cmd, sizeof cmd, "spirv-val --target-env vulkan1.3 %s", path);
    int r = system(cmd); remove(path);   // NOLINT(bugprone-command-processor): spirv-val on the test's own temporary file
    if (r) printf("  spirv-val failed on %s\n", tag);
    return r == 0;
}
// A module file's words (*nw of them), or NULL when it cannot be read whole
static uint32_t *read_spv(const char *p, size_t *nw) {
    *nw = 0;
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    long sz = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
    uint32_t *w = sz > 0 && !fseek(f, 0, SEEK_SET) ? malloc((size_t)sz) : NULL;
    if (w && fread(w, 1, (size_t)sz, f) != (size_t)sz) { free(w); w = NULL; }
    fclose(f);
    if (w) *nw = (size_t)sz / 4;
    return w;
}
static int count_op(const uint32_t *w, size_t n, uint32_t op) { int k = 0; for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; k += (w[i] & 0xffff) == op; } return k; }
// The instruction defining id among the types and globals (OpType*: id at word 1; OpVariable: word 2), or NULL
static const uint32_t *def_of(const uint32_t *w, size_t n, uint32_t id) {
    for (size_t i = 5; i < n; i += w[i] >> 16) { if (!(w[i] >> 16)) break; uint32_t op = w[i] & 0xffff;
        if (op == 54) break;   // OpFunction
        if ((op >= 19 && op <= 39 && w[i + 1] == id) || (op == 59 && w[i + 2] == id)) return w + i; }
    return NULL;
}
// The set 0 bindings of the module's float storage images of format Unknown (sampled 0), or of its float sampled images (sampled 1: an image of Sampled = 1 or the
// OpTypeSampledImage of one), a variable of one or of an array of them: up to max, their count
static int float_images(const uint32_t *w, size_t n, uint32_t *bind, int max, int sampled) {
    int k = 0;
    for (size_t i = 5; i < n && k < max; i += w[i] >> 16) { if (!(w[i] >> 16) || (w[i] & 0xffff) == 54) break;
        if ((w[i] & 0xffff) != 59 || w[i + 3] != 0) continue;   // OpVariable UniformConstant
        const uint32_t *p = def_of(w, n, w[i + 1]), *t = p && (p[0] & 0xffff) == 32 ? def_of(w, n, p[3]) : NULL;
        if (t && ((t[0] & 0xffff) == 28 || (t[0] & 0xffff) == 29)) t = def_of(w, n, t[2]);
        if (t && sampled && (t[0] & 0xffff) == 27) t = def_of(w, n, t[2]);   // OpTypeSampledImage
        const uint32_t *st = t && (t[0] & 0xffff) == 25 ? def_of(w, n, t[2]) : NULL;
        if (!st || (st[0] & 0xffff) != 22 || t[7] != (sampled ? 1u : 2u) || t[8] != 0) continue;
        uint32_t set = ~0u, b = ~0u;
        for (size_t j = 5; j < n; j += w[j] >> 16) { if (!(w[j] >> 16)) break; if ((w[j] & 0xffff) == 71 && w[j + 1] == w[i + 2]) { if (w[j + 2] == 34) set = w[j + 3]; if (w[j + 2] == 33) b = w[j + 3]; } }
        if (set == 0 && b != ~0u) bind[k++] = b;
    }
    return k;
}
// A pixel shader that shuffles a value within its quad (lane ^ 1) and out of it (lane + 4), as the translator's derivatives do (vka_spv_quad_shuffle), spirv-as of:
//   %l = OpLoad %uint %lane (BuiltIn SubgroupLocalInvocationId); %s1 = OpGroupNonUniformShuffle %float %scope %v (%l ^ 1); %s2 = ... (%l + 4); out = %s1 - %s2
static const uint32_t SPV_QUAD_FRAG[] = {
    0x07230203, 0x00010300, 0x00070000, 0x00000017, 0x00000000, 0x00020011, 0x00000001, 0x00020011, 0x0000003d, 0x00020011, 0x00000041, 0x0003000e, 0x00000000,
    0x00000001, 0x0008000f, 0x00000004, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00000004, 0x00030010, 0x00000001, 0x00000007, 0x00040047,
    0x00000002, 0x0000000b, 0x00000029, 0x00030047, 0x00000002, 0x0000000e, 0x00040047, 0x00000003, 0x0000001e, 0x00000000, 0x00040047, 0x00000004, 0x0000001e,
    0x00000000, 0x00020013, 0x00000005, 0x00030021, 0x00000006, 0x00000005, 0x00030016, 0x00000007, 0x00000020, 0x00040015, 0x00000008, 0x00000020, 0x00000000,
    0x00040020, 0x00000009, 0x00000001, 0x00000008, 0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x00040020, 0x0000000b, 0x00000003, 0x00000007, 0x0004002b,
    0x00000008, 0x0000000c, 0x00000003, 0x0004002b, 0x00000008, 0x0000000d, 0x00000001, 0x0004002b, 0x00000008, 0x0000000e, 0x00000004, 0x0004003b, 0x00000009,
    0x00000002, 0x00000001, 0x0004003b, 0x0000000a, 0x00000003, 0x00000001, 0x0004003b, 0x0000000b, 0x00000004, 0x00000003, 0x00050036, 0x00000005, 0x00000001,
    0x00000000, 0x00000006, 0x000200f8, 0x0000000f, 0x0004003d, 0x00000008, 0x00000010, 0x00000002, 0x0004003d, 0x00000007, 0x00000011, 0x00000003, 0x000500c6,
    0x00000008, 0x00000012, 0x00000010, 0x0000000d, 0x00060159, 0x00000007, 0x00000013, 0x0000000c, 0x00000011, 0x00000012, 0x00050080, 0x00000008, 0x00000014,
    0x00000010, 0x0000000e, 0x00060159, 0x00000007, 0x00000015, 0x0000000c, 0x00000011, 0x00000014, 0x00050083, 0x00000007, 0x00000016, 0x00000013, 0x00000015,
    0x0003003e, 0x00000004, 0x00000016, 0x000100fd, 0x00010038};
static const uint32_t SPV_DUAL_FRAG[] = {   // layout(location 0) out vec4 c0; layout(location 1) out vec4 c1; c0 = v; c1 = v.wzyx (glslangValidator -V)
    0x07230203, 0x00010000, 0x0008000b, 0x00000010, 0x00000000, 0x00020011, 0x00000001, 0x0006000b,
    0x00000001, 0x4c534c47, 0x6474732e, 0x3035342e, 0x00000000, 0x0003000e, 0x00000000, 0x00000001,
    0x0008000f, 0x00000004, 0x00000004, 0x6e69616d, 0x00000000, 0x00000009, 0x0000000b, 0x0000000d,
    0x00030010, 0x00000004, 0x00000007, 0x00030003, 0x00000002, 0x000001c2, 0x00040005, 0x00000004,
    0x6e69616d, 0x00000000, 0x00030005, 0x00000009, 0x00003063, 0x00030005, 0x0000000b, 0x00000076,
    0x00030005, 0x0000000d, 0x00003163, 0x00040047, 0x00000009, 0x0000001e, 0x00000000, 0x00040047,
    0x0000000b, 0x0000001e, 0x00000000, 0x00040047, 0x0000000d, 0x0000001e, 0x00000001, 0x00020013,
    0x00000002, 0x00030021, 0x00000003, 0x00000002, 0x00030016, 0x00000006, 0x00000020, 0x00040017,
    0x00000007, 0x00000006, 0x00000004, 0x00040020, 0x00000008, 0x00000003, 0x00000007, 0x0004003b,
    0x00000008, 0x00000009, 0x00000003, 0x00040020, 0x0000000a, 0x00000001, 0x00000007, 0x0004003b,
    0x0000000a, 0x0000000b, 0x00000001, 0x0004003b, 0x00000008, 0x0000000d, 0x00000003, 0x00050036,
    0x00000002, 0x00000004, 0x00000000, 0x00000003, 0x000200f8, 0x00000005, 0x0004003d, 0x00000007,
    0x0000000c, 0x0000000b, 0x0003003e, 0x00000009, 0x0000000c, 0x0004003d, 0x00000007, 0x0000000e,
    0x0000000b, 0x0009004f, 0x00000007, 0x0000000f, 0x0000000e, 0x0000000e, 0x00000003, 0x00000002,
    0x00000001, 0x00000000, 0x0003003e, 0x0000000d, 0x0000000f, 0x000100fd, 0x00010038,
};
int main(void) {
    int val = have_val();
    {   // Mesh fragments may already mark integer inputs Flat. Keep one Flat and
        // preserve unrelated RelaxedPrecision decorations (whose numeric value is zero).
        uint32_t w[] = {0x07230203,0x00010600,0,16,0,
            3u<<16|71,1,0, 3u<<16|71,2,5271, 3u<<16|71,2,14,
            4u<<16|72,3,0,5271, 4u<<16|72,3,0,14,
            3u<<16|71,4,5271};
        size_t z=sizeof w/4;
        CHECK(vka_spv_mesh_fragment(w,&z), "mesh fragment rewrite");
        CHECK(z==5+3+3+4+3, "duplicate Flat annotations removed");
        CHECK(w[7]==0 && w[10]==14 && w[14]==14 && w[17]==14, "Flat and RelaxedPrecision preserved");
        uint32_t broken[]={0x07230203,0x00010600,0,16,0,3u<<16|71,2};
        z=sizeof broken/4;
        CHECK(!vka_spv_mesh_fragment(broken,&z), "malformed mesh fragment rejected");
    }
    {   // The compute fallback's primitive ID: BuiltIn PrimitiveId becomes Location 30 with Flat; one already Flat keeps one; no PrimitiveId input, no module
        uint32_t w[] = {0x07230203,0x00010600,0,16,0, 4u<<16|71,5,11,7, 3u<<16|71,6,14};
        size_t on = 0; uint32_t *o = vka_spv_mesh_primitive_id(w, sizeof w/4, 30, &on);
        CHECK(o && on == 5+4+3+3, "primitive ID rewritten");
        CHECK(o && o[5] == (4u<<16|71) && o[6] == 5 && o[7] == 30 && o[8] == 30 && o[9] == (3u<<16|71) && o[10] == 5 && o[11] == 14, "Location 30 and Flat");
        free(o);
        uint32_t f[] = {0x07230203,0x00010600,0,16,0, 3u<<16|71,5,14, 4u<<16|71,5,11,7};
        o = vka_spv_mesh_primitive_id(f, sizeof f/4, 30, &on);
        CHECK(o && on == sizeof f/4 && o[10] == 30 && o[11] == 30, "an input already Flat gets no second Flat");
        free(o);
        uint32_t none[] = {0x07230203,0x00010600,0,16,0, 4u<<16|71,5,11,15};
        CHECK(!vka_spv_mesh_primitive_id(none, sizeof none/4, 30, &on), "no PrimitiveId input: not rewritten");
    }
    size_t n = sizeof SPV_TRI_VERT / 4, on = 0; char err[200] = "";
    uint32_t *o = vka_spv_vin_retype(SPV_TRI_VERT, n, 1, 2, &on, err, sizeof err);
    CHECK(o, "selftest vertex shader not rewritten: %s", err);
    if (o) {
        CHECK(o[3] > SPV_TRI_VERT[3], "bound grows (%u → %u)", SPV_TRI_VERT[3], o[3]);
        CHECK(count_op(o, on, 124) >= count_op(SPV_TRI_VERT, n, 124) + 2, "a bitcast after each load of the two inputs");
        CHECK(count_op(o, on, 21) >= 2, "an int type of each signedness");
        if (val) CHECK(validate(o, on, "selftest vertex"), "valid SPIR-V");
        free(o);
    }
    CHECK(!vka_spv_vin_retype(SPV_TRI_VERT, n, 4, 0, &on, err, sizeof err), "a location the module does not read is refused");
    CHECK(!vka_spv_vin_retype(SPV_TRI_VERT, n, 1, 1, &on, err, sizeof err), "a location both uint and int is refused");
    {   // A float colour output into an integer target (vka_spv_fout_retype): the selftest's fragment shader, its vec4 output at location 0 as uvec4 / ivec4
        size_t fn = sizeof SPV_TRI_FRAG / 4;
        for (int c = 0; c < 2; c++) {
            uint32_t *f = vka_spv_fout_retype(SPV_TRI_FRAG, fn, c ? 0 : 1, c ? 1 : 0, &on, err, sizeof err);
            CHECK(f, "selftest fragment shader output not retyped (%s): %s", c ? "int" : "uint", err);
            if (!f) continue;
            CHECK(count_op(f, on, 124) >= count_op(SPV_TRI_FRAG, fn, 124) + 1, "a bitcast before each store of the output");
            CHECK(count_op(f, on, 21) >= 1, "an integer type");
            if (val) CHECK(validate(f, on, c ? "selftest fragment (int)" : "selftest fragment (uint)"), "valid SPIR-V");
            free(f);
        }
        CHECK(!vka_spv_fout_retype(SPV_TRI_FRAG, fn, 2, 0, &on, err, sizeof err), "a location the module does not write is refused");
        CHECK(!vka_spv_fout_retype(SPV_TRI_FRAG, fn, 1, 1, &on, err, sizeof err), "a location both uint and int is refused");
    }
    {   // Dual-source blending without a library variant (vka_spv_dual_source): output 1 moved to Location 0, Index 1; a shader with one colour output is refused
        size_t dn = sizeof SPV_DUAL_FRAG / 4;
        uint32_t *f = vka_spv_dual_source(SPV_DUAL_FRAG, dn, &on, err, sizeof err);
        CHECK(f, "two-output fragment shader not given a dual-source output: %s", err);
        if (f) {
            CHECK(on == dn + 4, "one decoration added: %zu words from %zu", on, dn);
            int loc0 = 0, idx1 = 0;
            for (size_t i = 5; i < on; i += f[i] >> 16) if ((f[i] & 0xffff) == 71 && (f[i] >> 16) == 4) { if (f[i + 2] == 30 && f[i + 3] == 0) loc0++; if (f[i + 2] == 32 && f[i + 3] == 1) idx1++; }
            CHECK(loc0 == 3 && idx1 == 1, "both outputs (and the input) at Location 0, one Index 1: %d / %d", loc0, idx1);
            if (val) CHECK(validate(f, on, "dual-source fragment"), "valid SPIR-V");
            size_t on2 = 0; CHECK(!vka_spv_dual_source(f, on, &on2, err, sizeof err), "a module rewritten already is refused");
            free(f);
        }
        CHECK(!vka_spv_dual_source(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &on, err, sizeof err), "a module with one colour output is refused");
    }
    {   // Formatted storage images bound to integer textures (vka_spv_img_retype)
        size_t n1 = sizeof SPV_IMG_M1 / 4, n2 = sizeof SPV_IMG_M2 / 4;
        // Binding 1 as R32ui (the module's own R32ui image type is taken, not declared again), the array at binding 2 as int of format Unknown; binding 3 stays float
        vka_spv_imgsel a[2] = {{0, 1, 1, 33}, {0, 2, 2, 0}};
        uint32_t *x = vka_spv_img_retype(SPV_IMG_M1, n1, a, 2, &on, err, sizeof err);
        CHECK(x, "M1 bindings 1 (R32ui) and 2 (int) not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 25) == count_op(SPV_IMG_M1, n1, 25) + 1, "one new image type (%d, was %d)", count_op(x, on, 25), count_op(SPV_IMG_M1, n1, 25));
            CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M1, n1, 124) + 4, "a bitcast for each of the two reads and two writes (%d)", count_op(x, on, 124));
            CHECK(count_op(x, on, 17) == count_op(SPV_IMG_M1, n1, 17), "no capability added for R32ui");
            if (val) CHECK(validate(x, on, "M1 R32ui + int"), "valid SPIR-V");
            free(x);
        }
        vka_spv_imgsel b[1] = {{0, 1, 1, 39}};   // R8ui: an extended format
        x = vka_spv_img_retype(SPV_IMG_M1, n1, b, 1, &on, err, sizeof err);
        CHECK(x, "M1 binding 1 as R8ui not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 17) == count_op(SPV_IMG_M1, n1, 17) + 1, "StorageImageExtendedFormats added for R8ui");
            if (val) CHECK(validate(x, on, "M1 R8ui"), "valid SPIR-V");
            free(x);
        }
        vka_spv_imgsel r1[1] = {{0, 4, 1, 0}}, r2[1] = {{0, 9, 1, 0}}, r3[1] = {{0, 1, 1, 21}}, r4[2] = {{0, 1, 1, 0}, {0, 1, 2, 0}};
        CHECK(!vka_spv_img_retype(SPV_IMG_M1, n1, r1, 1, &on, err, sizeof err), "an integer image is refused");
        CHECK(!vka_spv_img_retype(SPV_IMG_M1, n1, r2, 1, &on, err, sizeof err), "a binding the module lacks is refused");
        CHECK(!vka_spv_img_retype(SPV_IMG_M1, n1, r3, 1, &on, err, sizeof err), "a signed format for the unsigned class is refused");
        CHECK(!vka_spv_img_retype(SPV_IMG_M1, n1, r4, 2, &on, err, sizeof err), "a binding named twice is refused");
        // A sparse read, in a module without an unsigned type: uint (declared), int (the module's), and R8i
        vka_spv_imgsel m2[3][1] = {{{0, 0, 1, 0}}, {{0, 0, 2, 0}}, {{0, 0, 2, 29}}};
        for (int c = 0; c < 3; c++) {
            x = vka_spv_img_retype(SPV_IMG_M2, n2, m2[c], 1, &on, err, sizeof err);
            CHECK(x, "M2 case %d not retyped: %s", c, err);
            if (!x) continue;
            CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M2, n2, 124) + 2, "a bitcast for the sparse read and the write");
            CHECK(count_op(x, on, 21) == count_op(SPV_IMG_M2, n2, 21) + (c == 0), "the unsigned type declared only for uint");
            CHECK(count_op(x, on, 30) == count_op(SPV_IMG_M2, n2, 30) + 1, "a sparse result struct of the integer texel");
            if (val) { char tag[32]; snprintf(tag, sizeof tag, "M2 case %d", c); CHECK(validate(x, on, tag), "valid SPIR-V"); }
            free(x);
        }
        // An unsigned sampled texture's image type of the same shape (Sampled = 1) is not taken for the storage image: a new one is declared
        size_t n3 = sizeof SPV_IMG_M3 / 4; vka_spv_imgsel m3[1] = {{0, 1, 1, 0}};
        x = vka_spv_img_retype(SPV_IMG_M3, n3, m3, 1, &on, err, sizeof err);
        CHECK(x, "M3 binding 1 as uint not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 25) == count_op(SPV_IMG_M3, n3, 25) + 1, "a storage image type declared beside the sampled one (%d, was %d)", count_op(x, on, 25), count_op(SPV_IMG_M3, n3, 25));
            if (val) CHECK(validate(x, on, "M3 uint"), "valid SPIR-V");
            free(x);
        }
        // Sampled images (TEX / TLD / TLD4 of integer textures): combined at 1 (fetch, sample) as uint, the array at 2 (gather, fetch) as int, the sparse fetch at 3 and the
        // separate image at 5 (OpSampledImage with binding 6's sampler) as uint; binding 7, of binding 1's type, stays float
        size_t n4 = sizeof SPV_IMG_M4 / 4;
        vka_spv_imgsel m4[4] = {{0, 1, 1, 0}, {0, 2, 2, 0}, {0, 3, 1, 0}, {0, 5, 1, 0}};
        x = vka_spv_img_retype(SPV_IMG_M4, n4, m4, 4, &on, err, sizeof err);
        CHECK(x, "M4 sampled bindings 1, 2, 3, 5 not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 25) == count_op(SPV_IMG_M4, n4, 25) + 2, "a uint and an int sampled image type (%d, was %d)", count_op(x, on, 25), count_op(SPV_IMG_M4, n4, 25));
            CHECK(count_op(x, on, 27) == count_op(SPV_IMG_M4, n4, 27) + 2, "their two sampled image types (%d, was %d)", count_op(x, on, 27), count_op(SPV_IMG_M4, n4, 27));
            CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M4, n4, 124) + 6, "a bitcast for each of the two fetches, two samples, the gather and the sparse fetch (%d)", count_op(x, on, 124));
            CHECK(count_op(x, on, 30) == count_op(SPV_IMG_M4, n4, 30) + 1, "a sparse result struct of the integer texel");
            CHECK(count_op(x, on, 17) == count_op(SPV_IMG_M4, n4, 17), "no capability added");
            if (val) CHECK(validate(x, on, "M4 sampled uint + int"), "valid SPIR-V");
            free(x);
        }
        vka_spv_imgsel m4b[2] = {{0, 0, 1, 33}, {0, 1, 1, 0}};   // a storage image (R32ui) and a sampled one (uint) in one rewrite
        x = vka_spv_img_retype(SPV_IMG_M4, n4, m4b, 2, &on, err, sizeof err);
        CHECK(x, "M4 storage binding 0 (R32ui) and sampled binding 1 (uint) not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 25) == count_op(SPV_IMG_M4, n4, 25) + 2, "a storage and a sampled image type (%d)", count_op(x, on, 25));
            CHECK(count_op(x, on, 27) == count_op(SPV_IMG_M4, n4, 27) + 1, "one sampled image type (%d)", count_op(x, on, 27));
            CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M4, n4, 124) + 3, "a bitcast for the write, the fetch and the sample (%d)", count_op(x, on, 124));
            if (val) CHECK(validate(x, on, "M4 storage R32ui + sampled uint"), "valid SPIR-V");
            free(x);
        }
        vka_spv_imgsel m4c[1] = {{0, 7, 2, 0}};   // binding 7 alone as int, binding 1 of the same type left float
        x = vka_spv_img_retype(SPV_IMG_M4, n4, m4c, 1, &on, err, sizeof err);
        CHECK(x, "M4 binding 7 as int not retyped: %s", err);
        if (x) { if (val) CHECK(validate(x, on, "M4 binding 7 int"), "valid SPIR-V"); free(x); }
        vka_spv_imgsel q1[1] = {{0, 4, 1, 0}}, q2[1] = {{0, 1, 1, 33}}, q3[1] = {{0, 6, 1, 0}};
        CHECK(!vka_spv_img_retype(SPV_IMG_M4, n4, q1, 1, &on, err, sizeof err), "a depth comparison is refused");
        CHECK(!vka_spv_img_retype(SPV_IMG_M4, n4, q2, 1, &on, err, sizeof err), "a format for a sampled image is refused");
        CHECK(!vka_spv_img_retype(SPV_IMG_M4, n4, q3, 1, &on, err, sizeof err), "a sampler is refused");
        // A pixel shader's (graphics stages retype as compute does: vka_draw.c img_retype_of, vka_pso.c pstate_fill): the implicit-LOD forms only a fragment shader has
        // (Vulkan samples an integer image with implicit LOD through a nearest sampler, vka_tex.c sampler_of), Bias and ConstOffset operands, a projective sample, a LOD
        // query (left float), a 3D texture as int, the separate form, and a storage image read as R32ui, all in one rewrite
        size_t n5 = sizeof SPV_IMG_M5 / 4;
        vka_spv_imgsel m5[5] = {{0, 521, 1, 0}, {0, 522, 2, 0}, {0, 523, 1, 0}, {0, 524, 1, 0}, {0, 527, 1, 33}};
        x = vka_spv_img_retype(SPV_IMG_M5, n5, m5, 5, &on, err, sizeof err);
        CHECK(x, "M5 pixel shader bindings 521-524, 527 not retyped: %s", err);
        if (x) {
            CHECK(count_op(x, on, 25) == count_op(SPV_IMG_M5, n5, 25) + 3, "a uint 2D and an int 3D sampled image type and an R32ui storage one (%d, was %d)", count_op(x, on, 25), count_op(SPV_IMG_M5, n5, 25));
            CHECK(count_op(x, on, 27) == count_op(SPV_IMG_M5, n5, 27) + 2, "their two sampled image types (%d)", count_op(x, on, 27));
            CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M5, n5, 124) + 12, "a bitcast for each of the 11 sampled texels and the storage read (%d)", count_op(x, on, 124));
            CHECK(count_op(x, on, 21) == count_op(SPV_IMG_M5, n5, 21) + 1, "the unsigned type declared");
            CHECK(count_op(x, on, 87) == count_op(SPV_IMG_M5, n5, 87) && count_op(x, on, 91) == count_op(SPV_IMG_M5, n5, 91), "the implicit-LOD samples kept as they are");
            CHECK(count_op(x, on, 105) == 1, "the LOD query kept");
            if (val) CHECK(validate(x, on, "M5 pixel shader uint + int + R32ui"), "valid SPIR-V");
            free(x);
        }
        vka_spv_imgsel m5b[1] = {{0, 522, 1, 0}};   // the 3D texture alone, as uint
        x = vka_spv_img_retype(SPV_IMG_M5, n5, m5b, 1, &on, err, sizeof err);
        CHECK(x, "M5 binding 522 (3D) as uint not retyped: %s", err);
        if (x) { CHECK(count_op(x, on, 124) == count_op(SPV_IMG_M5, n5, 124) + 3, "a bitcast for each of its two samples and its fetch"); if (val) CHECK(validate(x, on, "M5 3D uint"), "valid SPIR-V"); free(x); }
        vka_spv_imgsel q5[1] = {{0, 526, 1, 0}};
        CHECK(!vka_spv_img_retype(SPV_IMG_M5, n5, q5, 1, &on, err, sizeof err), "a pixel shader's implicit-LOD depth comparison is refused");
        // nosep (a draw's selections, vka_shader.c img_sel): the separate image at 524, sampled through OpSampledImage with binding 525's sampler, is refused (that
        // sampler's binding gets no nearest twin); the combined ones keep their samples and gather, and the same selection without nosep (a dispatch's) is taken (above)
        vka_spv_imgsel q6[1] = {{0, 524, 1, 0, 1}}, m5c[3] = {{0, 521, 1, 0, 1}, {0, 522, 2, 0, 1}, {0, 523, 1, 0, 1}};
        CHECK(!vka_spv_img_retype(SPV_IMG_M5, n5, q6, 1, &on, err, sizeof err), "a filtered sample through a separate sampler is refused with nosep");
        CHECK(strstr(err, "separate sampler") != NULL, "refused for its separate sampler (%s)", err);
        x = vka_spv_img_retype(SPV_IMG_M5, n5, m5c, 3, &on, err, sizeof err);
        CHECK(x, "M5 combined bindings 521-523 with nosep not retyped: %s", err);
        if (x) { if (val) CHECK(validate(x, on, "M5 combined nosep"), "valid SPIR-V"); free(x); }
    }
    const char *dir = getenv("DM_VK_SPV_DIR");
    if (dir) {
        DIR *d = opendir(dir); struct dirent *e; int done = 0, refused = 0, idone = 0, irefused = 0, sdone = 0, srefused = 0;
        while (d && (e = readdir(d))) {
            size_t l = strlen(e->d_name); if (l < 4 || strcmp(e->d_name + l - 4, ".spv")) continue;
            char p[1024]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
            size_t nw; uint32_t *w = read_spv(p, &nw); if (!w) continue;
            // every Location-decorated input: find them by a first rewrite of all 32 locations, narrowing on refusal
            uint32_t mask = 0;
            for (size_t i = 5; i < nw; i += w[i] >> 16) { if (!(w[i] >> 16)) break; if ((w[i] & 0xffff) == 71 && (w[i] >> 16) >= 4 && i + 3 < nw && w[i + 2] == 30 && w[i + 3] < 32) {
                uint32_t id = w[i + 1]; for (size_t j = 5; j < nw; j += w[j] >> 16) { if (!(w[j] >> 16)) break; if ((w[j] & 0xffff) == 59 && (w[j] >> 16) >= 4 && j + 3 < nw && w[j + 2] == id && w[j + 3] == 1) mask |= 1u << w[i + 3]; } } }
            uint32_t *x = mask ? vka_spv_vin_retype(w, nw, mask, 0, &on, err, sizeof err) : NULL;
            if (!x) { refused++; if (refused <= 4) printf("  %s: %s\n", e->d_name, mask ? err : "no input"); }
            else { done++; if (val) CHECK(validate(x, on, e->d_name), "%s valid", e->d_name); free(x); }
            uint32_t ib[8]; int ni = float_images(w, nw, ib, 8, 0);   // every float storage image of format Unknown, as uint then as int
            for (int c = 1; ni && c <= 2; c++) {
                vka_spv_imgsel s[8]; for (int k = 0; k < ni; k++) s[k] = (vka_spv_imgsel){0, ib[k], (uint8_t)c, 0};
                uint32_t *y = vka_spv_img_retype(w, nw, s, ni, &on, err, sizeof err);
                if (!y) { irefused++; if (irefused <= 4) printf("  %s: storage images as %s: %s\n", e->d_name, c == 1 ? "uint" : "int", err); continue; }
                idone++; if (val) CHECK(validate(y, on, e->d_name), "%s storage images as %s valid", e->d_name, c == 1 ? "uint" : "int"); free(y);
            }
            ni = float_images(w, nw, ib, 8, 1);   // each float sampled image alone, as uint then as int (one a depth comparison reads is refused)
            for (int k = 0; k < ni; k++) for (int c = 1; c <= 2; c++) {
                vka_spv_imgsel s1 = {0, ib[k], (uint8_t)c, 0};
                uint32_t *y = vka_spv_img_retype(w, nw, &s1, 1, &on, err, sizeof err);
                if (!y) { srefused++; if (srefused <= 4) printf("  %s: sampled image %u as %s: %s\n", e->d_name, ib[k], c == 1 ? "uint" : "int", err); continue; }
                sdone++; if (val) CHECK(validate(y, on, e->d_name), "%s sampled image %u as %s valid", e->d_name, ib[k], c == 1 ? "uint" : "int"); free(y);
            }
            free(w);
        }
        if (d) closedir(d);
        printf("t_android_spvpatch: %d modules rewritten, %d refused in %s; storage images retyped in %d, refused in %d; sampled images retyped %d times, refused %d\n",
               done, refused, dir, idone, irefused, sdone, srefused);
    }
    {   // quad shuffles: each shuffle reads through the four quad broadcasts, the shuffle kept for an index out of the quad; a module without the lane input untouched
        size_t qn = 0; int ch = 0; uint32_t *q = vka_spv_quad_shuffle(SPV_QUAD_FRAG, sizeof SPV_QUAD_FRAG / 4, &qn, &ch, err, sizeof err);
        CHECK(q && ch, "quad shuffle rewrite made (%s)", err);
        if (q) {
            CHECK(count_op(q, qn, 365) == 8, "four quad broadcasts for each of the two shuffles (%d)", count_op(q, qn, 365));
            CHECK(count_op(q, qn, 345) == 2, "the shuffles kept for an index out of the quad");
            int cap = 0; for (size_t i = 5; i < qn && (q[i] & 0xffff) == 17; i += q[i] >> 16) cap |= q[i + 1] == 68;
            CHECK(cap, "GroupNonUniformQuad capability declared");
            if (val) CHECK(validate(q, qn, "quad shuffle"), "quad shuffle module valid");
            free(q);
        }
        uint32_t *n = vka_spv_quad_shuffle(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &qn, &ch, err, sizeof err);
        CHECK(!n && !ch && !err[0], "a pixel shader without shuffles left alone");
        free(n);
    }
    const char *gs = getenv("DM_VK_GS_SPV");
    if (gs) {
        size_t nw; uint32_t *w = read_spv(gs, &nw); CHECK(w, "%s not readable", gs);
        if (w) {
            int ch = 0; size_t sn = 0; uint32_t *sg = vka_spv_subgroup_single(w, nw, &sn, &ch, err, sizeof err); if (sg) { free(w); w = sg; nw = sn; }
            int found = vka_spv_gs_claim(w, nw, 255, NULL, NULL, err, sizeof err);
            CHECK(found >= 0, "%s: memory writes counted (%s)", gs, err);
            uint32_t *x = NULL; size_t xn = 0; int r = found > 0 ? vka_spv_gs_claim(w, nw, 255, &x, &xn, err, sizeof err) : -1;
            if (found > 0) CHECK(r == found && x, "claim module made (%s)", err);
            if (x) {
                CHECK(count_op(x, xn, 218) == count_op(w, nw, 218), "emits as before");
                CHECK(count_op(x, xn, 247) == count_op(w, nw, 247) + found, "a selection around each write");
                CHECK(count_op(x, xn, 229) == count_op(w, nw, 229) + 1, "one exchange for the claim");
                if (val) CHECK(validate(x, xn, "gs claim"), "claim module valid");
                free(x);
            }
            printf("t_android_spvpatch: %s: %d memory writes claimed\n", gs, found);
            free(w); }
    }
    {   // vka_spv_gs_fill: a culling geometry shader made to emit a degenerate triangle on each path that would emit none (Banana Native 0749171c)
        const struct { const uint32_t *w; size_t n; const char *tag; } gm[] = {{SPV_GSFILL_CULL, sizeof SPV_GSFILL_CULL / 4, "gs fill (SPIR-V 1.3)"},
                                                                              {SPV_GSFILL_CULL15, sizeof SPV_GSFILL_CULL15 / 4, "gs fill (SPIR-V 1.5)"}};
        for (int k = 0; k < 2; k++) {
            const uint32_t *w = gm[k].w; size_t nw = gm[k].n;
            uint32_t *x = vka_spv_gs_fill(w, nw, &on, err, sizeof err);
            CHECK(x, "%s: not rewritten: %s", gm[k].tag, err);
            if (!x) continue;
            int nret = count_op(w, nw, 253);   // OpReturn
            CHECK(count_op(x, on, 253) == nret && nret == 3, "%s: the returns kept (%d)", gm[k].tag, nret);
            CHECK(count_op(x, on, 218) == count_op(w, nw, 218) + 3 * nret, "%s: three vertices emitted before each return", gm[k].tag);
            CHECK(count_op(x, on, 219) == count_op(w, nw, 219) + nret, "%s: a primitive ended before each return", gm[k].tag);
            CHECK(count_op(x, on, 247) == count_op(w, nw, 247) + nret, "%s: a selection around each fill", gm[k].tag);
            CHECK(count_op(x, on, 62) == count_op(w, nw, 62) + 1 + count_op(w, nw, 218) + 3 * nret, "%s: the flag cleared once and set after each emit; a Position store per fill vertex", gm[k].tag);
            uint32_t epn = 0, xepn = 0;
            for (size_t i = 5; i < nw && (w[i] >> 16); i += w[i] >> 16) if ((w[i] & 0xffff) == 15) epn = w[i] >> 16;
            for (size_t i = 5; i < on && (x[i] >> 16); i += x[i] >> 16) if ((x[i] & 0xffff) == 15) xepn = x[i] >> 16;
            CHECK(xepn == epn + (w[1] >= 0x10400 ? 1u : 0u), "%s: the flag in the entry point's interface only from SPIR-V 1.4 (%u -> %u words)", gm[k].tag, epn, xepn);
            if (val) CHECK(validate(x, on, gm[k].tag), "%s valid", gm[k].tag);
            size_t on2 = 0; uint32_t *y = vka_spv_gs_fill(x, on, &on2, err, sizeof err);   // a second pass is still taken (the fill emits) and still valid
            if (y && val) CHECK(validate(y, on2, "gs fill twice"), "%s twice valid", gm[k].tag);
            free(y); free(x);
        }
        uint32_t *x = vka_spv_gs_fill(SPV_GSFILL_HELPER, sizeof SPV_GSFILL_HELPER / 4, &on, err, sizeof err);
        CHECK(!x && !err[0], "gs fill: emits in a function of their own are left alone (%s)", err);
        free(x);
        x = vka_spv_gs_fill(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, &on, err, sizeof err);
        CHECK(!x && !err[0], "gs fill: a pixel shader is left alone (%s)", err);
        free(x);
        x = vka_spv_gs_fill(SPV_GSFILL_CULL, 9, &on, err, sizeof err);
        CHECK(!x && err[0], "gs fill: a module cut short is refused");
        free(x);
    }
    {   // Texture pool reads (vka_spv_pool_fb): a bit set before each read of the pool, early depth tests where they give the same result
        size_t pn = sizeof SPV_TPFB_FRAG / 4; int sites = 0, early = 0;
        uint32_t *x = vka_spv_pool_fb(SPV_TPFB_FRAG, pn, 1, 0, 2, 0, VKA_PFB_EARLY, 1, &on, &sites, &early, err, sizeof err);
        CHECK(x, "pool reads: not rewritten: %s", err);
        if (x) {
            CHECK(sites == 3, "pool reads: three reads (glslang loads t again for each, so the same-index test in a block does not apply): %d", sites);
            CHECK(early == 1, "pool reads: early depth tests (no discard, export or store): %d", early);
            CHECK(count_op(x, on, 241) == 3 && count_op(x, on, 247) == count_op(SPV_TPFB_FRAG, pn, 247) + 3, "pool reads: an atomic OR under a selection per site (%d)", count_op(x, on, 241));
            CHECK(count_op(x, on, 16) == count_op(SPV_TPFB_FRAG, pn, 16) + 1, "pool reads: EarlyFragmentTests added");
            {   // the bitmap in a set of its own (set 2 binding 0 here): in the pool's set Qualcomm's driver never wrote it
                int set2 = 0;
                for (size_t i = 5; i < on && (x[i] >> 16); i += x[i] >> 16)
                    if ((x[i] & 0xffff) == 71 && (x[i] >> 16) == 4 && x[i + 2] == 34 && x[i + 3] == 2) set2++;   // OpDecorate <id> DescriptorSet 2
                CHECK(set2 == 1, "pool reads: the bitmap decorated DescriptorSet 2 (%d)", set2);
            }
            if (val) CHECK(validate(x, on, "pool reads"), "pool reads valid");
            free(x);
        }
        x = vka_spv_pool_fb(SPV_TPFB_FRAG, pn, 1, 0, 2, 0, 0, 1, &on, &sites, &early, err, sizeof err);
        CHECK(x && early == 0 && count_op(x, on, 16) == count_op(SPV_TPFB_FRAG, pn, 16), "pool reads: without VKA_PFB_EARLY no mode added");
        if (x && val) CHECK(validate(x, on, "pool reads, late"), "pool reads (late) valid");
        free(x);
        size_t dn = sizeof SPV_PFB_DISCARD / 4;
        x = vka_spv_pool_fb(SPV_PFB_DISCARD, dn, 1, 0, 2, 0, VKA_PFB_EARLY, 1, &on, &sites, &early, err, sizeof err);
        CHECK(x && sites == 1 && early == 0, "pool reads: a discard of its own keeps late tests (sites %d, early %d)", sites, early);
        if (x && val) CHECK(validate(x, on, "pool reads, discard"), "pool reads (discard) valid");
        free(x);
        x = vka_spv_pool_fb(SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, 1, 0, 2, 0, VKA_PFB_EARLY, 1, &on, &sites, &early, err, sizeof err);
        CHECK(!x && !err[0], "pool reads: a module that reads no pool is left alone (%s)", err);
    }
    {   // Pixel shaders that store to memory (VKA_PFB_EARLY_STORE, vka_shader.c "Early depth tests for pixel shaders that store to memory")
        const unsigned ES = VKA_PFB_EARLY | VKA_PFB_EARLY_STORE;
        const struct { const uint32_t *w; size_t n; unsigned fl; int made, sites, early; const char *tag; } t[] = {
            {SPV_ES_STORE, sizeof SPV_ES_STORE / 4, VKA_PFB_EARLY, 0, 0, 0, "a store, its tests kept late"},
            {SPV_ES_STORE, sizeof SPV_ES_STORE / 4, ES, 1, 0, 1 | VKA_PFB_STORES, "a store"},
            {SPV_ES_STORE, sizeof SPV_ES_STORE / 4, ES | VKA_PFB_NO_FB, 1, 0, 1 | VKA_PFB_STORES, "a store, no feedback"},
            {SPV_ES_DISCARD, sizeof SPV_ES_DISCARD / 4, ES, 0, 0, 0, "a store and a discard"},
            {SPV_ES_DEPTH, sizeof SPV_ES_DEPTH / 4, ES, 0, 0, 0, "a store and a depth export"},
            {SPV_ES_POOL, sizeof SPV_ES_POOL / 4, VKA_PFB_EARLY, 1, 1, 0, "an atomic and a pool read, its tests kept late"},
            {SPV_ES_POOL, sizeof SPV_ES_POOL / 4, ES, 1, 1, 1 | VKA_PFB_STORES, "an atomic and a pool read"},
            {SPV_ES_POOL, sizeof SPV_ES_POOL / 4, ES | VKA_PFB_NO_FB, 1, 0, 1 | VKA_PFB_STORES, "an atomic and a pool read, no feedback"},
            {SPV_ES_POOL15, sizeof SPV_ES_POOL15 / 4, ES, 1, 1, 1 | VKA_PFB_STORES, "an atomic and a pool read (SPIR-V 1.5)"},
            {SPV_ES_POOL15, sizeof SPV_ES_POOL15 / 4, ES | VKA_PFB_NO_FB, 1, 0, 1 | VKA_PFB_STORES, "an atomic and a pool read, no feedback (SPIR-V 1.5)"},
            {SPV_TPFB_FRAG, sizeof SPV_TPFB_FRAG / 4, ES, 1, 3, 1, "pool reads alone"},
            {SPV_TPFB_FRAG, sizeof SPV_TPFB_FRAG / 4, ES | VKA_PFB_NO_FB, 0, 0, 0, "pool reads alone, no feedback"},
            {SPV_TRI_FRAG, sizeof SPV_TRI_FRAG / 4, ES, 0, 0, 0, "no store"},
        };
        for (size_t k = 0; k < sizeof t / sizeof *t; k++) {
            int sites = -1, early = -1; size_t xn = 0;
            uint32_t *x = vka_spv_pool_fb(t[k].w, t[k].n, 1, 0, 2, 0, t[k].fl, 1, &xn, &sites, &early, err, sizeof err);
            CHECK(!!x == t[k].made && !err[0], "early stores, %s: %s (%s)", t[k].tag, x ? "rewritten" : "left alone", err);
            CHECK(sites == t[k].sites && early == t[k].early, "early stores, %s: %d reads, early %d", t[k].tag, sites, early);
            if (!x) continue;
            CHECK(count_op(x, xn, 16) == count_op(t[k].w, t[k].n, 16) + (early != 0), "early stores, %s: EarlyFragmentTests", t[k].tag);
            if (!sites) CHECK(xn == t[k].n + 3 && x[3] == t[k].w[3], "early stores, %s: the mode and nothing else (%zu -> %zu words)", t[k].tag, t[k].n, xn);
            if (val) CHECK(validate(x, xn, t[k].tag), "early stores, %s: valid", t[k].tag);
            int s2 = 0, e2 = 0; size_t yn = 0; uint32_t *y = vka_spv_pool_fb(x, xn, 1, 0, 3, 0, ES | VKA_PFB_NO_FB, 1, &yn, &s2, &e2, err, sizeof err);
            if (early) CHECK(!y, "early stores, %s: a module that has the mode is left alone", t[k].tag);
            free(y); free(x);
        }
    }
    // DM_VK_PFB_SPV_DIR=<folder of .spv modules>: each one that reads the pool rewritten (vertex-pipeline stores allowed, early tests asked for) and validated
    const char *pd = getenv("DM_VK_PFB_SPV_DIR");
    if (pd) {
        DIR *dir = opendir(pd); int nmod = 0, nrw = 0;
        struct dirent *de;
        while (dir && (de = readdir(dir))) {
            size_t l = strlen(de->d_name); if (l < 5 || strcmp(de->d_name + l - 4, ".spv")) continue;
            char path[1024]; snprintf(path, sizeof path, "%s/%s", pd, de->d_name);
            FILE *f = fopen(path, "rb"); if (!f) continue;
            long sz = fseek(f, 0, SEEK_END) ? -1 : ftell(f);
            if (sz < 20 || fseek(f, 0, SEEK_SET)) { fclose(f); continue; }
            uint32_t *w = malloc((size_t)sz); size_t nw = w ? fread(w, 1, (size_t)sz, f) / 4 : 0; fclose(f);
            if (!w) continue;
            int sites = 0, early = 0; nmod++;
            uint32_t *x = vka_spv_pool_fb(w, nw, 1, 0, 2, 0, VKA_PFB_VTX_STORES | VKA_PFB_EARLY, 1, &on, &sites, &early, err, sizeof err);
            CHECK(x || !err[0], "%s: pool reads refused: %s", path, err);
            if (x) { nrw++; if (val) CHECK(validate(x, on, path), "%s pool reads valid", path); free(x); }
            free(w);
        }
        if (dir) closedir(dir);
        printf("t_android_spvpatch: %d of %d modules in %s read the pool and were rewritten\n", nrw, nmod, pd);
    }
    {   // vka_spv_array_len: the texture pool's 2^20 array at (set 1, binding 0) cut to a device's table; the sampler array at binding 1 (4096) and everything else stay
        enum { BOUND = 13 };
        const uint32_t m[] = {0x07230203u, 0x00010300u, 0, BOUND, 0,
            (2u << 16) | 17, 1, (3u << 16) | 14, 0, 1,
            (4u << 16) | 71, 9, 34, 1, (4u << 16) | 71, 9, 33, 0, (4u << 16) | 71, 11, 34, 1, (4u << 16) | 71, 11, 33, 1,
            (3u << 16) | 22, 1, 32, (9u << 16) | 25, 2, 1, 1, 0, 0, 0, 1, 0, (4u << 16) | 21, 3, 32, 0,
            (4u << 16) | 43, 3, 4, 0x100000, (4u << 16) | 28, 5, 2, 4, (4u << 16) | 32, 6, 0, 5, (4u << 16) | 59, 6, 9, 0,
            (2u << 16) | 26, 7, (4u << 16) | 43, 3, 8, 4096, (4u << 16) | 28, 10, 7, 8, (4u << 16) | 32, 12, 0, 10, (4u << 16) | 59, 12, 11, 0};
        size_t mn = sizeof m / sizeof *m, an = 0; uint32_t *a = vka_spv_array_len(m, mn, 1, 0, 499680, &an);
        CHECK(a, "the pool array is not cut");
        if (a) {
            CHECK(an == mn + 4 && a[3] == BOUND + 1, "one constant added (%zu words, bound %u)", an, a[3]);
            int arr = 0, cst = 0, other = 0;
            for (size_t i = 5; i < an; i += a[i] >> 16) {
                uint32_t op = a[i] & 0xffff;
                if (op == 28 && a[i + 1] == 5) arr = a[i + 3] == BOUND;
                if (op == 28 && a[i + 1] == 10) other = a[i + 3] == 8;
                if (op == 43 && a[i + 2] == BOUND) cst = a[i + 1] == 3 && a[i + 3] == 499680 && (a[i + 4] & 0xffff) == 28;   // right before its array
            }
            CHECK(arr && cst && other, "the array takes the new constant (%d), which holds the length and sits before it (%d); the sampler array is as it was (%d)", arr, cst, other);
            free(a);
        }
        CHECK(!vka_spv_array_len(m, mn, 1, 0, 0x100000, &an), "an array no longer than the table is left alone");
        CHECK(!vka_spv_array_len(m, mn, 1, 1, 4096, &an), "the sampler array at its own length is left alone");
        CHECK(!vka_spv_array_len(m, mn, 0, 0, 16, &an), "no variable at that set: nothing changes");
        CHECK(!vka_spv_array_len(m, 9, 1, 0, 16, &an), "a module cut short is refused");
    }
    {   // vka_spv_shuffle_xor (DroidPlay Core 8115593e): each shuffle a ShuffleXor by lane ^ index, the same lane read; a module without shuffles is left alone
        size_t sn = sizeof SPV_SHX_COMP / 4, on = 0; int ns = 0; char e[256];
        uint32_t *x = vka_spv_shuffle_xor(SPV_SHX_COMP, sn, &on, &ns, e, sizeof e);
        CHECK(x, "the shuffles are not rewritten: %s", e);
        if (x) {
            CHECK(ns == 2 && count_op(x, on, 345) == 0 && count_op(x, on, 346) == count_op(SPV_SHX_COMP, sn, 346) + 2, "two shuffles made ShuffleXor (%d sites)", ns);
            CHECK(count_op(x, on, 198) == count_op(SPV_SHX_COMP, sn, 198) + 2 && x[3] == SPV_SHX_COMP[3] + 4, "an xor and a lane load each, four new ids");
            if (val) CHECK(validate(x, on, "shuffle xor"), "valid SPIR-V");
            size_t on2 = 0; int ns2 = 0; e[0] = 1;
            CHECK(!vka_spv_shuffle_xor(x, on, &on2, &ns2, e, sizeof e) && !e[0], "a module without shuffles: nothing to do");
            free(x);
        }
        uint32_t *t = malloc(sizeof SPV_SHX_COMP); memcpy(t, SPV_SHX_COMP, sizeof SPV_SHX_COMP);
        for (size_t i = 5; i < sn; i += t[i] >> 16) if ((t[i] & 0xffff) == 71 && t[i + 2] == 11 && t[i + 3] == 41) t[i + 3] = 40;   // the lane built-in renamed away
        CHECK(!vka_spv_shuffle_xor(t, sn, &on, &ns, e, sizeof e) && e[0], "no lane built-in: refused with a reason");
        free(t);
    }
    {   // vka_spv_shuffle_halves: the shuffles of lane (lane & -32) | k as two broadcasts and a select; the shuffle of a computed lane is left alone
        size_t sn = sizeof SPV_SHH_COMP / 4, on = 0; int ns = 0; char e[256];
        uint32_t *x = vka_spv_shuffle_halves(SPV_SHH_COMP, sn, &on, &ns, e, sizeof e);
        CHECK(x, "the shuffles are not rewritten: %s", e);
        if (x) {
            CHECK(ns == 2 && count_op(x, on, 345) == 1 && count_op(x, on, 337) == 4 && count_op(x, on, 169) == count_op(SPV_SHH_COMP, sn, 169) + 2,
                  "two shuffles made two broadcasts and a select each, the third left (%d sites)", ns);
            int ballot = 0, lanes = 0;
            for (size_t i = 5; i < on; i += x[i] >> 16) {
                if ((x[i] & 0xffff) == 17 && x[i + 1] == 64) ballot = 1;
                if ((x[i] & 0xffff) == 43 && (x[i + 3] == 5 || x[i + 3] == 37 || x[i + 3] == 32)) lanes++;
            }
            CHECK(ballot && lanes >= 3, "the GroupNonUniformBallot capability added (%d), the lanes 5, 37 and 32 as constants (%d)", ballot, lanes);
            if (val) CHECK(validate(x, on, "shuffle halves"), "valid SPIR-V");
            size_t on2 = 0; int ns2 = 0; e[0] = 1;
            CHECK(!vka_spv_shuffle_halves(x, on, &on2, &ns2, e, sizeof e) && !e[0], "the rewritten module: nothing more to do");
            free(x);
        }
        size_t on3 = 0; int ns3 = 0; e[0] = 1;
        CHECK(!vka_spv_shuffle_halves(SPV_SHX_COMP, sizeof SPV_SHX_COMP / 4, &on3, &ns3, e, sizeof e) && !e[0], "shuffles of other lanes: nothing to do");
    }
    {   // vka_spv_exact_float: every float arithmetic result NoContraction once (the compute form of a mesh program; a depth prepass and its EQUAL colour pass)
        const uint32_t *src = SPV_TPFB_FRAG; size_t sn = sizeof SPV_TPFB_FRAG / 4, on = 0; int ns = 0; char e[256];
        static uint8_t ft[1 << 16]; memset(ft, 0, sizeof ft); int want = 0;   // float types, then the float arithmetic results the pass must decorate
        for (size_t i = 5; i < sn; i += src[i] >> 16) {
            uint32_t op = src[i] & 0xffff;
            if (op == 22 && src[i + 1] < sizeof ft) ft[src[i + 1]] = 1;
            else if ((op == 23 || op == 24) && src[i + 1] < sizeof ft && src[i + 2] < sizeof ft && ft[src[i + 2]]) ft[src[i + 1]] = 1;
            else if ((op == 127 || op == 129 || op == 131 || op == 133 || op == 136 || op == 140 || op == 141 || (op >= 142 && op <= 146) || op == 148) && src[i + 1] < sizeof ft && ft[src[i + 1]]) want++;
        }
        uint32_t *x = vka_spv_exact_float(src, sn, &on, &ns, e, sizeof e);
        CHECK(want > 0 && x && ns == want && on == sn + 3 * (size_t)want, "float results decorated: %d of %d (%s)", ns, want, e);
        if (x) {
            int dec = 0; for (size_t i = 5; i < on; i += x[i] >> 16) if ((x[i] & 0xffff) == 71 && (x[i] >> 16) == 3 && x[i + 2] == 42) dec++;
            CHECK(dec >= want, "NoContraction decorations: %d for %d results", dec, want);
            if (val) CHECK(validate(x, on, "exact float"), "valid SPIR-V");
            size_t on2 = 0; int ns2 = 0; e[0] = 1;
            CHECK(!vka_spv_exact_float(x, on, &on2, &ns2, e, sizeof e) && !e[0], "the rewritten module: nothing more to do");
            free(x);
        }
        size_t on3 = 0; int ns3 = 0;
        CHECK(!vka_spv_exact_float(src, 3, &on3, &ns3, e, sizeof e) && e[0], "not SPIR-V: refused with a reason");
    }
    // vka_spv_subgroup_single leaves no subgroup capability or dead subgroup built-in behind (peanuts-native bc073962)
    {
        static const uint32_t GS_SG_STRIP[156] = {
            0x07230203, 0x00010600, 0x00070000, 0x0000001a, 0x00000000, 0x00020011, 0x00000002, 0x00020011, 0x0000003d, 0x00020011, 0x00000040, 0x0003000e,
            0x00000000, 0x00000001, 0x0008000f, 0x00000003, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00000004, 0x00030010, 0x00000001,
            0x00000016, 0x00040010, 0x00000001, 0x00000000, 0x00000001, 0x00030010, 0x00000001, 0x0000001d, 0x00040010, 0x00000001, 0x0000001a, 0x00000003,
            0x00040005, 0x00000003, 0x616d7165, 0x00006b73, 0x00030047, 0x00000005, 0x00000002, 0x00050048, 0x00000005, 0x00000000, 0x0000000b, 0x00000000,
            0x00040047, 0x00000003, 0x0000000b, 0x00001140, 0x00040047, 0x00000004, 0x0000001e, 0x00000000, 0x00020013, 0x00000006, 0x00030021, 0x00000007,
            0x00000006, 0x00030016, 0x00000008, 0x00000020, 0x00040017, 0x00000009, 0x00000008, 0x00000004, 0x00040015, 0x0000000a, 0x00000020, 0x00000000,
            0x00040017, 0x0000000b, 0x0000000a, 0x00000004, 0x00040015, 0x0000000c, 0x00000020, 0x00000001, 0x0004002b, 0x0000000c, 0x0000000d, 0x00000000,
            0x0004002b, 0x0000000a, 0x0000000e, 0x00000003, 0x0004002b, 0x0000000a, 0x0000000f, 0x00000000, 0x0003001e, 0x00000005, 0x00000009, 0x0004001c,
            0x00000010, 0x00000005, 0x0000000e, 0x00040020, 0x00000011, 0x00000001, 0x00000010, 0x0004003b, 0x00000011, 0x00000002, 0x00000001, 0x00040020,
            0x00000012, 0x00000001, 0x0000000b, 0x0004003b, 0x00000012, 0x00000003, 0x00000001, 0x00040020, 0x00000013, 0x00000003, 0x0000000b, 0x0004003b,
            0x00000013, 0x00000004, 0x00000003, 0x00020014, 0x00000014, 0x00030029, 0x00000014, 0x00000015, 0x00050036, 0x00000006, 0x00000001, 0x00000000,
            0x00000007, 0x000200f8, 0x00000016, 0x0004003d, 0x0000000b, 0x00000017, 0x00000003, 0x00050153, 0x0000000b, 0x00000018, 0x0000000e, 0x00000015,
            0x000500c7, 0x0000000b, 0x00000019, 0x00000017, 0x00000018, 0x0003003e, 0x00000004, 0x00000019, 0x000100da, 0x000100db, 0x000100fd, 0x00010038
        };
        static const uint32_t CS_SG_KEEP[88] = {
            0x07230203, 0x00010600, 0x00070000, 0x00000010, 0x00000000, 0x00020011, 0x00000001, 0x00020011, 0x0000003d, 0x00020011, 0x00000040, 0x0003000e,
            0x00000000, 0x00000001, 0x0006000f, 0x00000005, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00060010, 0x00000001, 0x00000011, 0x00000001,
            0x00000001, 0x00000001, 0x00040047, 0x00000002, 0x0000000b, 0x00000028, 0x00020013, 0x00000003, 0x00030021, 0x00000004, 0x00000003, 0x00040015,
            0x00000005, 0x00000020, 0x00000000, 0x00040017, 0x00000006, 0x00000005, 0x00000004, 0x00020014, 0x00000007, 0x0004002b, 0x00000005, 0x00000008,
            0x00000003, 0x00030029, 0x00000007, 0x00000009, 0x00040020, 0x0000000a, 0x00000001, 0x00000005, 0x0004003b, 0x0000000a, 0x00000002, 0x00000001,
            0x00050036, 0x00000003, 0x00000001, 0x00000000, 0x00000004, 0x000200f8, 0x0000000b, 0x0004003d, 0x00000005, 0x0000000c, 0x00000002, 0x00050153,
            0x00000006, 0x0000000d, 0x00000008, 0x00000009, 0x00050051, 0x00000005, 0x0000000e, 0x0000000d, 0x00000000, 0x00050080, 0x00000005, 0x0000000f,
            0x0000000c, 0x0000000e, 0x000100fd, 0x00010038
        };
        int chg = 0; size_t sn = 0; char serr[256] = "";
        uint32_t *s0 = vka_spv_subgroup_single(GS_SG_STRIP, sizeof GS_SG_STRIP / 4, &sn, &chg, serr, sizeof serr);
        CHECK(s0 && chg, "subgroup single strips GS (%s)", serr);
        if (s0) {
            int caps = 0, eq_vars = 0;
            for (size_t i = 5; i < sn && (s0[i] >> 16); i += s0[i] >> 16) {
                uint32_t op = s0[i] & 0xffff;
                if (op == 17 && s0[i + 1] >= 61 && s0[i + 1] <= 68) caps++;
                if (op == 59 && s0[i + 2] == 3) eq_vars++;
            }
            CHECK(caps == 0 && eq_vars == 0, "GroupNonUniform caps (%d) and dead SubgroupEqMask var (%d) stripped", caps, eq_vars);
            if (val) CHECK(validate(s0, sn, "subgroup single strip"), "stripped GS module valid");
            free(s0);
        }
        chg = 0; sn = 0; serr[0] = 0;
        uint32_t *s1 = vka_spv_subgroup_single(CS_SG_KEEP, sizeof CS_SG_KEEP / 4, &sn, &chg, serr, sizeof serr);
        CHECK(s1 && chg, "subgroup single keeps SubgroupId CS (%s)", serr);
        if (s1) {
            int caps = 0;
            for (size_t i = 5; i < sn && (s1[i] >> 16); i += s1[i] >> 16)
                if ((s1[i] & 0xffff) == 17 && s1[i + 1] >= 61 && s1[i + 1] <= 68) caps++;
            CHECK(caps == 2, "GroupNonUniform caps kept when SubgroupId present (%d)", caps);
            if (val) CHECK(validate(s1, sn, "subgroup single keep"), "kept CS module valid");
            free(s1);
        }
    }
    // The translator's quad operations (SHFL with a constant lane inside the quad: ShufflePass) in a stage without subgroup operations: each gives its own value
    {
        static const uint32_t FS_QUAD[105] = {
            0x07230203, 0x00010300, 0x00070000, 0x00000012, 0x00000000, 0x00020011, 0x00000001, 0x00020011, 0x0000003d, 0x00020011, 0x00000044, 0x0003000e,
            0x00000000, 0x00000001, 0x0007000f, 0x00000004, 0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00030010, 0x00000001, 0x00000007,
            0x00040047, 0x00000002, 0x0000001e, 0x00000000, 0x00040047, 0x00000003, 0x0000001e, 0x00000000, 0x00020013, 0x00000004, 0x00030021, 0x00000005,
            0x00000004, 0x00030016, 0x00000006, 0x00000020, 0x00040015, 0x00000007, 0x00000020, 0x00000000, 0x0004002b, 0x00000007, 0x00000008, 0x00000000,
            0x0004002b, 0x00000007, 0x00000009, 0x00000002, 0x0004002b, 0x00000007, 0x0000000a, 0x00000003, 0x00040020, 0x0000000b, 0x00000001, 0x00000006,
            0x00040020, 0x0000000c, 0x00000003, 0x00000006, 0x0004003b, 0x0000000b, 0x00000002, 0x00000001, 0x0004003b, 0x0000000c, 0x00000003, 0x00000003,
            0x00050036, 0x00000004, 0x00000001, 0x00000000, 0x00000005, 0x000200f8, 0x0000000d, 0x0004003d, 0x00000006, 0x0000000e, 0x00000002, 0x0006016e,
            0x00000006, 0x0000000f, 0x0000000a, 0x0000000e, 0x00000008, 0x0006016d, 0x00000006, 0x00000010, 0x0000000a, 0x0000000e, 0x00000009, 0x00050083,
            0x00000006, 0x00000011, 0x0000000f, 0x00000010, 0x0003003e, 0x00000003, 0x00000011, 0x000100fd, 0x00010038
        };
        int chg = 0; size_t sn = 0; char serr[256] = "";
        uint32_t *s = vka_spv_subgroup_single(FS_QUAD, sizeof FS_QUAD / 4, &sn, &chg, serr, sizeof serr);
        CHECK(s && chg, "subgroup single rewrites quad operations (%s)", serr);
        if (s) {
            int caps = 0, quads = 0, copies = 0;
            for (size_t i = 5; i < sn && (s[i] >> 16); i += s[i] >> 16) {
                uint32_t op = s[i] & 0xffff;
                caps += op == 17 && s[i + 1] >= 61 && s[i + 1] <= 68; quads += op == 365 || op == 366; copies += op == 83;
            }
            CHECK(!caps && !quads && copies == 2, "no quad operation (%d) or subgroup capability (%d) left, %d values copied", quads, caps, copies);
            if (val) CHECK(validate(s, sn, "subgroup single quad"), "quad module valid");
            free(s);
        }
    }
    printf("t_android_spvpatch: %s%s\n", g_fail ? "FAILED" : "ok", val ? "" : " (no spirv-val: structure only)");
    return g_fail != 0;
}
