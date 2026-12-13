#!/usr/bin/env python3
"""One self-contained HTML report for a set of forge.test runs.

    python3 -I Tools/3ds/forge_report.py RUN_DIR... --out report.html [--compare RUN_DIR...] [--title TEXT]
                                         [--build NAME] [--latest-per-room]

Sections: (1) summary; (2) a room x situation map coloured by mean FPS; (3) budget failures (which
budget fails how often, and room by room); (4) causes from ``forge_triage.py``; (5) "rooms unlocked":
how many rooms would pass if the game thread were N ms cheaper; (6) with ``--compare``, what changed
between two builds (per matched room and situation, with the two-standard-error verdict of
``forge_ab.py``, which for one pair of runs uses batch-means errors inside each run and is therefore a
lower bound on the real noise).

Rooms unlocked (an estimate, not a measurement): every picture's time is cut by N ms but never below
its own GPU busy time plus 2 ms of presentation overhead (and never below one 16.7 ms refresh), then
the situation figures are recomputed.  Logic ticks per picture and the case budgets (load, memory,
underruns, rejected draws) are kept as measured.  Two rules are counted: the version-1 rule (mean
FPS > 25 and no sustained window under 20 in every situation of 30 pictures or more) and the full
version-2 situation budgets of ``forge_budgets.json``.

No JavaScript, no network, no external files; standard library only.
"""
import argparse
import html
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_ab as fa  # noqa: E402
import forge_common as fc  # noqa: E402
import forge_evaluate as fe  # noqa: E402
import forge_triage as ft  # noqa: E402

UNLOCK_STEPS = (3, 5, 8, 10, 15)
PRESENTATION_MS = 2.0
REFRESH_MS = 1000.0 / fc.REFRESH_HZ
ORDER = ['view 0', 'view 1', 'view 2', 'view 3', 'camera', 'walk', 'action', 'target', 'items', 'menu']


def short_name(name):
    name = name.replace(' paused=0 event=0', '')
    name = name.replace(' paused=1 event=0', ' (paused)').replace(' paused=0 event=1', ' (event)')
    return name.replace(' paused=1 event=1', ' (paused, event)')


def sort_key(name):
    base = short_name(name).split(' (')[0].split(' #')[0]
    return (ORDER.index(base) if base in ORDER else len(ORDER), name)


def cheaper_situation(situation, cut_ms):
    """Copy of a situation whose pictures are ``cut_ms`` shorter, floored by the picture's GPU time."""
    new_pictures, mapping = [], {}
    for row, ticks in situation.pictures:
        ms = fc.ticks_to_ms(ticks)
        gpu = fc.number(row.get('gpu_ms'), 0.0)
        floor = max(gpu + PRESENTATION_MS, REFRESH_MS)
        new_ms = max(ms - cut_ms, min(ms, floor))
        entry = (row, fc.ms_to_ticks(new_ms))
        mapping[id(row)] = entry
        new_pictures.append(entry)
    blocks = [[mapping[id(row)] for row, _ in block] for block in situation.blocks]
    clone = fc.Situation(situation.case, situation.name, situation.kind, new_pictures, blocks,
                         situation.paused, situation.event, situation.phase, situation.view)
    return clone


def passes_v1(metrics, budget):
    rules = budget['situation']
    return metrics['fps'] > rules['mean_fps_min'] and metrics['sustained_fps'] is None


def unlock_table(results, budget, steps=UNLOCK_STEPS):
    """Rooms passing at each cut under both rules; ``results`` are evaluate_run dicts."""
    rooms = []
    for result in results:
        for case in result['cases']:
            judged = [e for e in case['situations'] if e['judged']]
            if judged:                       # no judged situation: no evidence either way
                rooms.append((result, case, judged))
    table = {'rooms': len(rooms), 'steps': {}, 'unlock_at': {}}
    baseline = {'v1': 0, 'v2': 0}
    state = {}
    for index, (result, case, judged) in enumerate(rooms):
        v1 = all(passes_v1(e['metrics'], budget) for e in judged)
        v2 = all(not fe.judge_situation(e['metrics'], budget) for e in judged)
        state[index] = {'v1': v1, 'v2': v2}
        baseline['v1'] += v1
        baseline['v2'] += v2
    table['baseline'] = baseline
    for cut in steps:
        counts = {'v1': 0, 'v2': 0}
        for index, (result, case, judged) in enumerate(rooms):
            v1 = v2 = True
            for entry in judged:
                metrics = fc.situation_metrics(cheaper_situation(entry['_situation'], cut))
                v1 = v1 and passes_v1(metrics, budget)
                v2 = v2 and not fe.judge_situation(metrics, budget)
                if not v1 and not v2:
                    break
            counts['v1'] += v1
            counts['v2'] += v2
            label = f"{case['figures'].get('stage', '')}/{case['figures'].get('room', '')}"
            entry = table['unlock_at'].setdefault(f'{result["run"]}:{case["case"]}', {'room': label, 'v1': None, 'v2': None})
            for rule, ok in (('v1', v1), ('v2', v2)):
                if ok and entry[rule] is None:
                    entry[rule] = cut
        table['steps'][cut] = counts
    return table


def room_label(case, multi):
    f = case['figures']
    label = f"{f.get('stage', '')}/{f.get('room', '')}"
    return label + (f' [case {case["case"]}]' if multi else '')


def analyse(runs, budget, with_unlock=True):
    results, records = [], []
    for run in runs:
        try:
            result = fe.evaluate_run(run, budget)
        except fc.RunError as error:
            print(f'forge_report: {error}', file=sys.stderr)
            continue
        results.append(result)
        records.extend(ft.triage_result(result, run))
    rooms = []
    for result in results:
        multi = len(result['cases']) > 1
        for case in result['cases']:
            related = [r for r in records if r['run'] == result['run'] and r['case'] == case['case']]
            rooms.append({'label': room_label(case, multi), 'run': result['run'], 'build': result['build'],
                          'case': case, 'passed': case['passed'], 'cause': ft.room_cause(related) if related else None,
                          'records': related})
    rooms.sort(key=lambda r: r['label'])
    data = {'results': results, 'records': records, 'rooms': rooms}
    data['unlock'] = unlock_table(results, budget) if with_unlock else None
    return data


def compare_sets(data_a, data_b, budget):
    """Per matched room and situation: difference of the mean picture time with the 2-SE verdict."""
    index_b = {}
    for room in data_b['rooms']:
        for entry in room['case']['situations']:
            index_b[(room['label'], entry['name'])] = entry
    rows, status = [], []
    for room in data_a['rooms']:
        other = next((r for r in data_b['rooms'] if r['label'] == room['label']), None)
        if other is None:
            continue
        status.append({'room': room['label'], 'a': room['passed'], 'b': other['passed']})
        for entry in room['case']['situations']:
            twin = index_b.get((room['label'], entry['name']))
            if not (twin and entry['judged'] and twin['judged']):
                continue
            sa, sb = entry['_situation'], twin['_situation']
            a_ms = [fc.ticks_to_ms(t) for _, t in sa.pictures]
            b_ms = [fc.ticks_to_ms(t) for _, t in sb.pictures]
            compared = fa.compare_values('mean_ms', fc.mean(a_ms), fc.mean(b_ms), fc.batch_means_se(a_ms), fc.batch_means_se(b_ms))
            rows.append({'room': room['label'], 'situation': entry['name'], 'fps_a': entry['metrics']['fps'],
                         'fps_b': twin['metrics']['fps'], 'ms_a': compared['a'], 'ms_b': compared['b'],
                         'difference_ms': compared['difference'], 'se_ms': compared['se'], 'verdict': compared['verdict']})
    return {'rows': rows, 'status': status}


# ---------------------------------------------------------------- HTML
def colour(fps):
    if fps is None:
        return '#dddddd'
    hue = max(0.0, min(1.0, (fps - 15.0) / 15.0)) * 120.0
    return f'hsl({hue:.0f}, 70%, {58 if fps < 25 else 66}%)'


def esc(value):
    return html.escape(str(value))


def table(headers, rows, classes=''):
    head = ''.join(f'<th>{esc(h)}</th>' for h in headers)
    body = ''.join('<tr>' + ''.join(c if c.startswith('<td') else f'<td>{esc(c)}</td>' for c in row) + '</tr>' for row in rows)
    return f'<table class="{classes}"><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table>'


def map_section(data):
    names = sorted({e['name'] for room in data['rooms'] for e in room['case']['situations']}, key=sort_key)
    head = '<th class="room">room</th><th>result</th>' + ''.join(f'<th class="v"><div>{esc(short_name(n))}</div></th>' for n in names)
    lines = []
    for room in data['rooms']:
        cells = {e['name']: e for e in room['case']['situations']}
        row = f'<td class="room">{esc(room["label"])}</td><td class="{"ok" if room["passed"] else "bad"}">{"pass" if room["passed"] else "open"}</td>'
        for name in names:
            entry = cells.get(name)
            if entry is None:
                row += '<td class="none"></td>'
                continue
            m = entry['metrics']
            title = (f"{room['label']} {name}: {m['n']} pictures, {m['fps']:.2f} FPS, worst 2 s {fc.fmt(m['worst_2s_fps'], 1)}, "
                     f"p95 {fc.fmt(m['p95_ms'])} ms, over 50 ms {m['over50']}, paint {fc.fmt(m['paint_ms'])}, "
                     f"update {fc.fmt(m['update_ms'])}, gpu {fc.fmt(m['gpu_ms'])}"
                     + (' | FAIL ' + ', '.join(f['budget'] for f in entry['failures']) if entry['failures'] else ''))
            style = f'background:{colour(m["fps"])}' + ('' if entry['judged'] else ';opacity:.45')
            mark = '!' if entry['failures'] else ''
            row += f'<td style="{style}" title="{esc(title)}">{m["fps"]:.0f}{mark}</td>'
        lines.append(f'<tr>{row}</tr>')
    return f'<table class="map"><thead><tr>{head}</tr></thead><tbody>{"".join(lines)}</tbody></table>'


def failures_section(data):
    counts = {}
    for room in data['rooms']:
        for failure in room['case']['failures']:
            counts[failure['budget']] = counts.get(failure['budget'], 0) + 1
        for entry in room['case']['situations']:
            for failure in entry['failures']:
                counts[failure['budget']] = counts.get(failure['budget'], 0) + 1
    rows = [[name, str(count)] for name, count in sorted(counts.items(), key=lambda kv: -kv[1])]
    per_room = []
    for room in data['rooms']:
        if room['passed']:
            continue
        names = sorted({f['budget'] for f in room['case']['failures']}
                       | {f['budget'] for e in room['case']['situations'] for f in e['failures']})
        per_room.append([room['label'], ', '.join(names)])
    return (table(['budget', 'failures (situations or cases)'], rows) + '<h3>Room by room</h3>'
            + table(['room', 'failing budgets'], per_room))


def causes_section(data):
    counts = {}
    for r in data['records']:
        counts[r['cause']] = counts.get(r['cause'], 0) + 1
    worst = {}
    for room in data['rooms']:
        if room['cause']:
            worst[room['cause']] = worst.get(room['cause'], 0) + 1
    rows = [[cause, str(counts.get(cause, 0)), str(worst.get(cause, 0))]
            for cause in ('paint', 'logic', 'gpu', 'hitch', '2d', 'load')]
    needed = sorted(((r['recover_mean_ms'], r['room'], r['situation'], r['cause']) for r in data['records']
                     if r.get('recover_mean_ms')), reverse=True)[:25]
    detail = [[f'{ms:.1f}', room, situation, cause] for ms, room, situation, cause in needed]
    owners = {}
    for r in data['records']:
        for o in r['owners'][:1]:
            owners[o['name']] = owners.get(o['name'], 0) + 1
    return (table(['cause', 'failing situations', 'rooms where it is the slowest situation'], rows)
            + '<h3>Largest cuts needed to reach 25 FPS (ms per picture)</h3>'
            + table(['ms', 'room', 'situation', 'cause'], detail)
            + '<h3>Top draw owner of failing situations</h3>'
            + table(['owner', 'situations'], [[k, str(v)] for k, v in sorted(owners.items(), key=lambda kv: -kv[1])]))


def unlock_section(data):
    unlock = data['unlock']
    if not unlock:
        return '<p>not computed</p>'
    rows = [['as measured', str(unlock['baseline']['v1']), str(unlock['baseline']['v2'])]]
    for cut, counts in unlock['steps'].items():
        rows.append([f'{cut} ms cheaper', f"{counts['v1']} (+{counts['v1'] - unlock['baseline']['v1']})",
                     f"{counts['v2']} (+{counts['v2'] - unlock['baseline']['v2']})"])
    return (f'<p>{unlock["rooms"]} rooms. Estimate: each picture {"/".join(str(s) for s in unlock["steps"])} ms shorter '
            f'on the game thread, never below GPU busy time + {PRESENTATION_MS:g} ms.</p>'
            + table(['game thread', 'rooms passing, version-1 rule', 'rooms passing, version-2 situation budgets'], rows))


def compare_section(change):
    rows = change['rows']
    counts = {}
    for r in rows:
        counts[r['verdict']] = counts.get(r['verdict'], 0) + 1
    flipped = [s for s in change['status'] if s['a'] != s['b']]
    summary = ', '.join(f'{k}: {v}' for k, v in sorted(counts.items()))
    top = sorted(rows, key=lambda r: r['difference_ms'])
    pick = [r for r in top[:15] + top[-15:] if r['verdict'] != 'within noise']
    detail = [[r['room'], short_name(r['situation']), f"{r['fps_a']:.1f}", f"{r['fps_b']:.1f}", f"{r['difference_ms']:+.2f}",
               fc.fmt(r['se_ms'], 2), r['verdict']] for r in pick]
    status = [[s['room'], 'pass' if s['a'] else 'open', 'pass' if s['b'] else 'open'] for s in flipped]
    return (f'<p>{len(change["status"])} rooms matched, {len(rows)} situations compared. Verdicts on the mean picture time: {esc(summary)}. '
            f'A pair of runs gives batch-means errors only, a lower bound on run-to-run noise.</p>'
            + '<h3>Largest changes</h3>' + table(['room', 'situation', 'FPS A', 'FPS B', 'B-A ms', 'SE', 'verdict'], detail)
            + '<h3>Rooms that changed pass/open</h3>' + table(['room', 'A', 'B'], status))


CSS = """body{font:14px/1.4 system-ui,sans-serif;margin:24px;color:#1b1b1b}h1{font-size:22px}h2{margin-top:32px;border-bottom:1px solid #ccc}
table{border-collapse:collapse;margin:8px 0}td,th{border:1px solid #ddd;padding:2px 6px;text-align:left}th{background:#f3f3f3}
.map td{text-align:center;min-width:34px;font-variant-numeric:tabular-nums}.map td.room{text-align:left;white-space:nowrap}
.map th.v{height:110px;vertical-align:bottom;padding:2px}.map th.v div{writing-mode:vertical-rl;transform:rotate(180deg);white-space:nowrap}
.ok{background:#cfe9cf}.bad{background:#f2c6c6}.none{background:#f7f7f7}.legend span{display:inline-block;padding:2px 8px;margin-right:4px}"""


def render_html(data, title, builds, change=None):
    passed = sum(1 for r in data['rooms'] if r['passed'])
    legend = ''.join(f'<span style="background:{colour(v)}">{v}</span>' for v in (14, 18, 22, 25, 28, 32))
    parts = [f'<!DOCTYPE html><html lang="en"><head><meta charset="utf-8"><title>{esc(title)}</title><style>{CSS}</style></head><body>',
             f'<h1>{esc(title)}</h1>',
             f'<p>{len(data["rooms"])} rooms from {len(data["results"])} runs, builds: {esc(", ".join(sorted(builds)) or "-")}. '
             f'{passed} pass the version-2 rule, {len(data["rooms"]) - passed} are open. Situations of fewer than 30 pictures are faded and not judged.</p>',
             '<h2>1. Room by situation, mean FPS</h2>', f'<p class="legend">FPS colour: {legend} (! = a budget fails)</p>', map_section(data),
             '<h2>2. Budget failures</h2>', failures_section(data),
             '<h2>3. Causes</h2>', causes_section(data),
             '<h2>4. Rooms unlocked if the game thread were cheaper</h2>', unlock_section(data)]
    if change is not None:
        parts += ['<h2>5. What changed between the two builds</h2>', compare_section(change)]
    parts.append('</body></html>')
    return '\n'.join(parts)


def write_csv(path, data):
    """One line per room: the table the protocol's room list is rewritten from."""
    import csv
    unlock = (data['unlock'] or {}).get('unlock_at', {})
    header = ['room', 'run', 'build', 'passed', 'slowest_situation', 'slowest_fps', 'failing_budgets', 'cause',
              'recover_mean_ms', 'load_s', 'unlock_v1_at_ms', 'unlock_v2_at_ms']
    with Path(path).open('w', newline='') as out:
        writer = csv.writer(out)
        writer.writerow(header)
        for room in data['rooms']:
            case = room['case']
            judged = [e for e in case['situations'] if e['judged']]
            slowest = min(judged, key=lambda e: e['metrics']['fps']) if judged else None
            names = sorted({f['budget'] for f in case['failures']} | {f['budget'] for e in case['situations'] for f in e['failures']})
            need = max((r.get('recover_mean_ms') or 0.0 for r in room['records']), default=0.0)
            found = unlock.get(f'{room["run"]}:{case["case"]}', {})
            writer.writerow([room['label'], room['run'], room['build'], int(room['passed']),
                             slowest['name'] if slowest else '', f"{slowest['metrics']['fps']:.2f}" if slowest else '',
                             ' '.join(names), room['cause'] or '', f'{need:.1f}', fc.fmt(case['figures'].get('load_s')),
                             found.get('v1') if found.get('v1') is not None else '', found.get('v2') if found.get('v2') is not None else ''])


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--compare', nargs='+', type=Path, help='a second set of runs (the "after" set)')
    parser.add_argument('--title', default='forge.test report')
    parser.add_argument('--compare-build', help='build name filter for the second set')
    parser.add_argument('--json', type=Path, help='also write the numbers (without pictures) as JSON')
    parser.add_argument('--csv', type=Path, help='also write one line per room (slowest situation, failing budgets, cause, cut needed, unlock step)')
    fc.add_selection_arguments(parser)
    args = parser.parse_args(argv)
    try:
        budget = fc.load_budgets(args.budgets)
        runs = fc.expand_runs(args.runs, args.build, args.latest_per_room, verify=args.verify)
        other = (fc.expand_runs(args.compare, args.compare_build or args.build, args.latest_per_room, verify=args.verify)
                 if args.compare else None)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_report: {error}', file=sys.stderr)
        return 2
    if not runs:
        print('forge_report: no readable run', file=sys.stderr)
        return 2
    data = analyse(runs, budget)
    change = None
    if other:
        change = compare_sets(data, analyse(other, budget, with_unlock=False), budget)
    builds = {r.build for r in runs} | ({r.build for r in other} if other else set())
    args.out.write_text(render_html(data, args.title, builds, change), encoding='utf-8')
    if args.json:
        summary = {'rooms': [{'room': r['label'], 'run': r['run'], 'passed': r['passed'], 'cause': r['cause']} for r in data['rooms']],
                   'causes': [{k: v for k, v in rec.items()} for rec in data['records']], 'unlock': data['unlock']}
        args.json.write_text(json.dumps(summary, indent=1))
    if args.csv:
        write_csv(args.csv, data)
    print(f'wrote {args.out} ({len(data["rooms"])} rooms)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
