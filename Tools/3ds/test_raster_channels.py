#!/usr/bin/env python3
"""Host property test: both raster colours reach the combiner for every channel setup (commit 4ecae88, protocol P12).

P29 (I-RASTER-1): the lookup carrier plans both channels with
rasterCarrierStrictFinite(lookupCarrier) (gx_raster_color.hpp), so it never
refuses a draw the ordinary route draws (zero-distance lights, a vertex at a
light). Any carrier refusal fails. Negative control: the same binary with
--old-carrier (the strict planning before the fix) must fail with I-RASTER-1
counterexamples.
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
FLAGS = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(ROOT / 'Source/extern/aurora/include'),
         '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def wiring():
    """The lookup carrier of drawGxCommand: raster 0 (rasterReadMask[0]) into the primary colour,
    raster 1 (rasterReadMask[1]) into the two lookup UV pairs. The C++ test covers the parts."""
    text = re.sub(r'\s+', '', (NATIVE / 'gx_command_draw.cpp').read_text())
    needed = [
        'gx::planRasterColorChannel(draw.registers,0,lookupCarrier?material.rasterReadMask[0]:1,colorPlan,&colorError,'
        'gx::rasterCarrierStrictFinite(lookupCarrier))',
        'gx::planRasterColorChannel(draw.registers,1,lookupCarrier?material.rasterReadMask[1]:1,*secondColorPlan,&colorError,'
        'gx::rasterCarrierStrictFinite(lookupCarrier))',
        'gx::evaluateRasterColor(colorPlan,decoded,color,&colorError,&vertex)',
        'gx::evaluateRasterColor(*secondColorPlan,decoded,second,&colorError,&vertex)',
        'target.color=color;',
        'target.texcoord[originalTextureCount]=dusk::pica::colorLookupUv(secondColor[0],secondColor[1]);',
        'target.texcoord[originalTextureCount+1]=dusk::pica::colorLookupUv(secondColor[2],secondColor[3]);',
        'gx::planRasterLookupMaterial(state,material,&planError,policy)',
    ]
    for fragment in needed:
        if fragment not in text:
            raise SystemExit('the lookup carrier of gx_command_draw.cpp changed; update the property test: ' + fragment)


def main():
    wiring()
    compiler = os.environ.get('CXX', 'clang++')
    with tempfile.TemporaryDirectory(prefix='raster-channels-') as work:
        binary = Path(work) / 'raster-channels-property-test'
        subprocess.run([compiler, *FLAGS, str(NATIVE / 'tests/raster_channels_property_test.cpp'),
                        str(NATIVE / 'runtime/gx_raster_color.cpp'), str(NATIVE / 'runtime/gx_pica_material.cpp'),
                        '-o', str(binary)], cwd=ROOT, check=True)
        result = subprocess.run([str(binary), *sys.argv[1:2]], cwd=ROOT, env=ENV, capture_output=True, text=True)
        # Negative control (P29): the carrier planned strictly, as before the fix, must fail on I-RASTER-1.
        control = subprocess.run([str(binary), *sys.argv[1:2], '--old-carrier'], cwd=ROOT, env=ENV,
                                 capture_output=True, text=True)
    output = (result.stdout + result.stderr).strip().splitlines()
    control_lines = (control.stdout + control.stderr).strip().splitlines()
    caught = control.returncode == 1 and any(line.startswith('COUNTEREXAMPLE I-RASTER-1') for line in control_lines)
    summary = [line for line in control_lines if line.startswith('raster channel properties:')]
    output.append('negative control (lookup carrier planned strictly, as before P29): %s; %s'
                  % ('fails as it must' if caught else 'DID NOT FAIL', summary[0] if summary else 'no summary'))
    passed = result.returncode == 0 and caught
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': 'host exhaustive and synthetic',
                      'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
