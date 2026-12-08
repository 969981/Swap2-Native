// Depth written in a render pass, then sampled in it (vka_draw.c "Depth sampled after the pass wrote it"; Peanuts Native 1f682386, MIT). Header only, no Vulkan
// headers: dm/host/tests/t_android_dloop.c tests it.
#ifndef VKA_DLOOP_H
#define VKA_DLOOP_H

#include <stdint.h>

// The draw writes the pass's depth or stencil attachment: depth writes need the depth test on (Vulkan ignores depthWriteEnable without it), stencil writes the stencil
// test and a nonzero write mask on either face (the ops are not looked at: a mask with KEEP everywhere counts, which only costs a split). A draw with the rasterizer
// discarded writes neither. has_depth / has_stencil: the pass has that aspect (R.df / R.sf)
static inline int vka_ds_writes(int rast_discard, int has_depth, int dt, int dw, int has_stencil, int st, uint32_t wmask_front, uint32_t wmask_back) {
    if (rast_discard) return 0;
    return (has_depth && dt && dw) || (has_stencil && st && (wmask_front || wmask_back));
}

// A draw that samples the open pass's depth / stencil attachment (ds) after the pass wrote it (dwrote: a draw that wrote depth or stencil, a depth or stencil clear in
// the pass or as its load op) reads what Vulkan leaves undefined: on a tiler the earlier writes are still in tile memory or in the depth cache, and the texture read
// sees the image as it was before them, tile by tile. 1 = end the pass before the draw (vka_rp_end: its barrier makes the depth writes visible to the sampling draw,
// and the next pass loads them). on: DM_VK_DEPTH_FEEDBACK_SPLIT (default 1). The replay has no attachment feedback loop announcement (Peanuts' VKA_DREAD_KEEP case),
// so draws that each sample and write depth split too: each after the first of its pass begins a new one
static inline int vka_dfeed_split(int ds, int dwrote, int on) {
    return on && ds && dwrote;
}

#endif
