import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_evaluate as fe
import forge_triage as ft
from forge_fixture import make_run

BUDGET = fc.load_budgets()


def triage(segments, **kw):
    with tempfile.TemporaryDirectory() as d:
        run = fc.Run(make_run(Path(d) / 'r', segments, **kw))
        return ft.triage_result(fe.evaluate_run(run, BUDGET), run)


def seg(phase='walk', count=90, ms=50.0, **cols):
    return dict(phase=phase, count=count, ms=ms, ticks=1, cols=cols)


class TriageTest(unittest.TestCase):
    def only(self, records):
        self.assertEqual(len(records), 1, records)
        return records[0]

    def test_paint_dominates(self):
        record = self.only(triage([seg(paint_ms=30.0, update_ms=5.0, gpu_ms=20.0, gpu_wait_ms=1.0)]))
        self.assertEqual(record['cause'], 'paint')
        self.assertAlmostEqual(record['recover_mean_ms'], 10.0, places=1)

    def test_update_dominates_is_logic(self):
        record = self.only(triage([seg(paint_ms=10.0, update_ms=28.0, gpu_ms=20.0, gpu_wait_ms=1.0)]))
        self.assertEqual(record['cause'], 'logic')

    def test_two_tick_pictures_drive_the_miss(self):
        # one-tick pictures take 30 ms, two-tick pictures 100 ms: mean ~44 ms, one-tick alone passes
        ms = [30.0] * 6 + [100.0, 100.0]
        ticks = [1] * 6 + [2, 2]
        segment = dict(phase='walk', count=96, ms=ms, ticks=ticks, cols=dict(paint_ms=20.0, update_ms=8.0, gpu_ms=15.0, gpu_wait_ms=1.0))
        record = self.only(triage([segment]))
        self.assertEqual(record['cause'], 'logic')
        self.assertIn('two-tick', record['evidence'])

    def test_gpu_bound(self):
        record = self.only(triage([seg(paint_ms=15.0, update_ms=5.0, gpu_ms=46.0, gpu_wait_ms=12.0)]))
        self.assertEqual(record['cause'], 'gpu')
        self.assertFalse(record['game_thread_can_reach'])

    def test_hitch_when_mean_is_fine(self):
        ms = [20.0] * 9 + [150.0]
        record = self.only(triage([dict(phase='walk', count=100, ms=ms, ticks=1, cols=dict(paint_ms=12.0, gpu_ms=15.0))]))
        self.assertEqual(record['cause'], 'hitch')
        self.assertIsNotNone(record['recover_p95_ms'])

    def test_paused_is_2d(self):
        record = self.only(triage([dict(phase='menu', count=90, ms=60.0, flags=8, ticks=0,
                                        cols=dict(paint_ms=30.0, update_ms=1.0))]))
        self.assertEqual(record['cause'], '2d')

    def test_slow_load_is_a_case_cause(self):
        records = triage([dict(phase='walk', count=60, ms=30.0)], load_s=15.0)
        self.assertEqual([r['cause'] for r in records], ['load'])

    def test_top_owners_share_and_estimate(self):
        owners = lambda frame: [(254, 60, 9000), (733, 10, 2000)]
        record = self.only(triage([seg(paint_ms=30.0, update_ms=5.0, gpu_ms=20.0, gpu_wait_ms=1.0)], owners=owners))
        first = record['owners'][0]
        self.assertEqual(first['name'], 'Link')
        self.assertAlmostEqual(first['share'], 0.6, places=2)           # 60 of 100 draws per picture
        self.assertAlmostEqual(first['est_paint_ms'], 18.0, places=1)   # 0.6 x 30 ms
        self.assertEqual(record['owners'][1]['name'], 'room model')

    def test_owner_share_stays_under_one_when_the_shadow_pass_inflates_link(self):
        owners = lambda frame: [(254, 128, 33000), (733, 50, 19000)]       # 178 listed against a draws column of 100
        record = self.only(triage([seg(paint_ms=30.0, update_ms=5.0, gpu_ms=20.0, gpu_wait_ms=1.0)], owners=owners))
        self.assertAlmostEqual(record['owners'][0]['share'], 128 / 178, places=3)

    def test_passing_run_has_no_records(self):
        self.assertEqual(triage([dict(phase='walk', count=60, ms=30.0)]), [])


if __name__ == '__main__':
    unittest.main()
