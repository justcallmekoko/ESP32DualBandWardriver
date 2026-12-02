"""Regression: heartbeat must recover a missed assignment after dirty is cleared."""
from pathlib import Path
source = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
heartbeat = source.split('if (msgType == MSG_HEARTBEAT) {', 1)[1].split('if (msgType == MSG_TEXT)', 1)[0]
assert 'assignmentRefreshDue(' in heartbeat, 'Heartbeat stops recovery after a queued (but lost) assignment'
assert 'last_admin_queued_ms = millis()' in source
