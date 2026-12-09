"""The launcher's table of shader library versions and the app releases they are for (android/app/.../ShaderVersions.java): this build's DMSH_VK_CHAIN
(dm/gfx/nvn/dmsh_chain_vk.h) is its newest row, open-ended ("or later"), every other row has a first and a last release, and no version is listed twice.
A release that changes the chain adds its row; without it the launcher would show the hash instead of an app version."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
TABLE = REPO / 'android/app/src/main/java/dev/nxnative/android/ShaderVersions.java'
CHAIN = REPO / 'dm/gfx/nvn/dmsh_chain_vk.h'
ROW = re.compile(r'\{"([0-9a-f]{12})", "([0-9][0-9.]*-beta)", (null|"([0-9][0-9.]*-beta)")\}')


class ShaderVersions(unittest.TestCase):
    def test_this_chain_is_the_newest_row(self):
        chain = re.search(r'#define DMSH_VK_CHAIN "([0-9a-f]{12})"', CHAIN.read_text(encoding='utf-8')).group(1)
        rows = ROW.findall(TABLE.read_text(encoding='utf-8'))
        self.assertTrue(rows, 'no rows in ShaderVersions.KNOWN')
        versions = [r[0] for r in rows]
        self.assertEqual(len(versions), len(set(versions)), 'a version listed twice')
        self.assertEqual(rows[-1][0], chain, f'DMSH_VK_CHAIN {chain} is not the newest row of ShaderVersions.KNOWN: add its row (the first release that ships it)')
        self.assertEqual(rows[-1][2], 'null', 'the newest row is open-ended (null)')
        for r in rows[:-1]:
            self.assertNotEqual(r[2], 'null', f'{r[0]}: only the newest row is open-ended')


if __name__ == '__main__':
    unittest.main()
