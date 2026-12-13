#!/usr/bin/env python3
"""Host property test of the HUD pass's draw-time counters under the HUD tape (protocol item P56).

The original advances some HUD state once per drawn pass with ++/-- (the
light drops' sequence field_0x756 and the sparkles it starts, the oxygen
meter's blink field_0x558, the spirit letters' halo delay field_0x35c). With
the periodic HUD tape the pass is drawn in one picture of N, so P56 steps
that state in every replayed picture with the draw's own code (nothing
drawn), and the drawn pass advances it by its own picture only.

This runner copies the real code into a generated include and compiles it
with tests/hud_counter_property_test.cpp, which stubs the rest of the game
and runs random games on a HUD drawn in every picture (the reference), the
P56 rule and two negative controls (the P37 code; the counters caught up at
the drawn pass). It also checks the call sites the test models (draw(),
drawSelf(), m_Do_graphic.cpp's pass, hudchange::replayKeyed, and since P60
f_pc_manager.cpp's paint and skipped ticks) against the source text, so a
change there fails here until the model follows. Tools/3ds/test_hud_ticks.py
(P60) uses the same extraction.

P59: the howl screen (d_msg_scrn_howl.cpp, draw-time ++ of field_0x2134 and
field_0x279b) is never drawn in the HUD pass. The message screen enters the
pass only while the pause flag is set (d_msg_object.cpp _draw); only the
collection menu's capture sets it (d_menu_window.cpp), opened from the
key-wait state with no message and no event (and it kills the message);
actors do not execute under the flag (f_op_actor.cpp), so the wolf's howl
cannot start its message there. The runner checks those source facts.

  python3 -I Tools/3ds/test_hud_counters.py [--seeds 2000]
"""
import argparse
import json
import os
from pathlib import Path
import subprocess

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
BUILD = ROOT / 'Build/3ds-host-contracts/hud-counters'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Wextra',
         '-Werror', '-Wno-unused-function', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def method(source, signature):
    """The function that starts with `signature`, to its closing brace in column 0 (the
    sources' style; brace counting would be fooled by #if/#else branches that each open one)."""
    if source.count(signature) != 1:
        raise SystemExit(f'expected one {signature!r}, found {source.count(signature)}')
    start = source.index(signature)
    end = source.find('\n}\n', start)
    if end < 0:
        raise SystemExit('unterminated function: ' + signature)
    return source[start:end + 3]


def line(source, text):
    if source.count(text) != 1:
        raise SystemExit(f'expected one {text!r}, found {source.count(text)}')
    return text + '\n'


def require(name, source, *texts):
    for text in texts:
        if text not in source:
            raise SystemExit(f'{name}: the modelled call site changed, missing {text!r}')


def extracted():
    meter = (SOURCE / 'src/d/d_meter2_draw.cpp').read_text()
    talk = (SOURCE / 'src/d/d_msg_scrn_talk.cpp').read_text()
    graphic = (SOURCE / 'src/m_Do/m_Do_graphic.cpp').read_text()
    clock = (SOURCE / 'src/dusk/game_clock.cpp').read_text()
    tape = (SOURCE / 'platforms/3ds/runtime/hud_tape_ctru.cpp').read_text()
    manager = (SOURCE / 'src/f_pc/f_pc_manager.cpp').read_text()

    # What the test models around the extracted code.
    require('dMeter2Draw_c::draw', method(meter, 'void dMeter2Draw_c::draw() {'),
            '#if defined(DUSK_TARGET_3DS)\n    // P60: this paint drew the meter, so its skipped ticks step it '
            '(dMeter2Draw_hudTickStep).\n    sHudMeterPaint = sHudPaint;\n#endif\n',
            '    drawKanteraScreen(1);\n    drawKanteraScreen(2);\n',
            '        dusk::game_clock::PresentationFramesScope pictureOnly(dusk::game_clock::picture_frames());\n'
            '        drawLightDropPikari();\n')
    require('dMsgScrnTalk_c::drawSelf', method(talk, 'void dMsgScrnTalk_c::drawSelf() {'),
            'if (dMsgObject_getMsgObjectClass()->getFukiKind() == 8) {\n#if defined(DUSK_TARGET_3DS)',
            'dusk::game_clock::PresentationFramesScope pictureOnly(dusk::game_clock::picture_frames());\n'
            '#endif\n                spiritLetter(i, dVar10);',
            '            resetSpiritLetters();',
            '    if (this == sHudTalkScreen) {\n        sHudTalkPaint = dMeter2Draw_hudPaint();\n    }\n')
    require('m_Do_graphic.cpp HUD pass', graphic,
            'if(!dusk::native::hudchange::replayKeyed()){\n                    hudSkippedFrames+=hudFrames;\n'
            '                    nativeHudReplayStep();\n                }else{\n                    nativeHudReplaySound();',
            'const float hudFrames=dusk::game_clock::presentation_frames();\n'
            '            const float tickFrames=dusk::game_clock::picture_frames();\n            nativeHudPaintMark();\n'
            '            if(hudTape==2){',
            'dusk::game_clock::set_presentation_frames(hudFrames+hudSkippedFrames);\n'
            '                dusk::game_clock::set_picture_frames(tickFrames);',
            'dMeter2Draw_hudLevelSoundBegin();\n                GX_DEBUG_GROUP(dComIfGd_draw2DOpaTop);\n'
            '                dusk::game_clock::set_presentation_frames(hudFrames);\n'
            '                dusk::game_clock::set_picture_frames(tickFrames);')
    # P60: a paint is one tick for the stepped state; a tick that skips its paint steps it.
    require('f_pc_manager.cpp fpcM_Management', manager,
            'dusk::game_clock::set_presentation_frames(nativePaintTicks());\n'
            '                dusk::game_clock::set_picture_frames(1.0f);\n                dMeter2Draw_hudPaintBegin();',
            'cAPIGph_Painter();',
            '            if (!nativeTickPaints()) dMeter2Draw_hudTickStep();\n')
    p59_howl_outside_pass()
    require('hud_tape_ctru.cpp', tape, 'bool replayKeyed(){return change.active&&keyedDecision==2;}')

    out = ['// Generated by Tools/3ds/test_hud_counters.py from the game sources. Do not edit.\n',
           'namespace dusk::game_clock {\n']
    for sig in ('void set_presentation_frames(float frames) {', 'float presentation_frames() {',
                'void set_picture_frames(float frames) {', 'float picture_frames() {'):
        out.append(method(clock, sig))
    out.append('}  // namespace dusk::game_clock\n')
    out += [line(meter, 'static u32 sHudLevelSound;'),
            line(meter, '#define DUSK_3DS_HUD_LEVEL_SOUND(id) (sHudLevelSound = (id))'),
            method(meter, 'void dMeter2Draw_hudLevelSoundBegin() {'),
            method(meter, 'void dMeter2Draw_hudLevelSoundReplay(const void* i_entry) {'),
            line(meter, 'static bool sHudReplayStep;'),
            method(meter, 'bool dMeter2Draw_hudStepOnly() {'),
            method(meter, 'void dMeter2Draw_setHudStepOnly(bool i_on) {'),
            method(meter, 'void dMeter2Draw_hudReplayStep(const void* i_entry) {'),
            line(meter, 'static u32 sHudPaint;'),
            line(meter, 'static u32 sHudMeterPaint;'),
            method(meter, 'void dMeter2Draw_hudPaintBegin() {'),
            method(meter, 'u32 dMeter2Draw_hudPaint() {'),
            method(meter, 'void dMeter2Draw_hudPaintMark(const void* i_entry) {'),
            line(meter, 'void dMsgScrnTalk_hudTickStep();'),
            method(meter, 'void dMeter2Draw_hudTickStep() {'),
            method(meter, 'void dMeter2Draw_c::playOxygenBpkAnimation(J2DAnmColor* i_bpk) {'),
            method(meter, 'void dMeter2Draw_c::drawPikari(CPaneMgr* i_pane,'),
            method(meter, 'void dMeter2Draw_c::drawPikari(f32 i_posX,'),
            method(meter, 'void dMeter2Draw_c::drawKanteraScreen(u8 i_meterType) {'),
            method(meter, 'void dMeter2Draw_c::setAlphaKanteraChange(bool i_forceSet) {'),
            method(meter, 'void dMeter2Draw_c::setAlphaOxygenChange(bool i_forceSet) {'),
            method(meter, 'void dMeter2Draw_c::drawLightDropPikari() {'),
            method(meter, 'void dMeter2Draw_c::hudReplayStep() {'),
            line(talk, 'static dMsgScrnTalk_c* sHudTalkScreen;'),
            line(talk, 'static f32 sHudHaloFrames[150];'),
            method(talk, 'void dMsgScrnTalk_hudReplayStep(const void* i_entry) {'),
            line(talk, 'static u32 sHudTalkPaint;'),
            line(talk, 'u32 dMeter2Draw_hudPaint();'),
            method(talk, 'void dMsgScrnTalk_hudPaintMark(const void* i_entry) {'),
            method(talk, 'void dMsgScrnTalk_hudTickStep() {'),
            method(talk, 'void dMsgScrnTalk_c::spiritLetter(int i, f32 i_alpha) {'),
            method(talk, 'void dMsgScrnTalk_c::resetSpiritLetters() {'),
            method(talk, 'void dMsgScrnTalk_c::hudReplayStep() {'),
            method(graphic, 'void nativeHudReplayStep() {'),
            method(graphic, 'void nativeHudPaintMark() {'),
            method(graphic, 'void nativeHudReplaySound() {')]
    return ''.join(out)


def p59_howl_outside_pass():
    """P59: the source facts that keep the howl screen out of the HUD pass (see the docstring)."""
    src = SOURCE / 'src'
    msg = (src / 'd/d_msg_object.cpp').read_text()
    require('P59 d_msg_object.cpp _draw', method(msg, 'int dMsgObject_c::_draw() {'),
            'if (dComIfGp_isPauseFlag()) {\n            dComIfGd_set2DOpaTop(mpScrnDraw);\n        } else {\n'
            '            dComIfGd_set2DOpa(mpScrnDraw);')
    setters = sorted(str(f.relative_to(SOURCE)) for f in src.rglob('*.cpp')
                     if 'dComIfGp_onPauseFlag()' in f.read_text(errors='replace').replace('void dComIfGp_onPauseFlag()', ''))
    if setters != ['src/d/d_menu_window.cpp']:
        raise SystemExit(f'P59: the pause flag is set outside the menu capture now: {setters}')
    window = (src / 'd/d_menu_window.cpp').read_text()
    if window.count('dMw_capture_create();') != 2:
        raise SystemExit('P59: the menu capture is created from a new place')
    require('P59 d_menu_window.cpp', window, 'void dMw_c::collect_open_init(u8) {', 'void dMw_c::insect_open_init(u8) {',
            '        dComIfGp_getMesgStatus() == 0 &&\n', '            dMsgObject_setKillMessageFlag();\n',
            '            mMenuProc = COLLECT_OPEN;', '            mMenuProc = INSECT_OPEN;')
    if window.count('mMenuProc = INSECT_OPEN;') != 1 or window.count('mMenuProc = COLLECT_OPEN;') != 1:
        raise SystemExit('P59: the collection or insect menu opens from a new place')
    require('P59 f_op_actor.cpp', (src / 'f_op/f_op_actor.cpp').read_text(),
            'if (!dComIfGp_isPauseFlag() && !dScnPly_c::isPause() && !dComIfA_PauseCheck()) {')
    howl = (src / 'd/d_msg_scrn_howl.cpp').read_text()
    require('P59 d_msg_scrn_howl.cpp', howl, 'dusk::vdt::advance_looping_frame(mPulseFrame, 1.0f, 31.0f);\n'
            '                if (mPulseFrame < 15.0f) {', '#else\n                field_0x2134++;')


# Planted changes of the extracted code; each must make the test fail.
MUTANTS = [
    ('a replayed picture does not step the meter\'s light drops',
     '    drawKanteraScreen(2);\n    drawLightDropPikari();\n    sHudReplayStep = false;',
     '    drawKanteraScreen(2);\n    sHudReplayStep = false;'),
    ('the meter\'s step leaves out the lantern screen (the blink tests the alpha it sets)',
     '    sHudReplayStep = true;\n    drawKanteraScreen(1);\n', '    sHudReplayStep = true;\n'),
    ('a replayed picture does not step the talk window', '        dMsgScrnTalk_hudReplayStep(*at);\n', ''),
    ('a halo on in a replayed picture is owed no frames',
     '            sHudHaloFrames[i] += dusk::game_clock::picture_frames();\n', ''),
    ('a drawn halo keeps the frames it was owed', '        sHudHaloFrames[i] = 0.0f;\n#endif\n        mpLight_c->draw(',
     '#endif\n        mpLight_c->draw('),
    ('a keyed replay does not start the level sound again',
     '        dMeter2Draw_hudLevelSoundReplay(*at);\n', ''),
]


def mutants(source, binary):
    caught = 0
    for name, old, new in MUTANTS:
        if source.count(old) != 1:
            raise SystemExit(f'mutant {name!r}: its text is not in the extracted code once')
        (BUILD / 'mutant' / 'hud_counter_extracted.inc').write_text(source.replace(old, new))
        subprocess.run(['clang++', '-std=c++20', '-O1', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-Wno-unused-function',
                        '-I' + str(BUILD / 'mutant'), '-I' + str(SOURCE / 'src'), '-I' + str(SOURCE / 'include'),
                        str(SOURCE / 'platforms/3ds/tests/hud_counter_property_test.cpp'), '-o', str(binary)],
                       cwd=ROOT, check=True)
        if subprocess.run([str(binary), '300'], cwd=ROOT, capture_output=True, timeout=600).returncode != 0:
            caught += 1
        else:
            print(f'MUTANT NOT CAUGHT: {name}')
    return caught


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--seeds', type=int, default=2000)
    parser.add_argument('--no-mutants', action='store_true')
    args = parser.parse_args()
    (BUILD / 'mutant').mkdir(parents=True, exist_ok=True)
    source = extracted()
    (BUILD / 'hud_counter_extracted.inc').write_text(source)
    binary = BUILD / 'hud-counter-property-test'
    subprocess.run(['clang++', *FLAGS, '-I' + str(BUILD), '-I' + str(SOURCE / 'src'), '-I' + str(SOURCE / 'include'),
                    str(SOURCE / 'platforms/3ds/tests/hud_counter_property_test.cpp'), '-o', str(binary)],
                   cwd=ROOT, check=True)
    result = subprocess.run([str(binary), str(args.seeds)], cwd=ROOT, capture_output=True, text=True, env=ENV,
                            timeout=1200)
    output = (result.stdout + result.stderr).strip().splitlines()
    status = 'pass' if result.returncode == 0 else 'fail'
    output.append('P59 howl screen: not in the HUD pass (source facts held: the message screen enters the pass only '
                  'under the pause flag, set only by the collection menu capture, opened with no message and no event; '
                  'actors stopped under it; field_0x2134++ not compiled on 3DS)')
    if not args.no_mutants:
        caught = mutants(source, BUILD / 'mutant' / 'hud-counter-mutant')
        output.append(f'P56 mutants: {caught} of {len(MUTANTS)} planted changes of the extracted code caught')
        if caught != len(MUTANTS):
            status = 'fail'
    print(json.dumps({'status': status, 'origin': 'host synthetic, real game code extracted', 'output': output},
                     indent=2))
    return 0 if status == 'pass' else 1


if __name__ == '__main__':
    raise SystemExit(main())
