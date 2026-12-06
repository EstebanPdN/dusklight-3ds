#!/usr/bin/env python3
"""Host property test: the trimmed record key (features.txt keytrim, C3 of batch 1203; I-PICA-38).

Source/platforms/3ds/tests/record_key_property_test.cpp runs the real planners
(decodeMaterial, planPicaMaterial, planRaster) on random register banks:
banks that differ only in words the trimmed key leaves out and in the
patched rows share one key and, patched, plan exactly as a fresh bank (RK-1);
a change of any keyed word changes the key (RK-2); every map a plan binds is
keyed (RK-3). Negative controls: the key without the alpha compare (BP 0xf3),
without stage 0's colour word (BP 0xc0) and without the blend word (BP 0x41)
must each fail RK-1 with a counterexample.

It also checks by text that gx_command_draw.cpp asks for the trimmed parts
only through keytrim and only for recorded shapes (the shape call sites: five
of today's path, and two of native Link PICA, which compares the parts its
capture kept with the parts of the live registers made the same way).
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
CONTROLS = ['0xf3', '0xc0', '0x41']


def wiring():
    """The trimmed parts replace the full key's bp and texture parts only under keytrim, only for shapes."""
    text = re.sub(r'\s+', '', (NATIVE / 'gx_command_draw.cpp').read_text())
    needed = [
        'if(shape&&features::on(features::More::keyTrim)){',
        'gx::TrimmedKeytrimmedKey(constgx::CommandRegisters&r){returngx::trimmedKeyParts(r);}',
        't={&r,true,r.stateEpoch,trimmedKey(r)};',
        'bp=t.key.bp;texture=t.key.texture;',
        'if(nativeTrimCache.bank==scratch)nativeTrimCache.valid=false;',
    ]
    problems = [f'missing: {fragment}' for fragment in needed if fragment not in text]
    shapes = len(re.findall(r'nativeStateKey\([^;]*,true\);', text))
    if shapes != 7:
        problems.append(f'{shapes} shape key call sites, expected 7 (record, recstore split record, translated miss, queued batch, '
                        'recorded shape, native Link PICA draw and capture)')
    if 'nativeStateKey(r,0x494d4d00u,nullptr);' not in text:
        problems.append('the immediate records no longer take the full key')
    return problems


def main():
    problems = wiring()
    compiler = os.environ.get('CXX', 'clang++')
    with tempfile.TemporaryDirectory(prefix='record-key-') as work:
        binary = Path(work) / 'record-key-property-test'
        subprocess.run([compiler, *FLAGS, str(NATIVE / 'tests/record_key_property_test.cpp'),
                        str(NATIVE / 'runtime/gx_material.cpp'), str(NATIVE / 'runtime/gx_pica_material.cpp'),
                        str(NATIVE / 'runtime/gx_raster_plan.cpp'), str(NATIVE / 'runtime/gx_pica_math.cpp'),
                        '-o', str(binary)], cwd=ROOT, check=True)
        result = subprocess.run([str(binary)], cwd=ROOT, env=ENV, capture_output=True, text=True)
        controls = [(reg, subprocess.run([str(binary), '--drop', reg, '--seeds', '60'], cwd=ROOT, env=ENV,
                                         capture_output=True, text=True)) for reg in CONTROLS]
    output = (result.stdout + result.stderr).strip().splitlines()
    caught = True
    for reg, control in controls:
        lines = (control.stdout + control.stderr).strip().splitlines()
        failed = control.returncode == 1 and any(line.startswith('COUNTEREXAMPLE RK-1') for line in lines)
        caught &= failed
        summary = [line for line in lines if line.startswith('record key properties:')]
        output.append('negative control (key without BP %s): %s; %s'
                      % (reg, 'fails as it must' if failed else 'DID NOT FAIL', summary[0] if summary else 'no summary'))
    output += ['wiring: ' + problem for problem in problems]
    passed = result.returncode == 0 and caught and not problems
    print(json.dumps({'status': 'pass' if passed else 'fail', 'origin': 'host property test',
                      'output': output}, indent=2))
    return 0 if passed else 1


if __name__ == '__main__':
    raise SystemExit(main())
