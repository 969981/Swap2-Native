// nvnCommandBufferDrawTexture on the Vulkan replay, included by vka_exec.c: the source region of a texture (texels, through the handle's sampler) drawn into the destination
// region of each bound colour target (pixels in the targets' own rows), with the scissor and the channel mask. What nvn_mtl.m draw_tex does on Metal (Streets of Rage 4 draws its
// movie frames into its scene target this way: without it the screen stayed black there); this replay skipped the command with a red line before. A render pass of its own per
// target, after the pass in progress, as for a texture copy. Float and unorm textures and targets; blending is not applied (a red line when it is on).
// Not in an occlusion query's count (vka_exec.c OP_DRAW_TEX). DM_VK_DRAW_TEX=0 (live) skips it as before
#pragma once
#include "vka.h"
#include "vka_drawtex_spv.h"
#include "vka_drawtexrect.h"
#include <stdatomic.h>

static struct { VkFormat f; uint32_t samples, mask; VkPipeline p; } g_dtx[16]; static int g_ndtx, g_dtx_broken;
static VkPipelineLayout g_dtx_lay; static VkDescriptorSetLayout g_dtx_dsl; static VkShaderModule g_dtx_vs, g_dtx_fs;
static VkPipeline vka_dtx_pipeline(VkFormat f, uint32_t samples, uint32_t mask) {
    for (int i = 0; i < g_ndtx; i++) if (g_dtx[i].f == f && g_dtx[i].samples == samples && g_dtx[i].mask == mask) return g_dtx[i].p;
    if (g_ndtx == 16 || g_dtx_broken || !V.push_desc) return VK_NULL_HANDLE;
    VkResult r = 0;
    if (!g_dtx_lay) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo dl = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 6 * sizeof(float)};
        VkShaderModuleCreateInfo mv = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_drawtex_vert, .pCode = vka_drawtex_vert};
        VkShaderModuleCreateInfo mf = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vka_drawtex_frag, .pCode = vka_drawtex_frag};
        if (!(r = vk.vkCreateDescriptorSetLayout(V.dev, &dl, NULL, &g_dtx_dsl))) {
            VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_dtx_dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
            r = vk.vkCreatePipelineLayout(V.dev, &li, NULL, &g_dtx_lay);
        }
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mv, NULL, &g_dtx_vs);
        if (!r) r = vk.vkCreateShaderModule(V.dev, &mf, NULL, &g_dtx_fs);
        if (r) { VRED("DrawTexture: layout / shaders %d", r); g_dtx_broken = 1; return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = g_dtx_vs, .pName = "main"},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = g_dtx_fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = (VkSampleCountFlagBits)samples};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = mask};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &f};
    VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &rci, .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb, .pDynamicState = &ds, .layout = g_dtx_lay};
    VkPipeline p = VK_NULL_HANDLE;
    if ((r = vk.vkCreateGraphicsPipelines(V.dev, VK_NULL_HANDLE, 1, &gi, NULL, &p))) { VRED_ONCE("DrawTexture: pipeline for target format %d, %u samples: %d", f, samples, r); return VK_NULL_HANDLE; }
    g_dtx[g_ndtx].f = f; g_dtx[g_ndtx].samples = samples; g_dtx[g_ndtx].mask = mask; g_dtx[g_ndtx++].p = p;
    return p;
}
// One target: view (of format f) level size tw x th, the pixels rc, the texture's view and sampler, the regions. 1 = drawn
static int vka_dtx_draw(VkCommandBuffer cb, VkImageView view, VkFormat f, uint32_t samples, uint32_t mask, uint32_t tw, uint32_t th, const vkdt_rect *rc, VkImageView src, VkImageLayout sl, VkSampler smp,
                        const NVNdrawTextureRegion *d, const NVNdrawTextureRegion *s) {
    VkPipeline p = vka_dtx_pipeline(f, samples, mask);
    if (!p) { VRED_ONCE("DrawTexture (target format %d): no pipeline (push descriptors: %d): not drawn", f, V.push_desc); return 0; }
    float pc[6] = {d->x0, d->y0, (s->x1 - s->x0) / (d->x1 - d->x0), (s->y1 - s->y0) / (d->y1 - d->y0), s->x0, s->y0};
    VkViewport v = {0, 0, (float)tw, (float)th, 0, 1}; VkRect2D r = {{rc->x, rc->y}, {rc->w, rc->h}};
    VkRenderingAttachmentInfo a = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = r, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &a};
    VkDescriptorImageInfo ii = {smp, src, sl};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = 0, .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &ii};
    vk.vkCmdBeginRendering(cb, &ri);
    vk.vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vk.vkCmdPushDescriptorSetKHR(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_dtx_lay, 0, 1, &wr);
    vk.vkCmdPushConstants(cb, g_dtx_lay, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, pc);
    vk.vkCmdSetViewport(cb, 0, 1, &v); vk.vkCmdSetScissor(cb, 0, 1, &r);
    vk.vkCmdDraw(cb, 3, 1, 0, 0);
    vk.vkCmdEndRendering(cb);
    vka_dyn_invalidate();   // its pipeline replaced the draws' state
    return 1;
}
