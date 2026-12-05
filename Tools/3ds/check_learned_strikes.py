#!/usr/bin/env python3
"""Source gate: a forge.test run measures the build as built (protocol item P67, invariant I-TEST-21).

The GX worker (gx-worker-learned.txt) and the second painter (gx-front-learned.txt)
learn on the SD card: two fatal starts with them on turn them off on the next start.
The strikes are keyed by the release name, which every protocol CIA shares, so on
2026-12-04 the strikes of one gate build turned the worker off in 10 of 13 default
runs of later builds and halved their paint speed. Rules:

  1. game_startup.cpp defines dusk::native::forgeTestRun() from the weak ft_abort
     symbol (linked by the forge.test port only) and the folder
     sdmc:/3ds/forge.test/out, cached once.
  2. chooseGxWorker's learned-off value is `strikes>=workerStrikesOff&&!forgeTestRun()`
     and a forge run with enough strikes writes the "not applied" log line.
  3. gx_front_ctru.cpp's choose() turns the painter off on strikes only with
     `&&!forgeTestRun()` in the same condition.
  4. Outside forge.test runs the strike rule is unchanged: the off branch still
     reads learnedOff (worker) and strikes>=strikesOff (painter).

  python3 -I Tools/3ds/check_learned_strikes.py [--self-test]

--self-test removes each forge condition (and the definition's checks) in memory and
requires the gate to fail every time (the negative control). Prints JSON; exits 1 on failure.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNTIME = ROOT / 'Source/platforms/3ds/runtime'
STARTUP = RUNTIME / 'game_startup.cpp'
FRONT = RUNTIME / 'gx_front_ctru.cpp'


def body(text, header):
    """The braces-balanced body that follows the first match of header."""
    m = re.search(header, text)
    if not m:
        return None
    i = text.index('{', m.end() - 1)
    depth = 0
    for j in range(i, len(text)):
        depth += {'{': 1, '}': -1}.get(text[j], 0)
        if depth == 0:
            return text[i:j + 1]
    return None


def check(startup, front):
    checks = []

    def ok(name, cond):
        checks.append({'check': name, 'ok': bool(cond)})

    flat = re.sub(r'\s+', '', startup)
    ok('ft_abort is declared weak', re.search(r'extern"C"voidft_abort\(constchar\*\w*\)__attribute__\(\(weak\)\);', flat))
    ft = body(startup, r'\bbool\s+forgeTestRun\s*\(\s*\)\s*\{')
    ok('forgeTestRun is defined', ft)
    ftf = re.sub(r'\s+', '', ft or '')
    ok('forgeTestRun needs ft_abort and the output folder',
       'ft_abort&&stat("sdmc:/3ds/forge.test/out"' in ftf)
    ok('forgeTestRun is cached once', re.search(r'staticint\w+=-1;', ftf))
    worker = body(startup, r'chooseGxWorker\s*\([^)]*\)\s*\{')
    ok('chooseGxWorker is found', worker)
    wf = re.sub(r'\s+', '', worker or '')
    ok('worker strikes apply outside forge runs only',
       'constboollearnedOff=strikes>=workerStrikesOff&&!forgeTestRun();' in wf)
    ok('forge run logs the strikes it ignores',
       re.search(r'if\(strikes>=workerStrikesOff&&forgeTestRun\(\)\)OSReport\("NativeGXworker:learnedoff', wf))
    ok('worker off branch still reads learnedOff', re.search(r'elseif\(learnedOff&&!forced\)', wf))
    ff = re.sub(r'\s+', '', front)
    ok('front declares forgeTestRun in dusk::native', re.search(r'namespacedusk::native\{(//[^\n]*)?boolforgeTestRun\(\);', re.sub(r'[ \t]+', '', front).replace('\n', '')))
    ok('painter strikes apply outside forge runs only',
       'if(strikes>=strikesOff&&!forced&&!forgeTestRun()){choice.mode=FrontMode::off;' in ff)
    ok('painter has no other strike-off branch', ff.count('strikes>=strikesOff') == 1)
    return checks


def main():
    startup, front = STARTUP.read_text(), FRONT.read_text()
    checks = check(startup, front)
    result = {'gate': 'check_learned_strikes', 'checks': len(checks),
              'broken': [c['check'] for c in checks if not c['ok']]}
    if '--self-test' in sys.argv:
        plants = [
            ('worker without the forge condition', 'startup', 'strikes>=workerStrikesOff&&!forgeTestRun();', 'strikes>=workerStrikesOff;'),
            ('no log line', 'startup', 'learned off on this SD', 'learned strikes'),
            ('definition without ft_abort', 'startup', 'ft_abort&&stat(', 'stat('),
            ('definition without the folder', 'startup', '"sdmc:/3ds/forge.test/out"', '"sdmc:/3ds"'),
            ('painter without the forge condition', 'front', '&&!forced&&!forgeTestRun()', '&&!forced'),
            ('worker strikes ignored everywhere', 'startup', '}else if(learnedOff&&!forced){', '}else if(false&&!forced){'),
        ]
        caught = 0
        for name, which, old, new in plants:
            s, f = startup, front
            if which == 'startup':
                assert old in s, name
                s = s.replace(old, new, 1)
            else:
                assert old in f, name
                f = f.replace(old, new, 1)
            if any(not c['ok'] for c in check(s, f)):
                caught += 1
            else:
                result['broken'].append('self-test: planted "%s" not caught' % name)
        result['self_test'] = '%d/%d planted changes caught' % (caught, len(plants))
    print(json.dumps(result, indent=1))
    return 1 if result['broken'] else 0


if __name__ == '__main__':
    sys.exit(main())
