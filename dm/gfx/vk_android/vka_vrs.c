// NVN2's variable rate shading on the Vulkan replay. A game binds a shading rate image (nvnCommandBufferBindShadingRateImage: a texel of one byte per 16x16 pixels of the targets)
// and gives each viewport a palette of 16 rates (nvnCommandBufferShadingRateImagePalette(cb, viewport, count, rates); count 0 turns it off): the pixel shaders of the draws run
// at the rate the palette names for the texel's value. The rates are the hardware's (Mesa's clc597.h, SET_VARIABLE_PIXEL_RATE_SHADING_INDEX_TO_RATE): 0 culls, 1-4 several a pixel,
// 5 one a pixel, 6 2x1, 7 1x2, 8 2x2, 9 4x2, 10 2x4, 11 4x4. The prototypes were read from Ocarina of Time's calls (main, 0x63f7f8: viewport, 16, 16 words; 0x2548fc: viewport,
// 0, NULL) and the image's layout from its SDK's BindShadingRateImage (sdk 0x69b9c0: SET_SHADING_RATE_INDEX_SURFACE); that a palette word is the hardware's value fits the palettes Ocarina of Time
// sets (viewport 0: 5 5 5 5 7 7 7 7 8 8 8 a a b 8 b, seen 2026-12-01).
// Here: VK_KHR_fragment_shading_rate's attachment, in the device's texels (V.fsr_texel: 16x16 on Qualcomm's driver, 8x8 on Turnip, where a game's texel is 2x2 of them). Its texel is the rate itself (log2 width << 2 | log2 height), not an index, so the image is converted by a small
// compute pass (vka_vrs_spv.h) before the first pass that uses it, again after the next bind and in the next frame. Culled and supersampled texels are drawn at one a pixel (the
// same or a better picture). Every graphics pipeline is made with the attachment's rate in place of its own (vka_pso.c pstate_fill): without an attachment that is one a pixel.
// Only viewport 0's palette is used (one viewport is drawn). DM_VK_VRS=1 (restart, default 0), DM_VK_VRS_LIVE=0 (live): no attachment, the pipelines as they are.
// docs/reference/rendering.md "NVN2 shading rate images as a fragment shading rate attachment (Android)"
#if defined(__ANDROID__)
#include "vka.h"
#include "vka_vrs.h"
#include "vka_vrs_spv.h"
#include <stdlib.h>
#include <string.h>

uint64_t vka_frame(void);
typedef struct { VkImage img; VkDeviceMemory mem; VkImageView view; uint32_t w, h; } rimg;
static struct {
    int state; VkDescriptorSetLayout dsl; VkPipelineLayout lay; VkPipeline p;
    rimg r; uint64_t gen, frame; uint32_t pal[2]; VkImageView out; uint64_t nconv, npass, told;
} G;

static int ready(void) {
    if (G.state) return G.state > 0;
    G.state = -1;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    VkResult r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &G.dsl);
    VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &G.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (!r) r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &G.lay);
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_vrs_comp, .pCode = vka_vrs_comp}; VkShaderModule m = VK_NULL_HANDLE;
    if (!r) r = vk.vkCreateShaderModule(V.dev, &mi, NULL, &m);
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = G.lay};
    if (!r) r = vk.vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &G.p);
    if (m) vk.vkDestroyShaderModule(V.dev, m, NULL);
    if (r) { VRED("shading rate images: the conversion pipeline: %d: drawn at full rate", r); return 0; }
    G.state = 1; return 1;
}
static void rimg_drop(rimg *o) { if (o->view) vk.vkDestroyImageView(V.dev, o->view, NULL); if (o->img) vk.vkDestroyImage(V.dev, o->img, NULL); if (o->mem) vk.vkFreeMemory(V.dev, o->mem, NULL); }
static void rimg_free(void *p) { rimg_drop(p); free(p); }
static int rimg_get(VkCommandBuffer cb, uint32_t w, uint32_t h) {   // G.r of w x h texels, in GENERAL; 0 = cannot be made
    if (G.r.img && G.r.w == w && G.r.h == h) return 1;
    if (G.r.img) { rimg *o = malloc(sizeof *o); if (o) { *o = G.r; vka_after(vka_fence_last(), rimg_free, o); } memset(&G.r, 0, sizeof G.r); }
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_R8_UINT, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR};
    VkResult r = vk.vkCreateImage(V.dev, &ci, NULL, &G.r.img);
    VkMemoryRequirements mr = {0}; if (!r) vk.vkGetImageMemoryRequirements(V.dev, G.r.img, &mr);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = r ? 0 : vka_mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r && ai.memoryTypeIndex == UINT32_MAX) r = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!r) r = vk.vkAllocateMemory(V.dev, &ai, NULL, &G.r.mem);
    if (!r) r = vk.vkBindImageMemory(V.dev, G.r.img, G.r.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = G.r.img, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8_UINT, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vk.vkCreateImageView(V.dev, &vi, NULL, &G.r.view);
    if (r) { VRED_ONCE("shading rate image %ux%u: %d: drawn at full rate", w, h, r); rimg_drop(&G.r); memset(&G.r, 0, sizeof G.r); return 0; }
    vka_img_barrier(cb, G.r.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    G.r.w = w; G.r.h = h; return 1;
}
uint64_t vka_vrs_key(const vka_dstate *d) { return V.fsr_att && d->srate.has && d->srate_n > 0 && VKA_ENV("DM_VK_VRS_LIVE", 1) ? d->srate_gen : 0; }
VkImageView vka_vrs_view(const vka_dstate *d, VkCommandBuffer cb, uint32_t w, uint32_t h) {
    uint64_t key = vka_vrs_key(d); if (!key || !ready()) return VK_NULL_HANDLE;
    uint32_t tx = V.fsr_texel, sc = 16 / tx;   // the attachment's texel (16 or 8 pixels), and how many of them a texel of the game's image is
    uint32_t pal[2]; int coarse = vrs_palette(d->srate_pal, d->srate_n, pal);
    int force = VKA_ENV("DM_VK_VRS_FORCE", 0);   // (diagnostic, live: every texel of the image at this hardware rate, 11 = 4x4: what the attachment itself does)
    if (force) { int32_t f[16]; for (int i = 0; i < 16; i++) f[i] = force; coarse = vrs_palette(f, 16, pal); }
    if (!coarse) return VK_NULL_HANDLE;   // every entry is one a pixel (or finer)
    if (G.out && G.gen == key && G.frame == vka_frame() && pal[0] == G.pal[0] && pal[1] == G.pal[1]) {
        if ((w + tx - 1) / tx > G.r.w || (h + tx - 1) / tx > G.r.h) return VK_NULL_HANDLE;   // another target: the game's image is not its
        G.npass++; return G.out;
    }
    vka_img *im = vka_tex_get(&d->srate.t, cb);
    uint32_t lv = d->srate.has_v && d->srate.v.set_levels ? d->srate.v.base_level : 0, l0 = d->srate.has_v && d->srate.v.set_layers ? d->srate.v.min_layer : 0;
    if (!im || im->f.vk != VK_FORMAT_R8_UINT || im->samples != 1 || !vka_img_lv(im, &lv)) {
        VRED_ONCE("shading rate image: NVN format %#x (VkFormat %d) %ux%u is not taken: drawn at full rate", d->srate.t.d.format, im ? (int)im->f.vk : 0, d->srate.t.d.width, d->srate.t.d.height);
        return VK_NULL_HANDLE;
    }
    uint32_t iw = im->w >> lv ? im->w >> lv : 1, ih = im->h >> lv ? im->h >> lv : 1;
    if ((w + 15) / 16 > iw || (h + 15) / 16 > ih) { VRED_ONCE("shading rate image %ux%u is smaller than a %ux%u pass takes: drawn at full rate", iw, ih, w, h); return VK_NULL_HANDLE; }
    VkImageView sv = vka_view(im, VK_FORMAT_R8_UINT, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, lv, 1, l0, 1, NULL);
    if (!sv || !rimg_get(cb, iw * sc, ih * sc)) return VK_NULL_HANDLE;
    vka_barrier(cb);   // the game's writes of its image (and an earlier pass's reads of ours) before the conversion
    VkDescriptorImageInfo ii[2] = {{VK_NULL_HANDLE, sv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, G.r.view, VK_IMAGE_LAYOUT_GENERAL}}; VkWriteDescriptorSet wr[2];
    for (uint32_t i = 0; i < 2; i++) wr[i] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = i, .descriptorCount = 1,
                                                                   .descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .pImageInfo = &ii[i]};
    uint32_t pc[5] = {pal[0], pal[1], iw * sc, ih * sc, sc};
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.p);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_COMPUTE, G.lay, 0, 2, wr);
    vk.vkCmdPushConstants(cb, G.lay, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    vk.vkCmdDispatch(cb, (iw * sc + 7) / 8, (ih * sc + 7) / 8, 1);
    vka_barrier(cb);
    vka_dyn_invalidate();   // set 0 pushed in another layout and a pipeline bound (as vka_dlss.c)
    if (!G.nconv++) {
        char t[64]; int o = 0; t[0] = 0; for (int i = 0; i < d->srate_n && i < 16; i++) o += snprintf(t + o, sizeof t - (size_t)o, " %x", (unsigned)d->srate_pal[i]);
        VLOG("shading rate image: serial %llu %ux%u for a %ux%u pass, palette%s: the attachment of its passes (DM_VK_VRS)", (unsigned long long)im->serial, iw, ih, w, h, t);
    }
    G.gen = key; G.frame = vka_frame(); memcpy(G.pal, pal, sizeof pal); G.out = G.r.view; G.npass++;
    if (vka_frame() >= G.told + 600) { G.told = vka_frame(); VLOG("shading rate images: %llu conversions, %llu passes with the attachment so far", (unsigned long long)G.nconv, (unsigned long long)G.npass); }
    return G.out;
}
#endif
