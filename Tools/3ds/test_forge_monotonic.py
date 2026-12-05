#!/usr/bin/env python3
"""Property tests: the pass rule is monotonic in picture time (protocol.md, item P03).

1. A situation whose every picture is as fast or faster never turns a pass into a fail, for the
   version-1 rule (``forge_report.passes_v1``) and every version-2 budget (``judge_situation``).
2. The rooms-unlocked table never decreases with a larger cut: a situation that passes when the
   game thread is N ms cheaper passes when it is M >= N ms cheaper (``cheaper_situation``).

Situations are generated from fixed seeds: picture times mix the 1-4 refresh cadences of the
console with random jitter, slow runs and spikes; logic ticks are kept as measured, the way the
unlock table keeps them.  A counterexample prints its seed and the first picture that differs.

    python3 -I Tools/3ds/test_forge_monotonic.py [SEEDS]
"""
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402
import forge_evaluate as fe  # noqa: E402
import forge_report as fr  # noqa: E402

BUDGET = fc.load_budgets()
REFRESH = 1000.0 / fc.REFRESH_HZ


def picture_ms(rnd, slow_run):
    if slow_run:
        return rnd.choice([3, 4, 4, 5, 6]) * REFRESH + rnd.uniform(-2, 2)
    kind = rnd.random()
    if kind < 0.02:
        return rnd.uniform(70, 400)                       # a spike
    return rnd.choice([2, 2, 2, 3, 3, 4]) * REFRESH + rnd.uniform(-3, 3)


def situation(rnd):
    n = rnd.randint(30, 260)
    pictures, frame = [], 0
    slow_left = 0
    for _ in range(n):
        if slow_left == 0 and rnd.random() < 0.03:
            slow_left = rnd.randint(5, 80)
        ms = max(REFRESH * 0.9, picture_ms(rnd, slow_left > 0))
        slow_left = max(0, slow_left - 1)
        if rnd.random() < 0.01:
            frame += rnd.randint(2, 9)                    # a break: a new block
        frame += 1
        row = {'frame': str(frame), 'ticks': str(rnd.choice([1, 1, 1, 2, 2, 3])),
               'gpu_ms': f'{rnd.uniform(5, min(ms, 45)):.2f}'}
        pictures.append((row, fc.ms_to_ticks(ms)))
    return fc.Situation(1, 'walk paused=0 event=0', 'phase', pictures, fc.split_blocks(pictures), phase='walk')


def faster(rnd, s):
    """The same situation with every picture as fast or faster (never under one tick of the clock)."""
    mode = rnd.random()
    pictures, mapping = [], {}
    for row, ticks in s.pictures:
        if mode < 0.3:
            new = ticks - int(ticks * rnd.uniform(0, 0.3)) if rnd.random() < 0.2 else ticks   # a few pictures
        elif mode < 0.6:
            new = ticks - fc.ms_to_ticks(rnd.uniform(0, 4))                                   # small jitter
        else:
            new = int(ticks * rnd.uniform(0.6, 1.0))                                          # all of them
        entry = (row, max(1, min(ticks, new)))
        mapping[id(row)] = entry
        pictures.append(entry)
    blocks = [[mapping[id(row)] for row, _ in block] for block in s.blocks]
    return fc.Situation(s.case, s.name, s.kind, pictures, blocks, s.paused, s.event, s.phase, s.view)


def verdicts(s):
    metrics = fc.situation_metrics(s)
    failing = {f['budget'] for f in fe.judge_situation(metrics, BUDGET)}
    return fr.passes_v1(metrics, BUDGET), failing, metrics


def first_change(a, b):
    for index, ((_, x), (_, y)) in enumerate(zip(a.pictures, b.pictures)):
        if x != y:
            return f'picture {index}: {fc.ticks_to_ms(x):.1f} -> {fc.ticks_to_ms(y):.1f} ms'
    return 'no picture changed'


def check(seed, problems):
    rnd = random.Random(seed)
    base = situation(rnd)
    v1, failing, metrics = verdicts(base)
    quick = faster(rnd, base)
    v1q, failing_q, metrics_q = verdicts(quick)
    if v1 and not v1q:
        problems.append(f'seed {seed}: faster pictures fail the version-1 rule '
                        f'(sustained {metrics["sustained_fps"]} -> {metrics_q["sustained_fps"]}; {first_change(base, quick)})')
    for name in sorted(failing_q - failing):
        problems.append(f'seed {seed}: faster pictures newly fail {name} ({first_change(base, quick)})')
    # the unlock table: passing at a cut keeps passing at every larger cut
    previous = None
    for cut in (0,) + fr.UNLOCK_STEPS + (20, 30):
        v1c, failing_c, _ = verdicts(fr.cheaper_situation(base, cut))
        if previous is not None:
            p_v1, p_failing, p_cut = previous
            if p_v1 and not v1c:
                problems.append(f'seed {seed}: version-1 pass at {p_cut} ms but fail at {cut} ms')
            for name in sorted(failing_c - p_failing):
                problems.append(f'seed {seed}: {name} passes at {p_cut} ms but fails at {cut} ms')
        previous = (v1c, failing_c, cut)


def main():
    seeds = int(sys.argv[1]) if len(sys.argv) > 1 else 1500
    problems = []
    for seed in range(1, seeds + 1):
        check(seed, problems)
    for p in problems[:15]:
        print('COUNTEREXAMPLE', p)
    print(f'evaluator monotonic: {seeds} random situations, {len(problems)} counterexamples')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
