#!/usr/bin/env python3
"""Run-to-run noise of forge.test figures, from repeated runs of the same case and build.

    python3 -I Tools/3ds/forge_noise.py RUN_DIR... [--json] [--min-runs 2] [--write-model noise.json]

Runs are grouped by (build, stage, room, point, form) of each case; a group needs at least
``--min-runs`` runs.  For every situation (same name in every run of the group) and every figure the
tool prints the number of runs, mean, sample standard deviation (n - 1) and the coefficient of
variation.  ``--write-model`` stores the pooled relative deviation of each figure (pooled over all
situations of all groups, weighted by n - 1) so that ``forge_ab.py --noise`` can judge a single pair
of runs against what repetition really costs.

The figures: FPS, worst 2 s window, p95 and p99 picture time, share over 50 ms, mean picture time,
exec / update / paint / draw / GPU / GPU-wait milliseconds, logic ticks per picture, draws; per case also
the load time.  Only the standard library is used.
"""
import argparse
import json
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

FIGURES = ('fps', 'worst_2s_fps', 'p95_ms', 'p99_ms', 'over50_share', 'mean_ms', 'exec_ms', 'update_ms',
           'paint_ms', 'draw_ms', 'gpu_ms', 'gpu_wait_ms', 'logic_ticks_per_picture', 'draws')


def collect(runs, budget):
    """{group: {situation: {figure: [value per run]}}} and {group: [load_s per run]}."""
    groups, loads, members = {}, {}, {}
    for run in runs:
        situations = fc.find_situations(run, budget['situation_phases'])
        for case in fc.run_cases(run):
            figures = fc.case_figures(run, case)
            group = (run.build, figures['stage'], figures['room'], figures['point'], figures['form'])
            members.setdefault(group, set()).add(run.id)
            if figures.get('load_s') is not None:
                loads.setdefault(group, []).append(figures['load_s'])
            for situation in situations:
                if situation.case != case:
                    continue
                metrics = fc.situation_metrics(situation)
                if metrics['n'] < budget['min_pictures']:
                    continue
                store = groups.setdefault(group, {}).setdefault(situation.name, {})
                for name in FIGURES:
                    if metrics.get(name) is not None:
                        store.setdefault(name, []).append(metrics[name])
    return groups, loads, members


def summarize(values):
    n = len(values)
    centre = fc.mean(values)
    deviation = fc.stdev(values)
    return {'n': n, 'mean': centre, 'sd': deviation,
            'cv': (deviation / abs(centre)) if deviation is not None and centre else None}


def pooled_model(groups, loads, min_runs):
    """Pooled relative and absolute standard deviation per figure (weights n - 1)."""
    numerator, relative, weight = {}, {}, {}
    for situations in groups.values():
        for figures in situations.values():
            for name, values in figures.items():
                if len(values) < min_runs:
                    continue
                s = summarize(values)
                if s['sd'] is None or not s['mean']:
                    continue
                df = len(values) - 1
                numerator[name] = numerator.get(name, 0.0) + df * s['sd'] ** 2
                relative[name] = relative.get(name, 0.0) + df * (s['sd'] / abs(s['mean'])) ** 2
                weight[name] = weight.get(name, 0) + df
    model = {name: {'abs_sd': math.sqrt(numerator[name] / weight[name]),
                    'rel_sd': math.sqrt(relative[name] / weight[name]), 'df': weight[name]} for name in weight}
    load_num = load_rel = load_df = 0.0
    for values in loads.values():
        s = summarize(values)
        if len(values) >= min_runs and s['sd'] is not None and s['mean']:
            load_num += (len(values) - 1) * s['sd'] ** 2
            load_rel += (len(values) - 1) * (s['sd'] / s['mean']) ** 2
            load_df += len(values) - 1
    if load_df:
        model['load_s'] = {'abs_sd': math.sqrt(load_num / load_df), 'rel_sd': math.sqrt(load_rel / load_df), 'df': load_df}
    return model


def build_report(runs, budget, min_runs=2):
    groups, loads, members = collect(runs, budget)
    usable = {g: s for g, s in groups.items() if len(members[g]) >= min_runs}
    report = {'groups': [], 'model': pooled_model(usable, {g: v for g, v in loads.items() if g in usable}, min_runs)}
    for group in sorted(usable):
        entry = {'build': group[0], 'room': f'{group[1]}/{group[2]}', 'point': group[3], 'form': group[4],
                 'runs': len(members[group]), 'situations': {}}
        if group in loads and len(loads[group]) >= min_runs:
            entry['load_s'] = summarize(loads[group])
        for name, figures in usable[group].items():
            entry['situations'][name] = {f: summarize(v) for f, v in figures.items() if len(v) >= min_runs}
        report['groups'].append(entry)
    return report


def format_report(report):
    lines = []
    shown = ('fps', 'worst_2s_fps', 'p95_ms', 'mean_ms', 'paint_ms', 'update_ms')
    for group in report['groups']:
        lines.append(f"{group['build']}  {group['room']} point {group['point']} {group['form']}  ({group['runs']} runs)")
        if 'load_s' in group:
            s = group['load_s']
            lines.append(f"  load_s: mean {s['mean']:.2f} sd {fc.fmt(s['sd'], 2)}")
        lines.append(f"  {'situation':26} " + ' '.join(f'{name + " mean/sd":>20}' for name in shown))
        for name, figures in group['situations'].items():
            cells = [f"{figures[f]['mean']:9.2f} /{fc.fmt(figures[f]['sd'], 2):>7}" if f in figures else f"{'-':>18}" for f in shown]
            lines.append(f'  {name:26} ' + ' '.join(f'{c:>20}' for c in cells))
    lines.append('pooled noise (relative sd, absolute sd, degrees of freedom):')
    for name, value in sorted(report['model'].items()):
        lines.append(f"  {name:26} {value['rel_sd'] * 100:6.2f} %  {value['abs_sd']:8.3f}  df {value['df']}")
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--json', action='store_true')
    parser.add_argument('--min-runs', type=int, default=2)
    parser.add_argument('--write-model', type=Path, help='store the pooled noise model for forge_ab.py --noise')
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        runs = fc.expand_runs(args.runs, args.build, False, verify=args.verify)
        report = build_report(runs, budget, args.min_runs)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_noise: {error}', file=sys.stderr)
        return 2
    if not report['groups']:
        print('forge_noise: no case was run at least %d times with the same build' % args.min_runs, file=sys.stderr)
        return 2
    if args.write_model:
        args.write_model.write_text(json.dumps({'groups': len(report['groups']), 'figures': report['model']}, indent=1))
    print(json.dumps(report, indent=1) if args.json else format_report(report))
    return 0


if __name__ == '__main__':
    sys.exit(main())
