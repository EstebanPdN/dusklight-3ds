#!/usr/bin/env python3
"""Retained-screen key inputs (I-HUD-16, protocol item P19).

Console counterexample (screen-tape.txt v, cases 82, 90 and 112 of the batch-1203 verify
build): recordings of a 2D screen differed from a fresh draw under an equal fingerprint and an
equal gx::screenBankKey, first at
  A. register 0x2c1, uniform rows 3 and 4: the normal rows of the multi-texture rigid route,
     read from the XF normal matrix memory that no 2D pane loads (the 3D scene's last one);
  B. register 0x103, the blend constant: Citro3D sends its whole effect group at a recording's
     first draw, and the constant held the opacity of the last actor drawn with rule "fade".
Neither reaches a pixel of the screen; both are now taken out at the source (zero normal rows
for draws that read no normal, gx_rigid_vertex.hpp; the constant set to zero at each recording's
start, gx_pica.cpp resetPicaBlendConstant), so recordings under an equal key are equal word for
word and the verify mode can be exact.

Part A (screen_key_normal_rows_test.cpp): the real planner and key over pane banks that differ
only in the normal matrix memory; the rule before P19 (its text, with the P19 line taken out) is
the negative control. The assembled vertex programs (general program and the variant the runtime
chooses) then run on the old stale rows and the new zero rows with pica_vertex_interp.py: every
output bit must be equal (no pixel moved, before or after). A planted mutant (the P19 line off)
must fail.
Part B (screen_blend_constant_test.cpp): the real applied-state filter and resetPicaBlendConstant
(text of gx_pica.cpp) over random sequences of faded actors, 2D recordings (some empty), replays
and invalidations; every faded draw must read its own opacity, every recording of a screen must
carry the same constant, no 2D blend reads the constant; negative controls: no reset (the
console's words), the reset without forgetting the faded state (a faded draw reads 0).
Source gates: the only C3D_BlendingColor calls are applyPicaFadeBlend and the reset; the only
callers of duskNativeDrawFade are 3D (J3DPacket.cpp, d_a_grass.cpp); the screen fingerprint's
ambient XF words do not include the matrix memory; both recording starts call the reset.

    python3 -I Tools/3ds/test_screen_key_inputs.py [SEEDS]
"""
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
NATIVE = ROOT / 'Source/platforms/3ds'
AURORA = ROOT / 'Source/extern/aurora'
BUILD = ROOT / 'Build/3ds-host-contracts/screen-key'
sys.path.insert(0, str(Path(__file__).resolve().parent))
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer',
         '-Wall', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
DEVKITPRO = Path(os.environ.get('DEVKITPRO') or next((p for p in (Path.home() / 'devkitpro', Path('/opt/devkitpro')) if p.is_dir()),
                                                     '/opt/devkitpro'))

P19_LINE = 'if(normalsUnused){values[3+row]={};continue;}'
NEW_NORMAL = ('0x400+3*index+3*row+c;\n            if(!r.xfValid[at]||(r.xf[at]&0x7fffffffu)>limit)return false;')
OLD_NORMAL = ('0x400+3*index+3*row+c;\n            if(!r.xfValid[at]){if(normalsUnused){values[3+row][c]=0;continue;}return false;}\n'
              '            if((r.xf[at]&0x7fffffffu)>limit)return false;')


def once(text, old, new, what):
    if text.count(old) != 1:
        raise SystemExit(f'{what}: text not found once (the source changed: update the runner)')
    return text.replace(old, new, 1)


def old_place(header):
    """placeRigidMatrix as it was before P19, from the header's own text."""
    start = header.index('template<bool checkPairedTexgen>\ninline bool placeRigidMatrix(')
    end = header.index('inline bool addRigidMatrix(', start)
    text = header[start:end]
    text = once(text, '        ' + P19_LINE + '\n', '', 'old rule (P19 line)')
    return once(text, NEW_NORMAL, OLD_NORMAL, 'old rule (normal words)')


def compile_(sources, out, extra=()):
    subprocess.run(['clang++', *FLAGS, *extra, *map(str, sources), '-o', str(out)], cwd=ROOT, check=True)


def run(exe, *args, expect_fail=False):
    result = subprocess.run([str(exe), *map(str, args)], cwd=ROOT, env=ENV, capture_output=True, text=True, timeout=900)
    if expect_fail:
        if result.returncode == 0:
            raise SystemExit(f'{exe.name}: a planted mutant passed:\n{result.stderr[-2000:]}')
        return result
    if result.returncode:
        print(result.stdout[-3000:] + result.stderr[-3000:], end='')
        result.check_returncode()
    return result


def normal_rows(results, seeds):
    native = NATIVE
    header = (native / 'runtime/gx_rigid_vertex.hpp').read_text()
    (BUILD / 'old_place.inc').write_text(old_place(header))
    others = ['runtime/gx_commands.cpp', 'runtime/gx_vertex_decode.cpp', 'runtime/gd_native.cpp', 'runtime/gx_rigid_decode.cpp',
              'runtime/gx_vertex_transform.cpp', 'runtime/gx_pica_math.cpp', 'runtime/gx_raster_color.cpp']
    aurora = [AURORA / 'lib/dolphin/gd/GDGeometry.cpp', AURORA / 'lib/gx/dl.cpp', AURORA / 'lib/gx/attr_fmt.cpp']
    extra = ['-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(AURORA / 'include'), '-I' + str(BUILD), '-Wextra', '-Wno-switch']
    exe = BUILD / 'screen-key-normal-rows'
    compile_([native / 'tests/screen_key_normal_rows_test.cpp', *(native / o for o in others), *aurora], exe, extra)
    result = run(exe, seeds)
    data = json.loads(result.stdout)
    s = data['summary']
    print(result.stderr.strip(), file=sys.stderr)
    if s['failures'] or not s['unlit'] or not s['ambientOnly'] or not s['lit']:
        raise SystemExit('I-HUD-16 A: ' + json.dumps(s))
    if not s['oldStale']:
        raise SystemExit('I-HUD-16 A negative control: the rule before P19 gave no stale row (it must, as on the console)')
    # The vertex programs on the stale rows of two banks and the new zero rows.
    picasso = DEVKITPRO / 'tools/bin/picasso'
    if not picasso.is_file():
        shader = f'vertex programs not run: no picasso at {picasso} (devkitPro tools)'
    else:
        shader = shader_check(data)
    results.append(f"I-HUD-16 A: {s['keyEqual']} pane draws over two banks with an equal screenBankKey; "
                   f"{s['unlit']} unlit and {s['ambientOnly']} ambient-only plans exact on all 94 rows "
                   f"({s['refused'][0] + s['refused'][1]} refused by the planner under both banks), {s['lit']} lit controls read "
                   f"their normal rows; negative control (rule before P19): {s['oldStale']} stale replays, {s['oldStaleRow3']} "
                   f"first in row 3; {shader}")
    mutant(results, header, others, aurora, extra, seeds)


def shader_check(data):
    import pica_vertex_interp as pica
    import test_vertex_variants as variants
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        shbin = variants.assemble(Path(temp))
    rng = random.Random(1219)
    vertices = compared = 0
    for case in data['cases']:
        if case['variant'] != case['oldVariant']:
            raise SystemExit(f"seed {case['seed']}: the variant key read the normal rows")
        program = shbin.programs[case['variant']]
        ints = ((case['lights'] - 1, 0, 4, 0), (0, 0, 0, 0), (0, 0, 0, 0), (0, 0, 0, 0))
        raw = variants.record_bytes(rng, 32, [(0, 3)])
        for vertex in variants.decode(raw, 32, 8):
            outputs = []
            for rows in (case['new'], case['old1'], case['old2']):
                for chosen in {0, case['variant']}:
                    outputs.append(pica.run(shbin, shbin.programs[chosen], vertex, rows + [[0.0] * 4] * 2, ints=ints).outputs)
            first = outputs[0]
            for other in outputs[1:]:
                if not variants.same_bits(first, other):
                    raise SystemExit(f"seed {case['seed']}: an output changed with the normal rows\n  {first}\n  {other}")
                compared += 1
            vertices += 1
    return (f"vertex programs: {len(data['cases'])} plans, {vertices} vertices, {compared} output sets "
            f"bit-identical between stale and zero normal rows (general program and chosen variant)")


def mutant(results, header, others, aurora, extra, seeds):
    native = NATIVE
    # Planted mutant: the P19 line off.
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        tree = Path(temp) / '3ds'
        shutil.copytree(native / 'runtime', tree / 'runtime')
        (tree / 'tests').mkdir()
        shutil.copy(native / 'tests/screen_key_normal_rows_test.cpp', tree / 'tests')
        mutated = tree / 'runtime/gx_rigid_vertex.hpp'
        mutated.write_text(once(header, P19_LINE, 'if(false){values[3+row]={};continue;}', 'mutant'))
        mutant = Path(temp) / 'mutant'
        compile_([tree / 'tests/screen_key_normal_rows_test.cpp', *(tree / o for o in others), *aurora], mutant, extra)
        run(mutant, min(int(seeds), 3000), expect_fail=True)
    results.append('I-HUD-16 A mutants: 1 of 1 caught (normal rows read from the registers again)')


APPLIED_START = 'namespace {\n// Native PICA state filter'
APPLIED_END = '    if(appliedState.valid&&appliedState.fade<255)invalidateAppliedState();\n}\n'


def blend_constant(results, seeds):
    if not (DEVKITPRO / 'libctru/include/c3d/effect.h').is_file():
        results.append(f'I-HUD-16 B not run: no Citro3D headers under {DEVKITPRO} (devkitPro)')
        return
    source = (NATIVE / 'gx_pica.cpp').read_text()
    start = source.index(APPLIED_START)
    end = source.index(APPLIED_END, start) + len(APPLIED_END)
    block = source[start:end]
    if 'void resetPicaBlendConstant(){' not in block:
        raise SystemExit('gx_pica.cpp: resetPicaBlendConstant is not after the applied-state filter')
    variants = {
        'new': block,
        # Negative control 1: no reset at a recording's start (the console build).
        'old': once(block, '    C3D_BlendingColor(0);\n    if(appliedState.valid&&appliedState.fade<255)invalidateAppliedState();\n',
                    '', 'old rule'),
        # Negative control 2: the reset without forgetting a faded applied state.
        'keep': once(block, '    if(appliedState.valid&&appliedState.fade<255)invalidateAppliedState();\n', '', 'mutant'),
    }
    extra = ['-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(AURORA / 'include'), '-I' + str(DEVKITPRO / 'libctru/include'),
             '-Wextra']
    out = {}
    for name, text in variants.items():
        folder = BUILD / f'blend-{name}'
        folder.mkdir(exist_ok=True)
        (folder / 'pica_applied_state.inc').write_text(text)
        exe = folder / 'screen-blend-constant'
        compile_([NATIVE / 'tests/screen_blend_constant_test.cpp', NATIVE / 'gx_material_pica.cpp', NATIVE / 'runtime/gx_pica_material.cpp'],
                 exe, [*extra, '-I' + str(folder), f'-DP19_EXPECT={ {"new": 0, "old": 1, "keep": 2}[name] }'])
        out[name] = run(exe, seeds).stderr.strip().splitlines()[-1]
    results.append(out['new'])
    results.append('I-HUD-16 B negative controls: ' + out['old'] + ' | ' + out['keep'])


def source_gates(results):
    native = NATIVE
    callers = []
    for path in (ROOT / 'Source').rglob('*.c*'):
        if '/tests/' in str(path) or path.suffix not in ('.cpp', '.c', '.cc'):
            continue
        text = path.read_text(errors='replace')
        for m in re.finditer(r'C3D_BlendingColor\(', text):
            line = text[:m.start()].count('\n') + 1
            callers.append((str(path.relative_to(ROOT)), line))
    headers = [p for p in native.rglob('*.hpp') if '/tests/' not in str(p)]
    for path in headers:
        if 'C3D_BlendingColor(' in path.read_text(errors='replace'):
            callers.append((str(path.relative_to(ROOT)), 0))
    names = sorted({p for p, _ in callers})
    expected = ['Source/platforms/3ds/gx_blend_pica.hpp', 'Source/platforms/3ds/gx_pica.cpp']
    if names != expected:
        raise SystemExit(f'C3D_BlendingColor is called from {names}, expected only {expected}: read the new caller')
    pica = (native / 'gx_pica.cpp').read_text()
    if pica.count('C3D_BlendingColor(') != 1 or (native / 'gx_blend_pica.hpp').read_text().count('C3D_BlendingColor(') != 1:
        raise SystemExit('C3D_BlendingColor: one call each in applyPicaFadeBlend and resetPicaBlendConstant expected')
    fade = []
    for path in (ROOT / 'Source').rglob('*.cpp'):
        if '/tests/' in str(path):
            continue
        text = path.read_text(errors='replace')
        if re.search(r'^[^/\n]*\bduskNativeDrawFade\(\s*[^)u]', text, re.M):
            fade.append(str(path.relative_to(ROOT)))
    allowed = {'Source/libs/JSystem/src/J3DGraphBase/J3DPacket.cpp', 'Source/src/d/actor/d_a_grass.cpp',
               'Source/platforms/3ds/runtime/gx_front_wrap.cpp', 'Source/platforms/3ds/gx_pica.cpp'}
    if not fade or set(fade) - allowed:
        raise SystemExit(f'duskNativeDrawFade callers {sorted(fade)}: only 3D draws may set an opacity (a 2D one would read the constant)')
    screen = (ROOT / 'Source/libs/JSystem/src/J2DGraph/J2DScreen.cpp').read_text()
    ambient = screen[screen.index('void nativeMeasureAmbient('):screen.index('int nativeScreenTapeBegin(')]
    xf = [int(x, 16) for x in re.findall(r'xf\((0x[0-9a-f]+)\)', ambient)]
    ranges = [(int(a, 16), int(b, 16)) for a, b in re.findall(r'at = (0x[0-9a-f]+); at <= (0x[0-9a-f]+)', ambient)]
    if any(0x400 <= x < 0x460 for x in xf) or any(a < 0x460 and b >= 0x400 for a, b in ranges) or not ranges:
        raise SystemExit('J2DScreen.cpp nativeMeasureAmbient: expected no XF normal matrix word (update the property)')
    tape = (native / 'runtime/screen_tape_ctru.cpp').read_text()
    for function in ('[[gnu::noinline]] int beginSynced(', 'void drawRecordingBegin('):
        at = tape.index(function)
        body = tape[at:tape.index('\n}\n', at)]
        reset, mark = body.find('resetPicaBlendConstant();'), body.find('tapeMarkContextChanged();')
        if reset < 0 or mark < 0 or reset > mark:
            raise SystemExit(f'screen_tape_ctru.cpp {function}: resetPicaBlendConstant() must come before tapeMarkContextChanged()')
    results.append(f'I-HUD-16 source gates: C3D_BlendingColor only in {", ".join(expected)}; opacity set only by '
                   f'{", ".join(sorted(Path(f).name for f in fade))} (3D draws); no XF matrix word in the screen fingerprint; '
                   'both recording starts reset the constant')


def main():
    seeds = sys.argv[1] if len(sys.argv) > 1 else '20000'
    BUILD.mkdir(parents=True, exist_ok=True)
    results = []
    source_gates(results)
    normal_rows(results, seeds)
    blend_constant(results, seeds)
    print(json.dumps({'status': 'pass', 'origin': 'host synthetic (real gx_rigid_vertex.hpp planner, gx_commands.cpp key, '
                      'gx_pica.cpp applied-state text, assembled gx_rigid_mt programs)', 'output': results}, indent=2))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
