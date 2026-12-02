"""Ensure the hardware-tested admission helper remains wired into Core RX."""
from pathlib import Path

source = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
core = source.split('if (msgType == MSG_TEXT)', 1)[1].split('// Unknown / unhandled type on CORE', 1)[0]
assert 'if (wifi_ops.admitCoreRecord(buffer, bssid, wardrive_line + "\\n", gps.getFixStatus(), type == "BLE"))' in core
assert 'save_mac(bssid)' not in core
assert 'if (wifi_ops.startLog(LOG_FILE_NAME)) {' in core
helper = source.split('bool WiFiOps::admitCoreRecord(', 1)[1].split('#ifdef C5_BENCH_MODE', 1)[0]
assert helper.index('if (!hasFix)') < helper.index('if (!target.append(line)) return false;') < helper.index('save_mac(mac)')
assert 'observationHistory.seen(mac, kind, millis())' in helper
assert helper.index('if (!target.append(line)) return false;') < helper.index('observationHistory.remember(mac, kind, millis())')
start = source.split('bool WiFiOps::startLog(', 1)[1].split('void WiFiOps::initWiFi(', 1)[0]
assert 'if (!buffer.logOpen(' in start
assert start.index('return false;') < start.index('buffer.append(header_line')
print('PASS: production Core admission and rollover use checked results')
