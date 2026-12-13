import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_noise as fn
from forge_fixture import make_run

BUDGET = fc.load_budgets()


class NoiseTest(unittest.TestCase):
    def test_standard_deviation_of_repeated_runs(self):
        with tempfile.TemporaryDirectory() as d:
            for i, ms in enumerate((40.0, 42.0, 44.0)):
                make_run(Path(d) / f'r{i}', [dict(phase='walk', count=60, ms=ms)], build='b')
            make_run(Path(d) / 'other', [dict(phase='walk', count=60, ms=90.0)], build='c')   # a different build: own group
            runs = fc.expand_runs([d])
            report = fn.build_report(runs, BUDGET)
            self.assertEqual(len(report['groups']), 1)
            group = report['groups'][0]
            self.assertEqual(group['runs'], 3)
            mean_ms = group['situations']['walk paused=0 event=0']['mean_ms']
            self.assertAlmostEqual(mean_ms['mean'], 42.0, places=2)
            self.assertAlmostEqual(mean_ms['sd'], 2.0, places=2)          # sample sd of 40, 42, 44
            self.assertAlmostEqual(report['model']['mean_ms']['abs_sd'], 2.0, places=2)
            self.assertGreater(report['model']['mean_ms']['rel_sd'], 0.04)

    def test_single_runs_give_no_report_and_exit_status(self):
        with tempfile.TemporaryDirectory() as d:
            make_run(Path(d) / 'only', [dict(phase='walk', count=60, ms=40.0)])
            self.assertEqual(fn.main([d]), 2)

    def test_model_file(self):
        with tempfile.TemporaryDirectory() as d:
            for i, ms in enumerate((40.0, 44.0)):
                make_run(Path(d) / f'r{i}', [dict(phase='walk', count=60, ms=ms)], load_s=9.0 + i)
            out = Path(d) / 'noise.json'
            self.assertEqual(fn.main([d, '--write-model', str(out)]), 0)
            model = json.loads(out.read_text())
            self.assertIn('mean_ms', model['figures'])
            self.assertIn('load_s', model['figures'])


if __name__ == '__main__':
    unittest.main()
