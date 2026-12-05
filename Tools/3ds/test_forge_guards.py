#!/usr/bin/env python3
"""Beta 03 F3: forge_guards.py accepts a clean run and refuses each contamination (R1-R5) and B1 detects drift."""
import json, shutil, sys, tempfile
from pathlib import Path

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here))
import forge_common as fc
import forge_guards as fg
import check_kept_switches as kept

SHA = 'a' * 64
CODE = '0123456789abcdef'
GOOD_LOG = ('Native game speed: 30 logic ticks per second of real time, up to 4 per picture\n'
            'Native build: code 0123456789abcdef, release Public Beta 02\n'
            'Native GX worker: worker on core 2, 1062 KiB of records\n'
            'Native GX worker: running on core 2, FPSCR 03000000\n')
GOOD_TOUR = 'second_core=on\nworker_strikes=0\nreal_speed=on\nbuild_code=0123456789abcdef\ncore_probe=0\n'
ENTRY = {'cia': 'v3-base-f7ef186.cia', 'sha256': SHA, 'build_code': CODE, 'sd_files': [], 'sd_contents': {},
         'words': '', 'real_speed': 'on', 'diagnostic': ''}


def make_run(root, name, tour=GOOD_TOUR, log=GOOD_LOG, status='ok', pictures=200, sha=SHA):
    d = root / name
    d.mkdir()
    (d / 'tour.txt').write_text(tour)
    (d / 'log.txt').write_text(log)
    (d / 'receipt.json').write_text(json.dumps({'cia_sha256': 'f' * 64, 'source_sha256': sha, 'state': 'passed'}))
    (d / 'play-frames.csv').write_text('frame,scenario\n' + ''.join(f'{i},90\n' for i in range(pictures)))
    (d / 'summary.csv').write_text(f'zone,stage,room,status\n90,F_SP103,0,{status}\n')
    return fc.Run(d)


def failures(run, registry):
    return fg.check_run(run, registry)['failures']


def main():
    root = Path(tempfile.mkdtemp())
    try:
        reg = {SHA: ENTRY}
        assert failures(make_run(root, 'good'), reg) == [], failures(make_run(root, 'good2'), reg)
        cases = {
            'R1 worker off': dict(tour=GOOD_TOUR.replace('second_core=on', 'second_core=off: 2 failed starts')),
            'R1 strikes': dict(tour=GOOD_TOUR.replace('worker_strikes=0', 'worker_strikes=1')),
            'R1 no core 2': dict(log=GOOD_LOG.replace('running on core 2', 'stopped')),
            'R2 mode': dict(tour=GOOD_TOUR.replace('real_speed=on', 'real_speed=off')),
            'R3 code': dict(tour=GOOD_TOUR.replace(CODE, 'ffffffffffffffff')),
            'R2 unknown CIA (R2-R4)': dict(sha='b' * 64),
            'R4 probe': dict(tour=GOOD_TOUR.replace('core_probe=0', 'core_probe=1')),
            'R5 status': dict(status='moved'),
            'R5 short': dict(pictures=120),
        }
        for i, (label, kwargs) in enumerate(cases.items()):
            got = failures(make_run(root, f'bad{i}', **kwargs), reg)
            assert got and got[0][:2] == label[:2] or any(f.startswith(label[:2]) for f in got), (label, got)
        # R4 from the registry: a verify switch baked into a non-diagnostic CIA, and baked files the game did not read
        verify = dict(ENTRY, sd_files=['gx-worker.txt'], sd_contents={'gx-worker.txt': 'wv\n'})
        got = failures(make_run(root, 'verify', log=GOOD_LOG + 'forge.test baked SD files: gx-worker.txt\n'), {SHA: verify})
        assert any('R4: diagnostic' in f for f in got), got
        got = failures(make_run(root, 'unbaked'), {SHA: dict(ENTRY, sd_files=['real-speed-off.txt'], real_speed='off')})
        assert any('R4: the game read baked files' in f for f in got), got
        assert fg.check_run(make_run(root, 'diag', log=GOOD_LOG + 'forge.test baked SD files: gx-worker.txt\n'),
                            {SHA: dict(verify, diagnostic='hud verify')})['failures'] == []
        # B1: the real tree agrees; a drifted copy of the defaults does not
        assert kept.check(here.parents[1]) == [], kept.check(here.parents[1])
        tree = root / 'tree'
        for rel in ('Tools/3ds/kept_switches.json', 'Source/platforms/3ds/runtime/perf_features.hpp',
                    'Source/include/d/d_native_logic.h', 'Source/platforms/3ds/runtime/logic_pace.hpp',
                    'Source/platforms/3ds/runtime/memory_budget.hpp'):
            (tree / rel).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(here.parents[1] / rel, tree / rel)
        p = tree / 'Source/include/d/d_native_logic.h'
        p.write_text(p.read_text().replace('unsigned char jointMask = On;', 'unsigned char jointMask = Off;'))
        assert any('jointMask' in f for f in kept.check(tree)), kept.check(tree)
        proto = root / 'protocol.md'
        proto.write_text('## Kept (default on)\nglowend, jointmask, tobylist, tick wait, 2 MiB arena, fade, selskin. Add items as they pass.\n')
        assert any("'selskin'" in f for f in kept.check(here.parents[1], proto))
        print(f'forge guards: clean run accepted, {len(cases) + 2} contaminations refused; B1 drift found')
    finally:
        shutil.rmtree(root)


if __name__ == '__main__':
    main()
