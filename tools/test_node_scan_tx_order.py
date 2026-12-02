"""Guard all Node send paths and the scan boundary used by the hardware test."""
from pathlib import Path
s = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
scan = s.split('void WiFiOps::startNextNodeAssignedScan()', 1)[1].split('void WiFiOps::resetSoloYieldScan', 1)[0]
assert scan.index('waitNodeTransmits();') < scan.index('WiFi.scanNetworks(')
for name, end in [('sendCoreRequest', 'sendCoreReply'), ('sendHeartbeat', 'sendNodeObservation'),
                  ('sendEncryptedStringToCore', 'sendBroadcastStringPlain'), ('sendBroadcastStringPlain', 'parseWardriveLine')]:
    body = s.split('WiFiOps::' + name + '(', 1)[1].split('WiFiOps::' + end + '(', 1)[0]
    assert 'sendNodeFrame(' in body and 'esp_now_send(' not in body, name
wrapper = s.split('static esp_err_t sendNodeFrame(', 1)[1].split('static void waitNodeTransmits', 1)[0]
assert wrapper.index('fetch_add') < wrapper.index('esp_now_send(')
assert 'if (result != ESP_OK) nodeTransmitFinished();' in wrapper
callback = s.split('esp_now_register_send_cb(', 1)[1].split('  });', 1)[0]
assert 'nodeTransmitFinished();' in callback
assert 'delay(' not in callback and 'Serial.' not in callback
print('PASS: every Node send is tracked; main-loop scan boundary waits for completions')
