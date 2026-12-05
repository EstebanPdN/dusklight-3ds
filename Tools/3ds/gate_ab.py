#!/usr/bin/env python3
"""Offline half of the emulator pixel A/B: pair the view pictures of two automatic-test runs and count pixels.

    python3 -I Tools/3ds/gate_ab.py RUN_A RUN_B --out DIR [--label-a NAME] [--label-b NAME]
            [--threshold 0] [--position-tolerance 1.0] [--yaw-tolerance 0.5] [--tick-tolerance 0]
            [--bottom] [--fail-over PIXELS] [--json]

RUN_A and RUN_B are run folders as the automatic test writes them, in either layout (or both):
  * emulator / SD copy: ``log.txt``, ``frames.csv``, ``tour/NNN/view-results.csv`` and one folder per room
    case ``tour/NNN/CCC-STAGE-rRR-h|w/`` with ``route.csv`` (``route_log=1``), ``frames.csv``, ``report.txt``,
    ``log.txt`` and ``view-N.bmp`` (``view_shots=1``);
  * forge.test / ``export=`` folder: ``log.txt``, ``play-frames.csv``, ``view-results.csv``,
    ``case-CCC-view-N.bmp``, ``case-CCC-route.csv``, ``case-CCC-report.txt``.
Emulator screenshots may be added to either run as ``case-CCC-view-N-SUFFIX.png`` (or ``.bmp``; any suffix,
e.g. ``-shot``, ``-top``, ``-both``; a ``.png`` needs no suffix). A screenshot is split by its size: 400x240
(times a scale 1-4) is the top screen, 400x480 both screens stacked (the bottom one centred, 320 wide),
320x240 the bottom screen. Pictures are paired by (case, view, name suffix); view 4 is the "worst" view.

The tool *refuses* (exit 3) whatever is not a valid pixel A/B (docs/INVARIANTS.md I-TEST-12):
  1. Logic speed. Both runs must have run one logic tick per picture (``real-speed-off.txt`` on the SD).
     Read as ``forge_views_diff.run_speed`` reads it (``log.txt`` ``Native game speed:`` line, ``ticks``
     column of ``play-frames.csv``), and also from the ``ticks`` column of every ``frames.csv`` of the run:
     a log real-speed line, or any picture of other than one tick, refuses every pair; a run with no
     evidence at all is refused too. There is no override.
  2. Pose. The recorded pose at the capture must agree: Link's position (``view-results.csv`` x, y, z and the
     last tick of the view's hold in ``route.csv``) within ``--position-tolerance`` game units (default 1.0),
     the camera yaw (``view-results.csv`` spawn_camera_yaw + reached_yaw, ``route.csv`` camera_yaw) and Link's
     yaw (``route.csv``) within ``--yaw-tolerance`` degrees (default 0.5), and the capture's route tick within
     ``--tick-tolerance`` ticks (default 0: the same moment of game time). A pair with no recorded pose in
     A or B is refused (``--no-pose-check`` skips this rule).
  3. Stage change. A pixel A/B is valid only before the next stage change (the async load finishes at a
     time that depends on the build's cost, so pictures after it are not frame-locked; P26 I-TEST-12,
     emulator script traps). A view is refused when, in either run:
       * the log (the case's ``log.txt`` or the run's) says ``Native test zone CCC: the game requested a
         scene change (STEP)`` with STEP at or before the view's capture (STEP order: requesting, loading,
         settling, idle, camera, walk, action, target, items, still, view0..view3, sweep, worst, ab,
         onecore, plain, profile, menu; an unknown STEP counts as before);
       * ``report.txt`` names a ``scene_change_in_zone`` that no log line places after the capture;
       * the per-picture stage or room (``frames.csv`` / ``play-frames.csv``) changes among the case's
         pictures up to the capture picture (``view-results.csv`` last_frame), or differs from the case's;
       * none of these files exists (cannot tell);
     and also when the two runs captured the view in different stages or rooms.
     ``--no-stage-check`` skips this rule.
A picture present in only one run is reported ``unpaired`` (exit 3 as well).

For every compared pair and screen (the top screen always; the bottom one of a two-screen screenshot with
``--bottom``) the tool counts the pixels whose largest channel difference exceeds ``--threshold`` (0-255,
default 0: any difference) and writes ``DIR/case-CCC-view-N-SOURCE-SCREEN.png``: a labelled side-by-side
A | B | difference (differing pixels in red over the dimmed picture of A, their bounding box in yellow),
with the case, view, stage, screen, both build labels (``--label-a/-b``, else ``info.txt`` build=, else the
folder name) and the pixel count. ``DIR/gate-ab.csv`` has one row per pair and screen (status compared,
refused or unpaired, the reason, the counts, the poses and the PNG).

Exit status: 0 every pair compared; 1 a compared pair has more than ``--fail-over`` differing pixels;
2 usage problem or no picture in either run; 3 at least one pair refused or unpaired.
Only the standard library is used (BMP and PNG reading, PNG writing with zlib).

Typical use after an emulator A/B (both builds run with ``real-speed-off.txt``, the same ``tour-auto.txt``
with ``route_log=1 view_shots=1``, the SD copied to two folders):

    /opt/homebrew/bin/python3.14 -I Tools/3ds/gate_ab.py RUN_A RUN_B --out RUN_B/gate-ab \\
        --label-a "build A" --label-b "build B"
"""
import argparse
import csv
import json
import math
import re
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402
import forge_views_diff as fvd  # noqa: E402

TOP_WIDTH, BOTTOM_WIDTH, SCREEN_HEIGHT = 400, 320, 240
CASE_DIR = re.compile(r'^(\d{3})-([A-Za-z0-9_]+)-r(-?\d+)-([hw])')
GAME_EXPORT = re.compile(r'^case-(\d+)-view-(\d+)\.bmp$', re.IGNORECASE)
GAME_IN_CASE = re.compile(r'^view-(\d+)\.bmp$', re.IGNORECASE)
SHOT = re.compile(r'^case-(\d+)-view-(\d+)(?:-([A-Za-z0-9_]+))?\.(png|bmp)$', re.IGNORECASE)
SCENE_REQUEST = re.compile(r'Native test zone (\d+): the game requested a scene change \(([^)]*)\)')
# tourStateName() in dev_console.cpp, in the order a room case goes through them.
STEP_ORDER = ['requesting', 'loading', 'settling', 'idle', 'camera', 'walk', 'action', 'target', 'items', 'still',
              'view0', 'view1', 'view2', 'view3', 'sweep', 'worst', 'ab', 'onecore', 'plain', 'profile', 'menu']
HOLD_STEP, WORST_HOLD_STEP = 2, 5   # route.csv ``step``: view hold, worst hold


class GateError(Exception):
    pass


# ---------------------------------------------------------------- pictures
def read_png(path):
    """(width, height, rows) of an 8-bit non-interlaced PNG (grey, grey+alpha, RGB, RGBA, palette); RGB rows."""
    data = Path(path).read_bytes()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise GateError(f'{path}: not a PNG file')
    position, header, palette, idat = 8, None, None, []
    while position + 8 <= len(data):
        length, kind = struct.unpack_from('>I4s', data, position)
        body = data[position + 8:position + 8 + length]
        if kind == b'IHDR':
            header = struct.unpack('>IIBBBBB', body)
        elif kind == b'PLTE':
            palette = body
        elif kind == b'IDAT':
            idat.append(body)
        elif kind == b'IEND':
            break
        position += 12 + length
    if header is None:
        raise GateError(f'{path}: PNG without IHDR')
    width, height, depth, colour, _, _, interlace = header
    channels = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}.get(colour)
    if depth != 8 or channels is None or interlace or (colour == 3 and not palette):
        raise GateError(f'{path}: unsupported PNG (depth {depth}, colour type {colour}, interlace {interlace})')
    raw = zlib.decompress(b''.join(idat))
    stride = width * channels
    rows, previous = [], bytearray(stride)
    for y in range(height):
        start = y * (stride + 1)
        kind, line = raw[start], bytearray(raw[start + 1:start + 1 + stride])
        for i in range(stride):
            left = line[i - channels] if i >= channels else 0
            up = previous[i]
            corner = previous[i - channels] if i >= channels else 0
            if kind == 1:
                line[i] = (line[i] + left) & 255
            elif kind == 2:
                line[i] = (line[i] + up) & 255
            elif kind == 3:
                line[i] = (line[i] + (left + up) // 2) & 255
            elif kind == 4:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                line[i] = (line[i] + (left if pa <= pb and pa <= pc else up if pb <= pc else corner)) & 255
            elif kind != 0:
                raise GateError(f'{path}: bad PNG filter {kind}')
        previous = line
        if colour == 2:
            rgb = bytes(line)
        elif colour == 6:
            rgb = bytearray(width * 3)
            rgb[0::3], rgb[1::3], rgb[2::3] = line[0::4], line[1::4], line[2::4]
        elif colour == 3:
            rgb = b''.join(palette[index * 3:index * 3 + 3] for index in line)
        else:
            grey = line[0::channels]
            rgb = bytearray(width * 3)
            rgb[0::3] = rgb[1::3] = rgb[2::3] = grey
        rows.append(bytes(rgb))
    return width, height, rows


def read_picture(path):
    try:
        return read_png(path) if path.suffix.lower() == '.png' else fvd.read_bmp(path)
    except fvd.ViewError as error:
        raise GateError(str(error))


def crop(rows, x0, y0, width, height):
    return [row[x0 * 3:(x0 + width) * 3] for row in rows[y0:y0 + height]]


def screens(source, width, height, rows):
    """{'top': rows, 'bottom': rows} of a picture: a game view BMP is the top screen; a screenshot by its size."""
    if source == 'game':
        return {'top': rows}
    for scale in (1, 2, 3, 4):
        if width == TOP_WIDTH * scale and height == SCREEN_HEIGHT * scale:
            return {'top': rows}
        if width == TOP_WIDTH * scale and height == 2 * SCREEN_HEIGHT * scale:
            side = (TOP_WIDTH - BOTTOM_WIDTH) // 2 * scale
            return {'top': rows[:SCREEN_HEIGHT * scale],
                    'bottom': crop(rows, side, SCREEN_HEIGHT * scale, BOTTOM_WIDTH * scale, SCREEN_HEIGHT * scale)}
        if width == BOTTOM_WIDTH * scale and height == SCREEN_HEIGHT * scale:
            return {'bottom': rows}
    return {'top': rows}   # another size: compared whole, as the top screen


# ---------------------------------------------------------------- a run
def _int(value, default=None):
    number = fc.number(value)
    return default if number is None else int(number)


def parse_report(path):
    values = {}
    if path and path.is_file():
        for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
            if line.startswith('['):
                break
            if '=' in line:
                key, value = line.split('=', 1)
                values.setdefault(key.strip(), value.strip())
    return values


class GateRun:
    """One automatic-test run folder, indexed by case and view."""

    def __init__(self, path, label=None):
        self.path = Path(path)
        if not self.path.is_dir():
            raise GateError(f'{self.path}: no such run folder')
        self.run = fc.Run(self.path)
        self.label = label or self.run.build or self.path.name
        self.pictures = {}          # (case, view, source) -> Path
        self.case_dirs = {}         # case -> folder
        self.case_files = {}        # (case, 'route.csv' | 'report.txt') -> Path (export copies)
        self.view_rows = {}         # (case, view) -> view-results.csv row
        self.frame_files = []       # frames.csv files (root and per case)
        files = sorted(p for p in self.path.rglob('*') if p.is_file())
        for path in files:
            name = path.name
            parent = CASE_DIR.match(path.parent.name)
            if parent:
                self.case_dirs.setdefault(int(parent.group(1)), path.parent)
            match = GAME_EXPORT.match(name)
            if match:
                self.pictures.setdefault((int(match.group(1)), int(match.group(2)), 'game'), path)
                continue
            match = GAME_IN_CASE.match(name)
            if match and parent:
                self.pictures.setdefault((int(parent.group(1)), int(match.group(1)), 'game'), path)
                continue
            match = SHOT.match(name)
            if match:
                suffix = match.group(3)
                source = 'shot-' + suffix.lower() if suffix else 'shot'
                self.pictures.setdefault((int(match.group(1)), int(match.group(2)), source), path)
                continue
            match = re.match(r'^case-(\d+)-(route\.csv|report\.txt)$', name)
            if match:
                self.case_files.setdefault((int(match.group(1)), match.group(2)), path)
            elif name == 'view-results.csv':
                for row in fc.read_csv(path):
                    case, view = _int(row.get('case')), _int(row.get('view'))
                    if case is not None and view is not None:
                        self.view_rows[(case, view)] = row
            elif name == 'frames.csv':
                self.frame_files.append(path)
        self._cache = {}

    # -- per case files
    def case_file(self, case, name):
        folder = self.case_dirs.get(case)
        if folder is not None and (folder / name).is_file():
            return folder / name
        return self.case_files.get((case, name))

    def route(self, case):
        key = ('route', case)
        if key not in self._cache:
            path = self.case_file(case, 'route.csv')
            self._cache[key] = fc.read_csv(path) if path else []
        return self._cache[key]

    def report(self, case):
        return parse_report(self.case_file(case, 'report.txt'))

    def frames(self, case):
        """frame number -> row of every picture of the case (per-case frames.csv first, then the run's files)."""
        key = ('frames', case)
        if key not in self._cache:
            table = {}
            sources = []
            folder = self.case_dirs.get(case)
            if folder is not None and (folder / 'frames.csv').is_file():
                sources.append(fc.read_csv(folder / 'frames.csv'))
            sources += [fc.read_csv(p) for p in self.frame_files if p.parent != folder]
            sources.append(self.run.frames)
            for rows in sources:
                for row in rows:
                    owner = _int(row.get('zone', row.get('scenario')))
                    frame = _int(row.get('frame'))
                    if owner == case and frame is not None and row.get('stage') is not None:
                        table.setdefault(frame, row)
            self._cache[key] = table
        return self._cache[key]

    def logs(self, case):
        """Texts of the case's log.txt and of the run's log.txt (those that exist)."""
        texts = []
        folder = self.case_dirs.get(case)
        for path in ([folder / 'log.txt'] if folder is not None else []) + [self.path / 'log.txt']:
            if path.is_file():
                texts.append(path.read_text(encoding='utf-8', errors='replace'))
        return texts

    def case_place(self, case):
        """(stage, room) the case was run in: view-results.csv, the case folder's name, report.txt."""
        for (c, _), row in sorted(self.view_rows.items()):
            if c == case and row.get('stage'):
                return row['stage'], _int(row.get('room'))
        folder = self.case_dirs.get(case)
        if folder is not None:
            match = CASE_DIR.match(folder.name)
            return match.group(2), int(match.group(3))
        report = self.report(case)
        if report.get('stage'):
            return report['stage'], _int(report.get('room'))
        return None, None


# ---------------------------------------------------------------- rule 1: one logic tick per picture
def run_speed(gate_run):
    """(one_tick, evidence): forge_views_diff.run_speed plus the ``ticks`` column of every frames.csv."""
    one_tick, evidence = fvd.run_speed(gate_run.run)
    ticks = []
    for path in gate_run.frame_files:
        ticks += fc.column(fc.read_csv(path), 'ticks')
    other = sum(1 for value in ticks if value != 1)
    if other:
        return False, (evidence + '; ' if one_tick is False else '') + \
            f'{other} of {len(ticks)} pictures ran other than one logic tick (frames.csv ticks)'
    if one_tick is None and ticks:
        return True, f'all {len(ticks)} pictures ran one logic tick (frames.csv; no game speed line in log.txt)'
    return one_tick, evidence


def speed_problem(speeds):
    problems = [f'{name} {"ran at real speed" if one is False else "speed unknown"} ({evidence})'
                for name, (one, evidence) in zip('AB', speeds) if one is not True]
    if not problems:
        return None
    return 'not a valid pixel A/B without real-speed-off.txt (I-TEST-12): ' + '; '.join(problems)


# ---------------------------------------------------------------- rule 2: the pose at the capture
def angle_difference(a, b):
    difference = abs(a - b) % 360.0
    return min(difference, 360.0 - difference)


def route_capture(gate_run, case, view):
    """Last route.csv row of the view's hold (the k-th run of step 2, or the last run of step 5), or None."""
    holds, current, previous = {2: [], 5: []}, None, None
    for row in gate_run.route(case):
        step = _int(row.get('step'))
        if step in holds and step == previous:
            current.append(row)
        elif step in holds:
            current = [row]
            holds[step].append(current)
        previous = step
    runs = holds[WORST_HOLD_STEP] if view == 4 else holds[HOLD_STEP]
    index = -1 if view == 4 else view
    if not runs or (view != 4 and view >= len(runs)):
        return None
    last = runs[index][-1]
    values = {k: fc.number(last.get(k)) for k in ('tick', 'x', 'y', 'z', 'camera_yaw', 'link_yaw')}
    return None if None in values.values() else values


def view_capture(gate_run, case, view):
    """Pose of the view in view-results.csv (absolute camera yaw when spawn_camera_yaw is there), or None."""
    row = gate_run.view_rows.get((case, view))
    if row is None:
        return None
    values = {k: fc.number(row.get(k)) for k in ('x', 'y', 'z')}
    if None in values.values():
        return None
    reached, spawn = fc.number(row.get('reached_yaw')), fc.number(row.get('spawn_camera_yaw'))
    if reached is not None:
        values['camera_yaw'] = reached + (spawn or 0.0)
    values['last_frame'] = _int(row.get('last_frame'))
    return values


def pose_problems(poses, position_tolerance, yaw_tolerance, tick_tolerance):
    """(problems, facts) comparing the poses of A and B by source."""
    problems, facts = [], {}
    compared = False
    for source in ('view-results.csv', 'route.csv'):
        a, b = poses[0].get(source), poses[1].get(source)
        if a is None or b is None:
            continue
        compared = True
        distance = math.dist((a['x'], a['y'], a['z']), (b['x'], b['y'], b['z']))
        facts[f'distance ({source})'] = round(distance, 3)
        if distance > position_tolerance:
            problems.append(f'position differs by {distance:.2f} units in {source} (tolerance {position_tolerance:g})')
        for key, name in (('camera_yaw', 'camera yaw'), ('link_yaw', "Link's yaw")):
            if key in a and key in b:
                yaw = angle_difference(a[key], b[key])
                facts[f'{key} ({source})'] = round(yaw, 3)
                if yaw > yaw_tolerance:
                    problems.append(f'{name} differs by {yaw:.2f} degrees in {source} (tolerance {yaw_tolerance:g})')
        if 'tick' in a and 'tick' in b:
            facts['capture ticks'] = (int(a['tick']), int(b['tick']))
            if abs(a['tick'] - b['tick']) > tick_tolerance:
                problems.append(f'captured at route tick {int(a["tick"])} against {int(b["tick"])} '
                                f'(tolerance {tick_tolerance:g})')
    if not compared:
        missing = [name for name, pose in zip('AB', poses) if not pose]
        problems.append('no recorded pose (view-results.csv or route.csv) ' +
                        (f'in {" and ".join(missing)}' if missing else 'common to A and B'))
    return problems, facts


# ---------------------------------------------------------------- rule 3: no stage change before the capture
def capture_step(view):
    return 'worst' if view == 4 else f'view{min(view, 3)}'


def stage_problems(gate_run, case, view, capture_frame):
    """(problems, (stage, room) at the capture or None) of one run."""
    problems = []
    stage, room = gate_run.case_place(case)
    capture_order = STEP_ORDER.index(capture_step(view))
    requests = []
    for text in gate_run.logs(case):
        for match in SCENE_REQUEST.finditer(text):
            if int(match.group(1)) == case:
                requests.append(match.group(2).strip())
    for step in dict.fromkeys(requests):
        order = STEP_ORDER.index(step) if step in STEP_ORDER else -1
        if order <= capture_order:
            problems.append(f'the game requested a scene change in the {step or "?"} step, '
                            f'at or before the capture of view {view} ({capture_step(view)})')
    report = gate_run.report(case)
    change = report.get('scene_change_in_zone', '')
    if change and change != 'none' and not requests:
        problems.append(f'report.txt scene_change_in_zone={change[:60]}, not placed after the capture by any log line')
    frames = gate_run.frames(case)
    if capture_frame is not None:
        frames = {f: r for f, r in frames.items() if f <= capture_frame}
    place = None
    for frame in sorted(frames):
        row = frames[frame]
        here = (row.get('stage', ''), _int(row.get('room')))
        if place is None:
            place = here
            first = frame
        if here != place:
            problems.append(f'stage or room changed before the capture: {place[0]} r{place[1]} (frame {first}) '
                            f'-> {here[0]} r{here[1]} at frame {frame}')
            place = here
            break
    if place is not None and stage is not None and (place[0], place[1]) != (stage, room):
        problems.append(f'pictures of the case show {place[0]} r{place[1]}, the case is {stage} r{room}')
    evidence = bool(frames) or 'scene_change_in_zone' in report or bool(gate_run.logs(case))
    if not evidence:
        problems.append('no log.txt, report.txt or per-picture stage: cannot tell whether the stage changed')
    at_capture = place if place is not None else ((stage, room) if stage is not None else None)
    return problems, at_capture


# ---------------------------------------------------------------- pictures side by side
def label_text(text, width):
    allowed = ''.join(ch if ch.upper() in fvd.FONT else ' ' for ch in text)
    return allowed[:max(1, (width - 4) // 6)]


def compose(rows_a, rows_b, mask, box, title, labels):
    """Canvas rows: a title line, a label line per panel, then A | B | difference."""
    width, height = len(rows_a[0]) // 3, len(rows_a)
    band, gap = 22, 4
    total = width * 3 + gap * 2
    canvas = [bytearray(b'\x20\x20\x20' * total) for _ in range(band + height)]
    for y in range(height):
        row = canvas[band + y]
        row[0:width * 3] = rows_a[y]
        row[(width + gap) * 3:(2 * width + gap) * 3] = rows_b[y]
        panel = bytearray(width * 3)
        source, marks = rows_a[y], mask[y]
        for x in range(width):
            i = x * 3
            if marks[x]:
                panel[i:i + 3] = b'\xff\x00\x00'
            else:
                grey = (source[i] + source[i + 1] + source[i + 2]) // 6
                panel[i] = panel[i + 1] = panel[i + 2] = grey
        row[2 * (width + gap) * 3:(3 * width + 2 * gap) * 3] = panel
    if box is not None:
        x0, y0 = max(0, box[0] - 2), max(0, box[1] - 2)
        x1, y1 = min(width - 1, box[2] + 2), min(height - 1, box[3] + 2)
        left = 2 * (width + gap)
        for x in range(x0, x1 + 1):
            for y in (y0, y1):
                canvas[band + y][(left + x) * 3:(left + x) * 3 + 3] = b'\xff\xff\x00'
        for y in range(y0, y1 + 1):
            for x in (x0, x1):
                canvas[band + y][(left + x) * 3:(left + x) * 3 + 3] = b'\xff\xff\x00'
    fvd.draw_text(canvas, 2, 2, label_text(title, total), (255, 255, 160))
    for index, label in enumerate(labels):
        fvd.draw_text(canvas, index * (width + gap) + 2, 12, label_text(label, width))
    return total, band + height, canvas


# ---------------------------------------------------------------- the gate
CSV_COLUMNS = ['case', 'view', 'source', 'screen', 'stage', 'room', 'status', 'differing_pixels', 'pixels', 'percent',
               'mean_abs_error', 'bounding_box', 'threshold', 'pose', 'reason', 'png', 'file_a', 'file_b']


def gate(run_a, run_b, out_dir=None, threshold=0, position_tolerance=1.0, yaw_tolerance=0.5, tick_tolerance=0,
         bottom=False, speed_check=True, pose_check=True, stage_check=True):
    """List of result dicts, one per pair and screen (``status`` compared, refused or unpaired).

    ``speed_check``/``pose_check``/``stage_check`` exist for the negative controls of the test; the command
    line can only turn the pose and stage rules off."""
    speeds = (run_speed(run_a), run_speed(run_b))
    speed = speed_problem(speeds) if speed_check else None
    results = []
    keys = sorted(set(run_a.pictures) | set(run_b.pictures))
    for case, view, source in keys:
        base = {'case': case, 'view': view, 'source': source, 'threshold': threshold,
                'file_a': str(run_a.pictures.get((case, view, source), '')),
                'file_b': str(run_b.pictures.get((case, view, source), ''))}
        stage, room = run_a.case_place(case) if (case, view, source) in run_a.pictures else run_b.case_place(case)
        base.update(stage=stage or '', room='' if room is None else room)
        if not (base['file_a'] and base['file_b']):
            results.append(dict(base, screen='top', status='unpaired',
                                reason=f'picture only in {"A" if base["file_a"] else "B"}'))
            continue
        reasons = [speed] if speed else []
        poses = []
        for gate_run in (run_a, run_b):
            pose = {}
            capture = view_capture(gate_run, case, view)
            if capture:
                pose['view-results.csv'] = capture
            route = route_capture(gate_run, case, view)
            if route:
                pose['route.csv'] = route
            poses.append(pose)
        if pose_check:
            problems, facts = pose_problems(poses, position_tolerance, yaw_tolerance, tick_tolerance)
            reasons += problems
            base['pose'] = '; '.join(f'{k} {v}' for k, v in facts.items())
        if stage_check:
            places = []
            for name, gate_run, pose in zip('AB', (run_a, run_b), poses):
                frame = (pose.get('view-results.csv') or {}).get('last_frame')
                problems, place = stage_problems(gate_run, case, view, frame)
                reasons += [f'{name}: {p}' for p in problems]
                places.append(place)
            if None not in places and places[0] != places[1]:
                reasons.append(f'captured in {places[0][0]} r{places[0][1]} (A) against {places[1][0]} r{places[1][1]} (B)')
        if reasons:
            results.append(dict(base, screen='top', status='refused', reason='; '.join(reasons)))
            continue
        width_a, height_a, rows_a = read_picture(Path(base['file_a']))
        width_b, height_b, rows_b = read_picture(Path(base['file_b']))
        if (width_a, height_a) != (width_b, height_b):
            results.append(dict(base, screen='top', status='refused',
                                reason=f'picture sizes differ ({width_a}x{height_a} against {width_b}x{height_b})'))
            continue
        parts_a, parts_b = screens(source, width_a, height_a, rows_a), screens(source, width_b, height_b, rows_b)
        for screen in ('top', 'bottom'):
            if screen not in parts_a or (screen == 'bottom' and not bottom):
                continue
            a, b = parts_a[screen], parts_b[screen]
            differing, total, mae, box, mask = fvd.compare_pixels(a, b, threshold)
            result = dict(base, screen=screen, status='compared', differing_pixels=differing, pixels=total,
                          percent=round(100.0 * differing / total, 4) if total else 0.0,
                          mean_abs_error=round(mae, 4), bounding_box='' if box is None else ' '.join(map(str, box)))
            if out_dir is not None:
                out = Path(out_dir)
                out.mkdir(parents=True, exist_ok=True)
                title = (f'CASE {case:03d} VIEW {view} {screen} {source}  {stage or "?"} R{room}  '
                         f'DIFF {differing} PX OF {total} OVER {threshold}')
                labels = [f'A {run_a.label}', f'B {run_b.label}', f'DIFF {differing} PX {result["percent"]:.3f} %']
                width, height, canvas = compose(a, b, mask, box, title, labels)
                target = out / f'case-{case:03d}-view-{view}-{source}-{screen}.png'
                fvd.write_png(target, width, height, [bytes(r) for r in canvas])
                result['png'] = str(target)
            results.append(result)
    return results


def write_summary(path, results):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open('w', newline='', encoding='utf-8') as target:
        writer = csv.DictWriter(target, CSV_COLUMNS, extrasaction='ignore')
        writer.writeheader()
        for result in results:
            writer.writerow({k: result.get(k, '') for k in CSV_COLUMNS})


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('run_a', type=Path)
    parser.add_argument('run_b', type=Path)
    parser.add_argument('--out', type=Path, required=True, help='folder for the side-by-side PNG files and gate-ab.csv')
    parser.add_argument('--label-a')
    parser.add_argument('--label-b')
    parser.add_argument('--threshold', type=int, default=0)
    parser.add_argument('--position-tolerance', type=float, default=1.0)
    parser.add_argument('--yaw-tolerance', type=float, default=0.5)
    parser.add_argument('--tick-tolerance', type=float, default=0)
    parser.add_argument('--bottom', action='store_true', help='also compare the bottom screen of two-screen screenshots')
    parser.add_argument('--fail-over', type=int, help='exit 1 when a compared pair has more differing pixels')
    parser.add_argument('--no-pose-check', action='store_true')
    parser.add_argument('--no-stage-check', action='store_true')
    parser.add_argument('--json', action='store_true')
    args = parser.parse_args(argv)
    try:
        run_a, run_b = GateRun(args.run_a, args.label_a), GateRun(args.run_b, args.label_b)
        if not run_a.pictures and not run_b.pictures:
            raise GateError('no case-CCC-view-N picture in either run')
        results = gate(run_a, run_b, args.out, args.threshold, args.position_tolerance, args.yaw_tolerance,
                       args.tick_tolerance, args.bottom, pose_check=not args.no_pose_check,
                       stage_check=not args.no_stage_check)
    except (OSError, GateError, fc.RunError, zlib.error, ValueError) as error:
        print(f'gate_ab: {error}', file=sys.stderr)
        return 2
    summary = args.out / 'gate-ab.csv'
    write_summary(summary, results)
    compared = [r for r in results if r['status'] == 'compared']
    refused = [r for r in results if r['status'] != 'compared']
    over = [r for r in compared if args.fail_over is not None and r['differing_pixels'] > args.fail_over]
    if args.json:
        print(json.dumps(results, indent=1))
    else:
        for r in results:
            name = f"case {r['case']:03d} view {r['view']} {r['source']} {r['screen']}"
            if r['status'] == 'compared':
                print(f"{name}: {r['differing_pixels']} of {r['pixels']} pixels differ over {r['threshold']} "
                      f"({r['percent']:.3f} %, box {r['bounding_box'] or '-'})  {r.get('png', '')}")
            else:
                print(f"{name}: {r['status'].upper()}, {r['reason']}")
    print(f'gate_ab: {len(compared)} compared ({sum(1 for r in compared if r["differing_pixels"])} with differing pixels), '
          f'{len(refused)} refused or unpaired; summary {summary}')
    if refused:
        return 3
    return 1 if over else 0


if __name__ == '__main__':
    sys.exit(main())
