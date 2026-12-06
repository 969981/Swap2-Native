"""dm/gfx/vk_android/vka_gmpage.h (raw global memory's page map after the pool table, read by the library's table searches as rewritten at module load): the page map built
for a table and looked up as the rewritten shader does, checked against the 13-step search the library's helpers run (vk_android_spv.py loop_pool_search,
_cached_load_fn). Built for the PC with the system's clang and driven through ctypes. Needs no NDK. The SPIR-V rewrite itself was checked on every raw-search module of
Ocarina of Time's library (2,279 modules, 7,457 loops, each passing spirv-val --target-env vulkan1.3); the device run checks the pictures."""
import ctypes
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
ENTRIES = 8192   # vka_draw.c VKA_GMEM_MAP_ENTRIES

HARNESS = r'''
#include "vka_gmpage.h"
#define EXPORT __attribute__((visibility("default")))
static uint32_t pm[1u << VKA_GMPAGE_BITS];
static int sh = 12;
EXPORT int fill(int k, const uint64_t *lo, const uint64_t *hi, int shift, int *lost) { sh = shift; return vka_gmpage_fill(pm, lo, hi, k, shift, lost); }
EXPORT uint32_t entry(uint64_t a) { return vka_gmpage_entry(pm, a, sh); }
'''


def compiler():
    if os.name == 'nt': return None
    if sys.platform == 'darwin': return ['xcrun', 'clang']
    cc = shutil.which('clang') or shutil.which('cc')
    return [cc] if cc else None


def search(lo, hi, a):
    """The library's search over the table: entry 0 empty, entries 1..k the segments, the rest starting at ~0; the last entry starting at or below a, then a in it
    → (index, found)"""
    k = len(lo)
    start = lambda i: 0 if i == 0 else lo[i - 1] if i <= k else (1 << 64) - 1
    i, step = 0, ENTRIES // 2
    while step:
        if start(i + step) <= a: i += step
        step >>= 1
    end = 0 if i == 0 else hi[i - 1]
    return i, a < end


@unittest.skipUnless(compiler(), 'no C compiler')
class PageMap(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = Path(tempfile.mkdtemp())
        src = cls.tmp / 'h.c'; src.write_text(HARNESS)
        subprocess.run([*compiler(), '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-I', REPO / 'dm/gfx/vk_android', src, '-o', cls.tmp / 'h.so'], check=True)
        cls.lib = ctypes.CDLL(str(cls.tmp / 'h.so'))
        cls.lib.fill.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_uint64), ctypes.POINTER(ctypes.c_uint64), ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        cls.lib.entry.argtypes = [ctypes.c_uint64]; cls.lib.entry.restype = ctypes.c_uint32

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.tmp, ignore_errors=True)

    def fill(self, lo, hi, shift=14):
        n = max(len(lo), 1); lost = ctypes.c_int()
        got = self.lib.fill(len(lo), (ctypes.c_uint64 * n)(*lo), (ctypes.c_uint64 * n)(*hi), shift, ctypes.byref(lost))
        return got, lost.value

    def check(self, lo, hi, addrs):
        """Every address the page map answers gets the search's entry, inside it; → the share of addresses in some segment it answers"""
        answered = inside = 0
        for a in addrs:
            e = self.lib.entry(a); i, found = search(lo, hi, a)
            inside += found
            if e:
                self.assertEqual((e, True), (i, found), f'{a:#x}')
                answered += 1
        return answered / max(inside, 1)

    def test_empty(self):
        self.assertEqual(self.fill([], []), (0, 0))
        self.assertEqual(self.lib.entry(0x80000000), 0)

    def test_overlap_and_nesting(self):   # the search takes the last start at or below an address: a page past a nested segment's end goes to the search
        lo = [0x10000, 0x20000, 0x40000, 0x40000, 0x80800]
        hi = [0x90000, 0x21000, 0x50000, 0x48000, 0x81800]
        self.fill(lo, hi, 12)
        self.check(lo, hi, range(0x0, 0xa0000, 0x100))
        self.assertEqual(self.lib.entry(0x10000), 1)
        self.assertEqual(self.lib.entry(0x20800), 2)
        self.assertEqual(self.lib.entry(0x30000), 0)   # in 1 past 2's start: the search answers 2, not in it
        self.assertEqual(self.lib.entry(0x44000), 4)   # equal starts: the later one
        self.assertEqual(self.lib.entry(0x80800), 0)   # a segment smaller than its pages: no whole page

    def test_high_addresses(self):   # the high word: below 1 << shift looked up (the page number fits 32 bits); at and above it the search
        lo = [0x4c00000000, 0x3fff00100000, 0x400000200000]; hi = [x + 0x100000 for x in lo]
        self.fill(lo, hi)
        self.assertEqual(self.lib.entry(0x4c00004000), 1)
        self.assertEqual(self.lib.entry(0x3fff00104000), 2)
        self.assertEqual(self.lib.entry(0x400000204000), 0)
        self.check(lo, hi, [x + d for x in lo for d in (0, 0xfff, 0x1000, 0x7ffff, 0xfffff, 0x100000)])

    def test_against_the_search(self):   # segments of a game's sizes, sorted, some touching or overlapping; addresses in and around them; pages of 4, 16 and 64 KiB
        rnd = random.Random(7)
        for trial in range(12):
            shift = (12, 14, 16)[trial % 3]
            n = rnd.choice((1, 40, 900, 4095, 8191))
            starts = sorted(0x4c00000000 + rnd.randrange(1 << 34) for _ in range(n))
            lo, hi = [], []
            for s in starts:
                s &= ~0xff
                lo.append(s); hi.append(s + rnd.choice((0x100, 0x1000, 0x3000, 0x10000, 0x200000, 0x4000000)))
            got, lost = self.fill(lo, hi, shift)
            addrs = [lo[rnd.randrange(n)] + rnd.randrange(0x5000000) for _ in range(3000)] + [rnd.randrange(1 << 42) for _ in range(300)]
            share = self.check(lo, hi, addrs)
            if lost * 20 < got: self.assertGreater(share, 0.8, f'trial {trial}: {got} pages, {lost} lost')


if __name__ == '__main__':
    unittest.main()
