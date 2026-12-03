#!/usr/bin/env python3
"""Host test of the retained screens' reference scan (runtime/screen_tape_scan.hpp)."""
import argparse
import json
import os
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=pathlib.Path, default=None)
    out = parser.parse_args().output or pathlib.Path(tempfile.mkdtemp(prefix='screen-tape-scan-'))
    out.mkdir(parents=True, exist_ok=True)
    source = ROOT / 'Source/platforms/3ds/tests/screen_tape_scan_test.cpp'
    common = ['-std=c++20', '-O1', '-g', '-Wall', '-Wextra', '-Werror']
    commands = [['clang++', *common, '-fsanitize=address,undefined', '-fno-omit-frame-pointer', str(source), '-o', str(out / 'test')]]
    arm = pathlib.Path(os.environ.get('DEVKITARM', str(pathlib.Path.home() / 'devkitpro/devkitARM'))) / 'bin/arm-none-eabi-g++'
    if arm.is_file():
        # The header with the game's compiler and target (the test includes it).
        commands.append([str(arm), *common, '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp', '-fsyntax-only',
                         str(source)])
    report = {'status': 'running', 'commands': commands}
    try:
        with (out / 'build.log').open('w') as log:
            for command in commands:
                subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True, timeout=120)
        run = subprocess.run([str(out / 'test')], capture_output=True, text=True, timeout=60,
                             env={**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'})
        (out / 'test.log').write_text(run.stdout + run.stderr)
        print(run.stdout + run.stderr, end='')
        run.check_returncode()
        report['status'] = 'pass'
    except subprocess.SubprocessError as error:
        report.update(status='fail', error=str(error))
        print((out / 'build.log').read_text())
    (out / 'results.json').write_text(json.dumps(report, indent=2) + '\n')
    return int(report['status'] != 'pass')


if __name__ == '__main__':
    raise SystemExit(main())
