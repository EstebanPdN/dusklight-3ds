#!/usr/bin/env python3
"""Version-2 pass rule for forge.test run folders.

    python3 -I Tools/3ds/forge_evaluate.py RUN_DIR... [--json] [--budgets FILE] [--latest-per-room] [--build NAME]

Each argument is a run folder or a folder of run folders.  A run is judged case by case and
situation by situation (phase x paused x event, plus the four ``view N`` holds); a situation with
fewer than ``min_pictures`` pictures is shown but not judged.

Budgets (``forge_budgets.json``, draft values of the version-2 rule):

* per situation: mean FPS > 25; no sustained window under 20 FPS (``forge_common.sustained_window``: every window
  of two seconds or more, monotonic in picture time);
  95th percentile picture time <= 50 ms; pictures over 50 ms <= 3 % of the situation;
  game speed >= 98 % (logic ticks x 33.3 ms over wall time).
* per case: load <= 12 s; audio underruns = 0; lowest game heap free >= 4096 KB;
  lowest linear free >= 2048 KB; rejected draws = 0.
* reported but not budgeted: degraded draws, 99th percentile, worst 2 s window, coverage columns.

Version 1 (read-room.py / evaluate.py) judged only "mean FPS > 25 and no sustained window"; the other
budgets are new.  A case with no situation of at least ``min_pictures`` pictures has no evidence and counts as open.
Exit status: 0 every run passes, 1 at least one budget fails, 2 no readable run or
a usage problem.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402
import forge_guards as fg  # noqa: E402


def judge_situation(figures, budget):
    """Failing budgets of one situation as a list of dicts (name, value, limit, text)."""
    rules = budget['situation']
    failures = []

    def fail(name, value, limit, text):
        failures.append({'budget': name, 'value': value, 'limit': limit, 'text': text})

    if figures['fps'] is not None and not figures['fps'] > rules['mean_fps_min']:
        fail('mean_fps', figures['fps'], rules['mean_fps_min'],
             f"mean {figures['fps']:.2f} FPS (needs > {rules['mean_fps_min']})")
    if figures['sustained_fps'] is not None:
        fail('sustained_window', figures['sustained_fps'], rules['sustained_fps_floor'],
             f"sustained window at {figures['sustained_fps']:.2f} FPS (floor {rules['sustained_fps_floor']})")
    # Hitches: a picture of three refreshes is exactly 50 ms, so a 25-30 FPS situation always has some
    # pictures a little over 50 ms.  The budget counts the pictures that stay four refreshes or more.
    limit = rules.get('slow_picture_share_max')
    if limit is not None and figures.get('slow_share') is not None and figures['slow_share'] > limit:
        fail('slow_pictures', figures['slow_share'], limit,
             f"{figures['slow_share'] * 100:.1f} % of pictures stay four refreshes or more, "
             f"over {fc.SLOW_PICTURE_MS:.1f} ms (max {limit * 100:g} %)")
    limit = rules.get('p95_ms_max')
    if limit is not None and figures['p95_ms'] is not None and figures['p95_ms'] > limit:
        fail('p95_ms', figures['p95_ms'], limit, f"p95 picture {figures['p95_ms']:.1f} ms (max {limit})")
    limit = rules.get('over_50ms_share_max')
    if limit is not None and figures['over50_share'] is not None and figures['over50_share'] > limit:
        fail('over_50ms', figures['over50_share'], limit,
             f"{figures['over50_share'] * 100:.1f} % of pictures over 50 ms (max {limit * 100:g} %)")
    if figures['game_speed_pct'] is not None and figures['game_speed_pct'] < rules['game_speed_pct_min']:
        fail('game_speed', figures['game_speed_pct'], rules['game_speed_pct_min'],
             f"game speed {figures['game_speed_pct']:.1f} % (min {rules['game_speed_pct_min']})")
    return failures


def judge_case(figures, budget):
    rules = budget['case']
    failures = []

    def fail(name, value, limit, text):
        failures.append({'budget': name, 'value': value, 'limit': limit, 'text': text})

    if figures.get('load_s') is not None and figures['load_s'] > rules['load_s_max']:
        fail('load_s', figures['load_s'], rules['load_s_max'], f"load {figures['load_s']:.1f} s (max {rules['load_s_max']})")
    if figures.get('audio_underruns') is not None and figures['audio_underruns'] > rules['audio_underruns_max']:
        fail('audio_underruns', figures['audio_underruns'], rules['audio_underruns_max'],
             f"{figures['audio_underruns']:g} audio underruns (max {rules['audio_underruns_max']})")
    if figures.get('game_free_kb') is not None and figures['game_free_kb'] < rules['game_free_kb_min']:
        fail('game_free_kb', figures['game_free_kb'], rules['game_free_kb_min'],
             f"game heap free {figures['game_free_kb']:.0f} KB (min {rules['game_free_kb_min']})")
    if figures.get('linear_free_kb') is not None and figures['linear_free_kb'] < rules['linear_free_kb_min']:
        fail('linear_free_kb', figures['linear_free_kb'], rules['linear_free_kb_min'],
             f"linear free {figures['linear_free_kb']:.0f} KB (min {rules['linear_free_kb_min']})")
    if figures.get('rejected') is not None and figures['rejected'] > rules['rejected_max']:
        fail('rejected', figures['rejected'], rules['rejected_max'],
             f"{figures['rejected']:g} rejected draws (max {rules['rejected_max']})")
    return failures


def evaluate_run(run, budget, registry=None):
    """Judge one run.  Returns a dict (JSON-ready except the ``situation`` objects kept under ``_objects``)."""
    cases = []
    situations = fc.find_situations(run, budget['situation_phases'])
    for case in fc.run_cases(run):
        figures = fc.case_figures(run, case)
        entries = []
        for situation in situations:
            if situation.case != case:
                continue
            metrics = fc.situation_metrics(situation)
            judged = metrics['n'] >= budget['min_pictures']
            failures = judge_situation(metrics, budget) if judged else []
            entries.append({'name': situation.name, 'kind': situation.kind, 'phase': situation.phase,
                            'paused': situation.paused, 'event': situation.event, 'judged': judged,
                            'metrics': metrics, 'failures': failures, '_situation': situation})
        case_failures = judge_case(figures, budget)
        failing = [e['name'] for e in entries if e['failures']]
        judged = sum(1 for e in entries if e['judged'])
        # a case with no judged situation has no evidence: it is open, not passed
        cases.append({'case': case, 'figures': figures, 'situations': entries, 'failures': case_failures,
                      'judged_situations': judged, 'passed': judged > 0 and not case_failures and not failing})
    # Beta 03 guards R1-R5 (forge_guards.py): a run that fails one does not count, whatever its figures.
    guard = fg.check_run(run, registry if registry is not None else fg.load_registry())
    return {'run': run.id, 'build': run.build, 'date': run.date, 'state': run.state, 'cases': cases,
            'guards': guard, 'valid': not guard['failures'],
            'passed': bool(cases) and not guard['failures'] and all(c['passed'] for c in cases)}


def failing_budgets(result):
    """Sorted unique budget names that fail anywhere in a run result."""
    names = set()
    for case in result['cases']:
        names.update(f['budget'] for f in case['failures'])
        for entry in case['situations']:
            names.update(f['budget'] for f in entry['failures'])
    return sorted(names)


def to_json(result):
    """Result without the live objects."""
    def clean(value):
        if isinstance(value, dict):
            return {k: clean(v) for k, v in value.items() if not k.startswith('_')}
        if isinstance(value, list):
            return [clean(v) for v in value]
        return value
    return clean(result)


def format_result(result):
    lines = [f"{result['run']}  {fg.headline(result['guards'])}"]
    for case in result['cases']:
        f = case['figures']
        head = (f"{result['run']}  {f.get('stage', '')}/{f.get('room', '')} point {f.get('point', '')} "
                f"{f.get('form', '')}  build {result['build']}  case {case['case']}  status {f.get('status', '')}")
        lines.append(head)
        lines.append(f"  load {fc.fmt(f.get('load_s'))} s   underruns {fc.fmt(f.get('audio_underruns'), 0)}   "
                     f"game free {fc.fmt(f.get('game_free_kb'), 0)} KB   linear free {fc.fmt(f.get('linear_free_kb'), 0)} KB   "
                     f"rejected {fc.fmt(f.get('rejected'), 0)}   degraded {fc.fmt(f.get('degraded'), 0)}")
        covered = {k: f[k] for k in fc.COVERAGE_COLUMNS if k in f}
        if covered:
            lines.append('  coverage ' + '  '.join(f'{k}={fc.fmt(v, 2)}' for k, v in covered.items()))
        lines.append(f"  {'situation':26} {'n':>5} {'FPS':>6} {'2s':>6} {'sust':>6} {'p95':>6} {'p99':>6} {'>50':>5} "
                     f"{'tk/pic':>6} {'speed':>6}")
        for entry in case['situations']:
            m = entry['metrics']
            mark = '' if not entry['judged'] else ('  FAIL ' + ', '.join(f['budget'] for f in entry['failures'])
                                                    if entry['failures'] else '  ok')
            if not entry['judged']:
                mark = '  (short)'
            lines.append(f"  {entry['name']:26} {m['n']:5d} {fc.fmt(m['fps'], 2):>6} {fc.fmt(m['worst_2s_fps'], 2):>6} "
                         f"{fc.fmt(m['sustained_fps'], 2):>6} {fc.fmt(m['p95_ms']):>6} {fc.fmt(m['p99_ms']):>6} "
                         f"{m['over50']:5d} {fc.fmt(m['logic_ticks_per_picture'], 2):>6} {fc.fmt(m['game_speed_pct'], 0):>5}%{mark}")
        for failure in case['failures']:
            lines.append(f"  FAIL case: {failure['text']}")
        for entry in case['situations']:
            for failure in entry['failures']:
                lines.append(f"  FAIL {entry['name']}: {failure['text']}")
        names = sorted({f['budget'] for f in case['failures']} | {f['budget'] for e in case['situations'] for f in e['failures']})
        lines.append('  ' + ('PASS' if case['passed'] else 'OPEN: ' + (', '.join(names) or 'no situation of 30 pictures to judge')))
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path, help='run folders, or folders that contain run folders')
    parser.add_argument('--json', action='store_true', help='print JSON instead of the table')
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        runs = fc.expand_runs(args.runs, args.build, args.latest_per_room, verify=args.verify)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_evaluate: {error}', file=sys.stderr)
        return 2
    results = []
    for run in runs:
        try:
            results.append(evaluate_run(run, budget))
        except fc.RunError as error:
            print(f'forge_evaluate: {error}', file=sys.stderr)
    if not results:
        print('forge_evaluate: no readable run', file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps([to_json(r) for r in results], indent=1))
    else:
        for result in results:
            print(format_result(result))
        failed = [r for r in results if not r['passed']]
        invalid = [r for r in results if not r['valid']]
        print(f'{len(results) - len(failed)} of {len(results)} runs pass the version-2 rule; '
              f'{len(invalid)} invalid under guards R1-R5 (they do not count)')
    return 0 if all(r['passed'] for r in results) else 1


if __name__ == '__main__':
    sys.exit(main())
