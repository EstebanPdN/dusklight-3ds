#!/usr/bin/env python3
"""Host checks of the HUD rows of docs/INVARIANTS.md (I-HUD-2, 4, 6, 12, 13; protocol item P25).

- I-HUD-2: build gate Tools/3ds/check_hud_glyph_runs.py, and three planted mutants it must refuse.
- I-HUD-4: hud_rows_tape_test.cpp runs the text of runtime/hud_tape_ctru.cpp (copied here without
  its includes) against stubs and an oracle; eleven planted mutants of that text must fail (five of
  them the parts of the P38 promise, one the P37 bank words).
- I-HUD-6: hud_rows_bank_test.cpp runs the real CommandProcessor (gx_commands.cpp): a replay's
  bank against a fresh draw's. P42 keyed rule exact; the old rule, the key without XF tracking and
  the tracking without the key must still differ (negative controls); nine planted mutants of the
  key and the tracking must fail.
- I-HUD-12: hud_rows_property_test.cpp runs the two widescreen blocks of J2DPane::draw (copied
  here); built with the desktop restore it must find the drift.
- I-HUD-13: same file, features::text() and maskText() against a reference.
"""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
BUILD = ROOT / 'Build/3ds-host-contracts/hud-rows'
NATIVE = ROOT / 'Source/platforms/3ds'
AURORA = ROOT / 'Source/extern/aurora'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer',
         '-Wall', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1', 'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def compile_(sources, out, extra=()):
    subprocess.run(['clang++', *FLAGS, *extra, *map(str, sources), '-o', str(out)], cwd=ROOT, check=True)


def run(exe, *args, expect_fail=False):
    result = subprocess.run([str(exe), *map(str, args)], cwd=ROOT, env=ENV, capture_output=True, text=True, timeout=600)
    if expect_fail:
        if result.returncode == 0:
            raise SystemExit(f'{exe.name}: a planted mutant passed:\n{result.stdout}')
        return result.stdout
    if result.returncode:
        print(result.stdout + result.stderr, end='')
        result.check_returncode()
    return result.stdout


def summary(text):
    lines = [l for l in text.strip().splitlines() if l and not l.startswith(('KNOWN', 'COUNTEREXAMPLE'))]
    return lines[-1] if lines else ''


def hud_tape(results):
    source = (NATIVE / 'runtime/hud_tape_ctru.cpp').read_text()
    stripped = '\n'.join(l for l in source.splitlines() if not l.startswith('#include'))
    (BUILD / 'hud_tape_extracted.inc').write_text(stripped + '\n')
    exe = BUILD / 'hud-tape-test'
    compile_([NATIVE / 'tests/hud_rows_tape_test.cpp'], exe, ['-I' + str(BUILD)])
    results.append(summary(run(exe, 1000)))
    # Planted mutants of the shipped text: each must be caught.
    mutants = {
        'a retired image the tape reads is ignored': ('if(!logged||visit.hit)', 'if(!logged)'),
        # (sameSurroundings' own pool check is not a mutant here: pools restart only at a frame
        # begin, where pinHudTapeImages has already dropped or re-keyed the tape.)
        'pools restart kept at the frame begin without own geometry': ('if(!tape.ownGeometry){drop();++poolDrops;return;}', ''),
        'a copy inside the pass is not refused': ('gxCopySerial!=recording.copySerial||', ''),
        'a release with unknown images is ignored': ('(tape.imagesKnown&&!tape.images.mayRead(at))', '(!tape.images.mayRead(at))'),
        'the target change of a kept tape is ignored': ('if(tape.target!=activeFramebuffer()||', 'if('),
        # P38: each part of the promise.
        'a queued replay without a promise (the Alpha 25 rule)':
            ('bool replay=true;\n        if(keep){', 'bool replay=true;\n        if(false&&keep){'),
        'no retire-log check at the frame begin': ('if(!storageStill(nullptr)){drop();++frameBeginStorageDrops;return;}', ''),
        'a storage given up does not withdraw the promise':
            ('tape.images.mayRead(osConvertVirtToPhys(data))))withdrawPromise();', 'tape.images.mayRead(osConvertVirtToPhys(data))))(void)0;'),
        'a replay on a promise does not reclaim the command buffer': ('if(!runTape(promised))', 'if(!runTape(false))'),
        # P37: a replay leaves the game thread's bank where a drawn pass leaves it.
        'a replay does not apply the pass\'s bank words': ('else if(result==2)hudBankReplay(', 'else if(result==-2)hudBankReplay('),
        'a taken promise does not hold its storages': ('return data&&promiseState.load(std::memory_order_acquire)==promiseTaken&&',
                                                       'return false&&data&&promiseState.load(std::memory_order_acquire)==promiseTaken&&'),
    }
    caught = 0
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        for name, (old, new) in mutants.items():
            if old not in stripped:
                raise SystemExit(f'I-HUD-4 mutant {name!r}: text not found (hud_tape_ctru.cpp changed: update the mutant)')
            (Path(temp) / 'hud_tape_extracted.inc').write_text(stripped.replace(old, new, 1) + '\n')
            mutant = Path(temp) / 'mutant'
            compile_([NATIVE / 'tests/hud_rows_tape_test.cpp'], mutant, ['-I' + temp])
            run(mutant, 200, expect_fail=True)
            caught += 1
    results.append(f'I-HUD-4 mutants: {caught} of {len(mutants)} planted changes of hud_tape_ctru.cpp caught')


def pane_blocks():
    lines = (ROOT / 'Source/libs/JSystem/src/J2DGraph/J2DPane.cpp').read_text().splitlines()
    first = next(i for i, l in enumerate(lines) if 'parent->mGlobalBounds.i.x - parent->mBounds.i.x' in l) + 1
    last = next(i for i in range(first, len(lines)) if lines[i].strip() == 'if (param_4) {')
    child = lines[first:last]
    start = next(i for i, l in enumerate(lines) if l.strip() == 'f32 f25 = mScaleX;')
    while lines[start].strip() != '#if !PLATFORM_GCN':
        start -= 1
    end = next(i for i in range(start, len(lines)) if lines[i].strip() == 'mTranslateX = f24;')
    end = next(i for i in range(end, len(lines)) if lines[i].strip() == '#endif')
    root = lines[start:end + 1]
    if 'MTXConcat(parent->mGlobalMtx, mPositionMtx, mGlobalMtx);' not in '\n'.join(child) or 'makeMatrix(' not in '\n'.join(root):
        raise SystemExit('I-HUD-12: the widescreen blocks of J2DPane::draw moved (update test_hud_rows.py)')
    (BUILD / 'j2d_pane_widescreen_child.inc').write_text('\n'.join(child) + '\n')
    (BUILD / 'j2d_pane_widescreen_root.inc').write_text('\n'.join(root) + '\n')


def pane_and_text(results):
    pane_blocks()
    common = ['-I' + str(BUILD), '-DPLATFORM_GCN=0', '-Wno-multichar', '-Wno-unused-variable']
    exe = BUILD / 'hud-property-test'
    compile_([NATIVE / 'tests/hud_rows_property_test.cpp'], exe, [*common, '-DDUSK_TARGET_3DS=1'])
    results.append(summary(run(exe, 20000)))
    desktop = BUILD / 'hud-property-desktop'
    compile_([NATIVE / 'tests/hud_rows_property_test.cpp'], desktop, [*common, '-DHUD12_EXPECT_DRIFT=1', '-Wno-unused-function'])
    results.append(summary(run(desktop, 2000)))


# P42 (I-HUD-6): planted changes of gx_commands.cpp's key and XF tracking; each must fail.
BANK_MUTANTS = {
    'the key is constant (the old rule: found on the fingerprint alone)':
        ('std::uint64_t screenBankKey(const CommandRegisters& r){', 'std::uint64_t screenBankKey(const CommandRegisters& r){return 0;'),
    'collectChanges leaves out tracked XF words that kept their value':
        ('||(written&&(*written)[at])', '||(written&&(*written)[at]&&!after.xfValid[at])'),
    'XF runs are not tracked': (('noteXfWrites(address,count); // P42: every XF run', ' // '),
                                ('    noteXfWrites(address,u32(values.size()));\n', '\n')),
    'the key leaves out the CP words outside the state hash':
        ('for(unsigned reg=0;reg<256;++reg)if(!cpHashed(reg))mix(', 'for(unsigned reg=0;reg<0;++reg)if(!cpHashed(reg))mix('),
    'the key leaves out the XF registers outside the state hash':
        ('for(unsigned at=0x1000;at<0x1058;++at)if(!xfHashed(at))mix(', 'for(unsigned at=0x1000;at<0x1000;++at)if(!xfHashed(at))mix('),
    'the key leaves out the hashed XF registers': ('mix(h.cp);mix(h.xf);', 'mix(h.cp);'),
    'the key leaves out BP 0xe0-0xf2': ('for(unsigned reg=0xe0;reg<=0xf2;++reg)mix(', 'for(unsigned reg=0xe0;reg<0xe0;++reg)mix('),
    'the key leaves out the TEV colour latches':
        ('for(unsigned bit=0;bit<16;++bit)mix(r.tevColorValid', 'for(unsigned bit=0;bit<0;++bit)mix(r.tevColorValid'),
    'the key leaves out the matrix indices':
        ('for(unsigned slot=0;slot<2;++slot)mix(r.matrixIndexValid', 'for(unsigned slot=0;slot<0;++slot)mix(r.matrixIndexValid'),
}


def bank(results):
    exe = BUILD / 'hud-bank-test'
    others = [NATIVE / 'runtime/gx_vertex_decode.cpp', NATIVE / 'runtime/gd_native.cpp', AURORA / 'lib/dolphin/gd/GDGeometry.cpp',
              AURORA / 'lib/gx/dl.cpp', AURORA / 'lib/gx/attr_fmt.cpp']
    extra = ['-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-I' + str(AURORA / 'include'), '-I' + str(NATIVE / 'runtime'), '-Wextra',
             '-Wno-switch']
    compile_([NATIVE / 'tests/hud_rows_bank_test.cpp', NATIVE / 'runtime/gx_commands.cpp', *others], exe, extra)
    results.append(summary(run(exe, 4000)))
    source = (NATIVE / 'runtime/gx_commands.cpp').read_text()
    caught = 0
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        for name, change in BANK_MUTANTS.items():
            text = source
            for old, new in (change if isinstance(change[0], tuple) else (change,)):
                if text.count(old) != 1:
                    raise SystemExit(f'I-HUD-6 mutant {name!r}: text not found once (gx_commands.cpp changed: update the mutant)')
                text = text.replace(old, new, 1)
            mutated = Path(temp) / 'gx_commands.cpp'
            mutated.write_text(text)
            mutant = Path(temp) / 'mutant'
            compile_([NATIVE / 'tests/hud_rows_bank_test.cpp', mutated, *others], mutant, extra)
            run(mutant, 4000, expect_fail=True)
            caught += 1
    results.append(f'I-HUD-6 mutants: {caught} of {len(BANK_MUTANTS)} planted changes of the P42 key and XF tracking caught')


def glyph_runs(results):
    gate = ROOT / 'Tools/3ds/check_hud_glyph_runs.py'
    passed = subprocess.run([sys.executable, '-I', str(gate)], cwd=ROOT, capture_output=True, text=True)
    if passed.returncode:
        print(passed.stdout + passed.stderr, end='')
        passed.check_returncode()
    results.append(passed.stdout.strip().splitlines()[-1])
    files = ['src/d/d_msg_scrn_item.cpp', 'src/d/d_msg_scrn_talk.cpp', 'src/d/d_msg_scrn_light.cpp',
             'libs/JSystem/src/J2DGraph/J2DScreen.cpp', 'libs/JSystem/src/J2DGraph/J2DGrafContext.cpp',
             'libs/JSystem/src/J2DGraph/J2DMatBlock.cpp', 'libs/JSystem/src/J2DGraph/J2DMaterial.cpp',
             'libs/JSystem/src/J2DGraph/J2DPictureEx.cpp']
    swap_loop = ('    for (int i = 0; i < 4; i++) {\n        GXSetTevSwapModeTable(')
    mutants = {
        'TEV block 4 without its swap tables': ('libs/JSystem/src/J2DGraph/J2DMatBlock.cpp', 'void J2DTevBlock4::setGX() {', swap_loop,
                                                '    if (mTevStageNum > 1) for (int i = 0; i < 4; i++) {\n        GXSetTevSwapModeTable('),
        'item window without setup2D': ('src/d/d_msg_scrn_item.cpp', None, '    grafContext->setup2D();\n', '\n'),
        'last glyph finishes the run with glowLineEnd on': ('src/d/d_msg_scrn_item.cpp', None, '? GlyphPass::standalone', '? GlyphPass::finishRun'),
    }
    caught = 0
    with tempfile.TemporaryDirectory(dir=BUILD) as temp:
        for name, (file, anchor, old, new) in mutants.items():
            copy = Path(temp) / name.replace(' ', '-')
            for f in files:
                (copy / 'Source' / f).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy(ROOT / 'Source' / f, copy / 'Source' / f)
            target = copy / 'Source' / file
            text = target.read_text()
            at = text.index(anchor) if anchor else 0
            hit = text.index(old, at)
            target.write_text(text[:hit] + new + text[hit + len(old):])
            result = subprocess.run([sys.executable, '-I', str(gate), '--root', str(copy)], capture_output=True, text=True)
            if result.returncode == 0:
                raise SystemExit(f'I-HUD-2 gate passed a planted mutant: {name}\n{result.stdout}')
            caught += 1
    results.append(f'I-HUD-2 mutants: {caught} of {len(mutants)} planted changes refused by the gate')


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    results = []
    glyph_runs(results)
    hud_tape(results)
    bank(results)
    pane_and_text(results)
    print(json.dumps({'status': 'pass', 'origin': 'host synthetic (real hud_tape_ctru.cpp, gx_commands.cpp, J2DPane.cpp text)',
                      'output': results}, indent=2))


if __name__ == '__main__':
    main()
