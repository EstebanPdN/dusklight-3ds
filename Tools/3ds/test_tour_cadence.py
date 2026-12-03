#!/usr/bin/env python3
"""Check binary interchange, every-picture accounting, the strict gate and truncation."""
import subprocess
import tempfile
from pathlib import Path
from contextlib import redirect_stdout, redirect_stderr
from io import StringIO

from test_story_benchmark import PLAN, RECEIPT, write_csv
from analyze_cadence import CLOCK, HEADER, ROW, ROW_V3, analyze, metrics, read_step

ROOT = Path(__file__).resolve().parents[2]
NATIVE = ROOT / 'Source/platforms/3ds'


def main():
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        exe = folder / 'writer'
        subprocess.run(['c++', '-std=c++20', '-Wall', '-Wextra', '-Werror', '-I', str(NATIVE / 'runtime'),
                        str(NATIVE / 'tests/tour_cadence_test.cpp'), str(NATIVE / 'runtime/tour_cadence.cpp'),
                        '-o', str(exe)], check=True)
        output = subprocess.check_output([str(exe), temp], text=True)
        assert 'frame=2000 us interval=1000000 loop=500000 exec=250000 join=125000 gpuwait=0 disappear=0' in output
        (folder / 'cadence-097.bin').unlink()
        partial = folder / 'cadence-003.bin'
        try:
            read_step(partial, 3)
        except ValueError as exc:
            assert 'interrupted case' in str(exc)
        else:
            raise AssertionError('interrupted case counted as closed')
        row, = read_step(partial, 3, allow_interrupted=True)
        assert (row.frame, row.ticks, row.phase) == (1027, 2 * CLOCK, 8)
        partial.write_bytes(partial.read_bytes()[:-1])
        try:
            read_step(partial, 3, allow_interrupted=True)
        except ValueError as exc:
            assert 'incomplete trace' in str(exc)
        else:
            raise AssertionError('truncated interrupted case accepted')
        following = folder / 'cadence-004.bin'
        row, = read_step(following, 4)
        assert (row.frame, row.ticks) == (1028, CLOCK // 30)
        partial.unlink()
        following.unlink()
        a, b = (folder / f'cadence-{i:03}.bin' for i in (1, 2))
        rows = list(read_step(a, 1)) + list(read_step(b, 2))
        assert [r[1] for r in rows] == list(range(1, 1027))
        assert rows[-1][:3] == (2 * CLOCK, 1026, 123)
        assert (rows[-1].player_proc, rows[-1].equipped_item, rows[-1].ability_ticks) == (0x101, 0x102, 2)
        legacy = folder / 'legacy.bin'
        legacy.write_bytes(HEADER.pack(b'DLCAD03\0', CLOCK, 2, ROW_V3.size, 1) + ROW_V3.pack(*rows[-1][:-3]))
        old = next(read_step(legacy, 2))
        assert old[:-3] == rows[-1][:-3] and old[-3:] == (0xffff, 0xffff, 0)
        assert (rows[-1].phase, rows[-1].flags, rows[-1].scene) == (255, 1, 3)
        assert metrics(rows)[1] > 25 and metrics(rows)[2] == 0.5 and metrics(rows)[5] == 1
        assert metrics([(CLOCK // 20,), (CLOCK // 20 + 1,)])[-1] == 1
        (folder / 'tour.txt').write_text('mode=story\nstory_version=1\nfirst_step=1\nlast_step=2\nzones=2\nresult=complete\nzones_finished=2\nfailures=0\n')
        (folder / 'summary.csv').write_text('zone,status\n1,pass\n2,pass\n')
        plan = [PLAN | {'zone': n, 'step': f'gate-{n}'} for n in (1, 2)]
        receipts = [RECEIPT | {'zone': n, 'step': f'gate-{n}'} for n in (1, 2)]
        write_csv(folder / 'story-plan.csv', plan[0], plan)
        write_csv(folder / 'story.csv', receipts[0], receipts)
        with redirect_stdout(StringIO()), redirect_stderr(StringIO()):
            assert not analyze(folder)
            data = b.read_bytes()
            good = list(rows[-1]); good[0] = CLOCK // 26
            b.write_bytes(data[:HEADER.size] + ROW.pack(*good))
            assert analyze(folder)
            # Exactly 25 FPS in step two fails even when the tour averages 28
            # and none of the 25 intervals exceeds 50 ms.
            equal = []
            for i in range(25):
                row = good.copy()
                row[0] = CLOCK * (i + 1) // 25 - CLOCK * i // 25
                row[1] += i
                equal.append(ROW.pack(*row))
            hdr = list(HEADER.unpack_from(data))
            hdr[-1] = len(equal)
            b.write_bytes(HEADER.pack(*hdr) + b''.join(equal))
            assert not analyze(folder)
            # A slow item use must fail even in a faster enclosing situation.
            marked, rest = good.copy(), good.copy()
            marked[0] = CLOCK * 45 // 1000
            rest[0] = CLOCK // 32
            rest[1] += 1
            rest[-1] = 0
            rest[-2] = 0xff
            hdr[-1] = 2
            b.write_bytes(HEADER.pack(*hdr) + ROW.pack(*marked) + ROW.pack(*rest))
            stderr = StringIO()
            with redirect_stderr(stderr):
                assert not analyze(folder)
            assert 'observed ability averages at most 25 FPS' in stderr.getvalue()
            assert '1/2 player-state segments average at most 25 FPS' in stderr.getvalue()
            b.write_bytes(data[:HEADER.size] + ROW.pack(*good))
            # Test everything records story receipts followed by room probes.
            info = (folder / 'tour.txt').read_text()
            summary = (folder / 'summary.csv').read_text()
            (folder / 'tour.txt').write_text(info.replace('mode=story', 'mode=everything').replace('last_step=2', 'last_step=1'))
            (folder / 'summary.csv').write_text(summary.replace('2,pass', '2,ok'))
            write_csv(folder / 'story-plan.csv', plan[0], plan[:1])
            write_csv(folder / 'story.csv', receipts[0], receipts[:1])
            assert analyze(folder)
            (folder / 'summary.csv').write_text(summary)
            assert not analyze(folder)
            (folder / 'tour.txt').write_text(info)
            write_csv(folder / 'story-plan.csv', plan[0], plan)
            # A reported pass with no visible arrival does not establish coverage.
            write_csv(folder / 'story.csv', receipts[0], [receipts[0], receipts[1] | {'arrival_pictures': 0}])
            assert not analyze(folder)
            write_csv(folder / 'story.csv', receipts[0], receipts)
            good[1] += 1
            b.write_bytes(data[:HEADER.size] + ROW.pack(*good))
            assert not analyze(folder)
            b.write_bytes(data[:-1])
            try:
                list(read_step(b, 2))
            except ValueError:
                pass
            else:
                raise AssertionError('accepted partial trace')
            output, errors = StringIO(), StringIO()
            with redirect_stdout(output), redirect_stderr(errors):
                assert not analyze(folder)
            assert 'Step 1' in output.getvalue() and 'incomplete trace' in errors.getvalue()
            a.write_bytes(b'')
            b.write_bytes(data)
            output, errors = StringIO(), StringIO()
            with redirect_stdout(output), redirect_stderr(errors):
                assert not analyze(folder)
            assert 'Step 2' in output.getvalue() and 'incomplete header' in errors.getvalue()
    print('Tour cadence writer, reader and strict timing gate passed')


if __name__ == '__main__':
    main()
