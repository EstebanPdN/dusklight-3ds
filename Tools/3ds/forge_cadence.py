#!/usr/bin/env python3
"""Cadence of the pictures: display refreshes per picture, regularity, and periodic spikes.

    python3 -I Tools/3ds/forge_cadence.py RUN_DIR... [--json] [--max-lag 32] [--series mean_ms,paint_ms]

For every situation (same definition as ``forge_evaluate.py``) from the per-picture submit ticks:

* ``refreshes``: each picture stays on screen for ``round(ticks x 59.8 Hz / 268,111,856 Hz)`` refreshes of
  the top screen (at least 1).  The tool prints the mean, the share of pictures that stay 1, 2, 3 and 4+
  refreshes, and the strongest of them.
* ``judder``: mean absolute change of that count between consecutive pictures (0 = perfectly even);
  ``even``: share of pictures that stay exactly the median number of refreshes.
* periodic spikes: the autocorrelation of the picture time (and, with ``--series``, of any other
  per-picture column such as ``paint_ms``) for lags 1..``--max-lag``, computed inside contiguous blocks.
  A lag counts as a periodic spike when its autocorrelation is a local peak of at least 0.30 (the
  value 0.30 is about 3 standard errors of a 100-picture situation, 1 / sqrt(n) = 0.1) and it is not a
  multiple of a smaller reported peak.  ``amplitude`` is the mean of the pictures in the busiest phase of the
  cycle minus the mean of the other phases (milliseconds): "+4.1 ms on one picture in four" in the HUD recording.

Only the standard library is used.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

REFRESH_TICKS = fc.CLOCK / fc.REFRESH_HZ
MIN_PEAK = 0.30


def refreshes(ticks):
    """Number of display refreshes a picture stays on screen (at least 1)."""
    return max(1, round(ticks / REFRESH_TICKS))


def autocorrelation(blocks, max_lag):
    """Autocorrelation r[1..max_lag] of a list of value lists (pairs never straddle two blocks)."""
    flat = [v for block in blocks for v in block]
    if len(flat) < 8:
        return []
    centre = sum(flat) / len(flat)
    energy = sum((v - centre) ** 2 for v in flat)
    if energy == 0:
        return [0.0] * max_lag
    result = []
    for lag in range(1, max_lag + 1):
        total = sum((block[i] - centre) * (block[i + lag] - centre) for block in blocks for i in range(len(block) - lag))
        result.append(total / energy)
    return result


def periodic_spikes(blocks, max_lag=32, minimum=MIN_PEAK):
    """List of {lag, r, amplitude, phase_share} for the autocorrelation peaks of a series."""
    r = autocorrelation(blocks, max_lag)
    peaks = []
    for lag in range(2, len(r) + 1):
        value = r[lag - 1]
        previous = r[lag - 2]
        following = r[lag] if lag < len(r) else -1.0
        if value >= minimum and value > previous and value >= following:
            if any(lag % p['lag'] == 0 for p in peaks):
                continue                               # a multiple of an earlier peak: same cycle
            phases = {}
            for block in blocks:
                for i, v in enumerate(block):
                    phases.setdefault(i % lag, []).append(v)
            means = sorted(sum(v) / len(v) for v in phases.values())
            rest = means[:-1]
            peaks.append({'lag': lag, 'r': value, 'amplitude': means[-1] - sum(rest) / len(rest)})
    return peaks


def situation_cadence(situation, series_names=('mean_ms',), max_lag=32):
    ticks = [t for _, t in situation.pictures]
    counts = [refreshes(t) for t in ticks]
    n = len(counts)
    ordered = sorted(counts)
    median = ordered[n // 2]
    changes = [abs(b - a) for block in situation.blocks for a, b in zip(
        [refreshes(t) for _, t in block], [refreshes(t) for _, t in block][1:])]
    shares = {k: sum(1 for c in counts if c == k) / n for k in (1, 2, 3)}
    shares['4+'] = sum(1 for c in counts if c >= 4) / n
    spikes = {}
    for name in series_names:
        blocks = []
        for block in situation.blocks:
            if name == 'mean_ms':
                blocks.append([fc.ticks_to_ms(t) for _, t in block])
            else:
                values = [fc.number(row.get(name)) for row, _ in block]
                if None not in values:
                    blocks.append(values)
        found = periodic_spikes(blocks, max_lag) if blocks else []
        if found:
            spikes[name] = found
    return {'n': n, 'mean_refreshes': sum(counts) / n, 'median_refreshes': median, 'shares': shares,
            'judder': (sum(changes) / len(changes)) if changes else None,
            'even': sum(1 for c in counts if c == median) / n, 'spikes': spikes}


def cadence_of_run(run, budget, series_names=('mean_ms',), max_lag=32):
    rows = []
    for situation in fc.find_situations(run, budget['situation_phases']):
        if len(situation.pictures) < budget['min_pictures']:
            continue
        rows.append({'run': run.id, 'case': situation.case, 'situation': situation.name,
                     **situation_cadence(situation, series_names, max_lag)})
    return rows


def format_rows(rows):
    lines = [f"{'situation':26} {'n':>5} {'refr':>5} {'1':>5} {'2':>5} {'3':>5} {'4+':>5} {'judder':>7} {'even':>5}  spikes"]
    for r in rows:
        spikes = '; '.join(f"{name} lag {p['lag']} r={p['r']:.2f} +{p['amplitude']:.1f}" for name, found in r['spikes'].items()
                           for p in found)
        s = r['shares']
        lines.append(f"{r['situation']:26} {r['n']:5d} {r['mean_refreshes']:5.2f} {s[1] * 100:4.0f}% {s[2] * 100:4.0f}% "
                     f"{s[3] * 100:4.0f}% {s['4+'] * 100:4.0f}% {fc.fmt(r['judder'], 2):>7} {r['even'] * 100:4.0f}%  {spikes}")
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--json', action='store_true')
    parser.add_argument('--max-lag', type=int, default=32)
    parser.add_argument('--series', default='mean_ms', help='comma-separated series to test for spikes (mean_ms = picture time)')
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        runs = fc.expand_runs(args.runs, args.build, args.latest_per_room, verify=args.verify)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_cadence: {error}', file=sys.stderr)
        return 2
    if not runs:
        print('forge_cadence: no readable run', file=sys.stderr)
        return 2
    rows = []
    for run in runs:
        rows.extend(cadence_of_run(run, budget, tuple(args.series.split(',')), args.max_lag))
    if args.json:
        print(json.dumps(rows, indent=1))
    else:
        print(format_rows(rows))
    return 0


if __name__ == '__main__':
    sys.exit(main())
