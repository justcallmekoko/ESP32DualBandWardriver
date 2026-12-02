"""Check reported queue peaks against capacities; this is not a full load gate."""
import argparse
import json
from pathlib import Path
import re

NODES = [f'COM{i}' for i in range(18, 27)] + ['COM30']


def check_rows(rows, core):
    capacities = {'rx_queue_high_upper': 64}
    capacities.update({'record_ack_queue_high': 8, 'core_tx_high': 8} if core
                      else {'node_ack_queue_high_upper': 32, 'node_delivery_high': 16})
    samples = {name: [] for name in capacities}
    queue = 'core_tx_high' if core else 'node_delivery_high'
    reported = {}
    for row in rows:
        if row.get('partial'):
            continue
        text = row.get('text', '')
        if text.startswith('rst:') or 'ESP-ROM:' in text:
            raise AssertionError('Capture contains reboot; split it into boot epochs')
        match = re.fullmatch(r'(?:BENCH|METRIC) count (\w+)=(\d+)(?: sample_ms=\d+)?', text)
        if match and match[1] in samples:
            samples[match[1]].append(int(match[2]))
        if text.startswith('CORE tx depth=' if core else 'DELIVERY link '):
            for field, number in re.findall(r'\b(rx_capacity|capacity)=(\d+)\b', text):
                key = 'rx_queue_high_upper' if field == 'rx_capacity' else queue
                value = int(number)
                assert value > 0 and reported.get(key, value) == value, 'Invalid or changing queue capacity'
                reported[key] = value
        prefix = 'CORE tx depth=' if core else 'DELIVERY node v2='
        if text.startswith(prefix):
            values = dict(re.findall(r'(\w+)=(\d+)', text))
            if 'high' in values:
                samples['core_tx_high' if core else 'node_delivery_high'].append(int(values['high']))
    capacities.update(reported)
    result = {}
    for name, values in samples.items():
        assert values, f'Missing queue metric: {name}'
        assert values == sorted(values), f'Counter reset or unordered samples: {name}'
        assert values[-1] <= capacities[name], f'Invalid occupancy: {name}'
        result[name] = {'high': values[-1], 'capacity': capacities[name],
                        'below_capacity': values[-1] < capacities[name], 'samples': len(values),
                        'upper_bound': name.endswith('_upper')}
    for key in (queue, 'rx_queue_high_upper'):
        result[key]['capacity_source'] = 'reported' if key in reported else 'legacy default'
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path)
    parser.add_argument('--ports', nargs='+', default=['COM17', *NODES],
                        choices=['COM17', *NODES])
    args = parser.parse_args()
    result = {}
    for port in args.ports:
        rows = [json.loads(line) for line in (args.folder / (port + '.jsonl')).read_text().splitlines()]
        result[port] = check_rows(rows, core=port == 'COM17')
    report = {'queues': result, 'passed': all(q['below_capacity'] for p in result.values() for q in p.values()),
              'scope': 'Reported peaks since boot for selected ports and listed queues only. Upper bounds may overstate by one. Does not prove full accounting, all queue coverage, or physical profile membership.'}
    (args.folder / 'queue-watermark-verification.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2))
    assert report['passed'], 'A queue reached capacity or its conservative bound reached capacity'


if __name__ == '__main__':
    main()
