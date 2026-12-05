#!/usr/bin/env python3
"""Host property test of absent vertex colours (I-PICA-15, protocol item P23).

missing_vertex_color_property_test.cpp decodes random formats (CLR0 and CLR1
each present or absent) with the decoders the game runs and checks that a
channel reading an absent vertex colour is never refused and draws what
rasterVertexColor gives (CLR1 for channel 0 without CLR0, else white) on the
CPU route, the single-texture records and both compact record kinds.

Negative control: the same test is built against gx_rigid_decode.cpp with the
2026-12-04 fix taken out (the multi-texture records left CLR1 unread and
white) and must fail with a COUNTEREXAMPLE. Fixed seeds.

    python3 -I Tools/3ds/test_missing_vertex_color.py [CASES]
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
FLAGS = ['-std=c++20', '-O1', '-g', '-ffp-contract=off', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(ROOT / 'Source/extern/aurora/include'),
         '-Wall', '-Wextra', '-Werror']
OTHERS = ['runtime/gx_vertex_decode.cpp', 'runtime/gx_vertex_transform.cpp', 'runtime/gx_pica_math.cpp',
          'runtime/gx_raster_color.cpp']
TEST = 'tests/missing_vertex_color_property_test.cpp'
FIX = ('        else if(a.attribute==GX_VA_CLR1&&!fields[2]&&rigid.color.rasterChannel==0&&'
       '(rigid.color.vertex|rigid.color.ambientVertex))slot=2;\n')
SUMMARY = re.compile(r'^missing vertex colour property: .*failures=0$', re.M)


def build_and_run(work, name, decoder, cases, env):
    binary = Path(work) / name
    sources = [str(NATIVE / TEST), str(decoder), *(str(NATIVE / s) for s in OTHERS)]
    subprocess.run(['clang++', *FLAGS, '-I' + str(NATIVE / 'runtime'), *sources, '-o', str(binary)], cwd=ROOT, check=True)
    return subprocess.run([str(binary), cases], cwd=ROOT, capture_output=True, text=True, env=env, timeout=600)


def main():
    cases = sys.argv[1] if len(sys.argv) > 1 else '4000'
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    with tempfile.TemporaryDirectory(prefix='missing-vertex-color-') as work:
        result = build_and_run(work, 'test', NATIVE / 'runtime/gx_rigid_decode.cpp', cases, env)
        output = (result.stdout + result.stderr).strip().splitlines()
        passed = result.returncode == 0 and bool(SUMMARY.search(result.stdout))
        # Negative control: the decoder before the fix.
        source = (NATIVE / 'runtime/gx_rigid_decode.cpp').read_text()
        if source.count(FIX) != 1:
            output.append('negative control: the fix line was not found in gx_rigid_decode.cpp')
            passed = False
        else:
            old = Path(work) / 'gx_rigid_decode_before_fix.cpp'
            old.write_text(source.replace(FIX, ''))
            control = build_and_run(work, 'control', old, cases, env)
            found = 'COUNTEREXAMPLE' in control.stdout and control.returncode != 0
            lines = control.stdout.strip().splitlines()
            output.append('negative control (decoder before the fix): %s; %s' %
                          ('fails as it must' if found else 'PASSED, the test misses the bug',
                           lines[-1] if lines else 'no output'))
            passed = passed and found
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': 'host synthetic', 'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
