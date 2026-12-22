"""Workgroup arrays without a memory layout (vk_android_spv.py plain_workgroup_arrays): a shared uint[8] that has a constant buffer field's type (ArrayStride 16), which
Vulkan 1.3 forbids, gets a type of its own; a module without one comes back as it was."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'tools'))
import vk_android_spv as spv  # noqa: E402

SHADER = '''#version 450
layout(local_size_x = 8) in;
layout(set = 0, binding = 0, std140) uniform C { uint k[8]; } c;
layout(set = 0, binding = 1, std430) buffer Out { uint w[]; } dst;
shared uint a[8];
shared uint b[8];
shared uint other[4];
void main()
{
    uint i = gl_LocalInvocationIndex;
    a[i] = c.k[i]; b[7u - i] = c.k[i] * 3u; atomicAdd(other[i & 3u], 1u);
    barrier();
    dst.w[i] = a[7u - i] + b[i] + other[i & 3u];
}
'''


def shared_type(m):   # as the translator declares it: the shared arrays of 8 with the constant buffer field's array type
    strided = next(t for t in m.types if m.op(t) == spv.OP_TYPE_ARRAY and m.decos.get(t, {}).get(spv.DEC_ARRAY_STRIDE) == [16])
    n = m.consts[m.types[strided][3]][1]
    decl = m.types[strided]; m.ins = [x for x in m.ins if x is not decl]   # declared before the pointers: right after its length
    m.ins.insert(next(k for k, x in enumerate(m.ins) if x[0] & 0xffff == spv.OP_CONSTANT and x[2] == decl[3]) + 1, decl)
    for x in m.ins:
        if x[0] & 0xffff == spv.OP_TYPE_POINTER and x[2] == spv.SC_WORKGROUP and m.op(x[3]) == spv.OP_TYPE_ARRAY and m.consts[m.types[x[3]][3]][1] == n: x[3] = strided
    return spv.Module(m.data())


def valid(d, data):
    (d / 'm.spv').write_bytes(data)
    r = subprocess.run(['spirv-val', '--target-env', 'vulkan1.3', str(d / 'm.spv')], capture_output=True, text=True)
    return r.returncode == 0, r.stdout + r.stderr


@unittest.skipUnless(shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs glslang and SPIRV-Tools')
class WorkgroupLayout(unittest.TestCase):
    def test_shared_type_is_split(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); (d / 's.comp').write_text(SHADER)
            subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.3', str(d / 's.comp'), '-o', str(d / 's.spv')], check=True, capture_output=True)
            plain = (d / 's.spv').read_bytes()
            self.assertIs(spv.plain_workgroup_arrays(plain), plain)   # nothing to do: the same bytes
            m = shared_type(spv.Module(plain)); bad = m.data()
            if valid(d, bad)[0]: self.skipTest('this spirv-val does not check VUID-StandaloneSpirv-None-10684')
            fixed = spv.plain_workgroup_arrays(bad); ok, text = valid(d, fixed)
            self.assertTrue(ok, text)
            n = spv.Module(fixed)
            for v, (ptr, sc) in n.vars.items():
                if sc == spv.SC_WORKGROUP: self.assertNotIn(spv.DEC_ARRAY_STRIDE, n.decos.get(n.pointee(ptr)[1], {}))
            body = lambda q: [x for x in q.ins[next(k for k, y in enumerate(q.ins) if y[0] & 0xffff == spv.OP_FUNCTION):]]   # noqa: E731
            self.assertEqual(body(n), body(m))   # the code is untouched: only declarations change
            self.assertEqual(spv.workgroup_bytes(n), spv.workgroup_bytes(m))
            self.assertIs(spv.plain_workgroup_arrays(fixed), fixed)


if __name__ == '__main__':
    unittest.main()
