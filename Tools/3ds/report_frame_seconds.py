#!/usr/bin/env python3
"""Rank submitted frames by room and activity. Input: a frame-seconds CSV or an SD dump root."""
from contextlib import redirect_stdout
from io import StringIO
import argparse
import csv
import re
from collections import defaultdict
from dataclasses import dataclass, field
from itertools import groupby
from pathlib import Path

from analyze_cadence import CLOCK, read_step
from measure_report import blocks, parse_block, process_names


@dataclass
class Stats:
    frames: int = 0
    ticks: int = 0
    worst: int = 0
    slow: int = 0
    evidence: str = ''
    costs: dict = field(default_factory=dict)

    def add(self, n, ticks, worst, slow, source, costs):
        self.frames += n
        self.ticks += ticks
        self.slow += slow
        if worst > self.worst:
            self.worst, self.evidence = worst, source
        for name, total in costs.items():
            value, count = self.costs.get(name, (0, 0))
            self.costs[name] = value + total, count + n

    @property
    def alert(self):
        return self.slow or self.frames * CLOCK <= self.ticks * 25


def table(title, groups, key_label='Room'):
    print(f'\n## {title}\n')
    print(f'| {key_label} | Situation | Sample status | Sample (s) | Frames | FPS | Worst ms | >50 ms | CPU / GPU ms | Draws | Paint / update / draw / audio / GPU wait ms (n) | Peak evidence |')
    print('|---|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|')
    for (room, situation), s in sorted(groups.items(), key=lambda x: (
            not x[1].alert, -x[1].worst, x[1].frames / x[1].ticks, x[0])):
        def mean(k):
            total, count = s.costs.get(k, (0, 0))
            return f'{total/count:.2f}' if count else '—'
        parts = ('paint','update','draw','audio','wait')
        sampled = s.costs.get('paint', (0, 0))[1]
        subsystems = (' / '.join(mean(k) for k in parts) + f' ({sampled})') if sampled else '—'
        status = 'threshold exceeded' if s.alert else 'within threshold in sample'
        print(f'| {room} | {situation} | {status} | {s.ticks/CLOCK:.3f} | {s.frames} | {s.frames*CLOCK/s.ticks:.2f} | '
              f'{s.worst*1000/CLOCK:.2f} | {s.slow} | {mean("cpu")} / {mean("gpu")} | '
              f'{mean("draws")} | {subsystems} | {s.evidence} |')


def operation(flags):
    return '+'.join(name for bit, name in enumerate(('diag', 'capture', 'SD writer', 'dump')) if flags & 1 << bit)


def scene_label(scene):
    if scene == 255:
        return 'scene not measured'
    return '+'.join(name for bit, name in enumerate(('demo', 'event', 'transition')) if scene & 1 << bit)


def add(groups, room, activity, diag, *args):
    category = 'diagnostic' if diag else 'no diagnostic mark'
    rooms, situations = groups
    rooms[room, category].add(*args)
    situations[room, ' · '.join(filter(None, (activity, diag)))].add(*args)


def csv_rows(path):
    with path.open() as source:
        return list(csv.DictReader(source))


def properties(text):
    return dict(line.split('=', 1) for line in text.splitlines() if '=' in line)


def bursts(root, tour):
    """Identify timed diagnostic bursts even when their frame flag was zero."""
    intervals, owners = {}, []
    paths = sorted(tour.glob('*/measure.txt')) + list(tour.glob('measure-unfinished.txt'))
    for path in sorted((root/'dumps').glob('*/info.txt')):
        info = properties(path.read_text().partition('[state]')[0])
        if info.get('test_tour', '').endswith('/tour/' + tour.name):
            paths.append(path)
    names = process_names()
    for path in paths:
        text = path.read_text()
        info = properties(text.partition('[state]')[0]) if path.name == 'info.txt' else {}
        for block in blocks(text):
            b = parse_block(block)
            lo, hi = map(int, b['head']['frames'].split('-'))
            kind = 'measurement'
            if b['reference']:
                kind += ' reference'
            elif b['without']:
                kind += ' without ' + b['without']
            if path.name == 'info.txt':
                kind += ' from dump'
            step = int(b['label'].get('zone', info.get('test_zone', 0)))
            for frame in range(lo, hi + 1):
                intervals[step, frame] = kind
            owner = max(b['gpu_owners'], key=lambda o: o['ms'], default=None)
            if owner and owner['ms'] > 0:
                profile = owner['profile']
                area = b['label'].get('stage', info.get('stage','?')) + '/' + b['label'].get('room', info.get('room','?'))
                owners.append((area, owner['ms'], names.get(profile, str(profile)), str(path.relative_to(root)), lo, hi))
    return intervals, owners


def archive(root, groups):
    owners = []
    for tour in sorted((root/'tour').glob('[0-9]*')):
        meta = properties((tour/'tour.txt').read_text())
        plan = {int(r['zone']): r for r in csv_rows(tour/'story-plan.csv')}
        zones = {int(r['zone']): r for r in csv_rows(tour/'zones.csv')}
        receipts = {int(r['zone']): r for r in csv_rows(tour/'summary.csv')}
        diagnostic, measured = bursts(root, tour)
        owners.extend(measured)
        print(f"\n**Tour {tour.name}** · {meta.get('build')} · {meta.get('result','no closing record')} · "
              f"{meta.get('zones_finished','?')}/{meta['zones']} cases finished. "
              f"Declared device: new3ds={meta.get('new3ds','?')}.")
        tour_outcomes(tour, meta, receipts.values())
        available = set()
        previous = None
        for path in sorted(tour.glob('cadence-*.bin')):
            step = int(path.stem.split('-')[-1])
            try:
                rows = list(read_step(path, step))
                if any(r.ticks <= 0 for r in rows):
                    raise ValueError('non-positive interval')
            except ValueError as err:
                print(f'\n- Partial or invalid trace {tour.name}/{path.name} ({err}).')
                continue
            available.add(step)
            local = {}
            for history in tour.glob(f'{step:03}-*/frames.csv'):
                for row in csv_rows(history):
                    local[int(row['frame']),row['stage'],int(row['room'])] = row
            for r in rows:
                if previous is not None and previous + 1 != r.frame:
                    print(f'\n- Discontinuity in {tour.name}/{path.name}, frame {r.frame} after {previous}.')
                previous = r.frame
                room = (r.stage.rstrip(bytes(1)).decode() or '?') + '/' + str(r.room)
                phase = ('between zones (unlabelled)' if r.phase == 255 else
                         ('load', 'game', 'arrival', 'evidence')[r.phase]
                         if step in plan and r.phase < 4 else f'phase {r.phase}')
                diag = '+'.join(filter(None,(operation(r.flags), diagnostic.get((step, r.frame)),
                                             'evidence' if phase == 'evidence' else '')))
                activity = ' · '.join(filter(None,(f"{tour.name}/{step:03} {plan.get(step, {}).get('step', '')}",
                                                    phase, scene_label(r.scene))))
                evidence = f'{tour.name}/{path.name} #{r.frame}'
                costs = {'cpu':r.cpu/1000, 'gpu':r.gpu/1000, 'draws':r.draws}
                row = local.get((r.frame, r.stage.rstrip(bytes(1)).decode(), r.room))
                if row:
                    costs.update({k:float(row[k+'_ms']) for k in ('paint','update','draw')})
                    costs['audio'] = float(row['audio_mix_ms'])
                    costs['wait'] = sum(float(row[k+'_ms']) for k in ('gpu_begin','gpu_end','gpu_complete','present'))
                add(groups, room, activity, diag, 1, r.ticks, r.ticks, int(r.ticks*20>CLOCK), evidence,
                    costs)
        missing = set(range(1, int(meta['zones'])+1))-available
        unfinished = sorted(available - receipts.keys())
        print(f"\n{len(available)} complete traces. With trace but no zone receipt: {unfinished or 'none'}. "
              f"{len(missing)} traces missing.")
        for step in sorted(missing & (plan.keys() | zones.keys())):
            record = plan.get(step, zones.get(step))
            print(f"\n- No sample {step:03} {record.get('step','')} ({record['stage']}/{record['room']}).")
        unnamed = sorted(missing - plan.keys() - zones.keys())
        if unnamed:
            print('\nCases with no trace and no room in the manifest: ' + ranges(unnamed) + '.')
    if not any(groups):
        raise ValueError('no usable trace')
    report_gpu_owners(owners)


def report_gpu_owners(owners):
    if owners:
        print('\n## Measured GPU owner per room\n')
        print('Maximum of the means of the instrumented bursts. The owner can be a '
              'process or a renderer pass. Individual materials are not listed in these tables.\n')
        seen = set()
        for area, ms, owner, path, lo, hi in sorted(owners, key=lambda x: -x[1]):
            if area not in seen:
                print(f'- {area} · {owner} · {ms:.3f} ms/frame of GPU · {path} #{lo}–{hi}')
                seen.add(area)


def foliage(root):
    path = root/'foliage-ab.csv'
    if not path.exists():
        return
    history = {r['frame']:r for r in csv_rows(root/'frames.csv')}
    cases = defaultdict(Stats)
    for r in csv_rows(path):
        h = history.get(r['frame'])
        # Match independent counters before borrowing room metadata from a sibling file.
        room = '?'
        if (h and h['draws'] == r['draws'] and abs(float(h['exec_ms'])-float(r['cpu_exec_ms'])) < .011
                and abs(float(h['gpu_busy_ms'])-float(r['gpu_busy_ms'])) < .011):
            room = f"{h['stage']}/{h['room']}"
        duration = float(r['frame_ms'])
        ticks = round(duration*CLOCK/1000)
        label = f"foliage A/B · pose {r['pose']} · {r['arm']} · warm={r['warm']}"
        cases[room,label].add(1,ticks,ticks,int(duration>50),f"{path.name} #{r['frame']}",
                              {'cpu':float(r['cpu_exec_ms']), 'gpu':float(r['gpu_busy_ms']), 'draws':int(r['draws'])})
    table('Foliage diagnostic trial (own frame_ms, outside the tour)',cases)


def missing_rooms(groups):
    inventory = Path(__file__).resolve().parents[2]/'Source/platforms/3ds/runtime/zone_table.inc'
    rooms, stages = inventory.read_text().split('inline constexpr ZoneStage')
    numbers = re.findall(r'\{(-?\d+),\d+\}', rooms)
    observed = {room for room, _ in groups[0]}
    print('\n## Rooms in the current inventory with no frames in the cadence traces\n')
    for stage, name, first, count in re.findall(r'\{"([^"]+)","([^"]+)",(\d+),(\d+),', stages):
        absent = sorted(int(r) for r in numbers[int(first):int(first)+int(count)] if f'{stage}/{r}' not in observed)
        if absent:
            print(f'- {stage} ({name}) · {ranges(absent)}')


def ranges(values):
    spans = []
    for v in values:
        if spans and spans[-1][-1] + 1 == v:
            spans[-1][1] = v
        else:
            spans.append([v, v])
    return ', '.join(str(a) if a == b else f'{a}–{b}' for a,b in spans)


def seconds(path, groups, per_second=False):
    windows = defaultdict(Stats)
    count, previous, footer = 0, None, None
    gaps = []
    with path.open() as stream:
        header = stream.readline().rstrip().split(',')
        for number, line in enumerate(stream, 2):
            if not line.endswith('\n'):
                print(f'\nUnconfirmed tail at line {number}.')
                break
            if footer:
                raise ValueError('data after closing record')
            if line.startswith('#'):
                footer = re.fullmatch(r'# end frames=(\d+) dropped=(\d+)\n',line)
                if not footer:
                    raise ValueError('invalid closing record')
                continue
            fields = line.rstrip('\n').split(',')
            r = dict(zip(header, fields, strict=True))
            n, ticks, worst, slow, first, last, peak = (int(r[k]) for k in
                ('frames','elapsed_ticks','worst_ticks','over50','first','last','worst_frame'))
            if not (last-first+1 == n > 0 and first <= peak <= last and ticks >= worst > 0 and
                    0 <= slow <= n and bool(slow) == (worst*20 > CLOCK)):
                raise ValueError(f'invalid segment at line {number}')
            if previous is not None and first != previous+1:
                gaps.append(f'{previous}→{first}')
            previous = last
            count += n
            costs = {k:int(r[k+'_ticks'])*1000/CLOCK for k in ('cpu','gpu','paint','update','draw','audio','wait')}
            costs['draws'] = int(r['draws'])
            situation = f"{r['activity'] or 'unlabelled activity'} · step {r['step']} zone {r['zone']} phase {r['phase']}"
            situation += ' ' + scene_label(int(r['scene']))
            evidence = f"{path.name} s{r['second']} #{peak} (line {number})"
            evidence += (f" · CPU {int(r['worst_cpu_ticks'])*1000/CLOCK:.2f} / "
                         f"GPU {int(r['worst_gpu_ticks'])*1000/CLOCK:.2f} ms · {r['worst_draws']} draws")
            if int(r['create_max_ticks']):
                evidence += f" · segment max creation, profile {r['create_process']}"
            if per_second:
                windows[int(r['second'])].add(n,ticks,worst,slow,evidence,costs)
            diag = operation(int(r['flags']))
            if int(r['diagnostic']):
                diag = '+'.join(filter(None, ('diagnostic activity',diag)))
            add(groups, f"{r['stage'] or '?'}/{r['room']}", situation.strip(), diag,
                n,ticks,worst,slow,evidence,costs)
    if per_second and windows:
        print('\n## Frames submitted per second\n')
        print('Each row covers one second of the console clock. The last one may be partial. '
              'The slowest interval keeps its whole duration in the second where it ends. '
              'CPU and GPU costs are means per submitted frame.\n')
        print('| Second | Frames submitted | Worst interval (ms) | CPU (ms) | GPU (ms) | Draws/frame |')
        print('|---:|---:|---:|---:|---:|---:|')
        lost = bool(gaps or (footer and int(footer[2])))
        for second in range(max(windows)+1):
            s = windows.get(second)
            if not s:
                print(f"| {second} | {'no data' if lost else '0'} | — | — | — | — |")
                continue
            mean = [s.costs[k][0]/s.costs[k][1] for k in ('cpu','gpu','draws')]
            print(f'| {second} | {s.frames} | {s.worst*1000/CLOCK:.2f} | '
                  f'{mean[0]:.2f} | {mean[1]:.2f} | {mean[2]:.1f} |')
    if footer and count + int(footer[2]) != int(footer[1]):
        raise ValueError('inconsistent closing count')
    print(f"\n{count} frames saved; " + (f"closing record found, {footer[2]} frames lost." if footer else
          'partial capture without final receipt.') + (' Discontinuities: ' + ', '.join(gaps) if gaps else ''))


def tour_outcomes(tour, meta, receipts):
    if meta.get('mode') != 'everything':
        return
    def ranges(numbers):
        spans = []
        for _, run in groupby(enumerate(sorted(numbers)), lambda entry: entry[1] - entry[0]):
            values = [value for _, value in run]
            spans.append(str(values[0]) if len(values) == 1 else f"{values[0]}–{values[-1]}")
        return ', '.join(spans) or 'none'

    if (tour/'zones.csv').is_file():
        starts = [int(row['zone']) for row in csv_rows(tour/'zones.csv')]
        ends = [int(row['zone']) for row in receipts]
        first, last = int(meta.get('first_case', 1)), int(meta.get('last_case', meta.get('zones', 0)))
        expected = set(range(first, last + 1))
        print(f"Cases entered: {ranges(set(starts))}. With receipt: {ranges(set(ends))}. "
              f"Pending within range {first}–{last}: {ranges(expected - set(ends))}.")
        if ends != list(dict.fromkeys(ends)) or set(ends) - set(starts):
            print("Some receipts are repeated or have no matching entry.")
        if 'zones_finished' in meta and int(meta['zones_finished']) != len(set(ends)):
            print(f"The manifest declares {meta['zones_finished']} cases finished.")
    plan = tour/'story-plan.csv'
    story = ({int(row['zone']) for row in csv_rows(plan)} if plan.is_file()
             else range(1, int(meta.get('last_step', 0)) + 1))
    problems, unknown = [], []
    for row in receipts:
        case = int(row['zone'])
        reason = row['status']
        if case in story:
            if reason == 'pass':
                continue
        elif reason == 'ok':
            form = 'w' if row['form'] == 'wolf' else 'h'
            report = tour/f"{case:03}-{row['stage']}-r{int(row['room']):02}-{form}"/'report.txt'
            if not report.is_file():
                unknown.append(case)
                continue
            end = properties(report.read_text(errors='replace'))
            if end.get('life_at_end') == '-1' or end.get('final_room') == '-1':
                reason = 'no player or no room at the end'
            elif any(end.get(k) is None for k in ('final_stage', 'final_room', 'life_at_end')):
                unknown.append(case)
                continue
            elif (end['final_stage'], end['final_room']) != (row['stage'], row['room']):
                reason = f"ended in {end['final_stage']}/{end['final_room']}"
            else:
                continue
        problems.append(f"{case} {row['stage']}/{row['room']} ({reason})")
    print(f"Cases with a failed result or incompatible ending: {len(problems)}. "
          f"Failures declared by the build: {meta.get('failures', 'no closing record')}.")
    for item in problems:
        print(f"- {item}")
    if unknown:
        print("Visit receipts without enough data to check the ending: " + ', '.join(map(str, unknown)) + ".")


def main(path, per_second=False):
    print('# Performance per room and situation\n')
    print('Alert if a frame exceeds 50 ms or the mean is 25 FPS or less. FPS = frames / '
          'sum of submit intervals in seconds. Ordered by alert, then by worst interval. '
          'CPU and GPU are means and may overlap. A result within the threshold only describes the observed frames.')
    notes = StringIO()
    sessions = sorted(path.glob('frame-seconds-*.csv')) if path.is_dir() else []
    if sessions:
        for session in sessions:
            print(f'\n### Session {session.name}\n')
            groups = defaultdict(Stats), defaultdict(Stats)
            seconds(session, groups, per_second)
            table('Rooms', groups[0])
            table('Situations', groups[1])
            missing_rooms(groups)
        for manifest in sorted((path/'tour').glob('*/tour.txt')):
            meta = properties(manifest.read_text())
            print(f"\n### Tour {manifest.parent.name} · {meta.get('build', 'unidentified build')}\n")
            summary = manifest.parent/'summary.csv'
            receipts = csv_rows(summary) if summary.is_file() else []
            received = len(receipts) if summary.is_file() else None
            print(f"{received if received is not None else '?'} of {meta.get('zones', '?')} cases with receipt. "
                  f"Result: {meta.get('result', 'in progress')}.")
            tour_outcomes(manifest.parent, meta, receipts)
            report_gpu_owners(bursts(path, manifest.parent)[1])
        return
    groups = defaultdict(Stats), defaultdict(Stats)
    if path.is_dir():
        with redirect_stdout(notes):
            archive(path, groups)
        print(f'\nSource: {path.name}/tour. Reproduce from the repository root with '
              f'`python3 Tools/3ds/report_frame_seconds.py {path.as_posix()}`. '
              'Tour receipts and missing cases are listed after the tables.')
        for line in notes.getvalue().splitlines():
            if line.startswith('**Tour'):
                print('\n' + line)

    else:
        seconds(path, groups, per_second)
    table('Rooms', groups[0])
    table('Situations', groups[1])
    if path.is_dir():
        foliage(path)
        print('\n## Tour coverage')
        print(notes.getvalue())
        missing_rooms(groups)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('path',type=Path)
    try:
        parser.add_argument('--per-second', action='store_true', help='add per-second windows from a frame-seconds CSV')
        args = parser.parse_args()
        if args.per_second and args.path.is_dir() and not any(args.path.glob('frame-seconds-*.csv')):
            parser.error('--per-second requires at least one session CSV')
        main(args.path, args.per_second)
    except (KeyError, ValueError, OSError) as err:
        parser.exit(2, f'{err}\n')
