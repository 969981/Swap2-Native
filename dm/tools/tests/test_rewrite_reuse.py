"""dm/tools/rewrite_reuse.py (ported from peanuts-native's tests, e1fb97dd): the rewrite step keeps a module whose key moved only with what its rewrite does not
read (another build's row or patches), and rewrites it on any change of what it reads (its build's patches, its module's build rows, main's fps_decouple rows, its
bytes, the rewriter's files) or of its files in the pack; scripts/pack_android.py rewrite keeps such a module without running the rewriter. The profiles and
modules are small stand-ins (an NSO header with a build ID) in a temporary tree; no game files."""
import os
import shutil
import sys
import tempfile
import types
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path[:0] = [str(REPO / 'dm/tools'), str(REPO / 'scripts')]
import rewrite_reuse as rr  # noqa: E402
import pack_android  # noqa: E402

GID = '0100000000BB0000'
SDK, MAIN_A, MAIN_B = 'aa' * 16, 'b1' * 16, 'b2' * 16


def module(bid, body=b'code'):
    h = bytearray(0x100); h[:4] = b'NSO0'; h[0x40:0x50] = bytes.fromhex(bid); return bytes(h) + body


class Reuse(unittest.TestCase):
    def setUp(self):
        self.d = Path(tempfile.mkdtemp(prefix='rwreuse_'))
        self.repo = self.d / 'repo'
        (self.repo / 'dm/tools').mkdir(parents=True)
        (self.repo / 'dm/tools/sdk_patches.py').write_text('CUTS = {}\n')
        self.prof = self.repo / 'dm/games' / GID; self.prof.mkdir(parents=True)
        self.out = self.d / 'pack'; self.out.mkdir()
        self.env = dict(os.environ)
        os.environ.pop('DM_GAMES_DIR', None); os.environ.pop('DM_REWRITE_REUSE', None)
        self.variants = [[('patch_nso.py', b'current rewriter')]]
        rr._LOADED.clear()

    def tearDown(self):
        os.environ.clear(); os.environ.update(self.env)
        shutil.rmtree(self.d, ignore_errors=True)

    def profile(self, rows, patches=None, fps=None):
        """game.tsv with build rows [(version, display, main ID, sdk ID)]; patches.py text (None: no file); an fps_decouple value"""
        t = f'title_id\t{GID}\n' + ''.join(f'build\t{v}\t{d}\tmain={m}\tsdk={s}\n' for v, d, m, s in rows) + (f'fps_decouple\t{fps}\n' if fps else '')
        (self.prof / 'game.tsv').write_text(t)
        p = self.prof / 'patches.py'
        if patches is None: p.unlink(missing_ok=True)
        else: p.write_text(patches)

    def built(self, name, data, key='key-1', binary=b'patched', tables=(('fixups.tsv', b'layout\n'),)):
        """A module the rewrite made: its files and key in the pack, and its record"""
        (self.out / f'{name}.patched.bin').write_bytes(binary)
        for f, b in tables: (self.out / f'{name}.{f}').write_bytes(b)
        (self.out / f'{name}.android.key').write_text(key + '\n')
        rr.record(name, data, self.out, GID, self.variants, self.repo)
        self.assertTrue((self.out / f'{name}.reuse.tsv').is_file())

    def keeps(self, name, data, variants=None):
        return rr.keep(name, data, self.out, GID, 'key-2', variants or self.variants, self.repo)

    def test_a_new_version_row_keeps_the_unchanged_sdk(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('sdk', module(SDK))
        self.profile([('v1', '1.0.0', MAIN_A, SDK), ('v2', '1.0.1', MAIN_B, SDK)])
        self.assertTrue(self.keeps('sdk', module(SDK)))
        self.assertEqual((self.out / 'sdk.android.key').read_text(), 'key-2\n')
        self.assertIn('key\tkey-2\n', (self.out / 'sdk.reuse.tsv').read_text())   # the record follows the key
        self.profile([('v1', '1.0.0', MAIN_A, SDK), ('v2', '1.0.1', MAIN_B, SDK)], patches=f'CUTS = {{{MAIN_B!r}: [(0, "00", "00", "x")]}}\n')
        self.assertTrue(rr.keep('sdk', module(SDK), self.out, GID, 'key-3', self.variants, self.repo))   # the new main's cuts: not sdk's

    def test_main_is_rewritten_when_another_main_build_is_added(self):   # an unregistered main: patch_nso.py reads its build rows (own / known)
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('main', module(MAIN_A))
        self.profile([('v1', '1.0.0', MAIN_A, SDK), ('v2', '1.0.1', MAIN_B, SDK)])
        self.assertFalse(self.keeps('main', module(MAIN_A)))
        self.assertEqual((self.out / 'main.android.key').read_text(), 'key-1\n')

    def test_patches_for_this_build_rewrite_it(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], patches='CUTS = {}\n')
        self.built('sdk', module(SDK))
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], patches=f'CUTS = {{{SDK!r}: [(0, "00", "00", "x")]}}\n')
        self.assertFalse(self.keeps('sdk', module(SDK)))
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], patches=f'X = "{SDK}"\n')   # the build ID in the text, in no table: counts all the same
        self.assertFalse(self.keeps('sdk', module(SDK)))

    def test_another_profiles_or_sdk_patches_for_this_build_count(self):   # patch_nso.py merges the tables by build ID from every patch file
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        other = self.repo / 'dm/games/0100000000CC0000'; other.mkdir()
        (other / 'patches.py').write_text(f'CUTS = {{{SDK!r}: []}}\n')
        self.built('sdk', module(SDK))
        (other / 'patches.py').write_text(f'CUTS = {{{SDK!r}: [(0, "00", "00", "x")]}}\n')
        self.assertFalse(self.keeps('sdk', module(SDK)))
        (other / 'patches.py').write_text(f'CUTS = {{{SDK!r}: []}}\n')
        self.assertTrue(self.keeps('sdk', module(SDK)))
        ext = self.d / 'ext' / '0100000000DD0000'; ext.mkdir(parents=True); (ext / 'patches.py').write_text(f'OBS = {{{SDK!r}: []}}\n')
        os.environ['DM_GAMES_DIR'] = str(self.d / 'ext')   # a provisional profile's patches.py: patch_nso.py loads it too
        self.assertFalse(rr.keep('sdk', module(SDK), self.out, GID, 'key-3', self.variants, self.repo))

    def test_match_cuts_of_the_profile_rewrite_an_unregistered_module(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], patches='MATCH_CUTS = {}\n')
        self.built('sdk', module(SDK))
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], patches="MATCH_CUTS = {'sdk': [{'rule': 1}]}\n")
        self.assertFalse(self.keeps('sdk', module(SDK)))

    def test_its_bytes_its_files_and_fps_rows(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('main', module(MAIN_A))
        self.assertFalse(self.keeps('main', module(MAIN_A, b'other code')))
        (self.out / 'main.patched.bin').write_bytes(b'changed')
        self.assertFalse(self.keeps('main', module(MAIN_A)))
        self.built('main', module(MAIN_A))
        (self.out / 'main.fixups.tsv').write_bytes(b'other layout\n')
        self.assertFalse(self.keeps('main', module(MAIN_A)))
        self.built('main', module(MAIN_A))
        (self.out / 'main.gates.tsv').write_bytes(b'a table the record does not have\n')
        self.assertFalse(self.keeps('main', module(MAIN_A)))
        (self.out / 'main.gates.tsv').unlink()
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], fps='sead')
        self.assertFalse(self.keeps('main', module(MAIN_A)))
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.assertTrue(self.keeps('main', module(MAIN_A)))

    def test_the_rewriter_and_its_equivalent_files(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('sdk', module(SDK))
        self.assertFalse(self.keeps('sdk', module(SDK), [[('patch_nso.py', b'another rewriter')]]))
        self.assertTrue(self.keeps('sdk', module(SDK), [[('patch_nso.py', b'another rewriter')], [('patch_nso.py', b'current rewriter')]]))   # the record's as an equivalent

    def test_no_record_other_key_off(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        (self.out / 'sdk.patched.bin').write_bytes(b'p'); (self.out / 'sdk.android.key').write_text('key-1\n')
        self.assertFalse(self.keeps('sdk', module(SDK)))   # no record
        self.built('sdk', module(SDK))
        (self.out / 'sdk.android.key').write_text('key-0\n')   # the pack's key is not the recorded one
        self.assertFalse(self.keeps('sdk', module(SDK)))
        self.built('sdk', module(SDK))
        os.environ['DM_REWRITE_REUSE'] = '0'
        self.assertFalse(self.keeps('sdk', module(SDK)))
        del os.environ['DM_REWRITE_REUSE']
        self.assertTrue(self.keeps('sdk', module(SDK)))
        self.assertFalse(rr.keep('sdk', b'not a module', self.out, GID, 'key-3', self.variants, self.repo))   # no build ID

    def test_a_record_other_rules_wrote_is_not_trusted(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('sdk', module(SDK))
        saved = rr.RULES; rr.RULES = 'another app\'s keep rules'
        try: self.assertFalse(self.keeps('sdk', module(SDK)))
        finally: rr.RULES = saved
        self.assertTrue(self.keeps('sdk', module(SDK)))

    def test_the_cut_count_of_another_build_of_the_module(self):
        # main's build MAIN_B is in no build row and no patch file: patch_nso.py writes, for each build row's main build with CUTS (MAIN_A), its cut count into
        # main.match.tsv. A fix to MAIN_A's cuts changes that file but not main's own rows
        cut = '(0x100, "00000000", "1f2003d5", "a fix")'
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], f'CUTS = {{{MAIN_A!r}: [{cut}]}}\n')
        self.built('main', module(MAIN_B))
        self.profile([('v1', '1.0.0', MAIN_A, SDK)], f'CUTS = {{{MAIN_A!r}: [{cut}, {cut.replace("0x100", "0x104")}]}}\n')
        self.assertFalse(self.keeps('main', module(MAIN_B)))

    def test_a_patch_file_that_does_not_load_keeps_nothing(self):
        self.profile([('v1', '1.0.0', MAIN_A, SDK)])
        self.built('sdk', module(SDK))
        (self.repo / 'dm/games/0100000000CC0000').mkdir(); (self.repo / 'dm/games/0100000000CC0000/patches.py').write_text('this is not python\n')
        self.assertFalse(self.keeps('sdk', module(SDK)))


class PackRewrite(unittest.TestCase):
    """pack_android.py rewrite: a module rewritten before (its record) whose profile then gains a build row is kept without running the rewriter; main, whose
    rows changed, is rewritten (here: the stand-in rewriter fails, which proves it ran)"""
    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix='rwreuse_pack_'))
        tools = self.t / 'dm/tools'; tools.mkdir(parents=True)
        for f in pack_android.REWRITER + ('exefs_patches.py',): (tools / f).write_bytes(b'# current ' + f.encode() + b'\n')
        (tools / 'sdk_patches.py').write_text('CUTS = {}\n')
        (tools / 'patch_nso.py').write_text('import sys\nsys.exit(3)\n')   # the rewriter must not run for a kept module
        self.gdir = self.t / 'dm/games' / GID; self.gdir.mkdir(parents=True)
        self.g = types.SimpleNamespace(dir=self.gdir, id=GID)
        self.pack = self.t / 'pack'; self.pack.mkdir()
        self.srcs = {'sdk': self.t / 'sdk', 'main': self.t / 'main'}
        self.srcs['sdk'].write_bytes(module(SDK)); self.srcs['main'].write_bytes(module(MAIN_A))
        self.saved = pack_android.REPO; pack_android.REPO = self.t
        rr._LOADED.clear()

    def tearDown(self):
        pack_android.REPO = self.saved
        shutil.rmtree(self.t, ignore_errors=True)

    def rows(self, *rows):
        (self.gdir / 'game.tsv').write_text(f'title_id\t{GID}\n' + ''.join(f'build\t{v}\t{d}\tmain={m}\tsdk={s}\n' for v, d, m, s in rows))

    def test_kept_after_a_new_build_row(self):
        self.rows(('v1', '1.0.0', MAIN_A, SDK))
        for m, src in self.srcs.items():   # as a rewrite left them
            (self.pack / f'{m}.patched.bin').write_bytes(b'code of ' + m.encode()); (self.pack / f'{m}.fixups.tsv').write_text('layout\n')
            (self.pack / f'{m}.android.key').write_text(pack_android.rewrite_key(src, self.g) + '\n')
        pack_android.rewrite(sys.executable, {'sdk': self.srcs['sdk']}, self.pack, 1, self.g)   # kept with its current key: its record is written
        self.assertTrue((self.pack / 'sdk.reuse.tsv').is_file())
        self.rows(('v1', '1.0.0', MAIN_A, SDK), ('v2', '1.0.1', MAIN_B, SDK))
        self.assertNotEqual((self.pack / 'sdk.android.key').read_text().strip(), pack_android.rewrite_key(self.srcs['sdk'], self.g))
        pack_android.rewrite(sys.executable, {'sdk': self.srcs['sdk']}, self.pack, 1, self.g)   # no rewrite runs (it would fail)
        self.assertEqual((self.pack / 'sdk.android.key').read_text().strip(), pack_android.rewrite_key(self.srcs['sdk'], self.g))
        self.assertEqual((self.pack / 'sdk.patched.bin').read_bytes(), b'code of sdk')
        with self.assertRaises(pack_android.Error):   # main has no record: rewritten, and the stand-in rewriter fails
            pack_android.rewrite(sys.executable, {'main': self.srcs['main']}, self.pack, 1, self.g)

    def test_not_with_mods(self):
        self.rows(('v1', '1.0.0', MAIN_A, SDK))
        (self.pack / 'sdk.patched.bin').write_bytes(b'code'); (self.pack / 'sdk.android.key').write_text(pack_android.rewrite_key(self.srcs['sdk'], self.g) + '\n')
        pack_android.rewrite(sys.executable, {'sdk': self.srcs['sdk']}, self.pack, 1, self.g)
        self.assertTrue((self.pack / 'sdk.reuse.tsv').is_file())
        mod = self.t / 'm.ips'; mod.write_bytes(b'PATCHEOF')
        with self.assertRaises(Exception):   # a module with mods is never kept by its record: the rewrite (or the mod) runs and fails here
            pack_android.rewrite(sys.executable, {'sdk': self.srcs['sdk']}, self.pack, 1, self.g, mods={'sdk': [('m', mod)]})


if __name__ == '__main__':
    unittest.main()
