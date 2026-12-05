#!/usr/bin/env python3
"""Host property test: the HUD's draw-time counters advance by logic ticks (protocol item P60).

A picture slower than a logic tick carries several ticks and only the first
paints (f_pc_manager.cpp), so what a draw advances once per paint with ++/--
(the light drops' field_0x756, the oxygen blink field_0x558 and its level
sound, the spirit letters' halo delay field_0x35c, the sparkles and halo
frames they start) ran slower than the logic. P60 steps it at every tick that
skips its paint (dMeter2Draw_hudTickStep) and counts a paint as one tick.

This runner takes the real code from the extraction of
Tools/3ds/test_hud_counters.py (which also checks the modelled call sites in
d_meter2_draw.cpp, d_msg_scrn_talk.cpp, m_Do_graphic.cpp and f_pc_manager.cpp
against the source text) and builds tests/hud_tick_property_test.cpp: random
games (fixed xorshift seeds) against a paint at every tick, with the HUD tape
and hudchange; the code before P60 is the negative control and must fail; with
one tick a picture P60 must equal the code before it. Planted changes of the
extracted code must be caught. A failure prints a COUNTEREXAMPLE line with its
seed; the runner prints one JSON result and exits 1.

  python3 -I Tools/3ds/test_hud_ticks.py [--seeds 2000] [--no-mutants]
"""
import argparse
import importlib.util
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
BUILD = ROOT / 'Build/3ds-host-contracts/hud-ticks'
TEST = SOURCE / 'platforms/3ds/tests/hud_tick_property_test.cpp'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra',
         '-Werror', '-Wno-unused-function', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def counters_runner():
    # -I leaves the script's directory off sys.path: load the sibling runner by its path.
    spec = importlib.util.spec_from_file_location('test_hud_counters', ROOT / 'Tools/3ds/test_hud_counters.py')
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


# Planted changes of the extracted code; each must make the test fail.
MUTANTS = [
    ('a skipped paint does not step the meter',
     '    if (sHudMeterPaint == sHudPaint && meter != NULL && meter->getMeterDrawPtr() != NULL) {\n'
     '        meter->getMeterDrawPtr()->hudReplayStep();\n    }\n', ''),
    ('a skipped paint does not step the talk window', '    dMsgScrnTalk_hudTickStep();\n    sHudLevelSound = level;',
     '    sHudLevelSound = level;'),
    ('a skipped paint steps a meter the last paint did not draw', 'if (sHudMeterPaint == sHudPaint && meter != NULL',
     'if (meter != NULL'),
    ('a skipped paint steps a talk window the last paint did not draw',
     'if (sHudTalkScreen != NULL && sHudTalkPaint == dMeter2Draw_hudPaint()) {', 'if (sHudTalkScreen != NULL) {'),
    ('a replayed paint steps by the paint\'s ticks, not one',
     '    dusk::game_clock::PresentationFramesScope oneTick(dusk::game_clock::picture_frames());\n'
     '    dDlst_list_c& list', '    dDlst_list_c& list'),
    ('the HUD pass does not mark its entries as painted',
     '        dMeter2Draw_hudPaintMark(*at);\n        dMsgScrnTalk_hudPaintMark(*at);\n', ''),
    ('the paint serial does not advance', 'void dMeter2Draw_hudPaintBegin() {\n    ++sHudPaint;\n}',
     'void dMeter2Draw_hudPaintBegin() {\n}'),
]


def compile_test(include_dir, binary, flags):
    subprocess.run(['clang++', *flags, '-I' + str(include_dir), '-I' + str(SOURCE / 'src'),
                    '-I' + str(SOURCE / 'include'), str(TEST), '-o', str(binary)], cwd=ROOT, check=True)


def mutants(source):
    caught = 0
    lines = []
    for name, old, new in MUTANTS:
        if source.count(old) != 1:
            raise SystemExit(f'mutant {name!r}: its text is not in the extracted code once')
        (BUILD / 'mutant' / 'hud_counter_extracted.inc').write_text(source.replace(old, new))
        binary = BUILD / 'mutant' / 'hud-tick-mutant'
        compile_test(BUILD / 'mutant', binary, ['-std=c++20', '-O1', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1',
                                                '-Wno-unused-function'])
        if subprocess.run([str(binary), '300'], cwd=ROOT, capture_output=True, timeout=600).returncode != 0:
            caught += 1
        else:
            lines.append(f'MUTANT NOT CAUGHT: {name}')
    return caught, lines


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--seeds', type=int, default=2000)
    parser.add_argument('--no-mutants', action='store_true')
    args = parser.parse_args()
    (BUILD / 'mutant').mkdir(parents=True, exist_ok=True)
    source = counters_runner().extracted()
    (BUILD / 'hud_counter_extracted.inc').write_text(source)
    binary = BUILD / 'hud-tick-property-test'
    compile_test(BUILD, binary, FLAGS)
    result = subprocess.run([str(binary), str(args.seeds)], cwd=ROOT, capture_output=True, text=True, env=ENV,
                            timeout=1200)
    output = (result.stdout + result.stderr).strip().splitlines()
    status = 'pass' if result.returncode == 0 else 'fail'
    if not args.no_mutants:
        caught, lines = mutants(source)
        output += lines
        output.append(f'P60 mutants: {caught} of {len(MUTANTS)} planted changes of the extracted code caught')
        if caught != len(MUTANTS):
            status = 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic, real game code extracted', 'output': output},
                     indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
