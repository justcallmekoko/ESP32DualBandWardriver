import unittest
from analyze_tx_types import snapshots

def frame(kind, ok=1, failed=0):
    return dict(utc='fixture', text=f'BENCH tx type={kind} ok={ok} fail={failed}')

class TxTests(unittest.TestCase):
    def test_all_types_and_unknown_preserved(self):
        result = snapshots([frame(i, i, 2) for i in range(7)])
        self.assertEqual(len(result), 1)
        self.assertEqual(result[0]['types'][0], dict(ok=0, fail=2))
        self.assertEqual(result[0]['types'][4], dict(ok=4, fail=2))

    def test_partial_does_not_mix_across_resets(self):
        rows = [frame(0, 99), frame(1, 99)] + [frame(i, 1) for i in range(7)] + [frame(0, 2)]
        result = snapshots(rows)
        self.assertEqual(len(result), 1)
        self.assertTrue(all(r['ok'] == 1 for r in result[0]['types'].values()))

    def test_missing_type_rejected(self):
        self.assertEqual(snapshots([frame(i) for i in (0, 1, 3, 4, 5, 6)]), [])

if __name__ == '__main__':
    unittest.main()
