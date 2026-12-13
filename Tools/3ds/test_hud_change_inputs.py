#!/usr/bin/env python3
"""hudchange's key holds every input of the HUD pass (I-HUD-17; paint analysis C5, protocol J29).

Console counterexample (b1203f-verify, New 3DS, features.txt hudchange=1, hud-change.txt verify):
case 90 R_SP01 checks=547 mismatches=188 late=77, case 82 185/176/80, case 112 382/226/80:
recordings made under an equal key sent other words than the key's recording, and refused
recordings left their checks late.

hud_change_inputs_property_test.cpp: the real hudchange::Core, gxModeSum, surroundingsSum and
resolveCheck (runtime/hud_change.hpp) and the real gx::screenBankKey (runtime/gx_commands.cpp)
over random HUD worlds whose pass also reads the inputs the key before C5 missed (GX bank words
no pane sets, texture registrations, the HUD tape's blend constant, the P19 normal rows, the 2D
list past 16 entries, message tuning and kind, the frame clock, the retained screens' own tape
history) and refused or dropped tapes. Fixed key: 0 stale pictures, 0 verify mismatches, 0 late
checks, with keyed replays (also where only the 3D scene moves). Negative controls: the key before
C5 must give mismatches, late checks and stale pictures; the fixed key without any one input must
fail.

Source gates: the console code uses the tested rule (hud_tape_ctru.cpp ambientSum, startRecording,
checkPending, the not-kept notes, the held condition, plainScreens; screen_tape_ctru.cpp
duskScreenTapeBegin; m_Do_graphic.cpp nativeHudChangeBegin). Each gate has a planted mutant.

    python3 -I Tools/3ds/test_hud_change_inputs.py [SEEDS]
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
AURORA = ROOT / 'Source/extern/aurora'
BUILD = ROOT / 'Build/3ds-host-contracts/hud-change-inputs'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer',
         '-Wall', '-Werror', '-Wextra', '-Wno-switch']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def function(text, head, end_marker='\n}\n'):
    """The text of a function from its head to its closing brace at column 0 (or the given end)."""
    start = text.index(head)
    return text[start:text.index(end_marker, start) + len(end_marker)]


def ordered(text, needles):
    at = 0
    for needle in needles:
        found = text.find(needle, at)
        if found < 0:
            return f'missing or out of order: {needle!r}'
        at = found + len(needle)
    return None


def gates(sources):
    """(name, failure or None) for every gate over the given file texts."""
    hud, screen, graphic = sources['hud'], sources['screen'], sources['graphic']
    checks = []

    def gate(name, text, needles):
        try:
            checks.append((name, ordered(text, needles)))
        except ValueError as error:
            checks.append((name, f'function not found: {error}'))

    def part(text, head, end='\n}\n'):
        try:
            return function(text, head, end)
        except ValueError:
            return ''
    gate('recording start resets the blend constant before the context is marked',
         part(hud, 'bool startRecording('), ['if(normalize)normalizeTapeContext();', 'resetPicaBlendConstant();', 'markContextChanged();'])
    gate('ambient sum: GX modes, bank key, registration serial',
         part(hud, 'std::uint64_t ambientSum(){'),
         ['stream->finish()', 'hudchange::gxModeSum(r)', 'gx::screenBankKey(r)', 'gx::textureRegistrationSerial()', 'hudchange::surroundingsSum('])
    gate('checks resolved by resolveCheck', part(hud, 'void checkPending(){'),
         ['hudchange::resolveCheck(recordingNote(p.now),recordingNote(p.kept)', 'Check::notKept:++changeStats.verifyNotKept'])
    gate('a refused recording notes it was not kept', part(hud, 'void finishRecording(bool flushed){'),
         ['notKept{recording.normalize', 'setValid(true);++stats.recorded;', 'notKept.kept=true;'])
    gate('a recording the drawing side cannot start notes it was not kept', hud,
         ['startRecording(job.picture,job.normalize!=0);', 'if(!started&&job.normalize)publishVerifyNotKept(job.picture);'])
    gate('a check only for a replay that would have run (queued)', part(hud, 'int queuedBegin(){'),
         ['verifyTapeHeld=held&&heldPicture==verifyCheckPicture', 'hudchange::queuedReplayPromised(', 'jobRecordBegin'])
    gate('a check only for a replay that would have run (synced)', part(hud, '[[gnu::noinline]] int beginSynced(){'),
         ['verifyTapeHeld=tape.valid&&std::uint32_t(tape.picture)==verifyCheckPicture&&sameSurroundings();', 'startRecording('])
    gate('verify checks queued only when held', part(hud, 'void end(int tapeResult){'),
         ['coverage=0;plainScreens=false;', 'if(!verifyTapeHeld)++changeStats.verifyNotHeld;', 'change.pending[change.pendingCount++]'])
    gate('verify recordings draw the screens plainly', part(hud, 'void startCollecting(int tapeResult){'), ['coverage=1;', 'plainScreens=verifyMode;'])
    gate('the screens answer plain while plainScreens', part(screen, 'extern "C" int duskScreenTapeBegin('),
         ['if(hudchange::plainScreens)return 0;', 'const bool queued='])
    gate('key words and objects (m_Do_graphic.cpp)', part(graphic, 'bool nativeHudChangeBegin() {'),
         ['nativeHudWords[n++] = dusk::game_clock::original_frames() > 0.0f', 'message->getFukiKind()', 'mDoGph_gInf_c::getMinXF()',
          '{list.mp2DOpaTopDrawLists, u32(entries * sizeof(dDlst_base_c*))}', '{&g_MsgObject_HIO_c, u32(sizeof(g_MsgObject_HIO_c))}',
          'hudchange::begin(nativeHudWords, n, nativeHudObjects, objects)'])
    # Capacity: the pushes written once, the entries' loop (2 pushes, 16 times) and the
    # extent loop (1 push, 6 times).
    words = re.search(r'u32 nativeHudWords\[(\d+)\];', graphic)
    objects = re.search(r'HudChangeRegion nativeHudObjects\[(\d+)\];', graphic)
    begin = part(graphic, 'bool nativeHudChangeBegin() {')
    loop_words = begin.count('nativeHudWords[n++]') - 2 - 1 + 2 * 16 + 6
    object_count = begin.count('nativeHudObjects[objects++]')
    checks.append(('word and object capacity',
                   None if words and objects and int(words.group(1)) >= loop_words and int(objects.group(1)) >= object_count
                   else f'capacity: words {words and words.group(1)} need {loop_words}, objects {objects and objects.group(1)} need {object_count}'))
    return checks


MUTANTS = [
    ('hud', 'resetPicaBlendConstant();\n    markContextChanged();', 'markContextChanged();'),
    ('hud', 'gx::screenBankKey(r),gx::textureRegistrationSerial()', '0,gx::textureRegistrationSerial()'),
    ('hud', 'case hudchange::Check::notKept:++changeStats.verifyNotKept;continue;', 'case hudchange::Check::notKept:continue;'),
    ('hud', 'notKept.kept=true;', ''),
    ('hud', 'if(!started&&job.normalize)publishVerifyNotKept(job.picture);', ''),
    ('hud', 'verifyTapeHeld=held&&heldPicture==verifyCheckPicture&&', 'verifyTapeHeld=held&&'),
    ('hud', 'verifyTapeHeld=tape.valid&&std::uint32_t(tape.picture)==verifyCheckPicture&&sameSurroundings();', 'verifyTapeHeld=true;'),
    ('hud', 'if(!verifyTapeHeld)++changeStats.verifyNotHeld;', 'if(false)++changeStats.verifyNotHeld;'),
    ('hud', 'plainScreens=verifyMode;', 'plainScreens=false;'),
    ('screen', 'if(hudchange::plainScreens)return 0;', ''),
    ('graphic', '{list.mp2DOpaTopDrawLists, u32(entries * sizeof(dDlst_base_c*))}', '{list.mp2DOpaTopDrawLists, u32(sizeof(dDlst_base_c*))}'),
    ('graphic', 'nativeHudWords[n++] = dusk::game_clock::original_frames() > 0.0f', 'nativeHudWords[n++] = 1 || dusk::game_clock::original_frames() > 0.0f'),
    ('graphic', 'u32 nativeHudWords[64];', 'u32 nativeHudWords[40];'),
]


def main():
    seeds = sys.argv[1] if len(sys.argv) > 1 else '1000'
    BUILD.mkdir(parents=True, exist_ok=True)
    sources = {'hud': (NATIVE / 'runtime/hud_tape_ctru.cpp').read_text(), 'screen': (NATIVE / 'runtime/screen_tape_ctru.cpp').read_text(),
               'graphic': (ROOT / 'Source/src/m_Do/m_Do_graphic.cpp').read_text()}
    output, status = [], 'pass'
    failed = [f'{name}: {why}' for name, why in gates(sources) if why]
    caught = 0
    for which, old, new in MUTANTS:
        if sources[which].count(old) != 1:
            failed.append(f'mutant text not found once in {which}: {old!r} (the source changed: update the runner)')
            continue
        mutated = {**sources, which: sources[which].replace(old, new, 1)}
        if any(why for _, why in gates(mutated)):
            caught += 1
        else:
            failed.append(f'planted mutant passed the gates: {old!r}')
    output.append(f'I-HUD-17 source gates: {len(gates(sources))} gates, {len(failed)} failures; mutants {caught} of {len(MUTANTS)} caught')
    output += failed
    if failed:
        status = 'fail'
    exe = BUILD / 'hud-change-inputs-property-test'
    others = ['runtime/gx_commands.cpp', 'runtime/gx_vertex_decode.cpp', 'runtime/gd_native.cpp', 'runtime/gx_rigid_decode.cpp',
              'runtime/gx_vertex_transform.cpp', 'runtime/gx_pica_math.cpp', 'runtime/gx_raster_color.cpp']
    aurora = [AURORA / 'lib/dolphin/gd/GDGeometry.cpp', AURORA / 'lib/gx/dl.cpp', AURORA / 'lib/gx/attr_fmt.cpp']
    subprocess.run(['clang++', *FLAGS, '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(AURORA / 'include'),
                    str(NATIVE / 'tests/hud_change_inputs_property_test.cpp'), *(str(NATIVE / o) for o in others), *map(str, aurora),
                    '-o', str(exe)], cwd=ROOT, check=True)
    result = subprocess.run([str(exe), seeds], cwd=ROOT, capture_output=True, text=True, env=ENV, timeout=1200)
    output += (result.stdout + result.stderr).strip().splitlines()
    if result.returncode:
        status = 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic (real hud_change.hpp, gx_commands.cpp screenBankKey)',
                      'output': output}, indent=2))
    print(output[-1] if status == 'pass' else 'I-HUD-17: FAIL')
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
