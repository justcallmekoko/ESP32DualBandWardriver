"""Exercise production settings startup with a fault-injectable flash partition."""
from pathlib import Path
import argparse
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', default='g++')
    parser.add_argument('--compiler-arg', action='append', default=[])
    args = parser.parse_args()
    source = (ROOT / 'src/settings.cpp').read_text()
    start = source.index('#ifndef C5_BENCH_MODE\nstatic bool settingsPartitionErased()')
    production = source[start:source.index('bool Settings::loadWithBackup(')]
    harness = (ROOT / 'tools/settings-first-boot-fixture.inc').read_text()
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / 'boot.cpp'
        src.write_text(harness.replace('// PRODUCTION STARTUP', production))
        exe = Path(tmp) / 'boot.exe'
        for bench in (False, True):
            flags = ['-DC5_BENCH_MODE'] if bench else []
            subprocess.run([args.compiler, *args.compiler_arg, '-std=c++17', *flags, str(src), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)


if __name__ == '__main__':
    main()
