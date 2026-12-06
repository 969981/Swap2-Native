"""dm/gfx/vk_android/vka_fsum.h (a compute shader's float atomic adds to a subgroup-uniform word summed across the subgroup, one invocation making the add): a
module of the translator's form (the compare-and-swap helper taking the address and the value by pointer) assembled with spirv-as, rewritten through ctypes, the
result checked with spirv-val and its group operations counted. Only the call whose address is uniform and whose old value nothing reads is rewritten; a module
with a fragment entry point is left. Needs a C compiler and spirv-as / spirv-val (PATH, ANDROID_NDK_HOME or ~/android-ndk-*); skips otherwise. On Ocarina of
Time's library the rewrite took 12 of its 72 compare-and-swap modules (35 calls), each passing spirv-val; the device run checks the pictures."""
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
#include "vka_fsum.h"
#define EXPORT __attribute__((visibility("default")))
EXPORT int rewrite(const uint32_t *w, size_t nw, uint32_t *out, size_t cap, size_t *on) {
    int nc = 0; uint32_t *o = vka_fsum_spv(w, nw, on, &nc);
    if (!o) return 0;
    if (*on <= cap) memcpy(out, o, *on * 4); else nc = -1;
    free(o); return nc;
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
OpMemberDecorate %PC 0 Offset 0
OpMemberDecorate %PC 1 Offset 4
OpDecorate %PC Block
%void = OpTypeVoid
%vfn = OpTypeFunction %void
%uint = OpTypeInt 32 0
%float = OpTypeFloat 32
%bool = OpTypeBool
%v3 = OpTypeVector %uint 3
%arr = OpTypeRuntimeArray %uint
%Buf = OpTypeStruct %arr
%pBuf = OpTypePointer StorageBuffer %Buf
%buf = OpVariable %pBuf StorageBuffer
%pSB = OpTypePointer StorageBuffer %uint
%PC = OpTypeStruct %uint %float
%pPCs = OpTypePointer PushConstant %PC
%pc = OpVariable %pPCs PushConstant
%pPCu = OpTypePointer PushConstant %uint
%pIn = OpTypePointer Input %v3
%lid = OpVariable %pIn Input
%pInU = OpTypePointer Input %uint
%pF = OpTypePointer Function %uint
%hfn = OpTypeFunction %uint %pF %pF
%c0 = OpConstant %uint 0
%c1 = OpConstant %uint 1
%c2 = OpConstant %uint 2
%c4 = OpConstant %uint 4

%helper = OpFunction %uint None %hfn
%pa = OpFunctionParameter %pF
%pv = OpFunctionParameter %pF
%h0 = OpLabel
%old = OpVariable %pF Function
%a = OpLoad %uint %pa
%i = OpShiftRightLogical %uint %a %c2
%ptr = OpAccessChain %pSB %buf %c0 %i
OpBranch %hl
%hl = OpLabel
OpLoopMerge %hm %hc None
OpBranch %hb
%hb = OpLabel
%o = OpLoad %uint %ptr
OpStore %old %o
%of = OpBitcast %float %o
%v = OpLoad %uint %pv
%vf = OpBitcast %float %v
%sf = OpFAdd %float %of %vf
%s = OpBitcast %uint %sf
%r = OpAtomicCompareExchange %uint %ptr %c1 %c0 %c0 %s %o
%ok = OpIEqual %bool %r %o
OpBranchConditional %ok %hm %hc
%hc = OpLabel
OpBranch %hl
%hm = OpLabel
%res = OpLoad %uint %old
OpReturnValue %res
OpFunctionEnd

%main = OpFunction %void None %vfn
%m0 = OpLabel
%a1 = OpVariable %pF Function
%v1 = OpVariable %pF Function
%r1 = OpVariable %pF Function
%a2 = OpVariable %pF Function
%v2 = OpVariable %pF Function
%a3 = OpVariable %pF Function
%v3v = OpVariable %pF Function
%r3 = OpVariable %pF Function
%lp = OpAccessChain %pInU %lid %c0
%lx = OpLoad %uint %lp
%vf0 = OpConvertUToF %float %lx
%vu = OpBitcast %uint %vf0
%bp = OpAccessChain %pPCu %pc %c0
%base = OpLoad %uint %bp
OpStore %a1 %base
OpStore %v1 %vu
%x1 = OpFunctionCall %uint %helper %a1 %v1
OpStore %r1 %x1
%ad2 = OpIMul %uint %lx %c4
OpStore %a2 %ad2
OpStore %v2 %vu
%x2 = OpFunctionCall %uint %helper %a2 %v2
%ad3 = OpIAdd %uint %base %c4
OpStore %a3 %ad3
OpStore %v3v %vu
%x3 = OpFunctionCall %uint %helper %a3 %v3v
OpStore %r3 %x3
%rr = OpLoad %uint %r3
%op = OpAccessChain %pSB %buf %c0 %lx
OpStore %op %rr
OpReturn
OpFunctionEnd
'''


def compiler():
    if os.name == 'nt': return None
    if sys.platform == 'darwin': return ['xcrun', 'clang']
    cc = shutil.which('clang') or shutil.which('cc')
    return [cc] if cc else None


@unittest.skipUnless(compiler() and ndsr_spv.tool('spirv-as') and ndsr_spv.tool('spirv-val'), 'no C compiler or no spirv-as / spirv-val')
class Fsum(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        src = cls.tmp / 'h.c'; src.write_text(HARNESS)
        subprocess.run([*compiler(), '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 'h.so'], check=True)
        cls.lib = ctypes.CDLL(str(cls.tmp / 'h.so'))
        cls.lib.rewrite.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def assemble(self, text, name):
        (self.tmp / f'{name}.spvasm').write_text(text)
        subprocess.run([ndsr_spv.tool('spirv-as'), '--target-env', 'vulkan1.1', self.tmp / f'{name}.spvasm', '-o', self.tmp / f'{name}.spv'], check=True)
        b = (self.tmp / f'{name}.spv').read_bytes()
        return (ctypes.c_uint32 * (len(b) // 4)).from_buffer_copy(b)

    def rewrite(self, w):
        cap = len(w) + 4096; out = (ctypes.c_uint32 * cap)(); on = ctypes.c_size_t()
        n = self.lib.rewrite(w, len(w), out, cap, ctypes.byref(on))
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
        w = self.assemble(MODULE, 'in')
        self.validate(bytes(w), 'in')

    def test_only_the_uniform_unread_call(self):   # call 1: push constant address, old value into a dead variable; 2: per-invocation address; 3: old value read
        n, b = self.rewrite(self.assemble(MODULE, 'm'))
        self.assertEqual(n, 1)
        words = self.validate(b, 'm')
        self.assertEqual(self.ops(words, 350), 1)   # OpGroupNonUniformFAdd
        self.assertEqual(self.ops(words, 333), 1)   # OpGroupNonUniformElect
        self.assertEqual(self.ops(words, 57), 3)    # the three calls stay
        self.assertEqual(self.ops(words, 62), self.ops(list(self.assemble(MODULE, 'm2')), 62))   # one store of the sum added, the dead one gone

    def test_fragment_module_left(self):   # a pixel shader's helper invocations would join the sum
        frag = MODULE.replace('OpEntryPoint GLCompute %main "main" %lid', 'OpEntryPoint Fragment %main "main" %lid') \
                     .replace('OpExecutionMode %main LocalSize 64 1 1', 'OpExecutionMode %main OriginUpperLeft')
        n, _ = self.rewrite(self.assemble(frag, 'f'))
        self.assertEqual(n, 0)


if __name__ == '__main__':
    unittest.main()
