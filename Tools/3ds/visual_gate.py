#!/usr/bin/env python3
"""Visual gate for performance changes (owner's rule, 2026-12-09: the picture keeps at least 95 %).

  visual_gate.py same RUN_BASE RUN_CHANGED [--tolerance 12]
      Compares the views a forge.test run saved (case-NNN-view-K.bmp, top-screen.bmp) with the
      same files of another run of the same zone and route (real speed off, same seed). Prints,
      per picture, the share of pixels whose largest channel difference is <= tolerance, and the
      mean similarity (100 - mean absolute difference in %). The gate is the lowest share >= 95 %.
  visual_gate.py sheet STAGE OUT.html [RUN ...] [--refs 6]
      A self-contained page: GameCube reference captures of STAGE (references/*/Description.md
      rows naming it, e.g. D_MN11 or D_MN11/6) beside the runs' views, for the side-by-side look
      that changes of the picture need.

Only the standard library and macOS `sips` (JPEG/BMP to PNG) are used.
"""
import base64, re, struct, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
REFS = ROOT.parent.parent / 'references' if not (ROOT / 'references').exists() else ROOT / 'references'
if not REFS.exists():
    REFS = Path('/Users/estebanpdn/Downloads/PROJECTOS/01 GAMES/3DS/PROJECTS/DUSKLIGHT/references')


def read_bmp(path):
    data = Path(path).read_bytes()
    if data[:2] != b'BM':
        raise ValueError(f'{path}: not a BMP')
    offset = struct.unpack_from('<I', data, 10)[0]
    width, height = struct.unpack_from('<ii', data, 18)
    bpp = struct.unpack_from('<H', data, 28)[0]
    if bpp not in (24, 32):
        raise ValueError(f'{path}: {bpp} bits a pixel')
    step = bpp // 8
    row = (width * step + 3) & ~3
    flip = height > 0
    height = abs(height)
    pixels = bytearray(width * height * 3)
    for y in range(height):
        src = offset + (height - 1 - y if flip else y) * row
        line = data[src:src + width * step]
        out = y * width * 3
        if step == 3:
            pixels[out:out + width * 3] = line
        else:
            for x in range(width):
                pixels[out + x * 3:out + x * 3 + 3] = line[x * 4:x * 4 + 3]
    return width, height, bytes(pixels)


def compare(a, b, tolerance):
    wa, ha, pa = read_bmp(a)
    wb, hb, pb = read_bmp(b)
    if (wa, ha) != (wb, hb):
        return None
    same = 0
    total_diff = 0
    n = wa * ha
    for i in range(0, n * 3, 3):
        d0 = abs(pa[i] - pb[i]); d1 = abs(pa[i + 1] - pb[i + 1]); d2 = abs(pa[i + 2] - pb[i + 2])
        m = d0 if d0 > d1 else d1
        if d2 > m:
            m = d2
        if m <= tolerance:
            same += 1
        total_diff += d0 + d1 + d2
    return 100.0 * same / n, 100.0 - 100.0 * total_diff / (n * 3 * 255)


def views(run):
    run = Path(run)
    return sorted(p.name for p in run.glob('case-*-view-*.bmp')) + (['top-screen.bmp'] if (run / 'top-screen.bmp').exists() else [])


def same(base, changed, tolerance):
    names = views(base)
    other = views(changed)
    if not names:
        sys.exit('baseline has no view pictures')
    if names != other:
        missing = sorted(set(names) - set(other))
        extra = sorted(set(other) - set(names))
        print(f'visual gate FAIL: missing views {missing}, extra views {extra}')
        return False
    worst = 100.0
    for name in names:
        r = compare(Path(base) / name, Path(changed) / name, tolerance)
        if r is None:
            print(f'{name:24} sizes differ')
            worst = 0.0
            continue
        worst = min(worst, r[0])
        print(f'{name:24} same pixels {r[0]:6.2f} %   similarity {r[1]:6.2f} %')
    verdict = 'PASS' if worst >= 95.0 else 'FAIL'
    print(f'visual gate (>= 95 % same pixels, tolerance {tolerance}): lowest {worst:.2f} % -> {verdict}')
    return worst >= 95.0


def reference_shots(stage, count):
    want = stage.split('/')
    shots = []
    for desc in sorted(REFS.glob('*/Description.md')):
        for line in desc.read_text(errors='replace').splitlines():
            if not line.startswith('|') or want[0] not in line:
                continue
            if len(want) > 1 and f'{want[0]}/{want[1]}' not in line:
                continue
            m = re.findall(r'\[(\d{4})\]\(screenshots/(\d{4})\.jpg\)', line)
            if len(m) >= 2:
                a, b = int(m[0][0]), int(m[1][0])
                shots.append((desc.parent, a, b, line))
            elif len(m) == 1:
                shots.append((desc.parent, int(m[0][0]), int(m[0][0]), line))
    picked = []
    for folder, a, b, _ in shots:
        span = max(1, b - a)
        for k in range(count):
            n = a + span * k // max(1, count - 1) if count > 1 else a
            path = folder / 'screenshots' / f'{n:04d}.jpg'
            if path.exists() and path not in picked:
                picked.append(path)
    return picked[:count * 3], shots


def png_b64(path):
    with tempfile.TemporaryDirectory() as tmp:
        out = Path(tmp) / 'x.png'
        subprocess.run(['sips', '-s', 'format', 'png', str(path), '--out', str(out)], capture_output=True, check=True)
        return base64.b64encode(out.read_bytes()).decode()


def sheet(stage, out, runs, count):
    picked, rows = reference_shots(stage, count)
    parts = [f'<!doctype html><meta charset="utf-8"><title>{stage} visual check</title>',
             '<style>body{font:14px system-ui;background:#111;color:#ddd;margin:16px}img{width:400px;margin:4px;border:1px solid #333}'
             'h2{font-size:16px;margin:18px 4px 6px}.n{font-size:12px;color:#999;margin:0 4px}</style>',
             f'<h1 style="font-size:18px">{stage}: GameCube references and DuskLight views</h1>']
    parts.append(f'<h2>GameCube references ({len(picked)} of the rows naming {stage})</h2><div>')
    for p in picked:
        parts.append(f'<img title="{p.parent.parent.name}/{p.name}" src="data:image/png;base64,{png_b64(p)}">')
    parts.append('</div>')
    if not picked:
        parts.append('<p class="n">No reference row names this stage.</p>')
    for run in runs:
        run = Path(run)
        parts.append(f'<h2>Run {run.name[:8]}</h2><div>')
        for name in views(run):
            parts.append(f'<img title="{name}" src="data:image/png;base64,{png_b64(run / name)}">')
        parts.append('</div>')
    Path(out).write_text('\n'.join(parts))
    print(f'{out}: {len(picked)} reference captures, {len(runs)} runs')


if __name__ == '__main__':
    a = sys.argv[1:]
    tol = int(a[a.index('--tolerance') + 1]) if '--tolerance' in a else 12
    cnt = int(a[a.index('--refs') + 1]) if '--refs' in a else 6
    a = [x for i, x in enumerate(a) if x not in ('--tolerance', '--refs') and (i == 0 or a[i - 1] not in ('--tolerance', '--refs'))]
    if len(a) >= 3 and a[0] == 'same':
        sys.exit(0 if same(a[1], a[2], tol) else 1)
    elif len(a) >= 3 and a[0] == 'sheet':
        sheet(a[1], a[2], a[3:], cnt)
    else:
        sys.exit(__doc__)
