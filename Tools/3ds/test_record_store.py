#!/usr/bin/env python3
"""Host property test: stored records of recstore (features.txt recstore, C3b of batch 1203; I-PICA-39).

Source/platforms/3ds/tests/record_store_property_test.cpp compiles the real
gx_command_draw.cpp with the host stubs of gx_command_draw_test.cpp and draws
every picture twice from the same registers, fresh and as production does
(worker adapter: record hits replay, misses draw and record):
RS-1 palette split batches are recorded run by run and every replayed submit
equals the fresh one (uniform rows, light and matrix counts, raster and
material plans, vertex records, triangles) while the matrices' normal rows
change between 3 and 6 palette rows; RS-2 without the switch none of them is
replayed; RS-3 a list with a batch that never becomes resident keeps its
other batches and replays them batch by batch; RS-4 retained-verify compares
split samples with no difference. Negative controls, each must report a
counterexample: 1, run 0 without the check of the later runs (built with
DUSK_RECSTORE_CONTROL=1); 2, a stored run that lost a triangle.

It also checks by text that the records are made and read only under the
switch (the wiring).
"""
import concurrent.futures
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
AURORA = ROOT / 'Source/extern/aurora'
FLAGS = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(AURORA / 'include'),
         '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror', '-Wno-switch']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1:detect_leaks=0',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
# test_gx_command_draw.py's sources, but gx_command_draw.cpp and its test:
# record_store_property_test.cpp includes both.
SOURCES = [NATIVE / name for name in (
    'runtime/gx_texture_commands.cpp', 'runtime/gx_gpu_geometry.cpp', 'runtime/gx_material.cpp', 'runtime/gx_pica_material.cpp',
    'runtime/gx_raster_plan.cpp', 'runtime/gx_raster_color.cpp', 'runtime/gd_native.cpp', 'runtime/gx_vertex_transform.cpp',
    'runtime/gx_geometry.cpp', 'runtime/gx_pica_math.cpp', 'runtime/gx_commands.cpp', 'runtime/gx_worker.cpp', 'runtime/gx_stream.cpp',
    'runtime/gx_vertex_decode.cpp', 'runtime/gx_rigid_decode.cpp', 'runtime/gx_transform_commands.cpp', 'runtime/gx_vertex_commands.cpp',
    'runtime/gx_lighting_commands.cpp', 'runtime/gx_light_objects.cpp', 'runtime/gx_tev_commands.cpp', 'gx_api.cpp', 'gx_command_api.cpp',
    'runtime/gx_state.cpp', 'runtime/resource_archive.cpp', 'runtime/pica_blocks.cpp')] + [
    AURORA / 'lib/dolphin/gd/GDGeometry.cpp', AURORA / 'lib/dolphin/gd/GDTev.cpp', AURORA / 'lib/dolphin/gd/GDIndirect.cpp',
    AURORA / 'lib/gx/dl.cpp', AURORA / 'lib/gx/attr_fmt.cpp']
TEST = NATIVE / 'tests/record_store_property_test.cpp'


def wiring():
    """Records of the switch are made and read only under features::More::recordStore."""
    text = re.sub(r'\s+', '', (NATIVE / 'gx_command_draw.cpp').read_text())
    needed = [
        'constboolkeep=!complete&&batches<=nativeMaxBatches&&features::on(features::More::recordStore);',
        'if(features::on(features::More::recordStore)&&hint.generation&&hint.list&&hint.batch>=1&&hint.batch<=nativeMaxBatches&&',
        'if(!features::on(features::More::recordStore)||!paletteSplitEnabled||(lodLevels&15)||!cache||rec.splitRun||rec.splitRuns>splitRecordRuns)returnfalse;',
        '(rec->partial&&!features::on(features::More::recordStore))',
        'constboolstore=features::on(features::More::recordStore);if(found&&found->partial&&!store)found=nullptr;',
        '#defineDUSK_RECSTORE_CONTROL0',
    ]
    problems = [f'missing: {fragment}' for fragment in needed if fragment not in text]
    if text.count('DUSK_RECSTORE_CONTROL!=') != 1:
        problems.append('the negative control macro is read other than once (run 0 checking the later runs)')
    return problems


def main():
    problems = wiring()
    compiler = os.environ.get('CXX', 'clang++')
    output = []
    with tempfile.TemporaryDirectory(prefix='record-store-') as work:
        work = Path(work)

        def build(source, target, extra=()):
            subprocess.run([compiler, *FLAGS, *extra, '-c', str(source), '-o', str(target)], cwd=ROOT, check=True)
            return target
        with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
            objects = [pool.submit(build, source, work / f'{n}-{source.stem}.o') for n, source in enumerate(SOURCES)]
            test = pool.submit(build, TEST, work / 'test.o')
            control = pool.submit(build, TEST, work / 'control.o', ['-DDUSK_RECSTORE_CONTROL=1'])
            objects = [future.result() for future in objects]
            test, control = test.result(), control.result()
        binaries = {}
        for name, main_object in (('test', test), ('control', control)):
            binaries[name] = work / name
            subprocess.run([compiler, *FLAGS, str(main_object), *map(str, objects), '-o', str(binaries[name])], cwd=ROOT, check=True)
        result = subprocess.run([str(binaries['test'])], cwd=ROOT, env=ENV, capture_output=True, text=True, timeout=600)
        controls = [(1, subprocess.run([str(binaries['control']), '--control', '1'], cwd=ROOT, env=ENV,
                                       capture_output=True, text=True, timeout=600)),
                    (2, subprocess.run([str(binaries['test']), '--control', '2'], cwd=ROOT, env=ENV,
                                       capture_output=True, text=True, timeout=600))]
    output += (result.stdout + result.stderr).strip().splitlines()
    caught = True
    for number, run in controls:
        lines = (run.stdout + run.stderr).strip().splitlines()
        failed = run.returncode == 0 and any('counterexample: ' in line for line in lines)
        caught &= failed
        output.append('negative control %d: %s; %s' % (number, 'fails as it must' if failed else 'DID NOT FAIL',
                                                        lines[-1] if lines else 'no output'))
    output += ['wiring: ' + problem for problem in problems]
    passed = result.returncode == 0 and caught and not problems
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': 'host property test',
                      'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
