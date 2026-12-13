#!/usr/bin/env python3
"""Host test of gate_ab.py (the offline emulator pixel A/B) on synthetic run folders.

Identical runs give 0 differing pixels; planted pixel changes are counted exactly (top screen, and the bottom
one of a two-screen screenshot with --bottom); negative controls: a real-speed run, a moved pose (position,
yaw, capture tick), a stage change before the capture and a picture in one run only are each refused, and the
same pairs are compared when the rule is turned off (so the refusal comes from the rule, not the fixture).
PNG reading is checked against every PNG filter type.

    python3 -I Tools/3ds/test_gate_ab.py

Prints one summary line; exit 1 on any failure.
"""
import contextlib
import csv
import io
import random
import struct
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_views_diff as fvd  # noqa: E402
import gate_ab  # noqa: E402
from forge_fixture import read_png_size, write_bmp  # noqa: E402

CASE, STAGE, ROOM = 96, 'F_SP108', 4
WIDTH, HEIGHT = 40, 24
ONE_TICK = 'Native game speed: one logic tick per picture (SD switch real-speed-off.txt)'
REAL_SPEED = 'Native game speed: 30 logic ticks per second of real time, up to 4 per picture'
# route.csv steps of the still program: base, view 0 turn and hold, view 1 turn and hold, worst turn and hold, done.
STEPS = [0] * 10 + [1] * 5 + [2] * 10 + [1] * 5 + [2] * 10 + [4] * 5 + [5] * 10 + [7] * 5
FIRST_FRAME = 1000           # picture of route tick 1 (one tick a picture)
CAPTURE_TICK = {0: 25, 1: 40, 4: 55}
VIEWS = (0, 1, 4)

failures = []
checks = 0


def check(condition, message):
    global checks
    checks += 1
    if not condition:
        failures.append(message)
    return condition


def base_pixel(x, y):
    return ((x * 6) % 256, (y * 10) % 256, 90)


def picture(changes=None):
    changes = changes or {}
    return lambda x, y: changes.get((x, y), base_pixel(x, y))


def write_csv(path, header, rows):
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('w', newline='') as target:
        writer = csv.writer(target)
        writer.writerow(header)
        writer.writerows(rows)


def make_run(folder, layout='emulator', speed='one', ticks=None, frame_ticks=True, view_shift=None, route_yaw=None,
             extra_tick=False, scene_request=None, report_change='none', room_change=None, case_stage=STAGE,
             changes=None, pose=True, views=VIEWS, shot=None):
    """A run folder of one room case (96, F_SP108 room 4) with views 0, 1 and 4 (worst).

    ``speed``: 'one', 'real' or None (no game speed line); ``ticks``: callable(frame) -> logic ticks;
    ``view_shift``: {view: dx} added to view-results.csv x; ``route_yaw``: {view: degrees} added to the camera yaw
    of the hold's last route tick; ``extra_tick``: one more base tick (every capture one tick later);
    ``scene_request``: the step of a game scene change request in the log; ``room_change``: frame from which the
    pictures show room 5; ``changes``: {view: {(x, y): rgb}}; ``shot``: (name, width, height, pixel) screenshot."""
    folder = Path(folder)
    folder.mkdir(parents=True)
    changes = changes or {}
    view_shift = view_shift or {}
    route_yaw = route_yaw or {}
    log = ['Native entry: main']
    if speed == 'one':
        log.append(ONE_TICK)
    elif speed == 'real':
        log.append(REAL_SPEED)
    if scene_request:
        log.append(f'Native test zone {CASE}: the game requested a scene change ({scene_request})')
    (folder / 'log.txt').write_text('\n'.join(log) + '\n')
    steps = ([0] if extra_tick else []) + STEPS
    capture = {view: tick + (1 if extra_tick else 0) for view, tick in CAPTURE_TICK.items()}
    route_rows = []
    for index, step in enumerate(steps):
        tick = index + 1
        yaw = 10.0
        for view, at in capture.items():
            if tick == at:
                yaw += route_yaw.get(view, 0.0)
        route_rows.append([tick, 'still', index, step, 100.0, 5.0, 200.0, 45.0, yaw, 0, 0, 0, 3])
    frame_rows = []
    for index in range(len(steps)):
        frame = FIRST_FRAME + index
        room = 5 if room_change is not None and frame >= room_change else ROOM
        frame_rows.append([frame, case_stage, room, CASE, 6, 0] + ([ticks(frame) if ticks else 1] if frame_ticks else []))
    frame_header = ['frame', 'stage', 'room', 'zone', 'phase', 'flags'] + (['ticks'] if frame_ticks else [])
    result_rows = [[CASE, case_stage, ROOM, 'human', view, 0.0, 0.0, 0.0, 1, 100.0 + view_shift.get(view, 0.0), 5.0, 200.0,
                    10, 33.4, FIRST_FRAME + capture[view] - 10, FIRST_FRAME + capture[view] - 1, 10.0] for view in views]
    result_header = ('case,stage,room,form,view,target_yaw,reached_yaw,error_deg,reached,x,y,z,pictures,mean_ms,'
                     'first_frame,last_frame,spawn_camera_yaw').split(',')
    route_header = 'tick,phase,phase_tick,step,x,y,z,link_yaw,camera_yaw,locked,menu,event,proc'.split(',')
    report = f'zone={CASE}\nstage={case_stage}\nroom={ROOM}\nstatus=ok\nscene_change_in_zone={report_change}\n[all]\nframes=1\n'
    if layout == 'emulator':
        tour = folder / 'tour' / '001'
        case_dir = tour / f'{CASE:03d}-{case_stage}-r{ROOM:02d}-h'
        case_dir.mkdir(parents=True)
        if pose:
            write_csv(tour / 'view-results.csv', result_header, result_rows)
            write_csv(case_dir / 'route.csv', route_header, route_rows)
        write_csv(case_dir / 'frames.csv', frame_header, frame_rows)
        (case_dir / 'report.txt').write_text(report)
        for view in views:
            write_bmp(case_dir / f'view-{view}.bmp', WIDTH, HEIGHT, picture(changes.get(view)))
        pictures_dir = case_dir
    else:   # forge.test export folder
        if pose:
            write_csv(folder / 'view-results.csv', result_header, result_rows)
            write_csv(folder / f'case-{CASE:03d}-route.csv', route_header, route_rows)
        play = [[r[0], r[1], r[2], CASE, 'still', 0] + r[6:] for r in frame_rows]
        write_csv(folder / 'play-frames.csv', ['frame', 'stage', 'room', 'scenario', 'phase', 'scene_flags']
                  + (['ticks'] if frame_ticks else []), play)
        (folder / f'case-{CASE:03d}-report.txt').write_text(report)
        (folder / 'info.txt').write_text('build=export-build\n')
        for view in views:
            write_bmp(folder / f'case-{CASE:03d}-view-{view}.bmp', WIDTH, HEIGHT, picture(changes.get(view)))
        pictures_dir = folder
    if shot:
        name, width, height, pixel = shot
        rows = [bytes(v for x in range(width) for v in pixel(x, y)) for y in range(height)]
        fvd.write_png(pictures_dir / name, width, height, rows)
    return folder


def results_of(a, b, out=None, **options):
    return gate_ab.gate(gate_ab.GateRun(a, 'A'), gate_ab.GateRun(b, 'B'), out, **options)


def by_view(results):
    return {(r['view'], r['source'], r['screen']): r for r in results}


def cli(*args):
    with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
        return gate_ab.main([str(a) for a in args])


# ---------------------------------------------------------------- PNG reading
def png_with_filters(width, height, rows, channels, colour):
    """A PNG whose rows use filter types 0-4 in turn (the writer of the tools only uses 0)."""
    raw, previous = bytearray(), bytes(width * channels)
    for y, line in enumerate(rows):
        kind = y % 5
        out = bytearray(len(line))
        for i, value in enumerate(line):
            left = line[i - channels] if i >= channels else 0
            up, corner = previous[i], previous[i - channels] if i >= channels else 0
            if kind == 0:
                predictor = 0
            elif kind == 1:
                predictor = left
            elif kind == 2:
                predictor = up
            elif kind == 3:
                predictor = (left + up) // 2
            else:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                predictor = left if pa <= pb and pa <= pc else up if pb <= pc else corner
            out[i] = (value - predictor) & 255
        raw += bytes([kind]) + out
        previous = line

    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, colour, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(bytes(raw))) + chunk(b'IEND', b''))


def test_png_reader(d):
    generator = random.Random(7)
    for colour, channels in ((2, 3), (6, 4)):
        width, height = 13, 11
        rows = [bytes(generator.randrange(256) for _ in range(width * channels)) for _ in range(height)]
        path = d / f'filters-{colour}.png'
        path.write_bytes(png_with_filters(width, height, rows, channels, colour))
        w, h, got = gate_ab.read_png(path)
        expected = [row if channels == 3 else bytes(v for i, v in enumerate(row) if i % 4 != 3) for row in rows]
        check((w, h) == (width, height) and got == expected, f'PNG colour type {colour}: filters 0-4 not decoded exactly')


# ---------------------------------------------------------------- the rules
def test_identical_and_planted(d):
    for layout in ('emulator', 'export'):
        a = make_run(d / f'{layout}-a', layout)
        same = make_run(d / f'{layout}-same', layout)
        out = d / f'{layout}-out'
        results = results_of(a, same, out)
        check(len(results) == 3 and all(r['status'] == 'compared' and r['differing_pixels'] == 0 for r in results),
              f'{layout}: identical runs do not give 0 px in 3 views: {results}')
        png = out / f'case-{CASE:03d}-view-1-game-top.png'
        check(png.is_file() and read_png_size(png) == (WIDTH * 3 + 8, HEIGHT + 22), f'{layout}: side-by-side PNG size')
        check(cli(a, same, '--out', out) == 0, f'{layout}: identical runs do not exit 0')
        rows = list(csv.DictReader((out / 'gate-ab.csv').open()))
        check(len(rows) == 3 and {r['status'] for r in rows} == {'compared'}, f'{layout}: gate-ab.csv rows')
        # 7 pixels: 4 far from the base picture, 3 by one step in one channel (base: 6x, 10y, 90)
        planted = {(0, 0): (0, 0, 0), (39, 23): (255, 255, 255), (21, 1): (200, 10, 90), (33, 12): (0, 120, 90),
                   (5, 7): (31, 70, 90), (6, 7): (36, 71, 90), (20, 1): (120, 10, 91)}
        b = make_run(d / f'{layout}-b', layout, changes={1: planted})
        found = by_view(results_of(a, b, out))
        view1 = found[(1, 'game', 'top')]
        check(view1['differing_pixels'] == 7 and view1['bounding_box'] == '0 0 39 23',
              f'{layout}: planted 7 pixels counted as {view1.get("differing_pixels")} box {view1.get("bounding_box")}')
        check(found[(0, 'game', 'top')]['differing_pixels'] == 0 and found[(4, 'game', 'top')]['differing_pixels'] == 0,
              f'{layout}: unchanged views counted pixels')
        over = by_view(results_of(a, b, threshold=1))[(1, 'game', 'top')]['differing_pixels']
        check(over == 4, f'{layout}: threshold 1 must leave out the 3 one-step pixels (got {over})')
        check(cli(a, b, '--out', out) == 0 and cli(a, b, '--out', out, '--fail-over', 6) == 1
              and cli(a, b, '--out', out, '--fail-over', 7) == 0, f'{layout}: --fail-over exit codes')


def test_real_speed_refused(d):
    a = make_run(d / 'speed-a')
    kinds = {
        'log real speed': dict(speed='real'),
        'two-tick pictures, no log line': dict(speed=None, ticks=lambda f: 2 if f % 3 == 0 else 1),
        'log real-speed-off but a two-tick picture': dict(speed='one', ticks=lambda f: 2 if f == FIRST_FRAME + 30 else 1),
        'no evidence': dict(speed=None, frame_ticks=False),
    }
    for name, options in kinds.items():
        b = make_run(d / f'speed-{len(name)}-{name.split()[0]}', **options)
        results = results_of(a, b)
        check(all(r['status'] == 'refused' and 'real-speed-off.txt' in r['reason'] for r in results),
              f'speed ({name}): not every pair refused: {results}')
        check(cli(a, b, '--out', d / 'speed-out') == 3, f'speed ({name}): exit is not 3')
        control = results_of(a, b, speed_check=False)
        check(all(r['status'] == 'compared' for r in control), f'speed ({name}): negative control did not compare')
    accepted = make_run(d / 'speed-no-log', speed=None)
    check(all(r['status'] == 'compared' for r in results_of(a, accepted)),
          'a run with every picture at one tick (frames.csv) and no log line must be accepted')


def test_pose_refused(d):
    a = make_run(d / 'pose-a')
    cases = {
        'moved 5 units': (dict(view_shift={0: 5.0}), {0}, 'position differs by 5.00'),
        'camera turned 2 degrees': (dict(route_yaw={1: 2.0}), {1}, 'camera yaw differs by 2.00'),
        'one tick later': (dict(extra_tick=True), {0, 1, 4}, 'captured at route tick'),
        'no pose': (dict(pose=False), {0, 1, 4}, 'no recorded pose'),
    }
    for name, (options, refused, text) in cases.items():
        b = make_run(d / f'pose-{name.split()[0]}', **options)
        found = by_view(results_of(a, b))
        got = {view for (view, _, _), r in found.items() if r['status'] == 'refused'}
        check(got == refused and all(text in found[(v, 'game', 'top')]['reason'] for v in refused),
              f'pose ({name}): refused views {got}, expected {refused} with "{text}"')
        control = results_of(a, b, pose_check=False)
        check(all(r['status'] == 'compared' for r in control), f'pose ({name}): negative control did not compare')
    near = make_run(d / 'pose-near', view_shift={0: 0.5}, route_yaw={1: 0.4})
    check(all(r['status'] == 'compared' for r in results_of(a, near)), 'pose within the tolerance must be compared')


def test_stage_change_refused(d):
    a = make_run(d / 'stage-a')
    cases = {
        'request in the walk phase': (dict(scene_request='walk'), {0, 1, 4}, 'requested a scene change in the walk step'),
        'request while view 1 is held': (dict(scene_request='view1'), {1, 4}, 'requested a scene change in the view1'),
        'request of an unknown step': (dict(scene_request='somewhere'), {0, 1, 4}, 'requested a scene change'),
        'report without a log line': (dict(report_change='F_SP108 r4 -> F_SP108 r5'), {0, 1, 4}, 'scene_change_in_zone'),
        'room changes at frame 1030': (dict(room_change=FIRST_FRAME + 30), {1, 4}, 'stage or room changed before the capture'),
        'captured in another stage': (dict(case_stage='F_SP109'), {0, 1, 4}, 'captured in F_SP108 r4 (A) against F_SP109'),
    }
    for name, (options, refused, text) in cases.items():
        b = make_run(d / f'stage-{"-".join(name.split()[:3])}', **options)
        found = by_view(results_of(a, b))
        got = {view for (view, _, _), r in found.items() if r['status'] == 'refused'}
        check(got == refused and all(text in found[(v, 'game', 'top')]['reason'] for v in refused),
              f'stage ({name}): refused views {got}, expected {refused} with "{text}": '
              + '; '.join(r.get('reason', '') for r in found.values()))
        check(cli(a, b, '--out', d / 'stage-out') == 3, f'stage ({name}): exit is not 3')
        control = results_of(a, b, stage_check=False)
        check(all(r['status'] == 'compared' for r in control), f'stage ({name}): negative control did not compare')
    after = make_run(d / 'stage-after', scene_request='menu')
    check(all(r['status'] == 'compared' for r in results_of(a, after)),
          'a scene change requested after every capture (menu phase) must not refuse the views')


def test_screenshots_and_unpaired(d):
    def shot(top_changes=None, bottom_changes=None):
        def pixel(x, y):
            if y < 240:
                return (top_changes or {}).get((x, y), base_pixel(x % 40, y % 24))
            return (bottom_changes or {}).get((x - 40, y - 240), (x % 256, 40, y % 256))
        return ('case-096-view-0-both.png', 400, 480, pixel)
    a = make_run(d / 'shot-a', shot=shot())
    b = make_run(d / 'shot-b', shot=shot({(10, 10): (0, 0, 0), (399, 239): (1, 2, 3)},
                                         {(0, 0): (9, 9, 9), (319, 239): (0, 0, 0), (100, 100): (5, 5, 5)}))
    found = by_view(results_of(a, b))
    top = found.get((0, 'shot-both', 'top'))
    check(top is not None and top['differing_pixels'] == 2 and top['pixels'] == 400 * 240
          and (0, 'shot-both', 'bottom') not in found, f'screenshot top screen: {top}')
    both = by_view(results_of(a, b, d / 'shot-out', bottom=True))
    bottom = both.get((0, 'shot-both', 'bottom'))
    check(bottom is not None and bottom['differing_pixels'] == 3 and bottom['pixels'] == 320 * 240
          and bottom['bounding_box'] == '0 0 319 239', f'screenshot bottom screen with --bottom: {bottom}')
    check(read_png_size(d / 'shot-out' / 'case-096-view-0-shot-both-bottom.png') == (320 * 3 + 8, 240 + 22),
          'bottom side-by-side PNG size')
    scaled = gate_ab.screens('shot', 800, 960, [bytes(800 * 3)] * 960)
    check(len(scaled['top']) == 480 and len(scaled['bottom'][0]) == 640 * 3, 'scale-2 two-screen screenshot split')
    lonely = make_run(d / 'shot-c', views=(0, 1))
    found = by_view(results_of(a, lonely))
    check(found[(4, 'game', 'top')]['status'] == 'unpaired' and found[(0, 'shot-both', 'top')]['status'] == 'unpaired',
          'a picture in one run only must be unpaired')
    check(cli(a, lonely, '--out', d / 'lonely-out') == 3, 'unpaired pictures must exit 3')
    empty = d / 'empty'
    empty.mkdir()
    check(cli(empty, empty, '--out', d / 'empty-out') == 2, 'two runs without pictures must exit 2')


def main():
    with tempfile.TemporaryDirectory() as folder:
        d = Path(folder)
        for test in (test_png_reader, test_identical_and_planted, test_real_speed_refused, test_pose_refused,
                     test_stage_change_refused, test_screenshots_and_unpaired):
            sub = d / test.__name__
            sub.mkdir()
            try:
                test(sub)
            except Exception as error:     # a crash is a failure of the test, reported like the others
                failures.append(f'{test.__name__} raised {type(error).__name__}: {error}')
    if failures:
        for failure in failures:
            print('FAIL:', failure)
        print(f'gate_ab: {checks} checks, {len(failures)} failures')
        return 1
    print(f'gate_ab: {checks} checks pass (identical runs 0 px, planted pixels exact on top and bottom screens; '
          f'real speed, moved pose, stage change and unpaired pictures refused; negative controls compare)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
