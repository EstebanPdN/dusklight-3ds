#!/usr/bin/env python3
"""Host proof of the sentinel age fix (L2, 2026-12-05).

The core-1 sentinel (freeze_guard_ctru.cpp) read its clock, then the guard's healthy mark. When
the guard on core 3 wrote a mark between the two reads, the mark was newer than the clock and
`now - (mark - 1)` wrapped to about 4 billion ms: the sentinel reset the console a few seconds
after a healthy picture, with no Luma dump and no freeze record (forge.test jobs c69f6671 case
353, e5e19aab case 82: last heartbeat 4 s before the boot).

This test:
  1. builds a tiny program with the real last_resort.hpp and checks staleFor on fresh, old,
     exactly-at-limit, unset and newer-than-the-clock marks, and on a random sweep against a
     64-bit reference;
  2. checks the source: the sentinel uses last_resort::staleFor for both marks, loads them
     before it reads the clock, and no `X-(mark-1u)>` age test is left in the runtime.

  python3 -I Tools/3ds/test_sentinel_age.py
"""
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'Source/platforms/3ds/runtime'

PROGRAM = r'''
#include "last_resort.hpp"
#include <cstdint>
#include <cstdio>
using dusk::native::last_resort::staleFor;
using dusk::native::last_resort::heldAfter;
static int failures = 0;
static void expect(bool got, bool want, const char* what, unsigned mark, unsigned now) {
    if (got != want) { std::printf("FAIL %s mark=%u now=%u got=%d\n", what, mark, now, got); ++failures; }
}
int main() {
    const std::uint32_t limit = 90000;
    expect(staleFor(0, 500000, limit), false, "unset", 0, 500000);
    expect(staleFor(1000 + 1, 1000 + limit, limit), false, "at limit", 1001, 1000 + limit);
    expect(staleFor(1000 + 1, 1000 + limit + 1, limit), true, "past limit", 1001, 1000 + limit + 1);
    expect(staleFor(5000 + 1, 5000, limit), false, "same ms", 5001, 5000);
    // Held process (Luma menu, 2026-12-09): no previous wake, a normal 1 s wake, a 40 s hold.
    expect(heldAfter(0, 500000, 5000), false, "held: first wake", 0, 500000);
    expect(heldAfter(10000 + 1, 11000, 5000), false, "held: normal wake", 10001, 11000);
    expect(heldAfter(10000 + 1, 50000, 5000), true, "held: 40 s hold", 10001, 50000);
    for (std::uint32_t ahead = 1; ahead < 100000; ahead += 7)  // the race: written after the clock read
        expect(staleFor(5000 + ahead + 1, 5000, limit), false, "newer than the clock", 5000 + ahead + 1, 5000);
    std::uint64_t x = 88172645463325252ull;
    for (int i = 0; i < 2000000; ++i) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        const std::uint32_t now = std::uint32_t(x % 3000000000u);
        const std::uint32_t markTime = std::uint32_t((x >> 32) % 3000000000u);
        const std::uint32_t mark = markTime + 1;
        const bool want = std::int64_t(now) - std::int64_t(markTime) > std::int64_t(limit);
        expect(staleFor(mark, now, limit), want, "sweep", mark, now);
        if (failures > 10) break;
    }
    std::printf("%s\n", failures ? "FAILED" : "OK");
    return failures ? 1 : 0;
}
'''


def sentinel_body(text):
    start = text.index('void lastResortSentinelMain(void*){')
    return text[start:text.index('\n}\n', start)]


class SentinelAge(unittest.TestCase):
    def test_stale_for(self):
        compiler = shutil.which('c++') or shutil.which('clang++') or shutil.which('g++')
        if not compiler:
            self.skipTest('no host C++ compiler')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'age.cpp'
            src.write_text(PROGRAM)
            exe = Path(tmp) / 'age'
            subprocess.run([compiler, '-std=c++20', '-O2', '-Wall', '-Werror', '-I', str(RUNTIME), str(src), '-o', str(exe)],
                           check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout)

    def test_sentinel_source(self):
        body = sentinel_body((RUNTIME / 'freeze_guard_ctru.cpp').read_text())
        self.assertIn('last_resort::staleFor(healthy,now,', body)
        self.assertIn('last_resort::staleFor(leaving,now,', body)
        # 2026-12-09: a hold of the whole process (Luma menu) restarts the count from the resume.
        self.assertIn('last_resort::heldAfter(lastWake,now,', body)
        self.assertIn('!(resumed&&!last_resort::staleFor(resumed,now,', body)
        guard = (RUNTIME / 'freeze_guard_ctru.cpp').read_text()
        main = guard[guard.index('void guardMain(void*){'):]
        main = main[:main.index('\n}\n')]
        self.assertIn('if(held||now!=last', main, 'the guard must restart its count after a hold')
        clock = body.index('lastResortNowMs()')
        self.assertLess(body.index('&healthyMs'), clock, 'the healthy mark must be loaded before the clock')
        self.assertLess(body.index('&lr->leavingMs'), clock, 'the leaving mark must be loaded before the clock')

    def test_no_wrapping_age_left(self):
        pattern = re.compile(r'\w+\s*-\s*\(\s*\w+\s*-\s*1u?\s*\)\s*>')
        for path in sorted(RUNTIME.glob('*.[ch]pp')):
            for n, line in enumerate(path.read_text(errors='replace').splitlines(), 1):
                line = line.split('//')[0]  # code only
                self.assertIsNone(pattern.search(line), f'{path.name}:{n}: wrapping age test: {line.strip()}')


if __name__ == '__main__':
    sys.exit(0 if unittest.main(exit=False).result.wasSuccessful() else 1)
