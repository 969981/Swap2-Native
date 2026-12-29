#!/usr/bin/env python3
"""IPA at an offset (dmsh_xlate, arch sm86, stage ps; InstEmitAmpereMem.cs AIpa): the offset from the pixel centre is in Rb, x in bits 8..12 and y in bits 24..28, each a signed 4-bit
count of 1/16 pixel, as Resident Evil Requiem's 0acba930f6726dfb packs it from its sample location table. The value IPA returns is affine in screen space, so the translator reads it
at the centre and adds its screen derivatives times the offset. Before, the shader was refused ("IPA at an offset"). Needs DMSH_TEST_XLATE like the other translator tests; SPIRV_VAL
(default spirv-val on PATH) validates the modules when present."""
import json, os, shutil, struct, subprocess, tempfile, unittest
from pathlib import Path


def inst(hi, lo): return struct.pack('<QQ', lo, hi)


EXIT = inst(0x000fea0003800000, 0x000000000000794d)
def mov(rd, value): return inst(0x000fc60000000f00, value << 32 | rd << 16 | 0x7802)   # MOV Rd, imm32
def ipa_w(rd, rb, offset):   # IPA Rd, a[0x7c] (position w), at the offset in Rb (sample location 2) or at the default location; the encoding of 0acba930f6726dfb at 0x190
    return inst(0x000e2200000e001f | (2 << 12 if offset else 0), 0x0000000000007326 | rd << 16 | (rb if offset else 0xff) << 32)


def sph():
    """a pixel shader's 0x80-byte SPH: type 2, version 3, stage 5 (fragment), no generic inputs; RT0 RGBA written"""
    w = [0] * 32
    w[0] = 2 | 3 << 5 | 5 << 10
    w[18] = 0xf
    return struct.pack('<32I', *w)


OP_CONSTANT, DERIVATIVES = 43, set(range(207, 216))   # OpDPdx .. OpFwidthCoarse
VAL = os.environ.get('SPIRV_VAL') or shutil.which('spirv-val')


def ops(spv):
    w = struct.unpack(f'<{len(spv) // 4}I', spv); out, i = [], 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        out.append((op, w[i + 1:i + n])); i += n
    return out


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class IpaAtAnOffset(unittest.TestCase):
    def translate(self, offset):
        # R4 = x 4/16, y -8/16 (nibbles 0x4 at bits 8..12 and 0x8 at bits 24..28); R0 = IPA w; R1..R3 = 0; RT0 = R0..R3
        code = sph() + mov(4, 0x08000400) + ipa_w(0, 4, offset) + b''.join(mov(r, 0) for r in (1, 2, 3)) + EXIT
        with tempfile.TemporaryDirectory(prefix='ipa_offset_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(code)
            j = dict(key='k', stage='ps', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={'0': 'float'}, debug=False, reduced=True,
                     subgroup_size=64, ssbo_align=64, gs_passthrough=False)
            (work / 'jobs.json').write_text(json.dumps([j]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((work / 'k.spv').exists(), r.stdout + r.stderr + (work / 'k.res.json').read_text() if (work / 'k.res.json').exists() else '')
            if VAL:
                v = subprocess.run([VAL, '--target-env', 'vulkan1.3', str(work / 'k.spv')], capture_output=True, text=True)
                self.assertEqual(v.returncode, 0, v.stdout + v.stderr)
            return ops((work / 'k.spv').read_bytes())

    def test_offset_adds_the_derivatives(self):
        o = self.translate(offset=True)
        self.assertGreaterEqual(sum(1 for op, _ in o if op in DERIVATIVES), 2, 'ddx and ddy of the value read at the centre')
        consts = {a[-1] for op, a in o if op == OP_CONSTANT and a}
        self.assertIn(struct.unpack('<I', struct.pack('<f', 1 / 16))[0], consts, 'the nibbles scaled to 1/16 pixel')

    def test_default_location_has_no_derivatives(self):
        self.assertFalse([op for op, _ in self.translate(offset=False) if op in DERIVATIVES])


if __name__ == '__main__':
    unittest.main()
