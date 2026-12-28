"""sead's frame-rate gates in the rewriter (dm/tools/nso_code.py): the floating-point step store of fps_decouple step (sead_step_find; Banana Native dfcc464b) is found in
its two forms and nowhere else, and the gate numbers agree with dm/host/dm.h. No game files needed."""
from pathlib import Path
import re
import struct
import sys
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools'))
import nso_code   # noqa: E402

RET, NOP = 0xd65f03c0, 0xd503201f


class SeadStep(unittest.TestCase):
    def test_float_step_stores(self):
        # The interval converted to a float, and 60.0 divided by the rate
        forms = ([0xd63f0100, 0xbd426260, 0x90000008, 0xb9008a74, 0x5e21d800, 0xbd001100, 0x394a9268, RET],
                 [0xbd42c260, 0x52a84e08, 0x910bc260, 0x1e270101, 0x90000008, 0x91000108, 0x5e21d800, 0x1e201820, 0xbd000100, 0x94000004])
        for words in forms:
            raw = struct.pack(f'<{len(words)}I', *words)
            off = 20 if len(words) == 8 else 32
            self.assertEqual(nso_code.sead_step_find(raw, len(raw)), (off, None))
            for bad in (raw * 2, b'x' + raw, raw[:off], raw[:off] + b'\x01' + raw[off + 1:]):
                self.assertIsNone(nso_code.sead_step_find(bad, len(bad))[0])
            for i in range(len(words) - 1):
                bad = raw[:4 * i] + struct.pack('<I', NOP) + raw[4 * i + 4:]
                self.assertIsNone(nso_code.sead_step_find(bad, len(bad))[0], i)

    def test_gate_ids_match_host(self):
        gates = {n: int(v) for n, v in re.findall(r'\b(OBS_\w+)\s*=\s*(\d+)', (REPO / 'dm/host/dm.h').read_text(encoding='utf-8'))}
        limit = gates.pop('OBS_MAX')
        self.assertEqual(limit, max(gates.values()) + 1)
        self.assertEqual(len(gates), len(set(gates.values())), gates)
        for name in ('OBS_SEAD_RATE', 'OBS_SEAD_LOCKED', 'OBS_SEAD_STEP'): self.assertEqual(gates[name], getattr(nso_code, name), name)


if __name__ == '__main__':
    unittest.main()
