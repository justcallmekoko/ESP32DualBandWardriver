"""Startup must not erase configuration or continue after a failed load."""
from pathlib import Path

root = Path(__file__).resolve().parents[1] / 'src'
cpp = (root / 'settings.cpp').read_text()
setup = (root / 'src.ino').read_text().split('void setup()', 1)[1].split('void loop()', 1)[0]
begin = cpp.split('bool Settings::begin()', 1)[1].split('void Settings::wipeSPIFFS()', 1)[0]
assert 'SPIFFS.begin(false)' in begin, 'Normal startup still permits automatic formatting'
assert 'createDefaultSettings' not in begin, 'A failed load must not replace existing files'
assert 'if (!settings.begin())' in setup, 'All builds must check load failure'
assert 'settings.createDefaultSettings' not in setup
assert 'settings.printJsonSettings' not in setup, 'Startup must not dump credentials'
assert 'if (error)' in begin and 'jsonBuffer["Settings"].is<JsonArray>()' in begin
print('PASS: startup preserves configuration and rejects invalid settings')
