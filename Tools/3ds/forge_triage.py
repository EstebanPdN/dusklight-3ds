#!/usr/bin/env python3
"""Name a cause for every failing situation of forge.test runs, with draw owners and the cut needed.

    python3 -I Tools/3ds/forge_triage.py RUN_DIR... [--json] [--latest-per-room] [--build NAME]

Causes, tested in this order for a situation that fails a budget of ``forge_budgets.json``:

``load``    the case loads in more than ``load_s_max`` seconds (a case-level cause, shown once per case).
``2d``      the situation is paused (``scene_flags & 8``: menu or frozen dialogue).  Real data: the
            256 paused situations of round 1 average 87 draws and 1.9 ms of update, against 150 draws
            and 9.5 ms in play, so a miss there is the 2D layer, not the world.
``hitch``   the mean is fine (> 25 FPS) but percentiles, the share over 50 ms, the game speed or a
            sustained window fail.  Real data: 404 of the 1,705 failing situations have a good mean.
``gpu``     GPU busy >= 0.80 x picture time and the game thread waits for the GPU >= 0.15 x picture
            time.  Real data (3,163 judged situations): GPU busy / picture time has median 0.65, 90th
            percentile 0.80, 99th 0.89; the game-thread wait has median 2.9 ms and 95th percentile
            7.9 ms.  Both conditions together keep 17 of the 209 rooms with a slow situation (a looser
            0.80 alone would give 28, a stricter 0.90 only 3: the round-1 hand analysis found 3 of 130).
``logic``   ``update_ms >= paint_ms``, or two-tick pictures drive the miss: at least 10 % of the
            pictures run two logic ticks and the one-tick pictures alone average <= 40 ms (25 FPS).
            Real data: update/paint of failing situations has median 0.53 and 90th percentile 0.92,
            so update dominating is rare (89 situations); the two-tick test adds 159 more, in line
            with "73 % of hitches coincide with a 2-tick picture".
``paint``   everything else where the game-thread paint is the largest part of the picture
            (median 20.1 ms of a 37.3 ms picture in the real data).

Result on the 298 rooms of round 1 (latest run per room, build protocolo-v1): slowest-situation cause per room
169 paint, 23 logic, 17 gpu, 58 hitch, 1 2d (209 rooms have a situation at or under 25 FPS; the round-1 text counts
130 rooms by case average, a different cut).  Median cut to bring a slow situation to 25 FPS: 7.2 ms per picture
(90th percentile 18.7); per room the largest cut over its situations has median 10.6 ms (90th percentile 25.6).

Needed cut: ``recover_mean_ms`` = mean picture time - 40 ms (25 FPS); ``recover_sustained_ms`` = mean
picture time of the sustained window - 50 ms (20 FPS); ``recover_p95_ms`` = p95 - 50 ms.  The game thread can
get there alone only if the GPU floor (mean GPU busy time + 2 ms of presentation overhead, the median
of picture time - exec - wait in the real data is 1.8 ms) stays under 40 ms.  Owner milliseconds are
estimates: the owner's share of the draws times the mean paint time (about 142 us per draw on the console).

Owners come from ``play-draw-owners.csv`` (top 5 per picture).  Their draw counts include the shadow pass, so Link
can exceed the picture's ``draws`` column (128 against 102 in room R_SP01/4); the share is taken over the larger of
the column and the sum of the listed owners, which keeps it under 100 %; 254 is
Link and 733 the room model (owner = actor profile id + 1).
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402
import forge_evaluate as fe  # noqa: E402

THRESHOLDS = {
    'gpu_busy_share': 0.80,         # gpu_ms / mean picture ms
    'gpu_wait_share': 0.15,         # gpu_wait_ms / mean picture ms
    'two_tick_share': 0.10,         # pictures with 2+ logic ticks
    'one_tick_pass_ms': 40.0,       # one-tick pictures alone must average this or less to blame the 2-tick ones
    'target_ms': 40.0,              # 25 FPS
    'floor_ms': 50.0,               # 20 FPS
    'presentation_overhead_ms': 2.0,
}


def classify(metrics, failures, paused=False, thresholds=THRESHOLDS):
    """(cause, evidence text) for one failing situation."""
    mean_ms = metrics['mean_ms']
    if paused:
        return '2d', (f"paused: {fc.fmt(metrics['draws'], 0)} draws, update {fc.fmt(metrics['update_ms'])} ms, "
                      f"paint {fc.fmt(metrics['paint_ms'])} ms")
    if metrics['fps'] is not None and metrics['fps'] > 25:
        return 'hitch', (f"mean {metrics['fps']:.1f} FPS but p95 {fc.fmt(metrics['p95_ms'])} ms, "
                         f"{metrics['over50']} pictures over 50 ms, 2-tick share {fc.fmt(metrics['two_tick_share'], 2)}")
    if (mean_ms and metrics['gpu_ms'] is not None and metrics['gpu_wait_ms'] is not None
            and metrics['gpu_ms'] >= thresholds['gpu_busy_share'] * mean_ms
            and metrics['gpu_wait_ms'] >= thresholds['gpu_wait_share'] * mean_ms):
        return 'gpu', (f"GPU busy {metrics['gpu_ms']:.1f} ms of {mean_ms:.1f} ms, game thread waits "
                       f"{metrics['gpu_wait_ms']:.1f} ms")
    update, paint = metrics['update_ms'] or 0.0, metrics['paint_ms'] or 0.0
    one = metrics['picture_ms_1tick']
    if update >= paint:
        return 'logic', f"update {update:.1f} ms >= paint {paint:.1f} ms"
    if (metrics['two_tick_share'] or 0) >= thresholds['two_tick_share'] and one is not None \
            and one <= thresholds['one_tick_pass_ms']:
        return 'logic', (f"{metrics['two_tick_share'] * 100:.0f} % two-tick pictures ({fc.fmt(metrics['picture_ms_2tick'])} ms) "
                         f"drive the miss; one-tick pictures alone average {one:.1f} ms")
    return 'paint', f"paint {paint:.1f} ms of exec {fc.fmt(metrics['exec_ms'])} ms, picture {mean_ms:.1f} ms"


def needed_cuts(metrics, thresholds=THRESHOLDS):
    """Milliseconds per picture to remove to reach 25 FPS (mean), clear a sustained window, and bring p95 to 50 ms."""
    t = thresholds
    mean_ms = metrics['mean_ms']
    out = {'recover_mean_ms': max(0.0, mean_ms - t['target_ms']) if mean_ms else None}
    out['recover_sustained_ms'] = (max(0.0, 1000.0 / metrics['sustained_fps'] - t['floor_ms'])
                                   if metrics['sustained_fps'] else None)
    out['recover_p95_ms'] = max(0.0, metrics['p95_ms'] - t['floor_ms']) if metrics['p95_ms'] else None
    floor = (metrics['gpu_ms'] or 0.0) + t['presentation_overhead_ms']
    out['gpu_floor_ms'] = floor
    out['game_thread_can_reach'] = floor <= t['target_ms']
    return out


def top_owners(run, situation, metrics, limit=3):
    """Top draw owners of a situation: share of the draws and an estimate of the paint milliseconds."""
    table = run.owners()
    if not table:
        return []
    totals = {}
    denominator = 0.0
    for (row, _), frame in zip(situation.pictures, situation.frames):
        listed = table.get(frame, [])
        for owner, draws, indices in listed:
            entry = totals.setdefault(owner, [0.0, 0.0])
            entry[0] += draws
            entry[1] += indices
        # owner draw counts include the shadow pass, so Link alone can exceed the ``draws`` column of the
        # picture: the share is taken over the larger of that column and the sum of the listed owners
        denominator += max(fc.number(row.get('draws'), 0.0), sum(d for _, d, _ in listed))
    draws_all = denominator
    owners = []
    for owner, (draws, indices) in sorted(totals.items(), key=lambda kv: -kv[1][0])[:limit]:
        share = draws / draws_all if draws_all else None
        owners.append({'owner': owner, 'name': fc.OWNER_NAMES.get(owner, f'profile {owner - 1}'),
                       'draws_per_picture': draws / len(situation.pictures), 'share': share,
                       'indices_per_picture': indices / len(situation.pictures),
                       'est_paint_ms': share * metrics['paint_ms'] if share is not None and metrics['paint_ms'] else None})
    return owners


def triage_result(result, run, thresholds=THRESHOLDS):
    """List of triage records for one evaluated run: one per failing situation, plus case-level ``load``."""
    records = []
    for case in result['cases']:
        figures = case['figures']
        room = f"{figures.get('stage', '')}/{figures.get('room', '')}"
        for failure in case['failures']:
            if failure['budget'] == 'load_s':
                records.append({'run': result['run'], 'case': case['case'], 'room': room, 'situation': '(case)',
                                'cause': 'load', 'evidence': failure['text'], 'failing': ['load_s'],
                                'fps': None, 'recover_mean_ms': None, 'owners': []})
        for entry in case['situations']:
            if not entry['failures']:
                continue
            metrics = entry['metrics']
            cause, evidence = classify(metrics, entry['failures'], bool(entry['paused']), thresholds)
            record = {'run': result['run'], 'case': case['case'], 'room': room, 'situation': entry['name'],
                      'cause': cause, 'evidence': evidence, 'failing': [f['budget'] for f in entry['failures']],
                      'fps': metrics['fps'], 'n': metrics['n'], 'mean_ms': metrics['mean_ms'],
                      'owners': top_owners(run, entry['_situation'], metrics)}
            record.update(needed_cuts(metrics, thresholds))
            records.append(record)
    return records


def room_cause(records):
    """Cause of the slowest failing situation of a run (used by the report), or None."""
    judged = [r for r in records if r.get('fps') is not None]
    if not judged:
        return records[0]['cause'] if records else None
    return min(judged, key=lambda r: r['fps'])['cause']


def format_records(records):
    lines = []
    for r in records:
        fps = fc.fmt(r['fps'], 1)
        need = fc.fmt(r.get('recover_mean_ms'), 1)
        owners = ', '.join(f"{o['name']} {o['share'] * 100:.0f} %" for o in r['owners'] if o['share'] is not None)
        lines.append(f"{r['room']:12} {r['situation']:26} {fps:>6} FPS  {r['cause']:6} need -{need} ms  "
                     f"[{', '.join(r['failing'])}]  {r['evidence']}" + (f"  owners: {owners}" if owners else ''))
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--json', action='store_true')
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        runs = fc.expand_runs(args.runs, args.build, args.latest_per_room, verify=args.verify)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_triage: {error}', file=sys.stderr)
        return 2
    records = []
    for run in runs:
        try:
            records.extend(triage_result(fe.evaluate_run(run, budget), run))
        except fc.RunError as error:
            print(f'forge_triage: {error}', file=sys.stderr)
    if not runs:
        print('forge_triage: no readable run', file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(records, indent=1))
    else:
        print(format_records(records))
        counts = {}
        for r in records:
            counts[r['cause']] = counts.get(r['cause'], 0) + 1
        print('causes: ' + ', '.join(f'{k} {v}' for k, v in sorted(counts.items(), key=lambda kv: -kv[1])))
    return 0 if not records else 1


if __name__ == '__main__':
    sys.exit(main())
