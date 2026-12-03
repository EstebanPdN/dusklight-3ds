#!/usr/bin/env python3
"""Host test of the logic pace (runtime/logic_pace.hpp, SD switch tick-pace.txt)."""
import json
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'Build/3ds-host-contracts/logic-pace'


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    exe = BUILD / 'logic-pace-test'
    subprocess.run(['clang++', '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Werror',
                    str(ROOT / 'Source/platforms/3ds/tests/logic_pace_test.cpp'), '-o', str(exe)],
                   cwd=ROOT, check=True)
    result = subprocess.run([str(exe)], cwd=ROOT, check=True, capture_output=True, text=True)
    print(json.dumps({'status': 'pass', 'origin': 'host synthetic', 'output': result.stdout.strip().splitlines()},
                     indent=2))


if __name__ == '__main__':
    main()
