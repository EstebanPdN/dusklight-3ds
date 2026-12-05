#!/usr/bin/env python3
"""Compare the ``view-N.bmp`` screenshots of two forge.test runs.

    python3 -I Tools/3ds/forge_views_diff.py RUN_A RUN_B --out DIR [--threshold 16] [--json]

For every view number present in both runs the tool prints the percentage of pixels whose largest
channel difference exceeds ``--threshold`` (0-255, default 16), the mean absolute error and the
bounding box of the differing pixels, and writes ``DIR/view-N-diff.png``: a labelled side-by-side of A,
B and a difference panel (differing pixels in red over the dimmed picture of A).

A comparison is only meaningful when both runs stood in the same place looking the same way, so the
tool *refuses* a view whose recorded position or camera yaw (last hold row of ``views.csv``) differ by
more than ``--position-tolerance`` (game units, default 10, over x, y, z) or ``--yaw-tolerance``
(degrees, default 1), or when either run lacks ``views.csv`` (``--no-pose-check`` skips the test).

A pixel A/B is also only valid between runs whose logic ran one tick a picture, that is with
``real-speed-off.txt`` on the SD (docs/INVARIANTS.md I-TEST-12): at real speed a picture carries 1-4
logic ticks, so the same picture number shows another moment of every animation. The tool reads each
run's ``log.txt`` (``Native game speed:`` line) and the ``ticks`` column of ``play-frames.csv`` and
*refuses* every view of a pair where either run ran at real speed (a picture of other than one tick,
or the log's real-speed line) or where neither file tells; the reason names the run, the evidence and
how many pictures of the view's hold ran more than one tick. ``--real-speed`` compares such a pair
anyway and marks every view ``NOT A VALID PIXEL A/B`` (JSON ``remark``).
Exit status: 0 compared, 2 usage problem or nothing to compare, 3 at least one view refused.

BMP reading (24 and 32 bit, uncompressed, bottom-up or top-down) and PNG writing (zlib) use only the
standard library.
"""
import argparse
import json
import math
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402

# 5x7 glyphs for the panel labels ('#' = set).
_FONT_TEXT = """
A|.###.|#...#|#...#|#####|#...#|#...#|#...#
B|####.|#...#|#...#|####.|#...#|#...#|####.
C|.###.|#...#|#....|#....|#....|#...#|.###.
D|####.|#...#|#...#|#...#|#...#|#...#|####.
E|#####|#....|#....|####.|#....|#....|#####
F|#####|#....|#....|####.|#....|#....|#....
G|.###.|#...#|#....|#.###|#...#|#...#|.###.
H|#...#|#...#|#...#|#####|#...#|#...#|#...#
I|.###.|..#..|..#..|..#..|..#..|..#..|.###.
J|..###|...#.|...#.|...#.|...#.|#..#.|.##..
K|#...#|#..#.|#.#..|##...|#.#..|#..#.|#...#
L|#....|#....|#....|#....|#....|#....|#####
M|#...#|##.##|#.#.#|#.#.#|#...#|#...#|#...#
N|#...#|##..#|#.#.#|#..##|#...#|#...#|#...#
O|.###.|#...#|#...#|#...#|#...#|#...#|.###.
P|####.|#...#|#...#|####.|#....|#....|#....
Q|.###.|#...#|#...#|#...#|#.#.#|#..#.|.##.#
R|####.|#...#|#...#|####.|#.#..|#..#.|#...#
S|.####|#....|#....|.###.|....#|....#|####.
T|#####|..#..|..#..|..#..|..#..|..#..|..#..
U|#...#|#...#|#...#|#...#|#...#|#...#|.###.
V|#...#|#...#|#...#|#...#|#...#|.#.#.|..#..
W|#...#|#...#|#...#|#.#.#|#.#.#|##.##|#...#
X|#...#|#...#|.#.#.|..#..|.#.#.|#...#|#...#
Y|#...#|#...#|.#.#.|..#..|..#..|..#..|..#..
Z|#####|....#|...#.|..#..|.#...|#....|#####
0|.###.|#...#|#..##|#.#.#|##..#|#...#|.###.
1|..#..|.##..|..#..|..#..|..#..|..#..|.###.
2|.###.|#...#|....#|...#.|..#..|.#...|#####
3|#####|...#.|..#..|...#.|....#|#...#|.###.
4|...#.|..##.|.#.#.|#..#.|#####|...#.|...#.
5|#####|#....|####.|....#|....#|#...#|.###.
6|..##.|.#...|#....|####.|#...#|#...#|.###.
7|#####|....#|...#.|..#..|.#...|.#...|.#...
8|.###.|#...#|#...#|.###.|#...#|#...#|.###.
9|.###.|#...#|#...#|.####|....#|...#.|.##..
 |.....|.....|.....|.....|.....|.....|.....
.|.....|.....|.....|.....|.....|.##..|.##..
:|.....|.##..|.##..|.....|.##..|.##..|.....
-|.....|.....|.....|#####|.....|.....|.....
_|.....|.....|.....|.....|.....|.....|#####
/|....#|...#.|...#.|..#..|.#...|.#...|#....
%|##..#|##..#|...#.|..#..|.#...|#..##|#..##
(|...#.|..#..|.#...|.#...|.#...|..#..|...#.
)|.#...|..#..|...#.|...#.|...#.|..#..|.#...
,|.....|.....|.....|.....|.##..|..#..|.#...
=|.....|.....|#####|.....|#####|.....|.....
+|.....|..#..|..#..|#####|..#..|..#..|.....
"""
FONT = {line[0]: [row.replace('#', '1').replace('.', '0') for row in line.split('|')[1:]]
        for line in _FONT_TEXT.strip('\n').split('\n')}


class ViewError(Exception):
    pass


def read_bmp(path):
    """(width, height, rows) of an uncompressed 24/32-bit BMP; rows are top-first bytes of R, G, B."""
    data = Path(path).read_bytes()
    if data[:2] != b'BM' or len(data) < 54:
        raise ViewError(f'{path}: not a BMP file')
    offset = struct.unpack_from('<I', data, 10)[0]
    header_size, width, height, planes, bits, compression = struct.unpack_from('<IiiHHI', data, 14)
    if header_size < 40 or compression not in (0, 3) or bits not in (24, 32) or width <= 0 or height == 0:
        raise ViewError(f'{path}: unsupported BMP (header {header_size}, {bits} bit, compression {compression})')
    top_down = height < 0
    height = abs(height)
    step = bits // 8
    stride = (width * step + 3) // 4 * 4
    if offset + stride * height > len(data):
        raise ViewError(f'{path}: truncated BMP')
    rows = []
    for y in range(height):
        line = data[offset + y * stride: offset + y * stride + width * step]
        rgb = bytearray(width * 3)
        rgb[0::3] = line[2::step]
        rgb[1::3] = line[1::step]
        rgb[2::3] = line[0::step]
        rows.append(bytes(rgb))
    if not top_down:
        rows.reverse()
    return width, height, rows


def write_png(path, width, height, rows):
    """Write 8-bit RGB rows (top first) as a PNG."""
    def chunk(kind, body):
        return struct.pack('>I', len(body)) + kind + body + struct.pack('>I', zlib.crc32(kind + body))
    raw = b''.join(b'\0' + row for row in rows)
    Path(path).write_bytes(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                           + chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


def draw_text(canvas, x, y, text, colour=(255, 255, 255), scale=1):
    """Draw upper-case text into a list of bytearrays (RGB rows)."""
    for character in text.upper():
        glyph = FONT.get(character, FONT[' '])
        for gy, bits in enumerate(glyph):
            for gx, bit in enumerate(bits):
                if bit == '1':
                    for sy in range(scale):
                        for sx in range(scale):
                            px, py = x + gx * scale + sx, y + gy * scale + sy
                            if 0 <= py < len(canvas) and 0 <= px * 3 + 2 < len(canvas[py]):
                                canvas[py][px * 3:px * 3 + 3] = bytes(colour)
        x += 6 * scale


def compare_pixels(rows_a, rows_b, threshold):
    """(differing pixels, total pixels, mean absolute error, bounding box or None, mask rows)."""
    differing = total = 0
    error_sum = 0
    box = None
    mask = []
    for y, (ra, rb) in enumerate(zip(rows_a, rows_b)):
        line = bytearray(len(ra) // 3)
        for x in range(len(ra) // 3):
            i = x * 3
            d0, d1, d2 = abs(ra[i] - rb[i]), abs(ra[i + 1] - rb[i + 1]), abs(ra[i + 2] - rb[i + 2])
            error_sum += d0 + d1 + d2
            if max(d0, d1, d2) > threshold:
                line[x] = 1
                differing += 1
                box = (x, y, x, y) if box is None else (min(box[0], x), min(box[1], y), max(box[2], x), max(box[3], y))
        mask.append(line)
        total += len(line)
    return differing, total, error_sum / (3.0 * total) if total else 0.0, box, mask


def side_by_side(rows_a, rows_b, mask, labels):
    """Canvas rows: label band, then A | B | difference panel (red over dimmed A)."""
    width = len(rows_a[0]) // 3
    height = len(rows_a)
    band, gap = 11, 4
    total_width = width * 3 + gap * 2
    canvas = [bytearray(b'\x20\x20\x20' * total_width) for _ in range(band + height)]
    for y in range(height):
        row = canvas[band + y]
        row[0:width * 3] = rows_a[y]
        row[(width + gap) * 3:(width + gap + width) * 3] = rows_b[y]
        panel = bytearray(width * 3)
        for x in range(width):
            i = x * 3
            if mask[y][x]:
                panel[i:i + 3] = b'\xff\x00\x00'
            else:
                grey = (rows_a[y][i] + rows_a[y][i + 1] + rows_a[y][i + 2]) // 6
                panel[i:i + 3] = bytes((grey, grey, grey))
        row[(2 * (width + gap)) * 3:(2 * (width + gap) + width) * 3] = panel
    for index, label in enumerate(labels):
        draw_text(canvas, index * (width + gap) + 2, 2, label)
    return total_width, band + height, canvas


def view_pose(run, view):
    """(x, y, z, yaw) of the last hold row of a view in views.csv, or None."""
    rows = [r for r in run.views() if 125 * view + fc.VIEW_STEPS[0] <= fc.number(r.get('step'), -1) <= 125 * view + fc.VIEW_STEPS[1]]
    if not rows:
        return None
    last = rows[-1]
    values = [fc.number(last.get(k)) for k in ('x', 'y', 'z', 'camera_yaw')]
    return None if None in values else tuple(values)


def pose_problem(pose_a, pose_b, position_tolerance, yaw_tolerance):
    """None when the poses agree, else a sentence naming the difference."""
    if pose_a is None or pose_b is None:
        return 'no views.csv pose in ' + ('A' if pose_a is None else 'B')
    distance = math.dist(pose_a[:3], pose_b[:3])
    yaw = abs(pose_a[3] - pose_b[3]) % 360.0
    yaw = min(yaw, 360.0 - yaw)
    problems = []
    if distance > position_tolerance:
        problems.append(f'position differs by {distance:.1f} units (tolerance {position_tolerance:g})')
    if yaw > yaw_tolerance:
        problems.append(f'camera yaw differs by {yaw:.2f} degrees (tolerance {yaw_tolerance:g})')
    return '; '.join(problems) or None


SPEED_LINE = 'Native game speed:'          # game_startup.cpp, once per boot
ONE_TICK_TEXT = 'one logic tick per picture'  # ... with real-speed-off.txt; real speed says '30 logic ticks per second'


def run_speed(run):
    """(one_tick, evidence) of a run: True when its logic ran one tick a picture (real-speed-off.txt), False when
    it ran at real speed, None when neither log.txt nor play-frames.csv tells."""
    switch = None
    log = run.path / 'log.txt'
    if log.is_file():
        with log.open(encoding='utf-8', errors='replace') as source:
            for line in source:
                if SPEED_LINE in line:
                    switch = ONE_TICK_TEXT in line
                    break
    ticks = fc.column(run.frames, 'ticks')
    other = sum(1 for value in ticks if value != 1)
    if other:
        return False, f'{other} of {len(ticks)} pictures ran other than one logic tick (play-frames.csv ticks)'
    if switch is True:
        return True, 'log.txt: one logic tick per picture (real-speed-off.txt)'
    if switch is False:
        return False, 'log.txt: 30 logic ticks per second of real time (no real-speed-off.txt)'
    if ticks:
        return True, f'all {len(ticks)} pictures ran one logic tick (play-frames.csv; no game speed line in log.txt)'
    return None, 'no game speed line in log.txt and no ticks column in play-frames.csv: cannot tell'


def hold_ticks(run, view):
    """(pictures of the view's hold with more than one logic tick, pictures of the hold found in play-frames.csv)."""
    frames = {int(fc.number(r.get('frame'), -1)) for r in run.views()
              if 125 * view + fc.VIEW_STEPS[0] <= fc.number(r.get('step'), -1) <= 125 * view + fc.VIEW_STEPS[1]}
    ticks = [fc.number(r.get('ticks')) for r in run.frames if int(fc.number(r.get('frame'), -2)) in frames]
    ticks = [value for value in ticks if value is not None]
    return sum(1 for value in ticks if value > 1), len(ticks)


def speed_problem(speeds, runs, view):
    """None when both runs ran one tick a picture, else a sentence naming each run that did not."""
    problems = []
    for name, run, (one_tick, evidence) in zip('AB', runs, speeds):
        if one_tick is True:
            continue
        several, held = hold_ticks(run, view)
        hold = f'; view hold: {several} of {held} pictures with 2+ ticks' if held else ''
        problems.append(f'{name} {"ran at real speed" if one_tick is False else "speed unknown"} ({evidence}{hold})')
    if not problems:
        return None
    return 'not a valid pixel A/B without real-speed-off.txt (I-TEST-12): ' + '; '.join(problems)


def compare_run_views(run_a, run_b, out_dir=None, threshold=16, position_tolerance=10.0, yaw_tolerance=1.0,
                      pose_check=True, speed_check=True, allow_real_speed=False):
    """List of per-view result dicts (``status`` is ``compared`` or ``refused``).

    ``speed_check``: refuse views of runs that did not run one logic tick a picture (real-speed-off.txt);
    with ``allow_real_speed`` they are compared and carry ``remark`` instead."""
    results = []
    speeds = (run_speed(run_a), run_speed(run_b)) if speed_check else None
    for view in range(4):
        file_a, file_b = run_a.path / f'view-{view}.bmp', run_b.path / f'view-{view}.bmp'
        if not (file_a.is_file() and file_b.is_file()):
            continue
        result = {'view': view, 'status': 'compared'}
        reasons = []
        if pose_check:
            problem = pose_problem(view_pose(run_a, view), view_pose(run_b, view), position_tolerance, yaw_tolerance)
            if problem:
                reasons.append(problem)
        speed = speed_problem(speeds, (run_a, run_b), view) if speeds else None
        if speed and allow_real_speed:
            result['remark'] = speed
        elif speed:
            reasons.append(speed)
        if reasons:
            result.update(status='refused', reason='; '.join(reasons))
            results.append(result)
            continue
        wa, ha, rows_a = read_bmp(file_a)
        wb, hb, rows_b = read_bmp(file_b)
        if (wa, ha) != (wb, hb):
            result.update(status='refused', reason=f'picture sizes differ ({wa}x{ha} against {wb}x{hb})')
            results.append(result)
            continue
        differing, total, mae, box, mask = compare_pixels(rows_a, rows_b, threshold)
        result.update(percent_differing=100.0 * differing / total, differing=differing, pixels=total,
                      mean_abs_error=mae, bounding_box=box)
        if out_dir is not None:
            Path(out_dir).mkdir(parents=True, exist_ok=True)
            labels = [f'A {run_a.id[:8]} {run_a.build[:12]} VIEW {view}', f'B {run_b.id[:8]} {run_b.build[:12]} VIEW {view}',
                      f'DIFF {result["percent_differing"]:.2f} % OVER {threshold}' + (' NOT VALID: REAL SPEED' if 'remark' in result else '')]
            width, height, canvas = side_by_side(rows_a, rows_b, mask, labels)
            target = Path(out_dir) / f'view-{view}-diff.png'
            write_png(target, width, height, [bytes(r) for r in canvas])
            result['png'] = str(target)
        results.append(result)
    return results


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('run_a', type=Path)
    parser.add_argument('run_b', type=Path)
    parser.add_argument('--out', type=Path, help='folder for the side-by-side PNG files')
    parser.add_argument('--threshold', type=int, default=16)
    parser.add_argument('--position-tolerance', type=float, default=10.0)
    parser.add_argument('--yaw-tolerance', type=float, default=1.0)
    parser.add_argument('--no-pose-check', action='store_true')
    parser.add_argument('--real-speed', action='store_true',
                        help='compare runs not run with real-speed-off.txt anyway (every view marked NOT A VALID PIXEL A/B)')
    parser.add_argument('--json', action='store_true')
    args = parser.parse_args(argv)
    try:
        results = compare_run_views(fc.Run(args.run_a), fc.Run(args.run_b), args.out, args.threshold,
                                    args.position_tolerance, args.yaw_tolerance, not args.no_pose_check,
                                    allow_real_speed=args.real_speed)
    except (OSError, ViewError, fc.RunError) as error:
        print(f'forge_views_diff: {error}', file=sys.stderr)
        return 2
    if not results:
        print('forge_views_diff: no view-N.bmp in both runs', file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(results, indent=1))
    else:
        for r in results:
            if r['status'] == 'refused':
                print(f"view {r['view']}: REFUSED, {r['reason']}")
            else:
                print(f"view {r['view']}: {r['percent_differing']:.3f} % of pixels differ over {args.threshold} "
                      f"(mean error {r['mean_abs_error']:.2f}, box {r['bounding_box']})" + (f"  {r['png']}" if 'png' in r else '')
                      + (f"\n  NOT A VALID PIXEL A/B: {r['remark']}" if 'remark' in r else ''))
    return 3 if any(r['status'] == 'refused' for r in results) else 0


if __name__ == '__main__':
    sys.exit(main())
