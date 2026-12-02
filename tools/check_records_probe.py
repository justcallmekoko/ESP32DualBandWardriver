"""Check isolated Core admission and rollover hardware probes."""
import argparse
import json
import re
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument('capture', type=Path)
parser.add_argument('--baseline', action='store_true')
args = parser.parse_args()
rows = [json.loads(s).get('text', '') for s in (args.capture / 'COM17.jsonl').read_text().splitlines()]
cases = [tuple(map(int, m.groups())) for s in rows if (m := re.fullmatch(
    r'BENCH admission fault=(\d+) rejected=(\d+) retryable=(\d+) accepted=(\d+) duplicate=(\d+) exact=(\d+)', s))]
expected = [(0, 1, 0, 0, 1, 0), (1, 0, 0, 0, 1, 0), (2, 0, 0, 0, 1, 0)] if args.baseline else [(i, 1, 1, 1, 1, 1) for i in range(3)]
assert cases == expected, cases
result = 'BENCH admission result=0/3' if args.baseline else 'BENCH admission result=3/3'
assert rows.count(result) == 1
roll = 'BENCH rollover blocked=0 old_exact=0 new_exact=1 switched=1' if args.baseline else 'BENCH rollover blocked=1 old_exact=1 new_exact=1 switched=1'
assert rows.count(roll) == 1
if not args.baseline:
    assert rows.count('BENCH history isolation=1 slots_per_radio=240') == 1
    assert rows.count('BENCH rollover create_rejected=1 destination_preserved=1 continued=1') == 1
    assert rows.count('BENCH capacity exact=1 full_rejected=1 oversize_rejected=1') == 1
print(json.dumps(dict(baseline=args.baseline, validated=True, admission=cases, rollover=roll), indent=2))
