#!/usr/bin/env python3
"""Texture storage outlives every GPU job that reads it (protocol item P23,
I-MEM-4, the texture cache half).

1. tests/texture_cache_lifetime_property_test.cpp with the real
   gx_texture_pica.cpp (ASan/UBSan): random draws, rewrites, invalidations,
   frames, releases, memory pressure, moves to VRAM, captures and 2D replays
   against a fake GPU that finishes only at a completion or a frame begin, with
   completions that time out and linear allocations refused (fixed seeds).
   Also, exhaustively, the source checksum that decides whether a rewritten
   image is decoded again.
   A release after the caller's completion must never fail (P53: the
   service image is reserved at start-up, so a release that repoints a unit
   allocates nothing).
2. Negative controls: the same test against a lying GPU (a completion that
   does not finish the queue; a frame begin without completion), the
   start-up before P53 (--lazy-service-image: refused releases), and planted
   mutants of gx_texture_pica.cpp built from copies, must fail.
3. Static checks, each with planted negative controls (comments and string
   literals removed first):
   release   every production call of releaseGxTexture ("render owner,
             after completion") has, as the nearest GPU event before it in its
             function, a completion (platformCompleteGpu, a framebuffer
             read-back that completes, GXDestroyCopyTex, the end of
             runOriginalGame); a function without one passes the rule on to
             every caller of it;
   shutdown  runOriginalGame stops the GX front and worker before its final
             completion (fatal when not complete) and starts no GPU work after
             it; destroyGxTextures is called only by destroyGxPica, which runs
             after C3D_Fini at shutdown or inside initializeGxPica;
   service   game_startup.cpp reserves the service image right after
             configureGxTextureCache, fatal when refused (P53).
The geometry pools (gx_geometry_pica.*) and the command buffers are not here:
those files are the lead's (see the final report of P23).

Needs the libctru headers ($DEVKITPRO, ~/devkitpro or /opt/devkitpro), not the
devkitARM compiler.

    python3 -I Tools/3ds/test_texture_cache_lifetime.py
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
code_only, matching = _runner.code_only, _runner.matching


def devkitpro():
    for candidate in (os.environ.get('DEVKITPRO'), Path.home() / 'devkitpro', '/opt/devkitpro'):
        if candidate and (Path(candidate) / 'libctru/include/c3d/texture.h').is_file():
            return Path(candidate)
    return None


ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
SANITIZE = ['-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer']
SOURCES = ['runtime/texture_gx.cpp', 'runtime/copy_lifecycle_probe.cpp', 'runtime/fused_color.cpp', 'runtime/gx_copy_pixels.cpp']
SUMMARY = 'texture-cache-lifetime:'
# (anchor, planted text, what it removes): each must make the test fail.
MUTANTS = (
    ('    if(!evictionFence(free&&!count))return reject("GX texture eviction GPU completion failed");\n', '\n',
     'the eviction completion in makeRoom'),
    ('    return e.spare.data&&(e.spareFrame!=gx::textureFrameCounter||e.spareEpoch!=fenceEpoch);',
     '    return e.spare.data!=nullptr;', 'the idle test of a spare (frame and completion epoch)'),
    ('    if(platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;\n    ++fenceEpoch;',
     '    platformCompleteGpu(500000000);\n    ++fenceEpoch;', 'the result check of the cache completion'),
    ('    noteRetired(entry.texture.data);noteRetired(entry.spare.data);\n', '\n', 'the retired log of a retired image'),
    ('    if(!unbindStorage(entry.texture.data)||!unbindStorage(entry.spare.data))return false;\n', '\n',
     'repointing the units that hold a retired image'),
    ('        if(!completeGpu()||!releaseSpare(*entry))return nullptr;', '        if(!releaseSpare(*entry))return nullptr;',
     'the completion before a move to VRAM'),
    ('return (((sum<<13)|(sum>>19))^w)*odd;', 'return (sum^w)*odd;', 'the rotation of the source checksum (the old sum)'),
)


def build(out, dkp, cache_source, sanitize=True):
    flags = ['-std=c++20', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(SOURCE / 'extern/aurora/include'),
             '-I' + str(dkp / 'libctru/include'), '-I' + str(NATIVE), '-Wall', '-Wextra', '-Werror']
    binary = out / 'texture-cache-lifetime'
    sources = [str(NATIVE / 'tests/texture_cache_lifetime_property_test.cpp'), str(cache_source), *(str(NATIVE / s) for s in SOURCES)]
    subprocess.run(['clang++', *flags, *(SANITIZE if sanitize else ['-O1']), *sources, '-o', str(binary)],
                   check=True, capture_output=True, text=True, timeout=600)
    return binary


def run(binary, *arguments):
    result = subprocess.run([str(binary), *arguments], capture_output=True, text=True, timeout=600, env=ENV)
    lines = [line for line in (result.stdout + result.stderr).splitlines() if line.strip()]
    return result.returncode, lines


def summary(lines):
    kept = [line for line in lines if line.startswith(('COUNTEREXAMPLE', 'KNOWN', 'source-checksum:', SUMMARY))]
    return kept[:8] + ([kept[-1]] if len(kept) > 8 else [])


# Static checks ------------------------------------------------------------

DRAIN = r'platformCompleteGpu|platformReadFramebufferColor|platformReadFramebufferColorView|platformReadFramebufferDepthImage|GXDestroyCopyTex|runOriginalGame'
GPU_WORK = (r'platformBeginGpuFrame|platformEndGpuFrame\w*|platformSubmitGpu\w*|platformReserveGpuEntries|C3D_Frame(?:Begin|End|Sync)|'
            r'C3D_Draw\w*|GPUCMD_\w+|bindGxTexture|gpuCaptureCopy|GXCopyTex|GXCopyDisp|C3D_Fini')
EVENT = re.compile(r'\b(' + DRAIN + '|' + GPU_WORK + r')\s*\(')
DRAIN_NAME = re.compile(r'^(?:' + DRAIN + ')$')


def enclosing(code, at):
    """(name, brace, end) of the innermost function body of `code` holding
    position `at`; None at namespace scope (a declaration, a definition)."""
    best = None
    for match in re.finditer(r'\b([A-Za-z_]\w*)\s*\(', code[:at]):
        if match.group(1) in _runner.KEYWORDS:
            continue
        close = matching(code, match.end() - 1, '(', ')')
        rest = re.match(r'\s*(?:const\s*)?(?:noexcept\s*)?\{', code[close + 1:]) if close > 0 else None
        before = code[:match.start()].rstrip()
        if not rest or not before or before[-1] in '=,(!&|?+-]' or before.endswith('return') or (before[-1] == ':' and not before.endswith('::')):
            continue
        brace = close + 1 + rest.end() - 1
        end = matching(code, brace, '{', '}')
        if brace < at <= end and (best is None or end - brace < best[2] - best[1]):
            best = (match.group(1), brace, end)
    return best


def nearest_event(code, brace, at):
    """The last completion or GPU work named in code[brace:at], or None."""
    events = list(EVENT.finditer(code, brace, at))
    return events[-1].group(1) if events else None


def release_findings(files):
    """Findings and the chain of call sites the rule accepted."""
    found, accepted, seen = [], [], set()
    pending = [('releaseGxTexture', 'releaseGxTexture', 0)]
    while pending:
        name, path, depth = pending.pop(0)
        if name in seen:
            continue
        seen.add(name)
        callers = 0
        for label, code in files.items():
            if name not in code:
                continue
            for match in re.finditer(r'\b' + name + r'\s*\(', code):
                where = enclosing(code, match.start())
                if not where or where[0] == name:
                    continue
                callers += 1
                caller, brace, _ = where
                line = code.count('\n', 0, match.start()) + 1
                event = nearest_event(code, brace, match.start())
                if event and DRAIN_NAME.match(event):
                    accepted.append(f'{path} <- {caller} ({label}:{line}, after {event})')
                elif depth >= 4:
                    found.append(f'{label}:{line}: {path} <- {caller}: no completion within 4 callers')
                else:
                    reason = f'after {event}' if event else 'no completion before it in its function'
                    if event:
                        found.append(f'{label}:{line}: {path} <- {caller}: the nearest GPU event before it is {event}, not a completion')
                    else:
                        pending.append((caller, f'{path} <- {caller}', depth + 1))
                        accepted.append(f'{path} <- {caller} ({label}:{line}, {reason}: its callers are checked)')
        if depth and not callers:
            found.append(f'{path}: releases with no completion before it and has no caller the check can see')
    return found, accepted


def shutdown_findings(files):
    found = []
    game = files.get('Source/platforms/3ds/runtime/game_startup.cpp', '')
    bodies = _runner.function_bodies(game)
    body = bodies.get('runOriginalGame', '')
    final = list(re.finditer(r'if\s*\(\s*platformCompleteGpu\s*\([^()]*\)\s*!=\s*GpuCompletion::complete\s*\)\s*fatal\s*\(', body))
    if not final:
        found.append('runOriginalGame: no final completion that is fatal when not complete')
    else:
        last = final[-1]
        for stop in ('stopGxFront', 'stopGxWorker'):
            calls = [m.start() for m in re.finditer(r'\b' + stop + r'\s*\(', body)]
            if not calls or calls[-1] > last.start():
                found.append(f'runOriginalGame: {stop} does not come before the final completion')
        after = [m.group(1) for m in EVENT.finditer(body, last.end()) if not DRAIN_NAME.match(m.group(1))]
        if after:
            found.append(f'runOriginalGame: GPU work after the final completion: {", ".join(after)}')
    for label, code in files.items():
        for match in re.finditer(r'\bdestroyGxTextures\s*\(', code):
            where = enclosing(code, match.start())
            if where and where[0] != 'destroyGxPica':
                found.append(f'{label}: destroyGxTextures called by {where[0]}')
        for match in re.finditer(r'\bdestroyGxPica\s*\(', code):
            where = enclosing(code, match.start())
            if not where or where[0] == 'initializeGxPica':
                continue
            event = nearest_event(code, where[1], match.start())
            if event != 'C3D_Fini':
                found.append(f'{label}:{code.count(chr(10), 0, match.start()) + 1}: destroyGxPica in {where[0]} after {event or "nothing"}, not C3D_Fini')
    pica = _runner.function_bodies(files.get('Source/platforms/3ds/gx_pica.cpp', '')).get('destroyGxPica', '')
    if not re.search(r'\bdestroyGxTextures\s*\(', pica):
        found.append('destroyGxPica does not destroy the texture cache')
    return found


def service_findings(files):
    """P53: the service image is reserved at start-up, right after the cache
    configuration, and the game stops when the heap refuses it."""
    game = files.get('Source/platforms/3ds/runtime/game_startup.cpp', '')
    configure = re.search(r'if\(!configureGxTextureCache\([^;]*\)\)fatal\(gxTextureFailure\(\)\);', game)
    if not configure:
        return ['game_startup.cpp: no fatal configureGxTextureCache call']
    after = game[configure.end():]
    reserve = re.match(r'\s*if\(!reserveGxTextureServiceImage\(\)\)fatal\(gxTextureFailure\(\)\);', after)
    if not reserve:
        return ['game_startup.cpp: configureGxTextureCache is not followed by a fatal reserveGxTextureServiceImage']
    return []


def sources():
    files = {}
    for base in (SOURCE / 'platforms/3ds', SOURCE / 'src'):
        for path in sorted(base.rglob('*')):
            if path.suffix in ('.c', '.cc', '.cpp', '.h', '.hpp', '.inc') and path.is_file() and 'tests' not in path.relative_to(SOURCE).parts:
                text = path.read_text(errors='replace')
                if any(word in text for word in ('releaseGxTexture', 'releaseAreaMapBase', 'releaseAreaBase', 'releaseCopyImages',
                                                 'discard', 'destroyGx', 'runOriginalGame', 'releaseFontPages', 'collect')):
                    files[str(path.relative_to(ROOT))] = code_only(text)
    return files


def static_checks():
    files = sources()
    output, failed = [], False
    found, accepted = release_findings(files)
    shutdown = shutdown_findings(files)
    service = service_findings(files)
    failed |= bool(found or shutdown or service)
    output += ([f'COUNTEREXAMPLE release: {f}' for f in found] + [f'COUNTEREXAMPLE shutdown: {f}' for f in shutdown] +
               [f'COUNTEREXAMPLE service: {f}' for f in service])
    output.append(f'release rule: {len(accepted)} call sites accepted: ' + '; '.join(accepted))
    fonts = 'Source/platforms/3ds/runtime/font_pages.cpp'
    copies = 'Source/platforms/3ds/runtime/gx_copy_execution.cpp'
    main_cpp = 'Source/platforms/3ds/main.cpp'
    game = 'Source/platforms/3ds/runtime/game_startup.cpp'

    # Literals are emptied by code_only: the anchors name their neighbours.
    final_completion = 'if(platformCompleteGpu(500000000)!=GpuCompletion::complete)fatal("");\n    collectGxArchiveRetirements();'

    def replaced(label, old, new):
        return {label: files[label].replace(old, new, 1)}

    def planted(label, text):
        return {label: files[label] + text}

    controls = (
        ('release', 'the completion removed from releaseFontPages',
         replaced(fonts, 'if(!owner()||platformCompleteGpu(500000000)!=GpuCompletion::complete)return false;', 'if(!owner())return false;'), True),
        ('release', 'a release with no completion',
         planted(copies, '\nnamespace dusk::native{void planted(gx::TextureHandle h){releaseGxTexture(h);}}\n'), True),
        ('release', 'a release after GPU work',
         planted(copies, '\nnamespace dusk::native{void planted(gx::TextureHandle h){platformCompleteGpu(1);platformSubmitGpu();releaseGxTexture(h);}}\n'), True),
        ('release', 'a wrapper whose caller follows GPU work',
         planted(copies, '\nnamespace dusk::native{bool plantedWrap(gx::TextureHandle h){return releaseGxTexture(h);}'
                         'void plantedCaller(gx::TextureHandle h){platformBeginGpuFrame(0);plantedWrap(h);}}\n'), True),
        ('release', 'a completion only in a comment',
         planted(copies, code_only('\nnamespace dusk::native{void planted(gx::TextureHandle h){\n// platformCompleteGpu(1);\nreleaseGxTexture(h);}}\n')), True),
        ('shutdown', 'the final completion removed from runOriginalGame',
         replaced(game, final_completion, '\n    collectGxArchiveRetirements();'), True),
        ('shutdown', 'the worker stopped after the final completion',
         {game: files[game].replace('reportGxWorker(true);stopGxWorker();', 'reportGxWorker(true);', 1).replace(
             final_completion, final_completion.replace('collectGxArchiveRetirements();', 'stopGxWorker();collectGxArchiveRetirements();'), 1)}, True),
        ('shutdown', 'destroyGxPica before C3D_Fini',
         replaced(main_cpp, 'C3D_Fini(); releaseFramebufferReadback();', 'releaseFramebufferReadback();'), True),
        ('release', 'the diagnostic shutdown without its completion',
         replaced(main_cpp, 'if(platformCompleteGpu(500000000)!=GpuCompletion::complete)fatal("");\n    releaseCopyImages();', '\n    releaseCopyImages();'), True),
        ('service', 'the start-up before P53 (no service image reservation)',
         replaced(game, 'if(!reserveGxTextureServiceImage())fatal(gxTextureFailure());', ''), True),
        ('service', 'the reservation result ignored',
         replaced(game, 'if(!reserveGxTextureServiceImage())fatal(gxTextureFailure());', 'reserveGxTextureServiceImage();'), True),
        ('release', 'unchanged sources with a harmless planted function',
         planted(copies, '\nnamespace dusk::native{void planted(gx::TextureHandle h){if(platformCompleteGpu(1)!=GpuCompletion::complete)return;releaseGxTexture(h);}}\n'), False),
    )
    for kind, label, change, must_find in controls:
        changed = {**files, **change}
        applied = all(changed[k] != files[k] for k in change)
        if kind == 'release':
            caught = bool(release_findings(changed)[0])
        elif kind == 'service':
            caught = bool(service_findings(changed))
        else:
            caught = bool(shutdown_findings(changed))
        ok = applied and caught == must_find
        failed |= not ok
        output.append(f'negative control {"pass" if ok else "FAIL"}: {kind}: {label} {"caught" if caught else "not flagged"}'
                      f'{"" if applied else " (NOT APPLIED)"}')
    return failed, output


def main():
    output, failed = [], False
    dkp = devkitpro()
    if not dkp:
        print(json.dumps({'status': 'fail', 'origin': 'not run', 'output': ['the libctru headers were not found (DEVKITPRO)']}, indent=2))
        return 1
    with tempfile.TemporaryDirectory() as folder:
        out = Path(folder)
        try:
            binary = build(out, dkp, NATIVE / 'gx_texture_pica.cpp')
        except subprocess.CalledProcessError as error:
            print(json.dumps({'status': 'fail', 'origin': 'build', 'output': (error.stdout + error.stderr).splitlines()[-30:]}, indent=2))
            return 1
        code, lines = run(binary)
        output += summary(lines)
        failed |= code != 0
        for flag in ('--lying-completion', '--frame-without-completion', '--lazy-service-image'):
            code, lines = run(binary, flag, '--seeds=300')
            caught = code != 0 and any(line.startswith('COUNTEREXAMPLE') for line in lines)
            failed |= not caught
            output.append(f'negative control {flag} {"caught" if caught else "NOT CAUGHT"}: {lines[-1] if lines else ""}')
        original = (NATIVE / 'gx_texture_pica.cpp').read_text()
        for number, (anchor, plant, what) in enumerate(MUTANTS, 1):
            if original.count(anchor) != 1:
                output.append(f'mutant {number} FAIL: anchor found {original.count(anchor)} times ({what})')
                failed = True
                continue
            # The copy keeps its relative include of ../../include/ working.
            base = out / f'mutant-{number}'
            (base / 'platforms/3ds').mkdir(parents=True)
            (base / 'include').symlink_to(SOURCE / 'include')
            copy = base / 'platforms/3ds/gx_texture_pica.cpp'
            copy.write_text(original.replace(anchor, plant))
            try:
                code, lines = run(build(base, dkp, copy, sanitize=False), '--seeds=400')
            except subprocess.CalledProcessError as error:
                code, lines = 0, ['build failed: ' + (error.stdout + error.stderr).strip().splitlines()[-1]]
            caught = code != 0 and any(line.startswith('COUNTEREXAMPLE') for line in lines)
            failed |= not caught
            first = next((line for line in lines if line.startswith('COUNTEREXAMPLE')), lines[-1] if lines else '')
            output.append(f'mutant {number} (without {what}) {"caught" if caught else "NOT CAUGHT"}: {first}')
    static_failed, static_lines = static_checks()
    failed |= static_failed
    output += static_lines
    status = 'fail' if failed else 'pass'
    print(json.dumps({'status': status,
                      'origin': 'host synthetic (ASan/UBSan) with the real texture cache and a fake late GPU, and static checks; no console',
                      'output': output}, indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
