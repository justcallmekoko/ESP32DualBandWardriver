"""Prevent accepting Core traffic while blocking GPS/UI startup still runs."""
from pathlib import Path
root = Path(__file__).resolve().parents[1] / 'src'
setup = (root / 'src.ino').read_text().split('void setup()', 1)[1].split('void loop()', 1)[0]
radio = setup.index('wifi_ops.startESPNow();')
assert radio > setup.index('gps.begin();')
assert setup.index('gps.main();') > setup.rindex('ui_obj.begin();')
assert setup.index('gps.main();') < setup.index('wifi_ops.initWiFi();')
assert radio > setup.rindex('ui_obj.begin();')
assert radio > setup.index('wifi_ops.initWiFi();')
assert radio > setup.index('wifi_ops.initBLE();')
source = (root / 'WiFiOps.cpp').read_text()
assert 'if (this->run_mode == NODE_MODE)\n    this->startESPNow();' in source
assert 'if (this->run_mode != CORE_MODE) this->initWiFi();' in source
print('PASS: Core receiver starts after blocking GPS/UI work; Node rendezvous remains early')
