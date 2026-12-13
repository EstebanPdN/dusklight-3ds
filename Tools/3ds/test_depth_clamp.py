#!/usr/bin/env python3
"""Depth clamp of clip-disabled draws on the multi-texture route (I-PICA-8, protocol item P23).

GX draws with clipping disabled (sky, weather, backdrops) must not lose
geometry to the PICA's mandatory near/far clipping: gx_command_draw.cpp sets
u[10].w = 1 (setMultiDepthClamp) and the multi-texture program then keeps clip
z inside [-w, 0]. Three checks:
1. program choice (host, no devkitPro): depth_clamp_property_test.cpp runs
   runtime/gx_vertex_variant.hpp over all 2^26 plan keys: a clamped plan
   always runs the general program (the variants have no clamp); a variant
   table without the clamp bit must fail (negative control);
2. the general program itself (needs devkitPro's picasso): gx_rigid_mt.shbin
   assembled as the build does and run by pica_vertex_interp.py on the random
   plans of test_vertex_variants.py, each with the switch off and on: with it
   on, z lies in [-0.99609375 w, 0] for w > 0, equals the unclamped z when
   that was inside, and every other output bit is unchanged; a variant run
   with the switch on must leave z outside for some vertex (negative control);
3. the route (gx_command_draw.cpp) is covered by test_gx_command_draw.py
   ("PASS clip-disabled draws").
Emulator float32 arithmetic (pica_vertex_interp.py): the console's float24
clipping itself is console only.

    python3 -I Tools/3ds/test_depth_clamp.py [--plans N]
"""
import argparse
import json
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import pica_vertex_interp as pica  # noqa: E402
import test_vertex_variants as variants  # noqa: E402

FLAGS = ['-std=c++20', '-O2', '-g', '-fsanitize=undefined', '-fno-omit-frame-pointer', '-DTARGET_PC=1',
         '-DDUSK_TARGET_3DS=1', '-I' + str(ROOT / 'Source/extern/aurora/include'), '-Wall', '-Wextra', '-Werror']
SUMMARY = re.compile(r'^depth clamp program: .*failures=0$', re.M)
EPSILON_Z = 0.99609375  # gx_rigid_mt.v.pica epsilon.z
POSITION = 0            # o0, outpos


def host_part(work, env):
    binary = Path(work) / 'depth-clamp-property-test'
    subprocess.run(['clang++', *FLAGS, str(ROOT / 'Source/platforms/3ds/tests/depth_clamp_property_test.cpp'),
                    '-o', str(binary)], cwd=ROOT, check=True)
    result = subprocess.run([str(binary)], cwd=ROOT, capture_output=True, text=True, env=env, timeout=600)
    lines = (result.stdout + result.stderr).strip().splitlines()
    return result.returncode == 0 and bool(SUMMARY.search(result.stdout)), lines


def with_switch(plan, value):
    rows = [list(r) for r in plan['rows']]
    rows[10][3] = value
    return dict(plan, rows=rows)


def shader_part(work, count, seed):
    shbin = variants.assemble(Path(work))
    general = shbin.programs[0]
    rng = random.Random(seed)
    plans = [variants.sweep_plan(rng) for _ in range(count)]
    vertices = clamped = moved = failures = 0
    lines = []
    for index, plan in enumerate(plans):
        plan['vertices'] = variants.decode(plan['raw'], plan['stride'], len(plan['raw']) // plan['stride'])
        off, on = with_switch(plan, 0.0), with_switch(plan, 1.0)
        for vertex in plan['vertices']:
            a = variants.run_one(shbin, general, off, vertex).outputs
            b = variants.run_one(shbin, general, on, vertex).outputs
            vertices += 1
            z0, w = a[POSITION][2], a[POSITION][3]
            z1 = b[POSITION][2]
            problem = None
            if set(a) != set(b) or any(pica.bits(x) != pica.bits(y) for r in a if r != POSITION for x, y in zip(a[r], b[r])):
                problem = 'an output other than the position changed'
            elif any(pica.bits(a[POSITION][c]) != pica.bits(b[POSITION][c]) for c in (0, 1, 3)):
                problem = 'x, y or w changed'
            elif w > 0 and not (pica.f32(-EPSILON_Z * w) <= z1 <= 0):
                problem = 'z=%r outside [-%g w, 0] (w=%r)' % (z1, EPSILON_Z, w)
            elif w > 0 and pica.f32(-EPSILON_Z * w) <= z0 <= 0 and pica.bits(z0) != pica.bits(z1):
                problem = 'z inside the range moved (%r -> %r)' % (z0, z1)
            if w > 0 and not (pica.f32(-EPSILON_Z * w) <= z0 <= 0):
                clamped += 1
                moved += z1 != z0
            if problem:
                failures += 1
                if failures <= 10:
                    lines.append('COUNTEREXAMPLE seed=%d plan=%d: %s' % (seed, index, problem))
    # Negative control: a variant (no clamp) with the switch on leaves z outside.
    variant = shbin.programs[1]
    outside = 0
    for plan in plans[:200]:
        on = with_switch(plan, 1.0)
        for vertex in plan['vertices']:
            p = variants.run_one(shbin, variant, on, vertex).outputs[POSITION]
            outside += p[3] > 0 and not (pica.f32(-EPSILON_Z * p[3]) <= p[2] <= 0)
    if not outside:
        failures += 1
        lines.append('COUNTEREXAMPLE negative control: variant 1 with the switch on kept every z inside')
    lines.append('depth clamp shader: %d plans, %d vertices with the switch off and on, %d outside the depth range '
                 'clamped (%d moved), variant 1 control left %d outside, failures=%d' %
                 (count, vertices, clamped, moved, outside, failures))
    return failures == 0 and clamped > 0, lines


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--plans', type=int, default=1500)
    parser.add_argument('--seed', type=int, default=1208)
    args = parser.parse_args()
    env = {**os.environ, 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    picasso = Path(os.environ.get('DEVKITPRO', str(Path.home() / 'devkitpro'))) / 'tools/bin/picasso'
    work = tempfile.mkdtemp(prefix='depth-clamp-')
    try:
        passed, output = host_part(work, env)
        if picasso.is_file():
            ok, lines = shader_part(work, args.plans, args.seed)
            passed, output = passed and ok, output + lines
            origin = 'host synthetic; general program executed (float32 interpreter)'
        else:
            output.append('shader part not run: no picasso at %s (devkitPro tools)' % picasso)
            origin = 'host synthetic (program choice only)'
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': origin, 'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
