#!/usr/bin/env python3
"""Rule "fade" (Alpha 24): the opacity of an actor from its distance, the band and the hysteresis
(Source/include/d/d_native_lod.h, tests/native_lod_test.cpp), and the raster and combiner override of
a faded draw (runtime/gx_fade.hpp, gx_blend_pica.hpp, tests/gx_fade_test.cpp), on the host with
ASan/UBSan; the override against the installed Citro3D headers and the real applyPicaMaterial.
No GPU or console execution."""
import argparse
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / 'Diagnostics/alpha24/native-fade'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, default=OUT)
    out = parser.parse_args().output
    out.mkdir(parents=True, exist_ok=True)
    native = ROOT / 'Source/platforms/3ds'
    devkit = Path(os.environ.get('DEVKITPRO', str(Path.home() / 'devkitpro')))
    sanitize = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror']
    builds = {
        'native_lod_test': ['clang++', '-std=c++20', *sanitize, '-I' + str(ROOT / 'Source/include'),
                            str(native / 'tests/native_lod_test.cpp')],
        'gx_fade_test': ['clang++', '-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', *sanitize,
                         '-I' + str(ROOT / 'Source/extern/aurora/include'), '-I' + str(devkit / 'libctru/include'),
                         str(native / 'tests/gx_fade_test.cpp'), str(native / 'gx_material_pica.cpp'),
                         str(native / 'runtime/gx_pica_material.cpp')],
    }
    receipt = {'status': 'running', 'tests': {}}
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    failed = False
    for name, command in builds.items():
        binary = out / name
        built = subprocess.run([*command, '-o', str(binary)], capture_output=True, text=True, timeout=180)
        if built.returncode:
            print(built.stdout + built.stderr)
            receipt['tests'][name] = 'build failed'
            failed = True
            continue
        ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60, env=env)
        print(ran.stdout + ran.stderr, end='')
        receipt['tests'][name] = 'pass' if ran.returncode == 0 else 'fail'
        failed |= ran.returncode != 0
    receipt['status'] = 'fail' if failed else 'pass'
    (out / 'results.json').write_text(json.dumps(receipt, indent=1) + '\n')
    print('test_native_fade:', receipt['status'])
    raise SystemExit(1 if failed else 0)


if __name__ == '__main__':
    main()
