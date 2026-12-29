#!/usr/bin/env python3
"""NVN2 / Ampere shader translation coverage (Vulkan SPIR-V):
- Multi-slot NVN2 compute & graphics stage constants (c[24..31] root tables)
- 64-bit integer image reductions (SURED.MAX.U64 / SURED.ADD.S64 via SPV_EXT_shader_image_int64)
- Ampere indexed attribute loads/stores (ALD / AST with !Bit(77) && Ra != RZ)
- Paired VS/PS attribute arrays in vk_android_spv (io_locations, init_outputs)
- Ampere fine-derivative shuffle masks (0b01100110 DDX, 0b01011010 DDY)
- Out-of-bounds c1 BRX target safety (SwshXlate.Accessor.GetCode)
"""
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
TOOLS = REPO / 'dm/gfx/tools'
sys.path.insert(0, str(TOOLS))
import vk_android_spv as spv  # noqa: E402

EXIT = (0x000fea0003800000, 0x000000000000794d)
OP_ATOMIC_IADD = 234
OP_ATOMIC_UMAX = 239
OP_DPDX = 207
OP_DPDY = 208
OP_DPDX_FINE = 210
OP_DPDY_FINE = 211


def inst(hi, lo):
    return struct.pack('<QQ', lo, hi)


def mov_imm(rd, value):
    return inst(0x000fc60000000f00, (value & 0xffffffff) << 32 | rd << 16 | 0x7802)


def ldc_u32(rd, bank, byte_off):
    # LDC.U32 Rd, c[bank][byte_off] (Ampere opcode 0xb82, Ra=RZ, size=2 => 32-bit, mode=0)
    lo = 0x7b82 | (rd << 16) | (0xff << 24) | ((byte_off & 0xffff) << 38) | ((bank & 0x1f) << 54)
    hi = 0x000fe20000000800
    return inst(hi, lo)


def sts_u32(offset, rb):
    return inst(0x000fe80000000800, offset << 40 | rb << 32 | 0xff << 24 | 0x7388)


def sured_2d(op_code, size_code, bank, word_off, ra, rb):
    # Ampere SURED (0x59f): handle bits 40..59 = bank<<14 | word_off; dim=1 (2D) at 61..64;
    # size at 73..76 (2=U64, 5=S64); op at 87..90 (0=ADD, 2=MAX)
    handle = (bank << 14) | (word_off & 0x3fff)
    lo = 0x759f | (ra << 24) | (rb << 32) | ((handle & 0xffffff) << 40)
    hi = 0x000fe20000000000 | (1 << (61 - 64)) if False else 0
    # Bits 61..63 are in lo (bits 61..63)! Dim=1 => 1<<61
    lo |= (1 << 61)
    hi = 0x000fe20000000000 | (size_code << (73 - 64)) | (op_code << (87 - 64))
    return inst(hi, lo)


def sph_80(stage_code, omap_target=0):
    # Minimal 0x80-byte Ampere SPH (type=2 at bits 0..4, stage at bits 10..13; fragment omap_target at +0x48)
    buf = bytearray(0x80)
    struct.pack_into('<I', buf, 0, 2 | (stage_code << 10))
    if omap_target:
        struct.pack_into('<I', buf, 0x48, omap_target)
    return bytes(buf)


def find_xlate_cmd():
    env = os.environ.get('DMSH_TEST_XLATE')
    if env:
        return [env]
    dll = TOOLS / 'dmsh_xlate_bin/dmsh_xlate.dll'
    dotnet = Path.home() / '.dotnet/dotnet'
    if not dotnet.exists():
        which = shutil.which('dotnet')
        dotnet = Path(which) if which else None
    if dotnet and dll.exists():
        return [str(dotnet), str(dll)]
    return None


XLATE_CMD = find_xlate_cmd()
SPIRV_VAL = shutil.which('spirv-val')


@unittest.skipUnless(XLATE_CMD, 'no dotnet/dmsh_xlate available')
class Nvn2TranslatorTests(unittest.TestCase):
    def run_xlate(self, code, stage='cs', **extra):
        with tempfile.TemporaryDirectory(prefix='nvn2_test_') as d:
            w = Path(d)
            (w / 'k.bin').write_bytes(code)
            job = dict(
                key='k', stage=stage, arch='sm86', code=str(w / 'k.bin'),
                tex={}, img={}, attr={}, fout={}, local=[32, 1, 1],
                debug=True, reduced=True,
                subgroup_size=64, ssbo_align=64, gs_passthrough=False,
                shared_max=32768, offset_gather_only=True, nonuniform_index=True,
                image_atomic_int64=True,
            )
            job.update(extra)
            (w / 'jobs.json').write_text(json.dumps([job]))
            env = dict(os.environ, DOTNET_SYSTEM_GLOBALIZATION_INVARIANT='1')
            r = subprocess.run([*XLATE_CMD, str(w / 'jobs.json'), d], env=env, capture_output=True, text=True)
            spv_path = w / 'k.spv'
            spv_bytes = spv_path.read_bytes() if spv_path.exists() else None
            res = json.loads((w / 'k.res.json').read_text()) if (w / 'k.res.json').exists() else None
            return r, spv_bytes, res

    def validate_spv(self, data):
        m = spv.Module(data)
        spv.strip_unused_caps(m)
        spv.formatless_storage_caps(m)
        spv.precise_minmax(m)
        clean = m.data()
        if SPIRV_VAL:
            with tempfile.NamedTemporaryFile(suffix='.spv', delete=False) as f:
                f.write(clean)
                p = f.name
            try:
                rv = subprocess.run([SPIRV_VAL, '--target-env', 'vulkan1.3', p], capture_output=True, text=True)
                self.assertEqual(rv.returncode, 0, rv.stderr)
            finally:
                os.unlink(p)
        return spv.Module(clean)

    def test_nvn2_compute_multi_slot_stage_constants(self):
        # Compute c0 layout: root table 0 = 0x20 bytes (0x10..0x30 -> c[24]),
        # root table 1 = 0x10 bytes (0x30..0x40 -> c[25]), root table 3 = 0x20 bytes (0x40..0x60 -> c[27]).
        code = (
            ldc_u32(1, 0, 0x10)
            + ldc_u32(2, 0, 0x30)
            + ldc_u32(3, 0, 0x44)
            + sts_u32(0x00, 1)
            + sts_u32(0x04, 2)
            + sts_u32(0x08, 3)
            + inst(*EXIT)
        )
        r, data, res = self.run_xlate(
            code, stage='cs', shared=0x40,
            nvn2_cs=[0, 0, 0, 0x80, 0x20, 0x10, 0, 0x20, 0, 0, 0, 0],
        )
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        m = self.validate_spv(data)
        cb_slots = {b['slot'] for b in res['cbufs']}
        self.assertTrue({24, 25, 27}.issubset(cb_slots), f'expected c[24,25,27], got {cb_slots}')
        names = {r_['name'] for r_ in m.resources()}
        self.assertTrue({'cp_c24', 'cp_c25', 'cp_c27'}.issubset(names), names)

    def test_nvn2_compute_c0_handle_ranges(self):
        # c0: one uniform entry (0x10..0x20), two separate textures (0x20..0x30), one separate sampler (0x30..0x38), one image (0x38..0x40), size 0x40.
        # SURED.ADD.S64.2D through the handle at c0 0x38 is image 0: c2 0x120 (word 0x48). Without +0xb4..+0xb6 (the job's form before them) the same
        # offset is the fourth handle after the uniform entry, image slot 3: c2 0x138 (word 0x4e)
        sured = sured_2d(op_code=0, size_code=5, bank=0, word_off=0x38 // 4, ra=4, rb=2)
        code = mov_imm(2, 10) + mov_imm(3, 0) + mov_imm(4, 0) + mov_imm(5, 0) + sured + inst(*EXIT)
        layout = [1, 0, 0, 0x40, 0, 0, 0, 0, 0, 0, 0, 0]
        for extra, word in (([2, 1, 1], 0x48), ([], 0x4e)):
            r, data, res = self.run_xlate(code, stage='cs', nvn2_cs=layout + extra)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.validate_spv(data)
            self.assertEqual(res['images'][0]['handle'], word, res['images'])

        # an image past the eight image slots of c2 is refused, not read from the separate texture table
        sured9 = sured_2d(op_code=0, size_code=5, bank=0, word_off=(0x10 + 8 * 8) // 4, ra=4, rb=2)
        r, data, _ = self.run_xlate(mov_imm(2, 10) + mov_imm(3, 0) + mov_imm(4, 0) + mov_imm(5, 0) + sured9 + inst(*EXIT), stage='cs',
                                    nvn2_cs=[0, 0, 0, 0x10 + 8 * 9, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9])
        self.assertNotEqual(r.returncode, 0)
        self.assertIsNone(data)

    def test_bindless_constant_buffer_reads(self):
        # cx[UR4][...] with a handle in UR4:UR5 (R2UR from R2, R3): ULDC UR6, cx[UR4][0x10] (0xab9, bit 91, URa at 24); LDC R8, cx[UR4][R2 + 0x20] (0x582, Rb at
        # 64); MOV R9, cx[UR4][0x30] (form 5, bit 91, UR at 32); each value kept in shared memory. Resident Evil Requiem's shaders read their materials so
        # (InstEmitAmpere.cs ABindlessConstant): the reads go to global memory through the raw pool table (gmem_map), not to a constant bank
        def r2ur(ud, ra): return inst(0x000fe200000e0000, ra << 24 | ud << 16 | 0x73c2)
        uldc_cx = inst(0x000fe40008000800, 0x10 << 38 | 4 << 24 | 6 << 16 | 0x7ab9)
        ldc_cx = inst(0x000fe20008000800 | 2, 0x20 << 38 | 4 << 24 | 8 << 16 | 0x7582)
        mov_cx = inst(0x000fc80008000f00, 0x30 << 38 | 4 << 32 | 9 << 16 | 0x7a02)
        mov_ur = inst(0x000fe40008000f00, 6 << 32 | 10 << 16 | 0x7c02)   # MOV R10, UR6 (form 6)
        handle = (0x83055d1240 >> 4) | (0x40 >> 4) << 45                # 64 bytes at 0x83055d1240
        code = (mov_imm(2, handle & 0xffffffff) + mov_imm(3, handle >> 32) + r2ur(4, 2) + r2ur(5, 3) + uldc_cx + ldc_cx + mov_cx + mov_ur +
                sts_u32(0, 8) + sts_u32(4, 9) + sts_u32(8, 10) + inst(*EXIT))
        r, data, res = self.run_xlate(code, stage='cs', nvn2_cs=[0, 0, 0, 0x10, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)
        self.assertEqual(res['cbufs'], [], res)                                   # no constant bank read
        self.assertEqual([b['cb_slot'] for b in res['sbufs']], [255], res)         # the pool table's sentinel slot (GlobalToStorage.GmemMapCbSlot)
        self.assertTrue(any('memory pool table' in n for n in res['notes']), res['notes'])

        # 0x582 without bit 91 is not a form this knows: refused
        ldc_bad = inst(0x000fe20000000800 | 2, 0x20 << 38 | 4 << 24 | 8 << 16 | 0x7582)
        r2, data2, _ = self.run_xlate(mov_imm(2, 0) + ldc_bad + sts_u32(0, 8) + inst(*EXIT), stage='cs', nvn2_cs=[0, 0, 0, 0x10, 0])
        self.assertNotEqual(r2.returncode, 0)
        self.assertIsNone(data2)

    def test_a_handle_read_as_2d_and_as_a_2d_array_is_an_array(self):
        # One handle (c[3][0x10] | sampler 0x104), TEX.LZ 2D and TEX.LZ ARRAY_2D: the binding is an array for both, in the declaration and the descriptor, and the 2D read
        # takes layer 0 (ResourceManager.UnifyArrayTypes). Resident Evil Requiem's 46 pixel shaders (f616fa3f6367d930) read handle 0x3041000E so and failed spirv-val
        # ("Expected Coordinate to have at least 3 components"); upstream nxnative met it on PRAGMATA. Encodings as upstream's test_dmsh_nvn2_buffers.py
        mov_c3 = inst(0x000fe20000000f00, 0xa02 | 0x7 << 12 | 6 << 16 | 0x10 << 38 | 3 << 54)                                      # MOV R6, c[3][0x10]
        lop3 = inst(0x000fe20000000000 | 0xff | 0xfc << 8 | 7 << 17 | 7 << 23, 0x812 | 0x7000 | 6 << 16 | 6 << 24 | 0x10400000 << 32)  # R6 |= 0x10400000
        tex2d = (0x000fe20000000000 | 0xff | 1 << 8 | 7 << 17 | 1 << 23, 0x361 | 0x7000 | 7 << 16 | 2 << 24 | 6 << 32 | 1 << 61)       # TEX.LZ R7, R2, R6, 2D
        texarr = (tex2d[0], tex2d[1] & ~(7 << 61) | 5 << 61)                                                                         # the same as ARRAY_2D
        suatom = inst(0x004ea200001ee000, 0x00000c07030c7593)                                                                        # SUATOM.ADD adding R7: keeps the read
        both = mov_c3 + lop3 + inst(*tex2d) + suatom + inst(*texarr) + suatom + inst(*EXIT)
        r, data, res = self.run_xlate(both, stage='cs', nvn2_cs=[1, 0, 0, 0x40, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)
        self.assertEqual([t['type'] for t in res['textures'] if t['cbuf_slot'] not in (0, 2)], [0x103], res['textures'])   # Texture2D | Array, once
        r, data, res = self.run_xlate(mov_c3 + lop3 + inst(*tex2d) + suatom + inst(*EXIT), stage='cs', nvn2_cs=[1, 0, 0, 0x40, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual([t['type'] for t in res['textures'] if t['cbuf_slot'] not in (0, 2)], [3], res['textures'])      # a 2D read alone stays 2D

    def test_storage_base_from_a_root_table_plus_a_c1_offset(self):
        # Resident Evil Requiem's SDF compute cc1baed32a8ed2e1 at 0x40..0xc0 and 0x170, its own encodings: UMOV UR6, 1; ULDC.64 UR8, c[0][0x70] (root table 1, c[25]
        # + 0x50); ULDC.64 UR4, c[1][0] (the shader's constant 0x8); UIMAD.WIDE.U32 UR4, UR6, UR8, UR4; UIMAD UR6, UR6, UR9, URZ; UIADD3 UR5, UR5, UR6; ATOMG.ADD
        # R1, [UR4], R1. The base is c[25]'s word and c[1] the offset: c[1] holds the shader's own constants, never an address (GlobalToStorage.BaseRank). Taken as
        # the base, the buffer was bound null and the shader's work counter never advanced (docs/reference/shaders.md, "A c1 offset taken as a storage buffer's base")
        code = (inst(0x000fe40000000000, 0x0000000100067882) + inst(0x000fca0000000a00, 0x00001c0000087ab9) + inst(0x000fe40000000a00, 0x0040000000047ab9) +
                inst(0x000fc8000f8e0004, 0x00000008060472a5) + inst(0x000fc8000f8e023f, 0x00000009060672a4) + inst(0x000fe2000fffe03f, 0x0000000605057290) +
                mov_imm(1, 1) + inst(0x002ea200081ee144, 0x00000001ff0109a8) + sts_u32(0, 1) + inst(*EXIT))
        r, data, res = self.run_xlate(code, stage='cs', nvn2_cs=[0, 0, 0, 0x100, 0x10, 0x80])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)
        self.assertEqual([(b['cb_slot'], b['cb_offset'], b['flags'] & 1) for b in res['sbufs']], [(25, 0x50 // 4, 1)], res['sbufs'])

    def test_frnd_of_a_half(self):
        # FRND.F16 R7, R6 (both sizes 1, at 75 and 84), as Resident Evil Requiem's pixel shader aee2f60c687103b4 at 0x480: rounded in 32 bits, the half in R7's low 16 bits
        frnd16 = inst(0x000ff00000100800, 0x0000000600077307)
        r, data, _ = self.run_xlate(mov_imm(6, 0x3e00) + frnd16 + sts_u32(0, 7) + inst(*EXIT), stage='cs', nvn2_cs=[0, 0, 0, 0x10, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)
        # a 16-bit source rounded to 32 bits is not a form this knows: refused
        r2, data2, _ = self.run_xlate(mov_imm(6, 0) + inst(0x000ff00000101000, 0x0000000600077307) + sts_u32(0, 7) + inst(*EXIT), stage='cs', nvn2_cs=[0, 0, 0, 0x10, 0])
        self.assertNotEqual(r2.returncode, 0)

    def test_i2f_of_an_immediate_has_no_select(self):
        # I2F.F16.S32 R15, -2 (form 4: the immediate fills 32..63), as Resident Evil Requiem's compute shader 5674a3963a1cdc8b at 0xd60: its top bits are not a byte select
        i2f = inst(0x000e620000200c00, 0xfffffffe000f7906)
        r, data, _ = self.run_xlate(i2f + sts_u32(0, 15) + inst(*EXIT), stage='cs', nvn2_cs=[0, 0, 0, 0x10, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)

    def test_sured_u64_and_s64_vulkan_vs_metal(self):
        # SURED.MAX.U64.2D [R4], R2, c[3][0x10] (bank 3, word 4)
        sured_u64 = sured_2d(op_code=2, size_code=2, bank=3, word_off=4, ra=4, rb=2)
        code_u64 = mov_imm(2, 0x11223344) + mov_imm(3, 0x55667788) + mov_imm(4, 1) + mov_imm(5, 2) + sured_u64 + inst(*EXIT)
        r, data, res = self.run_xlate(code_u64, stage='cs', nvn2_cs=[1, 0, 0, 0x40, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        m = self.validate_spv(data)
        caps = {spv.CAPS.get(c, str(c)) for c in m.caps}
        self.assertTrue({'Int64', 'Int64Atomics', 'Int64ImageEXT'}.issubset(caps), caps)
        self.assertIn('SPV_EXT_shader_image_int64', m.exts)
        self.assertTrue(any((x[0] & 0xffff) == OP_ATOMIC_UMAX for x in m.ins))
        self.assertEqual(res['images'][0]['format'], 'R64Uint')

        # SURED.ADD.S64.2D [R4], R2, c[3][0x14]
        sured_s64 = sured_2d(op_code=0, size_code=5, bank=3, word_off=5, ra=4, rb=2)
        code_s64 = mov_imm(2, 10) + mov_imm(3, 0) + mov_imm(4, 0) + mov_imm(5, 0) + sured_s64 + inst(*EXIT)
        r2, data2, res2 = self.run_xlate(code_s64, stage='cs', nvn2_cs=[1, 0, 0, 0x40, 0])
        self.assertEqual(r2.returncode, 0, r2.stdout + r2.stderr)
        m2 = self.validate_spv(data2)
        self.assertTrue(any((x[0] & 0xffff) == OP_ATOMIC_IADD for x in m2.ins))
        self.assertEqual(res2['images'][0]['format'], 'R64Sint')

        # Without image_atomic_int64 (Metal/Apple default), 64-bit SURED must stay rejected.
        r_no, data_no, _ = self.run_xlate(code_u64, stage='cs', image_atomic_int64=False, nvn2_cs=[1, 0, 0, 0x40, 0])
        self.assertNotEqual(r_no.returncode, 0)
        self.assertIsNone(data_no)

    def test_ampere_indexed_attribute_load_and_store_and_paired_padding(self):
        # Vertex shader (SPH stage=1):
        # R2 = c[3][0] (dynamic byte offset into attributes)
        # ALD R4, a[R2 + 0x80] (opcode 0x321, Bit(77)=0, Ra=R2 != RZ, imm=0x80)
        # AST a[R2 + 0x80], R4 (opcode 0x322, Bit(77)=0, Ra=R2 != RZ, Rb=R4, imm=0x80)
        # AST a[0x70], R4 (position.x)
        ald_idx = inst(0x000fe20000000000, 0x7321 | (4 << 16) | (2 << 24) | (0x80 << 40))
        ast_idx = inst(0x000fe20000000000, 0x7322 | (2 << 24) | (4 << 32) | (0x80 << 40))
        ast_pos = inst(0x000fe20000000000, 0x7322 | (0xff << 24) | (4 << 32) | (0x70 << 40))
        code = sph_80(1) + ldc_u32(2, 3, 0) + ald_idx + ast_idx + ast_pos + inst(*EXIT)
        r, data, _ = self.run_xlate(code, stage='vs')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        m = self.validate_spv(data)
        # Paired PS requests locations 0..5: must NOT collide with output array covering 0..31!
        self.assertGreater(len(spv.io_locations(m, spv.SC_OUTPUT)), 1)
        added = spv.init_outputs(m, {0, 1, 2, 3, 4, 5})
        self.assertEqual(added, [], f'array output already covers 0..31; unexpected pad {added}')
        self.validate_spv(m.data())

    def test_ampere_fine_derivative_masks(self):
        # Fragment shader (SPH stage=5, color target 0 RGBA active at +0x48):
        # SHFL.BFLY (0xf89): laneImm at 53..58 (1=DDX, 2=DDY), cImm=0x1c03 at 40..53, mode=3 at 58..60, Pu=PT(7) at 81..84
        # FSWZADD (0x822): Ra=shfl_dest, Rc=R2 (bits 64..72), mask at bits 32..40 (0x66 DDX, 0x5a DDY)
        shfl_x = inst(0x000fe200000e0000, 0x7f89 | (4 << 16) | (2 << 24) | (0x1c03 << 40) | (1 << 53) | (3 << 58))
        shfl_y = inst(0x000fe200000e0000, 0x7f89 | (5 << 16) | (2 << 24) | (0x1c03 << 40) | (2 << 53) | (3 << 58))
        fswz_ddx = inst(0x000fe20000000002, 0x7822 | (0 << 16) | (4 << 24) | (0x66 << 32))
        fswz_ddy = inst(0x000fe20000000002, 0x7822 | (1 << 16) | (5 << 24) | (0x5a << 32))
        code = sph_80(5, omap_target=0xf) + ldc_u32(2, 3, 0) + shfl_x + shfl_y + fswz_ddx + fswz_ddy + inst(*EXIT)
        r, data, _ = self.run_xlate(code, stage='ps')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        m = self.validate_spv(data)
        ops = {x[0] & 0xffff for x in m.ins}
        self.assertTrue(ops & {OP_DPDX, OP_DPDX_FINE}, f'Ampere mask 0x66 should fold to DDX, got ops {sorted(ops)}')
        self.assertTrue(ops & {OP_DPDY, OP_DPDY_FINE}, f'Ampere mask 0x5a should fold to DDY, got ops {sorted(ops)}')

    def test_brx_out_of_bounds_c1_does_not_throw(self):
        # c1 entry 0 is a valid relative target (+0x0 -> 0x20), entry 1 is an out-of-bounds offset (0x7fffffff)
        # that previously threw ArgumentOutOfRangeException in SwshXlate.Accessor.GetCode.
        ldc_c1 = inst(0x000fe20000000800, 0x7b82 | (2 << 16) | (3 << 24) | (1 << 54))
        brx = inst(0x000fe20003800000, 0x7949 | (2 << 24))
        c1 = struct.pack('<4I', 0x0, 0x7fffffff, 0xdeadbeef, 0x0)
        code = ldc_c1 + brx + inst(*EXIT) + inst(*EXIT)
        r, data, _ = self.run_xlate(code, stage='cs', c1=c1.hex(), nvn2_cs=[0, 0, 0, 0x40, 0])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.validate_spv(data)


if __name__ == '__main__':
    unittest.main()
