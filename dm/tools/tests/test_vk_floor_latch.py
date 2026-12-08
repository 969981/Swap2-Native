"""The automatic GPU clock floor (vka_dev.c floor_auto, DM_VK_GPU_FLOOR_AUTO=1) does not hold the highest clock longer after each boost: a step down is taken only
from above 0, so calm frames at 0 no longer rewrite lowered_f and every later boost no longer counts as a failed drop (docs/reference/frame-rate.md, "An automatic GPU
clock floor that held the highest clock longer after every boost"). The harness compiles the floor's block of vka_dev.c as it is, with stand-ins for the device and the
switches. Adapted from peanuts-native 6300433a (MIT)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]

HARNESS = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct { int perf_hint; } V = {0};
static double VKA_ENVF(const char *k, double d) { (void)k; return d; }
static int VKA_ENV(const char *k, int d) { (void)k; return d; }
#define VLOG(...) ((void)0)

@BLOCK@

static int g_kg_host;
static int floor_host_bin(void) { return !V.perf_hint && g_kg_host; }
static uint64_t g_f;
static int g_fl = -1;
static void run(uint64_t n, double span_ms) {   // n frames whose span (recording start to GPU end) is span_ms, at a 60 fps period
    for (uint64_t i = 0; i < n; i++) {
        g_f++;
        if (g_f > 3) vka_floor_span(g_f - 3, (uint64_t)(span_ms * 1e6));
        g_fl = floor_auto(100, g_f);
    }
}
static uint64_t until_zero(uint64_t most) {   // calm frames until the floor is back at 0
    uint64_t n = 0;
    for (; n < most; n++) { run(1, 8.0); if (g_fl == 0) break; }
    return n;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    if (!strcmp(argv[1], "host_repeated_bursts")) {
        // A host-DCVS kernel (the floor is all or nothing): long calm stretches with a short heavy burst now and then. Before the fix every calm frame at 0
        // rewrote lowered_f, so every burst counted as a failed drop and the holds grew 300, 600, 1200 ... 4800 frames.
        g_kg_host = 1;
        run(200, 8.0); assert(g_fl == 0);
        for (int b = 0; b < 8; b++) {
            run(1500, 8.0); assert(g_fl == 0);
            run(120, 20.0); assert(g_fl == 100);
            uint64_t h = until_zero(6000);
            printf("host burst %d: held %llu frames\n", b, (unsigned long long)h);
            assert(h < 120);
        }
    } else if (!strcmp(argv[1], "host_failed_drop_backs_off")) {
        // A drop taken back within 60 frames still backs off: the next drop waits about 300 frames.
        g_kg_host = 1;
        run(200, 20.0); assert(g_fl == 100);
        assert(until_zero(400) < 400);                 // dropped
        run(30, 20.0); assert(g_fl == 100);            // taken back at once
        uint64_t h = until_zero(6000);
        printf("failed drop: held %llu frames\n", (unsigned long long)h);
        assert(h >= 250);
    } else if (!strcmp(argv[1], "stepped_repeated_bursts")) {
        // The stepped floor (the queue hint, steps of 25) gets the same bound.
        g_kg_host = 0;
        run(600, 8.0); assert(g_fl == 0);
        for (int b = 0; b < 6; b++) {
            run(1500, 8.0); assert(g_fl == 0);
            run(120, 20.0); assert(g_fl == 100);
            uint64_t n = until_zero(8000);
            printf("stepped burst %d: back at 0 after %llu frames\n", b, (unsigned long long)n);
            assert(n < 600);
        }
    } else {
        return 2;
    }
    return 0;
}
'''


class FloorLatch(unittest.TestCase):
    def _run(self, scenario):
        src = (ROOT / 'dm/gfx/vk_android/vka_dev.c').read_text(encoding='utf-8')
        start = src.index('enum { FSPAN = 64 };')
        end = src.index('void vka_floor_stats(', start)
        with tempfile.TemporaryDirectory() as td:
            c, exe = Path(td) / 'latch.c', Path(td) / 'latch'
            c.write_text(HARNESS.replace('@BLOCK@', src[start:end]), encoding='utf-8')
            built = subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', '-Wno-address', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe), scenario], capture_output=True, text=True)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_host_repeated_bursts(self):
        self._run('host_repeated_bursts')

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_host_failed_drop_backs_off(self):
        self._run('host_failed_drop_backs_off')

    @unittest.skipUnless(shutil.which('cc'), 'C compiler required')
    def test_stepped_repeated_bursts(self):
        self._run('stepped_repeated_bursts')


if __name__ == '__main__':
    unittest.main()
