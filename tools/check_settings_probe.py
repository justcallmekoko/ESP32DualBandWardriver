"""Validate the real settings reader on separate SD fixtures, never live SPIFFS."""
import json
import re
import sys
from pathlib import Path

rows = [json.loads(s).get('text', '') for s in (Path(sys.argv[1]) / 'COM17.jsonl').read_text().splitlines()]
cases = [tuple(map(int, m.groups())) for row in rows if (m := re.fullmatch(
    r'BENCH settings case=(\d+) accepted=(\d+) unchanged=(\d+) state=(\d+) pass=(\d+)', row))]
assert cases == [(i, int(i == 5), 1, 1, 1) for i in range(7)], cases
assert rows.count('BENCH settings result=7/7') == 1
assert not any('SETTINGS HALTED' in row for row in rows)
inventories = [row for row in rows if row.startswith('BENCH firmware files=')]
assert len(inventories) == 1, inventories
print('PASS: seven settings cases preserve files/state; ' + inventories[0])
