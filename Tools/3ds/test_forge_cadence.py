import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_cadence as fcad
import forge_common as fc
from forge_fixture import make_run

BUDGET = fc.load_budgets()


class CadenceTest(unittest.TestCase):
    def test_refresh_counts(self):
        tick = lambda ms: round(ms * fc.CLOCK / 1000)
        self.assertEqual(fcad.refreshes(tick(16.7)), 1)
        self.assertEqual(fcad.refreshes(tick(33.4)), 2)
        self.assertEqual(fcad.refreshes(tick(41.0)), 2)
        self.assertEqual(fcad.refreshes(tick(42.0)), 3)
        self.assertEqual(fcad.refreshes(tick(5.0)), 1)

    def test_autocorrelation_finds_the_period(self):
        series = [40.0 + (6.0 if i % 4 == 0 else 0.0) for i in range(200)]
        r = fcad.autocorrelation([series], 12)
        self.assertGreater(r[3], 0.9)       # lag 4
        self.assertLess(r[0], 0.0)           # lag 1
        peaks = fcad.periodic_spikes([series], 12)
        self.assertEqual([p['lag'] for p in peaks], [4])          # lag 8 is a multiple: not reported again
        self.assertAlmostEqual(peaks[0]['amplitude'], 6.0, places=1)

    def test_flat_series_has_no_spikes(self):
        self.assertEqual(fcad.periodic_spikes([[40.0] * 100]), [])
        self.assertEqual(fcad.autocorrelation([[1.0, 2.0]], 4), [])

    def test_run_report_with_hud_cycle_in_paint(self):
        with tempfile.TemporaryDirectory() as d:
            paint = lambda i: 24.0 if i % 4 == 0 else 18.0
            run = fc.Run(make_run(Path(d) / 'r', [dict(phase='walk', count=160, ms=lambda i: 38.0 + (4.0 if i % 4 == 0 else 0.0),
                                                       cols=dict(paint_ms=paint))]))
            rows = fcad.cadence_of_run(run, BUDGET, ('mean_ms', 'paint_ms'))
            self.assertEqual(len(rows), 1)
            row = rows[0]
            self.assertEqual(row['spikes']['paint_ms'][0]['lag'], 4)
            self.assertEqual(row['spikes']['mean_ms'][0]['lag'], 4)
            self.assertAlmostEqual(row['shares'][2] + row['shares'][3] + row['shares'][1] + row['shares']['4+'], 1.0)
            self.assertIsNotNone(row['judder'])
            self.assertIn('lag 4', fcad.format_rows(rows))

    def test_steady_cadence_has_no_judder(self):
        with tempfile.TemporaryDirectory() as d:
            run = fc.Run(make_run(Path(d) / 'r', [dict(phase='walk', count=60, ms=33.4)]))
            row = fcad.cadence_of_run(run, BUDGET)[0]
            self.assertEqual(row['judder'], 0.0)
            self.assertEqual(row['even'], 1.0)
            self.assertAlmostEqual(row['mean_refreshes'], 2.0)

    def test_cli(self):
        with tempfile.TemporaryDirectory() as d:
            make_run(Path(d) / 'r', [dict(phase='walk', count=60, ms=33.4)])
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(fcad.main([d, '--json']), 0)
            self.assertEqual(json.loads(out.getvalue())[0]['situation'], 'walk paused=0 event=0')


if __name__ == '__main__':
    unittest.main()
