#!/usr/bin/env python3
"""Ampere ALU and tensor instructions through the offline translator (dmsh_xlate, arch sm86), on registers the translator cannot fold, their result stored to shared memory so
that it is kept: PLOP3 on register signs, HMNMX2 .NAN / .BF16_V2, IMMA and I2I.SAT (from Banana Native #839, MIT: its five Ampere fixes; this file holds the classes for those),
and MUFU.F16's half select.
Needs DMSH_TEST_XLATE (the translator) like the other translator tests."""
import re, sys, unittest
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_dmsh_ampere_mem import EXIT, Translated, inst

STORE = (0x000fe8000000c800, 0x0000080609008388)   # STS.U32 [R9 * 16 + 8], R6 (Mario Kart World f94552a2a2bff505): the sink, R9 the thread index


def waiting(i): return (i[0] | 0x3f << 52, i[1])   # the instruction waits on every scoreboard (control bits 116..121): it reads what an S2R before it wrote
def s2r_tid(rd): return (0x000e260000002100, 0x0000000000007919 | rd << 16)   # S2R Rd, SR_TID.X (Mario Kart World's encoding, write barrier 0)


class Alu(Translated):
    def kept(self, *code, srcs=()):
        """code between S2R R9 (and each register of srcs) = the thread index and the store of R6"""
        pre = b''.join(inst(*s2r_tid(r)) for r in (9, *srcs))
        body = b''.join(inst(*waiting(i)) for i in code)
        return self.translate(pre + body + inst(*waiting(STORE)) + inst(*EXIT), shared=0x1000)


class Plop3Sign(Alu):
    """PLOP3.LUT on register sign bits (0x21f): rejects non-register forms and unverified modifier, Pd1, and lut1 fields."""
    # PLOP3.LUT P0, PT, R19.SIGN, R20.SIGN, R21.SIGN, 0x2, 0x0
    BASE_HI = 0x000fe20000700215
    BASE_LO = 0x000000141300721f
    SEL_P0 = (0x000fc200040000ff, 0x00000001ff067807)

    def test_unverified_fields_are_rejected(self):
        cases = (
            ('bits_16_23', (self.BASE_HI, self.BASE_LO | (0x40 << 16))),
            ('bit_40', (self.BASE_HI, self.BASE_LO | (1 << 40))),
            ('bit_63', (self.BASE_HI, self.BASE_LO | (1 << 63))),
            ('bit_80', (self.BASE_HI | (1 << 16), self.BASE_LO)),
            ('pd1_p1', ((self.BASE_HI & ~(7 << 20)) | (1 << 20), self.BASE_LO)),
            ('bits_87_90', (self.BASE_HI | (1 << 23), self.BASE_LO)),
            ('pd0_pt_with_lut1', (self.BASE_HI | (7 << 17), self.BASE_LO | (0x02 << 16))),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, self.SEL_P0, srcs=(19, 20, 21))
                self.assertIn('PLOP3.SIGN with fields', str(ctx.exception))

    def test_non_register_forms_are_rejected(self):
        for form in (0, 2, 3, 4, 5, 6, 7):
            with self.subTest(form=form):
                lo = (self.BASE_LO & ~(7 << 9)) | (form << 9)
                with self.assertRaises(AssertionError) as ctx:
                    self.kept((self.BASE_HI, lo), self.SEL_P0, srcs=(19, 20, 21))
                self.assertIn('is not implemented', str(ctx.exception))


class CarriesAndModifiers(Alu):
    """Constant inputs the translator folds, the result stored: IADD3's two carry predicates (sum >= 2^32 and sum >= 2 * 2^32, Mesa NAK's OpIAdd3 fold, checked on
    hardware), PLOP3's second table on the sources as they were, POPC / FLO with an immediate whose top bit (63) is no bitwise not, LEA.HI.SX32's sign-extended high
    word and LEA's negated B (~B + 1 with its carry; with .X the bitwise not). Encodings built for the test, each checked with nvdisasm 13.5 (sm_86)"""
    SEL_P0 = (0x000fc200040000ff, 0x00000001ff067807)   # SEL R6, RZ, 0x1, !P0: R6 = P0 ? 1 : 0

    def stored(self, *code):
        m = re.findall(r'\] = (\w+);', self.kept(*code))
        return m[-1] if m else None

    def test_popc_immediate_top_bit_is_no_not(self):
        self.assertEqual(self.stored((0x000fc20000000000, 0x800000ffff067909)), '9u')    # POPC R6, 0x800000ff

    def test_flo_immediate_top_bit_is_no_not(self):
        msl = self.kept((0x000fc200000e0000, 0x800400ffff067900))                         # FLO.U32 R6, 0x800400ff
        self.assertIn('spvFindUMSB(2147746047u)', msl)                                    # 0x800400ff itself, not its bitwise not

    def test_iadd3_carry_of_two_sets_both_predicates(self):
        iadd3 = (0x000fc2000791e9ff, 0xffffffffff077810)                                  # IADD3 R7, P0, P1, -RZ, -0x1, -RZ: 2^32 + 0xffffffff + 2^32
        self.assertEqual(self.stored(iadd3, self.SEL_P0), '1u')

    def test_plop3_second_table_reads_the_old_source(self):
        isetp = (0x000fc20003f42070, 0x000000ffff00720c)                                  # ISETP.EQ.U32.AND P2, PT, RZ, RZ, PT: P2 = true
        plop3 = (0x000fc2000104e070, 0x0000000000f0781c)                                  # PLOP3.LUT P2, P0, P2, PT, PT, 0x0, 0xf0: P2 = false, P0 = the old P2
        self.assertEqual(self.stored(isetp, plop3, self.SEL_P0), '1u')

    def test_lea_hi_sx32_sign_extends(self):
        mov = (0x000fc20000000fff, 0x80000000ff057802)                                    # MOV R5, 0x80000000
        lea = (0x000fc200078f0aff, 0x000000ff05067211)                                    # LEA.HI.SX32 R6, R5, RZ, 0x1: (0xffffffff:R5) >> 31
        self.assertEqual(self.stored(mov, lea), '4294967295u')

    def test_lea_negated_zero_b_carries(self):
        lea = (0x000fc200078000ff, 0x800000ffff067211)                                    # LEA R6, P0, RZ, -RZ, 0x0: ~0 + 1 carries out
        self.assertEqual(self.stored(lea, self.SEL_P0), '1u')

    def test_lea_x_not_b(self):
        lea = (0x000fc200038e04ff, 0x800000ffff067211)                                    # LEA.X R6, RZ, ~RZ, 0x0, PT: 0 + 0xffffffff + 1
        self.assertEqual(self.stored(lea), '0u')


class Hmnmx2Modifiers(Alu):
    """HMNMX2.NAN / .BF16_V2 modifier guards: unsupported .F32 / .XORSIGN, bf16 .FTZ, bf16 .F32 source swizzles,
    and HFMA2.BF16_V2 stay refused while form-4 bf16 immediates with bits 60..61 == 1 and plain f16 HMNMX2 translate."""
    # HMNMX2 R6, R19, R20, PT
    BASE_HI = 0x000fe20003800000
    BASE_LO = 0x0000001413067240
    BF16 = 1 << 21  # bit 85

    def test_unsupported_hmnmx2_modifiers_are_rejected(self):
        cases = (
            ('f16_f32_dst', (self.BASE_HI | (1 << 14), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('f16_xorsign', (self.BASE_HI | (1 << 18), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_f32_dst', (self.BASE_HI | self.BF16 | (1 << 14), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_xorsign', (self.BASE_HI | self.BF16 | (1 << 18), self.BASE_LO), 'HMNMX2 .F32 / .XORSIGN'),
            ('bf16_ftz', (self.BASE_HI | self.BF16 | (1 << 16), self.BASE_LO), 'HMNMX2 .BF16 .FTZ'),
            ('bf16_swizzle_a_f32', (self.BASE_HI | self.BF16 | (1 << 10), self.BASE_LO), 'BF16 .F32 source swizzle'),
            ('bf16_swizzle_b_f32', (self.BASE_HI | self.BF16, self.BASE_LO | (1 << 60)), 'BF16 .F32 source swizzle'),
        )
        for name, op, expected in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19, 20))
                self.assertIn(expected, str(ctx.exception))

    def test_bf16_immediate_bits_60_61_are_not_rejected(self):
        # Form 4 immediate 0x1f800001 has bits 60..61 == 1 and must translate as a bf16 pair (0x00010000 / 0x1f800000), not .F32 swizzle.
        lo = (self.BASE_LO & ~(7 << 9) & ~(0xffffffff << 32)) | (4 << 9) | (0x1f800001 << 32)
        msl = self.kept((self.BASE_HI | self.BF16, lo), srcs=(19,))
        self.assertIn('65536', msl)
        self.assertIn('528482304', msl)

    def test_hfma2_bf16_stays_rejected(self):
        op = (0x000fe20000200006, 0x0000001413067231)  # HFMA2.BF16_V2 R6, R19, R20, R6
        with self.assertRaises(AssertionError) as ctx:
            self.kept(op, srcs=(19, 20, 6))
        self.assertIn('BF16 half pair', str(ctx.exception))

    def test_plain_f16_hmnmx2_emits_no_nan_override(self):
        msl = self.kept((self.BASE_HI, self.BASE_LO), srcs=(19, 20))
        self.assertNotIn('isnan(', msl)
        self.assertNotIn('32767', msl)


class Imma(Alu):
    """IMMA (0x237): rejects unsupported shapes, 4-bit sources, sparse/layout/reserved fields (even with Rd = RZ), and non-register forms."""
    # IMMA.16832.S8.S8 R6, R8.ROW, R12.COL, R16
    BASE_HI = 0x000fe20000405c10
    BASE_LO = 0x0000000c08067237

    def test_unsupported_shapes_and_4bit_sources_are_rejected(self):
        cases = []
        for size in (1, 2, 3, 6, 7):
            hi = (self.BASE_HI & ~((1 << (75 - 64)) | (3 << (85 - 64)))) | ((size & 1) << (75 - 64)) | ((size >> 1) << (85 - 64))
            cases.append((f'size_{size}', (hi, self.BASE_LO)))
        cases.append(('a_4bit', (self.BASE_HI | (1 << (83 - 64)), self.BASE_LO)))
        cases.append(('b_4bit', (self.BASE_HI | (1 << (84 - 64)), self.BASE_LO)))
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('IMMA size', str(ctx.exception))

    def test_unverified_fields_are_rejected(self):
        cases = (
            ('bits_40_63', (self.BASE_HI, self.BASE_LO | (0x08 << 40))),
            ('sparse_bit_72', (self.BASE_HI | (1 << (72 - 64)), self.BASE_LO)),
            ('a_col_bit_73', (self.BASE_HI | (1 << (73 - 64)), self.BASE_LO)),
            ('b_row_bit_74_clear', (self.BASE_HI & ~(1 << (74 - 64)), self.BASE_LO)),
            ('bit_77', (self.BASE_HI | (1 << (77 - 64)), self.BASE_LO)),
            ('bit_79', (self.BASE_HI | (1 << (79 - 64)), self.BASE_LO)),
            ('bit_80', (self.BASE_HI | (1 << (80 - 64)), self.BASE_LO)),
            ('bit_81', (self.BASE_HI | (1 << (81 - 64)), self.BASE_LO)),
            ('bit_87', (self.BASE_HI | (1 << (87 - 64)), self.BASE_LO)),
            ('bit_91', (self.BASE_HI | (1 << (91 - 64)), self.BASE_LO)),
            ('rd_rz_with_sparse', (self.BASE_HI | (1 << (72 - 64)), (self.BASE_LO & ~(0xff << 16)) | (255 << 16))),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('IMMA with fields', str(ctx.exception))

    def test_non_register_forms_are_rejected(self):
        for form in (0, 2, 3, 4, 5, 6, 7):
            with self.subTest(form=form):
                lo = (self.BASE_LO & ~(7 << 9)) | (form << 9)
                with self.assertRaises(AssertionError) as ctx:
                    self.kept((self.BASE_HI, lo), srcs=(8, 9, 10, 11, 12, 13, 16, 17, 18, 19))
                self.assertIn('is not implemented', str(ctx.exception))


class I2iSat(Alu):
    """I2I.<dst>.S32.SAT (0x038): rejects non-B-slot forms and unrecognized modifier fields; allows form-4 negative immediates."""
    CTRL = 0x000fe20000000000

    def test_unsupported_forms_are_rejected(self):
        for form in (0, 2, 3, 7):
            with self.subTest(form=form):
                op = (self.CTRL | (1 << 12), 0x0000001300067038 | (form << 9))
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19,))
                self.assertIn(f'I2I form {form}', str(ctx.exception))

    def test_nonzero_modifier_fields_are_rejected(self):
        cases = (
            ('bits_72_75', (self.CTRL | (1 << 8) | (1 << 12), 0x0000001300067238)),
            ('bits_78_90', (self.CTRL | (1 << 14) | (1 << 12), 0x0000001300067238)),
            ('reg_bit_62', (self.CTRL | (1 << 12), 0x4000001300067238)),
            ('reg_bit_63', (self.CTRL | (1 << 12), 0x8000001300067238)),
            ('cbuf_bit_63', (self.CTRL | (1 << 12), 0x8000000000067a38 | (3 << 54) | (20 << 38))),
            ('ureg_bit_60', (self.CTRL | (1 << 12), 0x1000000400067c38)),
        )
        for name, op in cases:
            with self.subTest(case=name):
                with self.assertRaises(AssertionError) as ctx:
                    self.kept(op, srcs=(19,))
                self.assertIn('I2I with fields', str(ctx.exception))

    def test_negative_immediate_top_bits_are_not_rejected(self):
        # I2I.S8.S32.SAT R6, -1000 (0xfffffc18): bits 60..63 are 0xf and must clamp to -128 (0xffffff80 = 4294967168u).
        op = (self.CTRL | (1 << 12), 0xfffffc1800067838)
        m = re.findall(r'\] = (\w+);', self.kept(op))
        self.assertEqual(m[-1] if m else None, '4294967168u')


class Vote(Alu):
    """VOTEU (0x886) writes the uniform predicate UPd and leaves the lane predicate of that number alone; VOTE (0x806) writes the lane predicate. nvdisasm reads 0x886 as
    VOTEU.ANY UP0, P0 (CuAssembler's sm_86 records) and NAK encodes it with a uniform destination at 81..84. Ocarina of Time's 8692b34b521225be votes P6 into UP4 while P4
    holds "stem 29 is an ancestor": written to P4, every stem of a moving plant added lane 29's vector. From upstream nxnative 95f9a6a9 (MIT)"""
    VOTEU = (0x000fe20000000100, 0x00000000003f7886)   # VOTEU.ANY UP0, P0 (the game's, destination register URZ)
    VOTE = (0x000fe20000000100, 0x0000000000ff7806)    # VOTE.ANY P0, P0 (destination register RZ)
    FSETP = (0x000fca0003f1d000, 0x800000141300720b)   # FSETP.NEU.FTZ.AND P0, PT, R19, -R20, PT: P0 differs across a subgroup
    MOV_P0 = (0x000fe20000000f00, 0x0000001300060202)  # @P0 MOV R6, R19: a lane guard
    UR4_0 = (0x000fe20000000000, 0x0000003f00047c82)   # UMOV UR4, URZ
    UR4_UP0 = (0x000fe20000000000, 0x0000123400040882)   # @UP0 UMOV UR4, 0x1234: a uniform guard
    MOV_UR4 = (0x000fe20000000f00, 0x0000000400067c02)   # MOV R6, UR4

    def test_voteu_writes_the_uniform_predicate(self):
        msl = self.kept(self.FSETP, self.VOTEU, self.UR4_0, self.UR4_UP0, self.MOV_UR4, srcs=(19, 20))
        self.assertIn('simd_any', msl)
        self.assertNotIn('if (false)', msl)   # an unwritten predicate reads false, so the uniform guard never held

    def test_voteu_leaves_the_lane_predicate(self):   # nothing reads UP0: the guards (the store's !P0 too) read the comparison, not the vote
        self.assertNotIn('simd_any', self.kept(self.FSETP, self.VOTEU, self.MOV_P0, srcs=(6, 19, 20)))

    def test_vote_writes_the_lane_predicate(self):
        self.assertIn('simd_any', self.kept(self.FSETP, self.VOTE, self.MOV_P0, srcs=(6, 19, 20)))


class ImadWideCarry(Alu):
    """The carry out of IMAD.WIDE's 64-bit addition (Pd at 81..84): UIMAD.WIDE (0x0a5) writes the uniform predicate UPd and leaves the lane predicate of that number alone;
    IMAD.WIDE (0x025) writes the lane predicate. No game met uses the uniform form's carry: the encodings are built from the fields the translator decodes, form 1
    (0x2a5 / 0x225), a 24, b 32, c 64 (the pair c, c + 1), carry in off. From upstream nxnative 48c1154d (PR 1548, MIT)"""
    R2UR_4 = (0x000fe200000e0000, 0x00000000130473c2)    # R2UR UR4, R19: uniform sources the translator cannot fold
    R2UR_5 = (0x000fe200000e0000, 0x00000000140573c2)    # R2UR UR5, R20
    UIMAD = (0x000fe20007800004, 0x00000005040672a5)     # UIMAD.WIDE.U32 UR6, UP0, UR4, UR5, UR4 (c = UR5:UR4)
    IMAD = (0x000fe20007800013, 0x00000014130a7225)      # IMAD.WIDE.U32 R10, P0, R19, R20, R19 (c = R20:R19)
    UR8_0 = (0x000fe20000000000, 0x0000003f00087c82)     # UMOV UR8, URZ
    UR8_UP0 = (0x000fe20000000000, 0x0000123400080882)   # @UP0 UMOV UR8, 0x1234: a uniform guard
    MOV_UR8 = (0x000fe20000000f00, 0x0000000800067c02)   # MOV R6, UR8
    HIGH = 'mulhi('                                      # the high word of the multiply, which only the carry needs here

    def test_uimad_wide_writes_the_uniform_predicate(self):
        msl = self.kept(self.R2UR_4, self.R2UR_5, self.UIMAD, self.UR8_0, self.UR8_UP0, self.MOV_UR8, srcs=(19, 20))
        self.assertIn(self.HIGH, msl)
        self.assertNotIn('if (false)', msl)

    def test_uimad_wide_leaves_the_lane_predicate(self):   # nothing reads UP0: the guard reads the comparison, and the multiply is dead
        self.assertNotIn(self.HIGH, self.kept(Vote.FSETP, self.R2UR_4, self.R2UR_5, self.UIMAD, Vote.MOV_P0, srcs=(6, 19, 20)))

    def test_imad_wide_writes_the_lane_predicate(self):
        self.assertIn(self.HIGH, self.kept(Vote.FSETP, self.IMAD, Vote.MOV_P0, srcs=(6, 19, 20)))


if __name__ == '__main__':
    unittest.main()


class MufuF16Half(Alu):
    """MUFU.F16's bits 60..61 pick one half of the source (nvdisasm: 0 .H0, 1 .H1), not a half pair's swizzle, where 1 is .F32: the odd values read the high half and the even
    ones the low half. Read as .F32 (the high half's raw 32 bits taken as a float), Pokemon Pokopia's scenery drew dark blue (library e6fc460985c3, docs/reference/shaders.md)."""
    # MUFU.F16.EX2 R6, R19 (opcode 0x308; .F16 = bit 73, the function EX2 = 2 at 74..79)
    HI = 0x000fe20000000a00
    LO = 0x0000001300067308

    def select(self, sel):
        return self.kept((self.HI, self.LO | sel << 60), srcs=(19,))

    def test_odd_selects_read_the_high_half(self):
        self.assertEqual(self.select(1), self.select(3))

    def test_even_selects_read_the_low_half(self):
        self.assertEqual(self.select(0), self.select(2))

    def test_the_halves_differ(self):
        self.assertNotEqual(self.select(0), self.select(1))
