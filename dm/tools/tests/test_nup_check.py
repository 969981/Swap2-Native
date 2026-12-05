"""dm/tools/nup_check.py, the game file check the phone runs (android/NUP.md "Checking a game file"): a whole .nup passes, a changed byte is named, a file cut off
is refused, and the content fingerprint depends on the files, not on how they were packed. Run: python3 dm/tools/tests/test_nup_check.py"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE)); sys.path.insert(0, str(HERE.parent))
import nup
from test_nup import VER, dump, have_zstd, write_nup

TOOL = HERE.parent / 'nup_check.py'


def run(path, *args, **kw):
    r = subprocess.run([sys.executable, str(TOOL), str(path), *args], capture_output=True, text=True, encoding='utf-8', **kw)
    return r.returncode, r.stdout + r.stderr


def fingerprints(out): return re.findall(r'^    content ([0-9a-f]{64})$', out, re.M)


def flip(path, inner):
    """Changes one byte of a file's extent in the .nup; returns how the file is stored"""
    n = nup.Nup(path)
    size, off, stored, _, codec = n.record(n.node(inner))
    with open(path, 'r+b') as f:
        f.seek(off + stored // 2); b = f.read(1); f.seek(off + stored // 2); f.write(bytes([b[0] ^ 0x40]))
    return codec


class Check(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.td = tempfile.TemporaryDirectory()
        cls.root = Path(cls.td.name).resolve()
        cls.dump = cls.root / 'Game'; dump(cls.dump)
        cls.raw = write_nup(cls.dump, cls.root / 'Raw.nup', '--raw')
        cls.packed = write_nup(cls.dump, cls.root / 'Packed.nup') if have_zstd() else None

    @classmethod
    def tearDownClass(cls): cls.td.cleanup()

    def copy(self, src, name):
        out = self.root / name; shutil.copyfile(src, out); return out

    def test_whole_file(self):
        report = self.root / 'report.txt'
        code, out = run(self.raw, '--report', str(report), '--note', 'Swap2-Native test; a phone')
        self.assertEqual(code, 0, out)
        text = report.read_text(encoding='utf-8')
        self.assertIn('RESULT: OK', text); self.assertIn('app: Swap2-Native test; a phone', text); self.assertIn(f'update/{VER}  ', text)
        done, total = re.findall(r'^progress (\d+) (\d+) verify$', out, re.M)[-1]
        self.assertEqual(done, total); self.assertGreater(int(total), 0)
        self.assertNotIn('progress', text)

    def test_a_changed_byte_is_named(self):
        bad = self.copy(self.raw, 'Bad.nup')
        flip(bad, f'update/{VER}/romfs/Shader/big.bin')
        code, out = run(bad)
        self.assertEqual(code, 2, out)
        self.assertIn(f'[RED] update/{VER}/romfs/Shader/big.bin: content does not match its SHA-256', out)
        self.assertIn('RESULT: DAMAGED', out)
        # the index is whole, so the fingerprint (what the package should hold) is the good file's
        self.assertEqual(fingerprints(out), fingerprints(run(self.raw)[1]))

    def test_files_that_share_an_extent(self):
        bad = self.copy(self.raw, 'Shared.nup')
        flip(bad, f'update/{VER}/romfs/Shader/deep/er/same1')
        code, out = run(bad)
        self.assertEqual(code, 2, out)
        for f in ('same1', 'same2'): self.assertIn(f'update/{VER}/romfs/Shader/deep/er/{f}: ', out)

    @unittest.skipUnless(have_zstd(), 'no zstd module (Python 3.14 or backports.zstd)')
    def test_compressed(self):
        code, out = run(self.packed)
        self.assertEqual(code, 0, out)
        self.assertEqual(fingerprints(out), fingerprints(run(self.raw)[1]))   # the same files, packed another way
        self.assertRegex(out, r'files \([1-9]\d* compressed\)')
        bad = self.copy(self.packed, 'BadPacked.nup')
        self.assertEqual(flip(bad, f'update/{VER}/romfs/Shader/big.bin'), nup.ZSTD)
        code, out = run(bad)
        self.assertEqual(code, 2, out)
        self.assertIn(f'[RED] update/{VER}/romfs/Shader/big.bin: ', out)

    def test_other_files_other_fingerprint(self):
        other = self.root / 'Other'; shutil.copytree(self.dump, other)
        (other / f'updates/{VER}/romfs/a.txt').write_text('modified')
        out = run(write_nup(other, self.root / 'Other.nup', '--raw'))[1]
        good = fingerprints(run(self.raw)[1]); got = fingerprints(out)
        self.assertEqual(len(good), 3); self.assertEqual((got[0], got[2]), (good[0], good[2])); self.assertNotEqual(got[1], good[1])

    def test_folders_show_where_two_copies_differ(self):
        other = self.root / 'Added'; shutil.copytree(self.dump, other)
        (other / f'updates/{VER}/romfs/Shader/deep/extra').write_text('another version')
        def folders(out):   # the lines of the update's folders
            part = re.search(rf'^folders of update/{VER} .*\n((?:  .*\n)+)', out, re.M)
            return set(part.group(1).splitlines())
        good = folders(run(self.raw)[1]); got = folders(run(write_nup(other, self.root / 'Added.nup', '--raw'))[1])
        self.assertEqual([line.split()[1:] for line in got - good], [['1', 'romfs/Shader/deep']])
        self.assertEqual([line.split()[1:] for line in good - got], [['0', 'romfs/Shader/deep']])

    def test_cut_off(self):
        cut = self.copy(self.raw, 'Cut.nup')
        os.truncate(cut, os.path.getsize(cut) - 100)
        code, out = run(cut)
        self.assertEqual(code, 1, out)
        self.assertIn('the file cannot be opened', out)

    def test_stop(self):
        flag = self.root / 'cancel'; flag.touch()
        code, out = run(self.raw, '--cancel', str(flag))
        # a check shorter than the first look at the flag may finish
        self.assertIn(code, (0, 130), out)

    def test_through_a_descriptor(self):
        import nup_check
        stand_in = self.root / 'picked' / 'Game.nup'   # nothing is there: read through the descriptor
        report = self.root / 'fd.txt'
        fd = os.open(self.raw, nup.O_RDONLY)
        try:
            before = os.environ.get('DM_NUP_FD')
            self.assertEqual(nup_check.main([str(stand_in), '--fd', str(fd), '--report', str(report)]), 0)
            self.assertEqual(os.environ.get('DM_NUP_FD'), before)
        finally: os.close(fd)
        self.assertIn('RESULT: OK', report.read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
