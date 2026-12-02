"""Both Node producers must remember observations only after send acceptance."""
from pathlib import Path

s = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
helper = s.split('bool WiFiOps::sendNodeObservation(', 1)[1].split('void WiFiOps::drainNodeTxFailures(', 1)[0]
v2, legacy = helper.split('  if (seen_mac(mac, ble))', 1)
assert v2.index('nodeDelivery.enqueue(frame, now)') < v2.index('if (result == Delivery::Admission::Accepted)') < v2.index('rememberMacLocked(*this, mac, kind, now, frame.id.sequence)')
assert 'return result == Delivery::Admission::Accepted;' in v2
assert legacy.index('sendEncryptedStringToCore(line, counter)') < legacy.index('if (!sent)') < legacy.index('rememberMacLocked(*this, mac, kind, millis(), counter, HistorySource::LegacySend)')
assert 'count(Outcome::LegacyRejected); return false;' in legacy
ble = s.split('else if (wifi_ops.run_mode == NODE_MODE)', 1)[1].split('// One callback object', 1)[0]
assert 'sendNodeObservation(macBytes, enow_line)' in ble and 'save_mac(' not in ble
assert ble.index('Bench::add(Bench::NodeBleDiscovered)') < ble.index('seenNodeObservation(') < ble.index('Bench::add(Bench::NodeBleHistoryFiltered)') < ble.index('return;') < ble.index('sendNodeObservation(')
wifi = s.split('uint16_t WiFiOps::processWardrive(', 1)[1].split('bool WiFiOps::seen_mac(', 1)[0]
assert 'sendNodeObservation(this_bssid_raw, enow_line)' in wifi
assert wifi.index('Bench::add(Bench::NodeWifiDiscovered)') < wifi.index('seenNodeObservation(') < wifi.index('Bench::add(Bench::NodeWifiHistoryFiltered)') < wifi.index('continue;')
node_wifi = wifi.split('else if (this->run_mode == NODE_MODE)', 1)[1]
assert 'save_mac(' not in node_wifi
assert node_wifi.index('isSSIDExcluded(') < node_wifi.index('Bench::add(Bench::NodeWifiExcluded)') < node_wifi.index('continue;') < node_wifi.index('sendNodeObservation(')
print('PASS: Node producers delegate admission; V2 remembers after queue acceptance, legacy after send acceptance')
