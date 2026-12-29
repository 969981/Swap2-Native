#!/usr/bin/env python3
"""Switch 2 task / mesh programs through the offline translator (dmsh_xlate, arch sm86, stage ts / ms): the stage memory instructions 0x923 / 0x927
(Ryujinx Instructions/InstEmitAmpereMesh.cs) in hand-encoded programs, emitted as SPV_EXT_mesh_shader TaskEXT / MeshEXT entry points (CodeGen/Spirv/SpirvMeshEntry.cs)
that must pass spirv-val --target-env vulkan1.3 (SPIRV_VAL, default spirv-val on PATH), and forms the translator refuses. Needs DMSH_TEST_XLATE (the translator)
like the other translator tests."""
import json, os, shutil, struct, subprocess, tempfile, unittest
from pathlib import Path

EXIT = (0x000fea0003800000, 0x000000000000794d)   # hi, lo: EXIT
RZ = 255
CTL = (1 << 41) | (7 << 46) | (7 << 49)   # control bits: stall 1, no write or read barrier, no wait
STAGE_LOAD, STAGE_STORE = 0x923, 0x927
HEADER, TASK_READ, TASK_WRITE, PLANES, INDICES, COUNTS = 0x7800, 0x3800, 0xb800, 0xf800, 0x8000, 0x8800   # the mode words (bits 64..95)
VAL = os.environ.get('SPIRV_VAL') or shutil.which('spirv-val')


def inst(hi, lo): return struct.pack('<QQ', lo, hi)


def stage(op, mode, rd=0, ra=RZ, rb=0, imm=0):
    """0x923 Rd, [Ra + imm] / 0x927 [Ra + imm], Rb, unpredicated"""
    return inst(mode | CTL, op | 0x7000 | rd << 16 | ra << 24 | rb << 32 | imm << 40)


def program(*insts): return bytes(0x80) + b''.join(insts) + inst(*EXIT)   # a zero SPH (no local memory), as the code area of a graphics stage


# SPIR-V numbers the checks read
OP_ENTRY_POINT, OP_EXECUTION_MODE, OP_DECORATE, OP_VARIABLE, OP_EMIT_MESH_TASKS, OP_SET_MESH_OUTPUTS = 15, 16, 71, 59, 5294, 5295
MODEL_TASK, MODEL_MESH = 5364, 5365
MODE_LOCAL_SIZE, MODE_OUTPUT_VERTICES, MODE_OUTPUT_PRIMITIVES, MODE_OUTPUT_TRIANGLES, MODE_OUTPUT_POINTS = 17, 26, 5270, 5298, 27
OP_MEMBER_DECORATE = 72
DEC_SPEC_ID, DEC_BUILTIN, DEC_INVARIANT, DEC_LOCATION, DEC_PER_PRIMITIVE = 1, 11, 18, 30, 5271
BUILTIN_POSITION, BUILTIN_PRIMITIVE_TRIANGLE_INDICES, BUILTIN_PRIMITIVE_POINT_INDICES, BUILTIN_CULL_PRIMITIVE, BUILTIN_POINT_SIZE = 0, 5296, 5294, 5299, 1
SC_TASK_PAYLOAD = 5402
SC_WORKGROUP, OP_CONSTANT, OP_TYPE_ARRAY, OP_TYPE_POINTER = 4, 43, 28, 32
OP_ISUB = 130


def parse(spv):
    """→ {opcode: [operand word lists]} of a SPIR-V module"""
    w = struct.unpack(f'<{len(spv) // 4}I', spv)
    ops, i = {}, 5
    while i < len(w):
        n = w[i] >> 16
        ops.setdefault(w[i] & 0xffff, []).append(list(w[i + 1:i + n]))
        i += max(1, n)
    return w[1], ops


@unittest.skipUnless(os.environ.get('DMSH_TEST_XLATE'), 'set DMSH_TEST_XLATE to the offline translator')
class Mesh(unittest.TestCase):
    def run_jobs(self, code, **job):
        d = tempfile.mkdtemp(prefix='ampere_mesh_'); self.addCleanup(shutil.rmtree, d, True)
        work = Path(d); (work / 'k.bin').write_bytes(code)
        j = dict(key='k', code=str(work / 'k.bin'), arch='sm86', tex={}, img={}, attr={}, fout={}, debug=True, subgroup_size=64, ssbo_align=64, gs_passthrough=False)
        j.update(job)
        (work / 'jobs.json').write_text(json.dumps([j]))
        r = subprocess.run([os.environ['DMSH_TEST_XLATE'], str(work / 'jobs.json'), d], capture_output=True, text=True)
        return r, work

    def translate(self, code, **job):
        r, work = self.run_jobs(code, **job)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        spv = (work / 'k.spv').read_bytes()
        if VAL:
            v = subprocess.run([VAL, '--target-env', 'vulkan1.3', str(work / 'k.spv')], capture_output=True, text=True)
            self.assertEqual(v.returncode, 0, v.stdout + v.stderr)
        return parse(spv), json.loads((work / 'k.res.json').read_text())

    def refused(self, code, text, **job):
        r, work = self.run_jobs(code, **job)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn('[RED] k: NotSupportedException', r.stderr)
        self.assertIn(text, r.stderr)
        self.assertFalse((work / 'k.spv').exists())

    # A task: its workgroup index (header word 0) into the payload at 0x10, and as the mesh workgroups to launch (+4)
    TASK = program(stage(STAGE_LOAD, HEADER, rd=0), stage(STAGE_STORE, TASK_WRITE, rb=0, imm=0x10), stage(STAGE_STORE, TASK_WRITE, rb=0, imm=4))

    def test_task(self):
        (version, ops), res = self.translate(self.TASK, stage='ts', local=[32, 1, 1], mesh=[0, 0, 64])
        self.assertEqual(version, 0x10400)   # SPV_EXT_mesh_shader takes SPIR-V 1.4
        self.assertEqual([e[0] for e in ops[OP_ENTRY_POINT]], [MODEL_TASK])
        self.assertIn([ops[OP_ENTRY_POINT][0][1], MODE_LOCAL_SIZE, 32, 1, 1], ops[OP_EXECUTION_MODE])
        self.assertEqual(len(ops[OP_EMIT_MESH_TASKS]), 1)
        payload = [v for v in ops[OP_VARIABLE] if v[2] == SC_TASK_PAYLOAD]
        self.assertEqual(len(payload), 1)
        self.assertEqual(ops[OP_EMIT_MESH_TASKS][0][3], payload[0][1])   # the payload goes with the launch
        self.assertEqual(res['stage'], 'ts')

    # A mesh program: its index (task memory word 0), a payload word by it, the four position planes and the generic planes of vertex 0, one per-primitive value of
    # primitive 0, triangle 0's indices (bytes 4..6) and the primitive count (byte 3)
    MESH = program(stage(STAGE_LOAD, TASK_READ, rd=1), stage(STAGE_LOAD, TASK_READ, rd=2, ra=1, imm=0x10),
                   *[stage(STAGE_STORE, PLANES, rb=2, imm=0x80 * p) for p in range(6)],
                   stage(STAGE_STORE, PLANES, rb=2, imm=2 * 6 * 0x80),   # 64 vertices: 2 chunks of 6 planes, then the per-primitive chunk
                   stage(STAGE_STORE, INDICES, rb=RZ, imm=4), stage(STAGE_STORE, INDICES, rb=1, imm=5), stage(STAGE_STORE, INDICES, rb=2, imm=6),
                   stage(STAGE_STORE, COUNTS, rb=1, imm=3))
    MESH_LAYOUT = [64, 32, 64, 0, 1, 2, 3, 4, 5, -1, 8, -3, 9, -2, 3]   # g0.xy per vertex, g1.xy per primitive (values 0 and 2; 1 has no output), g3 padded

    def test_mesh(self):
        (version, ops), res = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=self.MESH_LAYOUT, gl_depth_spec=0)
        self.assertEqual(version, 0x10400)
        ep = ops[OP_ENTRY_POINT][0]
        self.assertEqual(ep[0], MODEL_MESH)
        modes = {m[1]: m[2:] for m in ops[OP_EXECUTION_MODE] if m[0] == ep[1]}
        self.assertEqual(modes[MODE_OUTPUT_VERTICES], [64])
        self.assertEqual(modes[MODE_OUTPUT_PRIMITIVES], [32])
        self.assertIn(MODE_OUTPUT_TRIANGLES, modes)
        self.assertEqual(len(ops[OP_SET_MESH_OUTPUTS]), 1)
        decos = {}
        for dc in ops[OP_DECORATE]: decos.setdefault(dc[0], {})[dc[1]] = dc[2:]
        locations = {d[DEC_LOCATION][0]: DEC_PER_PRIMITIVE in d for d in decos.values() if DEC_LOCATION in d}
        self.assertEqual(locations, {0: False, 1: True, 3: False})   # per vertex g0 and the padded g3, per primitive g1
        self.assertTrue(any(d.get(DEC_BUILTIN) == [BUILTIN_PRIMITIVE_TRIANGLE_INDICES] for d in decos.values()))
        self.assertTrue(any(d.get(DEC_SPEC_ID) == [0] for d in decos.values()))   # the GL depth constant
        self.assertEqual(len([v for v in ops[OP_VARIABLE] if v[2] == SC_TASK_PAYLOAD]), 1)
        self.assertEqual(res['mesh'], {'max_vertices': 64, 'max_primitives': 32, 'vertex_locations': [0, 3], 'primitive_locations': [1]})
        # SPIR-V 1.4: the entry point lists every global variable
        self.assertEqual(set(ep[2 + (len(b'main') + 4) // 4:]), {v[1] for v in ops[OP_VARIABLE] if v[2] != 7})

    def test_mesh_primitive_id(self):   # Resident Evil Requiem's mesh programs: per-primitive value 0 the primitive ID (code 133), value 2 g1.x
        (_, ops), res = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, 4, 5, -1, 133, -3, 8, -2, 3])
        decos = {}
        for dc in ops[OP_DECORATE]: decos.setdefault(dc[0], {})[dc[1]] = dc[2:]
        prim_id = [v for v, d in decos.items() if d.get(DEC_BUILTIN) == [7]]   # BuiltIn PrimitiveId
        self.assertEqual(len(prim_id), 1); self.assertIn(DEC_PER_PRIMITIVE, decos[prim_id[0]])
        self.assertEqual(res['mesh']['primitive_locations'], [1])
        self.refused(self.MESH, 'plane code out of range', stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, 133, -1, 8])   # per vertex it is not known
        # the compute fallback (vk_android_mesh.py): its pulling vertex stage hands the primitive ID on as a flat int at DMSH_VK_MESH_PRIMITIVE_ID_LOCATION
        import sys; sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools')); import vk_android_mesh
        r, work = self.run_jobs(self.MESH, stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, 4, 5, -1, 133, -3, 8, -2, 3])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        _, vs, _ = vk_android_mesh.lower((work / 'k.spv').read_bytes())
        vparsed = parse(vs)
        vdecos = {}
        for dc in vparsed[1][OP_DECORATE]: vdecos.setdefault(dc[0], {})[dc[1]] = dc[2:]
        self.assertTrue(any(d.get(DEC_LOCATION) == [vk_android_mesh.PRIMITIVE_ID_LOCATION] and 14 in d for d in vdecos.values()), vdecos)
        if VAL:
            (work / 'v.spv').write_bytes(vs)
            v = subprocess.run([VAL, '--target-env', 'vulkan1.3', str(work / 'v.spv')], capture_output=True, text=True)
            self.assertEqual(v.returncode, 0, v.stdout + v.stderr)

    def fallback(self, layout, **job):
        """The compute fallback (vk_android_mesh.py) of a mesh program and its pulling vertex stage, through vk_android_build's last steps and spirv-val → (cs, vs) parsed"""
        import sys; sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools')); import vk_android_mesh, vk_android_spv
        r, work = self.run_jobs(self.MESH, stage='ms', local=[32, 1, 1], mesh=layout, **job)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        data = (work / 'k.spv').read_bytes()
        m = vk_android_spv.Module(data)
        vk_android_spv.defer_mesh_plane_stores(m)   # (as vk_android_build.finish: the deferral first, which the compute form undoes)
        cs, vs, _ = vk_android_mesh.lower(m.data())
        out = []
        for name, d in (('cs', vk_android_spv.plain_workgroup_arrays(cs)), ('vs', vs)):
            if VAL:
                (work / (name + '.spv')).write_bytes(d)
                v = subprocess.run([VAL, '--target-env', 'vulkan1.3', str(work / (name + '.spv'))], capture_output=True, text=True)
                self.assertEqual(v.returncode, 0, name + ': ' + v.stdout + v.stderr)
            out.append(parse(d)[1])
        return out

    @staticmethod
    def decorations(ops):
        decos = {}
        for dc in ops[OP_DECORATE]: decos.setdefault(dc[0], {})[dc[1]] = dc[2:]
        return decos

    def test_mesh_viewport_mask(self):   # Final Fantasy VII Rebirth's 306 mesh programs: the per-primitive viewport mask (code 134, the last value) culls the primitive
        for layout in ([64, 32, 64, 0, 1, 2, 3, 4, 5, -1, 134],   # the mask alone (288 programs)
                       [64, 32, 64, 0, 1, 2, 3, 8, 9, -1, 4, 134]):   # g0.x per primitive, then the mask (18)
            with self.subTest(layout=layout):
                (_, ops), res = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=layout)
                decos = self.decorations(ops)
                cull = [v for v, d in decos.items() if d.get(DEC_BUILTIN) == [BUILTIN_CULL_PRIMITIVE]]
                self.assertEqual(len(cull), 1); self.assertIn(DEC_PER_PRIMITIVE, decos[cull[0]])
                self.assertIn(MODE_OUTPUT_TRIANGLES, [m[1] for m in ops[OP_EXECUTION_MODE]])
                self.assertEqual(res['mesh']['primitive_locations'], [0] if 4 in layout[layout.index(-1):] else [])   # the mask is no location
                cs, vs = self.fallback(layout)
                self.assertNotIn(BUILTIN_CULL_PRIMITIVE, [d[2] for d in cs[OP_DECORATE] if d[1] == DEC_BUILTIN])   # (a uint member of the output buffer)
                self.assertIn(170, cs)   # IEqual: (mask & 1) == 0 kept in the direct stores, not the raw word
        self.refused(self.POINTS, 'point mesh program with a viewport mask', stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 132, 0, 1, 2, 3, -1, 134], mesh_topology=1)
        self.refused(self.MESH, 'plane code out of range', stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, 4, 134])   # not per vertex

    def metal(self, layout, **job):
        """The Mac route of a mesh program: SPIRV-Cross with dmsh_build.py's options (XC), then the Metal compiler; fails the test on an error"""
        cross = Path(__file__).resolve().parents[1] / 'tools/spirv_cross_bin/spirv-cross'
        if not cross.exists() or not shutil.which('xcrun'): return
        r, work = self.run_jobs(self.MESH, stage='ms', local=[32, 1, 1], mesh=layout, **job)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        r = subprocess.run([str(cross), '--msl', '--msl-version', '20300', '--msl-argument-buffers', '--msl-texture-buffer-native', '--msl-pad-fragment-output',
                            str(work / 'k.spv'), '--output', str(work / 'k.metal')], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        r = subprocess.run(['xcrun', '-sdk', 'macosx', 'metal', '-c', '-fmodules-cache-path=' + str(work / 'mc'), str(work / 'k.metal'), '-o', str(work / 'k.air')],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[:2000])

    def test_mesh_clip_cull_distances(self):   # Yoshi and the Mysterious Book's clip distance 0 (code 136), Final Fantasy VII Rebirth's cull distance 7 (151)
        OP_FORD_LESS_THAN, OP_NAME = 184, 5
        def wg_names(ops):
            names = {n[0]: bytes(struct.pack(f'<{len(n) - 1}I', *n[1:])).split(b'\0')[0].decode() for n in ops[OP_NAME]}
            return {names.get(v[1]) for v in ops[OP_VARIABLE] if v[2] == SC_WORKGROUP}
        # a clip distance: BuiltIn ClipDistance, the member after Position, which the fallback's pulling vertex stage carries on
        layout = [64, 32, 64, 0, 1, 2, 3, 4, 136]
        (_, ops), res = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=layout)
        self.assertIn([32], ops[17]); self.assertNotIn([33], ops[17])   # OpCapability ClipDistance, not CullDistance
        blocks = [d[0] for d in ops[OP_MEMBER_DECORATE] if d[1:4] == [0, DEC_BUILTIN, BUILTIN_POSITION]]
        self.assertIn([blocks[0], 1, DEC_BUILTIN, 3], ops[OP_MEMBER_DECORATE])
        self.assertEqual(res['mesh']['vertex_locations'], [0])   # a distance is no location
        cs, vs = self.fallback(layout)
        self.assertNotIn([32], cs[17])   # the compute form does not ask for it
        self.assertIn(3, [d[2] for d in vs[OP_DECORATE] if d[1] == DEC_BUILTIN]); self.assertIn([32], vs[17])
        self.metal(layout)
        # a cull distance: no BuiltIn CullDistance (Metal has none, a device may lack it) but a workgroup copy, tested at the three corners into CullPrimitiveEXT
        for layout, slots in (([64, 32, 64, 0, 1, 2, 3, 4, 151], 1), ([64, 32, 64, 0, 1, 2, 3, 4, 145, 151], 2), ([64, 32, 64, 0, 1, 2, 3, 136, 145], 1),
                              ([64, 32, 64, 0, 1, 2, 3, 4, 151, -1, 134], 1)):   # (two cull slots; a clip and a cull slot; the viewport mask beside: joined in the epilogue)
            with self.subTest(layout=layout):
                (_, ops), res = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=layout)
                self.assertNotIn([33], ops[17])
                self.assertNotIn(4, [d[3] for d in ops[OP_MEMBER_DECORATE] if d[2] == DEC_BUILTIN])
                decos = self.decorations(ops)
                cull = [v for v, d in decos.items() if d.get(DEC_BUILTIN) == [BUILTIN_CULL_PRIMITIVE]]
                self.assertEqual(len(cull), 1); self.assertIn(DEC_PER_PRIMITIVE, decos[cull[0]])
                self.assertIn('mesh_cull_distance', wg_names(ops))
                self.assertEqual('mesh_viewport_mask' in wg_names(ops), 134 in layout)
                self.assertEqual(len(ops[OP_FORD_LESS_THAN]), 3 * slots)   # (the three corners of each slot)
                cs, vs = self.fallback(layout)
                self.assertNotIn(4, [d[2] for d in vs[OP_DECORATE] if d[1] == DEC_BUILTIN]); self.assertNotIn([33], vs[17])
                self.metal(layout)
        self.metal([64, 32, 64, 0, 1, 2, 3, 4, 5, -1, 134])
        # points: the one corner
        (_, ops), _ = self.translate(self.POINTS, stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 132, 0, 1, 2, 3, 151], mesh_topology=1)
        self.assertEqual(len(ops[OP_FORD_LESS_THAN]), 1)
        self.refused(self.MESH, 'both clip and cull', stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, 136, 144])   # one slot is one or the other
        self.refused(self.MESH, 'plane code out of range', stage='ms', local=[32, 1, 1], mesh=[64, 32, 64, 0, 1, 2, 3, -1, 136])   # not per primitive

    def test_mesh_position_invariant(self):   # under relaxed precision, as the vertex stages' gl_Position: a depth pre-pass and then EQUAL must see the same position
        for reduced in (True, False):
            with self.subTest(reduced=reduced):
                (_, ops), _ = self.translate(self.MESH, stage='ms', local=[32, 1, 1], mesh=self.MESH_LAYOUT, gl_depth_spec=0, reduced=reduced)
                md = ops[OP_MEMBER_DECORATE]
                blocks = [d[0] for d in md if d[1:4] == [0, DEC_BUILTIN, BUILTIN_POSITION]]
                self.assertEqual(len(blocks), 1)
                self.assertEqual([0, DEC_INVARIANT] in [d[1:3] for d in md if d[0] == blocks[0]], reduced)

    def test_task_reads_back_its_payload(self):   # Zelda's 5d3a096025e375a1: 0x923 with the task memory's mode loads the word the task stored
        (_, ops), _ = self.translate(self.TASK[:-16] + stage(STAGE_LOAD, TASK_WRITE, rd=1, imm=0x10) + stage(STAGE_STORE, TASK_WRITE, rb=1, imm=0x14) + inst(*EXIT),
                                     stage='ts', local=[1, 1, 1], mesh=[0, 0, 128])
        self.assertEqual(len([v for v in ops[OP_VARIABLE] if v[2] == SC_TASK_PAYLOAD]), 1)

    # A point mesh (Zelda's 2582bd7ea6490d33): the point size in plane 0, before position; one index byte per point at 4 + t; the count at byte 3
    POINTS = program(stage(STAGE_LOAD, HEADER, rd=1), *[stage(STAGE_STORE, PLANES, rb=1, imm=0x80 * p) for p in range(5)],
                     stage(STAGE_STORE, INDICES, rb=RZ, imm=4), stage(STAGE_STORE, INDICES, rb=1, imm=5), stage(STAGE_STORE, COUNTS, rb=1, imm=3))

    def test_point_mesh(self):
        (_, ops), res = self.translate(self.POINTS, stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 132, 0, 1, 2, 3], mesh_topology=1, gl_depth_spec=0)
        ep = ops[OP_ENTRY_POINT][0]
        modes = {m[1]: m[2:] for m in ops[OP_EXECUTION_MODE] if m[0] == ep[1]}
        self.assertIn(MODE_OUTPUT_POINTS, modes); self.assertNotIn(MODE_OUTPUT_TRIANGLES, modes)
        builtins = [d[2] for d in ops[OP_DECORATE] if d[1] == DEC_BUILTIN]
        self.assertIn(BUILTIN_PRIMITIVE_POINT_INDICES, builtins); self.assertIn(BUILTIN_CULL_PRIMITIVE, builtins)
        self.assertNotIn(BUILTIN_PRIMITIVE_TRIANGLE_INDICES, builtins)
        self.assertIn(BUILTIN_POINT_SIZE, [d[3] for d in ops[OP_MEMBER_DECORATE] if d[1] == 1 and d[2] == DEC_BUILTIN])
        self.assertEqual(res['mesh']['vertex_locations'], [])   # the point size is no generic location

    def test_refused_points_without_size(self):
        self.refused(self.POINTS, 'without a point size plane', stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 0, 1, 2, 3], mesh_topology=1)

    def test_refused_lines(self):
        self.refused(self.POINTS, '2 vertices per primitive', stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 132, 0, 1, 2, 3], mesh_topology=2)

    def test_mesh_reads_back_its_planes(self):   # Resident Evil Requiem's 1bff38897239db8d var30 / var38: 0x923 with the planes' mode loads a position word it stored
        code = program(stage(STAGE_STORE, PLANES, rb=1, imm=0x180), stage(STAGE_LOAD, PLANES, rd=2, imm=0x180), stage(STAGE_STORE, PLANES, rb=2, imm=0x80),
                       stage(STAGE_STORE, COUNTS, rb=RZ, imm=3))
        (_, ops), _ = self.translate(code, stage='ms', local=[32, 1, 1], mesh=[128, 126, 128, 0, 1, 2, 3])
        # Workgroup arrays: the one-word plane memory, the primitive area, and the planes' copy (4 chunks of 4 planes of 32 words, and the word past them)
        lengths = self.workgroup_array_lengths(ops)
        self.assertIn(4 * 4 * 32 + 1, lengths)
        (_, ops), _ = self.translate(program(stage(STAGE_STORE, PLANES, rb=1), stage(STAGE_STORE, COUNTS, rb=RZ, imm=3)), stage='ms', local=[32, 1, 1], mesh=[128, 126, 128, 0, 1, 2, 3])
        self.assertNotIn(4 * 4 * 32 + 1, self.workgroup_array_lengths(ops))   # no copy without a load

    def workgroup_array_lengths(self, ops):
        consts = {c[1]: c[2] for c in ops.get(OP_CONSTANT, [])}
        arrays = {a[0]: consts.get(a[2]) for a in ops.get(OP_TYPE_ARRAY, [])}
        ptrs = {p[0]: p[2] for p in ops.get(OP_TYPE_POINTER, []) if p[1] == SC_WORKGROUP}
        return [arrays.get(ptrs[v[0]]) for v in ops[OP_VARIABLE] if v[2] == SC_WORKGROUP and v[0] in ptrs]

    def test_mesh_shared_area(self):   # Final Fantasy VII Rebirth's mesh programs: 0xb800 stores and loads right after the planes (control +0x5c bytes, job mesh_shared)
        code = program(stage(STAGE_STORE, TASK_WRITE, rb=1, imm=0x800), stage(STAGE_LOAD, TASK_WRITE, rd=2, imm=0x804), stage(STAGE_STORE, PLANES, rb=2),
                       stage(STAGE_STORE, COUNTS, rb=RZ, imm=3))
        # 4 chunks of 4 planes of 32 words end at 0x800: the area's 384 bytes are 96 words, and the word past them
        (_, ops), _ = self.translate(code, stage='ms', local=[32, 1, 1], mesh=[128, 126, 128, 0, 1, 2, 3], mesh_shared=384)
        self.assertIn(96 + 1, self.workgroup_array_lengths(ops))
        # a register address is not folded: its word less the planes' 512 words (OpISub with that constant), so 0x800 is the area's word 0
        (_, ops), _ = self.translate(program(stage(STAGE_LOAD, TASK_WRITE, rd=2, ra=3, imm=0x800), stage(STAGE_STORE, PLANES, rb=2), stage(STAGE_STORE, COUNTS, rb=RZ, imm=3)),
                                     stage='ms', local=[32, 1, 1], mesh=[128, 126, 128, 0, 1, 2, 3], mesh_shared=384)
        consts = {c[1]: c[2] for c in ops.get(OP_CONSTANT, []) if len(c) == 3}
        self.assertTrue(any(consts.get(o[3]) == 4 * 4 * 32 for o in ops.get(OP_ISUB, [])), 'the area is not addressed from the planes\' end')
        self.refused(code, 'with no shared area', stage='ms', local=[32, 1, 1], mesh=[128, 126, 128, 0, 1, 2, 3])
        (_, ops), _ = self.translate(program(stage(STAGE_STORE, PLANES, rb=1), stage(STAGE_STORE, COUNTS, rb=RZ, imm=3)), stage='ms', local=[32, 1, 1],
                                     mesh=[128, 126, 128, 0, 1, 2, 3], mesh_shared=384)
        self.assertNotIn(96 + 1, self.workgroup_array_lengths(ops))   # not declared when the program does not use the mode

    def test_refused_direction(self):   # the primitive area is not read back; the header is not written
        self.refused(program(stage(STAGE_LOAD, INDICES, rd=1, imm=4)), 'load from mesh output mode 0x8000', stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 0, 1, 2, 3])
        self.refused(program(stage(STAGE_STORE, HEADER, rb=1)), 'store to load-only mode 0x7800', stage='ts', local=[32, 1, 1], mesh=[0, 0, 64])

    def test_mesh_without_payload(self):   # a mesh program run without a task reads only its index: no task payload declared
        (_, ops), _ = self.translate(program(stage(STAGE_LOAD, HEADER, rd=1), stage(STAGE_STORE, PLANES, rb=1), stage(STAGE_STORE, COUNTS, rb=RZ, imm=3)),
                                     stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 0, 1, 2, 3])
        self.assertFalse([v for v in ops[OP_VARIABLE] if v[2] == SC_TASK_PAYLOAD])

    def test_refused_mode(self):
        self.refused(program(stage(STAGE_STORE, 0x9800, rb=0)), 'stage memory mode 0x9800', stage='ms', local=[32, 1, 1], mesh=[32, 16, 128, 0, 1, 2, 3])

    def test_refused_window_of_the_other_stage(self):
        self.refused(program(stage(STAGE_LOAD, TASK_READ, rd=1, imm=4)), 'in a task program', stage='ts', local=[32, 1, 1], mesh=[0, 0, 64])
        self.refused(program(stage(STAGE_STORE, PLANES, rb=0)), 'in a task program', stage='ts', local=[32, 1, 1], mesh=[0, 0, 64])

    def test_refused_outside_task_and_mesh(self):
        self.refused(program(stage(STAGE_STORE, PLANES, rb=0)), 'outside a task / mesh program', stage='vs')

    def test_refused_header_word(self):   # only the header word at 0 is known
        self.refused(program(stage(STAGE_LOAD, HEADER, rd=1, imm=4)), 'other than [RZ + 0]', stage='ts', local=[32, 1, 1], mesh=[0, 0, 64])


if __name__ == '__main__':
    unittest.main()
