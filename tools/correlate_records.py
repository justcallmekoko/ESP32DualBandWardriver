"""Correlate timestamped Node observation logs with plaintext Core RX logs.

Content/time correlation is supporting evidence, not sequence-number proof.
No raw observation data is included in the report.
"""
import collections
import datetime
import json
from pathlib import Path
import re
import sys

def seconds(utc):
    return datetime.datetime.fromisoformat(utc).timestamp()

def match_observations(observations, receipts):
    indexed = collections.defaultdict(list)
    for i, (time, source, payload) in enumerate(receipts):
        indexed[source, payload].append((time, i))
    used = set()
    matches = set()
    for i, (time, source, payload) in enumerate(observations):
        candidates = [(abs(at - time), j) for at, j in indexed[source, payload]
                      if j not in used and -0.5 <= at - time <= 5]
        if candidates:
            _, j = min(candidates)
            used.add(j)
            matches.add(i)
    return matches

def main(folder):
    inventory = json.loads(Path('inventory/boards.json').read_text())
    macs = {b['port']: b['base_mac'].upper() for b in inventory}
    captures = {p.stem: [json.loads(s) for s in p.read_text().splitlines()]
                for p in folder.glob('COM*.jsonl')}
    assert set(captures) == set(macs), 'Require all eleven board captures'
    summary = json.loads((folder / 'capture-summary.json').read_text())
    assert not any('error' in item for item in summary), 'Serial capture errors'
    boots = [seconds(r['utc']) for r in captures['COM17']
             if 'BENCH boot node_test_mode=' in r.get('text', '')]
    start = max(boots or [seconds(summary[0]['started'])]) + 60
    end = min(seconds(item['ended']) for item in summary) - 5
    assert end > start
    receipts = []
    for row in captures['COM17']:
        m = re.fullmatch(r'CORE: RX WARDRV TEXT from ([0-9A-Fa-f:]{17}): (.*)', row.get('text', ''))
        if m:
            receipts.append((seconds(row['utc']), m[1].upper(), m[2]))
    counts = {}
    for port, rows in captures.items():
        if port == 'COM17':
            continue
        observations = []
        for row in rows:
            m = re.fullmatch(r'\[\+\] \d+ \| ([0-9A-Fa-f:]{17},.*,(?:W|B))', row.get('text', ''))
            at = seconds(row['utc'])
            if m and start <= at <= end:
                observations.append((at, macs[port], m[1]))
        matches = match_observations(observations, receipts)
        counts[port] = dict(observed=len(observations), matched=len(matches),
                           unmatched=len(observations)-len(matches),
                           unmatched_utc=[datetime.datetime.fromtimestamp(o[0], datetime.timezone.utc).isoformat()
                                          for i, o in enumerate(observations) if i not in matches])
    result = dict(start_utc=datetime.datetime.fromtimestamp(start, datetime.timezone.utc).isoformat(),
                  end_utc=datetime.datetime.fromtimestamp(end, datetime.timezone.utc).isoformat(), nodes=counts,
                  observed=sum(n['observed'] for n in counts.values()),
                  matched=sum(n['matched'] for n in counts.values()),
                  caveat='Exact source/payload and -0.5..5s arrival correlation; no packet IDs. '
                         'Unmatched is a delivery/logging gap, not definitive RF-loss attribution. '
                         'Requires plaintext Core RX logging with geofence bypass; excludes redacted/nonmatching lines.')
    (folder / 'record-correlation.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result, indent=2))

if __name__ == '__main__':
    main(Path(sys.argv[1]))
