"""Exercise the public planner using generated main-area fixtures."""

import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import z500_config_plan as z5


def example(label):
    return {name: (label + '\n').encode() for name in z5.PATHS}


def bank(generation, files):
    record = z5.encode(z5.Config(generation, files))
    block = bytearray(z5.ERASED * z5.BLOCK_BYTES)
    start = z5.DATA_OFFSET
    block[start:start + len(record)] = record
    marker = z5.COMMIT.pack(b'Z5CFGEND', len(record), generation, hashlib.sha256(record).digest())
    start = z5.COMMIT_OFFSET
    block[start:start + len(marker)] = marker
    return bytes(block)


class ConfigPlanTests(unittest.TestCase):
    def setUp(self):
        self.a = bank(3, example('a'))
        self.b = bank(4, example('b'))
        self.capture = self.a + self.b

    def test_writes_inactive_bank_with_commit_last(self):
        plan, target, payload = z5.make_plan(self.capture, example('next'))
        self.assertEqual((plan['active_bank'], plan['target_block'], plan['generation']), ('b', 446, 5))
        self.assertEqual(plan['program_pages'], [2, 27])
        self.assertEqual(len(payload), 4096)
        self.assertEqual(z5.inspect(target + self.b)['generation'], 5)
        torn = target[:z5.COMMIT_OFFSET] + z5.ERASED * (z5.BLOCK_BYTES - z5.COMMIT_OFFSET)
        self.assertEqual(z5.inspect(torn + self.b)['generation'], 4)

    def test_bundle_rejects_stale_source_and_tampering(self):
        plan, target, payload = z5.make_plan(self.capture, example('next'))
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / 'plan.json').write_text(json.dumps(plan), encoding='utf-8')
            (root / 'target-bank.bin').write_bytes(target)
            (root / 'payload.bin').write_bytes(payload)
            self.assertEqual(z5.verify_bundle(self.capture, root)[0], plan)
            with self.assertRaises(ValueError):
                z5.verify_bundle(self.a + target, root)
            (root / 'payload.bin').write_bytes(payload[:-1] + b'\x00')
            with self.assertRaises(ValueError):
                z5.verify_bundle(self.capture, root)

    def test_rejects_oversize_and_unchanged_config(self):
        with self.assertRaises(ValueError):
            z5.make_plan(self.capture, example('x' * z5.PAGE))
        with self.assertRaises(ValueError):
            z5.make_plan(self.capture, example('b'))


if __name__ == '__main__':
    unittest.main()
