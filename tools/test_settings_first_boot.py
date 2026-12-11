"""Exercise production settings startup with a fault-injectable flash partition."""
from pathlib import Path
import argparse
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', default='g++')
    parser.add_argument('--compiler-arg', action='append', default=[])
    parser.add_argument('--arduinojson', type=Path, required=True, help='ArduinoJson v6 src directory')
    args = parser.parse_args()
    source = (ROOT / 'src/settings.cpp').read_text()
    start = source.index('#ifndef C5_BENCH_MODE\nstatic bool settingsPartitionErased()')
    production = source[start:source.index('bool Settings::loadWithBackup(')]
    production += source[source.index('bool Settings::loadWithBackup('):source.index('bool Settings::saveRole(')]
    production += source[source.index('bool Settings::loadFile('):source.index('void Settings::debugStartupTest')]
    production = production.removesuffix('#ifdef C5_BENCH_MODE\n')
    start = source.index('#ifndef C5_BENCH_MODE\nbool Settings::writeFactoryDefaults(')
    production += source[start:source.index('bool Settings::appendDefaultSetting(')]
    production = production.replace('String(i)', 'std::to_string(i)')
    start = source.index("template<>\nbool Settings::saveSetting<bool>(String key, String value)")
    production += source[start:source.index("bool Settings::toggleSetting(", start)]
    headers = (ROOT / 'src/configs.h').read_text(encoding='utf-8') + (ROOT / 'src/settings.h').read_text(encoding='utf-8')
    keys = set(re.findall(r'\b[A-Z][A-Z_0-9]+\b', production))
    definitions = [line for line in headers.splitlines() if line.startswith('#define ') and line.split()[1] in keys]
    # ArduinoJson slots contain pointers. Match the ESP32 slot budget on 64-bit hosts.
    definitions = [re.sub(r'(SETTINGS_JSON_SIZE\s+)(\d+)', r'\1(\2 * sizeof(void*) / 4)', line) for line in definitions]
    harness = (ROOT / 'tools/settings-first-boot-fixture.inc').read_text()
    harness = harness.replace('// CONFIG DEFINITIONS', '\n'.join(definitions))
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'boot.cpp'
        src.write_text(harness.replace('// PRODUCTION STARTUP', production))
        exe = Path(tmp) / 'boot.exe'
        for bench in (False, True):
            flags = ['-DC5_BENCH_MODE'] if bench else []
            subprocess.run([args.compiler, *args.compiler_arg, '-std=c++17', '-I', str(args.arduinojson.resolve()), *flags, str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
