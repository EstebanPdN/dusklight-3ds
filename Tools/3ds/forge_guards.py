#!/usr/bin/env python3
"""Beta 03 run guards R1-R5 (protocol.md): a run that fails one does not count.

    python3 -I Tools/3ds/forge_guards.py RUN_DIR... [--registry FILE] [--json]

R1 the GX worker drew on core 2: the log says the worker is on and running on core 2, tour.txt says
   second_core=on, and the learned strikes of this build are 0.
R2 the game-speed mode of the run is the one its CIA was built for (real-speed-off.txt baked or not).
R3 the build code of the run (runtime/build_identity.hpp) equals the one package.py recorded for the
   CIA whose sha256 is in receipt.json.
R4 no verify, probe, capture or census switch is on, unless the CIA was built as a diagnostic one
   (FORGE_DIAGNOSTIC=<why> at build time); the files the game says it baked equal the registry's.
R5 per case: status ok and at least 150 pictures.

The registry is the JSON-lines file package.py appends to (default
~/Library/Application Support/forge.test/dusklight-builds.jsonl, or FORGE_BUILD_REGISTRY).
Exit 0 when every run passes, 1 otherwise, 2 on a usage problem.
"""
import argparse
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

MIN_PICTURES = 150
DIAGNOSTIC_NAME = re.compile(r'verify|probe|capture|census|detail|trace|camera-log|route-log', re.I)
DIAGNOSTIC_TEXT = re.compile(r'\bverify\b|\bp?census\b|(^|[\s=,])v(\b|$)|=\s*2\b', re.I | re.M)
# One-word switch files (gx-worker.txt `wv`, pica-blocks.txt `v`, native-packets.txt `c`): v verify, c capture/census.
SHORT_DIAGNOSTIC = re.compile(r'\w{0,3}[vc]\w{0,3}', re.I)
DIAGNOSTIC_WORD = re.compile(r'verify|probe|capture|census|route_log=1', re.I)


def default_registry():
    return Path(os.environ.get('FORGE_BUILD_REGISTRY') or
                Path.home() / 'Library/Application Support/forge.test/dusklight-builds.jsonl')


def load_registry(path=None):
    """sha256 of a CIA -> its newest registry entry."""
    table = {}
    path = Path(path) if path else default_registry()
    if path.is_file():
        for line in path.read_text(encoding='utf-8').splitlines():
            if line.strip():
                entry = json.loads(line)
                table[entry['sha256']] = entry
    return table


def key_values(path):
    values = {}
    if Path(path).is_file():
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            if '=' in line:
                key, value = line.split('=', 1)
                values.setdefault(key.strip(), value.strip())
    return values


def run_facts(run_dir):
    """What a run says about itself: second core, strikes, speed mode, build code, baked files."""
    run_dir = Path(run_dir)
    tour = key_values(run_dir / 'tour.txt')
    log_path = run_dir / 'log.txt'
    log = log_path.read_text(encoding='utf-8', errors='replace') if log_path.is_file() else ''
    facts = {'second_core': tour.get('second_core', '').split(':')[0] or None,
             'worker_on': bool(re.search(r'^Native GX worker: (on\b|running on core 2|worker on core 2)', log, re.M)),
             'worker_core2': 'Native GX worker: running on core 2' in log,
             'worker_learned_off': bool(re.search(r'^Native GX worker: (off, learned|learned off)', log, re.M)),
             'worker_strikes': None, 'real_speed': tour.get('real_speed'), 'build_code': tour.get('build_code'),
             'core_probe': tour.get('core_probe'), 'baked': None, 'harness': tour.get('harness', '')}
    if tour.get('worker_strikes', '').isdigit():
        facts['worker_strikes'] = int(tour['worker_strikes'])
    else:
        match = re.search(r'^Native GX worker: (?:on; |learned off on this SD \()(\d+) (?:start|strikes)', log, re.M)
        facts['worker_strikes'] = int(match.group(1)) if match else (0 if facts['worker_on'] else None)
    if facts['real_speed'] in (None, 'unknown'):
        if 'Native game speed: 30 logic ticks per second' in log:
            facts['real_speed'] = 'on'
        elif 'Native game speed: one logic tick per picture' in log:
            facts['real_speed'] = 'off'
    if not facts['build_code']:
        match = re.search(r'^Native build: code ([0-9a-f]{16})', log, re.M)
        facts['build_code'] = match.group(1) if match else None
    match = re.search(r'^forge\.test baked SD files: (.*)$', log, re.M)
    if match:
        facts['baked'] = sorted(set(re.findall(r'[\w.-]+\.txt', match.group(1).lower())))
    return facts


def diagnostic_switches(entry):
    """Names of the verify/probe/capture switches a registry entry says its CIA carries."""
    found = []
    contents = entry.get('sd_contents') or {}
    for name in entry.get('sd_files', []):
        if DIAGNOSTIC_NAME.search(name):
            found.append(name)
        elif DIAGNOSTIC_TEXT.search(contents.get(name, '')) or SHORT_DIAGNOSTIC.fullmatch(contents.get(name, '').strip()):
            found.append(f'{name} ({contents[name].strip()[:40]})')
    found += [w for w in entry.get('words', '').split() if DIAGNOSTIC_WORD.search(w)]
    return found


def check_run(run, registry):
    """Guard failures of one run as a dict: facts, entry, failures (list of 'Rn: text')."""
    facts = run_facts(run.path)
    failures = []
    # forge.test repackages the CIA for its test slot: receipt.json's source_sha256 is the built file's
    receipt = run.receipt or {}
    sha = receipt.get('source_sha256') or receipt.get('cia_sha256')
    entry = registry.get(sha) if sha else None
    # R1
    if facts['second_core'] != 'on':
        failures.append(f"R1: second_core={facts['second_core'] or 'missing'}")
    if not facts['worker_on'] or not facts['worker_core2'] or facts['worker_learned_off']:
        failures.append('R1: the log does not show the GX worker running on core 2')
    if facts['worker_strikes'] is None:
        failures.append('R1: learned worker strikes unknown')
    elif facts['worker_strikes']:
        failures.append(f"R1: {facts['worker_strikes']} learned worker strikes")
    if entry is None:
        failures.append(f"R2-R4: CIA {sha[:12] if sha else '(no receipt sha)'} is not in the build registry")
    else:
        # R2
        if facts['real_speed'] != entry.get('real_speed'):
            failures.append(f"R2: real speed {facts['real_speed'] or 'unknown'}, the CIA was built for {entry.get('real_speed')}")
        # R3
        if facts['build_code'] != entry.get('build_code'):
            failures.append(f"R3: build code {facts['build_code'] or 'missing'}, the CIA's is {entry.get('build_code')}")
        # R4
        if not entry.get('diagnostic'):
            switches = diagnostic_switches(entry)
            if switches:
                failures.append('R4: diagnostic switches baked: ' + ', '.join(switches))
            if facts['core_probe'] not in (None, '0'):
                failures.append(f"R4: core_probe={facts['core_probe']}")
        baked = sorted(n.lower() for n in entry.get('sd_files', []))
        if (facts['baked'] or []) != baked:
            failures.append(f"R4: the game read baked files {facts['baked'] or 'none'}, the CIA was built with {baked or 'none'}")
    # R5
    for case in fc.run_cases(run):
        row = run.case_summary(case) or {}
        status = row.get('status', '')
        pictures = sum(1 for r in run.frames if r.get('scenario', '') == case)
        if status not in ('ok', 'pass'):
            failures.append(f"R5: case {case} status {status or 'missing'}")
        if pictures < MIN_PICTURES:
            failures.append(f"R5: case {case} has {pictures} pictures (min {MIN_PICTURES})")
    return {'facts': facts, 'cia': entry.get('cia') if entry else None, 'diagnostic': entry.get('diagnostic') if entry else None,
            'failures': failures}


def headline(guard):
    """One summary line: second core, mode, build code, guard verdict (F2)."""
    f = guard['facts']
    verdict = 'guards ok' if not guard['failures'] else 'INVALID: ' + '; '.join(guard['failures'])
    return (f"second_core={f['second_core'] or '?'} strikes={f['worker_strikes'] if f['worker_strikes'] is not None else '?'} "
            f"real_speed={f['real_speed'] or '?'} build_code={f['build_code'] or '?'} cia={guard['cia'] or '?'}  {verdict}")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('runs', nargs='+', type=Path)
    parser.add_argument('--registry', type=Path)
    parser.add_argument('--json', action='store_true')
    args = parser.parse_args(argv)
    try:
        registry = load_registry(args.registry)
        runs = fc.expand_runs(args.runs, passed_only=False)
    except (OSError, ValueError, fc.RunError) as error:
        print(f'forge_guards: {error}', file=sys.stderr)
        return 2
    results = [(run, check_run(run, registry)) for run in runs]
    if args.json:
        print(json.dumps([{'run': run.id, **guard} for run, guard in results], indent=1))
    else:
        for run, guard in results:
            print(f'{run.id}  {headline(guard)}')
    return 0 if results and all(not g['failures'] for _, g in results) else 1


if __name__ == '__main__':
    sys.exit(main())
