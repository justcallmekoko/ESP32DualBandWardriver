import unittest
from check_queue_watermarks import check_rows


def rows(rx=3, high=2, normal=False):
    prefix = 'METRIC' if normal else 'BENCH'
    suffix = ' sample_ms=10000' if normal else ''
    return [{'text': f'{prefix} count rx_queue_high_upper={rx}{suffix}'},
            {'text': f'{prefix} count record_ack_queue_high=1{suffix}'},
            {'text': f'CORE tx depth=0 high={high} pending=0'}]


class QueueWatermarkTest(unittest.TestCase):
    def test_both_report_formats(self):
        for normal in (False, True):
            report = check_rows(rows(normal=normal), True)
            self.assertTrue(all(q['below_capacity'] for q in report.values()))
            self.assertTrue(report['rx_queue_high_upper']['upper_bound'])

    def test_full_is_not_a_pass(self):
        self.assertFalse(check_rows(rows(high=8), True)['core_tx_high']['below_capacity'])

    def test_reported_core_capacity(self):
        sample = rows(high=12)
        sample[-1]['text'] += ' capacity=24'
        queue = check_rows(sample, True)['core_tx_high']
        self.assertEqual((queue['high'], queue['capacity'], queue['below_capacity']), (12, 24, True))
        with self.assertRaises(AssertionError):
            check_rows(sample + [{'text': 'CORE tx depth=0 high=12 capacity=8'}], True)
        self.assertFalse(check_rows(rows(rx=64), True)['rx_queue_high_upper']['below_capacity'])

    def test_receive_capacity_matches_the_allocated_queue(self):
        for capacity in (64, 96):
            sample = rows(rx=capacity-1)
            report = 'CORE tx depth=0 high=1 rx_capacity={0} capacity=24'
            sample[-1]['text'] = report.format(capacity)
            rx = check_rows(sample, True)['rx_queue_high_upper']
            self.assertEqual((rx['capacity'], rx['below_capacity']), (capacity, True))
            with self.assertRaises(AssertionError):
                check_rows(sample + [{'text': report.format(48)}], True)
        full = rows(rx=96)
        full[-1]['text'] += ' rx_capacity=96'
        self.assertFalse(check_rows(full, True)['rx_queue_high_upper']['below_capacity'])

    def test_missing_partial_invalid_reset_and_reboot_fail(self):
        for sample in (rows()[:2], rows(rx=65), rows(rx=5) + rows(rx=3),
                       rows() + [{'text': 'ESP-ROM:esp32c5'}],
                       [{**row, 'partial': True} for row in rows()]):
            with self.assertRaises(AssertionError):
                check_rows(sample, True)

    def test_node_queues(self):
        sample = [{'text': 'BENCH count rx_queue_high_upper=1'},
                  {'text': 'BENCH count node_ack_queue_high_upper=2'},
                  {'text': 'DELIVERY node v2=1 depth=0 high=15 admitted=100'}]
        report = check_rows(sample, False)
        self.assertEqual(report['node_delivery_high']['capacity'], 16)
        self.assertTrue(report['node_delivery_high']['below_capacity'])
        self.assertEqual(report['node_delivery_high']['capacity_source'], 'legacy default')

    def test_reported_node_capacity(self):
        sample = [{'text': 'BENCH count rx_queue_high_upper=1'},
                  {'text': 'BENCH count node_ack_queue_high_upper=2'},
                  {'text': 'DELIVERY node v2=1 depth=0 high=20 admitted=100'},
                  {'text': 'DELIVERY link core=1 capacity=24'}]
        result = check_rows(sample, False)['node_delivery_high']
        self.assertEqual((result['capacity'], result['capacity_source'], result['below_capacity']), (24, 'reported', True))
        sample[2]['text'] = 'DELIVERY node v2=1 depth=0 high=24 admitted=100'
        self.assertFalse(check_rows(sample, False)['node_delivery_high']['below_capacity'])
        for value in (0, 16):
            with self.assertRaises(AssertionError):
                check_rows(sample + [{'text': f'DELIVERY link core=1 capacity={value}'}], False)


if __name__ == '__main__':
    unittest.main()
