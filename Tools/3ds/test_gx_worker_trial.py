#!/usr/bin/env python3
"""The worker's trial without it: a plainly lost trial ends early (Alpha 33).

Extracts the rest and trial machine of runtime/gx_worker_ctru.cpp verbatim
(the text test_pace_threads.py takes) and runs
Source/platforms/3ds/tests/gx_worker_trial_test.cpp against it (clang++,
ASan/UBSan, -Wall -Werror): a trial lost by more than 1.25 times ends after
four judged pictures, every other trial runs its thirty, a won one starts the
rest, and the test switch forces one every 240 pictures.

Negative control: the same test against the machine with the early end taken
out must fail.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
BUILD = ROOT / 'Build/3ds-host-contracts/gx-worker-trial'
EARLY = 'if(--trialLeft&&!lostEarly)return;'


def build_and_run(name, rest):
    folder = BUILD / name
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'gx_worker_trial_rests.inc').write_text('// Generated from gx_worker_ctru.cpp. Do not edit.\n' + rest + '\n')
    binary = folder / 'gx-worker-trial-test'
    subprocess.run(['clang++', '-std=c++20', '-O1', '-g', '-Wall', '-Werror', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
                    '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                    '-I' + str(folder), '-I' + str(ROOT / 'Source/extern/aurora/include'), '-I' + str(NATIVE / 'runtime'),
                    str(NATIVE / 'tests/gx_worker_trial_test.cpp'), '-o', str(binary)], cwd=ROOT, check=True)
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    return subprocess.run([str(binary)], cwd=ROOT, env=env, capture_output=True, text=True)


def main():
    worker = (NATIVE / 'runtime/gx_worker_ctru.cpp').read_text()
    found = re.findall(r'(namespace \{\nbool testWants=true.*?)\nvoid describeGxWorker\(', worker, re.S)
    if len(found) != 1:
        sys.exit(f'test_gx_worker_trial: the rest machine: expected one match, found {len(found)}')
    rest = found[0]
    if rest.count(EARLY) != 1:
        sys.exit(f'test_gx_worker_trial: expected the early end once ({EARLY!r}), found {rest.count(EARLY)}')
    shipped = build_and_run('shipped', rest)
    if shipped.returncode:
        print(shipped.stdout + shipped.stderr, end='')
        sys.exit(1)
    control = build_and_run('no-early-end', rest.replace(EARLY, 'if(--trialLeft)return;(void)lostEarly;'))
    if control.returncode != 1 or 'ends after four pictures' not in control.stdout:
        print(control.stdout + control.stderr, end='')
        sys.exit('test_gx_worker_trial: the negative control (no early end) did not fail as expected')
    print(json.dumps({'status': 'pass', 'origin': 'host synthetic; production statements extracted verbatim',
                      'output': shipped.stdout.strip().splitlines(),
                      'negative_control': [line for line in control.stdout.splitlines() if line.startswith('FAIL')]}, indent=2))


if __name__ == '__main__':
    main()
