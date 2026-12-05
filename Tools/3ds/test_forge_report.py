import contextlib
import io
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_report as fr
from forge_fixture import make_run

BUDGET = fc.load_budgets()


def room(folder, room_number, ms, build='a', gpu=15.0, **kw):
    segments = [dict(phase='walk', count=100, ms=ms, cols=dict(paint_ms=20.0, update_ms=4.0, gpu_ms=gpu, gpu_wait_ms=1.0)),
                dict(phase='camera', count=60, ms=30.0, cols=dict(gpu_ms=15.0)),
                dict(phase='menu', count=60, ms=30.0, flags=8, cols=dict(gpu_ms=15.0))]
    return make_run(folder, segments, room=room_number, build=build, **kw)


class ReportTest(unittest.TestCase):
    def build_set(self, d, name, speeds, build):
        for number, ms in enumerate(speeds):
            room(Path(d) / f'{name}{number}', number, ms, build=build)
        return Path(d)

    def test_unlock_table_counts_rooms_that_pass_after_a_cut(self):
        with tempfile.TemporaryDirectory() as d:
            self.build_set(d, 'r', [30.0, 44.0, 52.0, 70.0], 'a')       # 30 ms already passes
            runs = fc.expand_runs([d])
            data = fr.analyse(runs, BUDGET)
            unlock = data['unlock']
            self.assertEqual(unlock['rooms'], 4)
            self.assertEqual(unlock['baseline']['v1'], 1)
            # 44 -> 41 is still < 25 FPS; 44 - 5 = 39 passes; 52 - 15 = 37 passes; 70 - 15 = 55 does not
            self.assertEqual(unlock['steps'][3]['v1'], 1)
            self.assertEqual(unlock['steps'][5]['v1'], 2)
            self.assertEqual(unlock['steps'][8]['v1'], 2)
            self.assertEqual(unlock['steps'][15]['v1'], 3)
            self.assertEqual(sorted(v['v1'] for v in unlock['unlock_at'].values() if v['v1']), [3, 5, 15])

    def test_gpu_floor_stops_the_unlock(self):
        with tempfile.TemporaryDirectory() as d:
            room(Path(d) / 'gpu', 0, 60.0, gpu=55.0)       # GPU busy 55 ms: no game-thread cut helps
            data = fr.analyse(fc.expand_runs([d]), BUDGET)
            self.assertEqual(data['unlock']['steps'][15]['v1'], 0)

    def test_html_is_self_contained_and_lists_failures_and_causes(self):
        with tempfile.TemporaryDirectory() as d:
            self.build_set(d, 'r', [30.0, 50.0], 'a')
            out = Path(d) / 'report.html'
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fr.main([d, '--out', str(out), '--title', 'Test report']), 0)
            text = out.read_text()
            self.assertTrue(text.startswith('<!DOCTYPE html>'))
            self.assertNotRegex(text, r'(src|href)="https?://')
            self.assertNotIn('<script', text)
            self.assertIn('Test report', text)
            self.assertIn('F_SP00/1', text)
            self.assertIn('mean_fps', text)
            self.assertIn('paint', text)
            self.assertIn('rooms unlocked', text.lower())
            self.assertGreater(len(re.findall(r'<tr>', text)), 10)

    def test_comparison_between_two_builds(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = Path(d) / 'a', Path(d) / 'b'
            import random
            generator = random.Random(4)
            for folder, base, build in ((a, 50.0, 'before'), (b, 40.0, 'after')):
                for number in (0, 1):
                    jitter = [base + generator.uniform(-2, 2) for _ in range(100)]
                    room(folder / f'r{number}', number, jitter, build=build)
            out = Path(d) / 'cmp.html'
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fr.main([str(a), '--compare', str(b), '--out', str(out)]), 0)
            text = out.read_text()
            self.assertIn('What changed between the two builds', text)
            self.assertIn('better', text)
            self.assertIn('Rooms that changed', text)

    def test_json_side_file_and_error_status(self):
        with tempfile.TemporaryDirectory() as d:
            room(Path(d) / 'r', 0, 45.0)
            out, side = Path(d) / 'r.html', Path(d) / 'r.json'
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fr.main([d, '--out', str(out), '--json', str(side)]), 0)
            self.assertEqual(json.loads(side.read_text())['rooms'][0]['cause'], 'paint')
            table = Path(d) / 'rooms.csv'
            with contextlib.redirect_stdout(io.StringIO()):
                fr.main([d, '--out', str(out), '--csv', str(table)])
            lines = table.read_text().splitlines()
            self.assertTrue(lines[0].startswith('room,run,build,passed'))
            self.assertIn('paint', lines[1])
            self.assertIn('walk paused=0 event=0', lines[1])
            self.assertEqual(fr.main([str(Path(d) / 'none'), '--out', str(out)]), 2)


if __name__ == '__main__':
    unittest.main()
