// S2NFG (Swap2 Neural Frame Generation, vka_s2nfg.c): frame generation from the game's own depth and camera, a residual network on the NPU (S2NSR's helper)
#pragma once
#include "vka.h"
#include "vka_npu.h"

int vka_s2nfg_on(void);                      // DM_S2NFG (live): frame generation's generator is S2NFG (vka_framegen.c), not LSFG
int vka_s2nfg_status(char *buf, int n);      // 0 not started, 1 building, 2 ready, -1 failed (buf: why)
// Replay thread, at agl's NDSR dispatch (vka_ndsr.c): this frame's scene depth (cam->depth, dw x dh) and camera into a record
void vka_s2nfg_capture(VkCommandBuffer cb, const vka_npu_cam *cam, uint32_t dw, uint32_t dh);
uint64_t vka_s2nfg_stamp(void);              // replay thread, at the present's fill: the newest record (the frame being presented)
// Present thread, in frame generation's command buffer cb: the window texture im's crop copied in, and with want, the alignment of the generated frame recorded.
// 1 = a generated frame (*gen, the output image) once vka_s2nfg_finish has run; *after: show it after the game frame (extrapolation), else before it
int vka_s2nfg_record(VkCommandBuffer cb, vka_img *im, int cx, int cy, int cw, int ch, uint64_t stamp, int want, vka_img **gen, int *after);
void vka_s2nfg_submitted(VkFence fence, int ok);   // cb's submission (its fence), or that it failed
int vka_s2nfg_pending(void);                 // a generated frame waits for vka_s2nfg_finish
int vka_s2nfg_finish(void);                  // the network on the NPU and the composition submitted: 1 = the output can be presented
