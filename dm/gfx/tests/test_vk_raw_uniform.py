#!/usr/bin/env python3
"""vk_android_spv.uniform_raw_loads: a one-block vertex shader with many raw loads looks the pool of each uniform pointer up once and loads directly on one checked
straight path; its own body runs when a check fails. The module before and after is executed (test_vk_raw_global's interpreter) over addresses in and out of the pools:
the same outputs, no physical word read that the shader does not read, and the direct path taken exactly when every word lies in its pointer's pool."""
import random
import sys
import unittest
from unittest import mock
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent / 'tools')]
import test_vk_raw_global as g  # noqa: E402
import vk_android_spv as spv  # noqa: E402

M32, M64 = g.M32, g.M64


def vertex(second=True, offs=(0, 4, 8, 12), far=0, readback=False, extra=None):
    """-> (module bytes, bufs, {input / output variable: io word}). Pointers P = io[0, 1] and Q = io[2, 3]; the vertex input i. out 0..: the words P + i * 16 + offs, those of
    P + i * 16 + 0x40 + far + offs, then (second) with j = the first word & 7: Q + j * 32 + offs, a stage of its own. extra(f, a, ctx): more code before the return"""
    a = g.Asm(); I, U, B = a.int, a.uint, a.bool
    table, io = a.buffer(0), a.buffer(2)
    hl = g.load_helper(a, table)
    pin, pout = a.ty(32, 1, I), a.ty(32, 3, I)
    names = {}
    def var(sc, ty, n): i = a.id(); a.decl.append([59, ty, i, sc]); names[i] = n; return i
    vin = var(1, pin, 200); a.deco.append([71, vin, 30, 0])
    f = g.Fn(a, a.void, [])
    def rd(k): return f.val(124, I, f.val(61, U, f.val(65, a.ptu, io, a.c(I, 0), a.c(I, k))))
    def offset(lo, hi, c):
        if c == 0: return lo, hi
        l = f.val(128, I, lo, a.c(I, c) if isinstance(c, int) else c[0])
        return l, f.val(128, I, hi, f.val(169, I, f.val(176, B, f.val(124, U, l), f.val(124, U, lo)), a.c(I, 1), a.c(I, 0)))
    n_out = [0]
    def out(v):
        o = var(3, pout, 100 + n_out[0]); a.deco.append([71, o, 30, n_out[0]]); n_out[0] += 1
        f.op(62, o, v); return o
    def call(lo, hi): return f.val(57, I, hl.id, f.local(I, lo), f.local(I, hi))
    P, Q = (rd(0), rd(1)), (rd(2), rd(3))
    i = f.val(61, I, vin)
    A = offset(*P, (f.val(132, I, i, a.c(I, 16)),))
    r = [call(*offset(*A, c)) for c in offs]
    r += [call(*offset(*A, 0x40 + far + c)) for c in offs]
    for v in r: o = out(v)
    if readback: out(f.val(61, I, o))
    if second:
        j = f.val(199, I, r[0], a.c(I, 7))
        C = offset(*Q, (f.val(132, I, j, a.c(I, 32)),))
        for v in [call(*offset(*C, c)) for c in offs]: out(v)
    if extra: extra(f, a, dict(r=r, P=P, i=i, call=call, out=out, offset=offset, var=var))
    f.op(253)
    data = a.data(f)
    # the entry point as a vertex shader's, with its interface
    m = spv.Module(data); lit = spv.lit_string('main')
    m.ins = [x for x in m.ins if x[0] & 0xffff != 16]   # (OpExecutionMode LocalSize)
    for k, x in enumerate(m.ins):
        if x[0] & 0xffff == 15: m.ins[k] = [(3 + len(lit) + len(names)) << 16 | 15, 0, x[2], *lit, *names]
    m.index()
    return m.data(), {table: 'tab', io: 'io'}, names


_kept = {}


def run(data, bufs, names, table, io):
    m, fns = _kept.setdefault(data, (spv.Module(data), {})); it = g.Interp(m, table, bufs, io); it.fns = fns
    for v, n in names.items(): it.glob[v] = ('io', n)
    it.call(m.entry_function(), [])
    return {k: v for k, v in it.io.items() if k >= 100 and k < 200}, it.reads


def convert(data):
    m = spv.Module(data); st = spv.raw_global_memory(m)
    return m.data(), st


class UniformRaw(unittest.TestCase):
    def valid(self, data):
        v = g.spirv_val(data)
        if v: self.assertEqual(v[0], 0, v[1])

    def test_shape(self):
        """what is found, and what the module holds: one unrolled search a pointer (no loop of its own), the shader's body after it in the cached form"""
        data, _, _ = vertex(); self.valid(data)
        with mock.patch.object(spv, 'group_raw_loads', lambda m, shapes: None): new, st = convert(data)
        self.valid(new)
        self.assertEqual(st['uniform'], {'calls': 12, 'bases': 2, 'stages': 2, 'groups': 2})   # (the words at + 0 and at + 0x40 lie within one span)
        self.assertEqual(sum(st['runs'][k] * int(k) for k in st['runs']), 12, 'the body that stays goes through cache_raw_loads')
        m = spv.Module(new); a, e = m.function_range(m.entry_function()); ops = [x[0] & 0xffff for x in m.ins[a:e + 1]]
        self.assertEqual((ops.count(spv.OP_CONVERT_U_TO_PTR), ops.count(spv.OP_LOOP_MERGE)), (3, 0), 'three loads of four words')
        again, st2 = convert(new)
        self.assertNotIn('uniform', st2 or {}); self.assertEqual(again, new, 'a second run leaves the module as it is')

    def same(self, pools, **kw):
        """the outputs before and after, over pointers and indexes in and out of the pools, at their edges and across a 4 GiB line"""
        rnd = random.Random(3); kinds = {'one body': 0, 'both': 0}
        data, bufs, names = vertex(**kw); new, st = convert(data); self.assertIn('uniform', st)
        self.valid(new)
        table = g.pool_table(pools); near = pools if len(pools) < 100 else pools[:2] + pools[-2:]
        ads = g.addresses(near, rnd); good = [s + 0x2000 for s, _, _ in near]
        for n, p in enumerate(ads + good):
            for q, i in ((ads[(n * 7 + 3) % len(ads)], (0, 3)[n % 2]), (good[n % len(good)], 0xffff_ffff if n % 3 else 1)):
                io = {0: p & M32, 1: p >> 32, 2: q & M32, 3: q >> 32, 200: i}
                want, wr = run(data, bufs, names, table, io); got, gr = run(new, bufs, names, table, io)
                self.assertEqual(got, want, f'{kw} P {p:#x} Q {q:#x} i {i}')
                self.assertLessEqual(set(gr), set(wr), 'a physical word the shader does not read')
                self.assertGreaterEqual(len(gr), len(wr))
                kinds['both' if len(gr) > len(wr) else 'one body'] += 1
        self.assertGreater(min(kinds.values()), 10, kinds)

    def test_same_outputs(self): self.same(g.some_pools(40))
    def test_same_outputs_far(self): self.same(g.some_pools(40), far=0xf80)   # (a group cut at the span)
    def test_same_outputs_gaps(self): self.same(g.some_pools(40), offs=(0, 4, 12, 0x20))
    def test_same_outputs_readback(self): self.same(g.some_pools(40), readback=True)   # (an output read after its store)
    def test_same_outputs_full_table(self): self.same(g.some_pools(g.XL_ENTRIES - 1))   # (as many pools as the translator's own search covers)

    def test_own_body_when_a_pointer_misses(self):
        """a pointer in no pool: the checks fail, no word is read before the shader's own body, whose reads are the original's in their order"""
        data, bufs, names = vertex(); new, _ = convert(data); pools = g.some_pools(40); table = g.pool_table(pools)
        good = pools[3][0] + 0x1000
        io = {0: 0x1000, 1: 0, 2: good & M32, 3: good >> 32, 200: 1}
        self.assertEqual(run(new, bufs, names, table, io), run(data, bufs, names, table, io))
        io = {0: good & M32, 1: good >> 32, 2: 0x1000, 3: 0, 200: 1}   # the second stage's pointer: the first stage has read the words its checks and the second's need, no others
        (o0, r0), (o1, r1) = run(data, bufs, names, table, io), run(new, bufs, names, table, io)
        self.assertEqual((o1, r1[-len(r0):]), (o0, r0)); self.assertEqual(r1[:-len(r0)], r0[:4])

    def test_id_operands(self):
        """an extended instruction's operands and a dynamic index are uses (opcodes 12 and 77 lie beside the debug and annotation ones)"""
        self.assertEqual(tuple(spv.id_operands([6 << 16 | 12, 1, 2, 3, 40, 5])), (3, 5))
        self.assertEqual(tuple(spv.id_operands([5 << 16 | 77, 1, 2, 3, 4])), (3, 4))
        self.assertEqual(tuple(spv.id_operands([4 << 16 | 71, 1, 30, 0])), ())

    def test_declined(self):
        """a pointer a raw load gives, a pointer a vertex input chooses, a memory write, too few loads: the module keeps cache_raw_loads' form alone"""
        def chased(f, a, c): c['out'](c['call'](c['r'][0], c['r'][1]))
        def picked(f, a, c):
            q = f.val(169, a.int, f.val(170, a.bool, c['i'], a.c(a.int, 0)), *c['P']); c['out'](c['call'](q, c['P'][1]))
        def writes(f, a, c):
            p = next(d for d in a.decl if d[0] == 59 and d[3] == 12)
            f.op(62, f.val(65, a.ptu, p[2], a.c(a.int, 0), a.c(a.int, 9)), f.val(124, a.uint, c['r'][0]))
        for why, kw in (('chased', {'extra': chased}), ('picked', {'extra': picked}), ('writes', {'extra': writes}), ('few', {'second': False})):
            new, st = convert(vertex(**kw)[0]); self.valid(new)
            self.assertNotIn('uniform', st, why)


if __name__ == '__main__':
    unittest.main()
