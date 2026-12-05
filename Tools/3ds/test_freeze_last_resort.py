#!/usr/bin/env python3
"""Host proof of P65 (invariant I-TEST-18): a stalled forge.test run always returns to the receiver.

The New 3DS stayed silent for 8 hours (2026-12-04) after a lock-order deadlock
between game threads (P61): neither the freeze guard's report (which waits on
stdout, the log lock, newlib's malloc/sfp locks inside ft_abort, libctru's APT
lock and APT event-thread join inside aptExit) nor the exit path (joins of
stuck workers, freezeGuardStop's join of a stuck guard, aptExit) is bounded.
The fix arms a pre-created last-resort thread when the report begins (25 s),
when the exit begins (50 s), at the job's limit (+30 s) and at once on a
shutdown failure; it leaves with kernel and service IPC calls only.

This runner:
  1. checks that the model's constants and report() order are the source's
     (freeze_guard_ctru.cpp, main.cpp nativeLogTail): a change to either
     fails here until the model follows;
  2. extracts the exit path from the source (runOriginalGame after the frame
     loop, then main() up to `return gameResult;`), one step per statement;
  3. builds and runs Source/platforms/3ds/tests/freeze_last_resort_property_test.cpp
     (real threads, the real last_resort.hpp, fixed seeds): a resource held
     forever at every step of report(), every exit step never returning
     (plain or holding a resource), the port's job watchdog blocked, healthy
     exits. Fixed code: the receiver within the bound every time. Today's
     code (negative control): silent for good exactly where the analysis
     says;
  4. runs the source gate check_freeze_last_resort.py with --self-test
     (planted logText/printf/malloc/LightLock_Lock/aptExit/... calls refused).

  python3 -I Tools/3ds/test_freeze_last_resort.py [--seeds 2] [--ms 10]

Prints one JSON result; exits 1 when anything fails.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
TEST = NATIVE / 'tests/freeze_last_resort_property_test.cpp'
sys.path.insert(0, str(ROOT / 'Tools/3ds'))
import check_freeze_last_resort as gate  # noqa: E402

# report() in forge.test runs, call by call, as the model's Process::report runs it
# (consecutive repeats of one call collapsed). Resource of each call in the model:
#   armLastResort: none (the fix) | screenLine: stdout | flushScreen: gsp |
#   waitHelper: malloc (3 s) then fs (5 s) | nativeLogTail: log, 200 x 1 ms |
#   logText: log | freezeGuardLeaveNow: arms `now` | ft_abort: sfp, malloc, fs, aptLock, aptEvent |
#   aptSetChainloader: none | aptExit: aptLock x4, aptEvent | svcExitProcess: none.
# snprintf is left out: string-only (newlib's _svfprintf_r skips stream locks for
# __SSTR files) with integer and string formats (no allocation).
REPORT_ORDER = ['armLastResort', 'screenLine', 'flushScreen', 'waitHelper', 'nativeLogTail', 'waitHelper', 'screenLine',
                'logText',
                'screenLine', 'flushScreen',                           # if(!ft_abort): not a forge.test run, returns
                'screenLine', 'flushScreen', 'freezeGuardLeaveNow',     # if(!sd)
                'screenLine', 'flushScreen', 'ft_abort', 'freezeGuardLeaveNow', 'aptSetChainloader', 'aptExit',
                'svcExitProcess']
REPORT_IGNORED = {'snprintf'}
SOURCE_CONSTANTS = [
    ('freeze_guard_ctru.cpp', r'constexpr unsigned stopSeconds=(\d+);', 'stop'),
    ('freeze_guard_ctru.cpp', r'constexpr unsigned exitingStopSeconds=(\d+);', 'exiting'),
    ('freeze_guard_ctru.cpp', r'constexpr unsigned reportSeconds=(\d+),', 'report'),
    ('freeze_guard_ctru.cpp', r'reportSeconds=\d+,exitSeconds=(\d+),', 'exit'),
    ('freeze_guard_ctru.cpp', r'jobMarginSeconds=(\d+),', 'jobMargin'),
    ('freeze_guard_ctru.cpp', r'writerSeconds=(\d+),', 'writer'),
    ('freeze_guard_ctru.cpp', r'leaveWaitSeconds=(\d+);', 'leaveWait'),
    ('freeze_guard_ctru.cpp', r'waitHelper\(mallocProbe,(\d+)\)', 'mallocWait'),
    ('freeze_guard_ctru.cpp', r'waitHelper\(sdWriter,(\d+)\)', 'sdWait'),
]
SKIP_STEP = {'if', 'for', 'while', 'switch', 'return', 'sizeof', 'static_cast', 'reinterpret_cast', 'const_cast',
             'defined', 'catch', 'milliseconds'}


def model_constants(text):
    values = {}
    for m in re.finditer(r'\b(\w+) = ([0-9.]+)', text[text.find('struct Constants {'):text.find('} K;')]):
        values[m.group(1)] = float(m.group(2))
    return values


def check_constants():
    problems = []
    model = model_constants(TEST.read_text())
    for file, pattern, key in SOURCE_CONSTANTS:
        m = re.search(pattern, (NATIVE / 'runtime' / file).read_text())
        if not m:
            problems.append(f'{file}: {pattern} not found')
        elif float(m.group(1)) != model.get(key):
            problems.append(f'{key}: source {m.group(1)}, model {model.get(key)}')
    guard = (NATIVE / 'runtime/freeze_guard_ctru.cpp').read_text()
    if 'LightEvent_WaitTimeout(&stopEvent,500000000LL)' not in guard or model.get('poll') != 0.5:
        problems.append('the guard polls every 0.5 s in the source and the model')
    tail = gate.body((NATIVE / 'main.cpp').read_text(), 'nativeLogTail') or ''
    if 'attempt==200' not in tail or 'svcSleepThread(1000000)' not in tail or model.get('tailWait') != 0.2:
        problems.append('nativeLogTail tries 200 x 1 ms in the source and 0.2 s in the model')
    return problems, model


def check_report_order():
    text = (NATIVE / 'runtime/freeze_guard_ctru.cpp').read_text()
    b = gate.body(text, 'report')
    seq = [c for c in gate.calls(b[1:]) if c not in gate.PURE and c not in REPORT_IGNORED]
    collapsed = [c for i, c in enumerate(seq) if not i or c != seq[i - 1]]
    return collapsed


def statement_steps(code):
    steps = []
    for line in code.splitlines():
        s = line.strip()
        if not s or s.startswith('#'):
            continue
        for m in re.finditer(r'([A-Za-z_][\w:]*)\s*\(', s):
            name = m.group(1).split('::')[-1]
            if name not in SKIP_STEP:
                steps.append(name)
                break
    return steps


def exit_steps():
    startup = gate.strip((NATIVE / 'runtime/game_startup.cpp').read_text())
    begin = startup.index('freezeGuardExitBegin();')
    end = startup.index('    return 0;\n}\n}', begin)
    main_cpp = gate.strip((NATIVE / 'main.cpp').read_text())
    a = main_cpp.index('const int gameResult=runOriginalGame();')
    b = main_cpp.index('return gameResult;', a)
    steps = statement_steps(startup[begin + len('freezeGuardExitBegin();'):end])
    steps += statement_steps(main_cpp[a + len('const int gameResult=runOriginalGame();'):b])
    return steps


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--seeds', type=int, default=2)
    a.add_argument('--ms', type=float, default=10.0, help='real milliseconds per model second')
    o = a.parse_args()
    result = {'test': 'freeze_last_resort', 'invariant': 'I-TEST-18', 'item': 'P65'}
    ok = True
    problems, constants = check_constants()
    result['constants'] = {'model': constants, 'problems': problems}
    ok &= not problems
    order = check_report_order()
    result['report_order'] = {'source': order, 'matches_model': order == REPORT_ORDER}
    ok &= order == REPORT_ORDER
    steps = exit_steps()
    result['exit_steps'] = {'count': len(steps), 'guard_stop_index': steps.index('freezeGuardStop') if 'freezeGuardStop' in steps else -1,
                            'steps': steps}
    ok &= 'freezeGuardStop' in steps
    cxx = os.environ.get('CXX') or shutil.which('clang++') or 'c++'
    with tempfile.TemporaryDirectory() as tmp:
        binary = Path(tmp) / 'freeze-last-resort'
        r = subprocess.run([cxx, '-std=c++20', '-O1', '-g', '-pthread', '-Wall', '-Wextra', str(TEST), '-o', str(binary)],
                           capture_output=True, text=True, timeout=300)
        if r.returncode:
            result['model'] = {'build_error': r.stderr[-2000:]}
            ok = False
        else:
            def run_model(ms):
                r = subprocess.run([str(binary), '--ms', str(ms), '--seeds', str(o.seeds), '--exit-steps', ','.join(steps)],
                                   capture_output=True, text=True, timeout=3600)
                try:
                    return r.returncode, json.loads(r.stdout)
                except json.JSONDecodeError:
                    return r.returncode, {'output': r.stdout[-1500:], 'stderr': r.stderr[-1500:]}
            code, model = run_model(o.ms)
            # The model runs on the host's wall clock (o.ms real ms per model second). A busy host
            # can starve one of its threads for a whole model timeout (a healthy exit then looks
            # stuck: seen at load 13). A fault of the design shows at any speed, a starved thread
            # does not: on failure the whole model runs again 4x slower, and only that run counts.
            if code != 0:
                first = {'ms_per_model_second': o.ms, 'failed': model.get('failed'), 'failures': (model.get('failures') or [])[:3]}
                code, model = run_model(o.ms * 4)
                model['first_run_at_host_speed'] = first
            result['model'] = model
            ok &= code == 0
            fam = model.get('families', {})
            # The negative control must be real: today's code is silent for good somewhere in every
            # faulty family, and the fixed code never.
            for family in ('report', 'exit', 'job'):
                ok &= fam.get(f'{family}/today', {}).get('silent_for_good', 0) > 0
                ok &= fam.get(f'{family}/fixed', {}).get('silent_for_good', 1) == 0
    g = subprocess.run([sys.executable, '-I', str(ROOT / 'Tools/3ds/check_freeze_last_resort.py'), '--self-test'],
                       capture_output=True, text=True, timeout=600)
    try:
        gj = json.loads(g.stdout)
        result['gate'] = {'exit': g.returncode, 'checks': gj.get('checks'), 'broken': gj.get('broken'),
                          'object': {k: gj['object'].get(k) for k in ('ok', 'refused', 'skipped', 'entries') if k in gj['object']},
                          'self_test': gj.get('self_test')}
    except json.JSONDecodeError:
        result['gate'] = {'exit': g.returncode, 'output': g.stdout[-1500:] + g.stderr[-500:]}
    ok &= g.returncode == 0
    result['passed'] = bool(ok)
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
