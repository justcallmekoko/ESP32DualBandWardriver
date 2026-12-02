"""Summarize complete seven-type TX snapshots; preserve unknown classification."""
import json
from pathlib import Path
import re
import sys

def snapshots(rows):
    result = []
    current = {}
    for row in rows:
        m = re.fullmatch(r'BENCH tx type=(\d+) ok=(\d+) fail=(\d+)', row.get('text', ''))
        if not m:
            continue
        kind, ok, failed = map(int, m.groups())
        if kind == 0:
            current = {}
        if kind != len(current) or kind > 6:
            current = {}
            continue
        current[kind] = dict(ok=ok, fail=failed)
        if kind == 6:
            result.append(dict(utc=row['utc'], types=current))
            current = {}
    return result

if __name__ == '__main__':
    folder = Path(sys.argv[1])
    report = {}
    for path in sorted(folder.glob('COM*.jsonl')):
        frames = snapshots([json.loads(s) for s in path.read_text().splitlines()])
        if frames:
            report[path.stem] = dict(samples=len(frames), last=frames[-1], frames=frames,
                                     unknown=sum(frames[-1]['types'][0].values()),
                                     any_unknown=any(sum(f['types'][0].values()) for f in frames))
    assert report, 'No complete TX classification snapshots'
    (folder / 'tx-types.json').write_text(json.dumps(report, indent=2))
    print(json.dumps(report, indent=2))
