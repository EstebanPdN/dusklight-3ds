#!/usr/bin/env python3
"""Geometry and command storage outlives every GPU job that reads it
(protocol item P52, I-MEM-4, the half test_texture_cache_lifetime.py does not
cover).

1. tests/gx_cache_rule_property_test.cpp --late-gpu with the real
   gx_geometry_pica.cpp and runtime/gpu_command_arena.hpp (ASan/UBSan): the
   P16 operation streams (draws of every kind, passes whose callbacks make
   room and submit, HUD tape and retained-screen recordings and replays,
   casters, static meshes, resident index lists, arena reclaims, refused
   flushes) against a GPU that reads a list only at a completion that returns
   complete or at a frame begin, with completions that time out. Each draw
   must find its storage allocated, unchanged in RAM and in the CPU's view,
   and each list its command words unchanged; no linear block may be freed
   while a queued or open draw reads it; destroyGxGeometry runs after the
   final completion. Includes the clip-guard reclaim case (P52
   counterexample, fixed in clipForHardware).
2. Negative controls, each must fail: a lying completion, a frame begin
   without completion, destroyGxGeometry before the final completion; planted
   mutants of gx_geometry_pica.cpp (reclaim without completion, completion
   result ignored, list flush not counted, reclaim watermark kept, the clip
   guard before P52) and of the command arena rule (restart without
   completion, completion result ignored), built from copies.
3. Static checks (comments and literals removed), each with planted
   negative controls:
   arena     every in-frame restart of the command arena (GPUCMD_SetBuffer in
             gpu_sync_ctru.cpp) is the restart of a command_arena::ensureRoom
             whose completion is the reclaim completion; the only other
             GPUCMD_SetBuffer (gpu_canary_ctru.cpp runCanary) rewinds the
             open list, never a split one; platformBeginGpuFrame waits for
             the queue (idleAndLock) before C3D_FrameBegin;
   frames    every beginGxGeometryFrame follows a fatal-checked
             platformBeginGpuFrame in its function, with no frame end
             between; the frame arena starts again only in
             beginGxGeometryFrame and in the reclaim of reserveGxGeometry;
   shutdown  destroyGxGeometry is called only by destroyGxPica, and every
             destroyGxPica outside initializeGxPica follows C3D_Fini.

Needs the libctru headers ($DEVKITPRO, ~/devkitpro or /opt/devkitpro), not
the devkitARM compiler.

    python3 -I Tools/3ds/test_gx_geometry_lifetime.py [--sequences N]
"""
import argparse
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
SUMMARY = 'geometry-lifetime:'
GEOMETRY = NATIVE / 'gx_geometry_pica.cpp'
ARENA = NATIVE / 'runtime/gpu_command_arena.hpp'
# (file, anchor, planted text, what it removes): each must make the test fail.
MUTANTS = (
    (GEOMETRY, 'arena.used()&&platformCompleteGpu(500000000)==GpuCompletion::complete&&', 'arena.used()&&',
     'the completion before the frame-arena reclaim'),
    (GEOMETRY, 'arena.used()&&platformCompleteGpu(500000000)==GpuCompletion::complete&&',
     'arena.used()&&(platformCompleteGpu(500000000),true)&&', 'the result check of the reclaim completion'),
    (GEOMETRY, '    if(flushGxGeometry()||flushGxGeometry())return true;', '    flushGxGeometry();return true;',
     'the count of lists sent with unflushed geometry (flushGxGeometryForList)'),
    (GEOMETRY, '        flushedBytes=0;++arenaGeneration;', '        ++arenaGeneration;', 'the flush watermark reset at a reclaim'),
    (GEOMETRY, '     if(outBegin<sourceEnd&&sourceBegin<outEnd){clipSource.assign(batch.vertices.begin(),batch.vertices.end());source=clipSource;}}',
     '     (void)outEnd;(void)sourceEnd;}', 'the clip guard copying its source aside after a reclaim (before P52)'),
    (ARENA, '    if(!complete())return false;\n', '    (void)complete;\n', 'the completion before a command-arena restart'),
    (ARENA, '    if(!complete())return false;\n', '    complete();\n', 'the result check of the command-arena completion'),
)


def devkitpro():
    for candidate in (os.environ.get('DEVKITPRO'), Path.home() / 'devkitpro', '/opt/devkitpro'):
        if candidate and (Path(candidate) / 'libctru/include/c3d/base.h').is_file():
            return Path(candidate)
    return None


def build(out, dkp, geometry, arena=None, sanitize=True):
    binary = out / 'gx-geometry-lifetime'
    flags = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(SOURCE / 'extern/aurora/include'),
             '-I' + str(dkp / 'libctru/include'), '-I' + str(NATIVE), '-Wall', '-Wextra', '-Werror']
    if arena:
        flags.append('-DCOMMAND_ARENA_HEADER="%s"' % arena)
    optimise = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if sanitize else ['-O1']
    subprocess.run(['clang++', *flags, *optimise, str(geometry), str(NATIVE / 'runtime/gx_gpu_geometry.cpp'),
                    str(NATIVE / 'tests/gx_cache_rule_property_test.cpp'), '-o', str(binary)],
                   check=True, capture_output=True, text=True, timeout=600)
    return binary


def run(binary, *arguments):
    result = subprocess.run([str(binary), *arguments], capture_output=True, text=True, timeout=900, env=ENV)
    return result.returncode, [line for line in (result.stdout + result.stderr).splitlines() if line.strip()]


def first_counterexample(lines):
    return next((line for line in lines if line.startswith('COUNTEREXAMPLE')), lines[-1] if lines else '')


# Static checks ------------------------------------------------------------

def enclosing_name(code, at):
    """Name of the innermost function body of `code` that holds `at`."""
    best = None
    for match in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', code[:at]):
        if match.group(1) in _runner.KEYWORDS:
            continue
        close = _runner.matching(code, match.end() - 1, '(', ')')
        rest = re.match(r'\s*(?:const\s*)?(?:noexcept\s*)?\{', code[close + 1:]) if close > 0 else None
        before = code[:match.start()].rstrip()
        if not rest or not before or before[-1] in '=,(!&|?+-]' or before.endswith('return') or (before[-1] == ':' and not before.endswith('::')):
            continue
        brace = close + 1 + rest.end() - 1
        end = _runner.matching(code, brace, '{', '}')
        if brace < at <= end and (best is None or end - brace < best[2] - best[1]):
            best = (match.group(1), brace, end)
    return best


def sources():
    files = {}
    for base in (SOURCE / 'platforms/3ds', SOURCE / 'src'):
        for path in sorted(base.rglob('*')):
            if path.suffix in ('.c', '.cc', '.cpp', '.h', '.hpp', '.inc') and path.is_file() and 'tests' not in path.relative_to(SOURCE).parts:
                text = path.read_text(errors='replace')
                if any(word in text for word in ('GPUCMD_SetBuffer', 'GeometryFrame', 'destroyGx', 'arena.begin')):
                    files[str(path.relative_to(ROOT))] = code_only(text)
    return files


SYNC = 'Source/platforms/3ds/runtime/gpu_sync_ctru.cpp'
CANARY = 'Source/platforms/3ds/runtime/gpu_canary_ctru.cpp'
GEOMETRY_LABEL = 'Source/platforms/3ds/gx_geometry_pica.cpp'
MAIN = 'Source/platforms/3ds/main.cpp'
GAME = 'Source/platforms/3ds/runtime/game_startup.cpp'
RECLAIM = 'platformCompleteGpuFor(GpuCompleteReason::reclaim,500000000)==GpuCompletion::complete'


def arena_findings(files):
    found = []
    for label, code in files.items():
        for match in re.finditer(r'\bGPUCMD_SetBuffer\s*\(', code):
            line = code.count('\n', 0, match.start()) + 1
            if label == CANARY and (enclosing_name(code, match.start()) or ('',))[0] == 'runCanary':
                continue  # rewinds the open list to `before`; nothing split off is written
            if label != SYNC:
                found.append(f'{label}:{line}: GPUCMD_SetBuffer outside the command arena rule')
                continue
            call = code.rfind('command_arena::ensureRoom(', 0, match.start())
            close = _runner.matching(code, code.index('(', call), '(', ')') if call >= 0 else -1
            if call < 0 or close < match.start() or RECLAIM not in code[call:match.start()]:
                found.append(f'{label}:{line}: a command-arena restart that is not the restart of ensureRoom after the reclaim completion')
    body = function_bodies(files.get(SYNC, '')).get('platformBeginGpuFrame', '')
    wait, begin = body.find('idleAndLock('), body.find('C3D_FrameBegin(')
    if wait < 0 or begin < 0 or wait > begin or not re.search(r'if\(result!=GpuCompletion::complete\)\{', body[wait:begin]):
        found.append('platformBeginGpuFrame: C3D_FrameBegin is not behind a queue wait that must complete')
    return found


def frame_findings(files):
    found = []
    for label, code in files.items():
        for match in re.finditer(r'\bbeginGxGeometryFrame\s*\(', code):
            where = enclosing_name(code, match.start())
            if not where or where[0] == 'beginGxGeometryFrame':
                continue
            body = code[where[1]:match.start()]
            begins = list(re.finditer(r'if\s*\(\s*!platformBeginGpuFrame\s*\([^;]*\)\s*\)\s*fatal\s*\(', body))
            line = code.count('\n', 0, match.start()) + 1
            if not begins:
                found.append(f'{label}:{line}: beginGxGeometryFrame without a fatal-checked platformBeginGpuFrame before it')
            elif re.search(r'\b(?:platformEndGpuFrame\w*|endGxGeometryFrame)\s*\(', body[begins[-1].end():]):
                found.append(f'{label}:{line}: a frame end between platformBeginGpuFrame and beginGxGeometryFrame')
    geometry = files.get(GEOMETRY_LABEL, '')
    for match in re.finditer(r'\barena\.begin\s*\(', geometry):
        where = enclosing_name(geometry, match.start())
        name = where[0] if where else '(namespace scope)'
        if name == 'reserveGxGeometry':
            if not re.search(r'platformCompleteGpu\(500000000\)==GpuCompletion::complete&&\s*arena\.end\(\)&&$',
                             geometry[:match.start()].rstrip()[-200:]):
                found.append('reserveGxGeometry: the frame arena starts again without a completion that returned complete')
        elif name != 'beginGxGeometryFrame':
            found.append(f'{GEOMETRY_LABEL}: the frame arena starts again in {name}')
    return found


def shutdown_findings(files):
    found = []
    for label, code in files.items():
        for match in re.finditer(r'\bdestroyGxGeometry\s*\(', code):
            where = enclosing_name(code, match.start())
            if where and where[0] not in ('destroyGxPica', 'destroyGxGeometry'):
                found.append(f'{label}: destroyGxGeometry called by {where[0]}')
        for match in re.finditer(r'\bdestroyGxPica\s*\(', code):
            where = enclosing_name(code, match.start())
            if not where or where[0] in ('initializeGxPica', 'destroyGxPica'):
                continue
            before = code[where[1]:match.start()]
            events = list(re.finditer(r'\b(C3D_Fini|C3D_FrameBegin|platformBeginGpuFrame|platformSubmitGpu\w*|C3D_Draw\w*|GPUCMD_\w+)\s*\(', before))
            if not events or events[-1].group(1) != 'C3D_Fini':
                found.append(f'{label}:{code.count(chr(10), 0, match.start()) + 1}: destroyGxPica in {where[0]} not after C3D_Fini')
    if not re.search(r'\bdestroyGxGeometry\s*\(', function_bodies(files.get('Source/platforms/3ds/gx_pica.cpp', '')).get('destroyGxPica', '')):
        found.append('destroyGxPica does not destroy the geometry pools')
    return found


CHECKS = {'arena': arena_findings, 'frames': frame_findings, 'shutdown': shutdown_findings}


def static_checks():
    files = sources()
    output, failed = [], False
    for kind, check in CHECKS.items():
        for finding in check(files):
            output.append(f'COUNTEREXAMPLE {kind}: {finding}')
            failed = True

    def replaced(label, old, new):
        return {label: files[label].replace(old, new, 1)}

    def planted(label, text):
        return {label: files[label] + text}

    old_prepare = ('return command_arena::ensureRoom(size,offset,8192,[]{\n        ++telemetry.reclaims;++spanSerial;\n'
                   '        return ' + RECLAIM + ';\n    },[]{')
    controls = (
        ('arena', 'a restart of the command arena with no completion',
         replaced(SYNC, old_prepare, 'if(size-offset>=8192)return true;([]{\n        return true;\n    })();([]{'), True),
        ('arena', 'a planted command-arena restart elsewhere',
         planted(CANARY, '\nnamespace dusk::native{void planted(u32* b,u32 n){GPUCMD_SetBuffer(b,n,0);}}\n'), True),
        ('arena', 'the frame begin without its queue wait',
         replaced(SYNC, 'const auto result=idleAndLock(input,waitStart,queueTicks(queueTimeout),!(flags&C3D_FRAME_NONBLOCK));',
                  'const auto result=GpuCompletion::complete;'), True),
        ('frames', 'beginGxGeometryFrame before platformBeginGpuFrame',
         planted(GAME, '\nnamespace dusk::native{void planted(){if(!beginGxGeometryFrame())fatal("");'
                       'if(!platformBeginGpuFrame(0))fatal("");}}\n'), True),
        ('frames', 'a planted frame-arena restart',
         planted(GEOMETRY_LABEL, '\nnamespace dusk::native{void planted(){arena.end();arena.begin();}}\n'), True),
        ('frames', 'the reclaim without its completion',
         replaced(GEOMETRY_LABEL, 'arena.used()&&platformCompleteGpu(500000000)==GpuCompletion::complete&&', 'arena.used()&&'), True),
        ('shutdown', 'destroyGxGeometry called elsewhere',
         planted(GAME, '\nnamespace dusk::native{void planted(){destroyGxGeometry();}}\n'), True),
        ('shutdown', 'destroyGxPica before C3D_Fini',
         replaced(MAIN, 'C3D_Fini(); releaseFramebufferReadback();', 'releaseFramebufferReadback();'), True),
        ('frames', 'unchanged sources with a harmless planted function',
         planted(GAME, '\nnamespace dusk::native{void planted(){if(!platformBeginGpuFrame(0))fatal("");'
                       'if(!beginGxGeometryFrame())fatal("");}}\n'), False),
    )
    for kind, label, change, must_find in controls:
        changed = {**files, **change}
        applied = all(changed[k] != files[k] for k in change)
        caught = bool(CHECKS[kind](changed))
        ok = applied and caught == must_find
        failed |= not ok
        output.append(f'negative control {"pass" if ok else "FAIL"}: {kind}: {label} {"caught" if caught else "not flagged"}'
                      f'{"" if applied else " (NOT APPLIED)"}')
    return failed, output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--sequences', type=int, default=60)
    args = parser.parse_args()
    output, failed = [], False
    dkp = devkitpro()
    if not dkp:
        print(json.dumps({'status': 'fail', 'origin': 'not run', 'output': ['the libctru headers were not found (DEVKITPRO)']}, indent=2))
        return 1
    with tempfile.TemporaryDirectory(prefix='gx-geometry-lifetime-') as folder:
        out = Path(folder)
        try:
            binary = build(out, dkp, GEOMETRY)
        except subprocess.CalledProcessError as error:
            print(json.dumps({'status': 'fail', 'origin': 'build', 'output': (error.stdout + error.stderr).splitlines()[-30:]}, indent=2))
            return 1
        code, lines = run(binary, str(args.sequences), '--late-gpu')
        summary = [line for line in lines if line.startswith(('COUNTEREXAMPLE', 'KNOWN', SUMMARY, 'cache rule:'))]
        output += summary[:8] + ([summary[-1]] if len(summary) > 8 else [])
        failed |= code != 0 or not any(line.startswith(SUMMARY) for line in lines)
        for flag in ('--lying-completion', '--frame-without-completion', '--destroy-before-completion'):
            code, lines = run(binary, '20', flag)
            caught = code != 0 and any(line.startswith('COUNTEREXAMPLE') for line in lines)
            failed |= not caught
            last = next((line for line in reversed(lines) if line.startswith(SUMMARY)), '')
            output.append(f'negative control {flag} {"caught" if caught else "NOT CAUGHT"}: {first_counterexample(lines)} | {last}')
        for number, (path, anchor, plant, what) in enumerate(MUTANTS, 1):
            original = path.read_text()
            if original.count(anchor) != 1:
                output.append(f'mutant {number} FAIL: anchor found {original.count(anchor)} times ({what})')
                failed = True
                continue
            base = out / f'mutant-{number}'
            base.mkdir()
            copy = base / path.name
            copy.write_text(original.replace(anchor, plant))
            try:
                if path == ARENA:
                    mutant = build(base, dkp, GEOMETRY, arena=copy, sanitize=False)
                else:
                    mutant = build(base, dkp, copy, sanitize=False)
                code, lines = run(mutant, '30', '--late-gpu')
            except subprocess.CalledProcessError as error:
                code, lines = 0, ['build failed: ' + (error.stdout + error.stderr).strip().splitlines()[-1]]
            caught = code != 0 and any(line.startswith('COUNTEREXAMPLE') for line in lines)
            failed |= not caught
            output.append(f'mutant {number} (without {what}) {"caught" if caught else "NOT CAUGHT"}: {first_counterexample(lines)}')
    static_failed, static_lines = static_checks()
    failed |= static_failed
    output += static_lines
    status = 'fail' if failed else 'pass'
    print(json.dumps({'status': status,
                      'origin': 'host synthetic (ASan/UBSan) with the real geometry pools, the real command-arena rule and a fake late GPU, '
                                'and static checks; no console',
                      'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
