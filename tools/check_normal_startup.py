"""Check the real normal Core boot/admin/geofence path without bench telemetry."""
import json
import re
import sys
from pathlib import Path

p = Path(sys.argv[1])
events = [json.loads(s) for s in (p / 'COM17.jsonl').read_text().splitlines()]
rows = [e.get('text', '') for e in events]
assert rows.count('C5 Wardriver normal application') == 1
for marker in ('Current settings format supported', 'No bin file found',
               'Serial command: leaving admin mode', 'Mode: CORE',
               'Log started:', 'Initialization complete!', '[GEO] Entered zone:',
               'CORE: RX WARDRV TEXT rejected by geofence'):
    assert any(marker in row for row in rows), marker
assert not any('BENCH status' in row or 'BENCH boot' in row or 'HALTED' in row for row in rows)
assert not any(row.startswith('Value: ') or row.startswith('Name: ') for row in rows)
assert len([e for e in events if e.get('event', '').startswith('intentional EN reset asserted')]) == 1
print('PASS: normal identity, preserved-settings startup, admin exit, collection startup and geofence rejection')
