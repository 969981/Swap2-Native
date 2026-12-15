"""The Android launcher's Upscaler and Scaling filter host lines (GraphicsMode.java) on the JVM: javac compiles it with android/app/src/jvmtest's
GraphicsModeJvmTest, which checks the named NDSR modes, the DLSS stand-ins, FSR 1 at the present, the sharpness steps, DM_VK_PRESENT_FILTER's values and when the
filter acts (a picture smaller than the screen). Skipped without a JDK. Run: python3 dm/tools/tests/test_android_graphics_mode.py"""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

APP = Path(__file__).resolve().parents[3] / 'android/app/src'
SRC = APP / 'main/java/dev/nxnative/android/GraphicsMode.java'
TEST = APP / 'jvmtest/java/dev/nxnative/android/GraphicsModeJvmTest.java'


class GraphicsMode(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, str(SRC), str(TEST)], check=True, capture_output=True, text=True)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.GraphicsModeJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn('ok:', r.stdout)


if __name__ == '__main__':
    unittest.main()
