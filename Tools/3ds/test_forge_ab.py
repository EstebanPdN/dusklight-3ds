import contextlib
import io
import json
import random
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_ab as fa
import forge_common as fc
from forge_fixture import make_run

BUDGET = fc.load_budgets()


def jitter(base, seed, count=240, spread=3.0):
    generator = random.Random(seed)
    return [base + generator.uniform(-spread, spread) for _ in range(count)]


def run(folder, base, seed, **cols):
    return make_run(folder, [dict(phase='walk', count=240, ms=jitter(base, seed), cols=cols)])


class VerdictTest(unittest.TestCase):
    def test_two_standard_errors_rule(self):
        self.assertEqual(fa.verdict(-5.0, 2.0, True), 'better')
        self.assertEqual(fa.verdict(5.0, 2.0, True), 'worse')
        self.assertEqual(fa.verdict(3.9, 2.0, True), 'within noise')
        self.assertEqual(fa.verdict(3.0, 1.0, False), 'better')       # FPS up is better
        self.assertEqual(fa.verdict(1.0, None, True), 'n/a')


class TwoRunTest(unittest.TestCase):
    def compare(self, a, b, model=None):
        return fa.compare_runs(fc.Run(a), fc.Run(b), BUDGET, model)

    def test_clear_improvement_and_regression(self):
        with tempfile.TemporaryDirectory() as d:
            slow = run(Path(d) / 'slow', 50.0, 1)
            fast = run(Path(d) / 'fast', 40.0, 2)
            figures = {r['figure']: r for r in self.compare(slow, fast)[0]['figures']}
            self.assertAlmostEqual(figures['mean_ms']['difference'], -10.0, delta=1.0)
            self.assertEqual(figures['mean_ms']['verdict'], 'better')
            self.assertEqual(figures['fps']['verdict'], 'better')
            worse = {r['figure']: r for r in self.compare(fast, slow)[0]['figures']}
            self.assertEqual(worse['mean_ms']['verdict'], 'worse')

    def test_small_difference_is_within_noise(self):
        with tempfile.TemporaryDirectory() as d:
            a = run(Path(d) / 'a', 40.0, 1, paint_ms=20.0)
            b = run(Path(d) / 'b', 40.05, 2, paint_ms=20.0)
            figures = {r['figure']: r for r in self.compare(a, b)[0]['figures']}
            self.assertEqual(figures['mean_ms']['verdict'], 'within noise')
            self.assertEqual(figures['paint_ms']['verdict'], 'within noise')

    def test_noise_model_widens_the_error_of_one_pair(self):
        with tempfile.TemporaryDirectory() as d:
            a = run(Path(d) / 'a', 40.0, 1)
            b = run(Path(d) / 'b', 38.0, 2)
            plain = {r['figure']: r for r in self.compare(a, b)[0]['figures']}
            self.assertEqual(plain['mean_ms']['verdict'], 'better')
            model = {'figures': {'mean_ms': {'rel_sd': 0.08, 'abs_sd': 3.0, 'df': 10}}}   # 8 % run-to-run
            noisy = {r['figure']: r for r in self.compare(a, b, model)[0]['figures']}
            self.assertEqual(noisy['mean_ms']['se_source'], 'noise model')
            self.assertEqual(noisy['mean_ms']['verdict'], 'within noise')

    def test_cli_exit_status(self):
        with tempfile.TemporaryDirectory() as d:
            a, b = run(Path(d) / 'a', 40.0, 1), run(Path(d) / 'b', 60.0, 2)
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(fa.main([str(a), str(b), '--fail-on-worse']), 1)
                self.assertEqual(fa.main([str(b), str(a), '--fail-on-worse']), 0)
                self.assertEqual(fa.main([str(a), str(b), '--json']), 0)
            self.assertIn('worse', out.getvalue())


def block(number, state, mean_ms, **extra):
    row = dict(case=1, stage='F_SP00', room=0, phase='walk', switch='feature', block=number, state=state,
               pictures=120, seconds=5, mean_ms=mean_ms, p95_ms=mean_ms + 8, paint_ms=mean_ms * 0.5, x=10, y=0, z=5, yaw=100)
    row.update(extra)
    return row


class BlockTest(unittest.TestCase):
    def test_alternating_blocks_effect(self):
        rows = [block(0, 0, 40.0), block(1, 1, 34.0), block(2, 0, 40.4), block(3, 1, 34.4), block(4, 0, 39.6)]
        result = fa.compare_blocks(rows)[0]
        figures = {r['figure']: r for r in result['figures']}
        self.assertAlmostEqual(figures['mean_ms']['difference'], -5.8, places=2)
        self.assertEqual(figures['mean_ms']['verdict'], 'better')
        self.assertEqual(figures['mean_ms']['degrees_of_freedom'], 3)
        self.assertFalse(result['pose_differs'])

    def test_noisy_blocks_give_no_verdict(self):
        rows = [block(0, 0, 40.0), block(1, 1, 39.0), block(2, 0, 44.0)]
        figure = {r['figure']: r for r in fa.compare_blocks(rows)[0]['figures']}['mean_ms']
        self.assertEqual(figure['verdict'], 'within noise')
        self.assertEqual(figure['degrees_of_freedom'], 1)
        self.assertEqual(figure['drift'], 4.0)

    def test_pose_difference_is_flagged_and_columns_may_be_missing(self):
        rows = [block(0, 0, 40.0), block(1, 1, 30.0, x=900), block(2, 0, 40.2)]
        for row in rows:
            del row['p95_ms']
        result = fa.compare_blocks(rows)[0]
        self.assertTrue(result['pose_differs'])
        self.assertNotIn('p95_ms', [r['figure'] for r in result['figures']])

    def test_cli_reads_ab_csv_of_a_run(self):
        with tempfile.TemporaryDirectory() as d:
            folder = make_run(Path(d) / 'r', [dict(phase='walk', count=60, ms=30.0)],
                              ab=[block(0, 0, 40.0), block(1, 1, 34.0), block(2, 0, 40.2), block(3, 1, 34.1), block(4, 0, 39.9)])
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(fa.main(['--blocks', str(folder)]), 0)
            self.assertIn('better', out.getvalue())
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fa.main(['--blocks', str(folder / 'missing')]), 2)


if __name__ == '__main__':
    unittest.main()
