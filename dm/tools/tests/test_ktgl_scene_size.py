"""Execute Pokopia's two AArch64 resolution stubs with synthetic render targets."""
from pathlib import Path
import re
import struct
import unittest

try:
    import unicorn as uc
    from unicorn import arm64_const as arm
except ImportError:
    uc = None


PROFILE = Path(__file__).resolve().parents[2] / 'games/0400A3A01EE4C000/scene_size.h'
CODE = 0x1000
DATA = 0x3000
RETURN = CODE + 0x200


def float_bits(value):
    return struct.unpack('<I', struct.pack('<f', value))[0]


def words(name):
    header = PROFILE.read_text(encoding='utf-8')
    body = re.search(rf'{name}\[\] = \{{(.*?)\}};', header, re.S)[1]
    return [int(word, 0) for word in re.findall(r'0x[0-9a-f]+|\b0\b', re.sub(r'//[^\n]*', '', body))]


@unittest.skipUnless(uc, 'requires Unicorn AArch64')
class KTGLSceneSize(unittest.TestCase):
    def run_stub(self, code, setup):
        vm = uc.Uc(uc.UC_ARCH_ARM64, uc.UC_MODE_ARM)
        vm.mem_map(CODE, 0x1000)
        vm.mem_map(DATA, 0x1000)
        code[-1] = 0x14000000 | ((RETURN - CODE) // 4 - (len(code) - 1))
        vm.mem_write(CODE, struct.pack(f'<{len(code)}I', *code))
        setup(vm)
        vm.emu_start(CODE, RETURN, count=64)
        self.assertEqual(vm.reg_read(arm.UC_ARM64_REG_PC), RETURN)
        return vm

    def test_offscreen_only_downsizes_full_scene(self):
        for width, height in [(1280, 720), (960, 540)]:
            for src in [(1920, 1080), (720, 720), (1920, 720)]:
                with self.subTest(size=(width, height), source=src):
                    code = words('ktgl_offscreen_code')
                    code[6] |= width << 5
                    code[7] |= height << 5

                    def setup(vm):
                        vm.reg_write(arm.UC_ARM64_REG_X26, DATA)
                        vm.mem_write(DATA + 0x174, struct.pack('<II', *src))

                    vm = self.run_stub(code, setup)
                    size = tuple(vm.reg_read(r) for r in (arm.UC_ARM64_REG_W22, arm.UC_ARM64_REG_W23))
                    self.assertEqual(size, (width, height) if src == (1920, 1080) else src)

    def test_tonemap_normalizes_scene_without_distorting_square_preview(self):
        for width, height in [(1280, 720), (960, 540)]:
            for source, target in [((width, height), (1920, 1080)),
                                   ((1920, 1080), (width, height)),
                                   ((720, 720), (720, 720))]:
                with self.subTest(size=(width, height), source=source, target=target):
                    code = words('ktgl_tonemap_code')
                    code[0] |= (float_bits(width) >> 16) << 5
                    code[10] |= (float_bits(height) >> 16) << 5
                    inputs = (arm.UC_ARM64_REG_S1, arm.UC_ARM64_REG_S2)
                    outputs = (arm.UC_ARM64_REG_S4, arm.UC_ARM64_REG_S7)

                    def setup(vm):
                        vm.reg_write(arm.UC_ARM64_REG_X23, DATA)
                        vm.mem_write(DATA + 0x40, struct.pack('<HH', *source))
                        for reg, value in zip(inputs, target):
                            vm.reg_write(reg, float_bits(value))

                    vm = self.run_stub(code, setup)
                    src_bits = tuple(vm.reg_read(reg) for reg in outputs)
                    dst_bits = tuple(vm.reg_read(reg) for reg in inputs)
                    self.assertEqual(src_bits, dst_bits)
                    if source != (720, 720):
                        self.assertEqual(src_bits, tuple(map(float_bits, (1920, 1080))))
