#!/usr/bin/env python3
"""Compare two forge.test runs, or the alternating blocks of an in-run ``ab.csv``.

    python3 -I Tools/3ds/forge_ab.py RUN_A RUN_B [--noise noise.json] [--json]
    python3 -I Tools/3ds/forge_ab.py --blocks RUN [--noise noise.json] [--json]

For each figure the tool prints the difference (B - A, or flipped - baseline), its standard error and
a verdict: ``better``, ``worse`` or ``within noise``.  A change counts only when it exceeds two
standard errors (|difference| > 2 x SE); the verdict also needs the right sign for the figure
(lower is better for times and draw counts, higher for FPS and game speed).

How the deviation is estimated
------------------------------
Two runs (one pair):  each situation's mean picture time gets a standard error by *batch means*
(batches of 16 consecutive pictures, which spans the lag-4 HUD cycle and runs of two-tick pictures;
sd of the batch means over sqrt(batches)); the 95th percentile gets a moving-block bootstrap error
(200 resamples, blocks of 16).  SE of the difference = sqrt(SE_A^2 + SE_B^2).  This is the noise
*inside* a run; it ignores run-to-run variation (different save state, different positions), so
with one pair it is a lower bound and a verdict of ``better`` / ``worse`` is only as good as the
two runs are alike.  Give ``--noise`` (written by ``forge_noise.py --write-model`` from repeated runs)
and the tool uses the larger of the two: relative run-to-run sd x the mean, times sqrt(2) for a
difference.  With repeated runs the honest figure is the noise model, not the single pair.

Measured on the round-1 data (1,053 consecutive same-build run pairs, mean picture time):
batch means alone call 35 % of the pairs ``better`` or ``worse`` although nothing changed (the
expected rate for a 2-sigma rule is 5 %); with the noise model the rate is 4.9 %.  So the command line uses
``forge_noise_model.json`` (pooled run-to-run deviations of round 1, written by ``forge_noise.py
--write-model``) unless ``--no-noise-model`` is given or ``--noise`` names another file; rebuild that file when
the build changes the picture-time level (relative deviations are about 8 % of the mean picture time).

In-run blocks (``ab.csv``, blocks alternate state 0, 1, 0[, 1, 0]):  the effect is the mean of the
state-1 blocks minus the mean of the state-0 blocks.  The block-to-block sd is the pooled sd inside
each state (needs two blocks of one state; the 0,1,0 layout gives one degree of freedom, so the
estimate is crude and is reported as such); SE = sd x sqrt(1/n0 + 1/n1).  ``--noise`` raises the sd
to the run-to-run model when that is larger.  A ``drift`` column gives (last baseline block - first
baseline block): when it is as large as the effect, treat the effect as drift.  Blocks whose pose
(position or yaw) differ beyond ``--pose-tolerance`` are flagged: they do not measure the same view.
"""
import argparse
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

# figure -> (label, True when lower is better, None for information only)
DIRECTION = {'mean_ms': True, 'p95_ms': True, 'exec_ms': True, 'update_ms': True, 'paint_ms': True, 'draw_ms': True,
             'gpu_ms': True, 'gpu_wait_ms': True, 'draws': True, 'ticks': None, 'fps': False, 'game_speed_pct': False,
             'over50_share': True, 'load_s': True}
SIGMAS = 2.0


def verdict(difference, se, lower_is_better):
    """'better' / 'worse' / 'within noise' for one figure."""
    if difference is None or se is None or lower_is_better is None:
        return 'n/a'
    if se == 0:
        return 'within noise' if difference == 0 else ('better' if (difference < 0) == lower_is_better else 'worse')
    if abs(difference) <= SIGMAS * se:
        return 'within noise'
    return 'better' if (difference < 0) == lower_is_better else 'worse'


def noise_sd(model, figure, level):
    """Run-to-run sd of one run's figure at ``level`` from a noise model, or None."""
    entry = (model or {}).get('figures', {}).get(figure)
    if not entry:
        return None
    return entry['rel_sd'] * abs(level) if level else entry['abs_sd']


def compare_values(figure, a, b, se_a, se_b, model=None):
    difference = b - a
    components = [x for x in (se_a, se_b) if x is not None]
    se = math.sqrt(sum(x * x for x in components)) if len(components) == 2 else None
    source = 'batch'
    sd = noise_sd(model, figure, (a + b) / 2)
    if sd is not None:
        modelled = math.sqrt(2.0) * sd
        if se is None or modelled > se:
            se, source = modelled, 'noise model'
    return {'figure': figure, 'a': a, 'b': b, 'difference': difference, 'se': se, 'se_source': source if se is not None else None,
            'verdict': verdict(difference, se, DIRECTION.get(figure))}


def situation_series(situation):
    """Per-picture series of a situation for the error estimates."""
    pictures = situation.pictures
    return {'mean_ms': [fc.ticks_to_ms(t) for _, t in pictures],
            'exec_ms': fc.column([r for r, _ in pictures], 'exec_ms'),
            'update_ms': fc.column([r for r, _ in pictures], 'update_ms'),
            'paint_ms': fc.column([r for r, _ in pictures], 'paint_ms'),
            'gpu_ms': fc.column([r for r, _ in pictures], 'gpu_ms'),
            'gpu_wait_ms': fc.column([r for r, _ in pictures], 'gpu_wait_ms'),
            'draws': fc.column([r for r, _ in pictures], 'draws')}


def compare_situations(sa, sb, model=None):
    ma, mb = fc.situation_metrics(sa), fc.situation_metrics(sb)
    series_a, series_b = situation_series(sa), situation_series(sb)
    rows = []
    for figure in ('mean_ms', 'exec_ms', 'update_ms', 'paint_ms', 'gpu_ms', 'gpu_wait_ms', 'draws'):
        a, b = fc.mean(series_a[figure]), fc.mean(series_b[figure])
        if a is None or b is None:
            continue
        rows.append(compare_values(figure, a, b, fc.batch_means_se(series_a[figure]),
                                   fc.batch_means_se(series_b[figure]), model))
    p95 = lambda values: fc.percentile(values, 0.95)
    rows.append(compare_values('p95_ms', ma['p95_ms'], mb['p95_ms'],
                               fc.block_bootstrap_se(series_a['mean_ms'], p95),
                               fc.block_bootstrap_se(series_b['mean_ms'], p95), model))
    fps = {'figure': 'fps', 'a': ma['fps'], 'b': mb['fps'], 'difference': mb['fps'] - ma['fps'], 'se': None, 'se_source': None}
    mean_row = rows[0]
    if mean_row['se'] is not None:
        # first-order: d(FPS) = FPS^2 / 1000 x d(ms)
        fps['se'] = (mean_row['se'] * ((ma['fps'] + mb['fps']) / 2) ** 2 / 1000.0)
        fps['se_source'] = mean_row['se_source']
    fps['verdict'] = verdict(fps['difference'], fps['se'], False)
    rows.insert(0, fps)
    return rows


def compare_runs(run_a, run_b, budget, model=None):
    """Rows for every situation present in both runs (cases matched by stage/room/point/form, else by id)."""
    found_a = fc.find_situations(run_a, budget['situation_phases'])
    found_b = fc.find_situations(run_b, budget['situation_phases'])

    def key(run, case):
        f = fc.case_figures(run, case)
        return (f['stage'], f['room'], f['point'], f['form']) if f['stage'] else (case,)

    index_b = {}
    for s in found_b:
        index_b.setdefault((key(run_b, s.case), s.name), s)
    results = []
    for sa in found_a:
        sb = index_b.get((key(run_a, sa.case), sa.name))
        if sb is None or len(sa.pictures) < budget['min_pictures'] or len(sb.pictures) < budget['min_pictures']:
            continue
        results.append({'room': '/'.join(key(run_a, sa.case)[:2]), 'situation': sa.name,
                        'figures': compare_situations(sa, sb, model)})
    return results


# ---------------------------------------------------------------- in-run blocks
AB_FIGURES = ('mean_ms', 'p95_ms', 'exec_ms', 'update_ms', 'paint_ms', 'draw_ms', 'gpu_ms', 'gpu_wait_ms', 'draws', 'ticks')


def yaw_degrees(value):
    return value * 360.0 / 65536.0 if abs(value) > 360 else value


def pose_spread(blocks, tolerance_units, tolerance_degrees):
    """True when the blocks' position or yaw differ by more than the tolerances."""
    for axis in ('x', 'y', 'z'):
        values = [fc.number(b.get(axis)) for b in blocks]
        values = [v for v in values if v is not None]
        if values and max(values) - min(values) > tolerance_units:
            return True
    yaws = [fc.number(b.get('yaw')) for b in blocks]
    yaws = [yaw_degrees(v) % 360.0 for v in yaws if v is not None]
    if yaws:
        spread = max(yaws) - min(yaws)
        return min(spread, 360.0 - spread) > tolerance_degrees
    return False


def compare_blocks(rows, model=None, pose_units=50.0, pose_degrees=5.0):
    """Effect of flipping each switch in each (case, room, phase) group of ab.csv rows."""
    groups = {}
    for row in rows:
        groups.setdefault((row.get('case', ''), row.get('stage', ''), row.get('room', ''), row.get('phase', ''),
                           row.get('switch', '')), []).append(row)
    results = []
    for (case, stage, room, phase, switch), blocks in groups.items():
        blocks.sort(key=lambda r: fc.number(r.get('block'), 0))
        base = [b for b in blocks if fc.number(b.get('state')) == 0]
        flip = [b for b in blocks if fc.number(b.get('state')) == 1]
        if not base or not flip:
            continue
        entry = {'case': case, 'room': f'{stage}/{room}', 'phase': phase, 'switch': switch,
                 'blocks': [int(fc.number(b.get('block'), 0)) for b in blocks],
                 'pictures': sum(fc.number(b.get('pictures'), 0) for b in blocks),
                 'pose_differs': pose_spread(blocks, pose_units, pose_degrees), 'figures': []}
        for figure in AB_FIGURES:
            a_values = [fc.number(b.get(figure)) for b in base]
            b_values = [fc.number(b.get(figure)) for b in flip]
            if None in a_values or None in b_values or not a_values or not b_values:
                continue
            a, b = fc.mean(a_values), fc.mean(b_values)
            # pooled sd of the block means inside each state
            ss = df = 0
            for values in (a_values, b_values):
                if len(values) > 1:
                    ss += sum((v - fc.mean(values)) ** 2 for v in values)
                    df += len(values) - 1
            sd = math.sqrt(ss / df) if df else None
            se = sd * math.sqrt(1.0 / len(a_values) + 1.0 / len(b_values)) if sd is not None else None
            source = 'blocks' if se is not None else None
            modelled_sd = noise_sd(model, figure, (a + b) / 2)
            if modelled_sd is not None:
                # block means are means of many pictures: the model's run-level sd is the honest scale
                modelled = modelled_sd * math.sqrt(1.0 / len(a_values) + 1.0 / len(b_values))
                if se is None or modelled > se:
                    se, source = modelled, 'noise model'
            drift = (a_values[-1] - a_values[0]) if len(a_values) > 1 else None
            entry['figures'].append({
                'figure': figure, 'baseline': a, 'flipped': b, 'difference': b - a, 'se': se, 'se_source': source,
                'degrees_of_freedom': df, 'drift': drift, 'verdict': verdict(b - a, se, DIRECTION.get(figure))})
        results.append(entry)
    return results


# ---------------------------------------------------------------- output
def format_comparison(results):
    lines = [f"{'room':12} {'situation':26} {'figure':12} {'A':>9} {'B':>9} {'B-A':>8} {'SE':>7}  verdict"]
    for item in results:
        for r in item['figures']:
            lines.append(f"{item['room']:12} {item['situation']:26} {r['figure']:12} {r['a']:9.2f} {r['b']:9.2f} "
                         f"{r['difference']:+8.2f} {fc.fmt(r['se'], 2):>7}  {r['verdict']}")
    return '\n'.join(lines)


def format_blocks(results):
    lines = []
    for item in results:
        warn = '  POSE DIFFERS between blocks' if item['pose_differs'] else ''
        lines.append(f"{item['room']} {item['phase']}  switch {item['switch']}  blocks {item['blocks']}  "
                     f"{item['pictures']:.0f} pictures{warn}")
        for r in item['figures']:
            crude = '  (1 degree of freedom: crude)' if r['degrees_of_freedom'] == 1 else ''
            lines.append(f"  {r['figure']:12} base {r['baseline']:9.2f} flipped {r['flipped']:9.2f} diff {r['difference']:+8.2f} "
                         f"SE {fc.fmt(r['se'], 2):>6} drift {fc.fmt(r['drift'], 2):>6}  {r['verdict']}{crude}")
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='*', type=Path, help='two run folders (A then B), or one with --blocks')
    parser.add_argument('--blocks', action='store_true', help='compare the blocks of the run\'s ab.csv')
    parser.add_argument('--noise', type=Path, help='noise model from forge_noise.py --write-model '
                        '(default: forge_noise_model.json next to this tool)')
    parser.add_argument('--no-noise-model', action='store_true', help='use the batch-means error only (35 %% false alarms on round 1)')
    parser.add_argument('--pose-tolerance', type=float, default=50.0, help='position units allowed between blocks')
    parser.add_argument('--json', action='store_true')
    parser.add_argument('--fail-on-worse', action='store_true', help='exit status 1 when any figure is worse')
    parser.add_argument('--budgets')
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        noise = args.noise or (None if args.no_noise_model else fc.TOOLS_DIR / 'forge_noise_model.json')
        model = json.loads(noise.read_text()) if noise and noise.is_file() else None
        if args.blocks:
            if len(args.runs) != 1:
                parser.error('--blocks takes one run folder')
            rows = fc.Run(args.runs[0]).csv('ab.csv')
            if not rows:
                print('forge_ab: no ab.csv in the run', file=sys.stderr)
                return 2
            results = compare_blocks(rows, model, args.pose_tolerance)
            text = format_blocks(results)
            worse = any(r['verdict'] == 'worse' for item in results for r in item['figures'])
        else:
            if len(args.runs) != 2:
                parser.error('give two run folders')
            results = compare_runs(fc.Run(args.runs[0]), fc.Run(args.runs[1]), budget, model)
            text = format_comparison(results)
            worse = any(r['verdict'] == 'worse' for item in results for r in item['figures'])
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_ab: {error}', file=sys.stderr)
        return 2
    if not results:
        print('forge_ab: nothing to compare', file=sys.stderr)
        return 2
    print(json.dumps(results, indent=1) if args.json else text)
    return 1 if (args.fail_on_worse and worse) else 0


if __name__ == '__main__':
    sys.exit(main())
