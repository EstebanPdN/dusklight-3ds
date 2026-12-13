#!/usr/bin/env python3
"""Beta 03 guard B1: the switch defaults in the source equal the Kept list.

    check_kept_switches.py [--root TREE] [--protocol protocol.md]

Reads Tools/3ds/kept_switches.json and checks, in the source tree:
- perf_features.hpp: the `shipped` defaults switch on exactly `features_on`; `moreChosen` exactly `more_on`;
- d_native_logic.h: each `logic` default of Config;
- logic_pace.hpp: LogicPace::waitForTick;
- memory_budget.hpp: gameArenaBytes in MiB;
and, with --protocol, that the Kept line of protocol.md names exactly the keys of `protocol_kept`.
Exit 0 when all agree, 1 with one line per difference.
"""
import argparse
import json
import re
import sys
from pathlib import Path


def _cut(text, start, end):
    at = text.find(start)
    if at < 0:
        raise ValueError(f'not found: {start!r}')
    stop = text.find(end, at + len(start))
    if stop < 0:
        raise ValueError(f'no end after {start!r}')
    return re.sub(r'//[^\n]*', '', text[at + len(start): stop])


def feature_defaults(text):
    names = re.findall(r'"([^"]+)"', _cut(text, 'names[unsigned(Id::count)]{', '};'))
    values = re.findall(r'\b(true|false)\b', _cut(text, 'shipped=std::to_array<bool>({', '});'))
    if len(names) != len(values):
        raise ValueError(f'perf_features.hpp: {len(names)} names but {len(values)} shipped defaults')
    more = re.findall(r'"([^"]+)"', _cut(text, 'moreNames[unsigned(More::count)]{', '};'))
    more_values = re.findall(r'\b(true|false)\b', _cut(text, 'moreChosen=std::to_array<bool>({', '});'))
    if len(more) != len(more_values):
        raise ValueError(f'perf_features.hpp: {len(more)} more names but {len(more_values)} defaults')
    return ({n for n, v in zip(names, values) if v == 'true'}, set(names),
            {n for n, v in zip(more, more_values) if v == 'true'}, set(more))


def logic_default(text, field):
    match = re.search(r'\b' + re.escape(field) + r'\s*=\s*(\w+)\s*;', _cut(text, 'struct Config {', '};'))
    return match.group(1) if match else None


def protocol_kept(text):
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.strip().lower().startswith('## kept'):
            for body in lines[i + 1:]:
                if body.strip():
                    first = body.split('.')[0]
                    return {w.strip() for w in first.split(',') if w.strip()}
    raise ValueError('protocol.md: no "## Kept" section')


def check(root, protocol=None):
    root = Path(root)
    want = json.loads((root / 'Tools/3ds/kept_switches.json').read_text())
    rt = root / 'Source/platforms/3ds/runtime'
    problems = []
    on, names, more_on, more_names = feature_defaults((rt / 'perf_features.hpp').read_text())
    for name in sorted(set(want['features_on']) - names):
        problems.append(f'kept_switches.json names an unknown feature {name}')
    for name in sorted(on - set(want['features_on'])):
        problems.append(f'feature {name} ships on but is not in the Kept list')
    for name in sorted(set(want['features_on']) - on):
        problems.append(f'feature {name} is in the Kept list but ships off')
    for name in sorted(set(want['more_on']) - more_names):
        problems.append(f'kept_switches.json names an unknown paint switch {name}')
    for name in sorted(more_on ^ set(want['more_on'])):
        problems.append(f'paint switch {name}: default {"on" if name in more_on else "off"}, Kept list says the other')
    logic = (root / 'Source/include/d/d_native_logic.h').read_text()
    for field, value in want['logic'].items():
        got = logic_default(logic, field)
        if got != value:
            problems.append(f'logic {field} defaults to {got}, Kept list says {value}')
    pace = (rt / 'logic_pace.hpp').read_text()
    match = re.search(r'bool\s+waitForTick\s*\{\s*(true|false)\s*\}', pace)
    if not match or (match.group(1) == 'true') != want['pace_wait_for_tick']:
        problems.append(f'LogicPace::waitForTick is {match.group(1) if match else "missing"}, Kept list says {want["pace_wait_for_tick"]}')
    match = re.search(r'gameArenaBytes\s*=\s*(\d+)\s*\*\s*MiB', (rt / 'memory_budget.hpp').read_text())
    if not match or int(match.group(1)) != want['game_arena_mib']:
        problems.append(f'gameArenaBytes is {match.group(1) if match else "missing"} MiB, Kept list says {want["game_arena_mib"]}')
    if protocol:
        listed = protocol_kept(Path(protocol).read_text())
        keys = set(want['protocol_kept'])
        for name in sorted(listed - keys):
            problems.append(f'protocol.md Kept names {name!r}, kept_switches.json does not')
        for name in sorted(keys - listed):
            problems.append(f'kept_switches.json keeps {name!r}, protocol.md Kept does not')
    return problems


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--root', default=Path(__file__).resolve().parents[2], type=Path)
    parser.add_argument('--protocol', type=Path)
    args = parser.parse_args(argv)
    try:
        problems = check(args.root, args.protocol)
    except (OSError, ValueError, KeyError) as error:
        print(f'check_kept_switches: {error}', file=sys.stderr)
        return 1
    for line in problems:
        print('B1: ' + line)
    if not problems:
        print('B1: switch defaults equal the Kept list')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
