"""Check hardware recovery probes and restoration of Node collection mode."""
import json
from pathlib import Path
import sys

folder = Path(sys.argv[1])
summary = json.loads((folder / 'capture-summary.json').read_text())
assert len(summary) == 11 and not any('error' in r for r in summary)
rows = [json.loads(s) for s in (folder / 'COM18.jsonl').read_text().splitlines()]
texts = [r.get('text', '') for r in rows]
expected = ('BENCH completion remembered=1 reopened=1 retried=1 stale_preserved=1 '
            'other_ignored=1 overflow_reset=1 restored=1')
probes = [s for s in texts if s.startswith('BENCH completion ')]
assert probes == [expected, expected], probes
modes = [s for s in texts if s.startswith('BENCH boot node_test_mode=')]
assert modes == ['BENCH boot node_test_mode=2', 'BENCH boot node_test_mode=0'], modes
fleet = json.loads((folder / 'fleet-analysis.json').read_text())
assert not fleet['crashes'] and not fleet['serial_errors']
convergence = json.loads((folder / 'convergence.json').read_text())
assert convergence['all_match_core'] and convergence['covers_40_channels_once']
print('PASS: two complete probes, intentional hold/scan boots, eleven serial ports, exact assignment convergence')
