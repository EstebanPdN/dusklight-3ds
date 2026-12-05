#!/usr/bin/env python3
"""Build gate for I-HUD-2 (docs/INVARIANTS.md): glyph halos drawn as one run equal the per-glyph draw.

The item-get window (d_msg_scrn_item.cpp) and the talk window draw a halo screen once per glyph.
On 3DS, when dMsgScrnLight_c::canGroupGlyphs() holds, the glyphs are one run: every glyph but the
last draws only the pane tree (GlyphPass::continueRun: no setup2D before it, no J2DScreen closing
state after it); the last is drawn standalone (glowLineEnd on) or as finishRun (off). The per-glyph draw (standalone) is
setup2D, the pane tree, the closing state, for every glyph.

Argument (what this gate keeps true in the sources):
  1. Both callers call setup2D() before the loop, draw nothing else inside it, and give the last
     glyph finishRun, so a run starts from setup2D's state and ends with the closing state.
  2. drawGlyph/drawCommon differ from the original draw/drawCommon only by skipping setup2D for
     a run and drawing J2DPane::draw(0, 0, graf, false, true) instead of J2DScreen::draw; with
     canGroupGlyphs (no scissor, a transparent screen whose drawSelf draws nothing, one PAN2 root
     with one PIC2 picture and nothing else) J2DScreen::draw runs exactly that pane-tree call
     before its closing state. A glyph whose picture is not drawn (alpha-culled, hidden) sets
     nothing in either way; the next glyph that draws sets again everything it reads (3).
  3. Before glyph k > 0 the GX state of the two ways differs only in fields that setup2D or the
     closing state set. A field setup2D sets holds setup2D's value in both ways unless the pane
     tree sets it, and then the pane tree of glyph k sets it again (same pane, same material, same
     code). So only fields the closing state sets and setup2D does not can differ, and each of
     them must be set by the picture's draw itself before its quad: by J2DPictureEx::drawSelf, or
     unconditionally by every TEV block's setGX (createTevBlock makes only TEV blocks 1, 2, 4, 8
     and 16). The gate computes that difference from the sources and checks the coverage.
  4. The end state: the last glyph is drawn standalone (glowLineEnd, on by default), so the line
     ends with the closing state after setup2D and the last pane tree, as per glyph. (With
     finishRun instead, an alpha-culled last letter draws nothing and the line ends with the
     previous letter's material state: the counterexample tests/glyph_halo_property_test.cpp
     found, 2026-12-03.)
What it does not cover: the J2D material memo (nativeMaterialSetGX, I-HUD-8) issuing the same
fields as the setters, and the retained-screen replay of a standalone draw (I-HUD-6).
"""
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
# --root DIR: check a copy of the tree (the runner's planted mutants).
if len(sys.argv) == 3 and sys.argv[1] == '--root':
    ROOT = Path(sys.argv[2]).resolve()
SRC = ROOT / 'Source'
FILES = {
    'item': SRC / 'src/d/d_msg_scrn_item.cpp',
    'talk': SRC / 'src/d/d_msg_scrn_talk.cpp',
    'light': SRC / 'src/d/d_msg_scrn_light.cpp',
    'screen': SRC / 'libs/JSystem/src/J2DGraph/J2DScreen.cpp',
    'graf': SRC / 'libs/JSystem/src/J2DGraph/J2DGrafContext.cpp',
    'blocks': SRC / 'libs/JSystem/src/J2DGraph/J2DMatBlock.cpp',
    'material': SRC / 'libs/JSystem/src/J2DGraph/J2DMaterial.cpp',
    'pictureEx': SRC / 'libs/JSystem/src/J2DGraph/J2DPictureEx.cpp',
}
GX_CALL = re.compile(r'\b(GX[A-Z]\w*)\s*\(')


def body(text, signature):
    """The text of the function whose definition starts with `signature`, braces matched."""
    start = text.find(signature)
    if start < 0:
        raise SystemExit(f'hud glyph runs: missing {signature!r}')
    open_brace = text.index('{', start)
    depth = 0
    for i in range(open_brace, len(text)):
        if text[i] == '{':
            depth += 1
        elif text[i] == '}':
            depth -= 1
            if depth == 0:
                return text[open_brace + 1:i]
    raise SystemExit(f'hud glyph runs: unbalanced {signature!r}')


def preprocess(text, target_3ds):
    """Keeps the branches of `#if defined(DUSK_TARGET_3DS)` / `#else` / `#endif` for one build."""
    out, stack = [], []
    for line in text.splitlines():
        s = line.strip()
        if s.startswith('#if'):
            stack.append(('3ds' if 'DUSK_TARGET_3DS' in s and '!' not in s else 'other', True))
            if stack[-1][0] == '3ds':
                stack[-1] = ('3ds', target_3ds)
            continue
        if s.startswith('#else'):
            kind, keep = stack[-1]
            stack[-1] = (kind, not keep if kind == '3ds' else keep)
            continue
        if s.startswith('#endif'):
            stack.pop()
            continue
        if all(keep for _, keep in stack):
            out.append(line)
    return '\n'.join(out)


def squash(text):
    return re.sub(r'\s+', ' ', re.sub(r'//[^\n]*', '', text)).strip()


def setters(code):
    """(name, first argument) of each top-level GX setter call; a loop index argument becomes '*'.
    Calls under an `if` (a guarded statement or block) are skipped: only unconditional ones count."""
    calls, depth_if = [], 0
    lines = [l for l in code.splitlines() if not l.strip().startswith('#')]
    guarded_next = False
    block_stack = []
    for line in lines:
        s = re.sub(r'//.*', '', line).strip()
        if not s:
            continue
        conditional = guarded_next or any(block_stack)
        guarded_next = False
        if re.match(r'(if|else)\b', s) or s.startswith('} else'):
            if s.endswith('{'):
                block_stack.append(True)
            else:
                guarded_next = True
            continue
        if s.endswith('{'):
            block_stack.append(conditional)
            if s.startswith('for') and conditional is False:
                pass
            continue
        if s.startswith('}'):
            if block_stack:
                block_stack.pop()
            continue
        if conditional:
            continue
        for m in GX_CALL.finditer(s):
            args, depth, first = s[m.end():], 0, ''
            for ch in args:
                if ch == '(':
                    depth += 1
                elif ch == ')':
                    if depth == 0:
                        break
                    depth -= 1
                elif ch == ',' and depth == 0:
                    break
                first += ch
            first = first.strip()
            first = re.sub(r'^\(\w+\)\s*', '', first)
            first = re.sub(r'^\w+\((\w+)\)$', r'\1', first)
            if first in ('i', 'u8(i)'):
                first = '*'
            calls.append((m.group(1), first))
    return calls


def main():
    texts = {k: p.read_text() for k, p in FILES.items()}
    checks, problems = [], []

    def check(ok, what):
        checks.append(what)
        if not ok:
            problems.append(what)

    # 1. The callers.
    for name, signature in (('item', 'void dMsgScrnItem_c::drawSelf()'), ('talk', 'void dMsgScrnTalk_c::drawSelf()')):
        code = preprocess(body(texts[name], signature), True)
        flat = squash(code)
        loop = flat.find('for (int i = 0; i < *pLen;')
        setup = flat.find('->setup2D();')
        check(0 <= setup < loop, f'{name}: setup2D before the glyph loop')
        between = flat[setup:loop]
        check(not GX_CALL.search(between) and 'draw' not in between.replace('setup2D', ''),
              f'{name}: nothing drawn between setup2D and the loop')
        check('const bool groupHalos = mpLight_c->canGroupGlyphs();' in flat, f'{name}: runs only when canGroupGlyphs')
        # Every glyph but the last continues the run; the last is drawn as the original draws it
        # (setup2D, then the whole screen) while glowLineEnd is on (its default, checked by
        # hud_rows_property_test.cpp). finishRun for the last glyph (glowLineEnd off) is the known
        # counterexample of P17: with the last letter alpha-culled the line ends with the
        # previous letter's state instead of setup2D's.
        check('if (groupHalos) { pass = i + 1 != *pLen ? GlyphPass::continueRun : '
              'dusk::native::features::on(dusk::native::features::Id::glowLineEnd) ? GlyphPass::standalone : GlyphPass::finishRun; }'
              in flat, f'{name}: every glyph but the last continues the run, the last is standalone (glowLineEnd)')
        check(flat.count('drawGlyph(') == 1, f'{name}: one drawGlyph call in the loop')
    # 2. drawGlyph/drawCommon against the original draw/drawCommon.
    light = texts['light']
    can = squash(body(light, 'bool dMsgScrnLight_c::canGroupGlyphs() const'))
    for part in ('!mpScreen->mScissor', 'mpScreen->mColor.a == 0', "root->getKind() == 'PAN2'", '!root->getNextChildPane()',
                 'root->getFirstChildPane() == picture', "picture->getKind() == 'PIC2'", '!picture->getNextChildPane()',
                 '!picture->getFirstChildPane()'):
        check(part in can, f'canGroupGlyphs requires {part}')
    common_signature = '#if defined(DUSK_TARGET_3DS)\nvoid dMsgScrnLight_c::drawCommon('
    start = light.index(common_signature)
    end = light.index('\n}\n', start) + 3
    common = light[start:end]
    port = squash(preprocess(common, True))
    original = squash(preprocess(common, False))
    reduced = port.replace(', GlyphPass pass)', ')') \
        .replace('if (pass == GlyphPass::standalone) { graf_ctx->setup2D(); }', 'graf_ctx->setup2D();') \
        .replace('if (pass == GlyphPass::continueRun) { mpScreen->J2DPane::draw(0.0f, 0.0f, graf_ctx, false, true); } else ', '')
    if reduced != original:
        print('port (reduced):', reduced)
        print('original:      ', original)
    check(reduced == original, 'drawCommon differs from the original only by the run (setup2D skipped, pane tree only)')
    glyph_start = light.index('void dMsgScrnLight_c::draw(f32* i_anmFrame, f32 i_posX, f32 i_posY, f32 i_scaleX, f32 i_scaleY,\n                           f32 i_alpha, u8 i_colorType) {')
    glyph_end = light.index('\n}\n', glyph_start) + 3
    glyph = light[glyph_start:glyph_end]
    port = squash(preprocess(glyph, True))
    original = squash(preprocess(glyph, False))
    check('drawGlyph(i_anmFrame, i_posX, i_posY, i_scaleX, i_scaleY, i_alpha, i_colorType, GlyphPass::standalone); }' in port,
          'draw() is drawGlyph(..., standalone)')
    tail = port.split('GlyphPass pass) {', 1)[1] if 'GlyphPass pass) {' in port else ''
    check(tail.replace('drawCommon(i_posX, i_posY, i_scaleX, i_scaleY, i_alpha, pass);', 'drawCommon(i_posX, i_posY, i_scaleX, i_scaleY, i_alpha);')
          == original.split('u8 i_colorType) {', 1)[1], 'drawGlyph is the original draw with the pass handed to drawCommon')
    # J2DScreen::draw: the pane tree as a run draws it, then the closing state.
    screen = body(texts['screen'], 'void J2DScreen::draw(f32 x, f32 y, J2DGrafContext const* grafCtx)')
    flat = squash(preprocess(screen, True))
    check('if (grafCtx != NULL) { J2DPane::draw(x, y, grafCtx, mScissor, true); }' in flat,
          'J2DScreen::draw draws its tree as J2DPane::draw(x, y, graf, mScissor, true)')
    closing_code = screen[screen.rindex('if (mScissor) {'):]
    closing = setters(closing_code)
    # 3. The fields the closing state sets and setup2D does not.
    setup = setters(body(texts['graf'], 'void J2DGrafContext::setup2D()'))
    setup_keys = set(setup)
    gaps = sorted({c for c in closing if c not in setup_keys and c[0] != 'GXSetScissor'})
    # What every halo picture draw sets before its quad.
    picture = body(texts['pictureEx'], 'void J2DPictureEx::drawSelf(f32 param_0, f32 param_1, f32 (*param_2)[3][4])')
    picture = picture.split('drawFullSet(', 1)[0]
    covered = set(setters(picture.replace('if (mMaterial != NULL) {', '{')))
    blocks = texts['blocks']
    per_block = []
    for n in (1, 2, 4, 8, 16):
        per_block.append(set(setters(body(blocks, f'void J2DTevBlock{n}::setGX()'))))
    every_tev = set.intersection(*per_block)
    covered |= every_tev
    created = squash(body(texts['material'], 'J2DTevBlock* J2DMaterial::createTevBlock(int block_type, bool noAlign)'))
    kinds = set(re.findall(r'JKR_NEW (J2D\w+)\(', created))
    check(kinds == {f'J2DTevBlock{n}' for n in (1, 2, 4, 8, 16)}, f'createTevBlock makes only TEV blocks 1, 2, 4, 8, 16 ({sorted(kinds)})')
    check(bool(gaps), 'the closing state sets something setup2D does not (else the gate checks nothing)')
    for gap in gaps:
        check(gap in covered, f'{gap[0]}({gap[1]}) of the closing state is set again by every halo picture draw')
    if problems:
        for p in problems:
            print('COUNTEREXAMPLE I-HUD-2', p)
        print(f'hud glyph runs: FAIL: {len(problems)} of {len(checks)} checks')
        return 1
    print(f'hud glyph runs: pass: {len(checks)} checks; closing state minus setup2D = '
          f'{", ".join(f"{n}({a})" for n, a in gaps)}, each set by every TEV block or the picture draw; '
          f'{len(closing)} closing setters, {len(setup)} setup2D setters, {len(every_tev)} setters common to every TEV block')
    return 0


if __name__ == '__main__':
    sys.exit(main())
