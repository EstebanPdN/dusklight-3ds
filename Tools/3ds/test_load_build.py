#!/usr/bin/env python3
"""Host tests of loading, SD writes and build switches (docs/INVARIANTS.md I-LOAD-3, I-LOAD-10, I-LOAD-11,
I-BUILD-3, I-BUILD-7, I-BUILD-9, I-THR-18).

  I-BUILD-9/7  load_build_property_test.cpp: features::parse against a grammar model, the six
               improvements "all" leaves (leftByAll, hudchange included since P45) off; mutant headers
               whose "all" turns recordprobe or hudchange on (the latter is the header before P45) must
               fail;
               copies of perf_features.hpp with a name left out, duplicated or empty must not compile;
               native packets keep defaultMode off and only configureFromSd configures them.
  I-LOAD-11    load_build_durable_test.cpp with durable_file_ctru.cpp: AddressSanitizer and
               ThreadSanitizer builds, two mutants that must fail; with devkitARM, the undefined
               symbols of the real ARM object hold no GSP, GPU or graphics symbol.
  I-LOAD-3     load_build_lod_reader_test.cpp with model_lod.cpp: four seeds with the reader thread,
               one with lod-read-sync.txt; two mutants (levels freed at the stage change, the record
               read in the picture) must fail.
  gates        planted sites for check_feature_switch_sites.py (I-THR-18), check_sd_writer_sites.py
               (I-LOAD-10) and check_original_only_sites.py (I-BUILD-3) must be reported.

The gates themselves run on their own (CI): check_feature_switch_sites.py, check_sd_writer_sites.py,
check_original_only_sites.py, check_save_layout.py, check_diagnostics_off.py.

  python3 -I Tools/3ds/test_load_build.py
"""
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / 'Source/platforms/3ds/tests'
RUNTIME = ROOT / 'Source/platforms/3ds/runtime'
STUBS = TESTS / 'load_build_stubs'
BUILD = ROOT / 'Build/3ds-host-contracts/load-build'
CXX = os.environ.get('CXX') or shutil.which('clang++') or 'c++'
ASAN = [CXX, '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra']
TSAN = [CXX, '-std=c++20', '-O1', '-g', '-fsanitize=thread', '-Wall', '-Wextra']
LOD = ['-I', str(STUBS), '-include', str(STUBS / 'load_build_lod_prelude.h')]
DEVKITPRO = Path(os.environ.get('DEVKITPRO', Path.home() / 'devkitpro'))
output, failures = [], []


def build(command, exe):
    result = subprocess.run([*command, '-o', str(exe)], cwd=ROOT, capture_output=True, text=True)
    if result.returncode:
        raise SystemExit(f'build of {exe.name} failed:\n{result.stderr[-4000:]}')
    return exe


def run(exe, *args, expect_pass=True, label=None):
    result = subprocess.run([str(exe), *args], cwd=ROOT, capture_output=True, text=True)
    lines = [l for l in result.stdout.splitlines() if l.strip()]
    summary = lines[-1] if lines else ''
    if expect_pass:
        for line in lines:
            if line.startswith('COUNTEREXAMPLE'):
                output.append(line)
        if result.returncode:
            failures.append(f'{label or exe.name} {" ".join(args)}: exit {result.returncode}\n{result.stderr[-2000:]}')
        output.append(f'{label}: {summary}' if label else summary)
    else:
        caught = result.returncode != 0
        output.append(f'mutant {label}: {"caught" if caught else "NOT CAUGHT"}')
        if not caught:
            failures.append(f'mutant {label} was not caught: {summary}')
    return result


def mutant(source, old, new, directory):
    """A copy of `source` with one change, as directory/runtime/<name> (relative includes kept)."""
    text = source.read_text()
    if old not in text:
        raise SystemExit(f'mutant {directory.name}: the text to change is gone from {source.name}; update the runner')
    target = directory / 'runtime' / source.name
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_text(text.replace(old, new, 1))
    return target


def features(work):
    exe = build([*ASAN, '-Werror', str(TESTS / 'load_build_property_test.cpp')], BUILD / 'load-build-property-test')
    run(exe)
    # Headers whose "all" turns one of leftByAll on must be caught: recordprobe, and hudchange moved to
    # allTurnsOn, which is the behaviour before P45 (the negative control of that fix).
    for label, old, new in (
            ('"all" turns recordprobe on', 'Id::targetState,Id::recordProbe,', 'Id::targetState,'),
            ('"all" turns hudchange on (before P45)', 'Id::recordProbe,\n                                Id::hudChange};',
             'Id::recordProbe};'),
    ):
        header = mutant(RUNTIME / 'perf_features.hpp', old, new, work / re.sub(r'\W+', '-', label))
        if 'recordprobe' in label:
            text = header.read_text().replace('allTurnsOn[]{Id::worldCull}', 'allTurnsOn[]{Id::worldCull,Id::recordProbe}')
        else:
            text = header.read_text().replace('allTurnsOn[]{Id::worldCull}', 'allTurnsOn[]{Id::worldCull,Id::hudChange}')
        header.write_text(text)
        test = header.parent.parent / 'tests' / 'load_build_property_test.cpp'
        test.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy(TESTS / 'load_build_property_test.cpp', test)
        run(build([*ASAN, str(test)], BUILD / ('mutant-' + re.sub(r'\W+', '-', label).strip('-'))),
            expect_pass=False, label=label)
    # A switch that ships off but is in neither list must not compile (static_assert of leftByAll).
    header = mutant(RUNTIME / 'perf_features.hpp', 'Id::recordProbe,\n                                Id::hudChange};',
                    'Id::recordProbe};', work / 'unlisted-off-switch')
    unit = header.parent / 'unit.cpp'
    unit.write_text('#include "perf_features.hpp"\nint main() { return 0; }\n')
    result = subprocess.run([CXX, '-std=c++20', '-fsyntax-only', str(unit)], capture_output=True, text=True)
    refused = result.returncode != 0 and 'must be in leftByAll or allTurnsOn' in result.stderr
    output.append(f'leftByAll an unlisted switch that ships off: {"refused by the static_assert" if refused else "NOT REFUSED"}')
    if not refused:
        failures.append(f'leftByAll static_assert did not refuse an unlisted switch that ships off: {result.stderr[-1500:]}')
    # I-BUILD-7: the names must be complete at compile time.
    # The last two names of the list, whatever they are now (the list grows with each batch).
    header_text = (RUNTIME / 'perf_features.hpp').read_text()
    listed = re.search(r'inline constexpr const char\* names\[[^\]]*\]\{(.*?)\};', header_text, re.S)
    if not listed:
        raise SystemExit('perf_features.hpp: the names list is gone; update the runner')
    last_two = re.findall(r'"[^"]*"', listed.group(1))[-2:]
    names = f'{last_two[0]},{last_two[1]}}};'
    for label, new in (('a name left out', f'{last_two[0]}}};'),
                       ('a name duplicated', f'{last_two[0]},{last_two[0]}}};'),
                       ('an empty name', f'{last_two[0]},""}};'),
                       ('control: unchanged', names)):
        header = mutant(RUNTIME / 'perf_features.hpp', names, new, work / re.sub(r'\W+', '-', label))
        unit = header.parent / 'unit.cpp'
        unit.write_text('#include "perf_features.hpp"\nint main() { return 0; }\n')
        result = subprocess.run([CXX, '-std=c++20', '-fsyntax-only', str(unit)], capture_output=True, text=True)
        refused = result.returncode != 0 and 'every feature Id needs its own name' in result.stderr
        good = (not result.returncode) if label.startswith('control') else refused
        output.append(f'names {label}: {"compiles" if not result.returncode else "refused by namesComplete" if refused else "refused otherwise"}')
        if not good:
            failures.append(f'names {label}: {result.stderr[-1500:]}')
    # Native packets ship off: the default and the only configuration path.
    packets = (RUNTIME / 'native_packets.cpp').read_text()
    checks = {
        'defaultMode is off': re.search(r'constexpr Mode defaultMode=Mode::off;', packets),
        'the game state starts at defaultMode': re.search(r'Mode mode=defaultMode;', packets),
        'configureFromSd starts at defaultMode': re.search(r'void configureFromSd\(\)\{.{0,300}?Mode chosen=defaultMode;', packets, re.S),
    }
    callers = []
    for path in sorted((ROOT / 'Source').rglob('*')):
        if path.suffix in ('.cpp', '.hpp', '.h') and path.is_file() and '/tests/' not in path.as_posix():
            for number, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
                if re.search(r'\bpackets::configure\s*\(', line):
                    callers.append(f'{path.relative_to(ROOT)}:{number}')
    inner = [m.start() for m in re.finditer(r'(?<![\w:])configure\(', packets)]
    for name, ok in checks.items():
        if not ok:
            failures.append(f'COUNTEREXAMPLE native packets: {name} no longer holds')
    if callers or len(inner) != 2:  # the definition and the call in configureFromSd
        failures.append(f'COUNTEREXAMPLE native packets configured elsewhere: {callers} {len(inner)} uses in the file')
    output.append(f'native packets: {"pass" if all(checks.values()) and not callers and len(inner) == 2 else "FAIL"}: '
                  f'defaultMode off, configured only by configureFromSd (native-packets.txt)')


def durable(work):
    sources = [str(TESTS / 'load_build_durable_test.cpp')]
    exe = build([*ASAN, '-Werror', '-I', str(STUBS), *sources, str(RUNTIME / 'durable_file_ctru.cpp')],
                BUILD / 'load-build-durable-test')
    run(exe)
    tsan = build([*TSAN, '-Werror', '-I', str(STUBS), *sources, str(RUNTIME / 'durable_file_ctru.cpp')],
                 BUILD / 'load-build-durable-tsan')
    run(tsan, '10', label='durable (ThreadSanitizer)')
    original = RUNTIME / 'durable_file_ctru.cpp'
    for label, old, new in (
            ('slot write without FS_WRITE_FLUSH', 'record,slot.bytes,FS_WRITE_FLUSH)', 'record,slot.bytes,0)'),
            ('append leaves its handle open', 'writeAll(handle,size,data,bytes);\n    FSFILE_Close(handle);',
             'writeAll(handle,size,data,bytes);\n    if(!okay)FSFILE_Close(handle);')):
        copy = mutant(original, old, new, work / re.sub(r'\W+', '-', label))
        exe = build([*ASAN, '-I', str(STUBS), '-I', str(RUNTIME), *sources, str(copy)], BUILD / ('mutant-' + re.sub(r'\W+', '-', label)))
        run(exe, '3', expect_pass=False, label=label)
    # The real ARM object: what it leaves for the linker to find.
    compiler = DEVKITPRO / 'devkitARM/bin/arm-none-eabi-g++'
    nm = DEVKITPRO / 'devkitARM/bin/arm-none-eabi-nm'
    if not compiler.exists():
        output.append('durable ARM object: skipped (no devkitARM)')
        return
    obj = BUILD / 'durable_file_ctru.o'
    result = subprocess.run([str(compiler), '-std=gnu++20', '-O2', '-march=armv6k', '-mtune=mpcore', '-mfloat-abi=hard', '-mfpu=vfp',
                             '-mtp=soft', '-fno-short-enums', '-D__3DS__', f'-I{DEVKITPRO}/libctru/include', '-c', str(original),
                             '-o', str(obj)], capture_output=True, text=True)
    if result.returncode:
        failures.append('durable ARM object does not compile:\n' + result.stderr[-2000:])
        return
    listing = subprocess.run([str(nm), '-u', '-C', str(obj)], capture_output=True, text=True, check=True).stdout
    undefined = [re.sub(r'^\s*U\s+', '', line).strip() for line in listing.splitlines() if line.strip()]
    graphics = [s for s in undefined if re.search(r'(?i)gsp|gpu|gfx|c3d|citro|\bGX|gx_', s)]
    services = sorted({s.split('(')[0] for s in undefined if re.match(r'(FS|fs|svc|srv)', s)})
    if graphics:
        failures.append(f'COUNTEREXAMPLE durable_file_ctru.o needs graphics symbols: {graphics}')
    output.append(f'durable ARM object: {"FAIL" if graphics else "pass"}: {len(undefined)} undefined symbols, '
                  f'no GSP/GPU/graphics symbol; services: {", ".join(services)}')


def lod(work):
    sources = [str(TESTS / 'load_build_lod_reader_test.cpp')]
    exe = build([*ASAN, '-Werror', *LOD, *sources, str(RUNTIME / 'model_lod.cpp'), str(RUNTIME / 'model_lod_store.cpp')],
                BUILD / 'load-build-lod-reader-test')
    for seed in ('1', '2', '3', '4'):
        run(exe, 'async', seed)
    run(exe, 'sync', '1')
    original = RUNTIME / 'model_lod.cpp'
    for label, old, new in (
            ('levels freed at the stage change', '    retired = current;\n    current = nullptr;',
             '    retired = current;\n    freeList(retired);\n    current = nullptr;'),
            ('record read in the picture', '    if (reader::on) {\n        const std::uint64_t start',
             '    if (false && reader::on) {\n        const std::uint64_t start')):
        copy = mutant(original, old, new, work / re.sub(r'\W+', '-', label))
        exe = build([*ASAN, *LOD, '-I', str(RUNTIME), *sources, str(copy), str(RUNTIME / 'model_lod_store.cpp')],
                    BUILD / ('mutant-' + re.sub(r'\W+', '-', label)))
        run(exe, 'async', '1', expect_pass=False, label=label)


def load_tool(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / 'Tools/3ds' / f'{name}.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def gates(work):
    # I-THR-18: planted writes and a planted static cache are recognised; reads are not writes.
    switch = load_tool('check_feature_switch_sites')
    planted = {'features::chosen[3]=true;': True, 'auto& keep=features::without;': True,
               'features::setStage(name,false);': True, 'features::manualReferenceTaker=nullptr;': True,
               '++features::staged;': True, 'features::chosen.fill(false);': True,
               'if(features::on(Id::modelLod))draw();': False, 'const bool x=features::chosen[2]==true;': False}
    wrong = [line for line, write in planted.items() if any(p.search(line) for p in switch.WRITES) != write]
    static = switch.STATIC_READ.search('static const bool once=features::on(features::Id::fade);')
    output.append(f'gate self-test check_feature_switch_sites: {"pass" if not wrong and static else "FAIL"}: '
                  f'{len(planted)} planted lines, a planted static cache')
    if wrong or not static:
        failures.append(f'check_feature_switch_sites misjudges {wrong} static={bool(static)}')
    # I-LOAD-10: a planted game-thread flush is unjudged, then judged `play`: both fail; a writer one passes.
    sd = load_tool('check_sd_writer_sites')
    tree = work / 'sd-tree' / 'Source/platforms/3ds'
    tree.mkdir(parents=True, exist_ok=True)
    (tree / 'planted.cpp').write_text('void flushNativeLog(){\n}\nvoid picture(){\n    drawSomething();flushNativeLog();\n}\n'
                                      'void writer(void*){\n    gpuCanaryWriteSessionRecord();\n}\n')
    found = sd.sites(tree, work / 'sd-tree')
    judged_file = work / 'sd-judged.tsv'
    rel = 'Source/platforms/3ds/planted.cpp'
    judged_file.write_text(f'{rel}\tgpuCanaryWriteSessionRecord\twriter\tplanted\n')
    unjudged, _ = sd.check(found, sd.load_judged(judged_file))
    judged_file.write_text(f'{rel}\tgpuCanaryWriteSessionRecord\twriter\tplanted\n{rel}\tdrawSomething\tplay\tplanted\n')
    play, _ = sd.check(found, sd.load_judged(judged_file))
    judged_file.write_text(f'{rel}\tgpuCanaryWriteSessionRecord\twriter\tplanted\n{rel}\tdrawSomething\tfatal\tplanted\n')
    clean, _ = sd.check(found, sd.load_judged(judged_file))
    ok = len(found) == 2 and any('unjudged' in f for f in unjudged) and any('play write' in f for f in play) and not clean
    output.append(f'gate self-test check_sd_writer_sites: {"pass" if ok else "FAIL"}: definition skipped, '
                  'unjudged and `play` sites reported')
    if not ok:
        failures.append(f'check_sd_writer_sites self-test: {found} {unjudged} {play} {clean}')
    # I-BUILD-3: the verdict of planted conditional groups.
    original = load_tool('check_original_only_sites')
    cases = {
        'dropped.cpp': ('#if !TARGET_PC\nA();\n#endif\n', 'dropped'),
        'replaced.cpp': ('#if !TARGET_PC\nA();\n#else\nB();\n#endif\n', 'replaced'),
        'desktop_only.cpp': ('#if !TARGET_PC\nA();\n#elif !defined(DUSK_TARGET_3DS)\nB();\n#endif\n', 'dropped'),
        'desktop_nested.cpp': ('#if !TARGET_PC\nA();\n#else\n#ifndef DUSK_TARGET_3DS\nB();\n#endif\n#endif\n', 'dropped'),
        'runs.cpp': ('#if !TARGET_PC || defined(DUSK_TARGET_3DS)\nA();\n#endif\n', 'runs'),
        'macro.cpp': ('IF_NOT_DUSK(A());\n', 'dropped'),
        'else_macro.cpp': ('x = DUSK_IF_ELSE(1, 2);\n', 'replaced'),
    }
    paths = []
    for name, (text, _) in cases.items():
        path = work / 'original-only' / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)
        paths.append((path, name))
    verdicts = {s['file']: s['verdict'] for s in original.classify(CXX, paths)}
    wrong = {name: verdicts.get(name) for name, (_, want) in cases.items() if verdicts.get(name) != want}
    output.append(f'gate self-test check_original_only_sites: {"pass" if not wrong else "FAIL"}: {len(cases)} planted groups')
    if wrong:
        failures.append(f'check_original_only_sites misjudges {wrong}')


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix='load-build-', dir=BUILD) as work:
        work = Path(work)
        features(work)
        durable(work)
        lod(work)
        gates(work)
    print(json.dumps({'status': 'FAIL' if failures else 'pass', 'origin': 'host synthetic', 'output': output,
                      'failures': failures}, indent=2))
    print(f'load/build: {"FAIL" if failures else "pass"}: {len(output)} results, {len(failures)} failures')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
