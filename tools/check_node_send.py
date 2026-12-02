"""Check the shared Node send/history helper under isolated transport results."""
import argparse
import json
import re
from pathlib import Path

p = argparse.ArgumentParser()
p.add_argument('capture', type=Path)
p.add_argument('--baseline', action='store_true')
a = p.parse_args()
rows = [json.loads(s).get('text', '') for s in (a.capture / 'COM18.jsonl').read_text().splitlines()]
results = [tuple(map(int, m.groups())) for row in rows if (m := re.fullmatch(
    r'BENCH send rejected=(\d+) retryable=(\d+) accepted=(\d+) duplicate=(\d+) calls=(\d+) restored=(\d+)', row))]
expected = (1, 0, 0, 1, 1, 1) if a.baseline else (1, 1, 1, 1, 2, 1)
assert results == [expected] * 3, results
print(('REPRODUCED' if a.baseline else 'PASS') + ': all three Node send/history probes match ' + str(expected))
