#!/usr/bin/env python3
"""Host property test of I-THR-23 (protocol item P61): the JKR lists hold under their locks.

The console stopped in JSUPtrList::remove (Faron Woods, case 93, 2026-12-04): JASTaskThread
mounted an archive and closed a JKRDvdFile while another thread changed JKRDvdFile::sDvdList
(and the volume list JKRFileLoader::sVolumeList, changed by every mount). The fix takes a lock
around every change and walk (check_jkr_list_locks.py proves every site does).

This runner builds Source/platforms/3ds/tests/jkr_list_lock_property_test.cpp with the real
Source/libs/JSystem/src/JSupport/JSUList.cpp and runs:

  locked    every append, prepend and remove of 3 threads under one lock, fixed xorshift
            seeds: the list must stay whole for every seed (0 counterexamples);
  tsan      the locked run under ThreadSanitizer must report no data race (skipped where the
            runner cannot start TSan binaries);
  unlocked  the negative control, the same work without the lock: it must break the list
            (a COUNTEREXAMPLE line or a crash, as on the console);
  order     walk-snapshot (the fix: copy under the list lock, call loaders without it) never
            deadlocks against a thread that holds a heap lock and then the list lock (a heap
            destroying its loaders); walk-locked (the hanging build, list lock held across a
            loader call) must deadlock: case 93 hung on the console that way;
  gate      the source gate check_jkr_list_locks.py on this tree.

  python3 -I Tools/3ds/test_jkr_list_locks.py [--seeds 200]

Prints one JSON result; exits 1 when anything fails.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'
FLAGS = ['-std=c++20', '-O1', '-g', '-DTARGET_PC=1', '-DDUSK_TARGET_3DS=1', '-DDUSK_NATIVE_THREAD_RUNTIME=1', '-DDUSK_TEST_KERNEL=1',
         '-DDUSK_BUILDING_GAME=1', '-DVERSION=0', '-DPARTIAL_DEBUG=1', '-DAVOID_UB=1', '-DMTX_USE_PS=1', '-Wno-multichar',
         '-Wno-deprecated-declarations', '-Wno-invalid-noreturn', '-pthread']
FLAGS += ['-I' + str(SRC / p) for p in ['include', 'libs/JSystem/include', 'extern/aurora/include', 'extern/aurora/include/dolphin', 'sdk/include', 'src']]
for p in ['extern/aurora/include/dolphin/types.h', 'include/global.h']:
    FLAGS += ['-include', str(SRC / p)]
FILES = [str(SRC / 'platforms/3ds/tests/jkr_list_lock_property_test.cpp'), str(SRC / 'libs/JSystem/src/JSupport/JSUList.cpp')]


def build(out, name, extra=()):
    cxx = os.environ.get('CXX') or shutil.which('clang++') or 'c++'
    binary = out / name
    r = subprocess.run([cxx, *FLAGS, *extra, *FILES, '-o', str(binary)], capture_output=True, text=True, timeout=300)
    if r.returncode:
        raise SystemExit(json.dumps({'test': 'jkr_list_locks', 'passed': False, 'build': name, 'error': r.stderr[-2000:]}))
    return binary


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--seeds', type=int, default=200)
    o = a.parse_args()
    result = {'test': 'jkr_list_locks', 'invariant': 'I-THR-23', 'seeds': o.seeds}
    ok = True
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp)
        plain = build(out, 'plain')
        r = subprocess.run([str(plain), 'locked', str(o.seeds)], capture_output=True, text=True, timeout=600)
        result['locked'] = {'exit': r.returncode, 'output': r.stdout.strip()[-400:],
                            'counterexamples': r.stdout.count('COUNTEREXAMPLE')}
        ok &= r.returncode == 0
        # The negative control: without the lock the same work must break the list.
        broke, tries = False, 0
        for tries in range(1, 6):
            r = subprocess.run([str(plain), 'unlocked', str(max(o.seeds, 200))], capture_output=True, text=True, timeout=600)
            if r.returncode != 0:
                broke = True
                break
        result['unlocked'] = {'broke': broke, 'tries': tries, 'exit': r.returncode,
                              'how': 'crash (signal %d)' % -r.returncode if r.returncode < 0 else r.stdout.strip()[-300:]}
        ok &= broke
        # Lock order (case 93's hang): the fixed lookup never deadlocks against a heap destroying
        # its loaders; the old lookup (list lock held across a loader call) must deadlock.
        r = subprocess.run([str(plain), 'walk-snapshot', '20'], capture_output=True, text=True, timeout=600)
        result['order_snapshot'] = {'exit': r.returncode, 'output': r.stdout.strip()[-300:]}
        ok &= r.returncode == 0
        r = subprocess.run([str(plain), 'walk-locked', '20'], capture_output=True, text=True, timeout=600)
        result['order_locked_negative_control'] = {'deadlocked': r.returncode != 0, 'output': r.stdout.strip()[-300:]}
        ok &= r.returncode != 0
        tsan = None
        try:
            tsan = build(out, 'tsan', ['-fsanitize=thread'])
        except SystemExit as e:
            result['tsan'] = {'skipped': 'no TSan build here: ' + json.loads(str(e))['error'][-200:]}
        if tsan:
            r = subprocess.run([str(tsan), 'locked', str(min(o.seeds, 20))], capture_output=True, text=True, timeout=600,
                               env={**os.environ, 'TSAN_OPTIONS': 'halt_on_error=1 exitcode=66'})
            text = r.stdout + r.stderr
            if r.returncode != 0 and 'ThreadSanitizer: data race' not in text and ('unexpected memory mapping' in text or 'FATAL' in text):
                result['tsan'] = {'skipped': 'TSan cannot start on this runner: ' + text.strip()[-200:]}
            else:
                result['tsan'] = {'exit': r.returncode, 'data_races': text.count('ThreadSanitizer: data race')}
                ok &= r.returncode == 0
    g = subprocess.run([sys.executable, '-I', str(ROOT / 'Tools/3ds/check_jkr_list_locks.py')], capture_output=True, text=True)
    result['gate'] = {'exit': g.returncode, 'output': g.stdout.strip()[-600:]}
    ok &= g.returncode == 0
    result['passed'] = bool(ok)
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
