// The pixels nvnCommandBufferDrawTexture draws (vka_drawtex.h), free of Vulkan so the unit test (dm/host/tests/t_android_drawtex.c) runs the same code: those whose centre lies in
// the destination rectangle (its corners in either order), inside the scissor (sw or sh 0: none set) and the target's level, as nvn_mtl.m draw_tex picks them
#ifndef VKA_DRAWTEXRECT_H
#define VKA_DRAWTEXRECT_H
#include <math.h>
#include <stdint.h>
typedef struct { int32_t x, y; uint32_t w, h; } vkdt_rect;
static inline int vkdt_pixels(float x0, float y0, float x1, float y1, const vkdt_rect *sc, uint32_t tw, uint32_t th, vkdt_rect *o) {   // 0 = none
    double ax = fmin(x0, x1), bx = fmax(x0, x1), ay = fmin(y0, y1), by = fmax(y0, y1);
    if (!isfinite(ax) || !isfinite(bx) || !isfinite(ay) || !isfinite(by)) return 0;
    if (sc) { ax = fmax(ax, sc->x); ay = fmax(ay, sc->y); bx = fmin(bx, (double)sc->x + sc->w); by = fmin(by, (double)sc->y + sc->h); }
    ax = fmax(ax, 0); ay = fmax(ay, 0); bx = fmin(bx, tw); by = fmin(by, th);
    double l = ceil(ax - 0.5), t = ceil(ay - 0.5), r = ceil(bx - 0.5), b = ceil(by - 0.5);
    if (r <= l || b <= t) return 0;
    *o = (vkdt_rect){(int32_t)l, (int32_t)t, (uint32_t)(r - l), (uint32_t)(b - t)};
    return 1;
}
#endif
