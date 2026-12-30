"""The closed-game warm after an app update (docs/reference/rendering.md "The graphics preparation ran again after every app update"): when only the app changed since a
complete warm, the host looks at a sample of the list in the driver's cache and ends there when all of it is in it."""
import pathlib, re, shutil, subprocess, tempfile, unittest

ROOT = pathlib.Path(__file__).resolve().parents[3]
PSO = (ROOT / 'dm/gfx/vk_android/vka_pso.c').read_text(encoding='utf-8')
API = (ROOT / 'dm/gfx/vk_android/vk_android.h').read_text(encoding='utf-8')
JAVA = ROOT / 'android/app/src/main/java/dev/nxnative/android'
WARM = (JAVA / 'Warm.java').read_text(encoding='utf-8')
SCREEN = (JAVA / 'WarmActivity.java').read_text(encoding='utf-8')


def body(src, head):
    i = src.index(head)
    return src[i:src.index('\n}\n', i) + 3]


class Host(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_sample_order_is_a_spread_permutation(self):
        c = '#include <stdint.h>\n#include <stddef.h>\n#include <stdio.h>\n' + body(PSO, 'static void ck_front(') + '''
int main(void) {
    static size_t o[4000]; static char seen[4000];
    for (uint32_t n = 0; n < 4000; n += n < 200 ? 1 : 379) for (uint32_t k = 0; k <= 64; k++) {
        for (uint32_t i = 0; i < n; i++) { o[i] = i; seen[i] = 0; }
        ck_front(o, n, k);
        for (uint32_t i = 0; i < n; i++) { if (o[i] >= n || seen[o[i]]) return 1; seen[o[i]] = 1; }
        if (k && k < n) for (uint32_t j = 0; j < k; j++) if (o[j] != (size_t)((uint64_t)j * n / k)) return 2;
    }
    return 0;
}'''
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d, 't.c'); p.write_text(c)
            subprocess.run(['cc', '-fsanitize=address,undefined', '-o', f'{d}/t', str(p)], check=True)
            self.assertEqual(subprocess.run([f'{d}/t']).returncode, 0)

    def test_a_hit_is_a_cache_only_try(self):
        # Turnip reports a cache hit in the creation feedback for pipelines it has just compiled: only a create that may not compile proves one
        self.assertNotIn('t_pc_hit', body(PSO, 'static VkPipeline full_pipeline('))
        for f in ('static VkResult pc_gfx(', 'static VkResult pc_cs('):
            b = body(PSO, f)
            self.assertEqual(b.count('t_pc_hit++'), 1)
            self.assertLess(b.index('FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT'), b.index('t_pc_hit++'))
            self.assertLess(b.index('if (r == VK_SUCCESS && *p) { atomic_fetch_add(&g_pcd_hit, 1); t_pc_hit++; return r; }'), b.rindex('t_pc_miss++'))
            self.assertIn('if (!wa && !pcd_on(pc)) { t_pc_miss++;', b)   # not asked: never taken for a hit
        main = body(PSO, 'static void *pw_main(')
        self.assertLess(main.index('t_pc_hit = t_pc_miss = 0;'), main.index('cs_obtain(sh[5], &lay'))

    def test_only_the_whole_sample_ends_the_warm(self):
        main, warm = body(PSO, 'static void *pw_main('), body(PSO, 'int vka_pso_warm(')
        # counted once its own answer is in: a sample key still compiling holds the verdict back
        self.assertLess(main.index('&g_ck_miss, 1)'), main.index('atomic_fetch_add(&g_ck_fin, 1)'))
        self.assertIn('atomic_load(&g_ck_fin) >= cn', warm)
        self.assertIn('if (!m && h >= cn / 2) { held = 1;', warm)
        self.assertIn('g_warm_only ? (uint32_t)VKA_ENV("DM_VK_WARM_CHECK", 0) : 0', main)   # never in the game's own prewarm


class Launcher(unittest.TestCase):
    def test_answer_is_the_same_number(self):
        self.assertEqual(re.search(r'#define NXHOST_WARM_HOLDS (\d+)', API).group(1), re.search(r'HOLDS = "(\d+)"', WARM).group(1))

    def test_stamp(self):
        s = WARM[WARM.index('static String stamp('):WARM.index('static boolean sameButApp(')]
        self.assertIn('so.length() + " " + so.lastModified()', s)   # a newer driver under the same name empties the cache
        self.assertLess(s.index('library '), s.index('HOST + BuildConfig'))   # last: sameButHost cuts it off
        self.assertIn('Warm.sameButApp(this, id, pack)', SCREEN)

    def test_check_comes_before_the_warm_begins_and_is_recorded(self):
        self.assertLess(SCREEN.index('DM_VK_WARM_CHECK'), SCREEN.index('Warm.begin('))
        self.assertLess(SCREEN.index('Warm.done(this'), SCREEN.index('if (holds) { next(); return; }'))


if __name__ == '__main__':
    unittest.main()
