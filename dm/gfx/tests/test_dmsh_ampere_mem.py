#!/usr/bin/env python3
"""Ampere instructions through the offline translator (dmsh_xlate, arch sm86): SUATOM (0x593), the image atomic Donkey Kong Bananza's agl technique compute shaders (agl_technique_pfx) take an
append counter with; SURED (0x59f), its form without a result, and UP2UR with a mask other than 1
(Mario Kart World 1.8.0); shared memory's scaled address, IMAD.HI and ATOMS.CAS (upstream seedds/nxnative: Fire Emblem Fortune's Weave, Pokémon Pokopia); and the instructions tested on the atomic's result below. Needs DMSH_TEST_XLATE (the translator) like the other translator tests."""
import json, os, re, struct, subprocess, sys, tempfile, unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / 'tools'
EXIT = (0x000fea0003800000, 0x000000000000794d)   # hi, lo: EXIT
# SUATOM.ADD.U32 R12, [R3], R12 on the 1D image whose handle is word 12 of c0 (AMapC0: image slot 1), as the game encodes it but unpredicated (PT)
SUATOM = (0x002ea200001ee000, 0x00000c0c030c7593)
# SURED.ADD.U32 [R4], R0 on the 2D image whose handle is word 12 of c0, Mario Kart World 1.8.0's compute ab77eaee44cfef88 as it encodes it
SURED = (0x000fe2000010e000, 0x60000c000400759f)
# UP2UR UR6, URZ, 0x40 (UP6 at bit 6), as Mario Kart World 1.8.0's pixel shaders encode it
UP2UR = (0x000fe20008000000, 0x000000403f067883)


def inst(hi, lo): return struct.pack('<QQ', lo, hi)


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class Translated(unittest.TestCase):
    def translate(self, code, **extra):
        with tempfile.TemporaryDirectory(prefix='ampere_mem_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(code)
            # c0 layout (QueryAmpereComputeC0Layout): no uniform or storage buffers, 3 texture handles from 0x10, image handles from 0x28 (word 12 = image slot 1), 0x40 bytes
            job = [dict(key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[32, 1, 1], debug=True, nvn2_cs=[0, 0, 3, 0x40, 0], **extra)]
            (work / 'jobs.json').write_text(json.dumps(job))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertTrue((work / 'k.spv').exists(), r.stdout + r.stderr)
            self.res = json.loads((work / 'k.res.json').read_text())
            sys.path.insert(0, str(TOOLS)); import dmsh_geometry
            dmsh_geometry.flatten_sets(work / 'k.spv')
            r = subprocess.run([str(TOOLS / 'spirv_cross_bin/spirv-cross'), '--msl', '--msl-version', '20300', '--msl-argument-buffers', '--msl-texture-buffer-native',
                                str(work / 'k.spv')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return r.stdout


class GuardedHandles(Translated):
    """A bindless handle a phi gives, read under the guard of one of the phi's sources (Utils.cs BlockConditionsMatch, BindlessElimination.cs TryTableHandle). After upstream nxnative 173427ea and
    4a0551e4 (MIT)"""
    # A handle built under a guard from two words of the game's uniform buffer, read under a guard the translator cannot tie to it, so that a phi reaches the read with the first word and what the
    # register held before: Unreal Engine 5.4's single-layer water and a global pixel shader in Yoshi and the Mysterious Book. The read was deleted. Each ends in the result's atomic add, so it stays
    def test_handle_under_a_uniform_vote_of_the_reads_guard(self):
        # P0 = c4[0x14] test; UR8 = c3[0x60]; UR4 = c3[0x50]; UP0 = vote.all(P0); if (!UP0) UR4 |= UR8; TEX.!P0 through UR4
        code = [(0x000fe20003f05070, 0x01000500ff007a0c), (0x000fe20000000800, 0x00c0180000087ab9), (0x000fe20000000800, 0x00c0140000047ab9), (0x000fe40000000000, 0x00000000003f7886),
                (0x000fe2000f8efc3f, 0x0000000408048292), (0x000f42000c9e0f16, 0xb000042420188f60), (0x020ea200001ee000, 0x00000c16030c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertIn('.sample(', msl)
        self.assertIn('cp_t_cb262147_10050018', msl)   # words 0x18 (c3[0x60]) and 0x14 (c3[0x50]), bank 3 twice

    def test_handle_under_a_guard_the_reads_guard_implies(self):
        # P4 and P1 from comparisons; P5 = P4 && !P1; if (P4) R16 = c3[0x28]; if (P4) R16 |= c3[0x70]; TEX.P5 through R16
        code = [(0x040fe20003f85070, 0x000000070800780c), (0x000fc40003f25070, 0x000000040800780c), (0x000fe40000fa8170, 0x000000000000781c), (0x000fc60000000f00, 0x00c00a0000104a02),
                (0x000fc600078efcff, 0x00c01c0010104a12), (0x00014200049e03ff, 0x380000100e125361), (0x020ea200001ee000, 0x00000c12030c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertIn('.sample(', msl)
        self.assertIn('cp_t_cb262147_1007000A', msl)

    def test_handle_with_only_its_first_word_under_a_guard(self):
        # R16 = c3[0x28] under P4; R16 |= c3[0x70]; TEX through R16: Yoshi's two vertex shaders of this form
        code = [(0x040fe20003f85070, 0x000000070800780c), (0x000fc60000000f00, 0x00c00a0000104a02), (0x000fc600078efcff, 0x00c01c0010107a12), (0x00014200049e03ff, 0x380000100e127361),
                (0x020ea200001ee000, 0x00000c12030c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertIn('.sample(', msl)
        self.assertIn('cp_t_cb262147_1007000A', msl)

    def test_first_word_of_a_handle_is_not_read_as_a_handle_of_its_own(self):
        # As above in the driver's c2, where a word alone can be a handle: one read, through both words
        code = [(0x040fe20003f85070, 0x000000070800780c), (0x000fc40003f25070, 0x000000040800780c), (0x000fe40000fa8170, 0x000000000000781c), (0x000fc60000000f00, 0x00800a0000104a02),
                (0x000fc600078efcff, 0x00801c0010104a12), (0x00014200049e03ff, 0x380000100e125361), (0x020ea200001ee000, 0x00000c12030c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertEqual(msl.count('.sample('), 1)
        self.assertRegex(msl, r'_1007000A\b')

    def test_gather_through_a_register_past_a_branch_on_the_guard(self):
        # P6 from a test; if (P6) R49 = c3[0x18]; if (P6) R49 |= c3[0x68]; BRA.!P6 past the read; TLD4 through R49, the first of the second source block (.SCR)
        code = [(0x000fe20003fc5070, 0x01000500ff007a0c), (0x000fe20000000f00, 0x00c0060000316a02), (0x000fe200078efcff, 0x00c01a0031316a12), (0x000fea0003800000, 0x000000200000e947),
                (0x000f4200001e0f0c, 0x38000031020e7364), (0x020ea200001ee000, 0x00000c0c030c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertIn('.gather(', msl)
        self.assertIn('cp_t_cb262147_10068006', msl)
        self.assertFalse(any('Bindless handle' in n for n in self.res['notes']), self.res['notes'])

    def test_bra_not_guard_and_nested_dominator_resolve_statically(self):
        # Resident Evil Village 72fcce04571d9973: R49 holds a push-constant float c[24][0x1c] on the untaken path; under P6 it loads
        # c[2][0x1b0] (separate texture slot 137) and ORs constant sampler 0x104, then BRA.!P6 guards the texture read (both directly
        # and inside a nested P0 guard). Utils.FindLastOperation must match the BitwiseNot branch polarity and walk dominators so
        # TryConvertBindless resolves the single static binding without synthesizing an unresolvable cb65560 push-constant texture.
        mov_r49_c24 = (0x000fe20000000f00, (24 << 54) | (7 << 40) | (49 << 16) | 0x7a02)
        isetp_p6 = (0x000fe20003fc5070, 0x01000500ff007a0c)
        isetp_p0 = (0x000fda0003f06070, 0x00c0060005007a0c)
        mov_r49_c2_p6 = (0x000fe20000000f00, (2 << 54) | (0x6c << 40) | (49 << 16) | 0x6a02)
        or_r49_samp_p6 = (0x000fe200078efcff, (0x10400000 << 32) | (49 << 24) | (49 << 16) | 0x6812)
        bra_not_p6_2 = (0x000fea0003800000, 0x000000200000e947)
        bra_not_p6_3 = (0x000fea0003800000, 0x000000300000e947)
        tld4_pt = (0x000f4200001e0f0c, 0x38000031020e7364)
        tld4_p0 = (0x000f4200001e0f0c, 0x38000031020e0364)
        use = (0x020ea200001ee000, 0x00000c0c030c7593)

        for label, code in (
            ('direct_bra_not', (mov_r49_c24, isetp_p6, mov_r49_c2_p6, or_r49_samp_p6, bra_not_p6_2, tld4_pt, use, EXIT)),
            ('nested_under_bra_not', (mov_r49_c24, isetp_p6, mov_r49_c2_p6, or_r49_samp_p6, bra_not_p6_3, isetp_p0, tld4_p0, use, EXIT)),
        ):
            with self.subTest(label=label):
                msl = self.translate(b''.join(inst(*c) for c in code))
                self.assertEqual(msl.count('.gather('), 1)
                self.assertIn('cp_t_cb65538_3041006C', msl)
                self.assertNotIn('cb65560', msl)
                self.assertFalse(any('Bindless handle' in n for n in self.res['notes']), self.res['notes'])

    def test_try_table_handle_ignores_non_handle_cbuf_banks(self):
        # When guards genuinely differ so TryTableHandle runs on a phi carrying c[24][0x1c] alongside c[2][0x1b0] | 0x10400000,
        # TryTableHandle must ignore non-handle banks (c[0], c[1], c[24]) and resolve only the valid c[2] texture handle.
        mov_r49_c24 = (0x000fe20000000f00, (24 << 54) | (7 << 40) | (49 << 16) | 0x7a02)
        isetp_p6 = (0x000fe20003fc5070, 0x01000500ff007a0c)
        isetp_p0 = (0x000fda0003f06070, 0x00c0060005007a0c)
        mov_r49_c2_p6 = (0x000fe20000000f00, (2 << 54) | (0x6c << 40) | (49 << 16) | 0x6a02)
        or_r49_samp_p6 = (0x000fe200078efcff, (0x10400000 << 32) | (49 << 24) | (49 << 16) | 0x6812)
        tld4_p0 = (0x000f4200001e0f0c, 0x38000031020e0364)
        use = (0x020ea200001ee000, 0x00000c0c030c7593)

        msl = self.translate(b''.join(inst(*c) for c in (mov_r49_c24, isetp_p6, isetp_p0, mov_r49_c2_p6, or_r49_samp_p6, tld4_p0, use, EXIT)))
        self.assertEqual(msl.count('.gather('), 1)
        self.assertIn('cp_t_cb65538_3041006C', msl)
        self.assertNotIn('cb65560', msl)
        self.assertTrue(any('Bindless handle taken from the one constant buffer handle' in n for n in self.res['notes']), self.res['notes'])

    def test_outer_guard_default_not_matched_past_inner_override(self):
        # Resident Evil Requiem #4213: an outer guarded block (past BRA.!P6) initializes R49 to handle A (c[2][0x1b0]),
        # then an inner @P0 branch overrides R49 with handle B (c[2][0x1b8]) before a downstream read still inside the outer
        # block. Ssa.InsertPhi records the outer defining block (def.Block) in the inner phi; Utils.BlockConditionsMatch must
        # not match a dominating outer block against itself and discard the inner override.
        isetp_p6 = (0x000fe20003fc5070, 0x01000500ff007a0c)
        isetp_p0 = (0x000fda0003f06070, 0x00c0060005007a0c)
        bra_not_p6_7 = (0x000fea0003800000, 0x000000700000e947)
        mov_r49_a = (0x000fe20000000f00, (2 << 54) | (0x6c << 40) | (49 << 16) | 0x7a02)
        or_r49_samp = (0x000fe200078efcff, (0x10400000 << 32) | (49 << 24) | (49 << 16) | 0x7812)
        mov_r49_b_p0 = (0x000fe20000000f00, (2 << 54) | (0x6e << 40) | (49 << 16) | 0x0a02)
        or_r49_samp_p0 = (0x000fe200078efcff, (0x10400000 << 32) | (49 << 24) | (49 << 16) | 0x0812)
        tld4_pt = (0x000f4200001e0f0c, 0x38000031020e7364)
        use = (0x020ea200001ee000, 0x00000c0c030c7593)

        msl = self.translate(b''.join(inst(*c) for c in (
            isetp_p6, bra_not_p6_7, mov_r49_a, or_r49_samp, isetp_p0, mov_r49_b_p0, or_r49_samp_p0, tld4_pt, use, EXIT)))
        self.assertEqual(msl.count('.gather('), 2)
        self.assertIn('cp_t_cb65538_3041006C', msl)
        self.assertIn('cp_t_cb65538_3041006E', msl)

    def test_matched_arm_not_selected_past_nested_override(self):
        # Under BRA.!P6 (a non-dominating arm), R49 is set to handle A (c[2][0x1b0]) and then a nested BRA.!P0 arm inside
        # that branch overrides R49 to handle B (c[2][0x1b8]) before merging at the same phi. A later BRA.!P6 read must not
        # collapse the phi to handle A alone because the P6 arm can reach the competing P0 override before the merge.
        mov_r49_c24 = (0x000fe20000000f00, (24 << 54) | (7 << 40) | (49 << 16) | 0x7a02)
        isetp_p6 = (0x000fe20003fc5070, 0x01000500ff007a0c)
        isetp_p0 = (0x000fda0003f06070, 0x00c0060005007a0c)
        bra_not_p6_5 = (0x000fea0003800000, 0x000000500000e947)
        mov_r49_a = (0x000fe20000000f00, (2 << 54) | (0x6c << 40) | (49 << 16) | 0x7a02)
        or_r49_samp = (0x000fe200078efcff, (0x10400000 << 32) | (49 << 24) | (49 << 16) | 0x7812)
        bra_not_p0_2 = (0x000fea0003800000, 0x0000002000008947)
        mov_r49_b = (0x000fe20000000f00, (2 << 54) | (0x6e << 40) | (49 << 16) | 0x7a02)
        bra_not_p6_2 = (0x000fea0003800000, 0x000000200000e947)
        tld4_pt = (0x000f4200001e0f0c, 0x38000031020e7364)
        use = (0x020ea200001ee000, 0x00000c0c030c7593)

        msl = self.translate(b''.join(inst(*c) for c in (
            mov_r49_c24, isetp_p6, isetp_p0, bra_not_p6_5, mov_r49_a, or_r49_samp, bra_not_p0_2, mov_r49_b, or_r49_samp,
            bra_not_p6_2, tld4_pt, use, EXIT)))
        self.assertEqual(msl.count('.gather('), 2)
        self.assertIn('cp_t_cb65538_3041006C', msl)
        self.assertIn('cp_t_cb65538_3041006E', msl)
        self.assertNotIn('cb65560', msl)


class HandlesFromGameMemory(Translated):
    """A bindless handle read from global memory (BindlessElimination.cs GenerateBindlessAccess): Resident Evil Requiem's material pixel shaders read each texture ID from the game's
    buffers, through the memory pool table, and OR a sampler word onto it; the read was deleted and its result 0 (a black base colour)"""
    # LDG.E R124, [R4.64] (Resident Evil Requiem's encoding, register changed); TEX bindless R12 through R124 (its 0x36d, result register changed); the result's atomic add keeps it
    CODE = [(0x000ea2000c1eab00, 0x00000004047c7981), (0x000f4400001e0e77, 0x2800007c0e0c736d), (0x020ea200001ee000, 0x00000c0c030c7593), EXIT]

    def test_a_sampled_texture_indexes_the_pool(self):
        msl = self.translate(b''.join(inst(*c) for c in self.CODE))
        self.assertIn('.sample(', msl)
        self.assertNotIn('Failed to find handle source', json.dumps(self.res))


class GuardedLoads(Translated):
    """A guarded global load whose destination is its address register. After upstream nxnative 9507c221 (MIT)"""
    def test_the_address_is_read_before_the_false_guards_zero(self):
        # R5 = c4[0]; R5 <<= 4; UR4 = c3[0x10]; P0 = R5 >= c3[0x18]; LDG.!P0 R5, [R5 + UR4], Unreal Engine 5.4's bounds-checked read of its scene data: with R5 zeroed first it read at the
        # table's start, every instance with the first one's data. The last instruction waits for the load's barrier and adds its result atomically, so the load stays
        code = [(0x000fe20000000f00, 0x0100000000057a02), (0x000fe400000006ff, 0x0000000405057819), (0x000fe20000000a00, 0x00c0040000047ab9), (0x000fda0003f06070, 0x00c0060005007a0c),
                (0x000ea200081e890f, 0x0000000405057981), (0x004ea200001ee000, 0x00000c05050c7593), EXIT]
        msl = self.translate(b''.join(inst(*c) for c in code))
        self.assertEqual([(s['cb_slot'], s['cb_offset'] * 4) for s in self.res['sbufs']], [(3, 0x10)])
        shifted = re.search(r'(\w+) = [^;]*cp_c4\)\._m0\[0\]\.x[^;]*<< [^;]*4', msl).group(1)
        index = re.search(r'cp_s\w*\)\._m0\[(?:int\()?(\w+)', msl).group(1)
        if index.startswith('_') and index != shifted: self.assertRegex(msl, rf'{index} = [^;]*\b{shifted}\b')   # the word read depends on R5
        else: self.assertEqual(index, shifted)


class LocalMemory(Translated):
    """The compute job's lmem (dmsh_ampere.compute_local_memory: control +0x68) sizes the local memory array. After upstream nxnative 14decbda (MIT)"""
    # R3 = c4[0]; STL [RZ], R3; LDL R4, [RZ]; the atomic keeps R4 live
    CODE = b''.join(inst(*c) for c in ((0x000fe20000000f00, 0x0100000000037a02), (0x000fe2000000083f, 0x00000003ff007387), (0x000fe20000000800, 0x0000003fff047983),
                                       (0x002ea200001ee000, 0x00000c04030c7593), EXIT))

    def words(self, **job):
        m = re.search(r'spvUnsafeArray<uint, (\d+)>|uint local_memory\w*\[(\d+)\]', self.translate(self.CODE, **job))
        assert m; return int(m.group(1) or m.group(2))

    def test_the_size_of_the_job(self):
        self.assertEqual(self.words(lmem=80), 20)
        self.assertEqual(self.words(lmem=30256), 7564)   # Yoshi and the Mysterious Book's largest

    def test_no_size_keeps_the_default(self): self.assertEqual((self.words(), self.words(lmem=0)), (1024, 1024))

    def test_control_section_field(self):
        sys.path.insert(0, str(TOOLS)); import dmsh_ampere
        ctl = bytearray(0xe0); self.assertEqual(dmsh_ampere.compute_local_memory(bytes(ctl)), 0)
        struct.pack_into('<I', ctl, 0x68, 4752); self.assertEqual(dmsh_ampere.compute_local_memory(bytes(ctl)), 4752)
        self.assertEqual(dmsh_ampere.compute_local_memory(bytes(0x68)), 0)


class GatherOffsets(Translated):
    def test_runtime_per_texel_offsets_move_the_coordinates(self):
        # MOV R16, c4[0]; MOV R17, c4[4]; TLD4.PTP R24, R6, R16. The atomic keeps a gather result live.
        load0 = (0x000fe20000000f00, 0x0100000000107a02)
        load1 = (0x000fe20000000f00, 0x0100010000117a02)
        gather = (0x000f4600001e2f0e, 0x3000041006189b63)
        # The depth-compare form has a third source in its second block, R18.
        reference = (0x000fe20000000f00, 0x3f00000000127802)
        gather_compare = (0x000f4600001e6f0e, 0x2000041006189b63)
        use = (0x020ea200001ee000, 0x00000c18030c7593)
        for call, body in (('.gather(', (gather,)), ('.gather_compare(', (reference, gather_compare))):
            with self.subTest(call=call):
                msl = self.translate(b''.join(inst(*op) for op in (load0, load1, *body, use, EXIT)))
                self.assertIn('.get_width()', msl)
                self.assertIn('.get_height()', msl)
                self.assertEqual(msl.count(call), 4)
                for line in msl.splitlines():
                    if call in line:
                        self.assertNotRegex(line, r', int2\((?!0\))')


class Suatom(Translated):
    def test_add_u32_on_a_1d_image(self):
        msl = self.translate(inst(*SUATOM) + inst(*EXIT))
        self.assertIn('atomic_fetch_add', msl)   # native (the build's options) or through spirv-cross's buffer alias (these defaults)
        self.assertIn('cp_i_tcb_4A_r32ui', msl)   # image slot 1 (c2 0x128), a 32-bit unsigned image

    def test_result_kept(self):   # the old value is the shader's (it shuffles it to the warp): the atomic's result is used, not discarded
        msl = self.translate(inst(*SUATOM) + inst(*EXIT))
        self.assertRegex(msl, r'uint \w+ = [^;]*atomic_fetch_add')

    def test_sured_add_u32_on_a_2d_image(self):
        msl = self.translate(inst(*SURED) + inst(*EXIT))
        self.assertIn('atomic_fetch_add', msl)
        self.assertIn('cp_i_tcb_4A_r32ui', msl)   # image slot 1, a 32-bit unsigned image

    def test_up2ur_mask(self):   # translates (it threw "UP2UR with a merge source or another mask" before)
        self.translate(inst(*UP2UR) + inst(*EXIT))


class BarrierMoves(Translated):
    """BMOV around warp shuffles (Hyrule Warriors: Age of Imprisonment's pixel shaders 02e49c189b769074 and 49241cf469c76830): convergence barrier B15 to and
    from R26, in the game's encodings. Per thread they do nothing, as the barriers they save do"""
    SAVE = (0x000fe20000000000, 0x000000001a0f7f55)      # +0x25c0
    RESTORE = (0x000fe40000100000, 0x000000001a0f7f56)   # +0x25d0
    RESTORE_PLAIN = (0x000fe40000000000, 0x000000001a0f7f56)

    def test_no_effect_on_the_shader(self):
        plain = self.translate(inst(*SUATOM) + inst(*EXIT))
        moved = self.translate(inst(*self.SAVE) + inst(*self.RESTORE) + inst(*SUATOM) + inst(*self.RESTORE_PLAIN) + inst(*EXIT))
        self.assertEqual(moved, plain)


class LdcIndexedBank(Translated):
    """LDC.64 .IS (address mode 2): the bank is the instruction's plus Ra's upper half, the offset Ra's lower half (Hyrule Warriors: Age of Imprisonment's
    vertex shader cc679c7b4d3e703c reads its c1 quad corners at (vertex index % 5) * 8 + 0x10000 this way). Here LDC.64.IS R12, c[0][R3] feeds the atomic"""
    LDC_IS = (0x000e620000008a00, 0x00000000030c7b82)   # the game's control bits, size and mode; Rd R12, Ra R3

    def test_reads_the_bank_chosen_at_run_time(self):
        msl = self.translate(inst(*self.LDC_IS) + inst(*SUATOM) + inst(*EXIT))
        self.assertIn('cp_c1)._m0[', msl)   # the shader's own constant segment is one of the banks it may name
        self.assertRegex(msl, r'>> 16u|>> uint\(16\)|>> 16')   # the bank from Ra's upper half
        self.assertRegex(msl, r'& 65535\b')                     # the offset from its lower half
        self.assertRegex(msl, r'== 1;')                          # selected among the banks by its value
        self.assertNotIn('cp_c0)._m0[', msl)   # never the driver segment at a run-time index, which the host cannot fill (here the instruction's own bank)


def mov(rd, value):   # MOV Rd, imm32: values the tests can see in the output
    return inst(0x000fc60000000f00, value << 32 | rd << 16 | 0x7802)


def sts(offset, rb):   # STS.U32 [RZ + offset], Rb: keeps its result
    return inst(0x000fe80000000800, offset << 40 | rb << 32 | 0xff << 24 | 0x7388)


class Shared(Translated):
    """Fire Emblem Fortune's Weave's Lighting compute shaders: the exposure histogram and its 64-bit average, in the game's own encodings"""
    STS_SCALED_4 = 0x000fe80000004800, 0x0000000302027388   # STS.U32 [R2 * 4], R3 (6d0f6db3f0d396a3 +0x80 with a value): R2 counts words. Read unscaled, bin b came back at about 4b
    STS_SCALED_8 = 0x000fe80000008a00, 0x0000000302027388   # STS.U64 [R2 * 8], R3:R4 (d5bc99ffd183fa20 +0xa0)
    STS_BYTES = 0x000fe80000000800, 0x0000000302027388      # STS.U32 [R2], R3: a byte address
    IMAD_HI = 0x000fc80007820008, 0x0000000b07087227        # IMAD.HI R8, R7, R11, {R9:R8} (08faccfa2eaa7e01 +0xa80)
    ATOMS_CAS = 0x000e640001800001, 0x00000400ff01738d      # ATOMS.CAS R1, [RZ + 4], R0, R1 (f4aa178bc67c9793 +0x200)

    def msl(self, *code):
        msl = self.translate(b''.join(code) + inst(*EXIT), shared=0x400)
        return msl[msl.index('kernel void'):]

    def test_a_32_bit_access_scales_its_register_by_4(self):   # Element 3, not byte 3 (which is element 0)
        self.assertIn('[3] = 77u', self.msl(mov(2, 3), mov(3, 77), inst(*self.STS_SCALED_4)))

    def test_a_64_bit_access_scales_its_register_by_8(self):   # Element 3 of 8 bytes, word 6
        msl = self.msl(mov(2, 3), mov(3, 77), mov(4, 88), inst(*self.STS_SCALED_8))
        self.assertIn('[6] = 77u', msl)
        self.assertIn('[7] = 88u', msl)

    def test_no_scale_keeps_the_byte_address(self):   # Byte 12 is word 3
        self.assertIn('[3] = 77u', self.msl(mov(2, 12), mov(3, 77), inst(*self.STS_BYTES)))

    def test_imad_hi_adds_the_pair_to_the_whole_product(self):   # Without the upper word and the low word's carry, the shader's 64-bit division gave 893011 for 218
        # 0xffffffff * 1 + {4000:1}: the low word carries, so the result is the product's high word + 4000 + 1 (these constants fold down to that sum)
        msl = self.msl(mov(7, 0xffffffff), mov(11, 1), mov(8, 1), mov(9, 4000), inst(*self.IMAD_HI), sts(0x20, 8))
        self.assertIn('._m1', msl)
        self.assertRegex(msl, r'\+ 4000\b')
        self.assertRegex(msl, r'\+ 1\b')

    # 08faccfa2eaa7e01: ISETP.GE P0, R2, 0x20 sets the carry, then IMAD.X adds it. Dropped, the shader's 64-bit division gave 2 for 340 / 1
    ISETP_P0 = 0x000fe20003f06070, 0x000000200200780c
    IMAD_X = 0x000fe400000e0605, 0x000000ffff057224       # IMAD.X R5, RZ, RZ, R5 + P0 (+0xc10)
    IMAD_X_NEG = 0x000fe400000e0e07, 0x000000ffff067224   # IMAD.X R6, RZ, RZ, -R7 + P0 (+0xb20): with .X a negated addend is its bitwise not

    def test_imad_x_adds_its_carry(self):
        self.assertIn('[8] = 101u', self.msl(mov(2, 0x40), mov(5, 100), inst(*self.ISETP_P0), inst(*self.IMAD_X), sts(0x20, 5)))

    def test_imad_x_without_the_carry_adds_nothing(self):
        self.assertIn('[8] = 100u', self.msl(mov(2, 1), mov(5, 100), inst(*self.ISETP_P0), inst(*self.IMAD_X), sts(0x20, 5)))

    def test_imad_x_negates_by_bitwise_not(self):   # ~100 + 1 is -100; a two's complement negation would give -99
        self.assertIn('[8] = 4294967196u', self.msl(mov(2, 0x40), mov(7, 100), inst(*self.ISETP_P0), inst(*self.IMAD_X_NEG), sts(0x20, 6)))

    def test_atoms_cas_takes_its_expected_value_from_rb_and_its_new_value_from_rc(self):
        msl = self.msl(mov(0, 5), mov(1, 9), inst(*self.ATOMS_CAS), sts(0x20, 1))
        self.assertIn('atomic_compare_exchange', msl)
        self.assertRegex(msl, r'= 5u;')
        self.assertRegex(msl, r', 9u,')

    # 3,312 of Pokemon Pokopia's shared accesses have stride 3, on 4, 8 and 16 bytes alike (cs_rdb 990's STS.U32 [R2 * 16]): the field is a scale, not the access size
    STS_SCALED_16 = 0x0001e4000000c800, 0x0000000302027388

    def test_stride_3_scales_its_register_by_16(self):   # Element 3 of 16 bytes, word 12
        self.assertIn('[12] = 77u', self.msl(mov(2, 3), mov(3, 77), inst(*self.STS_SCALED_16)))

    # LDSM keeps its mode at 78..79, where LDS has its stride: 1 is a transposed read (MT88), not a scale. Donkey Kong Bananza's upscaler 7629d857a0a93833 +0x1ce0, on R3: scaled, its picture was garbage
    LDSM_MT88 = 0x000fe20000004200, 0x000000000314783b   # LDSM.16.MT88.4 R20, [R3], with no write barrier for the store to wait on

    def test_ldsm_mode_is_not_a_scale(self):
        msl = self.msl(mov(3, 0x40), inst(*self.LDSM_MT88), sts(0x20, 20))
        self.assertIn('spvSubgroupShuffle(8.96831', msl)   # the address 0x40 as a float's bits; scaled, it would be 0x100 (3.5873e-43)


class Pokopia(Translated):
    """Pokemon Pokopia's encodings, on the register the atomic reads: F2FP.MERGE_C (22,886 shaders), F2I from a half (1,067), MEMBAR with ERRBAR (144)"""
    MERGE_FIRST = (0x000fe200000040ff, 0x00c00600ff0c7a3e)   # F2FP.MERGE_C R12, RZ, c[3][word 6], RZ
    MERGE_SECOND = (0x000fe4000000400c, 0x00c00500ff0c7a3e)   # F2FP.MERGE_C R12, RZ, c[3][word 5], R12
    F2I_LOW = (0x000fe2000010f100, 0x0000000c000c7305)   # F2I.S32.F16.TRUNC R12, R12.H0
    F2I_HIGH = (0x000fe2000010f100, 0x1000000c000c7305)   # F2I.S32.F16.TRUNC R12, R12.H1
    # TLD.1D.LZ R12, R12, texture slot 0 (c0 word 4): 80,220 shaders, KTGL's light and decal lists in texture buffers. The game's words set a write barrier its next instructions wait on;
    # this one sets none, so the atomic sees its result
    TLD_1D = (0x000fe200009e01ff, 0x100004ff0c0c7b66)
    ATOMS_ADD = (0x004e680000000000, 0x0007fc0cff0c738c)   # ATOMS.ADD.U32 R12, [RZ + 0x7fc], R12, under PT
    MEMBAR = (0x000fec0000005000, 0x0000000000007992)
    ERRBAR = (0x000fc00000000000, 0x00000000000079ab)

    def msl(self, *code):
        return self.translate(b''.join(inst(*c) for c in code) + inst(*SUATOM) + inst(*EXIT))

    def test_merge_shifts_c_into_the_high_half(self):   # word 6, converted first, ends in the high half; word 5 in the low one
        msl = self.msl(self.MERGE_FIRST, self.MERGE_SECOND)
        high = re.search(r'uint (_\d+) = as_type<uint>\(half2\(float2\(\(\*spvDescriptorSet0\.cp_c3\)\._m0\[1\]\.z, 0\.0\)\)\);', msl)
        low = re.search(r'uint (_\d+) = as_type<uint>\(half2\(float2\(\(\*spvDescriptorSet0\.cp_c3\)\._m0\[1\]\.y, 0\.0\)\)\);', msl)
        self.assertTrue(high and low, msl)
        shifted = re.search(rf'int (_\d+) = int\({high.group(1)}\) << 16;', msl)
        self.assertTrue(shifted, msl)
        self.assertRegex(msl, rf'{shifted.group(1)} \| int\({low.group(1)}\)')

    def test_merge_with_rz_in_c_is_the_low_half_alone(self):
        msl = self.msl(self.MERGE_FIRST)
        self.assertRegex(msl, r'as_type<uint>\(half2\(float2\(\(\*spvDescriptorSet0\.cp_c3\)\._m0\[1\]\.z, 0\.0\)\)\)')
        self.assertNotIn('<< 16', msl)

    def test_f2i_reads_the_selected_half(self):   # the merge left its float in the low half and zero in the high one; the translator folds the pack and unpack
        self.assertIn('trunc(0.0)', self.msl(self.MERGE_FIRST, self.F2I_HIGH))
        self.assertRegex(self.msl(self.MERGE_FIRST, self.F2I_LOW), r'trunc\(\(\*spvDescriptorSet0\.cp_c3\)\._m0\[1\]\.z\)')

    def test_1d_fetch_wraps_into_rows(self):   # a texture buffer in the slot is bound as rows of 16384 texels (nvn_mtl.m tbuf_as_2d); a 1D texture, one row, reads the same texel
        msl = self.msl(self.MERGE_FIRST, self.TLD_1D)
        self.assertRegex(msl, r'& 16383')
        self.assertRegex(msl, r'>> uint\(14\)')
        self.assertRegex(msl, r'cp_t_tcb_8\.read\(uint2\(')   # slot 0's handle, c2 word 8, as a 2D texture
        self.assertNotIn('texture1d', msl)

    def test_atoms_add_on_shared_memory(self):   # the offset is in bytes: 0x7fc is word 511 of the workgroup's 0x800 bytes
        msl = self.translate(inst(*self.ATOMS_ADD) + inst(*SUATOM) + inst(*EXIT), shared=0x800)
        self.assertRegex(msl, r'atomic_fetch_add_explicit\(\(threadgroup atomic_uint\*\)&_\d+\[511\]')

    # HADD2 / HMUL2 with an immediate (form 2): the second source is the immediate, not the unused register field at 64 (R0, the blur's texture coordinate, in the shader that hung the GPU)
    HADD2_IMM = (0x000fe20000000900, 0x3e003e00ff0c7430)   # HADD2 R12, RZ, (1.5, 1.5)
    HADD2_NEG_IMM = (0x000fe20000000900, 0xb800b800ff0c7430)   # HADD2 R12, RZ, (-0.5, -0.5): bits 63 and 62 belong to the constant, they are not modifiers
    HMUL2_IMM = (0x000fe2000000080c, 0x400040000c0c7432)   # HMUL2 R12, R12, (2.0, 2.0)

    def test_half_add_takes_the_immediate(self):
        msl = self.msl(self.HADD2_IMM)
        self.assertIn('1.5', msl)
        self.assertNotRegex(msl, r'as_type<half2>\(\s*_?\w*r0')

    def test_half_immediate_keeps_its_sign(self):
        self.assertIn('-0.5', self.msl(self.HADD2_NEG_IMM))

    def test_half_multiply_takes_the_immediate(self):
        self.assertIn('2.0', self.msl(self.MERGE_FIRST, self.HMUL2_IMM))

    # HFMA2 .H0_NH1 (bit 86): the low lane multiplies by B's high half negated, the high lane by B's low half. R12 holds (c3[5], c3[6]) from the two merges
    HFMA2_NH1 = (0x000fe200004000ff, 0x0000000c0c0c7231)   # HFMA2 R12, R12, R12.H0_NH1, RZ
    HFMA2_PLAIN = (0x000fe200000000ff, 0x0000000c0c0c7231)   # HFMA2 R12, R12, R12, RZ

    def hfma2_lanes(self, hfma2):   # the generated code, and the names of A.lo, A.hi, B.lo, B.hi, unpacked in that order
        msl = self.msl(self.MERGE_FIRST, self.MERGE_SECOND, hfma2)
        lanes = re.findall(r'float (_\d+) = float2\(as_type<half2>\(uint\(_\d+\)\)\)\.[xy];', msl)
        self.assertEqual(len(lanes), 4, msl)
        return (msl, *lanes)

    def test_hfma2_nh1_rotates_b(self):
        msl, a_lo, a_hi, b_lo, b_hi = self.hfma2_lanes(self.HFMA2_NH1)
        negated = re.search(rf'float (_\d+) = -{b_hi};', msl)
        self.assertTrue(negated, msl)
        self.assertIn(f'fma({a_lo}, {negated.group(1)}, 0.0)', msl)   # low lane: A.lo * -B.hi
        self.assertIn(f'fma({a_hi}, {b_lo}, 0.0)', msl)               # high lane: A.hi * B.lo

    def test_hfma2_without_nh1_keeps_the_lanes(self):
        msl, a_lo, a_hi, b_lo, b_hi = self.hfma2_lanes(self.HFMA2_PLAIN)
        self.assertIn(f'fma({a_lo}, {b_lo}, 0.0)', msl)
        self.assertIn(f'fma({a_hi}, {b_hi}, 0.0)', msl)

    # FSEL keeps each operand's modifiers (161,748 of the game's register forms negate B): "x or -x" from one register is how its character and prop lighting picks a sign
    FSEL_NEG_B = (0x000fe40000000000, 0x8000000c0c0c7208)   # FSEL R12, P0, R12, -R12

    def test_fsel_negates_b(self):
        msl = self.msl(self.MERGE_FIRST, self.MERGE_SECOND, self.FSEL_NEG_B)
        self.assertRegex(msl, r'float _\d+ = -')

    def test_up2ur_reads_up0(self):   # cs_main's encoding: UR6 = UP0 ? 1 : 0
        self.msl((0x000fc60008000000, 0x000000013f067883))

    # Shared memory with a stride of 1: the address is Ra * 4 + offset. RZ would fold the scale away, so the index comes from F2I
    F2I_R3 = (0x000e24000021f000, 0x0000000c00037305)   # F2I.S32 R3, R12
    HIST_INC = (0x0011e4000d00403f, 0x0000000003ff7f8c)   # 0xf8c: the luminance histogram's hist[R3]++
    LDS_SCALED = (0x000fe20000004800, 0x00000000030c7984)   # LDS R12, [R3 * 4]
    LDS_PLAIN = (0x000fe20000000800, 0x00000000030c7984)   # LDS R12, [R3]

    def shared_msl(self, *code):
        return self.translate(b''.join(inst(*c) for c in (self.MERGE_FIRST, self.F2I_R3) + code) + inst(*SUATOM) + inst(*EXIT), shared=0x800)

    def test_histogram_increment_adds_one_at_the_scaled_index(self):
        msl = self.shared_msl(self.HIST_INC)
        self.assertRegex(msl, r'atomic_fetch_add_explicit\(\(threadgroup atomic_uint\*\)&_\d+\[[^\]]*\], 1u')
        self.assertRegex(msl, r'<< 2')

    def test_shared_load_scales_only_with_bit_78(self):
        self.assertRegex(self.shared_msl(self.LDS_SCALED), r'<< 2')
        self.assertNotRegex(self.shared_msl(self.LDS_PLAIN), r'<< 2')

    def test_membar_orders_memory(self):
        self.assertRegex(self.msl(self.MEMBAR, self.ERRBAR), r'threadgroup_barrier|atomic_thread_fence')


def image_ops(spv):
    """→ [(opcode, image operands mask, the operands after it)] of each OpImageSampleExplicitLod (88) / OpImageFetch (95) in a SPIR-V module"""
    w = struct.unpack(f'<{len(spv) // 4}I', spv)
    out, i = [], 5
    while i < len(w):
        op, n = w[i] & 0xffff, w[i] >> 16
        if op in (88, 95) and n > 5:
            out.append((op, w[i + 5], list(w[i + 6:i + n])))
        i += max(1, n)
    return out


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class TexOffsets(unittest.TestCase):
    """AOFFI texel offsets: the sample index of a multisample fetch with an offset, and register offsets on a host that takes them only on gathers (the Android
    Vulkan build's job key offset_gather_only: VUID-StandaloneSpirv-Offset-04663)"""
    LOD, CONST_OFFSET, OFFSET, SAMPLE = 0x2, 0x8, 0x10, 0x40
    # TLD.2D.LZ.MS.AOFFI R12, R12 (x, y), R14 (offset, then the sample index in R15), texture slot 0 (c0 word 4)
    TLD_MS_AOFFI = (0x000fe200009e51ff, 0x2000040e0c0c7b66)
    # TEX.2D.LL.AOFFI R12, R12 (x, y), R14 (LOD, then the offset in R15), texture slot 0
    TEX_LL_AOFFI = (0x000fe200019e11ff, 0x2000040e0c0c7b60)
    # TLD.2D.LL.AOFFI R12, R12 (x, y), R14 (LOD, then the offset in R15), texture slot 0
    TLD_LL_AOFFI = (0x000fe200019e11ff, 0x2000040e0c0c7b66)
    OFFSET_FROM_C3 = (0x000fe200000040ff, 0x00c00600ff0f7a3e)   # F2FP.MERGE_C R15, RZ, c[3][word 6], RZ: an offset the translator cannot fold

    def spv(self, *code, **extra):
        with tempfile.TemporaryDirectory(prefix='ampere_tex_') as d:
            work = Path(d); (work / 'k.bin').write_bytes(b''.join(code) + inst(*SUATOM) + inst(*EXIT))
            job = [dict(key='k', stage='cs', arch='sm86', code=str(work / 'k.bin'), tex={}, img={}, attr={}, fout={}, local=[32, 1, 1], debug=True, nvn2_cs=[0, 0, 3, 0x40, 0], **extra)]
            (work / 'jobs.json').write_text(json.dumps(job))
            r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            spv = (work / 'k.spv').read_bytes()
            val = os.environ.get('SPIRV_VAL')
            if val and extra.get('offset_gather_only'):
                v = subprocess.run([val, '--target-env', 'vulkan1.3', str(work / 'k.spv')], capture_output=True, text=True)
                self.assertEqual(v.returncode, 0, v.stdout + v.stderr)
            return spv

    def constants(self, spv):
        """→ {id: value} of the module's 32-bit OpConstant"""
        w = struct.unpack(f'<{len(spv) // 4}I', spv)
        out, i = {}, 5
        while i < len(w):
            op, n = w[i] & 0xffff, w[i] >> 16
            if op == 43 and n == 4: out[w[i + 2]] = w[i + 3]
            i += max(1, n)
        return out

    def test_multisample_fetch_takes_its_sample_index_after_the_offset(self):   # the sample index in R15, the offsets x 1, y 2 in R14
        spv = self.spv(mov(12, 5), mov(13, 6), mov(14, 0x21), mov(15, 3), inst(*self.TLD_MS_AOFFI))
        (op, mask, rest), = image_ops(spv)
        self.assertEqual(op, 95)
        self.assertEqual(mask, self.CONST_OFFSET | self.SAMPLE)
        k = self.constants(spv)
        self.assertEqual(k.get(rest[-1]), 3)   # the Sample operand comes last: R15, not offset x

    def test_register_offset_kept_without_the_key(self):   # Apple: SPIRV-Cross passes the run-time Offset to MSL
        for tex in (self.TEX_LL_AOFFI, self.TLD_LL_AOFFI):
            (_, mask, _), = image_ops(self.spv(mov(12, 0x3f000000), mov(13, 0x3f000000), mov(14, 0x3fd9999a), inst(*self.OFFSET_FROM_C3), inst(*tex)))
            self.assertTrue(mask & self.OFFSET, hex(mask))

    def test_register_offset_lowered_on_a_gather_only_host(self):   # the fetch adds it to its coordinates, the sample divides it by its level's size
        for tex in (self.TEX_LL_AOFFI, self.TLD_LL_AOFFI):
            spv = self.spv(mov(12, 0x3f000000), mov(13, 0x3f000000), mov(14, 0x3fd9999a), inst(*self.OFFSET_FROM_C3), inst(*tex), offset_gather_only=True)
            (_, mask, _), = image_ops(spv)
            self.assertEqual(mask & (self.OFFSET | self.CONST_OFFSET), 0, hex(mask))
            self.assertEqual(mask & self.LOD, self.LOD)


if __name__ == '__main__':
    unittest.main()
