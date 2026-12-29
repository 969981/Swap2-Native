# The profile key text_patch (dm/games/game.py; loader.c text_patch_apply writes the rows DM_TEXT_PATCH names): Donkey Kong Bananza's rows in the compiled-in header and in
# the runtime profile the one host reads at start (dm/host/rt/game_rt.c's TEXT_PATCH rows), a branch target turned into its word, no rows for a profile without the key,
# and the rows game.py refuses
from pathlib import Path
import re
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
        self.assertIn('{"terrain_lod", "main", "' + BUILD + '", 0x1731d8, 0x39038a7f, 0xd503201f}', h)
        rows = [r.split('\t') for r in game.runtime(g).splitlines() if r.startswith('TEXT_PATCH\t')]
        self.assertEqual(len(rows), int(re.search(r'#define DM_GAME_NTEXT_PATCH (\d+)', h)[1]))
        self.assertEqual(rows[3], ['TEXT_PATCH', 'shadow_off', 'main', BUILD, str(0x892bc), str(0x5400014b), str(0x1400000a)])   # b.lt +0x28 made b +0x28
        self.assertNotIn('NTEXT_PATCH', game.runtime(g), 'the derived count is not written')

    def test_branch_backwards(self):
        g = synthetic(f'text_patch\tx\tsdk\t{BUILD}\t0x100\t0xd503201f\tb:0xf0\n')
        self.assertIn('0x100, 0xd503201f, 0x17fffffc}', game.header(g))

    def test_dk_cave(self):
        # Ounce2NX's shadow map hook: main+0x81918 to cave+0x600 (0x4000 bytes before the base), and the cave's branch back to main+0x8191c
        h = game.header(game.load(DK))
        self.assertIn('{"shadow_half", "main", "' + BUILD + '", 0x81918, 0x1e220801, 0x17fdeb3a}', h)
        self.assertIn('{"shadow_half", "cave", "' + BUILD + '", 0x614, 0x00000000, 0x140214c2}', h)
        self.assertIn('{"unit_heap_lazy", "main", "' + BUILD + '", 0x13e934, 0xf94002c8, 0x97faf7ad}', h)   # bl to cave+0x7e8

    def test_list_and_cave(self):
        g = synthetic(f'text_patch\tx\tmain\t{BUILD}\tcave+0x10\t0x00000000\t0xd503201f,b:0x100,bl:cave+0x0\n'
                      f'text_patch\tx\tmain\t{BUILD}\t0x100\t0xd503201f\tbl:cave+0x10\n')
        h = game.header(g)
        self.assertIn('#define DM_GAME_NTEXT_PATCH 4', h)
        self.assertIn('{"x", "cave", "' + BUILD + '", 0x10, 0x00000000, 0xd503201f}', h)
        self.assertIn('{"x", "cave", "' + BUILD + '", 0x14, 0x00000000, 0x1400103b}', h)   # from base-0x3fec to base+0x100: +0x40ec
        self.assertIn('{"x", "cave", "' + BUILD + '", 0x18, 0x00000000, 0x97fffffa}', h)   # back 0x18
        self.assertIn('{"x", "main", "' + BUILD + '", 0x100, 0xd503201f, 0x97ffefc4}', h)   # to base-0x3ff0: back 0x40f0
        rows = [r.split('\t') for r in game.runtime(g).splitlines() if r.startswith('TEXT_PATCH\t')]
        self.assertEqual(rows[1], ['TEXT_PATCH', 'x', 'cave', BUILD, str(0x14), '0', str(0x1400103b)])

    def test_nro_row(self):   # an NRO of the pack is not among the profile's modules (Mario Tennis Fever's near_shadow_half)
        h = game.header(synthetic(f'text_patch\tx\tnro0\t{BUILD}\t0x100\t0xd503201f\t0xd503201f\n'))
        self.assertIn('{"x", "nro0", "' + BUILD + '", 0x100, 0xd503201f, 0xd503201f}', h)

    def test_every_profile_is_taken(self):   # a profile game.py refuses stops the game's preparation on the phone at its last step
        for d in sorted((REPO / 'dm/games').glob('[0-9A-F]' * 16)):
            with self.subTest(profile=d.name):
                g = game.load(d.name); game.header(g); game.runtime(g)

    def test_without_the_key(self):
        g = synthetic('')
        self.assertIn('#define DM_GAME_NTEXT_PATCH 0', game.header(g))
        self.assertNotIn('TEXT_PATCH', game.runtime(g))

    def test_refused(self):
        for row in (f'x\tother\t{BUILD}\t0x100\t0xd503201f\t0xd503201f',      # not one of the profile's modules
                    f'x\tnrox\t{BUILD}\t0x100\t0xd503201f\t0xd503201f',       # nor an NRO's name
                    f'X\tmain\t{BUILD}\t0x100\t0xd503201f\t0xd503201f',        # name: lowercase letters, digits, _
                    f'x\tmain\t{BUILD}\t0x102\t0xd503201f\t0xd503201f',        # not a word's offset
                    f'x\tmain\t{BUILD}\t0x100\t0xd50320\t0xd503201f',          # the word must be 8 hex digits
                    f'x\tmain\t{BUILD}\t0x100\t0xd503201f\tb:0x10000000',      # a branch out of reach
                    f'x\tmain\t{BUILD[:-1]}\t0x100\t0xd503201f\t0xd503201f',  # a build ID is 32 hex digits
                    f'x\tmain\t{BUILD}\tcave+0x3ffc\t0x00000000\t0x0,0x0',     # past the cave
                    f'x\tmain\t{BUILD}\t0x100\t0x00000000,0x00000000\t0x0,0x0,0x0'):  # two old words for three new ones
            with self.subTest(row=row), self.assertRaises(SystemExit):
                game.header(synthetic('text_patch\t' + row + '\n'))


if __name__ == '__main__':
    unittest.main()
