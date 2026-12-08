// Unit tests for vka_dfeed_split and vka_ds_writes (vka_dloop.h, DM_VK_DEPTH_FEEDBACK_SPLIT; vka_draw.c "Depth sampled after the pass wrote it";
// after Peanuts Native 1f682386, MIT).
#include "../../gfx/vk_android/vka_dloop.h"

#include <assert.h>
#include <stdio.h>

int main(void) {
    // vka_dfeed_split: every combination of (sampled, written, on)
    for (int ds = 0; ds <= 1; ds++)
        for (int wr = 0; wr <= 1; wr++)
            for (int on = 0; on <= 1; on++) assert(vka_dfeed_split(ds, wr, on) == (on && ds && wr));
    // A decal: samples the depth earlier draws of its pass wrote: the pass ends before it.
    assert(vka_dfeed_split(1, 1, 1));
    // The same draw first in a pass begun with LOAD (nothing written yet, as after a split): no split, so never two in a row.
    assert(!vka_dfeed_split(1, 0, 1));
    // A draw that samples no attachment: never.
    assert(!vka_dfeed_split(0, 1, 1));
    // DM_VK_DEPTH_FEEDBACK_SPLIT=0: never.
    assert(!vka_dfeed_split(1, 1, 0));

    // vka_ds_writes(rast_discard, has_depth, dt, dw, has_stencil, st, wmask front, back): every combination
    for (int rd = 0; rd <= 1; rd++)
        for (int hd = 0; hd <= 1; hd++)
            for (int dt = 0; dt <= 1; dt++)
                for (int dw = 0; dw <= 1; dw++)
                    for (int hs = 0; hs <= 1; hs++)
                        for (int st = 0; st <= 1; st++)
                            for (int wf = 0; wf <= 1; wf++)
                                for (int wb = 0; wb <= 1; wb++) {
                                    int want = !rd && ((hd && dt && dw) || (hs && st && (wf || wb)));
                                    assert(vka_ds_writes(rd, hd, dt, dw, hs, st, wf ? 0xFFu : 0u, wb ? 0x80u : 0u) == want);
                                }
    // Depth writes without the depth test write nothing (Vulkan ignores depthWriteEnable then).
    assert(!vka_ds_writes(0, 1, 0, 1, 0, 0, 0, 0));
    // A stencil-only write (a mask on the back face alone counts).
    assert(vka_ds_writes(0, 0, 0, 0, 1, 1, 0, 1));
    // A stencil write into a pass with no stencil aspect writes nothing.
    assert(!vka_ds_writes(0, 1, 1, 0, 0, 1, 0xFF, 0xFF));
    // The rasterizer discarded: nothing written.
    assert(!vka_ds_writes(1, 1, 1, 1, 1, 1, 0xFF, 0xFF));

    printf("t_android_dloop: ok\n");
    return 0;
}
