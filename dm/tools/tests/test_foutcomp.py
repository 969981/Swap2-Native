"""dm/gfx/vk_android/vka_foutcomp.h (the components of each colour output a pixel shader stores, which vka_draw.c ANDs with each target's write mask): pixel
modules assembled with spirv-as and read through ctypes. A component stored through an access chain with a constant index counts; a whole store counts every
component of the output's type; an index that is not a constant, a copy into an output and an output never stored keep all four; the second output of
dual-source blending is left out. Needs a C compiler and spirv-as (PATH, ANDROID_NDK_HOME or ~/android-ndk-*); skips otherwise. The device run checks the pictures."""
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
#include "vka_foutcomp.h"
#define EXPORT __attribute__((visibility("default")))
EXPORT uint32_t comp(const uint32_t *w, size_t nw) { return vka_fout_comp(w, nw); }
'''

HEAD = '''
OpCapability Shader
OpMemoryModel Logical GLSL450
OpEntryPoint Fragment %main "main" %o0 %o1 %o2 %ix
OpExecutionMode %main OriginUpperLeft
OpDecorate %o0 Location 0
OpDecorate %o1 Location {L1}
{IDX}
OpDecorate %o2 Location 2
OpDecorate %ix Location 0
OpDecorate %ix Flat
%void = OpTypeVoid
%fn = OpTypeFunction %void
%f32 = OpTypeFloat 32
%u32 = OpTypeInt 32 0
%v4 = OpTypeVector %f32 4
%pv4 = OpTypePointer Output %v4
%pf = OpTypePointer Output %f32
%pin = OpTypePointer Input %u32
%fv4 = OpTypePointer Function %v4
%o0 = OpVariable %pv4 Output
%o1 = OpVariable %pv4 Output
%o2 = OpVariable %pf Output
%ix = OpVariable %pin Input
%c0 = OpConstant %u32 0
%c1 = OpConstant %u32 1
%c2 = OpConstant %u32 2
%c3 = OpConstant %u32 3
%one = OpConstant %f32 1
%vone = OpConstantComposite %v4 %one %one %one %one
%main = OpFunction %void None %fn
%lbl = OpLabel
%tmp = OpVariable %fv4 Function
'''
TAIL = '''
OpReturn
OpFunctionEnd
'''


def compiler():
    if os.name == 'nt': return None
    if sys.platform == 'darwin': return ['xcrun', 'clang']
    cc = shutil.which('clang') or shutil.which('cc')
    return [cc] if cc else None


@unittest.skipUnless(compiler() and ndsr_spv.tool('spirv-as'), 'no C compiler or no spirv-as')
class FoutComp(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        src = cls.tmp / 'h.c'; src.write_text(HARNESS)
        subprocess.run([*compiler(), '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 'h.so'], check=True)
        cls.lib = ctypes.CDLL(str(cls.tmp / 'h.so'))
        cls.lib.comp.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_size_t]
        cls.lib.comp.restype = ctypes.c_uint32

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def comp(self, body, name, l1=1, index1=False):
        text = HEAD.replace('{L1}', str(l1)).replace('{IDX}', 'OpDecorate %o1 Index 1' if index1 else '') + body + TAIL
        (self.tmp / f'{name}.spvasm').write_text(text)
        subprocess.run([ndsr_spv.tool('spirv-as'), '--target-env', 'vulkan1.1', self.tmp / f'{name}.spvasm', '-o', self.tmp / f'{name}.spv'], check=True)
        b = (self.tmp / f'{name}.spv').read_bytes()
        w = (ctypes.c_uint32 * (len(b) // 4)).from_buffer_copy(b)
        return self.lib.comp(w, len(w))

    def test_components_through_access_chains(self):   # o0: R only; o1: R, G and B (no A); o2 (a float) stored whole: R
        body = '''%a = OpAccessChain %pf %o0 %c0
OpStore %a %one
%b0 = OpAccessChain %pf %o1 %c0
OpStore %b0 %one
%b1 = OpAccessChain %pf %o1 %c1
OpStore %b1 %one
%b2 = OpAccessChain %pf %o1 %c2
OpStore %b2 %one
OpStore %o2 %one
'''
        self.assertEqual(self.comp(body, 'chains'), 0xfffff171)

    def test_whole_store_and_unfollowed(self):   # o0 whole: all four; o1 by an index not a constant: all four; o2 never stored: all four
        body = '''OpStore %o0 %vone
%i = OpLoad %u32 %ix
%b = OpAccessChain %pf %o1 %i
OpStore %b %one
'''
        self.assertEqual(self.comp(body, 'whole'), 0xffffffff)

    def test_copy_into_an_output_is_not_followed(self):   # o0 written by OpCopyMemory as well as one component: all four
        body = '''OpStore %tmp %vone
OpCopyMemory %o0 %tmp
%a = OpAccessChain %pf %o0 %c3
OpStore %a %one
%b = OpAccessChain %pf %o1 %c3
OpStore %b %one
'''
        self.assertEqual(self.comp(body, 'copy'), 0xffffff8f)

    def test_dual_source_second_output_left_out(self):   # o1 at location 0 index 1 (A only) does not narrow location 0, which o0 writes in G
        body = '''%a = OpAccessChain %pf %o0 %c1
OpStore %a %one
%b = OpAccessChain %pf %o1 %c3
OpStore %b %one
'''
        self.assertEqual(self.comp(body, 'dual', l1=0, index1=True), 0xfffffff2)

    def test_not_spirv(self):
        w = (ctypes.c_uint32 * 8)(1, 2, 3, 4, 5, 6, 7, 8)
        self.assertEqual(self.lib.comp(w, 8), 0xffffffff)


if __name__ == '__main__':
    unittest.main()
