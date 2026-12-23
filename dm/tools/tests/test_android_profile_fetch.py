"""Downloadable profiles (android/PROFILES.md): scripts/profiles_publish.py's data folder, and the launcher's side on the JVM (ProfileFetch.java with Profile.java, a
stub BuildConfig and android/app/src/jvmtest's ProfileFetchJvmTest): what is fetched and kept (SHA-256 and size), what counts (builds, version, game, inputs), that a
failed fetch leaves the cache and the APK's copies as they were, and that the shader step's delta can always go back to the APK's. Skipped without a JDK."""
import hashlib

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
APP = REPO / 'android/app/src'
MAIN = APP / 'main/java/dev/nxnative/android'
TEST = APP / 'jvmtest/java/dev/nxnative/android/ProfileFetchJvmTest.java'
CHAIN = 'c0ffee000001'
A, B = '0400AAAA00000000', '0400BBBB00000000'
BUILD = 'aabbccddeeff00112233445566778899'
STUB = '''package dev.nxnative.android;
public final class BuildConfig {
    public static final String NX_PROFILES = "%s\\tGame A\\t10\\taaaaaaaaaaaa\\t0 main=%s\\t\\tplayable\\tx00000000000=5\\t\\n%s\\tGame B\\t10\\tbbbbbbbbbbbb\\t0 main=%s\\t\\tplayable\\t\\t";
    public static final String NX_DMSH_VK_CHAIN = "%s", NX_DMSH_VK_ABI = "abc123abc123", NX_DMSH_VK_ABI_COMPAT = "";
}
''' % (A, BUILD, B, BUILD, CHAIN)


def delta_text(version, game, inputs, frm='111111111111\t7'):
    return f'# manifest\nversion\t{version}\ngame\t{game}\ninputs\t{inputs}\nfrom\t{frm}\n0000f443951fbc50\t1ae0798fddaf3d2c\n'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class ProfileFetchJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        (cls.tmp / 'stub').mkdir()
        (cls.tmp / 'stub/BuildConfig.java').write_text(STUB)
        srcs = [MAIN / 'Profile.java', MAIN / 'ProfileFetch.java', MAIN / 'Readiness.java', TEST, cls.tmp / 'stub/BuildConfig.java']
        r = subprocess.run(['javac', '-Xlint:all,-try', '-Werror', '-encoding', 'UTF-8', '-d', str(cls.tmp / 'classes'), *map(str, srcs)], capture_output=True, text=True)
        if r.returncode: raise AssertionError(r.stdout + r.stderr)

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def setUp(self):
        self.d = Path(tempfile.mkdtemp(dir=self.tmp))
        self.srv, self.cache = self.d / 'srv', self.d / 'cache'
        self.files = {}

    def put(self, path, text):
        self.files[path] = text.encode()
        (self.srv / path).parent.mkdir(parents=True, exist_ok=True)
        (self.srv / path).write_bytes(self.files[path])

    def manifest(self, extra=''):
        rows = ''.join(f'file\t{p}\t{hashlib.sha256(b).hexdigest()}\t{len(b)}\n' for p, b in self.files.items())
        (self.srv / 'manifest.tsv').write_text('# test\nformat\t1\n' + rows + extra)

    def run_(self, *a):
        r = subprocess.run(['java', '-cp', str(self.tmp / 'classes'), 'dev.nxnative.android.ProfileFetchJvmTest', *map(str, a)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.splitlines()

    def serve_default(self):
        self.put(f'games/{A}/aaaaaaaaaaaa/game.tsv', f'name\tGame A\nbuild\t0\t1.0.0\tmain={BUILD.upper()}\nfps_hold\ton\n')
        self.put(f'games/{A}/aaaaaaaaaaaa/vk_delta-{CHAIN}.tsv', delta_text(CHAIN, A, 'aaaaaaaaaaaa'))
        self.put(f'games/{B}/bbbbbbbbbbbb/game.tsv', 'name\tGame B\nbuild\t0\t1.0.0\tmain=00112233445566778899aabbccddeeff\nfps_hold\ton\n')
        self.put(f'games/{A}/cccccccccccc/game.tsv', 'other inputs: never taken\n')
        self.manifest()

    def apply(self):
        out = self.run_('apply', self.cache, CHAIN)
        return {l.split()[1]: l for l in out if l.startswith('p ')}, [l for l in out if not l.startswith('p ')]

    def test_invalid_urls_are_rejected_without_network(self):
        self.assertEqual(self.run_('reject-url', 'http://example.invalid/'), ['reject not an https link: http://example.invalid/'])
        self.assertEqual(self.run_('reject-url', 'https://bad host.invalid/'), ['reject invalid https link: https://bad host.invalid/'])

    def test_fetch_and_apply(self):
        self.serve_default()
        self.assertEqual(self.run_('fetch', self.cache, self.srv, CHAIN), ['fetch 3'])
        self.assertFalse((self.cache / f'games/{A}/cccccccccccc').exists())
        p, log = self.apply()
        self.assertIn(f'p {A} delta=111111111111=7 stamp= fps=on file=yes', p[A])
        self.assertIn(f'p {B} delta= stamp= fps= file=no', p[B])   # other builds: the APK's
        self.assertTrue(any(l.startswith('[RED] profiles: games/' + B) for l in log), log)
        self.assertEqual(self.run_('fetch', self.cache, self.srv, CHAIN), ['fetch 0'])

    def test_no_cache_and_bad_server_keep_the_apk(self):
        p, log = self.apply()
        self.assertIn(f'p {A} delta=x00000000000=5 stamp= fps= file=no', p[A])
        self.assertEqual(log, [])
        self.serve_default()
        self.run_('fetch', self.cache, self.srv, CHAIN)
        dp = f'games/{A}/aaaaaaaaaaaa/vk_delta-{CHAIN}.tsv'
        self.put(dp, delta_text(CHAIN, A, 'aaaaaaaaaaaa', '222222222222\t9'))
        self.manifest()   # names the new file
        (self.srv / dp).write_text("not the manifest's file\n")   # but the server serves other bytes
        self.assertTrue(self.run_('fetch', self.cache, self.srv, CHAIN)[0].startswith('fetch error'))
        p, _ = self.apply()
        self.assertIn('delta=111111111111=7', p[A])   # the previous complete copy
        (self.srv / 'manifest.tsv').write_text('no format row\n')
        self.assertTrue(self.run_('fetch', self.cache, self.srv, CHAIN)[0].startswith('fetch error'))
        (self.srv / 'manifest.tsv').unlink()
        self.assertTrue(self.run_('fetch', self.cache, self.srv, CHAIN)[0].startswith('fetch error'))
        self.assertIn('delta=111111111111=7', self.apply()[0][A])

    def test_withdrawn_wrong_version_and_unsafe_paths(self):
        self.serve_default()
        self.run_('fetch', self.cache, self.srv, CHAIN)
        del self.files[f'games/{A}/aaaaaaaaaaaa/vk_delta-{CHAIN}.tsv']
        self.manifest(f'file\t../../evil.tsv\t{"0" * 64}\t1\nfile\tgames/{A}/aaaaaaaaaaaa/patches.py\t{"0" * 64}\t1\n')
        self.assertEqual(self.run_('fetch', self.cache, self.srv, CHAIN), ['fetch 1'])
        self.assertFalse((self.d / 'evil.tsv').exists())
        self.assertIn(f'p {A} delta=x00000000000=5 stamp= fps=on file=no', self.apply()[0][A])
        self.put(f'games/{A}/aaaaaaaaaaaa/vk_delta-{CHAIN}.tsv', delta_text('dddddddddddd', A, 'aaaaaaaaaaaa'))
        self.manifest()
        self.run_('fetch', self.cache, self.srv, CHAIN)
        p, log = self.apply()
        self.assertIn('delta=x00000000000=5', p[A])
        self.assertTrue(any('is not this APK' in l for l in log), log)

    def test_use_delta_goes_back_to_the_apks(self):
        g, down = self.d / 'game', self.d / 'down.tsv'
        g.mkdir()
        (g / 'vk_delta.tsv').write_text('apk\n')
        down.write_text('downloaded\n')
        self.assertEqual(self.run_('use', g, down), ['use downloaded'])
        self.assertEqual((g / 'vk_delta.tsv').read_text(), 'downloaded\n')
        self.assertEqual(self.run_('use', g, down), ['use downloaded'])
        self.assertEqual((g / 'vk_delta.tsv.apk').read_text(), 'apk\n')   # kept once, never the downloaded one
        self.assertEqual(self.run_('use', g, '-'), ["use the APK's"])
        self.assertEqual((g / 'vk_delta.tsv').read_text(), 'apk\n')
        n = self.d / 'none'
        n.mkdir()
        self.assertEqual(self.run_('use', n, '-'), ["use the APK's"])
        self.assertEqual(self.run_('use', n, down), ['use downloaded'])
        self.assertTrue((n / 'vk_delta.tsv.none').is_file())
        self.assertEqual(self.run_('use', n, '-'), ["use the APK's"])
        self.assertFalse((n / 'vk_delta.tsv').exists())


class ProfilesPublish(unittest.TestCase):
    def test_publish_one_profile(self):
        gid = '040074A01BF12000'
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([sys.executable, str(REPO / 'scripts/profiles_publish.py'), d, gid], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            rows = [l.split('\t') for l in (Path(d) / 'manifest.tsv').read_text().splitlines() if l.startswith('file\t')]
            self.assertIn('format\t1', (Path(d) / 'manifest.tsv').read_text().splitlines())
            self.assertTrue(rows)
            for _, path, sha, size in rows:
                self.assertRegex(path, rf'games/{gid}/[0-9a-f]{{12}}/(game\.tsv|vk_delta-[0-9a-f]{{12}}\.tsv)')
                b = (Path(d) / path).read_bytes()
                self.assertEqual((hashlib.sha256(b).hexdigest(), len(b)), (sha, int(size)))
            self.assertEqual((Path(d) / rows[0][1]).read_bytes(), (REPO / f'dm/games/{gid}/game.tsv').read_bytes())


if __name__ == '__main__':
    unittest.main()
