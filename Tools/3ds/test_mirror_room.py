#!/usr/bin/env python3
"""Host property test of the mirror's room rule (runtime/mirror_room.hpp, protocol P08)."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'
FLAGS = ['-std=c++20', '-O1', '-g', '-fsanitize=address,undefined', '-fno-omit-frame-pointer', '-Wall', '-Werror']
ENV = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
       'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}


def wiring():
    """The game's draw of the mirror packet must use the tested rule."""
    text = (ROOT / 'Source/src/d/actor/d_a_mirror.cpp').read_text()
    calls = re.findall(r'otherRoom\s*=\s*dusk::native::mirrorInOtherRoom\(\s*mirrorRoom\s*,\s*stayRoom\s*\)', text)
    if len(calls) != 1 or '!otherRoom && !mDoLib_clipper::clip(' not in text:
        raise SystemExit('d_a_mirror.cpp no longer draws the mirror through mirrorInOtherRoom')


def main():
    wiring()
    compiler = os.environ.get('CXX', 'clang++')
    with tempfile.TemporaryDirectory(prefix='mirror-room-') as work:
        binary = Path(work) / 'mirror-room-property-test'
        subprocess.run([compiler, *FLAGS, str(NATIVE / 'tests/mirror_room_property_test.cpp'), '-o', str(binary)],
                       cwd=ROOT, check=True)
        result = subprocess.run([str(binary), *sys.argv[1:2]], cwd=ROOT, env=ENV, capture_output=True, text=True)
    print(json.dumps({'status': 'pass' if result.returncode == 0 else 'fail', 'origin': 'host exhaustive and synthetic',
                      'output': (result.stdout + result.stderr).strip().splitlines()}, indent=2))
    return result.returncode


if __name__ == '__main__':
    raise SystemExit(main())
