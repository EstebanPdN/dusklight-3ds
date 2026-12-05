#!/usr/bin/env python3
"""Host property test of the geometry arena's reservation return (I-MEM-10, protocol P23).

gx_arena_reservation_property_test.cpp drives the real GpuGeometryArena
(runtime/gx_gpu_geometry.cpp): reserve, shrink, commit and cancel, exhaustively
over small counts and in random sequences, against an independent layout
reference. A draw that filled fewer vertices or indices than it reserved must
give the rest back exactly, keep its prefixes, and a refused shrink must change
nothing. Negative control: committing whole reservations (arena-shrink-off.txt,
or the arena before Alpha 9) must fail.
Fixed seeds; a counterexample prints a COUNTEREXAMPLE line with its seed.

    python3 -I Tools/3ds/test_gx_arena_reservations.py [SEQUENCES]
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def main():
    sequences = sys.argv[1] if len(sys.argv) > 1 else '200'
    with tempfile.TemporaryDirectory(prefix='gx-arena-reservations-') as work:
        binary = Path(work) / 'gx-arena-reservation-property-test'
        subprocess.run([os.environ.get('CXX', 'clang++'), *FLAGS, str(NATIVE / 'tests/gx_arena_reservation_property_test.cpp'),
                        str(NATIVE / 'runtime/gx_gpu_geometry.cpp'), '-o', str(binary)], cwd=ROOT, check=True)
        result = subprocess.run([str(binary), sequences], cwd=ROOT, env=ENV, capture_output=True, text=True, timeout=1200)
        control = subprocess.run([str(binary), '20', '--keep-whole'], cwd=ROOT, env=ENV, capture_output=True, text=True, timeout=1200)
    output = (result.stdout + result.stderr).strip().splitlines()
    control_lines = (control.stdout + control.stderr).strip().splitlines()
    caught = control.returncode == 1 and any(line.startswith('COUNTEREXAMPLE A1') for line in control_lines)
    summary = [line for line in control_lines if line.startswith('arena reservations:')]
    output.append('negative control (whole reservations kept): %s; %s'
                  % ('fails as it must' if caught else 'DID NOT FAIL', summary[0] if summary else 'no summary'))
    passed = result.returncode == 0 and caught
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': 'host exhaustive and synthetic',
                      'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
