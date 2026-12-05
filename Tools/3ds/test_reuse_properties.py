#!/usr/bin/env python3
"""Host property tests of the reuse rules: the collision reuse of dBgS_Acch::CrrPos (crrskip/crrall,
item P10) and the kept shadow floor searches (realPolygonCheck, item P07); runtime/collision_reuse.hpp
and runtime/shadow_reuse.hpp, which the game calls. Built with ASan/UBSan into a temporary directory;
no ARM, console or emulator execution."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]
TESTS = ROOT / 'Source/platforms/3ds/tests'
# -ffp-contract=off: the ARM11 VFPv2 has no fused multiply-add, so neither may the host.
FLAGS = ['-std=c++20', '-O1', '-g', '-ffp-contract=off', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         '-Wall', '-Wextra', '-Werror']
CASES = {
    'collision_reuse_property_test': {
        'include': [],
        # I-CRR-W must stay at 0 stale hits; the I-CRR-S negative control (old key) must find some.
        'summary': re.compile(r'^collision reuse properties: (\d+) cases .*, 0 counterexamples; clock restart '
                              r'\(I-CRR-W\): 0 stale hits .*; wall scan mark \(I-CRR-S\): negative control '
                              r'\(old key, column only\) [1-9]\d* stale hits in \d+ cases and [1-9]\d* in the scenario$',
                              re.M),
    },
    'shadow_reuse_property_test': {
        'include': ['-I' + str(ROOT / 'Source/extern/aurora/include')],
        'summary': re.compile(r'^shadow reuse properties: (\d+) input pairs .*, 0 counterexamples; ', re.M),
    },
}


# P34 (I-CRR-S): dBgS_NativeWallScanMark must repeat the wall scan's gate of dBgS::WallCorrect and
# WallCorrectSort word for word, and CrrPos must key a stored call on the mark.
SCAN_CONDITIONS = (
    'elm->ChkUsed() && elm->m_bgw_base_ptr->ChkPriority(i) && !DUSK_BG_NOT_READY(j, elm->m_bgw_base_ptr)',
    '!pacch->ChkSameActorPid(elm->m_actor_id)',
    '!pacch->ChkMoveBGOnly() || (pbgw->ChkMoveBg() && !pbgw->ChkLock())',
)


def function_body(text, signature):
    """From the signature to the function's closing brace at column 0 (brace counting would trip on the
    #if/#else loop heads of the scans)."""
    start = text.index(signature)
    return text[start:text.index('\n}\n', start) + 2]


def scan_mark_gate():
    """Returns (problems, line)."""
    squash = lambda s: re.sub(r'\s+', ' ', s)
    bgs = (ROOT / 'Source/src/d/d_bg_s.cpp').read_text()
    acch = (ROOT / 'Source/src/d/d_bg_s_acch.cpp').read_text()
    problems = []
    bodies = {name: squash(function_body(bgs, name)) for name in
              ('void dBgS::WallCorrect(dBgS_Acch* pacch)', 'void dBgS::WallCorrectSort(dBgS_Acch* pacch)',
               'dBgS_NativeScanMark dBgS_NativeWallScanMark(')}
    for name, body in bodies.items():
        for condition in SCAN_CONDITIONS:
            if squash(condition) not in body:
                problems.append(f'COUNTEREXAMPLE I-CRR-S gate: {name} lacks the scan condition {condition!r}')
    for name in ('void dBgS::WallCorrect(dBgS_Acch* pacch)', 'void dBgS::WallCorrectSort(dBgS_Acch* pacch)'):
        if 'pacch->SetNowActorInfo(j, elm->m_bgw_base_ptr, elm->m_actor_id);' not in bodies[name]:
            problems.append(f'COUNTEREXAMPLE I-CRR-S gate: {name} no longer sets the actor info of every visited slot')
    crr = squash(function_body(acch, 'void dBgS_Acch::CrrPos(dBgS& bgs) {\n    unsigned mode'))
    for needed in ('dBgS_NativeWallScanMark(bgs, *this, !(m_flags & FLAG_WALL_NONE))',
                   'e->scan.slot != scanNow.slot || e->scan.object != scanNow.object || e->scan.actor != scanNow.actor',
                   'store->scan = scanNow;'):
        if needed not in crr:
            problems.append(f'COUNTEREXAMPLE I-CRR-S gate: CrrPos lacks {needed!r}')
    line = (f'collision reuse scan-mark gate: {"FAIL" if problems else "pass"}: {len(SCAN_CONDITIONS)} conditions '
            f'identical in WallCorrect, WallCorrectSort and dBgS_NativeWallScanMark; CrrPos keys stored calls on the mark')
    return problems, line


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--seeds', type=int, default=None, help='seeds per test (default: each test\'s own)')
    args = parser.parse_args()
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    problems, gate_line = scan_mark_gate()
    output, failed = problems + [gate_line], bool(problems)
    with tempfile.TemporaryDirectory(prefix='reuse-properties-') as work:
        for name, case in CASES.items():
            exe = Path(work) / name
            subprocess.run(['clang++', *FLAGS, *case['include'], str(TESTS / (name + '.cpp')), '-o', str(exe)],
                           cwd=ROOT, check=True)
            argv = [str(exe)] + ([str(args.seeds)] if args.seeds else [])
            ran = subprocess.run(argv, cwd=ROOT, capture_output=True, text=True, env=env, timeout=600)
            lines = (ran.stdout + ran.stderr).strip().splitlines()
            output += lines
            if ran.returncode != 0 or not case['summary'].search(ran.stdout):
                failed = True
    print(json.dumps({'status': 'fail' if failed else 'pass', 'origin': 'host synthetic', 'output': output},
                     indent=2))
    raise SystemExit(1 if failed else 0)


if __name__ == '__main__':
    main()
