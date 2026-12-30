// S2NSR, agl's NDSR slot on the Hexagon NPU (vka_npu.c, DM_VK_NDSR=s2nsr or npu): Qualcomm's QNN runtime (HTP backend), in the NPU helper's process (S2nsrService,
// android/s2nsr), runs a network at the input's size that gives a correction to the GPU's upscale; the GPU adds the newest correction the NPU has finished (or, with
// DM_VK_NDSR_NPU_WAIT=1, waits for this frame's own inside the command buffer: a host-set event)
#pragma once
#include "vka.h"
#include "vka_tsr_cam.h"

// The frame's camera for the residual's reprojection (vka_ndsr.c, the scene camera block and depth the temporal path finds): have 0 = none (the residual is used where
// it was made). vp: this frame's view-projection; depth: a sampled view of the scene's D32F depth, the input's size; zero_one, yup: the depth mode and NDC y as
// fsr/ndsr_tsr.comp takes them
typedef struct { int have; vka_m4 vp; VkImageView depth; int zero_one, yup; } vka_npu_cam;
// NVN2's DLSS slot (vka_dlss.c, DM_VK_DLSS=5): the input is the stand-in's tonemapped colour, drawn with a jitter of jit input texels; motion: the game's motion vectors
// (previous minus current, mvs: their factor to UV) in the camera's place; peak: DM_VK_DLSS_PEAK. out: where the result is (tonemapped, a work image of ow x oh): the
// caller undoes the tonemap and writes the output
typedef struct { float jit[2]; VkImageView motion; float mvs[2]; int peak; VkImageView out; } vka_npu_dlss;

// Records, at the NDSR dispatch in cb, the GPU passes around the NPU: the input view in_view (iw x ih; enc 1: it holds sqrt(colour), VKA_NDSR_ENC_*) packed for the NPU,
// then EASU plus the NPU's result (the newest finished, or this frame's after a wait) into level olv of oi (ow x oh). 1 = the output is written (the caller runs the no-op in the dispatch); 0 = not, with
// the reason in why (the network not built yet, a build that failed, every slot still in flight, a size other than the network's): the caller runs FSR 1 EASU
// dlss (else NULL): the DLSS slot's call: oi is not used and may be NULL. A game that has agl's NDSR slot keeps the network for it: 0 for the DLSS slot there
// cam (may be NULL): this frame's camera; with it, the newest finished residual (made from an earlier frame) is reprojected into this frame through the depth
int vka_npu_run(VkCommandBuffer cb, VkImageView in_view, uint32_t iw, uint32_t ih, int enc, vka_img *oi, uint32_t olv, int ow, int oh, const vka_npu_cam *cam, vka_npu_dlss *dlss, char *why, size_t whyn);
