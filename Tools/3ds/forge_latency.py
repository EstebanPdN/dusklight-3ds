#!/usr/bin/env python3
"""Input latency: pictures and milliseconds from a button press to the player action it causes.

    python3 -I Tools/3ds/forge_latency.py RUN_DIR... [--json] [--window-ms 600]

A *press* is a rising pad bit.  The tool takes presses from the ``pad_change`` rows of
``play-events.csv`` (``code`` = held buttons, ``detail`` = buttons that changed; rising bits are
``code & detail``; ``system_tick`` is on the same clock as ``submit_tick``).  When a run has no such rows it
falls back to the ``pressed`` column of ``play-frames.csv`` (rising bits per picture, stamped with the
submit tick of the previous picture, i.e. the start of the picture that read the pad).

The *response* of a press is the first ``player_action`` row (``code`` = the new Link procedure) at or
after the press and within ``--window-ms`` (default 600) and before the next press of a different button.  Reported
per button: presses, answered, and the median / 90th percentile / maximum of

* ``pictures``: ``frame(action) - frame(press)`` (0 = the same picture);
* ``ms``: ``system_tick(action) - system_tick(press)``;
* ``visible_ms``: submit tick of the picture that carries the action minus the press tick (what the
  player waits until the new state can be on screen).

Button names are the 3DS HID bits (A, B, SELECT, START, D-pad, R, L, X, Y, ZL, ZR); the upper bits are
printed as ``bitNN``.  Only the standard library is used.
"""
import argparse
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

BUTTONS = {0: 'A', 1: 'B', 2: 'SELECT', 3: 'START', 4: 'RIGHT', 5: 'LEFT', 6: 'UP', 7: 'DOWN', 8: 'R', 9: 'L',
           10: 'X', 11: 'Y', 14: 'ZL', 15: 'ZR'}


def bit_names(mask):
    return [BUTTONS.get(bit, f'bit{bit}') for bit in range(32) if mask >> bit & 1]


def rising_bits(code, detail):
    return int(code) & int(detail)


def find_presses(run):
    """List of (frame, tick, button_bit) from pad_change events, else from the pressed column."""
    presses = []
    for row in run.csv('play-events.csv'):
        if row.get('event') != 'pad_change':
            continue
        code, detail = fc.number(row.get('code')), fc.number(row.get('detail'))
        tick, frame = fc.number(row.get('system_tick')), fc.number(row.get('frame'))
        if None in (code, detail, tick, frame):
            continue
        mask = rising_bits(code, detail)
        for bit in range(32):
            if mask >> bit & 1:
                presses.append((int(frame), tick, bit))
    if presses:
        return presses, 'play-events.csv'
    previous = None
    for row in run.frames:
        tick, frame = fc.number(row.get('submit_tick')), fc.number(row.get('frame'))
        try:
            mask = int(row.get('pressed', '0') or '0', 16)
        except ValueError:
            mask = 0
        if mask and previous is not None and tick is not None and frame is not None:
            for bit in range(32):
                if mask >> bit & 1:
                    presses.append((int(frame), previous, bit))
        if tick is not None:
            previous = tick
    return presses, 'play-frames.csv pressed column'


def find_actions(run):
    """List of (frame, tick, procedure) of player_action rows."""
    actions = []
    for row in run.csv('play-events.csv'):
        if row.get('event') != 'player_action':
            continue
        frame, tick = fc.number(row.get('frame')), fc.number(row.get('system_tick'))
        if frame is not None and tick is not None:
            actions.append((int(frame), tick, int(fc.number(row.get('code'), -1))))
    return actions


def latencies(run, window_ms=600.0):
    presses, source = find_presses(run)
    actions = sorted(find_actions(run), key=lambda a: a[1])
    submit = {int(fc.number(r.get('frame'), -1)): fc.number(r.get('submit_tick')) for r in run.frames}
    window = window_ms * fc.CLOCK / 1000.0
    ordered = sorted(presses, key=lambda p: p[1])
    results = []
    for index, (frame, tick, bit) in enumerate(ordered):
        stop = tick + window
        # the next press of a different button ends the search for this one
        for later in ordered[index + 1:]:
            if later[1] > tick and later[2] != bit:
                stop = min(stop, later[1])
                break
        hit = next((a for a in actions if tick <= a[1] <= stop), None)
        entry = {'button': BUTTONS.get(bit, f'bit{bit}'), 'frame': frame, 'answered': hit is not None}
        if hit:
            entry['pictures'] = hit[0] - frame
            entry['ms'] = fc.ticks_to_ms(hit[1] - tick)
            shown = submit.get(hit[0])
            if shown is not None:
                entry['visible_ms'] = fc.ticks_to_ms(shown - tick)
            entry['procedure'] = hit[2]
        results.append(entry)
    return results, source


def summarize(entries):
    by_button = {}
    for e in entries:
        by_button.setdefault(e['button'], []).append(e)
    rows = []
    for button, group in sorted(by_button.items()):
        done = [e for e in group if e['answered']]
        row = {'button': button, 'presses': len(group), 'answered': len(done)}
        for name in ('pictures', 'ms', 'visible_ms'):
            values = [e[name] for e in done if name in e]
            row[name] = ({'median': fc.percentile(values, 0.5), 'p90': fc.percentile(values, 0.9), 'max': max(values)}
                         if values else None)
        rows.append(row)
    return rows


def format_summary(run_id, source, rows):
    lines = [f'{run_id}  (presses from {source})',
             f"  {'button':8} {'presses':>7} {'answered':>8} {'pictures med/p90/max':>22} {'ms med/p90/max':>22} {'visible ms med/p90':>20}"]
    for r in rows:
        cell = lambda key, digits: ('-' if r[key] is None else
                                    f"{r[key]['median']:.{digits}f}/{r[key]['p90']:.{digits}f}/{r[key]['max']:.{digits}f}")
        visible = '-' if r['visible_ms'] is None else f"{r['visible_ms']['median']:.1f}/{r['visible_ms']['p90']:.1f}"
        lines.append(f"  {r['button']:8} {r['presses']:7d} {r['answered']:8d} {cell('pictures', 0):>22} {cell('ms', 1):>22} {visible:>20}")
    return '\n'.join(lines)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--json', action='store_true')
    parser.add_argument('--window-ms', type=float, default=600.0)
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        runs = fc.expand_runs(args.runs, args.build, args.latest_per_room, verify=args.verify)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_latency: {error}', file=sys.stderr)
        return 2
    if not runs:
        print('forge_latency: no readable run', file=sys.stderr)
        return 2
    output = []
    for run in runs:
        entries, source = latencies(run, args.window_ms)
        output.append({'run': run.id, 'source': source, 'buttons': summarize(entries)})
    if args.json:
        print(json.dumps(output, indent=1))
    else:
        print('\n'.join(format_summary(o['run'], o['source'], o['buttons']) for o in output))
    return 0


if __name__ == '__main__':
    sys.exit(main())
