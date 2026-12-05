#!/usr/bin/env python3
"""Synthetic forge.test run folders for the forge_* unit tests (no game data, no real runs).

``make_run`` writes the files the tools read (play-frames.csv, frames.csv, summary.csv, info.txt,
views.csv, play-events.csv, play-draw-owners.csv, ab.csv, view-N.bmp) with the column names of the
console build.  Segments describe the pictures: ``(phase, count, picture_ms, ...)``.
"""
import csv
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from forge_common import CLOCK  # noqa: E402

FRAME_COLUMNS = ('frame,stage,room,scenario,phase,scene_flags,logic_tick,ticks,buttons,pressed,stick_x,stick_y,x,y,z,yaw,'
                 'proc,item,draws,gx_taken,submit_tick,interval_ms,exec_ms,update_ms,paint_ms,draw_ms,close_ms,gpu_ms,'
                 'gpu_idle_ms,gpu_wait_ms,audio_ms').split(',')


def _value(spec, index, default):
    if spec is None:
        return default
    return spec(index) if callable(spec) else spec


def write_csv(path, columns, rows):
    with Path(path).open('w', newline='') as out:
        writer = csv.writer(out)
        writer.writerow(columns)
        writer.writerows(rows)


def make_run(folder, segments, case=1, stage='F_SP00', room=0, point=1, form='human', build='fixture',
             date='2026-12-01 10:00:00', load_s=9.0, rejected=0, degraded=0, linear_free_kb=5000, game_free_kb=8000,
             audio_underruns=0, flagged=(), extra_summary=None, extra_columns=None, views=False, owners=None,
             events=None, receipt=True, ab=None, first_tick=10_000_000_000, state='passed'):
    """Write a run folder and return its path.

    ``segments``: dicts with ``phase``, ``count``, ``ms`` (picture time: number, list or callable of the index),
    ``ticks`` (logic ticks per picture, default 1), ``flags`` (scene_flags), ``cols`` (column overrides:
    constants or callables of the index).  ``flagged``: frame numbers that get a diagnostic flag in frames.csv.
    ``views``: True, or a callable(view) -> (x, y, z, yaw).  ``owners``: callable(frame) -> list of (owner, draws, indices).  ``events``: rows for play-events.csv.
    """
    folder = Path(folder)
    folder.mkdir(parents=True, exist_ok=True)
    rows, frame, tick = [], 0, first_tick
    still_first = None
    pressed = {}
    for segment in segments:
        count = segment['count']
        for i in range(count):
            frame += 1
            ms = _value(segment.get('ms'), i, 40.0)
            if isinstance(ms, (list, tuple)):
                ms = ms[i % len(ms)]
            ticks = _value(segment.get('ticks'), i, 1)
            if isinstance(ticks, (list, tuple)):
                ticks = ticks[i % len(ticks)]
            tick += round(ms * CLOCK / 1000.0)
            execute = ms * 0.9
            row = {'frame': frame, 'stage': stage, 'room': room, 'scenario': case, 'phase': segment['phase'],
                   'scene_flags': segment.get('flags', 0), 'logic_tick': frame, 'ticks': ticks, 'buttons': '00000000',
                   'pressed': '00000000', 'stick_x': 0, 'stick_y': 0, 'x': 0, 'y': 0, 'z': 0, 'yaw': 0, 'proc': 3,
                   'item': 255, 'draws': 100, 'gx_taken': 0, 'submit_tick': tick, 'interval_ms': round(ms, 3),
                   'exec_ms': round(execute, 3), 'update_ms': round(execute * 0.3, 3), 'paint_ms': round(execute * 0.5, 3),
                   'draw_ms': round(execute * 0.1, 3), 'close_ms': 0.0, 'gpu_ms': round(ms * 0.5, 3),
                   'gpu_idle_ms': round(ms * 0.5, 3), 'gpu_wait_ms': round(ms * 0.05, 3), 'audio_ms': 1.0}
            for name, spec in (segment.get('cols') or {}).items():
                row[name] = _value(spec, i, row.get(name, 0))
            if segment['phase'] == 'still' and still_first is None:
                still_first = frame
            rows.append(row)
    columns = FRAME_COLUMNS + list(extra_columns or [])
    write_csv(folder / 'play-frames.csv', columns, [[r.get(c, 0) for c in columns] for r in rows])
    flagged = set(flagged)
    write_csv(folder / 'frames.csv', ['frame', 'flags'], [[r['frame'], 1 if r['frame'] in flagged else 0] for r in rows])
    summary = {'zone': case, 'stage': stage, 'room': room, 'point': point, 'form': form, 'status': 'ok',
               'load_s': load_s, 'frames': len(rows), 'fps': 25.0, 'rejected': rejected, 'degraded': degraded,
               'linear_free_kb': linear_free_kb, 'game_free_kb': game_free_kb}
    summary.update(extra_summary or {})
    write_csv(folder / 'summary.csv', list(summary), [list(summary.values())])
    (folder / 'info.txt').write_text(
        f'DuskLight fixture\nbuild={build}\ndate={date}\naudio_underruns={audio_underruns}\n'
        f'linear_free_lowest={int(linear_free_kb * 1024)}\n[state]\nheap_game=size 1 free {int(game_free_kb * 1024)} largest 1\n')
    if views and still_first is not None:
        pose = views if callable(views) else (lambda view: (100.0, 5.0, 200.0, 10.0 * view))
        write_csv(folder / 'views.csv', 'frame step x y z camera_yaw'.split(),
                  [[still_first + step, step, *pose(step // 125)] for step in range(0, 500, 4)])
    if owners:
        write_csv(folder / 'play-draw-owners.csv', 'frame rank owner draws indices weather_draws caster_indices'.split(),
                  [[r['frame'], rank + 1, o, d, ix, 0, 0] for r in rows for rank, (o, d, ix) in enumerate(owners(r['frame']))])
    if events is not None:
        write_csv(folder / 'play-events.csv', 'frame logic_tick system_tick event id code detail x y z call_ms'.split(), events)
    if ab is not None:
        header = ('case,stage,room,phase,switch,block,state,first_frame,last_frame,pictures,seconds,mean_ms,p95_ms,exec_ms,'
                  'update_ms,paint_ms,draw_ms,gpu_ms,gpu_wait_ms,draws,ticks,x,y,z,yaw').split(',')
        write_csv(folder / 'ab.csv', header, [[row.get(c, 0) for c in header] for row in ab])
    if receipt:
        files = {p.name: {'sha256': hashlib.sha256(p.read_bytes()).hexdigest(), 'bytes': p.stat().st_size}
                 for p in folder.iterdir() if p.is_file() and p.name != 'receipt.json'}
        (folder / 'receipt.json').write_text(json.dumps({'run': folder.name, 'state': state, 'files': files}))
    return folder


def write_bmp(path, width, height, pixel, bottom_up=True):
    """24-bit BMP; ``pixel(x, y)`` returns (r, g, b) with y = 0 at the top of the picture."""
    pad = (4 - width * 3 % 4) % 4
    rows = []
    for y in range(height):
        line = b''.join(bytes(reversed(pixel(x, y))) for x in range(width)) + b'\0' * pad
        rows.append(line)
    if bottom_up:
        rows.reverse()
    data = b''.join(rows)
    header = struct.pack('<2sIHHI', b'BM', 54 + len(data), 0, 0, 54)
    info = struct.pack('<IiiHHIIiiII', 40, width, height if bottom_up else -height, 1, 24, 0, len(data), 2835, 2835, 0, 0)
    Path(path).write_bytes(header + info + data)


def read_png_size(path):
    """(width, height) of a PNG written by the tools, after checking signature and CRCs."""
    data = Path(path).read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    position, size = 8, None
    while position < len(data):
        length, kind = struct.unpack('>I4s', data[position:position + 8])
        body = data[position + 8:position + 8 + length]
        crc = struct.unpack('>I', data[position + 8 + length:position + 12 + length])[0]
        assert zlib.crc32(kind + body) == crc
        if kind == b'IHDR':
            size = struct.unpack('>II', body[:8])
        position += 12 + length
    return size
