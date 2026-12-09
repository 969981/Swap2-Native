"""The Android launcher's in-app updater (Updater.java): UpdateCheck.java's decisions on the JVM with android/app/src/jvmtest's UpdateCheckJvmTest (version
numbers, the release it picks, the asset digest and host, the cache-busting of the list's URL, the release notes' Markdown: ReleaseNotes.java, also on the
real v0.2.3-beta body; GitHub's JSON with Json.java on a recorded answer), the manifest's install permission and the hooks in MainActivity. Adapted from
Banana Native f906fa0b (MIT, the same file). Skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SRC = REPO / 'android/app/src/main/java/dev/nxnative/android'
JVMTEST = REPO / 'android/app/src/jvmtest'
TEST = JVMTEST / 'java/dev/nxnative/android/UpdateCheckJvmTest.java'
BODY = JVMTEST / 'release-v0.2.3-beta.md'   # gh release view v0.2.3-beta -R mamcjr/Swap2-Native --json body --jq .body
GITHUB = JVMTEST / 'github-releases-0.2.3.json'   # GET https://api.github.com/repos/mamcjr/Swap2-Native/releases?per_page=10, bodies cut to 400 characters
MANIFEST = REPO / 'android/app/src/main/AndroidManifest.xml'


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class UpdateCheckJvm(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', cls.tmp.name, str(SRC / 'UpdateCheck.java'), str(SRC / 'Json.java'),
                        str(SRC / 'ReleaseNotes.java'), str(TEST)], check=True, capture_output=True, text=True)

    @classmethod
    def tearDownClass(cls): cls.tmp.cleanup()

    def java(self, *a):
        r = subprocess.run(['java', '-Dstdout.encoding=UTF-8', '-Dsun.stdout.encoding=UTF-8', '-cp', self.tmp.name, 'dev.nxnative.android.UpdateCheckJvmTest', *a], capture_output=True, text=True, encoding='utf-8')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout

    def test_decisions(self):
        self.assertTrue(self.java().startswith('ok '))

    def test_github_answer(self):
        """A 0.2.2-beta app is offered 0.2.3-beta's APK, with its size and SHA-256; a 0.2.3-beta app nothing"""
        offered, latest = self.java('github', str(GITHUB)).strip().split('\n')
        self.assertEqual(offered, '10 v0.2.3-beta swap2-native-0.2.3-beta.apk 121312436 36939ce9a1c7276b8bc059848f7ca222ab1413de4da09427d044d02b3fa774e9')
        self.assertEqual(latest, 'latest: none')

    def test_real_notes(self):
        text, rest = self.java('notes', str(BODY)).split('\n--\n')
        kinds, spans = rest.strip().split('\n')
        self.assertTrue(text.startswith('Swap2-Native 0.2.3-beta\nS2NSR (Swap2-Neural Super Resolution), a new upscaler'), text)
        self.assertTrue(kinds.startswith('HEADING1 PARAGRAPH0 PARAGRAPH0 HEADING2 BULLET0 BULLET1'), kinds)
        for marker in ('**', '## '): self.assertNotIn(marker, text)
        self.assertIn('BOLD:S2NSR;', spans)
        self.assertIn('BOLD:Install over 0.2.2-beta.;', spans)


class UpdaterSource(unittest.TestCase):
    def test_manifest(self):
        self.assertIn('android.permission.REQUEST_INSTALL_PACKAGES', MANIFEST.read_text(encoding='utf-8'))

    def test_hooks(self):
        """Home checks once per start, picks a waiting download up on resume, and Settings › About has Check for updates"""
        main = (SRC / 'MainActivity.java').read_text(encoding='utf-8')
        for hook in ('Updater.onStart(this)', 'Updater.resume(this)', 'Updater.checkNow(this)'):
            self.assertIn(hook, main)

    def test_release_app_only(self):
        """Only the release app (com.swap2native, BuildConfig.NX_PLAY) asks GitHub without an update.txt; the list, not /releases/latest"""
        src = (SRC / 'Updater.java').read_text(encoding='utf-8')
        self.assertIn('if (BuildConfig.NX_PLAY) return UpdateCheck.SOURCE;', src)
        self.assertIn('/releases?per_page=10', (SRC / 'UpdateCheck.java').read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
