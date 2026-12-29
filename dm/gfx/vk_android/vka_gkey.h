// What a graphics pipeline is made from beyond its shaders and layout (vka_pso.c), free of Vulkan so the prewarm list's unit test (dm/host/tests/t_android_pwlist.c)
// can read it: zero-filled, then compared bytewise. Formats and enums are VkFormat / Vk* values. The prewarm list (vka_pwlist.h) stores keys as these bytes, with a
// fingerprint of this layout (vka_pw_layout): a change here makes older lists, the profiles' shipped seed lists among them, unreadable (t_android_pwlist checks them)
#ifndef VKA_GKEY_H
#define VKA_GKEY_H
#include <stdint.h>
typedef struct {   // what a graphics pipeline is made from beyond its shaders and layout: zero-filled, then compared bytewise
    uint32_t cfmt[8], dfmt, sfmt;     // attachment formats (VK_FORMAT_UNDEFINED = none)
    uint8_t ncolor, samples, topo, poly_mode, depth_clamp, a2c, logic_en, logic_op, gl_depth, fs_variant, alpha_func, gs_fx;   // fs_variant: DMSH_VK_MOD_*; alpha_func: NVN_ALPHA_FUNC_* or 0; gs_fx: 1 = the geometry module with the claim (vka_shader_gs_module)
    uint32_t vin_u, vin_s;            // float vertex inputs fed UINT / SINT formats: retyped in the vertex module (vka_spvpatch.c), by location
    uint8_t early_bounds, pad_eb[3];  // 1 = the pixel module that tests before shading (vka_shader_early_module). In what was padding: older lists read as 0 there
    uint64_t tex_u[5], tex_s[5];      // float textures and images bound to UINT / SINT textures: retyped in their stage's module (vka_shader_img_gfx_module), by binding range
                                      // (DMSH_VK_STAGE_BINDINGS each: vertex or mesh, tess control or task, tess evaluation, geometry, fragment) and bit n = binding n in it
                                      // (n < 64: VKA_GKEY_RT_LOCAL). Zero in every list written before 2026-12-28 (the field was there, unused): such a record is the
                                      // pipeline with no retype, as it was made then (vka_gkey_rt_set / vka_gkey_rt_get)
    struct { uint8_t en, src, dst, op, srca, dsta, opa, mask; } att[8];
    uint32_t vin_static;              // no vertex input dynamic state: the attributes and bindings below are part of the pipeline
    struct { uint32_t fmt, offset; uint8_t binding, used, pad[2]; } va[32];   // by location
    struct { uint32_t stride, divisor; uint8_t used, pad[3]; } vb[33];         // by binding (stream; 32 = the zero buffer of inputs no attribute feeds)
} vka_gkey;
// The retype choice of one graphics stage in the key (vka_draw.c img_retype_of, vka_pso.c pstate_fill): b[] are vka_imgrt entries (set 0 binding << 16 | SPIR-V Image
// Format << 8 | class 1 uint / 2 sint), in binding order, ended by 0 or n. A graphics retype keeps format Unknown (0), so the key's bits give the entries back exactly.
// Only the first VKA_GKEY_RT_LOCAL bindings of a range fit: set returns 0 (nothing set) for an entry past them, another range, a format or another class
#define VKA_GKEY_RT_RANGES 5
#define VKA_GKEY_RT_LOCAL 64
#define VKA_GKEY_RT_STAGE_BINDINGS 128   // DMSH_VK_STAGE_BINDINGS (dmsh_abi_vk.h; vka_pso.c asserts they agree)
static inline int vka_gkey_rt_fits(uint32_t e) {
    uint32_t b = e >> 16, r = b / VKA_GKEY_RT_STAGE_BINDINGS, n = b % VKA_GKEY_RT_STAGE_BINDINGS, c = e & 0xff;
    return r < VKA_GKEY_RT_RANGES && n < VKA_GKEY_RT_LOCAL && (e >> 8 & 0xff) == 0 && (c == 1 || c == 2);
}
static inline int vka_gkey_rt_set(vka_gkey *k, const uint32_t *b, int n) {
    for (int i = 0; i < n && b[i]; i++) if (!vka_gkey_rt_fits(b[i])) return 0;
    for (int i = 0; i < n && b[i]; i++) {
        uint32_t x = b[i] >> 16, r = x / VKA_GKEY_RT_STAGE_BINDINGS; uint64_t bit = 1ull << (x % VKA_GKEY_RT_STAGE_BINDINGS);
        if ((b[i] & 0xff) == 1) k->tex_u[r] |= bit; else k->tex_s[r] |= bit;
    }
    return 1;
}
// Range r's entries into b (max places, zero-filled past the last), in binding order; the count. A binding set in both masks (no host writes one) is taken as neither
static inline int vka_gkey_rt_get(const vka_gkey *k, int r, uint32_t *b, int max) {
    int m = 0;
    for (int i = 0; i < max; i++) b[i] = 0;
    if (r < 0 || r >= VKA_GKEY_RT_RANGES) return 0;
    uint64_t u = k->tex_u[r], s = k->tex_s[r], both = u & s; u &= ~both; s &= ~both;
    for (uint32_t n = 0; n < VKA_GKEY_RT_LOCAL && m < max; n++)
        if ((u | s) >> n & 1) b[m++] = ((uint32_t)r * VKA_GKEY_RT_STAGE_BINDINGS + n) << 16 | (u >> n & 1 ? 1u : 2u);
    return m;
}
#endif
