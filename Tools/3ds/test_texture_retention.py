#!/usr/bin/env python3
"""Texture retention over heaps destroyed wholesale (protocol item P23,
I-MEM-7 and I-MEM-8).

1. tests/texture_retention_property_test.cpp with the real
   runtime/texture_resources.cpp: random retains, releases, scene heaps
   destroyed with and without the range release, objects remade at a dead
   owner's address and reloaded images, against a model (fixed seeds).
2. tests/solid_heap_extent_property_test.cpp with the real JKR heaps: the live
   extent JKRSolidHeap::getRemainingUsedSize gives covers every live block and
   never reaches free storage.
3. Planted mutants of texture_resources.cpp and JKRSolidHeap.cpp, built from
   copies, must fail (negative controls).
4. Static checks with planted negative controls: dPa_control_c::removeRoomScene
   releases the scene heap's records (its own [start, end)) before it destroys
   the heap, in the 3DS build, and no other code destroys that heap;
   JUTTexture releases at its address before every new image (storeTIMG) and
   in its destructor, and takes the solid-heap extent in load.

Host only, ASan/UBSan, no devkitARM.

    python3 -I Tools/3ds/test_texture_retention.py
"""
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
NATIVE = SOURCE / 'platforms/3ds'
_spec = importlib.util.spec_from_file_location('gpu_canary_runner', Path(__file__).resolve().parent / 'test_gpu_canary.py')
_runner = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_runner)
code_only, function_bodies = _runner.code_only, _runner.function_bodies

ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
SANITIZE = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
RETENTION_SOURCES = ['runtime/texture_resources.cpp', 'runtime/gx_state.cpp', 'runtime/resource_archive.cpp', 'runtime/texture_gx.cpp']
RETENTION_FLAGS = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-DDUSK_GAME_STARTUP=1',
                   '-I' + str(SOURCE / 'extern/aurora/include'), '-Wall', '-Wextra', '-Werror']
GAME_FLAGS = (['-std=c++20', '-Wno-multichar', '-Wno-invalid-noreturn', '-Wno-deprecated-declarations'] +
              ['-D' + d for d in ['TARGET_PC=1', 'DUSK_TARGET_3DS=1', 'DUSK_BUILDING_GAME=1', 'VERSION=0', 'PARTIAL_DEBUG=1',
                                  'AVOID_UB=1', 'MTX_USE_PS=1']] +
              ['-I' + str(SOURCE / p) for p in ['include', 'libs/JSystem/include', 'extern/aurora/include',
                                                'extern/aurora/include/dolphin', 'sdk/include', 'src']] +
              ['-include', str(SOURCE / 'extern/aurora/include/dolphin/types.h'), '-include', str(SOURCE / 'include/global.h')])
HEAP_SOURCES = ['platforms/3ds/tests/host_heap_environment.cpp', 'libs/JSystem/src/JKernel/JKRHeap.cpp',
                'libs/JSystem/src/JKernel/JKRExpHeap.cpp', 'libs/JSystem/src/JKernel/JKRSolidHeap.cpp',
                'libs/JSystem/src/JKernel/JKRDisposer.cpp', 'libs/JSystem/src/JSupport/JSUList.cpp', 'src/helpers/string.cpp']
# (file, anchor, planted text): each must make its property test fail.
MUTANTS = (
    ('runtime/texture_resources.cpp', 'return at>=low&&at<high;', 'return at>=low&&at<=high;'),
    ('runtime/texture_resources.cpp', 'borrower.released=true;pendingReleases=true;++count;', '++count;'),
    ('runtime/texture_resources.cpp', 'if(borrower.owner==owner&&!borrower.released){borrower.released=true;released=true;}',
     'if(borrower.owner==owner&&!borrower.released){borrower.released=true;released=true;break;}'),
    ('libs/JSystem/src/JKernel/JKRSolidHeap.cpp', 'if(p>=start&&p<head)result=static_cast<s32>(head-p);',
     'if(p>=start&&p<head)result=static_cast<s32>(tail-p);'),
)


def build_retention(out, mutated=None, sanitize=True):
    sources = [str(NATIVE / 'tests/texture_retention_property_test.cpp')]
    for name in RETENTION_SOURCES:
        sources.append(str(mutated if mutated and name == 'runtime/texture_resources.cpp' else NATIVE / name))
    binary = out / 'texture-retention'
    # A mutant copy lives elsewhere: its own includes resolve through -I.
    includes = ['-I' + str(NATIVE / 'runtime'), '-I' + str(NATIVE)] if mutated else []
    subprocess.run(['clang++', *RETENTION_FLAGS, *(SANITIZE if sanitize else ['-O1']), *includes, *sources, '-o', str(binary)],
                   check=True, capture_output=True, text=True, timeout=300)
    return binary


def build_heap(out, mutated=None, sanitize=True):
    flags = SANITIZE if sanitize else ['-O1']
    test_object = out / 'solid-heap-extent-test.o'
    subprocess.run(['clang++', *GAME_FLAGS, *flags, '-Wall', '-Wextra', '-Werror', '-Wno-multichar', '-c',
                    str(NATIVE / 'tests/solid_heap_extent_property_test.cpp'), '-o', str(test_object)],
                   check=True, capture_output=True, text=True, timeout=300)
    sources = [str(mutated if mutated and name.endswith('JKRSolidHeap.cpp') else SOURCE / name) for name in HEAP_SOURCES]
    includes = ['-I' + str(SOURCE / 'libs/JSystem/src/JKernel')] if mutated else []
    binary = out / 'solid-heap-extent'
    subprocess.run(['clang++', *GAME_FLAGS, *flags, *includes, str(test_object), *sources, '-o', str(binary)],
                   check=True, capture_output=True, text=True, timeout=300)
    return binary


def run(binary, summary):
    result = subprocess.run([str(binary)], capture_output=True, text=True, env=ENV, timeout=600)
    lines = [line for line in result.stdout.splitlines() if line.startswith('COUNTEREXAMPLE') or line.startswith(summary)]
    return result.returncode, lines


def preprocessor_3ds(code, at):
    """True when position `at` is compiled only in the 3DS build (inside an
    `#if defined(DUSK_TARGET_3DS)` branch, not its #else)."""
    stack = []
    for line in code[:at].splitlines():
        stripped = line.strip().replace(' ', '')
        if stripped.startswith(('#if', '#ifdef', '#ifndef')):
            stack.append([stripped, False])
        elif stripped.startswith(('#else', '#elif')) and stack:
            stack[-1][1] = True
        elif stripped.startswith('#endif') and stack:
            stack.pop()
    return any(re.search(r'(?<!!)defined\(DUSK_TARGET_3DS\)', text) and not negated for text, negated in stack)


def particle_findings(text):
    """I-MEM-8: the scene heap's records go before the heap does."""
    code = code_only(text)
    found = []
    body = function_bodies(code).get('removeRoomScene', '')
    start = code.find(body) if body else -1
    release = re.search(r'releaseTextureResourcesInRange\(\s*mSceneHeap->getStartAddr\(\)\s*,\s*mSceneHeap->getEndAddr\(\)\s*\)', body)
    destroy = re.search(r'mDoExt_destroySolidHeap\(\s*mSceneHeap\s*\)', body)
    if not body:
        found.append('d_particle.cpp: removeRoomScene not found')
    elif not destroy:
        found.append('d_particle.cpp: removeRoomScene no longer destroys mSceneHeap (check the new place)')
    elif not release:
        found.append('d_particle.cpp: removeRoomScene destroys mSceneHeap without releasing its texture records')
    elif release.start() > destroy.start():
        found.append('d_particle.cpp: the scene heap is destroyed before its texture records are released')
    elif not preprocessor_3ds(code, start + release.start()):
        found.append('d_particle.cpp: the range release is not in the 3DS build')
    # No other code destroys or frees the scene heap.
    for m in re.finditer(r'(?:mDoExt_destroySolidHeap|JKRDestroy\w*|JKRFree\w*)\(\s*mSceneHeap\s*\)|mSceneHeap->(?:destroy|freeAll)\(', code):
        if not body or not (start <= m.start() < start + len(body)):
            found.append(f'd_particle.cpp:{code.count(chr(10), 0, m.start()) + 1}: mSceneHeap destroyed outside removeRoomScene')
    return found


def texture_findings(text):
    """I-MEM-7: JUTTexture drops what is left at its address before a new image,
    releases in its destructor, and takes the live extent in solid heaps."""
    code = code_only(text, keep_literals=True)
    found = []
    bodies = function_bodies(code)
    stores = [m for m in re.finditer(r'\bJUTTexture::storeTIMG\s*\(', code)]
    assigning = 0
    for m in stores:
        brace = code.find('{', _runner.matching(code, m.end() - 1, '(', ')'))
        body = code[brace:_runner.matching(code, brace, '{', '}') + 1]
        assign = re.search(r'\bmTexInfo\s*=[^=]', body)
        if not assign:
            continue
        assigning += 1
        release = re.search(r'releaseTextureResources\(\s*this\s*\)', body)
        if not release or release.start() > assign.start() or not preprocessor_3ds(code, brace + release.start()):
            found.append(f'JUTTexture.cpp:{code.count(chr(10), 0, m.start()) + 1}: storeTIMG takes a new image before releasing what is left at its address')
    if assigning < 2:
        found.append(f'JUTTexture.cpp: {assigning} storeTIMG bodies assign mTexInfo (2 expected)')
    destructor = re.search(r'JUTTexture::~JUTTexture\s*\(\s*\)\s*\{', code)
    if not destructor or not re.search(r'releaseTextureResources\(\s*this\s*\)',
                                       code[destructor.end():_runner.matching(code, destructor.end() - 1, '{', '}')]):
        found.append('JUTTexture.cpp: the destructor does not release its records')
    load = bodies.get('load', '')
    solid = re.search(r"getHeapType\(\)\s*==\s*'SLID'\s*\)\s*remaining\s*=\s*static_cast<JKRSolidHeap\s*\*>\(\s*heap\s*\)->getRemainingUsedSize\(\s*mTexInfo\s*\)", load)
    bounded = re.search(r'remaining\s*<\s*32\s*\|\|\s*!\s*dusk::native::retainTextureResource\(\s*this\s*,\s*\{[^}]*static_cast<std::size_t>\(\s*remaining\s*\)\s*\}', load)
    if not solid:
        found.append('JUTTexture.cpp: load does not take the live extent in solid heaps')
    if not bounded:
        found.append('JUTTexture.cpp: load retains without the bounded extent')
    return found


def static_checks():
    particle = (SOURCE / 'src/d/d_particle.cpp').read_text(errors='replace')
    texture = (SOURCE / 'libs/JSystem/src/JUtility/JUTTexture.cpp').read_text(errors='replace')
    lines, failed = [], False
    found = particle_findings(particle) + texture_findings(texture)
    failed |= bool(found)
    lines += [f'COUNTEREXAMPLE static {f}' for f in found]
    release = 'const std::size_t owners = dusk::native::releaseTextureResourcesInRange(\n            mSceneHeap->getStartAddr(), mSceneHeap->getEndAddr());'
    destroy = '    mDoExt_destroySolidHeap(mSceneHeap);\n    mSceneHeap = NULL;'
    store = '        dusk::native::releaseTextureResources(this);\n#endif\n        mTexInfo = param_0;'
    controls = (
        ('I-MEM-8 release removed', particle_findings, particle.replace(release, 'const std::size_t owners = 0;'), True),
        ('I-MEM-8 heap destroyed first', particle_findings,
         particle.replace(destroy, '    mSceneHeap = NULL;').replace('    // Native: destroying the heap runs no destructors',
                                                                      '    mDoExt_destroySolidHeap(mSceneHeap);\n    // Native: destroying the heap runs no destructors'), True),
        ('I-MEM-8 the wrong heap released', particle_findings,
         particle.replace(release, release.replace('mSceneHeap->getStartAddr(), mSceneHeap->getEndAddr()', 'm_resHeap->getStartAddr(), m_resHeap->getEndAddr()')), True),
        ('I-MEM-8 a second destroy elsewhere', particle_findings, particle + '\nvoid planted(){mDoExt_destroySolidHeap(mSceneHeap);}\n', True),
        ('I-MEM-7 storeTIMG releases after the new image', texture_findings,
         texture.replace(store, '        mTexInfo = param_0;\n        dusk::native::releaseTextureResources(this);\n#endif'), True),
        ('I-MEM-7 solid-heap extent removed', texture_findings,
         texture.replace("else if(heap&&heap->getHeapType()=='SLID')", "else if(false)"), True),
        ('the same texts only in comments', particle_findings,
         particle.replace(release, '// ' + release.replace('\n', '\n// ') + '\nconst std::size_t owners = 0;'), True),
        ('comments added around the real code', texture_findings,
         texture + '\n// mTexInfo = param_0; releaseTextureResources(this);\n', False))
    for label, check, changed, must_find in controls:
        base = particle if check is particle_findings else texture
        applied = changed != base
        caught = bool(check(changed))
        ok = applied and caught == must_find
        failed |= not ok
        lines.append(f'negative control {"pass" if ok else "FAIL"}: {label} {"caught" if caught else "not flagged"}{"" if applied else " (anchor not found)"}')
    return failed, lines


def main():
    output, failed = [], False
    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder)
        code, lines = run(build_retention(out), 'texture-retention:')
        output += lines
        failed |= code != 0
        code, lines = run(build_heap(out), 'solid-heap-extent:')
        output += lines
        failed |= code != 0
        for number, (name, anchor, planted) in enumerate(MUTANTS, 1):
            original = (NATIVE / name if name.startswith('runtime/') else SOURCE / name)
            text = original.read_text()
            if text.count(anchor) != 1:
                output.append(f'mutant {number} FAIL: anchor in {name} found {text.count(anchor)} times')
                failed = True
                continue
            folder_m = out / f'mutant-{number}'
            folder_m.mkdir()
            copy = folder_m / original.name
            copy.write_text(text.replace(anchor, planted))
            heap = name.endswith('JKRSolidHeap.cpp')
            binary = (build_heap if heap else build_retention)(folder_m, copy, sanitize=False)
            code, lines = run(binary, 'solid-heap-extent:' if heap else 'texture-retention:')
            caught = code != 0 and any(line.startswith('COUNTEREXAMPLE') for line in lines)
            failed |= not caught
            output.append(f'mutant {number} ({name}: {anchor!r} -> {planted!r}) {"caught" if caught else "NOT CAUGHT"}: '
                          f'{lines[-1] if lines else ""}')
    static_failed, static_lines = static_checks()
    failed |= static_failed
    output += static_lines
    status = 'fail' if failed else 'pass'
    print(json.dumps({'status': status, 'origin': 'host synthetic (ASan/UBSan) with the real retention and JKR heap code, and static checks',
                      'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
