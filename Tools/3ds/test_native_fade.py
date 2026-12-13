#!/usr/bin/env python3
"""Rule "fade" (Alpha 24): the opacity of an actor from its distance, the band and the hysteresis
(Source/include/d/d_native_lod.h, tests/native_lod_test.cpp), and the raster and combiner override of
a faded draw (runtime/gx_fade.hpp, gx_blend_pica.hpp, tests/gx_fade_test.cpp), on the host with
ASan/UBSan; the override against the installed Citro3D headers and the real applyPicaMaterial; and
the grass and flower fade runs (property test P18, tests/foliage_runs_property_test.cpp: the batches
draw the tufts per-tuft fading draws). No GPU or console execution."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess

# The lines of the game's grass and flower loops that foliage_runs_property_test.cpp transliterates
# (file, line, times): a change to a loop must come with the model's.
FOLIAGE_PINS = [
    ('Source/src/d/actor/d_grass.inc', 'levels |= dNativeLod::foliageRunLevelMask(blade->mDrawOpacity);', 1),
    ('Source/src/d/actor/d_grass.inc', 'if (blade->mDrawOpacity == 0) continue;', 2),
    ('Source/src/d/actor/d_grass.inc', 'if (dNativeLod::foliageRunLevelIndex(blade->mDrawOpacity) != pass) {', 1),
    ('Source/src/d/actor/d_grass.inc', 'if (runOpacity != 255) duskNativeDrawFade(runOpacity);', 1),
    ('Source/src/d/actor/d_grass.inc', '} else if (runOpacity != level) {', 1),
    ('Source/src/d/actor/d_grass.inc', 'if (runOpacity != 255) duskNativeDrawFade(255);', 1),
    ('Source/src/d/actor/d_flower.inc', 'levels |= dNativeLod::foliageRunLevelMask(f->mDrawOpacity);', 2),
    ('Source/src/d/actor/d_flower.inc', 'if (flower->mDrawOpacity == 0) continue;', 2),
    ('Source/src/d/actor/d_flower.inc', 'if (dNativeLod::foliageRunLevelIndex(flower->mDrawOpacity) != pass) continue;', 2),
    ('Source/src/d/actor/d_flower.inc', 'if (level != runOpacity) {', 2),
    ('Source/src/d/actor/d_flower.inc', 'if (runOpacity != 255) duskNativeDrawFade(255);', 2),
]
FOLIAGE_SUMMARY = re.compile(r'^foliage run properties: 256 opacities exhaustively, (\d+) random lists .* 0 counterexamples$', re.M)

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
        'foliage_runs_property_test': ['clang++', '-std=c++20', *sanitize, '-I' + str(ROOT / 'Source/include'),
                                       str(native / 'tests/foliage_runs_property_test.cpp')],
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
        passed = ran.returncode == 0
        if name == 'foliage_runs_property_test':
            passed &= FOLIAGE_SUMMARY.search(ran.stdout) is not None
            for path, line, times in FOLIAGE_PINS:
                found = (ROOT / path).read_text().count(line)
                if found != times:
                    print(f'foliage pin: {path} has {found} of {times} x {line!r}; update the model')
                    passed = False
        receipt['tests'][name] = 'pass' if passed else 'fail'
        failed |= not passed
    receipt['status'] = 'fail' if failed else 'pass'
    (out / 'results.json').write_text(json.dumps(receipt, indent=1) + '\n')
    print('test_native_fade:', receipt['status'])
    raise SystemExit(1 if failed else 0)


if __name__ == '__main__':
    main()
