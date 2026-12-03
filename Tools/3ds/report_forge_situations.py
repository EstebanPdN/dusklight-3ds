#!/usr/bin/env python3
"""Export contiguous situations from one DuskLight forge.test receipt to the tests-new3ds CSV."""
import argparse
import csv
import hashlib
import json
import re
import sys
from bisect import bisect_left
from collections import defaultdict
from itertools import accumulate, groupby, pairwise
from pathlib import Path
from statistics import mean

from analyze_cadence import CLOCK

FIELDS = ('series', 'build', 'room', 'phase', 'configuration', 'heading_degrees', 'frames',
          'seconds', 'fps', 'ms_per_frame', 'CPU_ms', 'GPU_ms', 'draws', 'run',
          'cia_sha256', 'cia_before_manifest_sha256')
DIAGNOSTIC_PHASES = {'profile', 'onecore', 'plain', 'RAM+VRAM dump'}
APPROACH_PHASES = {'requesting', 'settling', 'loading'}


def checked_csv(folder, receipt, name):
    path = folder / name
    if hashlib.sha256(path.read_bytes()).hexdigest() != receipt['files'][name]['sha256']:
        raise ValueError(f'Wrong checksum in {path}')
    with path.open(newline='') as source:
        return list(csv.DictReader(source))


def windows(intervals):
    """Shortest whole-picture window reaching two seconds from each starting picture."""
    elapsed = list(accumulate(intervals, initial=0))
    slow = list(accumulate((ticks * 20 > CLOCK for ticks in intervals), initial=0))
    worst = sustained = None
    for start, begin in enumerate(elapsed[:-1]):
        end = bisect_left(elapsed, begin + 2 * CLOCK, lo=start + 1)
        if end == len(elapsed):
            break
        ticks, count = elapsed[end] - begin, end - start
        candidate = (count * CLOCK / ticks, start, end)
        if worst is None or candidate < worst:
            worst = candidate
        nslow = slow[end] - slow[start]
        if (count * CLOCK < 20 * ticks and nslow >= 3 and 2 * nslow >= count and
                ticks - max(intervals[start:end]) >= CLOCK and
                (sustained is None or candidate < sustained)):
            sustained = candidate
    return worst, sustained


def situations(folder, receipt):
    read = lambda name: checked_csv(folder, receipt, name)
    pictures = read('play-frames.csv')
    diagnostics = {int(r['frame']): r['flags'] for r in read('frames.csv')}
    if 'map-play.csv' in receipt['files']:
        route = {int(r['frame']): r for r in read('map-play.csv')}
        summaries = {}
    else:
        route = {}
        summaries = defaultdict(list)
        for result in read('summary.csv'):
            summaries[result['zone']].append(result)
    visits = {}
    last_case = pictures[0]['scenario'] if pictures else None
    if last_case:
        visits[last_case] = 0
    for previous, row in pairwise(pictures):
        number = int(row['frame'])
        ticks = int(row['submit_tick']) - int(previous['submit_tick'])
        if number != int(previous['frame']) + 1 or ticks <= 0:
            raise ValueError(f'Discontinuous interval at frame {number}')
        room = f"{row['stage']}/{row['room']}"
        case = row['scenario']
        if route:
            leg = route.get(number)
            if not leg:
                yield None, row, ticks
                continue
            if (row['stage'], row['room']) != (leg['stage'], leg['room']):
                raise ValueError(f'Different room in map-play, frame {number}')
            entry = f"{leg['location']}, visit {leg['visit']}, point {leg['point']}"
            phase = leg['action']
        else:
            phase = row['phase']
            results = summaries.get(case)
            if not results:
                yield None, row, ticks
                continue
            if case != last_case or (len(results) > 1 and phase in {'loading', 'requesting'} and
                                     previous['phase'] not in APPROACH_PHASES):
                visits[case] = visits.get(case, -1) + 1
            last_case = case
            visit = visits[case]
            if visit >= len(results):
                raise ValueError(f'Missing summary for visit {visit + 1} of case {case}')
            summary = results[visit]
            if not phase or phase in APPROACH_PHASES or phase in DIAGNOSTIC_PHASES:
                yield None, row, ticks
                continue
            entry = (f"case {case}, entry {summary['stage']}/{summary['room']} "
                     f"point {summary['point']}, {summary['form']}, result {summary['status']}")
            if len(results) > 1:
                entry += f", visit {visit + 1}"
        yield (room, entry, phase, row['scene_flags'], diagnostics.get(number, '?')), row, ticks


def identifiers(header, pattern):
    text = (Path(__file__).resolve().parents[2] / 'Source/include/d' / header).read_text()
    return {int(value, 16): name for value, name in re.findall(pattern, text)}


def report(folder, label, player_states=False):
    if player_states:
        actions = identifiers('actor/d_a_alink.h', r'/\* (0x[0-9A-Fa-f]+) \*/ PROC_(\w+)')
        items = identifiers('d_item_data.h', r'/\* (0x[0-9A-Fa-f]+) \*/ dItemNo_(\w+?)_e\b')
    receipt = json.loads((folder / 'receipt.json').read_text())
    if receipt['run'] != folder.name or receipt['state'] != 'passed':
        raise ValueError(f'Incomplete receipt or one from another run in {folder}')
    for key, group in groupby(situations(folder, receipt), key=lambda sample: sample[0]):
        if key is None:
            continue
        room, entry, phase, scene, flags = key
        rows = list(group)
        yield from measurements(receipt, label, key, rows)
        if player_states:
            for (proc, item), action_rows in groupby(rows, key=lambda sample: (sample[1]['proc'], sample[1]['item'])):
                action = actions.get(int(proc), proc)
                equipment = items.get(int(item), item)
                state = room, entry, f'{phase} / {action} / {equipment}', scene, flags
                yield from measurements(receipt, label, state, list(action_rows))


def measurements(receipt, label, key, rows):
    room, entry, phase, scene, flags = key
    intervals = [ticks for _, _, ticks in rows]
    worst, sustained = windows(intervals)
    spans = [('mean', 0, len(rows))]
    if worst:
        spans.append(('worst 2 s', *worst[1:]))
    if sustained:
        spans.append(('sustained <20', *sustained[1:]))
    for name, first, end in spans:
        sample = [row for _, row, _ in rows[first:end]]
        seconds = sum(intervals[first:end]) / CLOCK
        count = len(sample)
        config = (f"{entry}, state {scene}, diagnostic flags {flags}, "
                  f"frames {sample[0]['frame']}-{sample[-1]['frame']}")
        yield ['protocol v1', label, room, f'{phase} {name}', config,
               round(int(sample[0]['yaw']) * 360 / 65536, 2), count, round(seconds, 6),
               round(count / seconds, 3), round(1000 * seconds / count, 3),
               *(round(mean(float(row[k]) for row in sample), 3)
                 for k in ('exec_ms', 'gpu_ms', 'draws')),
               receipt['run'], receipt['cia_sha256'], receipt['source_sha256']]

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('receipt_folder', type=Path)
    parser.add_argument('label', help='Build or intervention name for the measurement CSV')
    parser.add_argument('--player-states', action='store_true', help='Also split each action by Link procedure and equipped item')
    args = parser.parse_args()
    writer = csv.writer(sys.stdout)
    writer.writerow(FIELDS)
    writer.writerows(report(args.receipt_folder, args.label, args.player_states))
