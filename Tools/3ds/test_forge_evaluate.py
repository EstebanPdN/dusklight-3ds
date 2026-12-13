import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_evaluate as fe
from forge_fixture import make_run

BUDGET = fc.load_budgets()


def good(count=60, ms=30.0, phase='walk', ticks=1, **extra):
    return dict(phase=phase, count=count, ms=ms, ticks=ticks, **extra)


class CommonTest(unittest.TestCase):
    def test_percentile_and_stdev(self):
        self.assertEqual(fc.percentile([1, 2, 3, 4], 0.5), 2.5)
        self.assertEqual(fc.percentile([5], 0.95), 5)
        self.assertIsNone(fc.percentile([], 0.5))
        self.assertAlmostEqual(fc.stdev([2, 4, 4, 4, 5, 5, 7, 9]), 2.138, places=3)
        self.assertIsNone(fc.stdev([1]))

    def test_situations_split_by_phase_paused_event_and_flags(self):
        with tempfile.TemporaryDirectory() as d:
            run = fc.Run(make_run(Path(d) / 'r', [
                good(5, phase='loading'), good(40, phase='walk'), good(40, phase='menu', flags=8),
                good(40, phase='menu', flags=0), good(40, phase='walk'), good(5, phase='still')], flagged={10, 11}))
            found = fc.find_situations(run, BUDGET['situation_phases'])
            names = [(s.name, len(s.pictures), len(s.blocks)) for s in found]
            # frames 10 and 11 carry a diagnostic flag: dropped, and the block is cut in two
            self.assertEqual(names[0], ('walk paused=0 event=0', 38, 2))
            self.assertIn(('menu paused=1 event=0', 40, 1), names)
            self.assertIn(('walk paused=0 event=0 #2', 40, 1), names)
            self.assertNotIn('loading', [s.phase for s in found])

    def test_columns_are_found_by_name_and_missing_ones_tolerated(self):
        with tempfile.TemporaryDirectory() as d:
            run = fc.Run(make_run(Path(d) / 'r', [good(40)], extra_columns=['hud_records'],
                                  extra_summary={'coverage': 0.8}))
            situation = fc.find_situations(run, ['walk'])[0]
            figures = fc.situation_metrics(situation)
            self.assertNotIn('sd_read_ms', figures)
            self.assertIn('hud_records', figures)
            self.assertEqual(fc.case_figures(run, '1')['coverage'], 0.8)


REAL_CHECK_RUN = fe.fg.check_run


def guards_with(failures):
    """The real guard facts of a run, with the given failures in place of the real ones."""
    return lambda run, registry: dict(REAL_CHECK_RUN(run, registry), failures=list(failures))


class EvaluateTest(unittest.TestCase):
    # Guards R1-R5 have their own test (test_forge_guards.py); here they pass so the figures are judged alone.
    def setUp(self):
        patcher = mock.patch.object(fe.fg, 'check_run', side_effect=guards_with([]))
        patcher.start()
        self.addCleanup(patcher.stop)

    def test_invalid_run_never_passes(self):
        with mock.patch.object(fe.fg, 'check_run', side_effect=guards_with(['R1: second_core=missing'])):
            result = self.evaluate([good(60, 30.0), good(40, 33.0, phase='camera')])
        self.assertFalse(result['valid'])
        self.assertFalse(result['passed'])

    def evaluate(self, segments, **kw):
        with tempfile.TemporaryDirectory() as d:
            run = fc.Run(make_run(Path(d) / 'r', segments, **kw))
            return fe.evaluate_run(run, BUDGET)

    def test_passing_room(self):
        result = self.evaluate([good(60, 30.0), good(40, 33.0, phase='camera')])
        self.assertTrue(result['passed'])
        entry = result['cases'][0]['situations'][0]
        self.assertAlmostEqual(entry['metrics']['fps'], 33.33, places=1)
        self.assertAlmostEqual(entry['metrics']['game_speed_pct'], 111.1, places=1)

    def test_every_failing_budget_is_named(self):
        # 20 % of pictures take 80 ms: mean ~34 FPS is fine, the share of four-refresh pictures is not
        spikes = [20.0, 20.0, 20.0, 20.0, 80.0]
        result = self.evaluate([good(100, spikes)], load_s=14, rejected=3, audio_underruns=2,
                               linear_free_kb=1000, game_free_kb=3000)
        self.assertFalse(result['passed'])
        names = fe.failing_budgets(result)
        for expected in ('slow_pictures', 'load_s', 'rejected', 'audio_underruns', 'linear_free_kb', 'game_free_kb'):
            self.assertIn(expected, names)
        self.assertNotIn('mean_fps', names)
        text = fe.format_result(result)
        self.assertIn('FAIL case: load 14.0 s', text)

    def test_slow_situation_and_sustained_window(self):
        result = self.evaluate([good(60, 60.0, phase='target'), good(60, 30.0)])
        entries = {e['name']: e for e in result['cases'][0]['situations']}
        self.assertEqual({f['budget'] for f in entries['target paused=0 event=0']['failures']} & {'mean_fps', 'sustained_window'},
                         {'mean_fps', 'sustained_window'})
        self.assertFalse(entries['walk paused=0 event=0']['failures'])

    def test_short_situation_is_shown_but_not_judged(self):
        result = self.evaluate([good(20, 100.0, phase='items')])
        entry = result['cases'][0]['situations'][0]
        self.assertFalse(entry['judged'])
        self.assertFalse(result['passed'])          # nothing judged: no evidence, not a pass
        self.assertEqual(fe.failing_budgets(result), [])
        self.assertIn('no situation of 30 pictures', fe.format_result(result))

    def test_game_speed_budget(self):
        result = self.evaluate([good(60, 40.0, ticks=1)])    # 25 FPS, one tick of 33.3 ms per 40 ms = 83 %
        self.assertIn('game_speed', fe.failing_budgets(result))

    def test_json_and_exit_status(self):
        with tempfile.TemporaryDirectory() as d:
            make_run(Path(d) / 'pass', [good(60, 30.0)])
            make_run(Path(d) / 'fail', [good(60, 60.0)])
            self.assertEqual(fe.main([str(Path(d) / 'pass')]), 0)
            self.assertEqual(fe.main([str(Path(d) / 'fail')]), 1)
            self.assertEqual(fe.main([str(Path(d) / 'missing')]), 2)
            import contextlib
            import io
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                code = fe.main([str(Path(d) / 'pass'), '--json'])
            self.assertEqual(code, 0)
            data = json.loads(out.getvalue())
            self.assertEqual(data[0]['cases'][0]['situations'][0]['name'], 'walk paused=0 event=0')

    def test_checksum_mismatch_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            folder = make_run(Path(d) / 'r', [good(60)])
            with (folder / 'summary.csv').open('a') as out:
                out.write('tampered\n')
            run = fc.Run(folder, verify=True)
            with self.assertRaises(fc.RunError):
                fe.evaluate_run(run, BUDGET)

    def test_latest_run_per_room(self):
        with tempfile.TemporaryDirectory() as d:
            make_run(Path(d) / 'a', [good()], date='2026-12-01 10:00:00')
            make_run(Path(d) / 'b', [good()], date='2026-12-02 10:00:00')
            make_run(Path(d) / 'c', [good()], room=3, date='2026-12-01 10:00:00', build='other')
            runs = fc.expand_runs([d], latest_per_room=True)
            self.assertEqual(sorted(r.id for r in runs), ['b', 'c'])
            self.assertEqual([r.id for r in fc.expand_runs([d], build='other')], ['c'])


if __name__ == '__main__':
    unittest.main()
