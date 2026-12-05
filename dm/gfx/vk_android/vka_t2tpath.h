// How the replay makes a texture-to-texture copy (vka_exec.c copy_t2t), after Banana Native a4a64a03 (MIT): a plain copy, a blit, or a draw for a scaled or mirrored depth
// copy the driver cannot blit. Plain C, no Vulkan: t_android_t2tpath.c checks the rule
#pragma once
#include <stdint.h>

enum { VKA_T2T_NONE = 0, VKA_T2T_COPY = 1, VKA_T2T_BLIT = 2, VKA_T2T_DEPTH_DRAW = 3 };
// exact: a plain copy is possible (same size, no mirror, same texel blocks and samples); skind, dkind: vka_fmt.kind of the source and the destination (0 float / unorm /
// snorm, 1 uint, 2 sint, 3 depth, 4 stencil, 5 depth-stencil); compressed: either is block-compressed; ms: either is multisampled; blit_src, blit_dst: the source's VkFormat
// has VK_FORMAT_FEATURE_BLIT_SRC_BIT and the destination's VK_FORMAT_FEATURE_BLIT_DST_BIT (optimal tiling).
// A blit without both is invalid (VUID-vkCmdBlitImage-srcImage-01999, dstImage-02000), and Vulkan requires neither for depth formats: the Adreno 830's system driver has no
// BLIT_DST for D16, D32, D24S8 or D32S8 (Banana Native a4a64a03), and Mali and Xclipse drivers need not have them either. A depth destination is then drawn (a fragment
// shader writing the sampled depth); a stencil or depth-stencil one is not done (a fragment shader writes no stencil), nor is a colour one (no game seen needs it)
static inline int vka_t2t_path(int exact, int skind, int dkind, int compressed, int ms, int blit_src, int blit_dst) {
    if (exact) return VKA_T2T_COPY;
    if (skind != dkind || (skind && skind < 3) || compressed || ms) return VKA_T2T_NONE;
    if (!blit_src || !blit_dst) return dkind == 3 ? VKA_T2T_DEPTH_DRAW : VKA_T2T_NONE;
    return VKA_T2T_BLIT;
}

// One image's extent, in texels, along one axis of a copy of block-compressed texels (Banana Native dfbe300a, MIT): `extent` texels from `offset` in a level `level` texels
// long, blocks `block` texels long. Vulkan wants a whole number of blocks, or the rest of the level: a region that ends in a level's partial edge block has that block's
// texels as its extent there, and a whole block's in a level where it lies inside (Mario Kart World's terrain loading copies 1020x358 ASTC 8x8 into a 1024x1024 level:
// 1020x358 in the source, 1024x360 in the destination, the same 128x45 blocks). 0 = no legal extent
static inline uint32_t vka_t2t_block_extent(int32_t offset, uint32_t extent, uint32_t level, uint32_t block) {
    if (offset < 0 || !extent || !block || (uint32_t)offset % block || (uint32_t)offset >= level) return 0;
    uint32_t room = level - (uint32_t)offset;
    if (extent > room) return 0;
    uint32_t padding = (block - extent % block) % block;
    return padding > room - extent ? room : extent + padding;
}

// The alignment of a staging span a buffer ↔ image copy starts at: a common multiple of the texel block size (Vulkan wants the offset a multiple of it) and of 16. A
// 16-byte offset can fall inside a 12-byte RGB32 texel (Banana Native dfbe300a, MIT)
static inline uint32_t vka_t2t_scratch_align(uint32_t bpb) {
    uint32_t p = bpb & (0u - bpb);   // the largest power of two in bpb
    if (!p) return 16;
    return p < 16 ? 16 / p * bpb : bpb;
}

// A plain copy's width and height cut to both levels (sw x sh the source's, dw x dh the destination's): NVN clips CopyTextureToTexture to the subresources, and a region past
// either one given to vkCmdCopyImage or vkCmdResolveImage is undefined in Vulkan (peanuts-native d6b86c7f, MIT: BioShock Infinite's 1920x1080 rectangles into 960x540 targets
// wrote over neighbouring images on Turnip and faulted Qualcomm's driver). 0 = no texel of the region is inside both
static inline int vka_t2t_clamp(int sx, int sy, int dx, int dy, int w, int h, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, uint32_t *ow, uint32_t *oh) {
    if (sx < 0 || sy < 0 || dx < 0 || dy < 0 || w <= 0 || h <= 0) return 0;
    int64_t rw = w, rh = h;
    if (rw > (int64_t)sw - sx) rw = (int64_t)sw - sx;
    if (rw > (int64_t)dw - dx) rw = (int64_t)dw - dx;
    if (rh > (int64_t)sh - sy) rh = (int64_t)sh - sy;
    if (rh > (int64_t)dh - dy) rh = (int64_t)dh - dy;
    if (rw <= 0 || rh <= 0) return 0;
    *ow = (uint32_t)rw; *oh = (uint32_t)rh;
    return 1;
}
