"""dm/gfx/vk_android/vka_cssplit.h (a compute workgroup over the device's invocation limit run in parts): how many parts each size takes on a device, and a module cut
through ctypes, checked with spirv-val and by its instructions: LocalSize divided along the last dimension, every read of LocalInvocationId there and of
LocalInvocationIndex moved by the specialization constant, the other components untouched. A module with a barrier, workgroup memory or an unknown form is left with its
reason. Needs a C compiler and spirv-as / spirv-val (PATH, ANDROID_NDK_HOME or ~/android-ndk-*); skips otherwise. CS_SPLIT_SPV=<folder of .spv> cuts every module of a
folder too. The run on a GPU (the parts write what the whole workgroup writes): dm/host/tests/t_android_cssplit_vk.c."""
import ctypes
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm' / 'gfx' / 'vk_android' / 'fsr'))
import ndsr_spv  # noqa: E402

HARNESS = r'''
#include "vka_cssplit.h"
#define EXPORT __attribute__((visibility("default")))
EXPORT uint32_t parts(uint32_t x, uint32_t y, uint32_t z, uint32_t inv, uint32_t size, int *axis) {
    uint32_t l[3] = {x, y, z}, m[3] = {size, size, size}; return vkcs_parts(l, inv, m, axis);
}
EXPORT uint32_t holds(uint32_t core, uint64_t threads) { return vkcs_holds(core, threads); }
EXPORT const char *split(const uint32_t *w, size_t nw, uint32_t parts, int axis, uint32_t *out, size_t cap, size_t *on) {
    const char *why; uint32_t *o = vkcs_split(w, nw, parts, axis, on, &why);
    if (!o) return why;
    if (*on <= cap) memcpy(out, o, *on * 4); else why = "the test's buffer is too small";
    free(o); return why;
}
'''

MODULE = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %lid %gid %lix
OpExecutionMode %main LocalSize 32 32 1
OpDecorate %lid BuiltIn LocalInvocationId
OpDecorate %gid BuiltIn WorkgroupId
OpDecorate %lix BuiltIn LocalInvocationIndex
OpDecorate %arr ArrayStride 4
OpMemberDecorate %Buf 0 Offset 0
OpDecorate %Buf Block
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 0
%void = OpTypeVoid
%vfn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%int = OpTypeInt 32 1
%v3 = OpTypeVector %uint 3
%arr = OpTypeRuntimeArray %uint
%Buf = OpTypeStruct %arr
%pBuf = OpTypePointer StorageBuffer %Buf
%buf = OpVariable %pBuf StorageBuffer
%pSB = OpTypePointer StorageBuffer %uint
%pIn = OpTypePointer Input %v3
%lid = OpVariable %pIn Input
%gid = OpVariable %pIn Input
%pInU = OpTypePointer Input %uint
%lix = OpVariable %pInU Input
%i0 = OpConstant %int 0
%i1 = OpConstant %int 1
%c0 = OpConstant %uint 0
%c2 = OpConstant %uint 2
%c32 = OpConstant %uint 32
%c264 = OpConstant %uint 264
;WG
%main = OpFunction %void None %vfn
%m0 = OpLabel
%px = OpAccessChain %pInU %lid %i0
%x = OpLoad %uint %px
%py = OpAccessChain %pInU %lid %i1
%y = OpLoad %uint %py
%pg = OpAccessChain %pInU %gid %i1
%g = OpLoad %uint %pg
%all = OpLoad %v3 %lid
%ay = OpCompositeExtract %uint %all 1
%ix = OpLoad %uint %lix
;BAR
%row = OpIMul %uint %y %c32
%at = OpIAdd %uint %row %x
%s = OpIAdd %uint %ay %ix
%t = OpIAdd %uint %s %g
%op = OpAccessChain %pSB %buf %c0 %at
OpStore %op %t
OpReturn
OpFunctionEnd
'''


def compiler():
    if os.name == 'nt': return None
    if sys.platform == 'darwin': return ['xcrun', 'clang']
    cc = shutil.which('clang') or shutil.which('cc')
    return [cc] if cc else None


@unittest.skipUnless(compiler() and ndsr_spv.tool('spirv-as') and ndsr_spv.tool('spirv-val'), 'no C compiler or no spirv-as / spirv-val')
class CsSplit(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        src = cls.tmp / 'h.c'; src.write_text(HARNESS)
        subprocess.run([*compiler(), '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 'h.so'], check=True)
        cls.lib = ctypes.CDLL(str(cls.tmp / 'h.so'))
        cls.lib.split.restype = ctypes.c_char_p
        cls.lib.split.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_uint32, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def parts(self, x, y, z, inv=512, size=512):
        axis = ctypes.c_int(-1); n = self.lib.parts(x, y, z, inv, size, ctypes.byref(axis))
        return n, axis.value

    def split(self, b, parts, axis):
        cap = len(b) // 4 * 2 + 4096; out = (ctypes.c_uint32 * cap)(); on = ctypes.c_size_t()
        why = self.lib.split(b, len(b) // 4, parts, axis, out, cap, ctypes.byref(on))
        return why.decode() if why else None, bytes(out)[:on.value * 4]

    def assemble(self, text):
        (self.tmp / 'm.spvasm').write_text(text)
        subprocess.run([ndsr_spv.tool('spirv-as'), '--target-env', 'vulkan1.1', self.tmp / 'm.spvasm', '-o', self.tmp / 'm.spv'], check=True)
        return (self.tmp / 'm.spv').read_bytes()

    def validate(self, b, name='o'):
        p = self.tmp / f'{name}.spv'; p.write_bytes(b)
        r = subprocess.run([ndsr_spv.tool('spirv-val'), '--target-env', 'vulkan1.1', p], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, f'{name}: {r.stdout}{r.stderr}')

    @staticmethod
    def ops(b):
        w = [int.from_bytes(b[i:i + 4], 'little') for i in range(0, len(b), 4)]; i = 5; r = []
        while i < len(w): r.append(w[i:i + (w[i] >> 16)]); i += w[i] >> 16
        return r

    def test_parts(self):
        self.assertEqual(self.parts(32, 32, 1), (2, 1))
        self.assertEqual(self.parts(1024, 1, 1), (2, 0))
        self.assertEqual(self.parts(16, 16, 4), (2, 2))
        self.assertEqual(self.parts(64, 15, 1), (3, 1))        # 960 invocations, 15 rows: three parts of 5
        self.assertEqual(self.parts(32, 16, 1), (1, 1))        # 512: it fits
        self.assertEqual(self.parts(32, 32, 1, 1024, 1024), (1, 1))
        self.assertEqual(self.parts(32, 32, 1, 128, 128), (8, 1))   # the least a device may take
        self.assertEqual(self.parts(256, 7, 1), (7, 1))
        self.assertEqual(self.parts(1024, 2, 1)[0], 0)         # the first dimension alone is over: not cut here

    def test_holds(self):   # the Mali-G68 by PanVK: 32 warps of 16; a workgroup of 1,024 with a barrier runs at 26 registers (Threads 2) and hangs at 64 (Threads 1)
        h = self.lib.holds; h.argtypes = [ctypes.c_uint32, ctypes.c_uint64]; h.restype = ctypes.c_uint32
        self.assertEqual([h(32 * 16, 2), h(32 * 16, 1), h(0, 2), h(512, 0), h(512, 1 << 40)], [1024, 512, 0, 0, 0])

    def test_split(self):
        b = self.assemble(MODULE); self.validate(b)
        why, o = self.split(b, 2, 1); self.assertIsNone(why); self.validate(o)
        ops = self.ops(o)
        self.assertEqual([x[3:6] for x in ops if x[0] & 0xffff == 16], [[32, 16, 1]])
        first = [x[2] for x in ops if x[0] & 0xffff == 50]
        self.assertEqual(len(first), 1)
        self.assertEqual([x[1:] for x in ops if x[0] & 0xffff == 71 and x[2] == 1], [[first[0], 1, 0x5350]])
        self.assertEqual(sum(x[0] & 0xffff == 128 and x[4] == first[0] for x in ops), 2)    # the row, read alone and in the whole vector; the column and WorkgroupId are left
        mul = [x for x in ops if x[0] & 0xffff == 52]
        self.assertEqual(len(mul), 1); self.assertEqual(mul[0][3], 132)                     # LocalInvocationIndex: rows * 32
        self.assertEqual(sum(x[0] & 0xffff == 128 and x[4] == mul[0][2] for x in ops), 1)

    def test_left(self):
        for text, word in ((MODULE.replace(';BAR', 'OpControlBarrier %c2 %c2 %c264'), 'barrier'),
                           (MODULE.replace(';WG', '%pW = OpTypePointer Workgroup %uint\n%wg = OpVariable %pW Workgroup'), 'workgroup memory'),
                           (MODULE.replace('BuiltIn WorkgroupId', 'BuiltIn GlobalInvocationId'), 'GlobalInvocationId'),
                           (MODULE.replace('%px = OpAccessChain %pInU %lid %i0', '%px = OpAccessChain %pInU %lid %g0').replace('%m0 = OpLabel', '%m0 = OpLabel\n%g0 = OpLoad %uint %lix'), 'by a value')):
            why, _ = self.split(self.assemble(text), 2, 1); self.assertIn(word, why or 'it was cut')

    @unittest.skipUnless(os.environ.get('CS_SPLIT_SPV'), 'CS_SPLIT_SPV not set')
    def test_folder(self):
        from concurrent.futures import ThreadPoolExecutor
        cut, left = [], {}
        for p in sorted(Path(os.environ['CS_SPLIT_SPV']).glob('*.spv')):
            b = p.read_bytes(); size = next(x[3:6] for x in self.ops(b) if x[0] & 0xffff == 16 and x[2] == 17)
            n, axis = self.parts(*size); self.assertGreater(n, 1, p.name)
            why, o = self.split(b, n, axis)
            if why: left[why] = left.get(why, 0) + 1
            else: cut.append((p.stem, o))
        with ThreadPoolExecutor(8) as ex: list(ex.map(lambda c: self.validate(c[1], c[0]), cut))
        print(f'\n{len(cut)} cut and valid, left: {left}', file=sys.stderr)


if __name__ == '__main__':
    unittest.main()
