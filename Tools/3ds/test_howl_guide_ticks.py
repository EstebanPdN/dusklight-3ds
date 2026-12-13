#!/usr/bin/env python3
"""Property test of protocol item P62: the howl guide sparkles never skip a note in slow rooms.

`dMsgScrnHowl_c::drawGuide2` (d_msg_scrn_howl.cpp) starts the sparkle of note n at the first
paint whose plot time lies in note n (`getOnLineNum(mPlotTime) == field_0x279b`) on a flat
stretch of the guide (the guide's pitch at the play position equals the next one). The plot
time moves once per logic tick, but in a picture of k ticks only the first tick paints
(Alpha 1 game clock). If a paint never saw a note, `field_0x279b` would stop there and no later
note would sparkle.

This test reads from the source:
  * every howl song's note lengths (Z2WolfHowlMgr.cpp tables, those compiled on 3DS);
  * LogicPace::maxTicks, the most ticks one picture carries (logic_pace.hpp);
  * the guide start (LINE_MAX, the getGuideDataType offset) and getOnLineNum's start (30);
  * the sparkle condition's text in drawGuide2, and that the howl screen draws every picture
    (it is never in the HUD pass, P59).
and then plays every song with random paint gaps of 1..maxTicks (fixed xorshift seeds) and
with every paint phase, against a paint at every tick (the GameCube). It must hold that every
note sparkles, in order, at most maxTicks-1 ticks after the reference.

Negative control: with paint gaps up to the shortest note's length + 1 the same model must find
a skipped note (a COUNTEREXAMPLE line), which shows the test can fail.

  python3 -I Tools/3ds/test_howl_guide_ticks.py [--seeds 3000]
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / 'Source'


def songs():
    text = (SRC / 'src/Z2AudioLib/Z2WolfHowlMgr.cpp').read_text()
    kinds = {'HOWL_LINE_HIGH': 1, 'HOWL_LINE_MID': 2, 'HOWL_LINE_LOW': 3}
    found = {}
    for name, body in re.findall(r'static Z2WolfHowlLine (\w+)\[\d+\] = \{(.*?)\};', text, re.S):
        found[name] = [(kinds[k], int(n)) for k, n in re.findall(r'\{(HOWL_LINE_\w+),\s*(\d+)\}', body)]
    assert len(found) >= 10 and all(found.values()), 'Z2WolfHowlMgr.cpp song tables changed: update test_howl_guide_ticks.py'
    return found


def source_facts():
    howl = (SRC / 'src/d/d_msg_scrn_howl.cpp').read_text()
    pace = (SRC / 'platforms/3ds/runtime/logic_pace.hpp').read_text()
    facts = {}
    m = re.search(r'static constexpr unsigned maxTicks=(\d+)', pace)
    assert m, 'logic_pace.hpp: maxTicks not found'
    facts['max_ticks'] = int(m.group(1))
    assert re.search(r'const unsigned ticks=std::min\(due/2,LogicPace::maxTicks\);', pace), 'logic_pace.hpp: tick cap changed'
    m = re.search(r'#define LINE_MAX (\d+)', howl)
    assert m, 'd_msg_scrn_howl.cpp: LINE_MAX not found'
    facts['guide_start'] = int(m.group(1))
    assert 'field_0x2197 = LINE_MAX;' in howl, 'the guide offset is no longer LINE_MAX'
    m = re.search(r's8 dMsgScrnHowl_c::getOnLineNum\(int param_0\) \{.*?if \(param_0 >= (\d+) && .*?int iVar1 = (\d+);', howl, re.S)
    assert m and m.group(1) == m.group(2), 'getOnLineNum changed'
    facts['line_start'] = int(m.group(1))
    sparkle = ('if (field_0x2798 == 3 && mPlotTime > 0 && mPlotTime == local_88 + i) {\n'
               '                u8 onlineNum = getOnLineNum(mPlotTime);\n'
               '                if (onlineNum == field_0x279b && field_0x2176[field_0x279b] == 0) {')
    assert sparkle in howl, 'drawGuide2 sparkle condition changed: update test_howl_guide_ticks.py'
    assert re.search(r'if \(local_90 > 0\.0f && local_9c > 0\.0f && local_90 == local_9c\) \{', howl), 'drawGuide2 flat test changed'
    # calcMain moves the plot time once per original frame (the logic tick on 3DS).
    assert re.search(r'mSampleAcc \+= dusk::game_clock::original_frames\(\);\s*while \(mSampleAcc >= 1\.0f\) \{', howl), 'calcMain changed'
    facts['line_max_songs'] = 30
    return facts


class Rng:
    def __init__(self, seed):
        self.s = seed or 1

    def next(self):
        s = self.s
        s ^= (s << 13) & 0xffffffff; s ^= s >> 17; s ^= (s << 5) & 0xffffffff
        self.s = s
        return s


def sparkles(notes, start, line_start, paint_ticks, shift):
    """Ticks at which each note sparkles, given the ticks that paint. `shift` is 0 or 1: the
    guide's flat test compares the pitch at T-1+shift and T+shift (calcGuide fills the guide
    before or after the plot time moves, both are checked)."""
    def kind(t):
        at = start
        for k, n in notes:
            if at <= t < at + n:
                return k
            at += n
        return 0

    def online(t):
        at = line_start
        for i, (_, n) in enumerate(notes):
            if at <= t < at + n:
                return i
            at += n
        return -1
    got, nxt = [], 0
    for t in paint_ticks:
        if t <= 0:
            continue
        a, b = kind(t - 1 + shift), kind(t + shift)
        if a > 0 and a == b and online(t) == nxt:
            got.append(t)
            nxt += 1
    return got


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--seeds', type=int, default=3000)
    o = ap.parse_args()
    facts = source_facts()
    table = songs()
    k_max = facts['max_ticks']
    shortest = min(n for notes in table.values() for _, n in notes)
    result = {'test': 'howl_guide_ticks', 'item': 'P62', 'songs': len(table), 'shortest_note': shortest, **facts}

    def run(gap_max, seeds):
        bad, worst_delay, cases = [], 0, 0
        for name, notes in table.items():
            end = facts['line_start'] + sum(n for _, n in notes) + 5
            ticks = list(range(1, end))
            for shift in (0, 1):
                ref = sparkles(notes, facts['guide_start'], facts['line_start'], ticks, shift)
                if len(ref) != len(notes):
                    bad.append(f'{name}: the reference (paint every tick) sparkles {len(ref)} of {len(notes)} notes')
                    continue
                for seed in range(1, seeds + 1):
                    rng = Rng(seed * 2654435761 % 2**32)
                    t = 1 + rng.next() % gap_max  # any paint phase
                    paints = []
                    while t < end:
                        paints.append(t)
                        t += 1 + rng.next() % gap_max
                    got = sparkles(notes, facts['guide_start'], facts['line_start'], paints, shift)
                    cases += 1
                    if len(got) != len(notes):
                        bad.append(f'COUNTEREXAMPLE song={name} seed={seed} shift={shift} gaps<= {gap_max}: '
                                   f'sparkled {len(got)} of {len(notes)} notes')
                        if len(bad) > 5:
                            return bad, worst_delay, cases
                        continue
                    worst_delay = max(worst_delay, max(g - r for g, r in zip(got, ref)))
        return bad, worst_delay, cases

    bad, delay, cases = run(k_max, o.seeds)
    ok = not bad and delay <= k_max - 1
    result['rule'] = {'cases': cases, 'counterexamples': len(bad), 'worst_delay_ticks': delay, 'first': bad[:3]}
    neg, _, neg_cases = run(shortest + 1, 400)
    result['negative_control'] = {'gaps_up_to': shortest + 1, 'cases': neg_cases, 'counterexamples': len(neg), 'first': neg[:1]}
    ok &= bool(neg)
    result['passed'] = ok
    print(json.dumps(result, indent=2))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
