#!/usr/bin/env python3
"""Host property test of the compact records' origin (I-PICA-6, protocol item P23).

rigid_origin_property_test.cpp runs runtime/gx_compact_origin.hpp and
finishCompactRigidUniforms (gx_rigid_decode.cpp), the code the decoders run,
and models the vertex program's position step in float24: origin-relative
records stay under a quarter pixel at their own distance anywhere in a
+-131,072-unit world; the same records in world coordinates (no origin) must
fail (negative control). Fixed seeds; a counterexample prints a
COUNTEREXAMPLE line with its seed. The float24 rounding is a model: only a
console computes with the PICA's own floats.

    python3 -I Tools/3ds/test_rigid_origin.py [CASES]
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
# -ffp-contract=off: the ARM11 VFPv2 has no fused multiply-add, so neither may the host.
FLAGS = ['-std=c++20', '-O1', '-g', '-ffp-contract=off', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(ROOT / 'Source/extern/aurora/include'),
         '-Wall', '-Wextra', '-Werror']
SOURCES = ['tests/rigid_origin_property_test.cpp', 'runtime/gx_vertex_decode.cpp', 'runtime/gx_rigid_decode.cpp',
           'runtime/gx_vertex_transform.cpp', 'runtime/gx_pica_math.cpp']
SUMMARY = re.compile(r'^rigid origin property: .*failures=0$', re.M)


def main():
    cases = sys.argv[1] if len(sys.argv) > 1 else '200000'
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    with tempfile.TemporaryDirectory(prefix='rigid-origin-') as work:
        binary = Path(work) / 'rigid-origin-property-test'
        subprocess.run(['clang++', *FLAGS, *(str(NATIVE / s) for s in SOURCES), '-o', str(binary)], cwd=ROOT, check=True)
        result = subprocess.run([str(binary), cases], cwd=ROOT, capture_output=True, text=True, env=env, timeout=1200)
    output = (result.stdout + result.stderr).strip().splitlines()
    status = 'pass' if result.returncode == 0 and SUMMARY.search(result.stdout) else 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic (float24 model of the vertex program)', 'output': output},
                     indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
