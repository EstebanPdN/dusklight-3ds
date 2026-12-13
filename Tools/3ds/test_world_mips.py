#!/usr/bin/env python3
"""worldMips host test: generated mip levels (runtime/texture_gx.cpp) against
an independent box average, alpha-tested coverage per level, refusals, and the
register rules of runtime/gx_world_mips.hpp. Host sanitizers only.

Also the budget property test (protocol P23, I-MEM-12):
tests/world_mip_budget_property_test.cpp checks runtime/world_mip_budget.hpp,
the rule planWorldMips runs, exhaustively on a threshold grid and on random
states at 32 and 64 bits, with two planted mutants as negative control."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'


def main():
    with tempfile.TemporaryDirectory() as out:
        binary = Path(out) / 'world_mips_test'
        subprocess.run(['clang++', '-std=c++20', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                        '-fno-omit-frame-pointer', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(ROOT / 'Source/extern/aurora/include'),
                        str(NATIVE / 'tests/world_mips_test.cpp'), str(NATIVE / 'runtime/texture_gx.cpp'), '-o', str(binary)], check=True)
        env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
        mips = subprocess.run([str(binary)], env=env).returncode
        budget = Path(out) / 'world_mip_budget_property_test'
        subprocess.run(['clang++', '-std=c++20', '-O2', '-g', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                        '-fno-omit-frame-pointer', str(NATIVE / 'tests/world_mip_budget_property_test.cpp'), '-o', str(budget)], check=True)
        return mips or subprocess.run([str(budget)], env=env).returncode


if __name__ == '__main__':
    sys.exit(main())
