#!/usr/bin/env python3
"""Translate demo timeline positions from an isolated baseline into R12 measure-at.txt triggers.

Run the same case again with the printed picture numbers. Verify the actual demo positions
in the new cadence trace and measure.txt: the two machines can advance logic at different rates.
"""
import argparse
import csv
from pathlib import Path

from analyze_cadence import read_step


def planned_pictures(tour, step, positions):
    receipt = dict(line.split('=', 1) for line in (tour / 'tour.txt').read_text().splitlines() if '=' in line)
    if (receipt.get('first_case'), receipt.get('last_case'), receipt.get('result')) != (str(step), str(step), 'complete'):
        raise ValueError('use a completed one-case baseline started with the same tour configuration')
    with (tour / 'story.csv').open() as file:
        stories = [row for row in csv.DictReader(file) if row['zone'] == str(step)]
    if len(stories) != 1 or stories[0]['result'] != 'pass' or int(stories[0]['timeline_ticks']) == 0:
        raise ValueError('missing completed timeline for this case')
    stage = stories[0]['origin_stage'].encode().ljust(8, b'\0')
    room = int(stories[0]['origin_room'])
    pictures = list(read_step(tour / f'cadence-{step:03}.bin', step))
    planned = []
    for position in positions:
        hits = []
        for before, after in zip(pictures, pictures[1:]):
            if not before.demo < position <= after.demo or after.frame != before.frame + 1:
                continue
            if any(r.stage != stage or r.room != room or r.phase != 1 or r.scene != 3 or r.flags for r in (before, after)):
                continue
            # Actor-controlled cameras without a timeline use the submission number.
            if before.frame == before.demo and after.frame == after.demo:
                continue
            hits.append(after.frame)
        if len(hits) != 1:
            raise ValueError(f'demo {position}: expected one clean crossing in the starting room, found {len(hits)}')
        planned.append(hits[0])
    return planned


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tour', type=Path)
    parser.add_argument('step', type=int)
    parser.add_argument('positions', type=int, nargs='+')
    args = parser.parse_args()
    if len(args.positions) > 16 or sorted(set(args.positions)) != args.positions:
        parser.error('supply up to 16 distinct, increasing demo positions')
    try:
        print(*planned_pictures(args.tour, args.step, args.positions))
    except (OSError, ValueError, KeyError) as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()
