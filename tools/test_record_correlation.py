import unittest
from correlate_records import match_observations

class CorrelationTests(unittest.TestCase):
    def test_source_payload_and_time_must_match(self):
        observed = [(10, 'A', 'one'), (20, 'A', 'two'), (30, 'A', 'three')]
        received = [(9.9, 'A', 'one'), (20, 'B', 'two'), (36, 'A', 'three')]
        self.assertEqual(match_observations(observed, received), {0})

    def test_receipt_cannot_be_used_twice(self):
        observed = [(10, 'A', 'same'), (10.1, 'A', 'same')]
        self.assertEqual(match_observations(observed, [(10.2, 'A', 'same')]), {0})
        self.assertEqual(match_observations(observed, [(10.2, 'A', 'same'), (10.3, 'A', 'same')]), {0, 1})

    def test_no_match_for_old_or_different_payload(self):
        self.assertEqual(match_observations([(10, 'A', 'one')], [(9, 'A', 'one'), (10, 'A', 'two')]), set())

if __name__ == '__main__':
    unittest.main()
