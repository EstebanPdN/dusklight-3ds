#!/usr/bin/env python3
"""Property test of protocol item L32: the camera's view matrices the logic reads do not depend on
how the logic ticks are grouped into pictures.

On the GameCube every tick draws: after a tick's execute, camera_draw (d_camera.cpp) makes the
projection, inverse view and projection x view matrices, and the next tick's logic reads them
(dCamera_c::pointInSight in the lock-on and event cameras, mDoLib_project / mDoLib_pos2camera in
enemies' view-area checks, the boomerang's sight, falling bridge parts). The 3DS game clock
(Alpha 1) runs 1..LogicPace::maxTicks ticks a picture and enters the draw lists only on the last
one (game_startup.cpp tick roles, f_pc_manager.cpp drawTick); before L32 the other ticks read the
matrices of the previous picture. L32 makes them on those ticks too, in the logic-only pass
(dScnPly_LogicOnlyDraw, d_s_play.cpp -> dCamera_LogicOnlyView, d_camera.cpp).

The test reads from the source:
  * the matrix statements of camera_draw, in order, and requires dCamera_LogicOnlyView to make
    exactly the same statements in the same order (and camera_draw to write no other view
    matrix);
  * the draw chain's gates (fpcDw_Execute pause 2, fpcLf_Draw unk_0xBC, fopCam_Draw pause flag,
    fpcNd_Draw unk_0x1A8) and that the helper and its caller test each of them;
  * that the logic-only pass makes the matrices after the scene's draw-phase logic, as the
    draw-tag walk of dScnPly_Draw does, and that it runs exactly on the ticks that do not draw;
  * LogicPace::maxTicks and the tick roles (duskNativeTickDraw=drawEveryTick||tick+1==ticks);
  * that logic reads the matrices (pointInSight -> mDoLib_project -> dComIfGd_getProjViewMtx).
Then it plays random tick sequences (fixed xorshift seeds) with random view changes, game pauses
and camera draw pauses, grouped into pictures of 1..maxTicks ticks, and compares the matrix each
tick's logic reads with the GameCube (one draw per tick). The model's gates are the ones found in
the helper's source: a gate removed from the source fails the property.

Negative controls (each must find counterexamples):
  * the old code (no matrices on ticks that do not draw);
  * a helper without the game-pause gate.
Neutral control: with one tick a picture (real-speed-off.txt) or draw-every-tick.txt, the old
and new code read the same matrices (the byte-identical repeats are not changed).

  python3 -I Tools/3ds/test_camera_view_ticks.py [--seeds 4000]
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def body(text, head):
    m = re.search(head, text)
    if not m:
        return None
    i = text.index('{', m.start())
    depth = 0
    for j in range(i, len(text)):
        if text[j] == '{':
            depth += 1
        elif text[j] == '}':
            depth -= 1
            if depth == 0:
                return text[i + 1:j]
    return None


def drop_blocks(text, conditions):
    """Removes #if blocks whose condition is one of `conditions` (not compiled on 3DS)."""
    out, skip, depth = [], 0, 0
    for line in text.split('\n'):
        s = line.strip()
        if s.startswith('#if'):
            depth += 1
            if skip == 0 and s in conditions:
                skip = depth
                continue
        elif s.startswith('#endif'):
            if skip == depth:
                skip = 0
                depth -= 1
                continue
            depth -= 1
        elif s.startswith('#else') or s.startswith('#elif'):
            if skip == depth:
                skip = 0
                continue
        if skip == 0:
            out.append(line)
    return '\n'.join(out)


MATRIX_CALL = re.compile(r'(?:C_MTXPerspective|mDoMtx_lookAt|cMtx_inverse|MTXCopy|cMtx_concatProjView)\s*\(')
VIEW_WRITE = re.compile(r'process->view\.(?:projMtx|viewMtx|invViewMtx|viewMtxNoTrans|projViewMtx)\b[^;]*=[^=]')


def statements(b):
    flat = ' '.join(b.split())
    return [s.strip() + ';' for s in re.split(r'[;{}]', flat) if s.strip()]


def matrix_statements(b):
    return [s for s in statements(b) if MATRIX_CALL.match(s) or VIEW_WRITE.match(s)]


def source_facts(problems):
    cam = strip_comments((SRC / 'src/d/d_camera.cpp').read_text())
    play = strip_comments((SRC / 'src/d/d_s_play.cpp').read_text())
    mgr = strip_comments((SRC / 'src/f_pc/f_pc_manager.cpp').read_text())
    pace = (SRC / 'platforms/3ds/runtime/logic_pace.hpp').read_text()
    startup = (SRC / 'platforms/3ds/runtime/game_startup.cpp').read_text()
    facts = {}

    draw = body(cam, r'static int camera_draw\(camera_process_class\* i_this\) \{')
    helper = body(cam, r'void dCamera_LogicOnlyView\(void\* i_proc\) \{')
    if draw is None or helper is None:
        problems.append('camera_draw or dCamera_LogicOnlyView not found')
        return facts
    # Not compiled on 3DS: DEBUG is 0, TARGET_PC is 1, WIDESCREEN_SUPPORT is undefined.
    draw3ds = drop_blocks(draw, {'#if DEBUG', '#if !TARGET_PC', '#if WIDESCREEN_SUPPORT'})
    want = matrix_statements(draw3ds)
    got = matrix_statements(helper)
    facts['camera_draw_matrix_statements'] = len(want)
    if len(want) != 8:
        problems.append(f'camera_draw makes {len(want)} matrix statements, the test knows 8: read it again')
    if got != want:
        problems.append('dCamera_LogicOnlyView does not make camera_draw\'s matrix statements in order: '
                        f'{[s for s in want if s not in got] or "order differs"}')
    # Every other statement of camera_draw that writes a view matrix would be missed by the helper.
    for s in statements(draw3ds):
        if ('projMtx' in s or 'invViewMtx' in s or 'projViewMtx' in s or 'viewMtxNoTrans' in s) and s not in want:
            if not s.startswith(('Z2GetAudience', 'j3dSys.setViewMtx', 'mDoGph_gInf_c::setWideZoomProjection')):
                problems.append(f'camera_draw has another view-matrix statement: {s[:90]}')
    if 'WIDESCREEN_SUPPORT' in draw and re.search(r'#\s*define\s+WIDESCREEN_SUPPORT\b',
                                                    (SRC / 'include/global.h').read_text()):
        problems.append('WIDESCREEN_SUPPORT is defined: camera_draw then changes projMtx, the helper does not')

    # The draw chain's gates and the helper's.
    dw = strip_comments((SRC / 'src/f_pc/f_pc_draw.cpp').read_text())
    lf = strip_comments((SRC / 'src/f_pc/f_pc_leaf.cpp').read_text())
    fc = strip_comments((SRC / 'src/f_op/f_op_camera.cpp').read_text())
    nd = strip_comments((SRC / 'src/f_pc/f_pc_node.cpp').read_text())
    chain = {
        'fpcDw_Execute pause 2': 'if (!fpcPause_IsEnable(i_proc, 2))' in (body(dw, r'int fpcDw_Execute\(base_process_class\* i_proc\) \{') or ''),
        'fpcLf_Draw unk_0xBC': 'if (i_leaf->unk_0xBC == 0)' in (body(lf, r'int fpcLf_Draw\(leafdraw_class\* i_leaf\) \{') or ''),
        'fopCam_Draw pause flag': 'if (!dComIfGp_isPauseFlag())' in (body(fc, r'static s32 fopCam_Draw\(camera_class\* i_this\) \{') or ''),
        'fpcNd_Draw unk_0x1A8': 'if (i_procNode->unk_0x1A8 == 0)' in (body(nd, r'int fpcNd_Draw\(process_node_class\* i_procNode\) \{') or ''),
        'camera profiles draw through fopCam': cam.count('&g_fopCam_Method,') >= 2 and '(process_method_func)camera_draw,' in cam,
        'fpcM_IsPause is fpcPause_IsEnable': re.search(r'int fpcM_IsPause\(void\* i_proc, u8 i_flag\) \{\s*return fpcPause_IsEnable\(\(base_process_class\*\)i_proc, i_flag & 0xFF\);', mgr) is not None,
    }
    for k, v in chain.items():
        if not v:
            problems.append(f'draw chain changed: {k}')
    gates = {
        'camera': 'name != fpcNm_CAMERA_e && name != fpcNm_CAMERA2_e' in helper,
        'draw_pause': 'fpcM_IsPause(i_proc, 2)' in helper,
        'leaf': 'unk_0xBC != 0' in helper,
        'game_pause': 'dComIfGp_isPauseFlag()' in helper,
    }
    facts['helper_gates'] = gates
    logic_only = body(play, r'int dScnPly_LogicOnlyDraw\(void\* i_proc, void\*\) \{') or ''
    play_draw = body(play, r'static int dScnPly_Draw\(dScnPly_c\* i_this\) \{') or ''
    order_ok = all(x in logic_only for x in ('dScnPly_DrawLogicAfter(', 'fopDwIt_Begin()', 'dCamera_LogicOnlyView(i->mpTagData);')) and \
        logic_only.index('dScnPly_DrawLogicAfter(') < logic_only.index('fopDwIt_Begin()') < logic_only.index('dCamera_LogicOnlyView(')
    gates['node'] = 'unk_0x1A8 == 0' in logic_only
    if not order_ok:
        problems.append('dScnPly_LogicOnlyDraw does not make the camera matrices after the draw-phase logic')
    if not ('dScnPly_DrawLogicAfter(' in play_draw and 'fopDwIt_Begin()' in play_draw and
            play_draw.index('dScnPly_DrawLogicAfter(') < play_draw.index('fopDwIt_Begin()')):
        problems.append('dScnPly_Draw no longer walks the draw tags after its draw-phase logic')
    # The whole file: fpcM_Management's #if branches do not balance their braces one by one.
    mgmt = mgr
    if not (re.search(r'if \(drawTick && \(!fapGm_HIO_c::isCaptureScreen\(\)', mgmt) and
            re.search(r'if \(!drawTick && nativeTickLogic\(\)\) \{.*?fpcM_DrawIterater\(dScnPly_LogicOnlyDraw\);', mgmt, re.S)):
        problems.append('f_pc_manager.cpp: the draw / logic-only split changed')
    m = re.search(r'static constexpr unsigned maxTicks=(\d+)', pace)
    if not m:
        problems.append('logic_pace.hpp: maxTicks not found')
    facts['max_ticks'] = int(m.group(1)) if m else 4
    if 'duskNativeTickDraw=drawEveryTick||tick+1==ticks;' not in startup:
        problems.append('game_startup.cpp: the tick roles changed')
    # The logic reads the matrices.
    lib = strip_comments((SRC / 'src/m_Do/m_Do_lib.cpp').read_text())
    reads = {
        'mDoLib_project reads projViewMtx': 'dComIfGd_getProjViewMtx()' in (body(lib, r'void mDoLib_project\(Vec\* src, Vec\* dst\) \{') or ''),
        'pointInSight projects': 'mDoLib_project(i_point, &proj);' in (body(cam, r'bool dCamera_c::pointInSight\(cXyz\* i_point\) \{') or ''),
        'lockonCamera asks pointInSight': 'pointInSight(&attention_pos)' in (body(cam, r'bool dCamera_c::lockonCamera\(s32 param_0\) \{') or ''),
    }
    facts['logic_reads'] = reads
    for k, v in reads.items():
        if not v:
            problems.append(f'not found: {k} (update the report and this test)')
    return facts


class Rng:
    def __init__(self, seed):
        self.s = seed or 1

    def next(self):
        s = self.s
        s ^= (s << 13) & 0xffffffff
        s ^= s >> 17
        s ^= (s << 5) & 0xffffffff
        self.s = s
        return s


def scenario(seed, ticks, max_ticks, one_tick=False):
    """Per tick: the camera's view after execute (an id that changes on most ticks), whether the
    game is paused and whether the camera is draw-paused; and the pictures' tick counts."""
    rng = Rng(seed * 2654435761 % 2**32)
    view, views, pause, cpause, leaf, node = 0, [], [], [], [], []
    for _ in range(ticks):
        if rng.next() % 8:
            view += 1
        views.append(view)
        pause.append(rng.next() % 23 == 0)
        cpause.append(rng.next() % 29 == 0)
        leaf.append(rng.next() % 31 == 0)  # the camera leaf's unk_0xBC set: fpcLf_Draw skips its draw
        node.append(rng.next() % 37 == 0)  # the play scene's unk_0x1A8 set: fpcNd_Draw skips the walk
    groups, left = [], ticks
    while left:
        k = 1 if one_tick else 1 + rng.next() % max_ticks
        k = min(k, left)
        groups.append(k)
        left -= k
    return views, pause, cpause, leaf, node, groups


def camera_draws(t, s, gates):
    views, pause, cpause, leaf, node, _ = s
    if gates.get('draw_pause', True) and cpause[t]:
        return False
    if gates.get('game_pause', True) and pause[t]:
        return False
    if gates.get('leaf', True) and leaf[t]:
        return False
    if gates.get('node', True) and node[t]:
        return False
    return True


def reads(s, mode, gates=None, draw_every_tick=False):
    """The view id each tick's logic reads from projViewMtx (-1: never made)."""
    views, pause, cpause, leaf, node, groups = s
    full = {'draw_pause': True, 'game_pause': True, 'leaf': True, 'node': True}
    made, seen, t = -1, [], 0
    for k in (groups if mode != 'gc' else [1] * len(views)):
        for i in range(k):
            seen.append(made)
            draw_tick = mode == 'gc' or draw_every_tick or i + 1 == k
            if draw_tick:
                if camera_draws(t, s, full):
                    made = views[t]
            elif mode == 'new' and camera_draws(t, s, gates):
                made = views[t]
            t += 1
    return seen


def compare(seeds, ticks, max_ticks, mode, gates, one_tick=False, draw_every_tick=False):
    bad, cases, stale = [], 0, 0
    for seed in range(1, seeds + 1):
        s = scenario(seed, ticks, max_ticks, one_tick)
        ref = reads(s, 'gc')
        got = reads(s, mode, gates, draw_every_tick)
        cases += 1
        diff = [t for t, (a, b) in enumerate(zip(ref, got)) if a != b]
        if diff:
            t = diff[0]
            stale = max(stale, max(ref[x] - got[x] for x in diff))
            if len(bad) < 3:
                bad.append(f'COUNTEREXAMPLE mode={mode} seed={seed} tick={t}: GameCube reads view {ref[t]}, 3DS reads {got[t]}')
            else:
                bad.append('')
    return {'cases': cases, 'counterexamples': len(bad), 'worst_view_lag': stale, 'first': [b for b in bad if b][:2]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--seeds', type=int, default=4000)
    ap.add_argument('--ticks', type=int, default=600)
    o = ap.parse_args()
    problems = []
    facts = source_facts(problems)
    kmax = facts.get('max_ticks', 4)
    gates = facts.get('helper_gates', {})
    result = {'test': 'camera_view_ticks', 'item': 'L32', **facts}
    rule = compare(o.seeds, o.ticks, kmax, 'new', gates)
    result['rule'] = rule
    old = compare(o.seeds // 4, o.ticks, kmax, 'old', gates)
    mutant = compare(o.seeds // 4, o.ticks, kmax, 'new', {**gates, 'game_pause': False})
    result['negative_control_old_code'] = old
    result['negative_control_no_pause_gate'] = mutant
    neutral = {
        'one_tick_a_picture_old': compare(o.seeds // 4, o.ticks, kmax, 'old', gates, one_tick=True),
        'one_tick_a_picture_new': compare(o.seeds // 4, o.ticks, kmax, 'new', gates, one_tick=True),
        'draw_every_tick_old': compare(o.seeds // 4, o.ticks, kmax, 'old', gates, draw_every_tick=True),
    }
    result['neutral_controls'] = neutral
    ok = not problems and rule['counterexamples'] == 0 and old['counterexamples'] > 0 and mutant['counterexamples'] > 0
    ok &= all(v['counterexamples'] == 0 for v in neutral.values())
    ok &= all(gates.get(k) for k in ('camera', 'draw_pause', 'leaf', 'game_pause', 'node'))
    result['problems'] = problems
    result['passed'] = bool(ok)
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
