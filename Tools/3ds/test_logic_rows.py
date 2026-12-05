#!/usr/bin/env python3
"""Host checks of the game-logic invariants I-LOGIC-12 to 24 (docs/INVARIANTS.md, protocol P24).

1. The static gate Tools/3ds/check_logic_rows.py (I-LOGIC-12, 13, 14, 19, 20).
2. Property tests that compile the real game code: the functions under test are cut out of the
   game sources by this runner (verbatim, with their #if blocks) and included by
   Source/platforms/3ds/tests/logic_rows_property_test.cpp next to host stubs, once with
   DUSK_TARGET_3DS (the port) and, where useful, once without it (the original path).
3. A white-box property test of the texture-record owner chains (texture_resources.cpp, I-LOGIC-24).
"""
import json
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'Build/3ds-host-contracts/logic-rows'
SRC = ROOT / 'Source'
FLAGS = ['clang++', '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
         '-Wall', '-Werror', '-Wno-unused-variable', '-Wno-unused-but-set-variable', '-Wno-unused-function', '-Wno-multichar']


def _code(line):
    line = re.sub(r'"(\\.|[^"\\])*"', '""', line)
    line = re.sub(r"'(\\.|[^'\\])*'", "''", line)
    return line.split('//')[0]


def _active_lines(lines):
    """True for lines compiled with DUSK_TARGET_3DS (unknown conditions: the #if branch)."""
    stack, active = [], []
    for line in lines:
        s = line.strip()
        if re.match(r'#\s*if', s):
            if re.search(r'!\s*defined\(DUSK_TARGET_3DS\)', s) or re.match(r'#\s*ifndef\s+DUSK_TARGET_3DS', s):
                stack.append(False)
            else:
                stack.append(True)
            active.append(False)
            continue
        if re.match(r'#\s*(else|elif)', s):
            stack[-1] = not stack[-1]
            active.append(False)
            continue
        if re.match(r'#\s*endif', s):
            stack.pop()
            active.append(False)
            continue
        active.append(all(stack))
    return active


def _block_end(lines, active, start):
    """Index of the last line of the brace block that opens at or after line `start`;
    an `else` after the closing brace continues the block."""
    depth, opened = 0, False
    for i in range(start, len(lines)):
        if not active[i]:
            continue
        code = _code(lines[i])
        for k, ch in enumerate(code):
            if ch == '{':
                depth += 1
                opened = True
            elif ch == '}':
                depth -= 1
                if opened and depth == 0 and not re.match(r'\s*else\b', code[k + 1:]):
                    nxt = next((j for j in range(i + 1, len(lines)) if lines[j].strip()), None)
                    if code[k + 1:].strip() == '' and nxt is not None and re.match(r'\s*else\b', lines[nxt]):
                        continue
                    return i
    raise SystemExit(f'unbalanced block from line {start + 1}')


def extract(path, start, block=None, before=0):
    """Lines of `path` from the line matching `start` (minus `before` lines) to the end of the
    block that opens on the line matching `block` (default: the start line)."""
    lines = path.read_text(errors='replace').splitlines()
    active = _active_lines(lines)
    hits = [i for i, l in enumerate(lines) if re.search(start, l)]
    if len(hits) != 1:
        raise SystemExit(f'{path.relative_to(ROOT)}: {len(hits)} lines match {start!r} (expected 1)')
    first = hits[0]
    opener = first
    if block:
        opener = next(i for i in range(first, len(lines)) if re.search(block, lines[i]))
    last = _block_end(lines, active, opener)
    rel = path.relative_to(ROOT)
    body = lines[first - before:last + 1]
    return f'// Cut from {rel}:{first - before + 1}-{last + 1} by Tools/3ds/test_logic_rows.py\n' + \
        f'#line {first - before + 1} "{rel}"\n' + '\n'.join(body) + '\n'


EXTRACTS = {
    'zant_ground.inc': (SRC / 'src/d/actor/d_a_b_zant_mobile.cpp', r'^f32 daB_ZANTZ_c::getGroundPos\(\) \{', None, 0),
    'fshop_fish_sub.inc': (SRC / 'src/d/actor/d_a_mg_fshop.cpp', r'^static void\* s_fish_sub\(void\* i_actor, void\* i_data\) \{', None, 0),
    'fshop_weed_loop.inc': (SRC / 'src/d/actor/d_a_mg_fshop.cpp', r'^\s*fs_weed_s\* pWeed = i_this->mWeed;',
                            r'for \(int i = 0; i < 60; i\+\+, pWeed\+\+\) \{', 0),
    'peekz_newdata.inc': (SRC / 'src/d/d_drawlist.cpp', r'^int dDlst_peekZ_c::newData\(s16 x, s16 y, u32\* dst\) \{', None, 0),
    'blend_old_calc.inc': (SRC / 'src/m_Do/m_Do_ext.cpp', r'^void mDoExt_MtxCalcAnmBlendTblOld::calc\(\) \{', None, 0),
    'jpa_load_texture.inc': (SRC / 'libs/JSystem/src/JParticle/JPAEmitter.cpp',
                             r'^bool JPABaseEmitter::loadTexture\(u8 no, GXTexMapID texMapID\) \{', None, 0),
    'bg_check_create_heap.inc': (SRC / 'src/d/actor/d_a_bg.cpp', r'^static int checkCreateHeap\(fopAc_ac_c\* i_this\) \{', None, 0),
    'bg_create_heap.inc': (SRC / 'src/d/actor/d_a_bg.cpp', r'^\s*JKRExpHeap\* room_heap = dStage_roomControl_c::getMemoryBlock\(roomNo\);',
                           r'^\s*if \(room_heap != NULL\) \{', 0),
    'timer_number.inc': (SRC / 'src/d/d_timer.cpp', r'^// The ten digit images as J2DScreen::getNameResource finds them',
                         r'^void dDlst_TimerScrnDraw_c::changeNumberTexture\(J2DPane\* i_pane, int i_num\) \{', 2),
}


def run(cmd, **kw):
    return subprocess.run(list(map(str, cmd)), cwd=ROOT, check=True, capture_output=True, text=True, **kw)


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    out = []
    gate = subprocess.run([sys.executable, '-I', str(ROOT / 'Tools/3ds/check_logic_rows.py')], cwd=ROOT,
                          capture_output=True, text=True)
    out += gate.stdout.strip().splitlines()
    if gate.returncode:
        print(gate.stdout + gate.stderr)
        raise SystemExit('check_logic_rows.py failed')

    inc = BUILD / 'logic_rows_extract'
    inc.mkdir(exist_ok=True)
    for name, (path, start, block, before) in EXTRACTS.items():
        text = extract(path, start, block, before)
        if name == 'timer_number.inc' and not text.split('\n')[2].startswith('#if defined(DUSK_TARGET_3DS)'):
            raise SystemExit('timer_number.inc: the cut does not start at the #if of the digit cache')
        (inc / name).write_text(text)

    prop = BUILD / 'logic-rows-property-test'
    run(FLAGS + ['-I', inc, ROOT / 'Source/platforms/3ds/tests/logic_rows_property_test.cpp', '-o', prop])
    result = subprocess.run([str(prop)], cwd=ROOT, capture_output=True, text=True)
    out += result.stdout.strip().splitlines()
    if result.returncode:
        print('\n'.join(out) + result.stderr)
        raise SystemExit('logic_rows_property_test failed')

    native = ROOT / 'Source/platforms/3ds'
    owner = BUILD / 'logic-rows-texture-owner-test'
    run(['clang++', '-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
         '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-DDUSK_GAME_STARTUP=1', '-I', ROOT / 'Source/extern/aurora/include',
         native / 'tests/logic_rows_texture_owner_test.cpp', native / 'runtime/gx_state.cpp',
         native / 'runtime/resource_archive.cpp', native / 'runtime/texture_gx.cpp', '-o', owner])
    result = subprocess.run([str(owner)], cwd=ROOT, capture_output=True, text=True)
    out += result.stdout.strip().splitlines()
    if result.returncode:
        print('\n'.join(out) + result.stderr)
        raise SystemExit('logic_rows_texture_owner_test failed')
    print(json.dumps({'status': 'pass', 'origin': 'host synthetic over cut game code', 'output': out}, indent=2))


if __name__ == '__main__':
    main()
