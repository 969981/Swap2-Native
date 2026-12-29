"""Shaders the host saved (DM_NVN_SHDUMP) enter the split through nvn_dumps, and runtime_shaders.py reports an NVN2 control section no reader pairs. Synthetic bytes only."""
import contextlib
import io
import struct
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools/fuzz'))
sys.path.insert(0, str(REPO / 'dm/gfx/tools'))
import fuzzlib
ss = fuzzlib.import_shader_split()
import runtime_shaders as rs


def nvn2(stage=5, code=bytes(0x100)):
    """An NVN2 control section (0xd8 bytes: magic, version 0xc9, +0x40 c1 start, +0x44 code length, +0x56 stage, +0x58 thread group) and its code area"""
    ctl = bytearray(0xd8); ctl[:8] = ss.CTL_MAGIC + b'\xc9\0\0\0'
    struct.pack_into('<2I', ctl, 0x40, len(code), len(code)); ctl[0x56] = stage; struct.pack_into('<3I', ctl, 0x58, 32, 1, 1)
    return bytes(ctl), code


class NvnDumps(unittest.TestCase):
    def dumps(self, files):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            for name, data in files.items(): (Path(t) / name).write_bytes(data)
            return ss.nvn_dumps(t), log.getvalue()

    def test_saved_shader_is_taken_under_its_key(self):
        ctl, code = nvn2(); k = ss.skey(ctl, code)
        out, log = self.dumps({k + '.ctl': ctl + bytes(0x880 - 0xd8), k + '.code': code})   # the host's copy is longer than the section
        self.assertEqual([(w, s, c, k2) for w, s, c, k2 in out], [(f'/nvn_shdump/{k}', 'cs', ctl, code)])
        self.assertNotIn('[RED]', log)

    def test_short_section_and_wrong_name_are_left_out(self):
        ctl, code = nvn2(); k = ss.skey(ctl, code)
        out, log = self.dumps({k + '.ctl': ctl[:0x48], k + '.code': code, '0123456789abcdef.ctl': ctl, '0123456789abcdef.code': code})
        self.assertEqual(out, [])
        self.assertIn('less than 0xd8 bytes', log); self.assertIn('do not hash to the file name', log)

    def test_no_folder(self):
        self.assertEqual(self.dumps({})[0], [])
        self.assertEqual(ss.nvn_dumps('/nonexistent/nvn_shdump'), [])


class TaskMesh(unittest.TestCase):
    """NVN2 task / mesh programs: their stage from control +0x56 (their SPH says vertex), their translator layout, the per-primitive values from the second header (checked against the paired pixel shader)"""
    def mesh(self):
        code = bytearray(0x100); code[0:4] = struct.pack('<I', 0x461)   # an SPH (at the code area's start in NVN2) that says vertex
        code[0x35] = 0xf0; code[0x36] = 0x03                                    # position x y z w, generic 0 components x y
        code[0x80:0x84] = struct.pack('<I', 0x1061); code[0x80 + 0x36] = 0x10    # the per-primitive header at +0x80: generic 1 x
        ctl, code = nvn2(7, bytes(code))
        ctl = bytearray(ctl); struct.pack_into('<HH', ctl, 0x58, 32, 256); struct.pack_into('<HH', ctl, 0x60, 128, 64); struct.pack_into('<I', ctl, 0x64, 0x80)
        ctl[0x5f] = 3                                                             # triangles
        return bytes(ctl), code

    def test_stage_byte(self):
        ctl, code = self.mesh()
        self.assertEqual(ss.nvn2_stage(ctl, code), 'ms')
        self.assertEqual(ss.nvn2_stage(nvn2(6)[0], code), 'ts')
        self.assertEqual(ss.nvn2_stage(nvn2(0)[0], code), 'vs')

    def test_layout_and_per_primitive_values(self):
        ctl, code = self.mesh()
        ps = bytearray(0x100); ps[0x18] = 0x02 | 0x04   # generic 0: x perspective (2), y flat (1)
        ps[0x19] = 0x01                                   # generic 1: x flat
        ps[0x1a] = 0x02                                   # generic 2: x perspective, written by neither
        keys = {'m': ('/a', 'ms', ctl, code), 'p': ('/a', 'ps', b'', bytes(ps))}
        f = ss.mesh_facts('m', 'ms', ctl, code, keys, {('m', 'p', 'mesh')})
        # planes 0-3 position, 4 / 5 generic 0 x y; generic 0 y is written per vertex, so only generic 1 x is per primitive; generic 2 is padded
        self.assertEqual(f, {'local': [32, 1, 1], 'shared': 0, 'mesh': [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 8, -2, 2], 'mesh_topology': 3, 'pair': ['p']})
        with contextlib.redirect_stdout(io.StringIO()) as log:   # a pixel shader whose flat inputs are not the second header's values: a red line, the header's layout kept
            ps[0x19] = 0x02; g = ss.mesh_facts('m', 'ms', ctl, code, {**keys, 'p': ('/a', 'ps', b'', bytes(ps))}, {('m', 'p', 'mesh')})
        self.assertIn('[RED] mesh program m', log.getvalue()); self.assertEqual(g['mesh'][:11], f['mesh'][:11])
        t = ss.mesh_facts('t', 'ts', nvn2(6)[0], code, keys, {('t', 'm', 'task')})
        self.assertEqual(t['mesh'], [0, 0, 0]); self.assertEqual(t['pair'], ['m'])

    def test_per_primitive_primitive_id(self):
        # Resident Evil Requiem's 1,346 mesh programs: the second header writes the primitive ID (0x35 bit 0) and generic 1 x. Code 133, before the generic values;
        # the flat inputs of the pixel shader are still compared without it. The layer (bit 1) per primitive stays unknown: a red line and no layout
        ctl, code = self.mesh(); code = bytearray(code); code[0x80 + 0x35] = 0x01
        ps = bytearray(0x100); ps[0x18] = 0x02 | 0x08; ps[0x19] = 0x01   # generic 0 x y perspective, generic 1 x flat
        keys = {'m': ('/a', 'ms', ctl, bytes(code)), 'p': ('/a', 'ps', b'', bytes(ps))}
        with contextlib.redirect_stdout(io.StringIO()) as log:
            f = ss.mesh_facts('m', 'ms', ctl, bytes(code), keys, {('m', 'p', 'mesh')})
        self.assertEqual(f['mesh'], [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 133, 8]); self.assertNotIn('[RED]', log.getvalue())
        with contextlib.redirect_stdout(io.StringIO()) as log:
            code[0x80 + 0x35] = 0x03; g = ss.mesh_facts('m', 'ms', ctl, bytes(code), keys, {('m', 'p', 'mesh')})
        self.assertIn('[RED] ms program m', log.getvalue()); self.assertNotIn('mesh', g)

    def test_viewport_mask_per_primitive(self):
        # Final Fantasy VII Rebirth's 306 mesh programs: the second header's byte 0x4f bit 0 (the viewport mask, attribute 0x3a0) is code 134, after the generic values;
        # the flat inputs are compared without it. Bits 1..7 (the second mask, barycentrics) stay unknown: a red line and no layout
        ctl, code = self.mesh(); code = bytearray(code); code[0x80 + 0x4f] = 0x01
        ps = bytearray(0x100); ps[0x18] = 0x02 | 0x08; ps[0x19] = 0x01
        keys = {'m': ('/a', 'ms', ctl, bytes(code)), 'p': ('/a', 'ps', b'', bytes(ps))}
        with contextlib.redirect_stdout(io.StringIO()) as log:
            f = ss.mesh_facts('m', 'ms', ctl, bytes(code), keys, {('m', 'p', 'mesh')})
        self.assertEqual(f['mesh'], [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 8, 134]); self.assertNotIn('[RED]', log.getvalue())
        code[0x80 + 0x36] = 0   # the mask alone (288 of the 306)
        self.assertEqual(ss.mesh_facts('m', 'ms', ctl, bytes(code), {}, set())['mesh'], [128, 64, 256, 0, 1, 2, 3, 4, 5, -1, 134])
        for bad in (0x03, 0x02):
            with self.subTest(byte=bad), contextlib.redirect_stdout(io.StringIO()) as log:
                code[0x80 + 0x4f] = bad; g = ss.mesh_facts('m', 'ms', ctl, bytes(code), {}, set())
            self.assertIn('[RED] ms program m', log.getvalue()); self.assertNotIn('mesh', g)
        with contextlib.redirect_stdout(io.StringIO()) as log:   # per vertex the mask is not known
            code[0x80 + 0x4f] = 0; code[0x4f] = 0x01; g = ss.mesh_facts('m', 'ms', ctl, bytes(code), {}, set())
        self.assertIn('[RED] ms program m', log.getvalue()); self.assertNotIn('mesh', g)

    def test_clip_cull_distances(self):
        # SPH byte 0x48 bit i: distance slot i, a plane after the generics; clip (136 + i) when control +0x90 has bit i, cull (144 + i) when +0x91 has it
        # (Final Fantasy VII Rebirth: 0x48 = 0x80, +0x90 = 0, +0x91 = 0x80; Yoshi and the Mysterious Book: 0x48 = 0x01, +0x90 = 0x01, +0x91 = 0)
        ctl, code = self.mesh(); code = bytearray(code); ctl = bytearray(ctl)
        code[0x80 + 0x36] = 0; struct.pack_into('<I', ctl, 0x64, 0)   # no per-primitive values
        for sph, clip, cull, planes in ((0x80, 0x00, 0x80, [151]), (0x01, 0x01, 0x00, [136]), (0x81, 0x01, 0x80, [136, 151]), (0x01, 0x03, 0x00, [136])):   # (a mask bit without the output: no plane)
            with self.subTest(sph=sph, clip=clip, cull=cull), contextlib.redirect_stdout(io.StringIO()) as log:
                code[0x48] = sph; ctl[0x90] = clip; ctl[0x91] = cull
                f = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
            self.assertEqual(f['mesh'], [128, 64, 256, 0, 1, 2, 3, 4, 5, *planes]); self.assertNotIn('[RED]', log.getvalue())
        for clip, cull, why in ((0x00, 0x00, 'neither'), (0x01, 0x01, 'both')):   # a written slot in neither mask or in both: a red line and no layout
            with self.subTest(why=why), contextlib.redirect_stdout(io.StringIO()) as log:
                code[0x48] = 0x01; ctl[0x90] = clip; ctl[0x91] = cull
                g = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
            self.assertIn(f'is in {why} of the clip mask', log.getvalue()); self.assertNotIn('mesh', g)
        with contextlib.redirect_stdout(io.StringIO()) as log:   # colours (0x46) are still not known
            code[0x48] = 0; code[0x46] = 0x01; g = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertIn('[RED] ms program m', log.getvalue()); self.assertNotIn('mesh', g)

    def test_points_with_point_size(self):
        # Zelda's 2582bd7ea6490d33: output map 0x35 = 0xf8 (point size, then position), control +0x5f = 1 (points): the point size is plane 132, before position
        ctl, code = self.mesh(); code = bytearray(code); ctl = bytearray(ctl)
        code[0x35] = 0xf8; ctl[0x5f] = 1
        f = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertEqual(f['mesh'][:10], [128, 64, 256, 132, 0, 1, 2, 3, 4, 5]); self.assertEqual(f['mesh_topology'], 1)
        with contextlib.redirect_stdout(io.StringIO()) as log:   # lines (2) are not known: a red line and no layout
            ctl[0x5f] = 2; g = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertIn('output topology 2', log.getvalue()); self.assertNotIn('mesh', g)
        with contextlib.redirect_stdout(io.StringIO()) as log:   # the layer (0x35 bit 1) is still an output whose plane is not known
            ctl[0x5f] = 1; code[0x35] = 0xfa; g = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertIn('[RED] ms program m', log.getvalue()); self.assertNotIn('mesh', g)
        with contextlib.redirect_stdout(io.StringIO()) as log:   # a viewport mask beside points, which the translator refuses (MeshShaderInfo.cs): a red line and no layout
            code[0x35] = 0xf8; code[0x80 + 0x4f] = 0x01; g = ss.mesh_facts('m', 'ms', bytes(ctl), bytes(code), {}, set())
        self.assertIn('a point mesh program with a viewport mask', log.getvalue()); self.assertNotIn('mesh', g)


class RuntimeShaders(unittest.TestCase):
    def test_unpaired_control_section_is_reported(self):
        ctl, code = nvn2(stage=7)
        with tempfile.TemporaryDirectory() as t:
            p = Path(t) / 'loose.bin'; p.write_bytes(bytes(0x40) + ctl + code)
            shaders, loose, why = rs.scan((str(p), 'loose.bin'))
        self.assertEqual((shaders, why), ({}, None))
        self.assertEqual(loose, [('loose.bin', 0x40, 7, len(code))])

    def test_switch2mac_key(self):
        ctl, code = nvn2()
        self.assertEqual(rs.s2m_key(ctl + b'tail', code), __import__('hashlib').sha256(ctl + code).hexdigest()[:16])


if __name__ == '__main__':
    unittest.main()
