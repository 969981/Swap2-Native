"""The block-compressed render-target shadow table of dm/gfx/vk_android/vka_draw.c (bcrt_shadow), compiled from the source without a Vulkan device: it grows past
16 shapes up to BCSH_MAX, finds a shape again after it grew, and keeps each shadow's tex_t at its address. From peanuts-native a0c9ee8d (MIT), adapted to our table of
entries. Needs a C compiler (cc), else skipped."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
SOURCE = REPO / 'dm/gfx/vk_android/vka_draw.c'
PRELUDE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NVN_TEXTURE_TARGET_2D 1
#define NVN_TEXTURE_TARGET_2D_ARRAY 3
#define VLOG(...) ((void)0)
static int g_red;
static char g_red_line[256];
#define VRED_ONCE(...) do { g_red++; snprintf(g_red_line, sizeof g_red_line, __VA_ARGS__); } while (0)
typedef struct { int target; uint32_t format, width, height, depth, levels; } tex_desc;
typedef struct { uint64_t size; } tex_layout;
typedef struct { uint64_t serial; tex_desc d; tex_layout L; } tex_t;
typedef struct { uint64_t serial; const tex_t *t; } vka_img;
typedef struct { int bw, bh; } vka_fmt;
typedef void *VkCommandBuffer;
static VkCommandBuffer g_cb;
static uint64_t g_serial;
static vka_img g_imgs[1024];
static void nvn_tex_layout(const tex_desc *d, tex_layout *L) { L->size = (uint64_t)d->width * d->height * d->depth; }
static uint64_t nvn_new_serial(void) { return ++g_serial; }
static vka_img *vka_tex_get(const tex_t *t, VkCommandBuffer cb) {
    (void)cb; assert(t->serial && t->serial < 1024 && t->d.levels == 1);
    vka_img *im = &g_imgs[t->serial];
    assert(!im->t || im->t == t);   // (the same tex_t each time: its address kept while the table grows)
    im->serial = t->serial; im->t = t; return im;
}
'''
MAIN = r'''
int main(void) {
    // Sixteen shapes fit the old table; the seventeenth must still get a shadow.
    for (uint32_t i = 0; i < 17; i++) {
        vka_img *im = bcrt_shadow(0x2c, 16 + i, 16, 1);
        assert(im && im->serial == i + 1);
    }
    assert(g_red == 0);
    // A shape seen before is found again after the table has grown, not made twice.
    assert(bcrt_shadow(0x2c, 16, 16, 1)->serial == 1 && bcrt_shadow(0x2c, 32, 16, 1)->serial == 17 && g_serial == 17);
    // Layers pick the array target.
    vka_img *arr = bcrt_shadow(0x2c, 16, 16, 4);
    assert(arr && g_bcsh[g_nbcsh - 1]->t.d.target == NVN_TEXTURE_TARGET_2D_ARRAY && g_bcsh[0]->t.d.target == NVN_TEXTURE_TARGET_2D);
    // The table grows to its cap and no further.
    for (uint32_t i = 0; g_nbcsh < BCSH_MAX; i++) assert(bcrt_shadow(0x2d, 8, 8 + i, 1));
    assert(g_red == 0 && g_bcsh_cap == BCSH_MAX);
    assert(bcrt_shadow(0x2d, 4096, 4096, 1) == NULL && g_nbcsh == BCSH_MAX && g_bcsh_cap == BCSH_MAX);
    char want[128]; snprintf(want, sizeof want, "more than %d shadow shapes", BCSH_MAX);
    assert(g_red == 1 && strstr(g_red_line, want));
    // Shapes already in the table still resolve once it is full, through the same tex_t.
    assert(bcrt_shadow(0x2c, 16, 16, 1)->serial == 1 && bcrt_shadow(0x2c, 20, 16, 1)->serial == 5);
    printf("%d\n", BCSH_MAX);
    for (int i = 0; i < g_nbcsh; i++) free(g_bcsh[i]);
    free(g_bcsh);
    return 0;
}
'''


class BcRenderTargetShadows(unittest.TestCase):
    def test_table_grows_past_sixteen_up_to_its_cap(self):
        cc = shutil.which('cc')
        if not cc:
            self.skipTest('needs a C compiler')
        source = SOURCE.read_text(encoding='utf-8')
        # Compile the actual shadow table and its lookup, not a test copy.
        start = source.index('\n', source.index('static int bc_fmt(const vka_fmt *f)')) + 1
        functions = source[start:source.index('static VkImageCopy bcrt_region(')]
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / 'shadow.c').write_text(PRELUDE + functions + MAIN, encoding='utf-8')
            build = subprocess.run([cc, '-std=c11', '-O1', '-Wall', '-Werror', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                    str(path / 'shadow.c'), '-o', str(path / 'shadow')],
                                   capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(path / 'shadow')], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertEqual(run.stdout.strip(), '256')


if __name__ == '__main__':
    unittest.main()
