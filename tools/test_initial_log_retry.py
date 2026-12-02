"""Guard startup retry integration; live fault/readback proves behavior separately."""
from pathlib import Path

s = (Path(__file__).resolve().parents[1] / 'src/WiFiOps.cpp').read_text()
main = s.split('void WiFiOps::main(', 1)[1]
assert 'initialLogPending' in main, 'Failed startup opens have no loop retry'
assert 'currentTime - lastInitialLogAttempt >= 5000' in main
assert 'settings.loadSetting<bool>("SavePCAP")' in main
assert main.index('this->runDockMode(currentTime)') < main.index('initialLogPending')
assert 'initialLogPending = !startLog(LOG_FILE_NAME);' in s
start = s.split('bool WiFiOps::startLog(', 1)[1].split('void WiFiOps::initWiFi(', 1)[0]
assert start.index('buffer.append(header_line') < start.index('initialLogPending = false;')
print('PASS: startup retry is bounded, respects settings/dock state, and stops after success')
