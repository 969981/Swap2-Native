// agl's NDSR upscaler network replaced by FSR 1 EASU on the Vulkan replay (vka_ndsr.c, DM_VK_NDSR=fsr). docs/reference/rendering.md "agl's NDSR upscaler network
// replaced by FSR 1 EASU on the Vulkan replay". The match rule and the module's binding patch are plain C (VKA_NDSR_PURE: the PC test builds them without the host)
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../nvn/dmsh_abi.h"
#include "../nvn/dmsh_abi_vk.h"

// 1 when entry e (its e->bind_count records at b) has agl's NDSR network interface: a compute entry with the HMMA helper, exactly one combined 2D float sampler
// (its input), one 2D float storage image it writes (its output), one read-only storage buffer (its weights), the push bank (DMSH_PUSH_BANK) among its driver
// segments, and nothing else but the support buffer and driver segments. The bindings of input, output and push bank go to *tex_b, *img_b, *bank_b
int vka_ndsr_match(const dmsh_vk_entry *e, const dmsh_vk_bind *b, uint16_t *tex_b, uint16_t *img_b, uint16_t *bank_b);
// The replacement's SPIR-V (vka_ndsr_spv.h; packed: the variant whose output is an R32_UINT storage image it stores each texel's 32-bit word into) with its placeholder
// bindings 100 (input), 101 (output), 102 (push bank) set to these: malloc'ed, *n words; NULL when the module lacks one of the placeholders
uint32_t *vka_ndsr_words(int packed, uint16_t tex_b, uint16_t img_b, uint16_t bank_b, size_t *n);
// The module's specialization constants (constant_id 0, 1, 2, 3)
enum { VKA_NDSR_ENC_LINEAR = 0, VKA_NDSR_ENC_SQRT = 1 };
enum { VKA_NDSR_MAP_FULL = 0, VKA_NDSR_MAP_PUSH = 1 };
enum { VKA_NDSR_KERNEL_EASU = 0, VKA_NDSR_KERNEL_BILINEAR = 1, VKA_NDSR_KERNEL_NEAREST = 2, VKA_NDSR_KERNEL_EASU_FULL = 3 };   // EASU: the lighter one; EASU_FULL: AMD's
enum { VKA_NDSR_KERNEL_NOOP = 4 };   // the temporal path (DM_VK_NDSR=gsr2) wrote the output: the network's dispatch runs fsr/ndsr_noop.comp
enum { VKA_NDSR_PACK_NONE = 0, VKA_NDSR_PACK_B10G11R11 = 1, VKA_NDSR_PACK_RGBA8 = 2 };   // PACK (the packed variant only): the output's format
// The packed store for an output of VkFormat vkformat (VKA_NDSR_PACK_*): B10G11R11_UFLOAT_PACK32 (122) and R8G8B8A8_UNORM (37); NONE for any other
int vka_ndsr_pack_of(int vkformat);

#ifndef VKA_NDSR_PURE
#include "vka.h"
// The pipeline that runs in place of compute shader cs's own at this dispatch, or VK_NULL_HANDLE: the network as before (DM_VK_NDSR unset, empty or net; cs not an
// NDSR network; its images retyped (rt); input or output unbound in walk r[0..n); an output format with no storage support and no packed store; the pipeline not made).
// It takes the network's layout, so bind_sets writes the same descriptors. When the output's format has no storage support (B10G11R11_UFLOAT on Adreno), the packed
// variant runs and the output binding is entered in rt as an unsigned integer image (img_retype_of's form: binding << 16 | R32ui << 8 | 1), so vka_dispatch's g_rt[5]
// has stage_writes bind it through an R32_UINT view (vka_tex.c id_view: the pair learned, the image remade with storage use through it). rt is left as it was when the
// result is VK_NULL_HANDLE. cb: the replay's command buffer (the bound textures' images and sizes)
VkPipeline vka_ndsr_pipeline(const vka_dstate *d, vka_shader *cs, const vka_layout *lay, const vka_res *r, int n, vka_imgrt *rt, VkCommandBuffer cb);
// 1 when cs is agl's NDSR network (vka_ndsr_match) and DM_VK_NDSR, as it is now, replaces it (fsr, bilinear, nearest, gsr2, npu): its dispatches then bind this file's
// pipeline, so the prewarm need not make the network's own (vka_pso.c)
int vka_ndsr_replaced(vka_shader *cs);
void vka_ndsr_after(VkCommandBuffer cb);   // vka_dispatch, after a dispatch is recorded: DM_VK_NDSR_DUMP's copy of the network's output
// The render targets the replay sets (vka_exec.c OP_SET_RT, before the pass opens): the temporal path (DM_VK_NDSR=gsr2) and DM_VK_NDSR_CAM_LOG take the scene's depth from
// the last D32F depth target of the network input's size this frame. Records only while one of them is on (a test and a return otherwise)
void vka_ndsr_note_rt(const p_set_rt *rt);
// The temporal path's camera jitter (DM_VK_NDSR_JITTER, with DM_VK_NDSR=gsr2): 1 when a pass whose depth attachment is a D32F level of w x h draws the scene this frame
// (the size of the network's input), *j its viewport offset in pixels (vka_draw.c rp_begin); 0 = no jitter for that pass
int vka_ndsr_jitter(uint32_t w, uint32_t h, float j[2]);
// DM_VK_NDSR_CAM_SCAN (diagnostic): 1 when a pass whose depth is a D32F level of w x h is a scene pass to scan (the network input's size, frames left to scan);
// vka_ndsr_scan_draw at its first depth-testing draw logs the views and projections in the uniform buffers bound then
int vka_ndsr_scan_pass(uint32_t w, uint32_t h);
void vka_ndsr_scan_draw(const vka_dstate *d);
#endif
