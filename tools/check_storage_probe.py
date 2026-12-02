"""Validate one on-device storage probe captured by capture_serial.py."""
import argparse
import json
import re
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('capture', type=Path)
parser.add_argument('--expect', type=int, choices=(0, 8), default=8)
args = parser.parse_args()
rows = [json.loads(line) for line in (args.capture / 'COM17.jsonl').read_text().splitlines()]
cases = []
results = []
for row in rows:
    text = row.get('text', '')
    match = re.fullmatch(r'BENCH storage order=(\d+) fault=(\d+) retained=(\d+) exact=(\d+) empty=(\d+) file=(\S+)', text)
    if match:
        order, fault, retained, exact, empty = map(int, match.groups()[:5])
        cases.append(dict(order=order, fault=fault, retained=retained, exact=exact,
                          empty=empty, file=match[6]))
    match = re.fullmatch(r'BENCH storage result=(\d+)/8', text)
    if match:
        results.append(int(match[1]))
assert len(cases) == 8, 'Expected one complete probe'
assert {(r['order'], r['fault']) for r in cases} == {(o, f) for o in range(2) for f in range(4)}
assert len({r['file'] for r in cases}) == 8, 'Each case must use a distinct file'
expected_flag = int(args.expect == 8)
assert all(r['retained'] == expected_flag and r['exact'] == expected_flag and r['empty'] == 1 for r in cases), cases
assert results == [args.expect], results
print(json.dumps(dict(expected=args.expect, passed=True, cases=cases), indent=2))
