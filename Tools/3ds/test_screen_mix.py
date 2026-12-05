#!/usr/bin/env python3
"""Host property test of the retained screens' fingerprint mix (protocol item P36).

screen_mix_property_test.cpp flips every pair of bits within 40 and 64 words and
random 3-4 bits within 8 words of the mix in runtime/screen_mix.hpp (the code
J2DScreen.cpp runs) and checks the fingerprint always changes; the first mix
must fail the same check (negative control).
Fixed seeds; a counterexample prints a COUNTEREXAMPLE line with its seed.

    python3 -I Tools/3ds/test_screen_mix.py [BASES]
"""
import json
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'Build/3ds-host-contracts/screen-mix'
# -O2: the pair sweep runs the mix about two billion times; UBSan stays on.
FLAGS = ['-std=c++20', '-O2', '-g', '-fsanitize=undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror']
ENV = {**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def main():
    bases = sys.argv[1] if len(sys.argv) > 1 else '60'
    BUILD.mkdir(parents=True, exist_ok=True)
    binary = BUILD / 'screen-mix-property-test'
    subprocess.run(['clang++', *FLAGS, str(ROOT / 'Source/platforms/3ds/tests/screen_mix_property_test.cpp'),
                    '-o', str(binary)], cwd=ROOT, check=True)
    result = subprocess.run([str(binary), bases], cwd=ROOT, capture_output=True, text=True, env=ENV, timeout=1200)
    output = (result.stdout + result.stderr).strip().splitlines()
    status = 'pass' if result.returncode == 0 else 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic', 'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
