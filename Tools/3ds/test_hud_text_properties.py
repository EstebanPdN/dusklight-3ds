#!/usr/bin/env python3
"""Host property tests of the HUD tape's record-on-change and the per-line text glow (protocol item P17).

hud_change_property_test.cpp: the HUD tape with hudchange (runtime/hud_change.hpp)
gives the picture of a HUD drawn in every picture, for random HUD inputs.
glyph_halo_property_test.cpp: the text glow prepared per line leaves the GX
state the per-letter glow leaves at every letter's quad and at the line's end,
through the real native typed GX setters, for random text.
Fixed seeds; a counterexample prints a COUNTEREXAMPLE line with its seed.
"""
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'Build/3ds-host-contracts/hud-text-properties'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    n = ROOT / 'Source/platforms/3ds'
    aurora = ROOT / 'Source/extern/aurora'
    hud = BUILD / 'hud-change-property-test'
    subprocess.run(['clang++', *FLAGS, '-Wextra', str(n / 'tests/hud_change_property_test.cpp'), '-o', str(hud)],
                   cwd=ROOT, check=True)
    # The native typed GX setters, as test_material_memo.py builds them.
    gx = [n / x for x in ['runtime/gx_pixel_commands.cpp', 'runtime/gx_stream.cpp', 'runtime/gx_tev_commands.cpp',
                          'gx_api.cpp', 'gx_command_api.cpp', 'runtime/gx_raster_plan.cpp', 'runtime/gx_pica_math.cpp',
                          'runtime/gx_transform_commands.cpp', 'runtime/gx_vertex_commands.cpp',
                          'runtime/gx_lighting_commands.cpp', 'runtime/gx_state.cpp', 'runtime/gx_commands.cpp',
                          'runtime/gx_vertex_decode.cpp', 'runtime/resource_archive.cpp', 'runtime/gd_native.cpp']]
    gx += [aurora / x for x in ['lib/gx/dl.cpp', 'lib/gx/attr_fmt.cpp', 'lib/dolphin/gd/GDGeometry.cpp',
                                'lib/dolphin/gd/GDPixel.cpp', 'lib/dolphin/gd/GDTev.cpp', 'lib/dolphin/gd/GDIndirect.cpp']]
    halo = BUILD / 'glyph-halo-property-test'
    subprocess.run(['clang++', *FLAGS, '-Wextra', '-Wno-switch', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
                    '-I' + str(aurora / 'include'), *map(str, gx), str(n / 'tests/glyph_halo_property_test.cpp'),
                    '-o', str(halo)], cwd=ROOT, check=True)
    output, status = [], 'pass'
    for command in ([str(hud), '2000'], [str(halo), '300']):
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, env=ENV, timeout=600)
        output += (result.stdout + result.stderr).strip().splitlines()
        if result.returncode:
            status = 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic', 'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
