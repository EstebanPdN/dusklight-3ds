#!/usr/bin/env python3
"""Source gate for the game-logic invariants I-LOGIC-12, 13, 14, 19, 20 and 24 (docs/INVARIANTS.md, P24).

Reads the game sources (no build needed) and fails when one of these rules is broken:

I-LOGIC-12  A port change in game code (a skip in a DUSK_TARGET_3DS block, or original code
            replaced by one) sits in a function whose original code draws a random number
            (cM_rnd*), changes the point-light slots (dKy_plight_*, dKy_efplight_*,
            dKy_dalkmist_*, dKy_bgparts_activelight_*) or dispatches a process method
            (fpcMtd_*, fpcLf_*, the execute and draw handlers), directly or through a function of
            the same file, and nobody has
            judged it (JUDGED below). Upstream DUSK_IF_ELSE / IF_NOT_DUSK sites that drop such a
            call are listed the same way. A judged entry that no longer matches fails too, so
            the list stays exact. The scan is by name inside one file; a call through another
            file is not followed (the verify modes on the console remain the check for those).
I-LOGIC-13  Release profiles without actor methods are refused in fopAc_Create before
            fpcMtd_Create, their delete paths are guarded, and only a completed creation
            enters the execute and draw queues.
I-LOGIC-14  No port code sets the game's "not drawn" flags (fopAcCnd_NODRAW_e,
            fopAcStts_NODRAW_e); the size rule reads the actor through a const pointer; the
            tiny-actor flag is read only where models are entered; the draw method always runs.
            One judged exception (NOT_DRAWN_JUDGED, P63): fopAc_Draw's test on a logic tick
            that enters no draw lists (logic.txt nodrawtick, off by default), at exactly one
            line of one function, written only in mode 1 and reached only from the logic-only
            pass under the switch; any other port site still fails, and so does a second
            write in that function or the judged line anywhere else.
I-LOGIC-19  Exhibit insects (nine Z_BufferChk) skip their depth query only in Agitha's house
            outside a capture, where the original never reads the answer: the depth values are
            read only by ParticleSet, which runs only in a capture (where the comparison is
            forced) or in a location other than Agitha's house; the location leaves Agitha's
            house only through Insect_Release (location 2, no ParticleSet). A skipped peek still
            takes its slot of the 64-slot queue (particleDepthDst: no destination; P40).
I-LOGIC-20  Only the guarded blend (mDoExt_MtxCalcAnmBlendTblOld) is ever constructed.
I-LOGIC-24  Every mount and unmount (each change of JKRFileLoader::sVolumeList) is followed by
            JKR_NOTE_VOLUME_LIST_CHANGE (on its line, inside the list lock of I-THR-23, or the next line), and the timer digit cache is keyed by that counter (P41).

    python3 -I Tools/3ds/check_logic_rows.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source/src'

RND = re.compile(r'\bcM_rnd(F|FX|2|F2|FX2)?\s*\(')
LIGHT = re.compile(r'\bdKy_(plight_set|plight_cut|plight_priority_set|efplight_set|efplight_cut|dalkmist_inf_set|'
                   r'dalkmist_inf_cut|bgparts_activelight_set|bgparts_activelight_cut)\s*\(')
METHOD = re.compile(r'\bfpc(Mtd|Lf)_\w+\s*\(|\bfpcM_(Execute|Draw)\b|\bfpc(Dw|Ex)_Handler\s*\(')
KEYWORDS = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'defined', 'static_cast', 'reinterpret_cast',
            'const_cast', 'decltype', 'alignof'}
LOG_ONLY = re.compile(r'^\s*(ZoneScoped\w*\s*;|DuskLog\.\w+\(.*\);|)\s*$')

# I-LOGIC-12 verdicts, by reading (2026-12-03). Key: "path::function" (path under Source/src).
JUDGED = {
    'd/actor/d_a_alink.cpp::daAlink_c::create': 'heap size of the shield archive only',
    'd/actor/d_a_e_rd.cpp::daE_RD_Execute': 'rdjoints: the joints the logic reads instead of modelCalc (verified, I-LOGIC-11); no random draw in a calc',
    'd/actor/d_a_e_s1.cpp::ke_control': 'fur offset from sin/cos instead of a rotation matrix (I-LOGIC-18); no random draw replaced',
    'd/actor/d_a_e_yg.cpp::ke_control': 'same direct offset as d_a_e_s1 ke_control',
    'd/actor/d_a_mant.cpp::daMant_Create': 'a texture dirty flag instead of GXInitTlutObjData',
    'd/actor/d_a_mg_rod.cpp::line_control1_u': 'rodground (off by default): a kept ground height replaces only the '
                                                 'GroundCross call; the wind random draw above it is untouched',
    'd/actor/d_a_mg_fshop.cpp::daFshop_Execute': 'the weed loop (I-LOGIC-17) replaces fpcM_Search(s_fish_sub), which draws no random number',
    'd/actor/d_a_midna.cpp::daMidna_Execute': 'a timing wrapper around the same execute call',
    'd/d_kankyo_rain.cpp::dKyr_drawRain': 'GX channel set-up of the rain quads',
    'd/d_kankyo_rain.cpp::dKyr_drawSnow': 'per-quad culling inside the quad loop; the random spin is the upstream line below',
    'f_op/f_op_actor.cpp::fopAc_Execute': 'farLogic: a resting fish skips its execute and so its random draws (the documented exception)',
    'f_op/f_op_actor.cpp::fopAc_IsDelete': 'only profiles without actor methods (I-LOGIC-13): the original faults there',
    'f_op/f_op_actor.cpp::fopAc_Delete': 'only profiles without actor methods (I-LOGIC-13): the original faults there',
    'f_op/f_op_actor.cpp::fopAc_Create': 'only profiles without actor methods (I-LOGIC-13): the original faults there',
    'f_pc/f_pc_manager.cpp::fpcM_Management': 'real-speed pace (I-PACE-7): the draw phase runs on the painting tick only, so draw-time '
                                              'random draws happen once per picture, not once per tick; not a logic.txt shortcut',
    'm_Do/m_Do_main.cpp::main01': 'desktop entry point, not compiled on the 3DS (runtime/game_startup.cpp runs the game)',
    'm_Do/m_Do_main.cpp::game_main': 'desktop entry point, not compiled on the 3DS',
    # upstream (desktop and 3DS alike)
    'd/d_kankyo_rain.cpp:DUSK_IF_ELSE': 'upstream Dusk: the snow spin uses original_frames() instead of + cM_rndFX(2.0f); '
                                        'one random draw less per snow draw (Snowpeak) on every Dusk build',
}


def code(line):
    line = re.sub(r'"(\\.|[^"\\])*"', '""', line)
    line = re.sub(r"'(\\.|[^'\\])*'", "''", line)
    return line.split('//')[0]


def regions(lines):
    """Per line: (port_only, replaced): compiled only on 3DS / original code left out on 3DS."""
    stack, port, replaced = [], [], []
    for line in lines:
        s = line.strip()
        if re.match(r'#\s*if', s):
            if re.match(r'#\s*if\s+defined\(DUSK_TARGET_3DS\)\s*$|#\s*ifdef\s+DUSK_TARGET_3DS\s*$', s):
                stack.append('port')
            elif re.match(r'#\s*if\s+!\s*defined\(DUSK_TARGET_3DS\)\s*$|#\s*ifndef\s+DUSK_TARGET_3DS\s*$', s):
                stack.append('replaced')
            else:
                stack.append(None)
        elif re.match(r'#\s*(else|elif)', s) and stack:
            stack[-1] = {'port': 'replaced', 'replaced': 'port'}.get(stack[-1], None)
        elif re.match(r'#\s*endif', s) and stack:
            stack.pop()
        port.append('port' in stack)
        replaced.append('replaced' in stack)
    return port, replaced


def functions(lines):
    """(first, last, name) of top-level function bodies; namespaces are transparent."""
    out, depth, start, name = [], 0, None, None
    for i, line in enumerate(lines):
        c = code(line)
        if re.match(r'^\s*(namespace\b|extern\s+""\s*\{)', c):
            continue
        if depth == 0 and start is None and re.match(r'^\s*\}\s*;?\s*$', c):
            continue
        if depth == 0 and start is None:
            m = re.search(r'([\w:~]+)\s*\(', c)
            if m and re.match(r'^[A-Za-z_]', c) and not c.rstrip().endswith(';') and m.group(1) not in KEYWORDS:
                start, name = i, m.group(1)
        before = depth
        depth += c.count('{') - c.count('}')
        if start is not None and depth == 0 and before > 0:
            out.append((start, i, name))
            start = None
        elif start is not None and depth == 0 and c.rstrip().endswith(';'):
            start = None
    return out


def gate_random_and_lights(errors, notes):
    flagged, sites_total, functions_with_sites = {}, 0, 0
    upstream = {}
    for path in sorted(SRC.rglob('*')):
        if path.suffix not in ('.cpp', '.inc'):
            continue
        rel = path.relative_to(SRC).as_posix()
        lines = path.read_text(errors='replace').splitlines()
        port, replaced = regions(lines)
        for i, line in enumerate(lines):
            m = re.search(r'\b(DUSK_IF_ELSE|IF_NOT_DUSK)\s*\((.*)', line)
            if m and not port[i] and (RND.search(m.group(2)) or LIGHT.search(m.group(2))):
                upstream[f'{rel}:{m.group(1)}'] = i + 1
        funcs = functions(lines)
        by_name = {}
        for f in funcs:
            by_name.setdefault(f[2].split('::')[-1], []).append(f)
        direct = {}
        for a, b, name in funcs:
            hit = [False, False, False]
            calls = set()
            for k in range(a + 1, b + 1):
                if port[k]:
                    continue
                c = code(lines[k])
                hit[0] |= bool(RND.search(c))
                hit[1] |= bool(LIGHT.search(c))
                hit[2] |= bool(METHOD.search(c))
                calls |= {x for x in re.findall(r'\b(\w+)\s*\(', c) if x not in KEYWORDS}
            direct[(a, name)] = (hit, calls)
        reach = {key: list(v[0]) for key, v in direct.items()}
        changed = True
        while changed:
            changed = False
            for key, (hit, calls) in direct.items():
                for callee in calls:
                    for f in by_name.get(callee, []):
                        other = reach[(f[0], f[2])]
                        for j in range(3):
                            if other[j] and not reach[key][j]:
                                reach[key][j] = True
                                changed = True
        for a, b, name in funcs:
            if port[a]:
                continue  # a function of the port only
            sites = []
            for k in range(a, b + 1):
                c = code(lines[k])
                if port[k] and re.search(r'\b(return|continue|break|goto)\b', c):
                    sites.append(k + 1)
                elif replaced[k] and not lines[k].strip().startswith('#') and not LOG_ONLY.match(c):
                    sites.append(k + 1)
            if not sites:
                continue
            functions_with_sites += 1
            sites_total += len(sites)
            r = reach[(a, name)]
            if any(r):
                kinds = ','.join(k for k, on in zip(('random', 'lights', 'methods'), r) if on)
                flagged[f'{rel}::{name}'] = (kinds, sites)
    for key, (kinds, sites) in sorted(flagged.items()):
        if key not in JUDGED:
            errors.append(f'I-LOGIC-12: unjudged port change in {key} (reaches {kinds}; lines {sites[:6]}): '
                          'check that the original path draws the same random numbers and light slots, then add it to JUDGED')
    for key, line in sorted(upstream.items()):
        if key not in JUDGED:
            errors.append(f'I-LOGIC-12: unjudged upstream change drops a random or light call at {key} line {line}')
    for key in JUDGED:
        if key not in flagged and key not in upstream:
            errors.append(f'I-LOGIC-12: judged entry {key} no longer matches a site: remove it')
    notes.append(f'I-LOGIC-12 gate: {sites_total} port change lines in {functions_with_sites} game functions; '
                 f'{len(flagged)} reach random, light-slot or method calls and {len(upstream)} upstream site(s), all judged')


def gate_methodless_profiles(errors, notes):
    methodless = []
    for path in sorted((SRC / 'd/actor').glob('*.cpp')):
        lines = path.read_text(errors='replace').splitlines()
        port, replaced = regions(lines)
        stack = []
        for i, line in enumerate(lines):
            s = line.strip()
            if re.match(r'#\s*if', s):
                stack.append(not re.match(r'#\s*if\s+DEBUG\b', s))
            elif re.match(r'#\s*else', s) and stack:
                stack[-1] = not stack[-1]
            elif re.match(r'#\s*endif', s) and stack:
                stack.pop()
            elif '/* Actor SubMtd */' in line and all(stack) and re.search(r'\*/\s*NULL\s*,', line):
                block = '\n'.join(lines[max(0, i - 12):i])
                name = re.findall(r'g_profile_(\w+)', block)
                leaf = re.search(r'Leaf SubMtd\s*\*/\s*&g_fopAc_Method\.base', block)
                if not leaf:
                    errors.append(f'I-LOGIC-13: {path.name}: a method-less profile does not use g_fopAc_Method')
                methodless.append(name[-1] if name else path.name)
    actor = (SRC / 'f_op/f_op_actor.cpp').read_text()
    create = actor[actor.index('static int fopAc_Create('):]
    create = create[:create.index('\nBOOL fopEn_enemy_c::initBallModel')]
    refuse = create.find('if (actor->sub_method == NULL) {')
    call = create.find('ret = fpcMtd_Create((process_method_class*)actor->sub_method, actor);')
    if refuse < 0 or call < 0 or refuse > call or 'return cPhs_ERROR_e;' not in create[refuse:call]:
        errors.append('I-LOGIC-13: fopAc_Create no longer refuses a profile without methods before fpcMtd_Create')
    if 'reported++ < 16' not in create[refuse:call]:
        errors.append('I-LOGIC-13: the refusal log is no longer bounded (reported++ < 16)')
    for method in ('fpcMtd_IsDelete', 'fpcMtd_Delete'):
        if f'actor->sub_method != NULL ? {method}((process_method_class*)actor->sub_method, actor) : TRUE' not in actor:
            errors.append(f'I-LOGIC-13: {method} of an actor without methods is not guarded')
    if not re.search(r'if \(ret == cPhs_COMPLEATE_e\) \{\s*fopDwTg_ToDrawQ', create):
        errors.append('I-LOGIC-13: an actor enters the draw queue without a completed creation')
    req = (SRC / 'f_pc/f_pc_create_req.cpp').read_text()
    if not re.search(r'case cPhs_COMPLEATE_e: \{\s*if \(fpcEx_ToExecuteQ\(i_request->process\) == 0\)', req) or \
            req.count('fpcEx_ToExecuteQ') != 1:
        errors.append('I-LOGIC-13: a process enters the execute queue without a completed creation')
    notes.append(f'I-LOGIC-13 gate: {len(methodless)} release profiles without actor methods '
                 f'({", ".join(sorted(methodless))}) are refused before fpcMtd_Create; delete paths guarded; '
                 'execute and draw queues only after a completed creation')


# I-LOGIC-14 judged exceptions: (path under the tree, enclosing function, code line) -> reason.
# Each must match exactly one port-only line; the gate also checks how the function is reached.
NOT_DRAWN_JUDGED = {
    ('Source/src/f_op/f_op_actor.cpp', 'fopAc_LogicOnlyNotDrawnActor', 'fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);'):
        'P63 (logic.txt nodrawtick, off by default): fopAc_Draw\'s own else branch, made on a logic tick that '
        'enters no draw lists with the same condition (Tools/3ds/test_not_drawn_ticks.py), so the next tick reads '
        'the flag of the tick before, as on the GameCube where every tick draws',
}
# Text of a file for the I-LOGIC-14 gate; a test plants extra sites here (path under the tree -> text).
NOT_DRAWN_OVERRIDES = {}


def _gate_text(path):
    rel = path.relative_to(ROOT).as_posix()
    return NOT_DRAWN_OVERRIDES[rel] if rel in NOT_DRAWN_OVERRIDES else path.read_text(errors='replace')


def _judged_not_drawn(errors, texts):
    """Structure around the judged I-LOGIC-14 site: written only in mode 1, reached only under the switch."""
    actor = texts['Source/src/f_op/f_op_actor.cpp']
    lines = actor.splitlines()
    funcs = {name: (a, b) for a, b, name in functions(lines)}
    if 'fopAc_LogicOnlyNotDrawnActor' not in funcs or 'fopAc_LogicOnlyNotDrawn' not in funcs:
        errors.append('I-LOGIC-14: the judged not-drawn pass (fopAc_LogicOnlyNotDrawn, fopAc_LogicOnlyNotDrawnActor) is missing')
        return
    a, b = funcs['fopAc_LogicOnlyNotDrawnActor']
    body = '\n'.join(code(l) for l in lines[a:b + 1])
    guard = body.find('if (!i_write) {')
    write = body.find('fopAcM_OnCondition(actor, fopAcCnd_NODRAW_e);')
    if guard < 0 or write < 0 or guard > write or not re.match(r'\{\s*return;\s*\}', body[guard + len('if (!i_write) '):]):
        errors.append('I-LOGIC-14: the judged write is not behind "if (!i_write) { return; }" (mode 2 must write nothing)')
    a2, b2 = funcs['fopAc_LogicOnlyNotDrawn']
    calls = [i for i, l in enumerate(lines) if re.search(r'\bfopAc_LogicOnlyNotDrawnActor\s*\(', code(l)) and i != a]
    if len(calls) != 1 or not a2 <= calls[0] <= b2 or \
            'fopAc_LogicOnlyNotDrawnActor(i->mpTagData, view, clipper, i_mode == dNativeLogic::On);' not in code(lines[calls[0]]):
        errors.append('I-LOGIC-14: fopAc_LogicOnlyNotDrawnActor is called other than once from fopAc_LogicOnlyNotDrawn with i_mode == On')
    callers = []
    for rel, text in texts.items():
        for i, l in enumerate(text.splitlines()):
            if re.search(r'\bfopAc_LogicOnlyNotDrawn\s*\(', code(l)) and not re.match(r'\s*void\s', code(l)):
                callers.append((rel, i))
    play = texts['Source/src/d/d_s_play.cpp']
    want = ('if (dNativeLogic::config().noDrawTick != dNativeLogic::Off) {\n'
            '            fopAc_LogicOnlyNotDrawn(dNativeLogic::config().noDrawTick);')
    if [rel for rel, _ in callers] != ['Source/src/d/d_s_play.cpp'] or want not in play:
        errors.append(f'I-LOGIC-14: fopAc_LogicOnlyNotDrawn is called other than once from d_s_play.cpp under the nodrawtick switch: {callers}')
    logic = texts['Source/include/d/d_native_logic.h']
    if 'unsigned char noDrawTick = Off;' not in logic:
        errors.append('I-LOGIC-14: logic.txt nodrawtick is no longer off by default')


def gate_not_drawn_flag(errors, notes):
    writes = re.compile(r'(On(Condition|Status)\s*\([^;]*NODRAW|NODRAW_e\s*\)?\s*;?\s*$.*\|=|\|=\s*[^;]*NODRAW|'
                        r'cLib_onBit[^;]*NODRAW)')
    port_lines = 0
    hits = {key: [] for key in NOT_DRAWN_JUDGED}
    texts = {}
    for base in (ROOT / 'Source/src', ROOT / 'Source/include', ROOT / 'Source/platforms/3ds'):
        for path in sorted(base.rglob('*')):
            if path.suffix not in ('.cpp', '.inc', '.h', '.hpp'):
                continue
            rel = path.relative_to(ROOT).as_posix()
            text = _gate_text(path)
            texts[rel] = text
            lines = text.splitlines()
            whole = 'platforms/3ds' in path.as_posix() or path.name.startswith('d_native_')
            port, _ = regions(lines)
            owner = None
            for i, line in enumerate(lines):
                if not (whole or port[i]):
                    continue
                port_lines += 1
                if writes.search(code(line)):
                    if owner is None:
                        owner = {}
                        for a, b, name in functions(lines):
                            for k in range(a, b + 1):
                                owner[k] = name
                    key = (rel, owner.get(i), code(line).strip())
                    if key in NOT_DRAWN_JUDGED:
                        hits[key].append(i + 1)
                        continue
                    errors.append(f'I-LOGIC-14: port code sets a "not drawn" flag: {path.relative_to(ROOT)}:{i + 1}')
    for key, found in hits.items():
        if len(found) != 1:
            errors.append(f'I-LOGIC-14: judged exception {key[0]}::{key[1]} must match exactly one line, matches {found}')
    _judged_not_drawn(errors, texts)
    mng = (SRC / 'f_op/f_op_actor_mng.cpp').read_text()
    for fn in ('bool fopAcM_nativeLodTiny(fopAc_ac_c const* i_actor)', 'u8 fopAcM_nativeLodOpacity(fopAc_ac_c const* i_actor)'):
        if fn not in mng:
            errors.append(f'I-LOGIC-14: the size rule no longer reads the actor through a const pointer ({fn.split("(")[0]})')
    readers = set()
    for base in (ROOT / 'Source/src', ROOT / 'Source/include', ROOT / 'Source/libs'):
        for path in base.rglob('*'):
            if path.suffix in ('.cpp', '.inc', '.h', '.hpp') and 'drawOwnerTiny' in path.read_text(errors='replace'):
                readers.add(path.name)
    allowed = {'m_Do_ext.cpp', 'd_simple_model.cpp', 'f_op_actor.cpp', 'd_native_actor_fade.h', 'd_native_lod.h'}
    if readers - allowed:
        errors.append(f'I-LOGIC-14: the tiny-actor flag is read outside the model entry: {sorted(readers - allowed)}')
    actor = (SRC / 'f_op/f_op_actor.cpp').read_text()
    start = actor.index('fopAcM_OffCondition(actor, fopAcCnd_NODRAW_e);')
    end = actor.index('ret = fpcLf_DrawMethod((leafdraw_method_class DUSK_CONST*)actor->sub_method, actor);', start)
    if re.search(r'\breturn\b', '\n'.join(code(l) for l in actor[start:end].splitlines())):
        errors.append('I-LOGIC-14: a return between clearing NODRAW and the draw method: a tiny actor would skip its draw')
    notes.append(f'I-LOGIC-14 gate: {port_lines} port-only lines set no "not drawn" flag except {len(NOT_DRAWN_JUDGED)} judged '
                 f'(P63 nodrawtick, off by default, mode 1 only, reached only under the switch); the size rule takes a const actor; '
                 f'the tiny flag is read in {len(readers)} files, all on the model-entry path; the draw method always runs')


def body(lines, name):
    for i, line in enumerate(lines):
        if re.match(rf'^\S.*\b{re.escape(name)}\s*\(', line) and not code(line).rstrip().endswith(';'):
            depth, opened = 0, False
            for j in range(i, len(lines)):
                c = code(lines[j])
                depth += c.count('{') - c.count('}')
                opened |= '{' in c
                if opened and depth == 0:
                    return i, j
    return None


def switch_cases(text, loc):
    """{label: case text} of the first switch on `loc` in `text`."""
    m = re.search(rf'switch\s*\(\s*{re.escape(loc)}\s*\)\s*\{{', text)
    if not m:
        return None
    depth, i, cases, label, start = 1, m.end(), {}, None, None
    while depth:
        ch = text[i]
        if ch == '{':
            depth += 1
        elif ch == '}':
            depth -= 1
        elif depth == 1:
            cm = re.match(r'case\s+(\w+)\s*:', text[i:])
            if cm:
                if label is not None:
                    cases[label] = text[start:i]
                label, start = cm.group(1), i + cm.end()
                i += cm.end()
                continue
        i += 1
    if label is not None:
        cases[label] = text[start:i - 1]
    return cases


def gate_insects(errors, notes):
    header = (ROOT / 'Source/include/d/d_insect.h').read_text()
    if 'return location != LOC_AGITHA || ChkGetDemo();' not in header:
        errors.append('I-LOGIC-19: needsParticleDepth no longer skips only Agitha\'s house outside a capture')
    # P40: a skipped peek still takes its slot of the 64-slot queue, with no destination.
    if 'u32* particleDepthDst(u8 location, u32* dst) { return needsParticleDepth(location) ? dst : NULL; }' not in header:
        errors.append('I-LOGIC-19: particleDepthDst no longer gives no destination exactly where needsParticleDepth skips')
    insect = (SRC / 'd/d_insect.cpp').read_text(errors='replace')
    cz = re.search(r'void dInsect_c::CalcZBuffer\(f32 param_0\) \{(.*?)\n\}', insect, re.S)
    if not cz or 'dComIfGd_peekZ(pos_projected.x, pos_projected.y, skipDepth ? NULL : &field_0x578);' not in cz.group(1) or \
            not re.search(r'\n    \}\n    if \(skipDepth\) \{\n        return;\n    \}', cz.group(1)) or \
            cz.group(1).find('if (skipDepth)') < cz.group(1).find('dComIfGd_peekZ(') or \
            re.search(r'\breturn\b', cz.group(1)[:cz.group(1).find('dComIfGd_peekZ(')]):
        errors.append('I-LOGIC-19: dInsect_c::CalcZBuffer no longer peeks (without a destination when skipped) before its skip return')
    # dInsect_c::CalcZBuffer (grasshopper, walking stick, mayfly) skips only in R_SP160 room 3, where
    # their particle function emits nothing: the depth answer (CheckZ) only moves a scale that is read
    # by the emitters behind the room check.
    calc_users = sorted(p for p in SRC.rglob('*.cpp') if p.name != 'd_insect.cpp' and 'CalcZBuffer(' in p.read_text(errors='replace'))
    for path in calc_users:
        lines = path.read_text(errors='replace').splitlines()
        text = '\n'.join(lines)
        setter = re.search(r'void \w+::(\w+_setParticle)\(\) \{', text)
        if not setter:
            errors.append(f'I-LOGIC-19: {path.name}: CalcZBuffer user without a *_setParticle function')
            continue
        ps, pe = body(lines, setter.group(1))
        ptext = '\n'.join(lines[ps:pe + 1])
        for i, line in enumerate(lines):
            if 'CheckZ()' in code(line) and not ps <= i <= pe:
                errors.append(f'I-LOGIC-19: {path.name}:{i + 1}: CheckZ read outside {setter.group(1)}')
        scale = re.search(r'if \(CheckZ\(\)\) \{\s*cLib_chaseF\(&(\w+),', ptext)
        guard = re.search(r'dComIfGp_getStartStageRoomNo\(\) (== 3\) \{\s*return;|!= 3\)\)\) \{)', ptext)
        first_emit = ptext.find('dComIfGp_particle_set(')
        if not scale or not guard or first_emit < 0 or guard.start() > first_emit:
            errors.append(f'I-LOGIC-19: {path.name}: {setter.group(1)} no longer stops before its emitters in R_SP160 room 3')
            continue
        for i, line in enumerate(lines):
            if re.search(rf'\b{scale.group(1)}\b', code(line)) and not ps <= i <= pe and not re.search(rf'{scale.group(1)} = 0\.0f;', line):
                errors.append(f'I-LOGIC-19: {path.name}:{i + 1}: the depth-driven scale {scale.group(1)} is read outside {setter.group(1)}')
    checked = 0
    for name in ('cho', 'ten', 'dan', 'ari', 'kuwagata', 'kabuto', 'katatsumuri', 'kamakiri', 'tombo'):
        path = SRC / f'd/actor/d_a_obj_{name}.cpp'
        lines = path.read_text().splitlines()
        text = '\n'.join(lines)
        loc = re.search(r'needsParticleDepth\((\w+)\)', text).group(1)
        zs, ze = body(lines, 'Z_BufferChk')
        ztext = '\n'.join(lines[zs:ze + 1])
        # P40: the peek (no destination when skipped) comes first, then the needsParticleDepth return; nothing
        # before it returns or writes a member, so the queue slot is taken exactly as in the original.
        skip = re.search(rf'\n    if \(!needsParticleDepth\({loc}\)\) \{{\s*return;\s*\}}', ztext)
        before = ztext[:skip.start()] if skip else ''
        before_code = '\n'.join(code(l) for l in before.splitlines()[1:])
        if not skip or ztext.count('dComIfGd_peekZ(') != 1 or \
                not re.search(rf'dComIfGd_peekZ\([^;]*, particleDepthDst\({loc}, &\w+\)\);', before) or \
                re.search(r'\breturn\b', before_code) or re.search(r'^\s*(m[A-Z]\w*|field_0x\w+)\s*=[^=]', before_code, re.M):
            errors.append(f'I-LOGIC-19: {path.name}: Z_BufferChk does not peek through particleDepthDst before its needsParticleDepth return')
        fields = set(re.findall(r'peekZ\([^;]*&(\w+)\)', ztext))
        fields |= {m for m in re.findall(r'^\s*(\w+)\s*=\s*$', ztext, re.M)}
        fields |= {m for m in re.findall(r'^\s*(m\w+|field_0x\w+)\s*=[^=]', ztext, re.M)}
        fields.discard(loc)
        if len(fields) < 2:
            errors.append(f'I-LOGIC-19: {path.name}: depth fields not found ({sorted(fields)})')
        # Readers of the depth fields outside Z_BufferChk: ParticleSet, and the capture line of Execute.
        es, ee = body(lines, 'Execute')
        etext = '\n'.join(lines[es:ee + 1])
        for i, line in enumerate(lines):
            if zs <= i <= ze:
                continue
            for f in fields:
                if re.search(rf'\b{f}\b', code(line)):
                    ps = body(lines, 'ParticleSet')
                    if ps and ps[0] <= i <= ps[1]:
                        continue
                    if es <= i <= ee and re.match(rf'\s*\w+ = {f} \+ 10000\.0f;', line):
                        continue
                    if es <= i <= ee and re.match(rf'\s*{f} = \w+ \+ 10000\.0f;', line):
                        continue
                    errors.append(f'I-LOGIC-19: {path.name}:{i + 1}: depth value read outside ParticleSet: {line.strip()}')
        demo = re.search(r'if \(ChkGetDemo\(\)( != 0)?\) \{(.*?)return 1;', etext, re.S)
        if not demo or not re.search(r'\w+ = \w+ \+ 10000\.0f;', demo.group(2)) or 'ParticleSet();' not in demo.group(2):
            errors.append(f'I-LOGIC-19: {path.name}: the capture path no longer forces the comparison before ParticleSet')
        cases = switch_cases(etext, loc)
        if cases is None:
            errors.append(f'I-LOGIC-19: {path.name}: no switch on the location in Execute')
            continue
        rest = etext.replace(demo.group(0), '') if demo else etext
        for label, ctext in cases.items():
            if label in ('LOC_AGITHA', '1') and 'ParticleSet()' in ctext:
                errors.append(f'I-LOGIC-19: {path.name}: ParticleSet in Agitha\'s house')
            rest = rest.replace(ctext, '')
        if 'ParticleSet()' in rest:
            errors.append(f'I-LOGIC-19: {path.name}: ParticleSet outside the capture path and the location cases')
        if text.count('ParticleSet()') != etext.count('ParticleSet()') + 1:  # + its definition
            errors.append(f'I-LOGIC-19: {path.name}: ParticleSet called outside Execute')
        if '2' in cases or 'LOC_UNK_2' in cases:
            errors.append(f'I-LOGIC-19: {path.name}: the released location 2 has a case in Execute')
        # Where the location is changed after creation, and from where.
        non_agitha = ''.join(t for l, t in cases.items() if l not in ('LOC_AGITHA', '1'))
        agitha = ''.join(t for l, t in cases.items() if l in ('LOC_AGITHA', '1'))
        for i, line in enumerate(lines):
            if not re.search(rf'\b{loc}\s*(=[^=]|&=|\|=)', code(line)):
                continue
            fn = next((f[2] for f in functions(lines) if f[0] <= i <= f[1]), '?')
            short = fn.split('::')[-1]
            if short == 'create':
                continue
            if short == 'Insect_Release':
                if not re.search(rf'{loc} = 2;', line):
                    errors.append(f'I-LOGIC-19: {path.name}: Insect_Release sets a location other than 2')
                continue
            # callers: only the non-Agitha cases, directly or through FallAction
            callers = [short]
            if short in ('B_MoveAction', 'F_MoveAction'):
                callers.append('FallAction')
            reached_from_agitha = any(re.search(rf'\b{c}\(\)', agitha) for c in callers)
            reached = any(re.search(rf'\b{c}\(\)', non_agitha) for c in callers)
            if reached_from_agitha or not reached:
                errors.append(f'I-LOGIC-19: {path.name}:{i + 1}: {fn} changes the location from a path that may start in Agitha\'s house')
        checked += 1
    notes.append(f'I-LOGIC-19 gate: {checked} insect classes: depth values read only by ParticleSet, which runs in a capture '
                 '(comparison forced) or outside Agitha\'s house; the location leaves Agitha\'s house only to 2 (released); '
                 f'dInsect_c::CalcZBuffer ({len(calc_users)} classes) skips only where their emitters are off (R_SP160 room 3); '
                 'every skipped peek keeps its queue slot (particleDepthDst, no destination)')


def gate_volume_list(errors, notes):
    """I-LOGIC-24 (P41): every change of JKRFileLoader::sVolumeList is followed by JKR_NOTE_VOLUME_LIST_CHANGE, the
    counter the timer digit cache (d_timer.cpp) is keyed by."""
    sites, unnoted = 0, []
    for path in sorted((ROOT / 'Source').rglob('*.cpp')):
        lines = path.read_text(errors='replace').splitlines()
        for i, line in enumerate(lines):
            if re.search(r'(sVolumeList|getVolumeList\(\))\.(prepend|append|insert|remove)\(', code(line)):
                sites += 1
                # The note follows the change on its line, inside the same list lock (I-THR-23), or on the next line.
                rest = code(line).split('(&mFileLoaderLink);', 1)[-1]
                same_line = re.match(r'\s*JKR_NOTE_VOLUME_LIST_CHANGE\(\);', rest)
                if not same_line and (i + 1 >= len(lines) or lines[i + 1].strip() != 'JKR_NOTE_VOLUME_LIST_CHANGE();'):
                    unnoted.append(f'{path.relative_to(ROOT).as_posix()}:{i + 1}')
    if unnoted:
        errors.append(f'I-LOGIC-24: volume list changes without JKR_NOTE_VOLUME_LIST_CHANGE: {unnoted}')
    if sites < 12:
        errors.append(f'I-LOGIC-24: only {sites} volume list changes found (expected the 12 mount/unmount sites)')
    timer = (SRC / 'd/d_timer.cpp').read_text(errors='replace')
    if 'JKRFileLoader::sVolumeListChanges != sNumberVolumesChanges' not in timer or \
            'sNumberVolumesChanges = JKRFileLoader::sVolumeListChanges;' not in timer:
        errors.append('I-LOGIC-24: the timer digit cache is no longer keyed by JKRFileLoader::sVolumeListChanges')
    notes.append(f'I-LOGIC-24 gate: {sites} volume list changes, each followed by JKR_NOTE_VOLUME_LIST_CHANGE; the timer digit '
                 'cache is keyed by the counter')


def gate_blend(errors, notes):
    unguarded = []
    for path in SRC.rglob('*.cpp'):
        t = path.read_text(errors='replace')
        if re.search(r'\bmDoExt_MtxCalcAnmBlendTbl\s*\(', t.replace('mDoExt_MtxCalcAnmBlendTbl::', '')):
            unguarded.append(path.name)
    if unguarded:
        errors.append(f'I-LOGIC-20: the unguarded blend mDoExt_MtxCalcAnmBlendTbl is constructed in {unguarded}')
    ext = (SRC / 'm_Do/m_Do_ext.cpp').read_text()
    if 'if (animation->field_0x1e < jointCount) {' not in ext:
        errors.append('I-LOGIC-20: the full-body blend no longer checks the clip\'s track count')
    notes.append('I-LOGIC-20 gate: only the guarded blend (mDoExt_MtxCalcAnmBlendTblOld) is constructed')


def main():
    errors, notes = [], []
    gate_random_and_lights(errors, notes)
    gate_methodless_profiles(errors, notes)
    gate_not_drawn_flag(errors, notes)
    gate_insects(errors, notes)
    gate_volume_list(errors, notes)
    gate_blend(errors, notes)
    for n in notes:
        print(n)
    for e in errors:
        print('FAIL ' + e)
    print(f'check_logic_rows: {len(errors)} failures')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
