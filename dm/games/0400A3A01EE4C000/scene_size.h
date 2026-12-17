// Pokopia 3.0.0, main. Port of Ounce2NX games/pokopia/patches/30-render-size.ini
// (traumzip, MIT, 472bae88). Offsets checked against build 24b7f279.
/*
MIT License

Copyright (c) 2026 Ounce2NX contributors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
#define KTGL_SCENE_TITLE "0400A3A01EE4C000"
#define KTGL_SCENE_BUILD "24b7f2793553d9d274609fdd0db4b90f"
#define KTGL_SCENE_TABLE 0x2992390
enum { KTGL_NATIVE_W = 1920, KTGL_STEP_W = 32, KTGL_STEP_H = 18, KTGL_FIRST_FULL_LEVEL = 30, KTGL_SCENE_LEVELS = 34 };

enum ktgl_scene_value { SCENE_W, SCENE_H, SCENE_WF, SCENE_HF, SCENE_FIXED, SCENE_OFFSCREEN, SCENE_TONEMAP };

static const struct {
    uint32_t offset, expected, replacement;
    enum ktgl_scene_value value;
} ktgl_scene_sites[] = {
    {0x126fa90, 0x5280f000, 0x52800000, SCENE_W},  // resolution getters' fallback
    {0x126fad0, 0x52808700, 0x52800000, SCENE_H},
    {0x0e4f9c8, 0xb9417756, 0, SCENE_OFFSCREEN},
    {0x0e4f9cc, 0xb9417b57, 0xb9417b57, SCENE_FIXED}, // displaced height load
    {0x123804c, 0x5280f001, 0x52800001, SCENE_W},  // light buffers
    {0x1238050, 0x52808702, 0x52800002, SCENE_H},
    {0x1238084, 0x5280f001, 0x52800001, SCENE_W},
    {0x1238088, 0x52808702, 0x52800002, SCENE_H},
    {0x1238138, 0x5280f001, 0x52800001, SCENE_W},  // menu snapshots
    {0x123813c, 0x52808702, 0x52800002, SCENE_H},
    {0x1238194, 0x5280f001, 0x52800001, SCENE_W},
    {0x1238198, 0x52808702, 0x52800002, SCENE_H},
    {0x1284f24, 0x52a89e08, 0x52a00008, SCENE_WF}, // viewport scale constants
    {0x1284f2c, 0x52a890e9, 0x52a00009, SCENE_HF},
    {0x1231cc0, 0x52a89e08, 0x52a00008, SCENE_WF},
    {0x1231ca8, 0x52a890ea, 0x52a0000a, SCENE_HF},
    {0x1231ea0, 0x52a89e08, 0x52a00008, SCENE_WF},
    {0x1231e90, 0x52a890e9, 0x52a00009, SCENE_HF},
    {0x1254c4c, 0x97ba5dc5, 0x52800000, SCENE_W},  // overlay rectangle
    {0x1254c58, 0x97ba5dca, 0x52800000, SCENE_H},
    {0x2736370, 0x7d4082e4, 0, SCENE_TONEMAP},
    {0x273637c, 0x7e21d884, 0xd503201f, SCENE_FIXED},
    {0x2736384, 0x7d4086e4, 0x1e2040e4, SCENE_FIXED},
    {0x2736388, 0x7e21d884, 0xd503201f, SCENE_FIXED},
};

// Adjust the off-screen setup only when both source dimensions are the native scene size.
// Deferred light buffers should shrink, while the 720x720 Pokedex preview stays square.
#define KTGL_OFFSCREEN_RETURN 0xe4f9d0
static const uint32_t ktgl_offscreen_code[] = {
    0xb9417756, // ldr w22, [x26,#0x174]
    0xb9417b57, // ldr w23, [x26,#0x178]
    0x711e02df, // cmp w22, #1920
    0x540000a1, // b.ne return
    0x7110e2ff, // cmp w23, #1080
    0x54000061, // b.ne return
    0x52800016, // movz w22, width
    0x52800017, // movz w23, height
    0,          // b back to the game
};

// The tone-map copy treats resized scene dimensions as the native dimensions for its UV ratio.
// s1/s2 are the target dimensions, s4/s7 are the source dimensions.
#define KTGL_TONEMAP_RETURN 0x2736374
static const uint32_t ktgl_tonemap_code[] = {
    0x52a0000a, 0x1e270145, // movz w10, width bits, lsl #16; fmov s5, w10
    0x52a89e0a, 0x1e270146, // movz w10, #1920.0 bits, lsl #16; fmov s6, w10
    0x1e252020, 0x1e210cc1, // fcmp s1, s5; fcsel s1, s6, s1, eq
    0x7d4082e4, 0x7e21d884, // ldr h4, [x23,#0x40]; ucvtf s4, s4
    0x1e252080, 0x1e240cc4, // fcmp s4, s5; fcsel s4, s6, s4, eq
    0x52a0000a, 0x1e270145, // movz w10, height bits, lsl #16; fmov s5, w10
    0x52a890ea, 0x1e270146, // movz w10, #1080.0 bits, lsl #16; fmov s6, w10
    0x1e252040, 0x1e220cc2, // fcmp s2, s5; fcsel s2, s6, s2, eq
    0x7d4086e7, 0x7e21d8e7, // ldr h7, [x23,#0x42]; ucvtf s7, s7
    0x1e2520e0, 0x1e270cc7, // fcmp s7, s5; fcsel s7, s6, s7, eq
    0,                      // b back to the game
};
