#!/usr/bin/env python3
"""Host property test: J3D models without TEX1 load with an empty texture table (protocol P09, row 011).

Links the original J3D loader, J3DTexture with its native texture registration and
the JKR heaps under ASan/UBSan, and loads generated model files. --prove-bug also
builds the loader without the 3DS fix and requires the test to fail on it.
"""
import argparse
import concurrent.futures
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
LOADER = 'libs/JSystem/src/J3DGraphLoader/J3DModelLoader.cpp'
TEST = 'platforms/3ds/tests/model_loader_tex1_property_test.cpp'
CPP = [TEST, LOADER] + ['libs/JSystem/src/' + p + '.cpp' for p in [
    'J3DGraphLoader/J3DModelLoaderCalcSize', 'J3DGraphLoader/J3DJointFactory', 'J3DGraphLoader/J3DShapeFactory',
    'J3DGraphLoader/J3DMaterialFactory', 'J3DGraphLoader/J3DMaterialFactory_v21',
    'J3DGraphAnimator/J3DModelData', 'J3DGraphAnimator/J3DJointTree', 'J3DGraphAnimator/J3DShapeTable',
    'J3DGraphAnimator/J3DJoint', 'J3DGraphAnimator/J3DMaterialAttach',
    'J3DGraphBase/J3DMaterial', 'J3DGraphBase/J3DMatBlock', 'J3DGraphBase/J3DShape', 'J3DGraphBase/J3DShapeMtx',
    'J3DGraphBase/J3DShapeDraw', 'J3DGraphBase/J3DTexture', 'J3DGraphBase/J3DTevs', 'J3DGraphBase/J3DGD',
    'J3DGraphBase/J3DSys', 'J3DGraphBase/J3DTransform', 'J3DGraphBase/J3DPacket', 'J3DGraphBase/J3DVertex',
    'J3DGraphBase/J3DStruct', 'JUtility/JUTNameTab', 'JUtility/JUTTexture', 'JUtility/JUTPalette',
    'JMath/JMATrigonometric', 'JMath/JMath', 'JSupport/JSUList',
    'JKernel/JKRHeap', 'JKernel/JKRExpHeap', 'JKernel/JKRSolidHeap', 'JKernel/JKRDisposer']]
CPP += ['platforms/3ds/tests/host_primitives.cpp', 'platforms/3ds/tests/host_j3d_boundaries.cpp',
        'src/helpers/string.cpp', 'platforms/3ds/gx_api.cpp', 'platforms/3ds/gx_command_api.cpp',
        'extern/aurora/lib/gx/dl.cpp', 'extern/aurora/lib/gx/attr_fmt.cpp',
        'extern/aurora/lib/dolphin/gd/GDLight.cpp', 'extern/aurora/lib/dolphin/gd/GDGeometry.cpp']
CPP += ['platforms/3ds/runtime/' + n + '.cpp' for n in [
    'bootstrap', 'os_sync', 'os_arena', 'os_time', 'gd_native', 'resource_archive', 'gx_state', 'texture_gx',
    'texture_resources', 'gx_tev_commands', 'gx_texture_commands', 'gx_transform_commands', 'gx_vertex_commands',
    'gx_lighting_commands', 'gx_stream', 'gx_commands', 'gx_vertex_decode', 'gx_copy_execution', 'gx_copy_pixels',
    'gx_copy_commands', 'gx_framebuffer', 'gx_framebuffer_scale', 'copy_lifecycle_probe']]
MATH = ['mtx', 'mtx44', 'vec']
# BE<enum>::swap (helpers/endian_gx.hpp) reads byte-swapped words as GX enums
# while swapping in place; the enum sanitizer flags every VTX1/SHP1 list for
# that, by design of the endian layer. Every other UBSan check stays on.
SANITIZE = ['-fsanitize=address,undefined', '-fno-sanitize=enum']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def wiring():
    """Both model loaders keep the empty-table fix (the material table one always had it)."""
    text = (SOURCE / LOADER).read_text()
    fix = re.compile(r'if \(mpMaterialTable->mTexture == NULL\) \{\s*mpMaterialTable->mTexture = JKR_NEW J3DTexture\(0, NULL\);')
    if len(fix.findall(text)) != 3:
        raise SystemExit('J3DModelLoader.cpp: expected the empty texture table in load, loadMaterialTable and '
                         'loadBinaryDisplayList')


def build(work, compiler, loader=None):
    flags = ['-O1', '-g', *SANITIZE, '-fno-omit-frame-pointer', '-ffunction-sections', '-fdata-sections',
             '-fno-strict-aliasing', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-DMTX_USE_PS=1',
             '-I' + str(SOURCE / 'extern/aurora/include')]
    game = [*flags, '-std=c++20', '-DDUSK_BUILDING_GAME=1', '-DVERSION=0', '-DPARTIAL_DEBUG=1', '-DAVOID_UB=1',
            '-DDUSK_TEST_KERNEL=1', '-Wno-multichar', '-Wno-deprecated-declarations', '-Wno-invalid-noreturn']
    for inc in ['include', 'libs/JSystem/include', 'extern/aurora/include/dolphin', 'sdk/include', 'src']:
        game += ['-I' + str(SOURCE / inc)]
    for inc in ['extern/aurora/include/dolphin/types.h', 'include/global.h']:
        game += ['-include', str(SOURCE / inc)]
    math = json.loads((SOURCE / 'platforms/3ds/compile/math_sources.json').read_text())['sources']
    units = []
    # The test itself is held to -Wall -Werror with the game's headers as system
    # headers; original sources keep their warnings quiet.
    strict = [('-isystem' + a[2:]) if a.startswith('-I' + str(SOURCE)) and 'aurora/include' not in a else a for a in game]
    for relative in CPP:
        path = loader if (loader and relative == LOADER) else SOURCE / relative
        units.append((path, [compiler, *strict, '-Wall', '-Werror'] if relative == TEST else [compiler, *game, '-w']))
    c = 'clang' if 'clang' in Path(compiler).name else 'cc'
    units += [(SOURCE / p['path'], [c, *flags, '-std=c11', '-w']) for p in math if Path(p['path']).stem in MATH]
    objects = []

    def one(index_unit):
        index, (path, command) = index_unit
        obj = Path(work) / f'{index:02d}-{path.stem}.o'
        result = subprocess.run([*command, '-c', str(path), '-o', str(obj)], capture_output=True, text=True)
        return obj, result

    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for obj, result in pool.map(one, enumerate(units)):
            if result.returncode:
                sys.stdout.write(result.stdout + result.stderr)
                raise SystemExit('compile failure: ' + obj.name)
            objects.append(str(obj))
    binary = Path(work) / 'model-loader-tex1-property-test'
    dead = '-Wl,-dead_strip' if sys.platform == 'darwin' else '-Wl,--gc-sections'
    subprocess.run([compiler, *SANITIZE, dead, *objects, '-o', str(binary)], check=True)
    return binary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('models', nargs='?', default='400')
    parser.add_argument('--prove-bug', action='store_true',
                        help='also build the loader without the 3DS fix and require counterexamples')
    args = parser.parse_args()
    wiring()
    compiler = shutil.which(os.environ.get('CXX', 'clang++')) or 'clang++'
    output = []
    status = 0
    with tempfile.TemporaryDirectory(prefix='model-loader-tex1-') as work:
        binary = build(work, compiler)
        result = subprocess.run([str(binary), args.models], cwd=ROOT, env=ENV, capture_output=True, text=True)
        output += (result.stdout + result.stderr).strip().splitlines()
        status = result.returncode
        if args.prove_bug and status == 0:
            text = (SOURCE / LOADER).read_text()
            fixed = ('    if (mpMaterialTable->mTexture == NULL) {\n'
                     '        mpMaterialTable->mTexture = JKR_NEW J3DTexture(0, NULL);\n    }\n#endif')
            mutated = Path(work) / 'mutant' / 'J3DModelLoader.cpp'
            mutated.parent.mkdir()
            mutated.write_text(text.replace(fixed, '#endif'))
            mutant = build(mutated.parent, compiler, mutated)
            proof = subprocess.run([str(mutant), args.models], cwd=ROOT, env=ENV, capture_output=True, text=True)
            caught = proof.returncode != 0 and 'P09-a texture table is null' in proof.stdout
            output.append('pre-fix loader (TEX1 fix removed): ' +
                          ('caught, exit ' + str(proof.returncode) if caught else 'NOT caught'))
            status = 0 if caught else 1
    print(json.dumps({'status': 'pass' if status == 0 else 'fail',
                      'origin': 'host original J3D loader/J3DTexture/JKR with generated models; no console',
                      'output': output}, indent=2))
    return status


if __name__ == '__main__':
    raise SystemExit(main())
