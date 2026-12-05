#!/usr/bin/env python3
"""Every write of the improvement switches is at a judged site (I-THR-18).

runtime/perf_features.hpp: "the switch changes only at a picture boundary, on
the game thread, with the second-core worker idle: a reader on either thread
sees one value for a whole picture". The worker and the second painter read
`features::on()`, `ordonStage`, `mirrorChamber` and `diababaStage` while they
draw, so a write anywhere else would let one picture mix two values.

The gate lists every place outside perf_features.hpp that writes the switch
state (setReference, setWithout, setStage, setManualReference, parse, and
direct stores to chosen, without, reference, manualReference, staged,
outOfStage, the stage flags and manualReferenceTaker, including a reference
bound to one of them) and compares it with the judged list
(Tools/3ds/feature_switch_sites_judged.tsv: file, line regex, why the site is
on the game thread at a picture boundary or at boot before the worker
starts). A new site fails until it is judged; a judgement that matches no
site fails too (the code moved: judge it again).

It also refuses a `static` whose initializer reads a switch (`on`, `applies`,
`chosen`, `appliedMask`, `chosenMask`): the header's rule "asks on(Id) at the
moment it decides (never once at load)".

What it does not check: that a value cached under one switch value is keyed
by what it was built from (the second half of the header's rule); that is
proven per improvement by its verify mode.

  python3 -I Tools/3ds/check_feature_switch_sites.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
JUDGED = ROOT / 'Tools/3ds/feature_switch_sites_judged.tsv'
HEADER = 'Source/platforms/3ds/runtime/perf_features.hpp'

STATE = r'(?:chosen|without|reference|manualReference|staged|outOfStage|ordonStage|diababaStage|mirrorChamber|manualReferenceTaker)'
WRITES = [
    re.compile(r'\bfeatures::(?:setReference|setWithout|setStage|setManualReference|parse)\s*\('),
    re.compile(r'\bfeatures::' + STATE + r'\b\s*(?:\[[^\]]*\])?\s*(?:=(?!=)|\|=|&=|\^=|\+\+|--)'),
    re.compile(r'(?:\+\+|--)\s*features::' + STATE + r'\b'),
    re.compile(r'&\s*\w+\s*=\s*features::' + STATE + r'\b'),
    re.compile(r'\bfeatures::' + STATE + r'\s*\.\s*(?:fill|swap)\s*\('),
]
STATIC_READ = re.compile(r'\bstatic\b[^;(]*=\s*[^;]*\bfeatures::(?:on|applies|chosen|appliedMask|chosenMask)\b')


def code_lines(path):
    """Lines with // comments and /* */ comments blanked (strings are rare enough here)."""
    text = path.read_text(errors='replace')
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    return [re.sub(r'//.*$', '', line) for line in text.splitlines()]


def sources():
    for path in sorted(SOURCE.rglob('*')):
        if path.suffix not in ('.cpp', '.hpp', '.h', '.inc', '.c') or not path.is_file():
            continue
        rel = path.relative_to(ROOT).as_posix()
        if '/tests/' in rel or rel == HEADER:
            continue
        yield rel, path


def load_judged():
    judged = []
    for number, line in enumerate(JUDGED.read_text().splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        fields = line.split('\t')
        if len(fields) != 3:
            raise SystemExit(f'{JUDGED.name}:{number}: expected file<TAB>line regex<TAB>reason')
        judged.append({'file': fields[0], 'regex': re.compile(fields[1]), 'reason': fields[2], 'hits': 0})
    return judged


def main():
    judged = load_judged()
    sites, unjudged, statics = 0, [], []
    for rel, path in sources():
        for number, line in enumerate(code_lines(path), 1):
            if STATIC_READ.search(line):
                statics.append(f'{rel}:{number}: {line.strip()}')
            if not any(p.search(line) for p in WRITES):
                continue
            sites += 1
            matches = [j for j in judged if j['file'] == rel and j['regex'].search(line)]
            if not matches:
                unjudged.append(f'{rel}:{number}: {line.strip()}')
            for j in matches:
                j['hits'] += 1
    failures = []
    for site in unjudged:
        failures.append(f'COUNTEREXAMPLE unjudged switch write {site}')
    for site in statics:
        failures.append(f'COUNTEREXAMPLE a static caches a switch value {site}')
    for j in judged:
        if not j['hits']:
            failures.append(f'STALE judgement matches no site: {j["file"]} {j["regex"].pattern}')
    for line in failures:
        print(line)
    print(f'feature switch sites: {"FAIL" if failures else "pass"}: {sites} write sites, {len(judged)} judgements, '
          f'{len(unjudged)} unjudged, {len(statics)} static caches of a switch')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
