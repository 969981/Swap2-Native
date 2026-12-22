#!/usr/bin/env python3
"""Two Ampere forms through the offline translator (dmsh_xlate, arch sm86), checked on the SPIR-V itself (no other tool):
- SHFL with a constant lane inside the quad (segment mask 0x1C, clamp & 3 == 3) is a quad operation, valid in every lane; any other SHFL keeps the warp shuffle helper.
- BRX: the targets chain into if / else where each but the last has the BRX as its only predecessor, so a switch inside a loop makes no goto flag per target; a target that
  another block falls into is not chained.
The cases are upstream nxnative's (11c9ed57 test_dmsh_quad.py, 3100a2a0 test_dmsh_control_flow.py; MIT). Needs DMSH_TEST_XLATE (the translator) like the other translator tests."""
import json, os, struct, subprocess, tempfile, unittest
from pathlib import Path

SIZE, PT = 16, 7
EXIT = (0x000fea0003800000, 0x000000000000794d)   # hi, lo
WORK = (0x002ea200001ee000, 0x00000c0c030c7593)   # SUATOM.ADD.U32 R12, [R3], R12: cannot be optimized away
OP_CAPABILITY, OP_CONSTANT, OP_ATOMIC_IADD, OP_IEQUAL, OP_SHUFFLE, OP_QUAD_BROADCAST, OP_QUAD_SWAP, CAP_QUAD = 17, 43, 234, 170, 345, 365, 366, 68
IDX, UP, DOWN, BFLY = range(4)


def bits(*fields):
    v = 0
    for lo, width, value in fields: v |= (value & ((1 << width) - 1)) << lo
    return v >> 64 & (1 << 64) - 1, v & (1 << 64) - 1


def branch(opcode, offset, pred=PT, ra=255): return bits((0, 12, opcode), (12, 3, pred), (24, 8, ra), (34, 48, offset // 4), (87, 3, PT))   # offset from the next instruction
def bra(at, to, pred=PT): return branch(0x947, (to - at - 1) * SIZE, pred)
def ldc(rd, ra, offset): return bits((0, 12, 0xb82), (12, 3, PT), (16, 8, rd), (24, 8, ra), (38, 16, offset), (54, 5, 1), (73, 3, 4))   # LDC Rd, c1[Ra + offset]


def shfl(mode, b, c, b_imm=True):   # SHFL R3, P0, R1, b, c
    lo = (0x7f89 if b_imm else 0x7589) | 3 << 16 | 1 << 24 | mode << 58 | (b << 53 if b_imm else b << 32) | c << 40
    return 0x000fe20000000000, lo


QUAD_HEAD = [(0x000e260000002100, 0x0000000000097919), (0x003fe20000000800, 0x00000000ff017984), (0x000fe20000000800, 0x00000400ff027984)]   # S2R R9, SR_TID.X; LDS R1, [0]; LDS R2, [4]
QUAD_TAIL = [(0x000fc200040000ff, 0x00000001ff047807), (0x000fe8000000c800, 0x0000080309007388), (0x000fe8000000c800, 0x00000c0409007388), EXIT]   # SEL R4, RZ, 1, !P0; STS R3; STS R4


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class QuadBrx(unittest.TestCase):
    def translate(self, insts, c1=b'', **extra):
        """→ [(opcode, words after the first)] of the module"""
        with tempfile.TemporaryDirectory(prefix='quad_brx_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(b''.join(struct.pack('<QQ', lo, hi) for hi, lo in insts))
            job = dict(key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[32, 1, 1], shared=512, c1=c1.hex(), nvn2_cs=[0, 0, 3, 0x40, 0])
            (work / 'jobs.json').write_text(json.dumps([{**job, **extra}]))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertTrue(r.returncode == 0 and (work / 'k.spv').exists(), r.stdout + r.stderr)
            b = (work / 'k.spv').read_bytes()
        w = struct.unpack(f'<{len(b) // 4}I', b); i = 5; out = []
        while i < len(w): out.append((w[i] & 0xffff, w[i + 1:i + (w[i] >> 16)])); i += w[i] >> 16
        return out

    def quads(self, m):
        const = {a[1]: a[2] for op, a in m if op == OP_CONSTANT}
        return [(op, const[a[4]]) for op, a in m if op in (OP_QUAD_BROADCAST, OP_QUAD_SWAP)]

    def test_shfl_inside_the_quad(self):
        for mode, b, c, want in ((IDX, 0, 0x1c03, (OP_QUAD_BROADCAST, 0)), (IDX, 3, 0x1c1f, (OP_QUAD_BROADCAST, 3)), (BFLY, 1, 0x1c03, (OP_QUAD_SWAP, 0)),
                                 (BFLY, 2, 0x1c03, (OP_QUAD_SWAP, 1)), (BFLY, 3, 0x1c1f, (OP_QUAD_SWAP, 2))):
            with self.subTest(mode=mode, b=b, c=hex(c)):
                m = self.translate([*QUAD_HEAD, shfl(mode, b, c), *QUAD_TAIL])
                self.assertEqual(self.quads(m), [want])
                self.assertIn((OP_CAPABILITY, (CAP_QUAD,)), m)
                self.assertNotIn(OP_SHUFFLE, [op for op, _ in m])

    def test_other_shfl_keep_the_helper(self):
        for mode, b, c, imm in ((IDX, 4, 0x1c03, True), (IDX, 2, 0x1c03, False), (BFLY, 0, 0x1c03, True), (BFLY, 4, 0x1c03, True), (BFLY, 1, 0x001f, True),
                                (BFLY, 1, 0x0c03, True), (BFLY, 1, 0x1807, True), (BFLY, 1, 0x1c01, True), (UP, 1, 0x1c03, True), (DOWN, 1, 0x1c03, True)):
            with self.subTest(mode=mode, b=b, c=hex(c), imm=imm):
                m = self.translate([*QUAD_HEAD, shfl(mode, b, c, imm), *QUAD_TAIL])
                self.assertEqual(self.quads(m), [])
                self.assertNotIn((OP_CAPABILITY, (CAP_QUAD,)), m)
                self.assertIn(OP_SHUFFLE, [op for op, _ in m])

    def compared(self, m):
        """the jump-table addresses the module compares against"""
        const = {a[1]: a[2] for op, a in m if op == OP_CONSTANT}
        return sorted(const[x] for op, a in m if op == OP_IEQUAL for x in a[2:4] if const.get(x, 0) and const[x] % SIZE == 0)

    def test_switch_in_a_loop_is_chained(self):
        # 0: LDC R1, c1[R2]; 1: BRX R1 to 2, 4 or 6; 2, 4, 6: work (2 and 4 then jump to 7); 7: R12 += 1; 8: P0 = R12 >= 0x100; 9: if (P0) jump to 0; 10: exit
        iadd, isetp = (0x000fc80007ffe0ff, 0x000000010c0c7810), (0x000fda0003f06270, 0x000001000c00780c)
        prog = [ldc(1, 2, 0), branch(0x949, 0, ra=1), WORK, bra(3, 7), WORK, bra(5, 7), WORK, iadd, isetp, bra(9, 0, pred=0), EXIT]
        m = self.translate(prog, struct.pack('<3i', *((t - 2) * SIZE for t in (2, 4, 6))))
        self.assertEqual(sum(op == OP_ATOMIC_IADD for op, _ in m), 3)
        self.assertEqual(self.compared(m), [2 * SIZE, 4 * SIZE])   # every target but the last

    def test_fall_through_target_is_not_chained(self):
        # BRX to 3, 2 or 5; 2 falls into 3: 2 → 3 must be among 3's predecessors, or 3 would check the address on entry and 2 would skip it
        prog = [ldc(1, 2, 0), branch(0x949, 0, ra=1), WORK, WORK, bra(4, 6), WORK, EXIT]
        m = self.translate(prog, struct.pack('<3i', *((t - 2) * SIZE for t in (3, 2, 5))))
        self.assertEqual(sum(op == OP_ATOMIC_IADD for op, _ in m), 3)
        self.assertEqual(self.compared(m), [3 * SIZE, 5 * SIZE])


if __name__ == '__main__':
    unittest.main()
