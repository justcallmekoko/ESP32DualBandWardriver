"""Run native firmware tests, including tests that need implementation units."""
import argparse
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--compiler', default='g++')
    parser.add_argument('--compiler-arg', action='append', default=[])
    parser.add_argument('--out', required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    passed = []
    for source in sorted((ROOT / 'tools').glob('test_*.cpp')):
        executable = out / (source.stem + ('.exe' if os.name == 'nt' else ''))
        command = [args.compiler, *args.compiler_arg, '-std=c++17', '-Wall',
                   '-Wextra', '-Wpedantic', '-Werror', '-Isrc', str(source)]
        if source.stem == 'test_channel_dwell':
            command += ['src/ChannelDwell.cpp']
        elif source.stem == 'test_collection_metrics':
            command += ['-Itools/metrics-stubs', 'src/CollectionMetrics.cpp']
            if os.name != 'nt':
                command += ['-pthread']
        command += ['-o', str(executable)]
        subprocess.run(command, cwd=ROOT, check=True)
        subprocess.run([str(executable)], cwd=ROOT, check=True)
        passed.append(source.stem)
        print('PASS ' + source.stem, flush=True)
    assert passed, 'No native tests discovered'
    (out / 'results.json').write_text(json.dumps({'passed': passed}, indent=2))


if __name__ == '__main__':
    main()
