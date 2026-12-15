"""dm/gfx/vk_android/vka_isum.h (a compute shader's integer atomic adds to workgroup memory grouped by address across the subgroup, one invocation per address making
the add): a module with four adds assembled with spirv-as, rewritten through ctypes, the result checked with spirv-val and its group operations counted. Only the
workgroup adds whose old value nothing reads are rewritten (one of them in a block a phi names as its parent); a fragment module is left. Needs a C compiler and
spirv-as / spirv-val (PATH, ANDROID_NDK_HOME or ~/android-ndk-*); skips otherwise. The device run checks the pictures."""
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
#include "vka_isum.h"
#define EXPORT __attribute__((visibility("default")))
EXPORT int rewrite(const uint32_t *w, size_t nw, int rounds, uint32_t *out, size_t cap, size_t *on) {
    int ns = 0; uint32_t *o = vka_isum_spv(w, nw, rounds, on, &ns);
    if (!o) return 0;
    if (*on <= cap) memcpy(out, o, *on * 4); else ns = -1;
    free(o); return ns;
}
'''

MODULE = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint GLCompute %main "main" %lid
OpExecutionMode %main LocalSize 64 1 1
OpDecorate %lid BuiltIn LocalInvocationId
OpDecorate %arr ArrayStride 4
OpMemberDecorate %Buf 0 Offset 0
OpDecorate %Buf Block
OpDecorate %buf DescriptorSet 0
OpDecorate %buf Binding 0
%void = OpTypeVoid
%vfn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%int = OpTypeInt 32 1
%bool = OpTypeBool
%v3 = OpTypeVector %uint 3
%arr = OpTypeRuntimeArray %uint
%Buf = OpTypeStruct %arr
%pBuf = OpTypePointer StorageBuffer %Buf
%buf = OpVariable %pBuf StorageBuffer
%pSB = OpTypePointer StorageBuffer %uint
%c0 = OpConstant %uint 0
%c1 = OpConstant %uint 1
%c2 = OpConstant %uint 2
%c63 = OpConstant %int 63
%c64 = OpConstant %uint 64
%sarr = OpTypeArray %uint %c64
%pWarr = OpTypePointer Workgroup %sarr
%sh = OpVariable %pWarr Workgroup
%pW = OpTypePointer Workgroup %uint
%pIn = OpTypePointer Input %v3
%lid = OpVariable %pIn Input
%pInU = OpTypePointer Input %uint

%main = OpFunction %void None %vfn
%m0 = OpLabel
%lp = OpAccessChain %pInU %lid %c0
%lx = OpLoad %uint %lp
%li = OpBitcast %int %lx
%bin = OpBitwiseAnd %int %li %c63
%p1 = OpAccessChain %pW %sh %bin
%x1 = OpAtomicIAdd %uint %p1 %c1 %c0 %c1
%big = OpUGreaterThan %bool %lx %c2
OpSelectionMerge %m2 None
OpBranchConditional %big %b1 %m2
%b1 = OpLabel
%x2 = OpAtomicIAdd %uint %p1 %c1 %c0 %lx
OpBranch %m2
%m2 = OpLabel
%ph = OpPhi %uint %c0 %m0 %lx %b1
%x3 = OpAtomicIAdd %uint %p1 %c1 %c0 %c1
%pb = OpAccessChain %pSB %buf %c0 %lx
%x4 = OpAtomicIAdd %uint %pb %c1 %c0 %c1
%sum = OpIAdd %uint %x3 %ph
OpStore %pb %sum
OpReturn
OpFunctionEnd
'''


def compiler():
    if os.name == 'nt': return None
    if sys.platform == 'darwin': return ['xcrun', 'clang']
    cc = shutil.which('clang') or shutil.which('cc')
    return [cc] if cc else None


@unittest.skipUnless(compiler() and ndsr_spv.tool('spirv-as') and ndsr_spv.tool('spirv-val'), 'no C compiler or no spirv-as / spirv-val')
class Isum(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        src = cls.tmp / 'h.c'; src.write_text(HARNESS)
        subprocess.run([*compiler(), '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 'h.so'], check=True)
        cls.lib = ctypes.CDLL(str(cls.tmp / 'h.so'))
        cls.lib.rewrite.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.c_int, ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t,
                                    ctypes.POINTER(ctypes.c_size_t)]

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def assemble(self, text, name):
        (self.tmp / f'{name}.spvasm').write_text(text)
        subprocess.run([ndsr_spv.tool('spirv-as'), '--target-env', 'vulkan1.1', self.tmp / f'{name}.spvasm', '-o', self.tmp / f'{name}.spv'], check=True)
        b = (self.tmp / f'{name}.spv').read_bytes()
        return (ctypes.c_uint32 * (len(b) // 4)).from_buffer_copy(b)

    def rewrite(self, w, rounds):
        cap = len(w) + 4096; out = (ctypes.c_uint32 * cap)(); on = ctypes.c_size_t()
        n = self.lib.rewrite(w, len(w), rounds, out, cap, ctypes.byref(on))
        return n, bytes(out)[:on.value * 4]

    def validate(self, b, name):
        p = self.tmp / f'{name}.out.spv'; p.write_bytes(b)
        r = subprocess.run([ndsr_spv.tool('spirv-val'), '--target-env', 'vulkan1.1', p], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return [int.from_bytes(b[i:i + 4], 'little') for i in range(0, len(b), 4)]

    def ops(self, words, op):
        n, i = 0, 5
        while i < len(words):
            n += (words[i] & 0xffff) == op; i += words[i] >> 16
        return n

    def test_input_is_valid(self):
        self.validate(bytes(self.assemble(MODULE, 'in')), 'in')

    def test_workgroup_adds_with_unread_results(self):   # x1 and x2 (x2 in the block the phi names): rewritten; x3 (read) and x4 (storage buffer): left
        for rounds in (1, 2, 4):
            n, b = self.rewrite(self.assemble(MODULE, f'm{rounds}'), rounds)
            self.assertEqual(n, 2)
            words = self.validate(b, f'm{rounds}')
            self.assertEqual(self.ops(words, 338), 2 * rounds)   # OpGroupNonUniformBroadcastFirst
            self.assertEqual(self.ops(words, 349), 2 * rounds)   # OpGroupNonUniformIAdd
            self.assertEqual(self.ops(words, 333), 2 * rounds)   # OpGroupNonUniformElect
            self.assertEqual(self.ops(words, 234), 4 + 2 * rounds)   # each rewritten add keeps its own for the invocations left after the last round

    def test_fragment_module_left(self):
        frag = MODULE.replace('OpEntryPoint GLCompute %main "main" %lid', 'OpEntryPoint Fragment %main "main" %lid') \
                     .replace('OpExecutionMode %main LocalSize 64 1 1', 'OpExecutionMode %main OriginUpperLeft')
        n, _ = self.rewrite(self.assemble(frag.replace('Workgroup', 'Private'), 'f'), 2)
        self.assertEqual(n, 0)


if __name__ == '__main__':
    unittest.main()
