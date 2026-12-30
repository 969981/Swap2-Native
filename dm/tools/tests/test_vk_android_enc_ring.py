"""The command encoder's ring (dm/gfx/vk_android/vka_enc.c) has room past its end that no record uses: Qualcomm's driver reads past the end of a call's arrays,
and a record that ended at the ring's last bytes had it read the allocator's guard page (SIGSEGV in vulkan.adreno.so on the vk-enc thread;
docs/reference/rendering.md, "Qualcomm's driver reads past the command encoder's ring (Android)"). From peanuts-native 53e815fe (MIT)."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
ENC = REPO / 'dm/gfx/vk_android/vka_enc.c'


class EncoderRing(unittest.TestCase):
    def setUp(self):
        self.src = ENC.read_text(encoding='utf-8')

    def body(self, head):
        i = self.src.index(head)
        return self.src[i:self.src.index('\n}\n', i)]

    def test_room_size(self):
        m = re.search(r'enum \{ RING_ROOM = (\d+) \};', self.src)
        self.assertIsNotNone(m, 'RING_ROOM is defined')
        self.assertGreaterEqual(int(m.group(1)), 64, 'room for a driver read of several 16-byte pieces past the last array')

    def test_allocation_has_the_room_zeroed(self):
        up = self.body('static int up(void) {')
        self.assertIn('malloc(RING + RING_ROOM)', up)
        self.assertNotIn('malloc(RING)', up)
        self.assertIn('memset(g_ring + RING, 0, RING_ROOM)', up)

    def test_records_stay_inside_the_ring(self):
        # rec_alloc wraps at RING, not at RING + RING_ROOM: the room is never handed to a record
        alloc = self.body('static void *rec_alloc(uint32_t id, size_t n) {')
        self.assertIn('if (pos + n > RING) {', alloc)
        self.assertNotIn('RING_ROOM', alloc)
        self.assertIn('g_ring + t % RING', self.src, 'the encoder thread reads records modulo RING')


class CacheLines(unittest.TestCase):
    """The replay thread's and the encoder thread's variables keep cache lines of their own (docs/reference/rendering.md, "The command encoder's two threads share
    cache lines"): a store to g_head's line at every call ends the waiting encoder's WFE, whatever DM_VK_ENC_BATCH says."""
    def setUp(self):
        self.src = ENC.read_text(encoding='utf-8')

    def test_groups_are_aligned(self):
        self.assertIn('#define ENC_LINE 128', self.src)
        self.assertIn('#define ENC_GROUP static __attribute__((used))', self.src, 'LLVM splits a static struct whose address is not taken')
        for end in ('g_prod = {', 'g_head_;', 'g_tail_;', 'g_slp;', 'g_cons = {', 'g_shr;'):
            i = self.src.index('} ' + end)
            group = self.src[self.src.rindex('ENC_GROUP struct {', 0, i):i]
            self.assertEqual(group.count('_Alignas(ENC_LINE)'), 1, end)
            self.assertNotIn(',', re.search(r'_Alignas\(ENC_LINE\) ([^;]*);', group).group(1), f'{end}: _Alignas would align each name of the declaration')

    def test_no_other_shared_variables(self):
        # a counter added outside the groups may land on any of their neighbours' lines again
        top = re.findall(r'^static (?!inline|void|int |long|const|struct)[^(=]*?\b(g_\w+)', self.src, re.M)
        self.assertEqual(set(top), {'g_ring'})

    def test_tail_is_published_before_the_encoder_idles(self):
        loop = self.src[self.src.index('static void *enc_main(void *arg) {'):]
        self.assertIn('if (t != h && t - pt < TAIL_BATCH && !atomic_load_explicit(&g_slp.pwait, memory_order_relaxed)) continue;', loop)


if __name__ == '__main__':
    unittest.main()
