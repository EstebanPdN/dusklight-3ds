#!/usr/bin/env python3
"""Host property test of the full-dump chord: L+R always reach the game (commit 1e40a6e, protocol P11)."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'Source/platforms/3ds/runtime'
# Trigger keeps an unused since_ field (the 3DS GCC build does not warn about it).
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
         '-Wall', '-Werror', '-Wno-unused-private-field']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def wiring():
    """The pad loop must use the tested functions, and the pad must read zero while suppressed."""
    ctru = re.sub(r'\s+', '', (RUNTIME / 'application_dump_ctru.cpp').read_text())
    pad = re.sub(r'\s+', '', (RUNTIME / 'pad_native.cpp').read_text())
    needed = [(ctru, 'conststd::uint32_tchordKeys=dumpChordKeys(held,betaScreenEnabled());', 'chord keys'),
              (ctru, 'if(trigger.update(chordKeys,', 'trigger input'),
              (ctru, 'suppressed.store(dumpInputSuppressed(trigger.suppress(),requested,active.load(),resumeBlocked));',
               'suppression'),
              (pad, 'if(dusk::native::applicationDumpInputSuppressed()){keys=0;', 'pad zeroing')]
    for text, fragment, what in needed:
        if fragment not in text:
            raise SystemExit('the dump input loop changed (' + what + '); update the property test')


def main():
    wiring()
    compiler = os.environ.get('CXX', 'clang++')
    with tempfile.TemporaryDirectory(prefix='dump-chord-') as work:
        binary = Path(work) / 'dump-chord-property-test'
        subprocess.run([compiler, *FLAGS, str(ROOT / 'Source/platforms/3ds/tests/dump_chord_property_test.cpp'),
                        str(RUNTIME / 'application_dump.cpp'), str(RUNTIME / 'dump_io.cpp'), '-o', str(binary)],
                       cwd=ROOT, check=True)
        result = subprocess.run([str(binary), *sys.argv[1:2]], cwd=ROOT, env=ENV, capture_output=True, text=True)
    print(json.dumps({'status': 'pass' if result.returncode == 0 else 'fail', 'origin': 'host exhaustive and synthetic',
                      'output': (result.stdout + result.stderr).strip().splitlines()}, indent=2))
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
