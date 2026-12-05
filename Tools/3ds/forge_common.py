#!/usr/bin/env python3
"""Shared reader for DuskLight forge.test run folders (used by the forge_*.py tools).

A run folder holds the files written by the console test (see ``Docs/3ds/HARDWARE_TEST_MODE.md``):
``play-frames.csv`` (one row per picture), ``frames.csv`` (diagnostic flags per picture),
``summary.csv`` (one row per case), ``info.txt``, ``views.csv``, ``play-events.csv``,
``play-draw-owners.csv`` and optionally ``ab.csv``.  Readers look columns up *by name* and
tolerate missing ones, because the console build only ever appends columns.

Situations follow ``Build/forge-test/scripts/read-room.py``: one situation is a run of consecutive
pictures with the same phase, paused flag (``scene_flags & 8``) and event flag (``scene_flags & 2``),
or one of the four ``view N`` holds of ``views.csv``.  Pictures that carry a diagnostic flag in
``frames.csv`` are left out and cut the run into blocks.  The worst two-second window is the one of
``report_forge_situations.windows`` (unchanged).  The sustained drop of the version-2 rule is
``sustained_window`` below: every window of two seconds or more, not only the shortest one from each
picture, because the version-1 search is not monotonic (property test ``test_forge_monotonic.py``).

Only the standard library is used.  Every tool inserts its own folder into ``sys.path`` so that it
works under ``python3 -I`` (isolated mode does not add the script folder).
"""
import csv
import hashlib
import json
import math
import random
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from report_forge_situations import CLOCK, windows  # noqa: E402  (CLOCK = 268,111,856 ticks per second)
from itertools import accumulate  # noqa: E402
from bisect import bisect_left  # noqa: E402

TOOLS_DIR = Path(__file__).resolve().parent
BUDGETS_FILE = TOOLS_DIR / 'forge_budgets.json'
REFRESH_HZ = 59.8          # top-screen refresh used by the cadence tool (the LCD runs at 59.83 Hz)
SLOW_PICTURE_MS = 3.5 * 1000.0 / REFRESH_HZ   # a picture this long stays on screen four refreshes or more (58.5 ms)
LOGIC_HZ = 30.0            # the game logic is 30 ticks per second at full speed
VIEW_STEPS = (44, 116)     # views.csv ``step`` range of a hold, relative to 125 * view number
PAUSED, EVENT = 8, 2       # scene_flags bits
OWNER_NAMES = {254: 'Link', 733: 'room model'}   # play-draw-owners.csv owner = actor profile id + 1

# Columns of summary.csv that the harness may add (the contract in the batch brief).
COVERAGE_COLUMNS = ('coverage', 'walk_distance', 'actions_done', 'items_used', 'target_locked_pictures',
                    'menu_opened', 'worst_yaw', 'worst_view_ms')


# ---------------------------------------------------------------- small helpers
def number(value, default=None):
    """Float of a CSV cell; ``default`` for empty, missing or non-numeric text."""
    try:
        result = float(value)
    except (TypeError, ValueError):
        return default
    return result if math.isfinite(result) else default


def read_csv(path):
    """Rows of a CSV file as dictionaries; an empty list when the file is missing or empty."""
    path = Path(path)
    if not path.is_file():
        return []
    with path.open(newline='', encoding='utf-8-sig') as source:
        return list(csv.DictReader(source))


def column(rows, name):
    """Numeric values of one column, skipping rows where it is missing or not a number."""
    values = (number(row.get(name)) for row in rows)
    return [value for value in values if value is not None]


def mean(values, default=None):
    values = list(values)
    return sum(values) / len(values) if values else default


def stdev(values):
    """Sample standard deviation (n - 1); None below two values."""
    values = list(values)
    if len(values) < 2:
        return None
    centre = sum(values) / len(values)
    return math.sqrt(sum((v - centre) ** 2 for v in values) / (len(values) - 1))


def percentile(values, fraction):
    """Linear-interpolation percentile (numpy default), ``fraction`` in 0..1; None for no data."""
    ordered = sorted(values)
    if not ordered:
        return None
    position = (len(ordered) - 1) * fraction
    low = math.floor(position)
    high = min(low + 1, len(ordered) - 1)
    return ordered[low] + (ordered[high] - ordered[low]) * (position - low)


def batch_means_se(values, block=16, min_batches=4):
    """Standard error of the mean of an autocorrelated series by batch means.

    The series is cut into consecutive batches of ``block`` values (16 pictures cover the lag-4 HUD
    cycle and runs of two-tick pictures); the error is sd(batch means) / sqrt(batches).  A series too
    short for ``min_batches`` batches uses shorter batches (at least 2 values); None below 8 values.
    """
    values = list(values)
    if len(values) < 2 * min_batches:
        return None
    block = min(block, len(values) // min_batches)
    count = len(values) // block
    means = [sum(values[i * block:(i + 1) * block]) / block for i in range(count)]
    deviation = stdev(means)
    return None if deviation is None else deviation / math.sqrt(count)


def block_bootstrap_se(values, statistic, block=16, resamples=200, seed=1):
    """Moving-block bootstrap standard error of ``statistic(list)`` (deterministic for one ``seed``)."""
    values = list(values)
    if len(values) < 2 * block:
        block = max(2, len(values) // 4)
    if len(values) < 8:
        return None
    generator = random.Random(seed)
    starts = len(values) - block + 1
    pieces = -(-len(values) // block)
    results = []
    for _ in range(resamples):
        sample = []
        for _ in range(pieces):
            first = generator.randrange(starts)
            sample.extend(values[first:first + block])
        results.append(statistic(sample[:len(values)]))
    return stdev(results)


def ticks_to_ms(ticks):
    return ticks * 1000.0 / CLOCK


def ms_to_ticks(ms):
    return max(1, round(ms * CLOCK / 1000.0))


def load_budgets(path=None):
    return json.loads(Path(path or BUDGETS_FILE).read_text(encoding='utf-8'))


def parse_info(path):
    """info.txt as a dict of its first ``key=value`` occurrences, plus a few parsed extras."""
    info = {}
    path = Path(path)
    if not path.is_file():
        return info
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        if '=' in line and not line.startswith('['):
            key, value = line.split('=', 1)
            info.setdefault(key.strip(), value.strip())
    for key in ('lowest_heap_game', 'heap_game'):
        match = re.search(r'free (\d+)', info.get(key, ''))
        if match:
            info[key + '_free_kb'] = int(match.group(1)) / 1024.0
    for key, name in (('linear_free_lowest', 'linear_free_lowest_kb'), ('vram_free_lowest', 'vram_free_lowest_kb')):
        value = number(info.get(key))
        if value is not None:
            info[name] = value / 1024.0
    return info


# ---------------------------------------------------------------- a run folder
class RunError(Exception):
    pass


class Run:
    """One forge.test run folder, read lazily and tolerantly."""

    def __init__(self, path, verify=False):
        self.path = Path(path)
        self.id = self.path.name
        self.verify = verify
        self.receipt = None
        receipt = self.path / 'receipt.json'
        if receipt.is_file():
            try:
                self.receipt = json.loads(receipt.read_text(encoding='utf-8'))
            except ValueError as error:
                raise RunError(f'{self.path}: unreadable receipt.json ({error})')
        self.info = parse_info(self.path / 'info.txt')
        self._cache = {}

    # -- files
    def csv(self, name):
        if name not in self._cache:
            if self.verify and self.receipt and name in self.receipt.get('files', {}):
                path = self.path / name
                if path.is_file():
                    digest = hashlib.sha256(path.read_bytes()).hexdigest()
                    if digest != self.receipt['files'][name].get('sha256'):
                        raise RunError(f'{self.path}: wrong checksum for {name}')
            self._cache[name] = read_csv(self.path / name)
        return self._cache[name]

    @property
    def state(self):
        return (self.receipt or {}).get('state', 'no receipt')

    @property
    def build(self):
        return self.info.get('build', '')

    @property
    def date(self):
        return self.info.get('date', '')

    @property
    def frames(self):
        return self.csv('play-frames.csv')

    @property
    def summary(self):
        return self.csv('summary.csv')

    def flags(self):
        """frame number -> diagnostic flags from frames.csv, or None when that file is missing."""
        if 'flags' not in self._cache:
            rows = self.csv('frames.csv')
            self._cache['flags'] = ({int(number(r.get('frame'), -1)): int(number(r.get('flags'), 0)) for r in rows}
                                    if rows else None)
        return self._cache['flags']

    def views(self):
        for name in ('views.csv', 'vistas.csv'):
            rows = self.csv(name)
            if rows:
                return rows
        return []

    def owners(self):
        """frame number -> list of (owner, draws, indices) from play-draw-owners.csv."""
        if 'owners' not in self._cache:
            table = {}
            for row in self.csv('play-draw-owners.csv'):
                frame = int(number(row.get('frame'), -1))
                table.setdefault(frame, []).append((int(number(row.get('owner'), -1)),
                                                    number(row.get('draws'), 0.0), number(row.get('indices'), 0.0)))
            self._cache['owners'] = table
        return self._cache['owners']

    def case_summary(self, case):
        """summary.csv row of a case (zone number) or None."""
        for row in self.summary:
            if str(row.get('zone')) == str(case):
                return row
        return None


def picture_intervals(rows):
    """List of (row, ticks): ticks since the previous submit, or None for the first picture.

    The tick count comes from ``submit_tick``; ``interval_ms`` is used only when it is missing.
    """
    result = []
    previous = None
    for row in rows:
        ticks = None
        tick = number(row.get('submit_tick'))
        if previous is not None:
            before = number(previous.get('submit_tick'))
            if tick is not None and before is not None and tick > before:
                ticks = int(tick - before)
            else:
                ms = number(row.get('interval_ms'))
                if ms is not None and ms > 0:
                    ticks = ms_to_ticks(ms)
        result.append((row, ticks))
        previous = row
    return result


class Situation:
    """A run of consecutive pictures: ``pictures`` is a list of (row, ticks) with flags == 0."""

    def __init__(self, case, name, kind, pictures, blocks, paused=0, event=0, phase='', view=None):
        self.case, self.name, self.kind = case, name, kind
        self.pictures, self.blocks = pictures, blocks
        self.paused, self.event, self.phase, self.view = paused, event, phase, view

    @property
    def frames(self):
        return [int(number(row.get('frame'), -1)) for row, _ in self.pictures]


def split_blocks(pictures):
    """Cut a picture list wherever consecutive frame numbers break."""
    blocks, last = [], None
    for row, ticks in pictures:
        frame = int(number(row.get('frame'), -1))
        if last is None or frame != last + 1:
            blocks.append([])
        blocks[-1].append((row, ticks))
        last = frame
    return blocks


def find_situations(run, phases):
    """All situations of a run: the ``view N`` holds, then the phase groups, per case (scenario)."""
    rows = run.frames
    flags = run.flags()
    pictures = picture_intervals(rows)
    by_frame = {}
    for index, (row, ticks) in enumerate(pictures):
        by_frame[int(number(row.get('frame'), -1))] = index
    allowed = lambda row, ticks: ticks is not None and (flags is None or flags.get(int(number(row.get('frame'), -1))) == 0)
    found = []
    # view holds (views.csv gives the step of each picture: 125 * view + 44 .. 116)
    view_rows = run.views()
    for view in range(4):
        hold = [r for r in view_rows
                if 125 * view + VIEW_STEPS[0] <= (number(r.get('step'), -1)) <= 125 * view + VIEW_STEPS[1]]
        if len(hold) < 2:
            continue
        first, last = int(number(hold[0].get('frame'), -1)), int(number(hold[-1].get('frame'), -1))
        if first not in by_frame or last not in by_frame:
            continue
        chosen = [pictures[i] for i in range(by_frame[first], by_frame[last] + 1) if allowed(*pictures[i])]
        if not chosen:
            continue
        tail = hold[-1]
        situation = Situation(chosen[0][0].get('scenario', ''), f'view {view}', 'view', chosen, split_blocks(chosen),
                              phase='still', view=view)
        situation.position = tuple(number(tail.get(k)) for k in ('x', 'y', 'z'))
        situation.yaw = number(tail.get('camera_yaw'))
        found.append(situation)
    # phase groups: consecutive pictures with the same (scenario, phase, paused, event)
    groups, key, current = [], None, []
    for row, ticks in pictures[1:]:
        flag = int(number(row.get('scene_flags'), 0))
        this = (row.get('scenario', ''), row.get('phase', ''), flag & PAUSED, flag & EVENT)
        if this != key:
            if current:
                groups.append((key, current))
            key, current = this, []
        current.append((row, ticks))
    if current:
        groups.append((key, current))
    seen = {}
    for (case, phase, paused, event), group in groups:
        if phase not in phases:
            continue
        chosen = [item for item in group if allowed(*item)]
        if not chosen:
            continue
        name = f'{phase} paused={1 if paused else 0} event={1 if event else 0}'
        seen[(case, name)] = seen.get((case, name), 0) + 1
        if seen[(case, name)] > 1:
            name += f' #{seen[(case, name)]}'
        found.append(Situation(case, name, 'phase', chosen, split_blocks(chosen), 1 if paused else 0,
                               1 if event else 0, phase))
    return found


# ---------------------------------------------------------------- situation figures
def column_mean(pictures, name):
    return mean(column([row for row, _ in pictures], name))


def sustained_window(intervals):
    """(FPS, start, end) of the slowest sustained drop in a block, or None.

    A window of whole pictures ``[start, end)`` is a sustained drop when it lasts two seconds or more,
    runs under 20 FPS, has at least three pictures over 50 ms, at least half of its pictures over
    50 ms, and lasts one second or more without its longest picture (one spike is not a drop).
    Version 1 (``report_forge_situations.windows``) looks only at the shortest window reaching two
    seconds from each picture; there a faster picture can stretch that window onto a drop the old
    window hid behind a spike, so a faster run failed where a slower one passed (counterexample of
    ``test_forge_monotonic.py``, 2026-12-03).  Every condition here gets harder when any picture gets
    faster, so the search over all windows is monotonic: faster pictures never create a drop.
    """
    n = len(intervals)
    elapsed = list(accumulate(intervals, initial=0))
    slow = list(accumulate((ticks * 20 > CLOCK for ticks in intervals), initial=0))
    best = None
    for start in range(n):
        first = bisect_left(elapsed, elapsed[start] + 2 * CLOCK, lo=start + 1)
        if first > n:
            break
        longest = max(intervals[start:first])
        for end in range(first, n + 1):
            if end > first:
                longest = max(longest, intervals[end - 1])
            nslow = slow[end] - slow[start]
            count = end - start
            # 2 * nslow - count only grows by one per remaining picture: stop when it cannot reach 0
            if 2 * nslow + (n - end) < count:
                break
            ticks = elapsed[end] - elapsed[start]
            if (count * CLOCK < 20 * ticks and nslow >= 3 and 2 * nslow >= count
                    and ticks - longest >= CLOCK):
                candidate = (count * CLOCK / ticks, start, end)
                if best is None or candidate < best:
                    best = candidate
    return best


def situation_metrics(situation):
    """Figures of one situation: FPS, windows, percentiles, 2-tick share, game speed, thread times."""
    pictures = situation.pictures
    ticks = [t for _, t in pictures]
    n = len(pictures)
    total = sum(ticks)
    ms = [ticks_to_ms(t) for t in ticks]
    worst, sustained = [], []
    for block in situation.blocks:
        intervals = [t for _, t in block]
        w, _ = windows(intervals)
        if w:
            worst.append(w[0])
        s = sustained_window(intervals)
        if s:
            sustained.append(s[0])
    logic = [number(row.get('ticks'), 0.0) for row, _ in pictures]
    seconds = total / CLOCK
    figures = {
        'n': n, 'seconds': seconds,
        'fps': n * CLOCK / total if total else None,
        'worst_2s_fps': min(worst) if worst else None,
        'sustained_fps': min(sustained) if sustained else None,
        'mean_ms': mean(ms),
        'p50_ms': percentile(ms, 0.5), 'p95_ms': percentile(ms, 0.95), 'p99_ms': percentile(ms, 0.99),
        'max_ms': max(ms) if ms else None,
        'over50': sum(1 for v in ms if v > 50.0),
        'over50_share': sum(1 for v in ms if v > 50.0) / n if n else None,
        'slow': sum(1 for v in ms if v > SLOW_PICTURE_MS),
        'slow_share': sum(1 for v in ms if v > SLOW_PICTURE_MS) / n if n else None,
        'logic_ticks_per_picture': mean(logic),
        'two_tick_share': sum(1 for v in logic if v >= 2) / n if n else None,
        'game_speed_pct': (sum(logic) * 1000.0 / LOGIC_HZ) / (seconds * 1000.0) * 100.0 if seconds else None,
    }
    for name in ('exec_ms', 'update_ms', 'paint_ms', 'draw_ms', 'close_ms', 'gpu_ms', 'gpu_idle_ms', 'gpu_wait_ms',
                 'audio_ms', 'draws'):
        figures[name] = column_mean(pictures, name)
    for extra in ('rec_miss', 'tape_miss', 'tex_decode_ms', 'sd_read_ms', 'sync_stall_ms', 'hud_records'):
        value = column_mean(pictures, extra)
        if value is not None:
            figures[extra] = value
    # 2-tick pictures versus 1-tick pictures (for the logic cause)
    one = [p for p, v in zip(pictures, logic) if v < 2]
    two = [p for p, v in zip(pictures, logic) if v >= 2]
    figures['update_ms_1tick'] = column_mean(one, 'update_ms')
    figures['update_ms_2tick'] = column_mean(two, 'update_ms')
    figures['picture_ms_1tick'] = mean([ticks_to_ms(t) for (_, t), v in zip(pictures, logic) if v < 2])
    figures['picture_ms_2tick'] = mean([ticks_to_ms(t) for (_, t), v in zip(pictures, logic) if v >= 2])
    return figures


def case_figures(run, case):
    """Per-case figures from summary.csv and info.txt (only what exists)."""
    row = run.case_summary(case) or {}
    figures = {
        'stage': row.get('stage', ''), 'room': row.get('room', ''), 'point': row.get('point', ''),
        'form': row.get('form', ''), 'status': row.get('status', ''),
        'load_s': number(row.get('load_s')), 'rejected': number(row.get('rejected')),
        'degraded': number(row.get('degraded')),
        'summary_fps': number(row.get('fps')),
        'audio_underruns': number(row.get('audio_underruns'), number(run.info.get('audio_underruns'))),
    }
    # lowest free memory: the smaller of the case row and the run-wide lowest in info.txt
    for key, summary_name, info_name in (('game_free_kb', 'game_free_kb', 'lowest_heap_game_free_kb'),
                                         ('linear_free_kb', 'linear_free_kb', 'linear_free_lowest_kb')):
        options = [v for v in (number(row.get(summary_name)), run.info.get(info_name)) if v is not None]
        figures[key] = min(options) if options else None
    for name in COVERAGE_COLUMNS:
        if name in row:
            figures[name] = number(row.get(name), row.get(name))
    return figures


def run_cases(run):
    """Scenario ids present in play-frames.csv, in order of first appearance."""
    order = []
    for row in run.frames:
        case = row.get('scenario', '')
        if case not in order:
            order.append(case)
    return order


# ---------------------------------------------------------------- finding runs
def is_run(path):
    return (Path(path) / 'play-frames.csv').is_file()


def room_key(run):
    """(stage, room) of a run's first case, from summary.csv."""
    row = run.summary[0] if run.summary else {}
    return (row.get('stage', ''), row.get('room', ''))


def expand_runs(paths, build=None, latest_per_room=False, passed_only=True, verify=False):
    """Run objects from run folders and/or folders that contain run folders.

    ``build`` keeps one ``info.txt`` build name; ``latest_per_room`` keeps only the newest run
    (by the ``date=`` line in info.txt) of each stage/room; ``passed_only`` drops runs whose receipt
    state is not ``passed``.
    """
    runs = []
    for item in paths:
        item = Path(item)
        if is_run(item):
            runs.append(Run(item, verify))
        elif item.is_dir():
            runs.extend(Run(child, verify) for child in sorted(item.iterdir()) if is_run(child))
        else:
            raise RunError(f'{item}: not a run folder')
    if passed_only:
        runs = [r for r in runs if r.state == 'passed' or r.receipt is None]
    if build:
        runs = [r for r in runs if r.build == build]
    if latest_per_room:
        best = {}
        for run in runs:
            key = room_key(run)
            if key == ('', ''):
                continue                      # no summary.csv row: not a room run
            if key not in best or (run.date, run.id) > (best[key].date, best[key].id):
                best[key] = run
        runs = sorted(best.values(), key=lambda r: room_key(r))
    return runs


def add_selection_arguments(parser):
    parser.add_argument('--build', help='keep only runs whose info.txt build= equals this name')
    parser.add_argument('--latest-per-room', action='store_true',
                        help='from folders of runs keep the newest run of each stage/room')
    parser.add_argument('--verify', action='store_true', help='check the files read against receipt.json')
    parser.add_argument('--budgets', help='budget file (default Tools/3ds/forge_budgets.json)')


def fmt(value, digits=1, empty='-'):
    if value is None:
        return empty
    if isinstance(value, float):
        return f'{value:.{digits}f}'
    return str(value)
