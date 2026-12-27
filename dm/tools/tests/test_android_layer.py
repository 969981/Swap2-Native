"""The shaders made while the game runs (docs/reference/shaders.md): the tools' side (dm/gfx/tools/shader_layer.py: the requests, which ones a run takes, built.tsv; the package
record shader_seed.py and shader_split.py share), the starter lists (dm/games/<id>/shader_first.tsv) against their maps, and the app's side (ShaderLayer.java, on the
JVM; skipped without a JDK). Run: DM_GAME=0400486024DEC000 python3 dm/tools/tests/test_android_layer.py"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
os.environ.setdefault('DM_GAME', '0400486024DEC000')
for d in ('dm/gfx/tools', 'dm/games', 'dm/tools'): sys.path.insert(0, str(REPO / d))
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android/ShaderLayer.java'
TEST = REPO / 'android/app/src/jvmtest/java/dev/nxnative/android/ShaderLayerJvmTest.java'
A, B, C = '00000000000000aa', '00000000000000bb', '00000000000000cc'


class Lists(unittest.TestCase):
    def test_starter_lists_are_in_their_maps(self):
        lists = sorted((REPO / 'dm/games').glob('*/shader_first.tsv'))
        self.assertTrue(lists)
        for f in lists:
            keys = [l.split('\t')[0] for l in f.read_text().splitlines() if l and l[0] != '#']
            have = {c[3] for l in (f.parent / 'shader_map.tsv').read_text().splitlines() if len(c := l.split('\t')) > 4}
            self.assertTrue(keys, f)
            self.assertEqual(len(keys), len(set(keys)), f'{f}: a key twice')
            self.assertEqual([k for k in keys if k not in have], [], f'{f}: keys its map lacks')

    def test_starter_list_grows_in_order(self):
        import starter_list as T
        self.assertEqual(T.asked(f'{A}.ctl\n{B}\nnot a key\n'), [A, B])
        out, lost = T.grow([(C, 'ps')], [[B, C], [A, 'f' * 16, B]], {A: 'vs', B: 'cs', C: 'ps'})
        self.assertEqual(out, [(C, 'ps'), (B, 'cs'), (A, 'vs')])   # the list's own order first, then each run's
        self.assertEqual(lost, {'f' * 16})


class Tools(unittest.TestCase):
    def test_pick(self):
        import shader_layer as L
        reqs = {k: None for k in (A, B, C)}
        got = L.pick(reqs, [(A, C)], {}, 'v', 1)
        self.assertEqual(set(got), {A, C})   # a program's stages go together, past the batch
        self.assertEqual(set(L.pick(reqs, [(A, C)], {A: ('ok', 'v'), C: ('ok', 'v')}, 'v', 1)), {A, B, C})   # the made ones stay in the library
        many = {'%016x' % i: None for i in range(2000)}
        for made, new in ((0, 64), (200, 100), (1000, 128)):   # small steps, whatever is made already
            built = {k: ('ok', 'v') for k in list(many)[:made]}
            self.assertEqual(len(L.pick(many, [], built, 'v')), made + new)

    def test_built(self):
        import shader_layer as L
        with tempfile.TemporaryDirectory() as t:
            t = Path(t); (t / 'req').mkdir(); (t / 'lib/v-x').mkdir(parents=True)
            for k in (A, B): (t / 'req' / f'{k}.ctl').write_bytes(b'')
            (t / 'lib/v-x/_vk_build.json').write_text('[{"key": "%s", "st": "ok"}, {"key": "%s", "st": "translation failed"}]' % (A, B))
            L.write_built(t, [A, B], 'x')
            self.assertEqual(L.read_built(t, 'x'), {A: ('ok', 'x'), B: ('fail', 'x')})

    def test_record(self):
        import shader_split as S
        r = S.package_record(b'C' * 0x20, b'K' * 0x10)
        self.assertEqual((bytes(r[:8]), len(r), bytes(r[0x28:0x30])), (b'BTCDBTCD', 0x38 + 0x30, bytes([0x20, 0, 0, 0, 0x10, 0, 0, 0])))
        self.assertEqual(bytes(r[0x38:]), b'K' * 0x10 + b'C' * 0x20)


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class App(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp(prefix='shlayer_'))
        subprocess.run(['javac', '-d', str(cls.tmp / 'classes'), str(SRC), str(TEST)], check=True)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def java(self, *a):
        r = subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.ShaderLayerJvmTest', *map(str, a)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        return r.stdout.strip()

    def test_rules(self): self.assertEqual(self.java('rules'), 'rules ok')

    def test_look_and_playable(self):
        pack = self.tmp / 'pack'; layer = pack / 'shaders/layer'
        (layer / 'req').mkdir(parents=True); v = layer / 'lib/v-x'; v.mkdir(parents=True)
        for k in (A, B, C): (layer / 'req' / f'{k}.ctl').write_bytes(b'')
        self.assertEqual(self.java('look', layer, 'x'), f'pending {A},{B},{C} built 0 settled 0')
        (v / 'built.tsv').write_text(f'{A}\tok\tx\n{B}\tfail\tx\n{C}\tok\tx\n')
        self.assertEqual(self.java('look', layer, 'x'), 'pending  built 2 settled 3')          # a failure settles too
        self.assertEqual(self.java('look', layer, 'y'), f'pending {A},{B},{C} built 0 settled 0')   # another version makes its own
        (layer / 'req/pairs.tsv').write_text(f'{A}\t{C}\n{A}\t{B}\n')
        self.assertEqual(self.java('look', layer, 'x'), f'pending {A} built 2 settled 3')       # a new pair of made shaders: its vertex shader again
        (v / 'built_pairs.tsv').write_text(f'{A}\t{C}\n')
        self.assertEqual(self.java('look', layer, 'x'), 'pending  built 2 settled 4')
        self.assertEqual(self.java('playable', pack, 'x'), 'false')
        (v / 'quick').write_bytes(b''); self.assertEqual(self.java('playable', pack, 'x'), 'false')   # the mark without a library
        (v / 'dmsh_vk.lib').write_bytes(b'x'); self.assertEqual(self.java('playable', pack, 'x'), 'true')


if __name__ == '__main__':
    unittest.main()
