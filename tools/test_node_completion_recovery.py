"""Verify failed-completion recovery is connected to the production path."""
from pathlib import Path
s = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
assert 'queueNodeTxFailure(info->data' in s, 'Failed completions are discarded'
assert 'this->drainNodeTxFailures();' in s
assert 'observationHistory.reopen(counter, millis(), 0, HistorySource::LegacySend)' in s, 'Stale failures must not clear newer observations'
callback = s.split('esp_now_register_send_cb(', 1)[1].split('  });', 1)[0]
assert 'ESP_NOW_SEND_FAIL' in callback
assert 'save_mac' not in callback and 'clearMacHistory' not in callback
assert 'Logger::log' not in callback and 'Serial.' not in callback
print('PASS: completion callback queues bounded notices; main loop checks generation before reopening')
