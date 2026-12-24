"""shader_split: three Switch 2 record layouts the splitter read wrong (the ideas from Asterwake's open pull requests #99-#101, by Drik0; the code here is this tree's own).

- A BAHS compute entry shorter than the fixed part its NVN2 section names at +0xc4 is a row of another table: Tears of the Kingdom's Switch 2 Edition, AglShader.sharcb@0x46bc
  (0xa0 control bytes over the real section at 0x48c8), on which dmsh_build.py job_for stopped with an IndexError reading the compute counts (+0xa9..+0xbb).
- A Monolith archive member that is an NDSR pack (Xenoblade Chronicles X: Definitive Edition's Switch 2 Edition: the upscaler's 36 shaders in one XBC1 member of stso.ard) is read
  as one; the HCPS and GLSLC scans found none of them.
- An Unreal LSLG record with an NVN2 control section (Persona 3 Reload, Unreal Engine 4.27) names its code length at +0x44, not at a Switch 1 section's +0x704; a ray tracing
  record (tags S1, S2, S3, control stage byte 8) is left out with a [RED] line instead of stopping its file.
No game files."""
import io
import struct
import sys
import unittest
import zlib
from contextlib import redirect_stdout
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools/fuzz'))
import fuzz_shader_split as fz   # shader_split with a profile
ss = fz.ss
uepak = ss.uepak

CODE = 0x100


def nvn2_ctl(stage, size=0xe0, fixed=0xd8, code=CODE):
    """An NVN2 control section: magic, version 0xc9, +0x44 the code area's length, +0x56 the stage byte, +0xc4 the length of its fixed part"""
    c = bytearray(size); c[:4] = ss.CTL_MAGIC; c[4:8] = b'\xc9\0\0\0'
    struct.pack_into('<I', c, 0x44, code); c[0x56] = stage
    if size >= 0xc8: struct.pack_into('<I', c, 0xc4, fixed)
    return c


class BahsComputeEntryLength(unittest.TestCase):
    REGION = 0x400

    def bahs(self, csz):
        """One compute entry at 0x100 (code at the region's start, control 0x68 after the entry) whose control length is csz"""
        d = bytearray(self.REGION + CODE)
        struct.pack_into('<II', d, 0x18, CODE, self.REGION)
        struct.pack_into('<IIIi', d, 0x100, 0, 0, csz, 0x68)
        d[0x168:0x168 + 0xe0] = nvn2_ctl(5)
        return bytes(d)

    def test_the_whole_section_is_taken(self):
        got = ss.bahs_shaders(self.bahs(0xd8), 'f.sharcb')
        self.assertEqual([(w, st) for w, st, *_ in got], [('f.sharcb#BAHS@0x100', 'cs')])

    def test_an_entry_shorter_than_the_fixed_part_is_left_out(self):
        self.assertEqual(ss.bahs_shaders(self.bahs(0xa0), 'f.sharcb'), [])

    def test_a_graphics_entry_is_not_measured(self):   # job_for reads none of those bytes for graphics stages, and a registered map may list such an entry
        d = bytearray(self.bahs(0xa0)); d[0x168 + 0x56] = 0
        struct.pack_into('<I', d, self.REGION, 0x000c0481)   # a vertex SPH
        self.assertEqual([st for _, st, *_ in ss.bahs_shaders(bytes(d), 'f.sharcb')], ['vs'])


def ndsr_pack():
    """An NDSR pack with one compute shader: records from +0x10 (control at 0x40, 0xd8 bytes; code at 0x200), then a zero record"""
    d = bytearray(0x300); d[:4] = b'NDSR'
    struct.pack_into('<4I', d, 0x10, 0x40, 0xd8 << 4 | 6, 0x200, (CODE // 16) << 8 | 6)
    d[0x40:0x40 + 0xd8] = nvn2_ctl(5, 0xd8)
    return bytes(d)


class NdsrInMonolith(unittest.TestCase):
    def test_an_xbc1_member_that_is_an_ndsr_pack(self):
        pack = ndsr_pack(); z = zlib.compress(pack)
        member = b'xbc1' + struct.pack('<3I', 1, len(pack), len(z)) + bytes(32) + z
        out = []
        ss.monolith_shaders(bytes(0x40) + member + bytes(0x10), 'stso.ard', out)
        self.assertEqual([(w, st) for w, st, *_ in out], [('stso.ard#XBC1@0x40#NDSR@0x40', 'cs')])

    def test_a_member_that_only_starts_with_the_magic_is_searched_as_before(self):
        out = []
        ss.monolith_shaders(b'NDSR' + bytes(0x40), 'm', out)
        self.assertEqual(out, [])


def lslg(tag, ctl, code=None):
    """An LSLG record: 'LSLG', the tag, a name, u32 code length, the code area, u32 control length, the control section, a tail"""
    code = bytes(CODE) if code is None else code
    return b'LSLG' + tag + b'\0\0name\0\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(ctl)) + bytes(ctl) + bytes(24)


class LslgNvn2(unittest.TestCase):
    def test_nvn2_record(self):
        tag, ctl, code = uepak.lslg(lslg(b'SC', nvn2_ctl(5)))
        self.assertEqual((tag, len(ctl), len(code)), ('SC', 0xe0, CODE))

    def test_switch1_record_still_read(self):
        c = bytearray(0x880); c[:4] = ss.CTL_MAGIC; struct.pack_into('<I', c, 0x704, CODE)
        tag, ctl, code = uepak.lslg(lslg(b'SP', c))
        self.assertEqual((tag, len(ctl), len(code)), ('SP', 0x880, CODE))

    def test_inline_package_takes_it(self):
        rec = lslg(b'SC', nvn2_ctl(5)); z = zlib.compress(rec)
        out = []
        ss.ue_inline_shaders(bytes(16) + struct.pack('<I', len(z)) + z + bytes(16), 'p.uexp', out)
        self.assertEqual([st for _, st, *_ in out], ['cs'])

    def test_tag_and_section_disagree(self):
        rec = lslg(b'SP', nvn2_ctl(5)); z = zlib.compress(rec)
        with self.assertRaises(SystemExit): ss.ue_inline_shaders(bytes(16) + struct.pack('<I', len(z)) + z, 'p.uexp', [])

    def test_ray_record_left_out(self):
        rec = lslg(b'S1', nvn2_ctl(8)); z = zlib.compress(rec)
        out, log = [], io.StringIO()
        with redirect_stdout(log): ss.ue_inline_shaders(bytes(16) + struct.pack('<I', len(z)) + z, 'p.uexp', out)
        self.assertEqual(out, [])
        self.assertIn('unsupported NVN2 ray shader', log.getvalue())

    def test_ray_tag_with_another_stage_is_no_ray_record(self):
        self.assertFalse(uepak.lslg_ray(lslg(b'S1', nvn2_ctl(5))))
        self.assertFalse(uepak.lslg_ray(lslg(b'SC', nvn2_ctl(8))))


if __name__ == '__main__':
    unittest.main()
