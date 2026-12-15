# The profile key text_patch (dm/games/game.py; loader.c text_patch_apply writes the rows DM_TEXT_PATCH names): Donkey Kong Bananza's rows in the compiled-in header and in
# the runtime profile the one host reads at start (dm/host/rt/game_rt.c's TEXT_PATCH rows), a branch target turned into its word, no rows for a profile without the key,
# and the rows game.py refuses
from pathlib import Path
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/games'))
import game  # noqa: E402

DK = '040074A01BF12000'
BUILD = 'e25c90c1c136638885659fd55bf8a03b'
ID = '0100000000F0F000'
TSV = ('title_id\t' + ID + '\nname\tTest\nprogram_id\t' + ID + '\nmodules\tmain sdk\nromfs_marker\tromfs.img\n'
       'mem_reserve\t0x100000\nmem_alias\t0x100000\nmem_stack\t0x100000\napp_pool\t0x100000\n')


def synthetic(rows):
    d = Path(tempfile.mkdtemp()) / ID; d.mkdir()
    (d / 'game.tsv').write_text(TSV + rows, encoding='utf-8')
    return game.Game(d)


class TextPatch(unittest.TestCase):
    def test_dk_header_and_runtime(self):
        g = game.load(DK)
        h = game.header(g)
        self.assertIn('#define DM_GAME_NTEXT_PATCH 4', h)
        self.assertIn('{"terrain_lod", "main", "' + BUILD + '", 0x1731d8, 0x39038a7f, 0xd503201f}', h)
        rows = [r.split('\t') for r in game.runtime(g).splitlines() if r.startswith('TEXT_PATCH\t')]
        self.assertEqual(len(rows), 4)
        self.assertEqual(rows[3], ['TEXT_PATCH', 'shadow_off', 'main', BUILD, str(0x892bc), str(0x5400014b), str(0x1400000a)])   # b.lt +0x28 made b +0x28
        self.assertNotIn('NTEXT_PATCH', game.runtime(g), 'the derived count is not written')

    def test_branch_backwards(self):
        g = synthetic(f'text_patch\tx\tsdk\t{BUILD}\t0x100\t0xd503201f\tb:0xf0\n')
        self.assertIn('0x100, 0xd503201f, 0x17fffffc}', game.header(g))

    def test_without_the_key(self):
        g = synthetic('')
        self.assertIn('#define DM_GAME_NTEXT_PATCH 0', game.header(g))
        self.assertNotIn('TEXT_PATCH', game.runtime(g))

    def test_refused(self):
        for row in (f'x\tother\t{BUILD}\t0x100\t0xd503201f\t0xd503201f',      # not one of the profile's modules
                    f'X\tmain\t{BUILD}\t0x100\t0xd503201f\t0xd503201f',        # name: lowercase letters, digits, _
                    f'x\tmain\t{BUILD}\t0x102\t0xd503201f\t0xd503201f',        # not a word's offset
                    f'x\tmain\t{BUILD}\t0x100\t0xd50320\t0xd503201f',          # the word must be 8 hex digits
                    f'x\tmain\t{BUILD}\t0x100\t0xd503201f\tb:0x10000000',      # a branch out of reach
                    f'x\tmain\t{BUILD[:-1]}\t0x100\t0xd503201f\t0xd503201f'):  # a build ID is 32 hex digits
            with self.subTest(row=row), self.assertRaises(SystemExit):
                game.header(synthetic('text_patch\t' + row + '\n'))


if __name__ == '__main__':
    unittest.main()
