// When a texture pool slot may name what the replay swapped behind an unchanged registration (vka_tex.c "Pool slots keep the image the GPU still reads"). Pure, no Vulkan:
// dm/host/tests/t_android_slotswap.c
#pragma once
#include <stdint.h>
// The table is one update-after-bind set: a write is seen at once by the submissions already on the GPU. ready: the submission that fills the new image or the new levels of
// its view (0: nothing pending), done: the newest submission the GPU finished, held: the slot names a view now, same: it was written for the texture and view the ID names now (reg_sig).
// 1: the slot keeps what it holds, and is looked at again at the next submission. A slot written for another texture is the game's own change: at once
static inline int vkss_keep(uint64_t ready, uint64_t done, int held, int same) { return ready > done && held && same; }
