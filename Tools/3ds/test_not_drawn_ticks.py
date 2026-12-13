#!/usr/bin/env python3
"""Property test of protocol item P63: the actors' "not drawn" condition the logic reads does not
depend on how the logic ticks are grouped into pictures (logic.txt nodrawtick).

On the GameCube every tick draws: fopAc_Draw (f_op_actor.cpp) sets or clears fopAcCnd_NODRAW_e
from the frustum test and clears the one-tick status fopAcStts_NODRAW_e, and the next tick's logic
reads the condition (fopAc_Execute rests NOEXEC actors that were not drawn, E_TT attacks only when
drawn, the Zora swimmers delete themselves, room unload deletes undrawn objects). The 3DS game
clock runs 1..LogicPace::maxTicks ticks a picture and enters the draw lists only on the last one,
so the other ticks read the condition of the previous picture. P63 (logic.txt nodrawtick, off by
default) makes fopAc_Draw's test without the draw method on those ticks
(fopAc_LogicOnlyNotDrawn, called from dScnPly_LogicOnlyDraw after the L32 camera matrices).

The test reads from the source:
  * that the pass's condition is fopAc_Draw's, token for token (fopAcM_cullingCheck -> its view
    copy), with the same three writes, under the same game-pause gate; the gates of the draw chain
    (fpcDw_Execute draw pause, fpcLf_Draw TARGET_PC sim frame and unk_0xBC, fopAc_Draw pause flag)
    in the chain and in the pass; fopAcM_cullingCheckView is fopAcM_cullingCheck with the view and
    clipper substituted, statement for statement; calcViewFrustum does not read the far plane;
  * the camera's view (camera_draw's j3dSys.setViewMtx) under the camera draw gates, the clipper
    effect of daBg_c::draw (far 1000000, put back by dBgp_c::draw) and its mirror, every other
    changeFar of a draw method put back in the same function, and which culled profiles draw after
    BG and after MIRROR;
  * that nothing in the pass writes j3dSys or mDoLib_clipper, mode 2 writes nothing, the switch is
    off by default and the caller runs after the L32 camera loop on the ticks that do not draw;
  * LogicPace::maxTicks and the tick roles.
Then it plays random games (fixed xorshift seeds): actors entering and leaving the view, the
camera moving, game pauses, events (move approval 2), stop statuses, one-tick NODRAW statuses set
by an execute, a room BG with and without background parts, actors with a cull distance factor
(their test puts the far plane back), grouped into pictures of 1..maxTicks ticks, and compares the
condition every tick's logic reads with the GameCube (a draw at every tick). The model takes the
pass's gates and terms from the source: a gate or term removed from the source fails the property.

Controls:
  * negative: switch off (today) must differ; mode 2 (count only) must equal off;
  * neutral: one tick a picture (real-speed-off.txt) and draw-every-tick.txt: on and off identical
    and equal to the GameCube;
  * planted source mutants of the extracted code must each be caught (a source fact or the
    property);
  * planted I-LOGIC-14 sites (Tools/3ds/check_logic_rows.py): the tree passes, any extra port site
    that sets a not-drawn flag fails, and so do a second write in the judged function, a write in
    mode 2 and a caller outside the switch.

  python3 -I Tools/3ds/test_not_drawn_ticks.py [--seeds 3000] [--ticks 400]
"""
import argparse
import importlib.util
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'

FILES = {
    'actor': 'Source/src/f_op/f_op_actor.cpp',
    'mng': 'Source/src/f_op/f_op_actor_mng.cpp',
    'camera': 'Source/src/d/d_camera.cpp',
    'play': 'Source/src/d/d_s_play.cpp',
    'bg': 'Source/src/d/actor/d_a_bg.cpp',
    'bgparts': 'Source/src/d/d_bg_parts.cpp',
    'lib': 'Source/include/m_Do/m_Do_lib.h',
    'logic': 'Source/include/d/d_native_logic.h',
    'draw': 'Source/src/f_pc/f_pc_draw.cpp',
    'leaf': 'Source/src/f_pc/f_pc_leaf.cpp',
    'clipper': 'Source/libs/JSystem/src/J3DU/J3DUClipper.cpp',
    'clock': 'Source/src/dusk/game_clock.cpp',
    'manager': 'Source/src/f_pc/f_pc_manager.cpp',
    'pace': 'Source/platforms/3ds/runtime/logic_pace.hpp',
    'startup': 'Source/platforms/3ds/runtime/game_startup.cpp',
    'priority': 'Source/include/f_pc/f_pc_draw_priority.h',
}


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def body(text, head):
    m = re.search(head, text)
    if not m:
        return None
    i = text.index('{', m.end() - 1)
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
    """Removes #if blocks whose condition is one of `conditions` (not compiled on 3DS); keeps #else parts."""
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


def flat(s):
    return re.sub(r'\s+', '', s or '')


def paren_after(text, start):
    """The text inside the parentheses that open at or after `start`."""
    i = text.index('(', start)
    depth = 0
    for j in range(i, len(text)):
        if text[j] == '(':
            depth += 1
        elif text[j] == ')':
            depth -= 1
            if depth == 0:
                return text[i + 1:j]
    return None


def load_texts():
    return {k: (ROOT / v).read_text(errors='replace') for k, v in FILES.items()}


def source_facts(texts, problems):
    t = {k: strip_comments(v) for k, v in texts.items()}
    facts = {}
    no_debug = {'#if DEBUG', '#if !TARGET_PC', '#if WIDESCREEN_SUPPORT', '#if defined(DUSK_TARGET_3DS)'}

    # fopAc_Draw: condition and writes (the 3DS level-of-detail block chooses models only).
    draw = drop_blocks(body(t['actor'], r'static int fopAc_Draw\(void\* i_this\) \{') or '', no_debug)
    helper = body(t['actor'], r'static void fopAc_LogicOnlyNotDrawnActor\([^)]*\) \{') or ''
    passf = body(t['actor'], r'void fopAc_LogicOnlyNotDrawn\(int i_mode\) \{') or ''
    if not draw or not helper or not passf:
        problems.append('fopAc_Draw, fopAc_LogicOnlyNotDrawnActor or fopAc_LogicOnlyNotDrawn not found')
        return facts
    k = draw.find('int var_r28 = dComIfGp_event_moveApproval(actor);')
    cond_draw = paren_after(draw, draw.index('if', k)) if k >= 0 else None
    m = re.search(r'const bool drawn = (.*?);', helper, re.S)
    cond_help = m.group(1) if m else ''
    want = flat(cond_draw).replace('fopAcM_cullingCheck(actor)', 'fopAcM_cullingCheckView(actor,i_view,i_clipper)')
    facts['condition_equal'] = flat(cond_help) in (want, '(' + want + ')') or flat(cond_help).strip('()') == want.strip('()')
    if not facts['condition_equal']:
        problems.append('the pass\'s condition is not fopAc_Draw\'s')
    if 'int var_r28 = dComIfGp_event_moveApproval(actor);' not in helper:
        problems.append('the pass does not ask dComIfGp_event_moveApproval as fopAc_Draw does')
    fd = flat(draw)
    if not (fd.find('if(!dComIfGp_isPauseFlag()){') < fd.find('fopAcM_OffCondition(actor,fopAcCnd_NODRAW_e);') <
            fd.find('}else{fopAcM_OnCondition(actor,fopAcCnd_NODRAW_e);}fopAcM_OffStatus(actor,fopAcStts_NODRAW_e);}')):
        problems.append('fopAc_Draw\'s writes changed: read it again')
    fh = flat(helper)
    # Terms of the condition the model uses (a removed term changes the model).
    ch = flat(cond_help)
    terms = {
        'move2': 'var_r28==2' in ch,
        'stop': '!fopAcM_CheckStatus(actor,fopAc_ac_c::getStopStatus())' in ch,
        'cull': '!fopAcM_CheckStatus(actor,fopAcStts_CULL_e)||!fopAcM_cullingCheckView(actor,i_view,i_clipper)' in ch,
        'status': '!fopAcM_CheckStatus(actor,fopAcStts_UNK_0x20000000_e|fopAcStts_NODRAW_e)' in ch,
    }
    w_off = fh.find('if(drawn){fopAcM_OffCondition(actor,fopAcCnd_NODRAW_e);}')
    w_on = fh.find('else{fopAcM_OnCondition(actor,fopAcCnd_NODRAW_e);}')
    w_st = fh.find('fopAcM_OffStatus(actor,fopAcStts_NODRAW_e);')
    guard = fh.find('if(!i_write){return;}')
    pause = fh.find('if(!dComIfGp_isPauseFlag()){')
    gates = {
        'draw_pause': 'fpcPause_IsEnable(proc,2)' in fh,
        'leaf_type': 'fpcBs_Is_JustOfType(g_fpcLf_type,proc->subtype)' in fh,
        'methods': '->draw_method!=(process_method_func)fpcLf_Draw' in fh and
                   'leaf->leaf_methods->draw_method!=(process_method_func)fopAc_Draw' in fh,
        'sim_frame': '!leaf->draw_interp_frame&&!dusk::game_clock::is_sim_frame()' in fh,
        'leaf_skip': 'leaf->unk_0xBC!=0' in fh,
        'game_pause': 0 <= pause < fh.find('constbooldrawn='),
        'write_off': 0 <= guard < w_off,
        'write_on': 0 <= guard < w_on,
        'status_clear': 0 <= guard < w_st,
        'no_write_in_verify': guard >= 0 and 'i_mode==dNativeLogic::On' in flat(passf),
        'bg_clipper': 'if(drawn&&fopAcM_GetName(actor)==fpcNm_BG_e){daBg_LogicOnlyClipper(actor,i_clipper);}' in fh and
                      fh.find('daBg_LogicOnlyClipper(') < guard,
        'camera_view': 'MtxPview=j3dSys.getViewMtx();' in flat(passf) and
                       'if(MtxPcamera_view=dCamera_LogicOnlyCullView(i->mpTagData)){view=camera_view;continue;}' in flat(passf),
        'clipper_copy': 'mDoLib_logicClipperclipper={mDoLib_clipper::mClipper};' in flat(passf),
    }
    gates.update(terms)
    facts['pass_gates'] = gates
    for name in ('draw_pause', 'leaf_type', 'methods', 'sim_frame', 'leaf_skip', 'no_write_in_verify', 'clipper_copy'):
        if not gates[name]:
            problems.append(f'the pass lost a gate the model cannot see: {name}')
    # The chain's gates.
    dw = t['draw']
    lf = t['leaf']
    chain = {
        'fpcDw_Execute pause 2': 'if (!fpcPause_IsEnable(i_proc, 2))' in (body(dw, r'int fpcDw_Execute\(base_process_class\* i_proc\) \{') or ''),
        'fpcLf_Draw sim frame': 'if (!i_leaf->draw_interp_frame && !dusk::game_clock::is_sim_frame())' in (body(lf, r'int fpcLf_Draw\(leafdraw_class\* i_leaf\) \{') or ''),
        'fpcLf_Draw unk_0xBC': 'if (i_leaf->unk_0xBC == 0)' in (body(lf, r'int fpcLf_Draw\(leafdraw_class\* i_leaf\) \{') or ''),
        '3DS never interpolates': re.search(r'#if defined\(DUSK_TARGET_3DS\)[^#]*const bool interpolating = false;', texts['clock']) is not None,
    }
    facts['chain'] = chain
    for k2, v in chain.items():
        if not v:
            problems.append(f'draw chain changed: {k2}')
    # unk_0xBC is written only when a leaf is created (and by a desktop-only overlay).
    writers = []
    for path in (SRC / 'src').rglob('*.cpp'):
        rel = path.relative_to(ROOT).as_posix()
        if 'dusk/imgui' in rel:
            continue
        for line in strip_comments(path.read_text(errors='replace')).splitlines():
            if re.search(r'unk_0xBC\s*=[^=]', line):
                writers.append(rel)
    facts['unk_0xBC_writers'] = sorted(set(writers))
    if facts['unk_0xBC_writers'] != ['Source/src/f_pc/f_pc_leaf.cpp']:
        problems.append(f'unk_0xBC is written outside the leaf create: {facts["unk_0xBC_writers"]}')

    # fopAcM_cullingCheckView is fopAcM_cullingCheck with the view and clipper substituted.
    orig = body(t['mng'], r's32 fopAcM_cullingCheck\(fopAc_ac_c const\* i_actor\) \{')
    view = body(t['mng'], r's32 fopAcM_cullingCheckView\(fopAc_ac_c const\* i_actor, MtxP i_view, mDoLib_logicClipper& i_clipper\) \{')
    if orig is None or view is None:
        problems.append('fopAcM_cullingCheck or fopAcM_cullingCheckView not found')
        facts['cull_mirror'] = False
    else:
        sub = flat(orig).replace('j3dSys.getViewMtx()', 'i_view')
        for a, b in (('mDoLib_clipper::changeFar(', 'i_clipper.changeFar('), ('mDoLib_clipper::resetFar(', 'i_clipper.resetFar('),
                     ('mDoLib_clipper::clip(', 'i_clipper.clip(')):
            sub = sub.replace(a, b)
        facts['cull_mirror'] = sub == flat(view)
        if not facts['cull_mirror']:
            problems.append('fopAcM_cullingCheckView is not fopAcM_cullingCheck with the view and clipper substituted')
    gates['far_reset'] = bool(view) and bool(orig) and \
        flat(view).count('i_clipper.resetFar();') == flat(orig).count('mDoLib_clipper::resetFar();') > 0
    lib = flat(t['lib'])
    facts['logic_clipper'] = ('voidchangeFar(f32far_){clipper.setFar(far_);}' in lib and
                              'voidresetFar(){clipper.setFar(mDoLib_clipper::getFar());}' in lib and
                              'staticvoidresetFar(){mClipper.setFar(mSystemFar);mClipper.calcViewFrustum();}' in lib and
                              'staticf32getFar(){returnmSystemFar;}' in lib)
    if not facts['logic_clipper']:
        problems.append('mDoLib_logicClipper no longer mirrors mDoLib_clipper\'s far changes')
    frustum = body(t['clipper'], r'void J3DUClipper::calcViewFrustum\(\) \{') or 'mFar'
    facts['frustum_ignores_far'] = 'mFar' not in frustum
    if not facts['frustum_ignores_far']:
        problems.append('calcViewFrustum reads the far plane: changeFar of the copy must call it')

    # The camera's view for the actors after it.
    cam = t['camera']
    cdraw = body(cam, r'static int camera_draw\(camera_process_class\* i_this\) \{') or ''
    cview = body(cam, r'MtxP dCamera_LogicOnlyCullView\(void\* i_proc\) \{') or ''
    fc = flat(cview)
    camera_gates = {
        'camera': 'name!=fpcNm_CAMERA_e&&name!=fpcNm_CAMERA2_e' in fc,
        'draw_pause': 'fpcM_IsPause(i_proc,2)' in fc,
        'sim_frame': '!leaf->draw_interp_frame&&!dusk::game_clock::is_sim_frame()' in fc,
        'leaf': 'leaf->unk_0xBC!=0' in fc,
        'game_pause': 'dComIfGp_isPauseFlag()' in fc,
        'returns_view': 'return((camera_process_class*)i_proc)->view.viewMtx;' in fc,
        'camera_draw_sets_it': 'j3dSys.setViewMtx(process->view.viewMtx);' in cdraw,
    }
    facts['camera_gates'] = camera_gates
    gates['camera_game_pause'] = camera_gates['game_pause']
    for k2 in ('camera', 'draw_pause', 'sim_frame', 'leaf', 'game_pause', 'returns_view', 'camera_draw_sets_it'):
        if not camera_gates[k2]:
            problems.append(f'dCamera_LogicOnlyCullView: {k2}')

    # BG's clipper effect.
    bgdraw = strip_comments(body(t['bg'], r'int daBg_c::draw\(\) \{') or '')
    bghelp = flat(body(t['bg'], r'void daBg_LogicOnlyClipper\(fopAc_ac_c\* i_this, mDoLib_logicClipper& i_clipper\) \{'))
    bgp = drop_blocks(body(t['bgparts'], r'void dBgp_c::draw\(fopAc_ac_c\* i_actor\) \{') or '', {'#if DEBUG'})
    returns = re.findall(r'\breturn\b', drop_blocks(bgdraw, {'#if DEBUG'}))
    bg = {
        'draw_far_1e6': 'mDoLib_clipper::changeFar(1000000.0f);' in bgdraw and 'resetFar' not in bgdraw,
        'draw_ends_with_bgp': flat(bgdraw).endswith('dBgp_c*bgp=dStage_roomControl_c::getBgp(roomNo);if(bgp!=NULL){bgp->draw(this);}return1;'),
        'draw_one_return': len(returns) == 1,
        'room_param': 'int roomNo = fopAcM_GetParam(this);' in bgdraw,
        'bgp_early_return': flat(bgp).startswith('if(mPointer==NULL||field_0x130!=((stage_map_unit_class*)mPointer)->num){return;}'),
        'bgp_far': flat(bgp).count('mDoLib_clipper::changeFar(100000.0f);') == 1 and flat(bgp).endswith('mDoLib_clipper::resetFar();entryPacket();')
                   and len(re.findall(r'\breturn\b', bgp)) == 1,
        'helper': bghelp == ('introomNo=fopAcM_GetParam(i_this);i_clipper.changeFar(1000000.0f);dBgp_c*bgp=dStage_roomControl_c::getBgp(roomNo);'
                             'if(bgp!=NULL){if(bgp->mPointer==NULL||bgp->field_0x130!=((dBgp_c::stage_map_unit_class*)bgp->mPointer)->num)'
                             '{return;}i_clipper.changeFar(100000.0f);i_clipper.resetFar();}'),
    }
    facts['bg_clipper'] = bg
    gates['bg_helper'] = bg['helper']
    for k2, v in bg.items():
        if not v and k2 != 'helper':
            problems.append(f'daBg_c::draw / dBgp_c::draw changed: {k2}')
    # Every other changeFar of the game sources is put back in the same function.
    others = []
    for path in sorted((SRC / 'src').rglob('*')):
        if path.suffix not in ('.cpp', '.inc') or 'dusk/interp' in path.as_posix():
            continue
        text = strip_comments(path.read_text(errors='replace'))
        for m2 in re.finditer(r'mDoLib_clipper::changeFar\(', text):
            rel = path.relative_to(ROOT).as_posix()
            line = text.count('\n', 0, m2.start()) + 1
            if rel in (FILES['mng'], FILES['bg']):
                continue
            rest = text[m2.end():]
            close = re.search(r'\n\}', rest)
            others.append({'site': f'{rel}:{line}', 'reset_in_function': 'mDoLib_clipper::resetFar()' in rest[:close.start() if close else len(rest)]})
    facts['other_far_changes'] = others
    for o in others:
        if not o['reset_in_function']:
            problems.append(f'a draw-time changeFar is not put back in its function: {o["site"]}')
    # Culled profiles drawn after BG and after MIRROR (static status; MIRROR's draw puts the far back).
    enum = re.findall(r'fpcDwPi_(\w+)_e', t['priority'])
    order = {name: i for i, name in enumerate(dict.fromkeys(enum))}
    after_bg, after_mirror = [], []
    for path in sorted((SRC / 'src/d').rglob('*.cpp')):
        text = path.read_text(errors='replace')
        for m2 in re.finditer(r'Draw Prio\s*\*/\s*fpcDwPi_(\w+)_e,(.{0,600})', text, re.S):
            status = re.search(r'Status\s*\*/\s*([^,\n]*(?:\|[^,\n]*)*),', m2.group(2))
            if status and 'fopAcStts_CULL_e' in status.group(1) and m2.group(1) in order:
                if order[m2.group(1)] > order.get('BG', 10**9):
                    after_bg.append(path.stem)
                if order[m2.group(1)] > order.get('MIRROR', 10**9):
                    after_mirror.append(path.stem)
    facts['culled_profiles_after_bg'] = sorted(set(after_bg))
    facts['culled_profiles_after_mirror'] = sorted(set(after_mirror))

    # Nothing in the pass writes j3dSys or the global clipper.
    pieces = helper + passf + (view or '') + (body(t['bg'], r'void daBg_LogicOnlyClipper\(fopAc_ac_c\* i_this, mDoLib_logicClipper& i_clipper\) \{') or '') + cview
    facts['no_global_writes'] = not re.search(r'j3dSys\.set|mDoLib_clipper::(changeFar|resetFar|setup)|mDoLib_clipper::mClipper\s*\.|mDoLib_clipper::mClipper\s*=', pieces)
    if not facts['no_global_writes']:
        problems.append('the pass writes j3dSys or mDoLib_clipper')

    # The caller, the switch, the tick roles.
    play = t['play']
    lo = body(play, r'int dScnPly_LogicOnlyDraw\(void\* i_proc, void\*\) \{') or ''
    flo = flat(lo)
    cam_loop = flo.find('dCamera_LogicOnlyView(i->mpTagData);}')
    call = flo.find('if(dNativeLogic::config().noDrawTick!=dNativeLogic::Off){fopAc_LogicOnlyNotDrawn(dNativeLogic::config().noDrawTick);}')
    node = flo.find('if(((process_node_class*)proc)->unk_0x1A8==0){')
    facts['caller'] = 0 <= node < cam_loop < call and flo.find('}', call + 100) >= 0
    gates['caller'] = facts['caller']
    if not facts['caller']:
        problems.append('dScnPly_LogicOnlyDraw does not run the pass after the camera matrices, inside the node gate, under the switch')
    pd = body(play, r'static int dScnPly_Draw\(dScnPly_c\* i_this\) \{') or ''
    if not ('dScnPly_DrawLogicAfter(' in pd and 'fopDwIt_Begin()' in pd and pd.index('dScnPly_DrawLogicAfter(') < pd.index('fopDwIt_Begin()')
            and 'fpcM_Draw(process);' in pd):
        problems.append('dScnPly_Draw no longer walks the draw tags after its draw-phase logic')
    logic = flat(t['logic'])
    facts['switch'] = {
        'off_by_default': 'unsignedcharnoDrawTick=Off;' in logic,
        'parsed': 'keyLength==10&&!std::memcmp(word,"nodrawtick",10)){c.noDrawTick=value;' in logic,
        'none_turns_off': 'c.noDrawTick=Off;continue;' in logic,
    }
    for k2, v in facts['switch'].items():
        if not v:
            problems.append(f'logic.txt nodrawtick: {k2}')
    if not (re.search(r'if \(drawTick && \(!fapGm_HIO_c::isCaptureScreen\(\)', t['manager']) and
            re.search(r'if \(!drawTick && nativeTickLogic\(\)\) \{.*?fpcM_DrawIterater\(dScnPly_LogicOnlyDraw\);', t['manager'], re.S)):
        problems.append('f_pc_manager.cpp: the draw / logic-only split changed')
    m3 = re.search(r'static constexpr unsigned maxTicks=(\d+)', texts['pace'])
    facts['max_ticks'] = int(m3.group(1)) if m3 else 4
    if not m3:
        problems.append('logic_pace.hpp: maxTicks not found')
    if 'duskNativeTickDraw=drawEveryTick||tick+1==ticks;' not in texts['startup']:
        problems.append('game_startup.cpp: the tick roles changed')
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


def mix(*values):
    h = 2166136261
    for v in values:
        h = ((h ^ (v & 0xffffffff)) * 16777619) & 0xffffffff
        h ^= h >> 13
    return h


def scenario(seed, ticks, max_ticks, one_tick=False):
    rng = Rng(seed * 2654435761 % 2**32)
    n = 6 + rng.next() % 9
    bg_at = rng.next() % (n + 1)            # the room BG's place in the draw order
    actors = []
    for i in range(n + 1):
        if i == bg_at:
            actors.append({'bg': True, 'cull': False, 'far': 0, 'nopause': True})
        else:
            actors.append({'bg': False, 'cull': rng.next() % 4 != 0, 'far': rng.next() % 5 < 2, 'nopause': False})
    bgp_valid = rng.next() % 2 == 0
    per_tick = []
    view, pos = 0, [0] * len(actors)
    for _ in range(ticks):
        if rng.next() % 8:
            view += 1
        for a in range(len(actors)):
            if rng.next() % 3 == 0:
                pos[a] += 1
        per_tick.append({
            'view': view, 'pos': list(pos),
            'pause': rng.next() % 23 == 0,
            'move2': [rng.next() % 41 == 0 for _ in actors],
            'stop': [rng.next() % 53 == 0 for _ in actors],
            'unk': [rng.next() % 97 == 0 for _ in actors],
            'set_nodraw': [rng.next() % 13 == 0 for _ in actors],   # an execute sets fopAcStts_NODRAW_e
        })
    groups, left = [], ticks
    while left:
        k = 1 if one_tick else 1 + rng.next() % max_ticks
        k = min(k, left)
        groups.append(k)
        left -= k
    return {'actors': actors, 'bgp_valid': bgp_valid, 'ticks': per_tick, 'groups': groups}


def culled(s, a, tick, view, far_state, actor):
    """fopAcM_cullingCheck in the model: in the frustum and within the far plane in force."""
    p = s['ticks'][tick]['pos'][a]
    frustum = mix(1, a, p, view) % 5 != 0
    distance = mix(2, a, p, view) % 100
    if actor['far']:
        within = distance < 60               # cullsize_far x the system far; changeFar, clip, resetFar
    else:
        within = distance < (70 if far_state == 'sys' else 100)   # far 1000000 after a BG without parts
    return not (frustum and within)


def walk(s, tick, state, g, full):
    """One draw-tag walk (camera first, then the actors in order). `full`: the real fopAc_Draw (every
    gate and term); otherwise the pass, with the gates and terms found in its source (g)."""
    tk = s['ticks'][tick]
    pause = tk['pause']
    gate = (lambda name: True) if full else (lambda name: g.get(name, False))
    if not (pause and gate('camera_game_pause')) and (full or gate('camera_view')):
        view = tk['view']                    # camera_draw: j3dSys.setViewMtx(view.viewMtx)
    else:
        view = state['leftover']             # what the last painter left in j3dSys
    far_state = 'sys'
    write = full or state['mode'] == 'on'
    for a, actor in enumerate(s['actors']):
        if pause and gate('game_pause'):
            continue
        move = 2 if (actor['nopause'] or tk['move2'][a]) else 1
        stop = tk['stop'][a] and gate('stop')
        cull = actor['cull'] and gate('cull')
        status = (state['unk'][a] or state['status'][a]) and gate('status')
        if cull:
            is_culled = culled(s, a, tick, view, far_state, actor)
            if actor['far'] and gate('far_reset'):
                far_state = 'sys'
        else:
            is_culled = False
        drawn = (move == 2 and gate('move2') or (not stop and (not cull or not is_culled))) and not status
        if actor['bg'] and drawn and gate('bg_clipper') and (full or gate('bg_helper')):
            far_state = 'sys' if s['bgp_valid'] else 'far'
        if not write:
            continue
        if drawn and gate('write_off'):
            state['flag'][a] = False
        elif not drawn and gate('write_on'):
            state['flag'][a] = True
        if gate('status_clear'):
            state['status'][a] = False


def run(s, mode, g, draw_every_tick=False):
    """The condition each actor's logic reads at every tick. mode: gc, off, on, verify."""
    n = len(s['actors'])
    state = {'flag': [True] * n, 'status': [False] * n, 'unk': [False] * n, 'leftover': -1, 'mode': mode}
    reads, t = [], 0
    for k in (s['groups'] if mode != 'gc' else [1] * len(s['ticks'])):
        for i in range(k):
            tk = s['ticks'][t]
            reads.append(tuple(state['flag']))           # fopAc_Execute and the actors' logic read it
            if not tk['pause']:
                for a in range(n):
                    if tk['set_nodraw'][a]:
                        state['status'][a] = True       # the execute hides itself for one draw
                state['unk'] = list(tk['unk'])
            paint = mode == 'gc' or draw_every_tick or i + 1 == k
            if paint:
                walk(s, t, state, g, True)
                state['leftover'] = tk['view']          # the painter leaves the camera's view in j3dSys
            elif mode in ('on', 'verify') and g.get('caller', False):
                walk(s, t, state, g, False)
            t += 1
    return reads


def compare(seeds, ticks, max_ticks, mode, g, one_tick=False, draw_every_tick=False, against='gc'):
    bad, cases, worst = [], 0, 0
    for seed in range(1, seeds + 1):
        s = scenario(seed, ticks, max_ticks, one_tick)
        ref = run(s, against, g, draw_every_tick)
        got = run(s, mode, g, draw_every_tick)
        cases += 1
        diff = [t for t, (x, y) in enumerate(zip(ref, got)) if x != y]
        if diff:
            worst = max(worst, sum(1 for t in diff for a, b in zip(ref[t], got[t]) if a != b))
            if len(bad) < 2:
                t = diff[0]
                bad.append(f'COUNTEREXAMPLE mode={mode} vs {against} seed={seed} tick={t}: reference reads {ref[t]}, got {got[t]}')
            else:
                bad.append('')
    return {'cases': cases, 'counterexamples': len(bad), 'worst_actor_ticks_in_a_case': worst, 'first': [b for b in bad if b]}


MUTANTS = [
    ('game pause gate removed', 'actor', '(fopAc_ac_c*)i_proc;\n    if (!dComIfGp_isPauseFlag()) {', '(fopAc_ac_c*)i_proc;\n    if (true) {'),
    ('stop status term removed', 'actor', '(var_r28 == 2 || (!fopAcM_CheckStatus(actor, fopAc_ac_c::getStopStatus()) &&\n            (!fopAcM_CheckStatus(actor, fopAcStts_CULL_e) || !fopAcM_cullingCheckView',
     '(var_r28 == 2 || (true &&\n            (!fopAcM_CheckStatus(actor, fopAcStts_CULL_e) || !fopAcM_cullingCheckView'),
    ('cull test removed', 'actor', '|| !fopAcM_cullingCheckView(actor, i_view, i_clipper)))) &&', '|| true))) &&'),
    ('set and clear swapped', 'actor', 'if (drawn) {\n            fopAcM_OffCondition(actor, fopAcCnd_NODRAW_e);\n        } else {\n            fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);',
     'if (drawn) {\n            fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);\n        } else {\n            fopAcM_OffCondition(actor, fopAcCnd_NODRAW_e);'),
    ('one-tick status not cleared', 'actor', '        fopAcM_OffStatus(actor, fopAcStts_NODRAW_e);\n    }\n}\n\nvoid fopAc_LogicOnlyNotDrawn', '    }\n}\n\nvoid fopAc_LogicOnlyNotDrawn'),
    ('BG clipper not followed', 'actor', '            daBg_LogicOnlyClipper(actor, i_clipper);\n', '\n'),
    ('camera view not taken', 'actor', '            view = camera_view;\n', '\n'),
    ('writes in mode 2', 'actor', 'i_mode == dNativeLogic::On);', 'i_mode != dNativeLogic::Off);'),
    ('far plane not put back', 'mng', '                i_clipper.resetFar();\n                return ret;\n            }\n\n            return i_clipper.clip(mtx_p, &i_actor->cull.box.max',
     '                return ret;\n            }\n\n            return i_clipper.clip(mtx_p, &i_actor->cull.box.max'),
    ('caller removed', 'play', '            fopAc_LogicOnlyNotDrawn(dNativeLogic::config().noDrawTick);\n', '\n'),
    ('switch on by default', 'logic', 'unsigned char noDrawTick = Off;', 'unsigned char noDrawTick = On;'),
    ('draw pause gate removed', 'actor', 'if (fpcPause_IsEnable(proc, 2) || !fpcBs_Is_JustOfType', 'if (!fpcBs_Is_JustOfType'),
    ('BG parts reset not followed', 'bg', '        i_clipper.changeFar(100000.0f);\n        i_clipper.resetFar();\n', '        i_clipper.changeFar(100000.0f);\n'),
    ('camera pause gate removed', 'camera', 'leaf->unk_0xBC != 0 || dComIfGp_isPauseFlag()) {\n        return NULL;', 'leaf->unk_0xBC != 0) {\n        return NULL;'),
]


def property_result(texts, seeds, ticks):
    problems = []
    facts = source_facts(texts, problems)
    g = facts.get('pass_gates', {})
    kmax = facts.get('max_ticks', 4)
    rule = compare(seeds, ticks, kmax, 'on', g)
    return problems, facts, rule


def planted_sites(texts):
    """Runs the I-LOGIC-14 gate of check_logic_rows.py on the tree and on planted copies of files."""
    spec = importlib.util.spec_from_file_location('check_logic_rows', ROOT / 'Tools/3ds/check_logic_rows.py')
    gate = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(gate)
    features = 'Source/platforms/3ds/runtime/perf_features.hpp'
    base = {FILES['play']: texts['play'], FILES['actor']: texts['actor'], features: (ROOT / features).read_text()}
    tail = '    fpcLy_SetCurrentLayer(save_layer);\n    ++duskNativeSceneLogicRuns;'
    plants = [
        ('tree as it is', None, None, None),
        ('extra condition set in another port function (d_s_play.cpp)', FILES['play'], tail,
         '    fopAcM_OnCondition(dComIfGp_getPlayer(0), fopAcCnd_NODRAW_e);\n' + tail),
        ('extra |= site in platforms/3ds', features, '#pragma once\n',
         '#pragma once\ninline void plant(unsigned& c){c |= fopAcCnd_NODRAW_e;}\n'),
        ('status set elsewhere in the judged file (fopAc_farLogicRests)', FILES['actor'], '    dNativeLogic::census.farCandidates++;',
         '    fopAcM_OnStatus(actor, fopAcStts_NODRAW_e);\n    dNativeLogic::census.farCandidates++;'),
        ('second write in the judged function', FILES['actor'],
         '        fopAcM_OffStatus(actor, fopAcStts_NODRAW_e);\n    }\n}\n\nvoid fopAc_LogicOnlyNotDrawn',
         '        fopAcM_OffStatus(actor, fopAcStts_NODRAW_e);\n        fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);\n    }\n}\n\nvoid fopAc_LogicOnlyNotDrawn'),
        ('write reachable in mode 2', FILES['actor'], '        if (!i_write) {\n            return;\n        }\n', ''),
        ('caller outside the switch', FILES['play'], tail, '    fopAc_LogicOnlyNotDrawn(1);\n' + tail),
    ]
    out = {}
    for name, rel, old, new in plants:
        override = {}
        if rel is not None:
            if base[rel].count(old) != 1:
                out[name] = {'planted': False}
                continue
            override[rel] = base[rel].replace(old, new)
        gate.NOT_DRAWN_OVERRIDES.clear()
        gate.NOT_DRAWN_OVERRIDES.update(override)
        errors, notes = [], []
        gate.gate_not_drawn_flag(errors, notes)
        errors = [e for e in errors if e.startswith('I-LOGIC-14')]
        out[name] = {'planted': True, 'failures': len(errors), 'first': errors[:1]}
    gate.NOT_DRAWN_OVERRIDES.clear()
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--seeds', type=int, default=2000)
    ap.add_argument('--ticks', type=int, default=300)
    o = ap.parse_args()
    texts = load_texts()
    problems, facts, rule = property_result(texts, o.seeds, o.ticks)
    g = facts.get('pass_gates', {})
    kmax = facts.get('max_ticks', 4)
    result = {'test': 'not_drawn_ticks', 'item': 'P63', **facts, 'rule': rule}
    q = max(1, o.seeds // 4)
    result['negative_control_switch_off'] = compare(q, o.ticks, kmax, 'off', g)
    result['control_count_only_equals_off'] = compare(q, o.ticks, kmax, 'verify', g, against='off')
    neutral = {
        'one_tick_a_picture_off': compare(q, o.ticks, kmax, 'off', g, one_tick=True),
        'one_tick_a_picture_on': compare(q, o.ticks, kmax, 'on', g, one_tick=True),
        'draw_every_tick_off': compare(q, o.ticks, kmax, 'off', g, draw_every_tick=True),
        'draw_every_tick_on': compare(q, o.ticks, kmax, 'on', g, draw_every_tick=True),
    }
    result['neutral_controls'] = neutral
    mutants = {}
    for name, key, old, new in MUTANTS:
        if texts[key].count(old) != 1:
            mutants[name] = {'planted': False}
            continue
        mt = dict(texts)
        mt[key] = texts[key].replace(old, new)
        mp, _, mr = property_result(mt, max(1, o.seeds // 10), o.ticks)
        mutants[name] = {'planted': True, 'caught': bool(mp) or mr['counterexamples'] > 0,
                         'by': 'source' if mp else ('property' if mr['counterexamples'] else 'none'),
                         'first': (mp[:1] or mr['first'][:1])}
    result['mutants'] = mutants
    plants = planted_sites(texts)
    result['i_logic_14_plants'] = plants
    ok = not problems and rule['counterexamples'] == 0
    ok &= result['negative_control_switch_off']['counterexamples'] > 0
    ok &= result['control_count_only_equals_off']['counterexamples'] == 0
    ok &= all(v['counterexamples'] == 0 for v in neutral.values())
    ok &= all(m.get('planted') and m.get('caught') for m in mutants.values())
    ok &= plants['tree as it is']['failures'] == 0
    ok &= all(v.get('planted') and v.get('failures', 0) > 0 for k, v in plants.items() if k != 'tree as it is')
    ok &= all(g.get(k) for k in ('game_pause', 'move2', 'stop', 'cull', 'status', 'write_off', 'write_on', 'status_clear',
                                  'bg_clipper', 'bg_helper', 'camera_view', 'far_reset', 'caller', 'camera_game_pause'))
    result['problems'] = problems
    result['passed'] = bool(ok)
    for line in rule['first'] + [m['first'][0] for m in mutants.values() if not m.get('caught') and m.get('first')]:
        print(line)
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
