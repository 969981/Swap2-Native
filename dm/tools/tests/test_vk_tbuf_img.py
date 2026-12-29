"""Buffer textures read through sampled-image bindings on the Vulkan replay (vka_tbuf.c; docs/reference/rendering.md "Buffer textures read by 1D integer fetches on the
Vulkan replay"), checked in the source: a binding the translator reads by wrapped 1D fetches (DMSH_VK_BF_FETCH1D, x & 0x3FFF, x >> 14) gets a copy of the buffer in
16384-texel rows, made outside the render pass before a draw (make_images) and before a dispatch's descriptors (vka_dispatch), bound in stage_writes in place of the image
the texture code never makes, copied again after recorded GPU writes (gw_add), and a buffer texture is never an image pending for the texture code. No device, no game
inputs."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[3]
VKA = ROOT / 'dm/gfx/vk_android'


def src(name):
    return (VKA / name).read_text(errors='replace')


def body(text, head):
    """the text of the function that starts at head, to its closing brace at column 0"""
    i = text.index(head)
    j = text.index('\n}\n', i)
    return text[i:j]


class TbufImg(unittest.TestCase):
    def setUp(self):
        self.d = src('vka_draw.c')
        self.t = src('vka_tbuf.c')
        self.x = src('vka_tex.c')

    def test_rows_match_the_translators_wrap(self):
        self.assertIn('ROW = 16384', self.t)
        abi = (ROOT / 'dm/gfx/nvn/dmsh_abi_vk.h').read_text(errors='replace')
        self.assertRegex(abi, r'#define DMSH_VK_BF_FETCH1D 4\b')
        cs = (ROOT / 'dm/gfx/tools/dmsh_xlate/Program.cs').read_text(errors='replace')
        self.assertIn('x & 0x3FFF, x >> 14', cs)   # 0x3FFF + 1 == 16384 texels a row

    def test_copy_regions(self):
        f = body(self.t, 'void vka_tbuf_img_refresh(')
        self.assertIn('rg[nr++] = (VkBufferImageCopy){off, ROW, full,', f)
        # pieces in several segments: a partial first row at its column, whole rows, a partial last row; each piece on a texel boundary
        self.assertIn('{(int32_t)c, (int32_t)r, 0}, {m, 1, 1}', f)
        self.assertIn('{0, (int32_t)r, 0}, {(uint32_t)k, 1, 1}', f)
        self.assertIn('got % t.texel', f)
        self.assertIn('vk.vkCmdCopyBufferToImage(cb, pbuf,', f)
        i, j, k = f.index('vka_barrier(cb);'), f.index('vk.vkCmdCopyBufferToImage(cb'), f.rindex('vka_barrier(cb);')
        self.assertTrue(i < j < k, 'the copy sits between two full barriers')

    def test_only_flagged_bindings(self):
        f = body(self.d, 'static VkFormat tbuf_img_fmt(')
        self.assertIn('DMSH_VK_BF_FETCH1D', f)
        self.assertIn('tbuf_class_twin(f, tx, tbuf_want(dim))', f)

    def test_copied_before_the_pass_and_the_descriptors(self):
        m = body(self.d, 'static int make_images(')
        self.assertIn('tbuf_imgs(st, dry)', m)
        disp = body(self.d, 'void vka_dispatch(vka_dstate *d, const p_dispatch *dp) {')
        a, b, c = disp.index('g_rt[5] = rt; g_rt_on = rt.b[0] ? 1u << 5 : 0;'), disp.index('tbuf_imgs(5, 0);'), disp.index('bind_sets(d, sh, &lay, VK_PIPELINE_BIND_POINT_COMPUTE')
        self.assertTrue(a < b < c)
        w = body(self.d, 'static int stage_writes(')
        self.assertLess(w.index('vka_tbuf_img_view(tid, dim, tbf)'), w.index('vka_tex_id_view_samp_rec(tid, storage ? 0 : r[i].sid, g_cb, dim'))

    def test_gpu_writes_mark_copies(self):
        g = body(self.x, 'static void gw_add(')
        self.assertLess(g.index('vka_tbuf_wrote(dst, n);'), g.index('pthread_mutex_lock(&g_tmu)'))

    def test_buffer_textures_are_not_pending_images(self):
        p = body(self.x, 'int vka_tex_id_pending(int id) {')
        self.assertIn('!= NVN_TEXTURE_TARGET_BUFFER', p)

    def test_switch_documented(self):
        env = (ROOT / 'docs/env_switches.tsv').read_text(errors='replace')
        self.assertTrue(re.search(r'^DM_VK_TBUF_IMG\t', env, re.M))


if __name__ == '__main__':
    unittest.main()
