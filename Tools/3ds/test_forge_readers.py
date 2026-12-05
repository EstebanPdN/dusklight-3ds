#!/usr/bin/env python3
"""Property test of the CSV contract between the console's writers and the Mac readers (I-TEST-14).

The contract (forge_common.py, the harness brief): readers find columns by name and tolerate
missing ones; writers only append columns. Checked here on synthetic run folders
(forge_fixture.py) with every Mac reader of Tools/3ds:

1. Order: the columns of every CSV file shuffled (fixed seeds): every tool's output is
   byte-identical to the output on the written order.
2. Appended unknown columns (fixed seeds): every tool's output is byte-identical.
3. Missing columns: every column of every CSV file dropped in turn (exhaustive): no tool raises
   an unhandled exception (it may report the column, give a shorter result or exit 2). The protocol
   export (report_forge_situations.report, a library call) may stop with its MissingColumn naming
   a column it cannot do without (P48); any other exception is a counterexample.
4. Writers append: the harness's summary.csv and play-frames.csv columns come after the
   written ones in the console source; where this checkout sits beside the forge store and the
   forge.test runs, the trace writer keeps the old header as its prefix and every recorded
   play-frames.csv header starts with the fixture's columns.

A reader that breaks a rule prints ``COUNTEREXAMPLE ... seed=``; a documented one prints ``KNOWN``.
Negative controls: a planted reader that looks a column up by position must fail rule 1, and the
protocol export with its column reads made strict again (``row[name]``, before P48) must fail rule 3.

    python3 -I Tools/3ds/test_forge_readers.py
"""
import contextlib
import csv
import hashlib
import io
import json
import random
import re
import shutil
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc  # noqa: E402
import forge_ab  # noqa: E402
import forge_cadence  # noqa: E402
import forge_evaluate  # noqa: E402
import forge_latency  # noqa: E402
import forge_noise  # noqa: E402
import forge_report  # noqa: E402
import forge_triage  # noqa: E402
import forge_views_diff  # noqa: E402
import report_forge_situations  # noqa: E402
from forge_fixture import FRAME_COLUMNS, make_run, write_bmp  # noqa: E402

ROOT = Path(__file__).resolve().parents[2]
MS = fc.CLOCK / 1000.0
START = 10_000_000_000
CSV_FILES = ('play-frames.csv', 'frames.csv', 'summary.csv', 'views.csv', 'play-draw-owners.csv', 'play-events.csv', 'ab.csv')


def segments(rnd):
    phases = (('idle', 40), ('camera', 50), ('walk', 70), ('action', 50), ('target', 60), ('items', 40), ('still', 520), ('menu', 50))
    out = []
    for phase, count in phases:
        base = rnd.choice([33.4, 40.0, 50.1])
        out.append({'phase': phase, 'count': count, 'ms': lambda i, b=base: b + (i * 7919 % 13) - 6 + (60 if i % 37 == 0 else 0),
                    'ticks': lambda i: 1 + (i % 3 == 0), 'flags': 8 if phase == 'menu' else 0,
                    'cols': {'yaw': lambda i: (i * 97) % 65536, 'proc': lambda i: 3 + i % 4, 'item': lambda i: 255 - i % 2,
                             'draws': lambda i: 100 + i % 17}})
    return out


def events():
    def event(frame, ms, kind, code, detail=0):
        return [frame, frame, int(START + ms * MS), kind, 0 if kind == 'pad_change' else 46, code, detail, 0, 0, 0, 0]
    return [event(100, 4000.0, 'pad_change', 0x100, 0x100), event(102, 4065.0, 'player_action', 14, 255),
            event(160, 6400.0, 'pad_change', 0x1, 0x1), event(161, 6440.0, 'player_action', 15, 255)]


AB = [{'case': 1, 'stage': 'F_SP00', 'room': 0, 'phase': 'still', 'switch': 'shadow', 'block': b, 'state': b % 2,
       'first_frame': 400 + 60 * b, 'last_frame': 459 + 60 * b, 'pictures': 58, 'seconds': 2.4, 'mean_ms': 40.0 + b % 2,
       'p95_ms': 45.0, 'exec_ms': 30.0, 'update_ms': 8.0, 'paint_ms': 15.0, 'draw_ms': 3.0, 'gpu_ms': 20.0,
       'gpu_wait_ms': 2.0, 'draws': 120 - b % 2, 'ticks': 70, 'x': 1.0, 'y': 2.0, 'z': 3.0, 'yaw': 45.0} for b in range(3)]


def seal(folder):
    """receipt.json as forge.test writes it (with the fields report_forge_situations reads)."""
    files = {p.name: {'sha256': hashlib.sha256(p.read_bytes()).hexdigest(), 'bytes': p.stat().st_size}
             for p in folder.iterdir() if p.is_file() and p.name != 'receipt.json'}
    (folder / 'receipt.json').write_text(json.dumps({'run': folder.name, 'state': 'passed', 'files': files,
                                                     'cia_sha256': 'cia', 'source_sha256': 'source'}))


def base_runs(root, seed):
    rnd = random.Random(seed)
    runs = []
    for name, shift in (('run-a', 0.0), ('run-b', 1.5)):
        folder = root / name
        segs = segments(rnd)
        for s in segs:
            s['ms'] = (lambda f, d: (lambda i: f(i) + d))(s['ms'], shift)
        make_run(folder, segs, views=True, owners=lambda frame: [(254, 40, 9000 + frame % 7), (733, 30, 15000)],
                 events=events(), ab=AB, extra_summary={c: '1' for c in fc.COVERAGE_COLUMNS})
        for view in range(4):
            write_bmp(folder / f'view-{view}.bmp', 6, 4, lambda x, y, v=view: (10 * v + x, 20 + y, 30))
        seal(folder)
        runs.append(folder)
    return runs


def read(path):
    with path.open(newline='') as source:
        rows = list(csv.reader(source))
    return rows[0], rows[1:]


def write(path, header, rows):
    with path.open('w', newline='') as out:
        w = csv.writer(out)
        w.writerow(header)
        w.writerows(rows)


def reorder(path, rnd):
    header, rows = read(path)
    order = list(range(len(header)))
    rnd.shuffle(order)
    write(path, [header[i] for i in order], [[r[i] if i < len(r) else '' for i in order] for r in rows])


def append_unknown(path, rnd):
    header, rows = read(path)
    extra = [f'zz_unknown_{rnd.randrange(10**6)}' for _ in range(rnd.randint(1, 3))]
    write(path, header + extra, [r + [rnd.choice(['7', '-1.5', 'text', '']) for _ in extra] for r in rows])


def drop(path, column):
    header, rows = read(path)
    keep = [i for i, name in enumerate(header) if name != column]
    write(path, [header[i] for i in keep], [[r[i] for i in keep if i < len(r)] for r in rows])


def invoke(main, argv):
    out, err = io.StringIO(), io.StringIO()
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            status = main(argv)
    except SystemExit as stop:
        status = stop.code
    return status, out.getvalue()


def situations_export(folder):
    """(status, text): 2 and the message when the export stops on a column it cannot do without."""
    try:
        return 0, repr(list(report_forge_situations.report(folder, 'label', player_states=True)))
    except report_forge_situations.MissingColumn as error:
        return 2, f'MissingColumn: {error}'


def outputs(root):
    """Every reader's output on the two runs under root, with root's path removed."""
    a, b = root / 'run-a', root / 'run-b'
    work = root / 'out'
    work.mkdir(exist_ok=True)
    results = {}
    calls = {
        'forge_evaluate': lambda: invoke(forge_evaluate.main, ['--json', str(a), str(b)]),
        'forge_triage': lambda: invoke(forge_triage.main, ['--json', str(a), str(b)]),
        'forge_cadence': lambda: invoke(forge_cadence.main, ['--json', str(a)]),
        'forge_latency': lambda: invoke(forge_latency.main, ['--json', str(a)]),
        'forge_noise': lambda: invoke(forge_noise.main, ['--json', str(a), str(b)]),
        'forge_ab': lambda: invoke(forge_ab.main, [str(a), str(b), '--json', '--no-noise-model']),
        'forge_ab --blocks': lambda: invoke(forge_ab.main, ['--blocks', str(a), '--json', '--no-noise-model']),
        # --real-speed: the fixture runs carry 2-tick pictures, and the pixel comparison is read here too.
        'forge_views_diff': lambda: invoke(forge_views_diff.main, [str(a), str(b), '--json', '--real-speed']),
        'forge_report': lambda: (invoke(forge_report.main, [str(a), str(b), '--out', str(work / 'r.html'),
                                                             '--json', str(work / 'r.json'), '--csv', str(work / 'r.csv')])[0],
                                 (work / 'r.json').read_text() + (work / 'r.csv').read_text()
                                 if (work / 'r.json').is_file() else ''),
        'report_forge_situations': lambda: situations_export(a),
    }
    for name, call in calls.items():
        try:
            status, text = call()
            results[name] = (status, text.replace(str(root), '<ROOT>'))
        except Exception as error:  # noqa: BLE001 - an unhandled exception is what rule 3 looks for
            results[name] = ('exception', f'{type(error).__name__}: {error}')
    return results


def variant(base, root, change, seed):
    shutil.copytree(base, root)
    rnd = random.Random(seed)
    for run in ('run-a', 'run-b'):
        change(root / run, rnd)
        seal(root / run)
    return root


def writers():
    """Rule 4: columns are only appended."""
    problems, notes = [], []
    console = (ROOT / 'Source/platforms/3ds/runtime/dev_console.cpp').read_text()
    head = console[console.index('void summaryHeader(){'):]
    head = head[:head.index('\n}\n')]
    order = ['"zone,stage,room,point,form,status,load_s,frames,', 'std::fprintf(file,",%s_ms",phases[p].name);',
             'std::fprintf(file,",gpu_busy_ms,gpu_idle_ms");', 'if(harnessBuilt)std::fputs(",coverage,', "std::fputc('\\n',file);"]
    at = 0
    for needle in order:
        where = head.find(needle, at)
        if where < 0:
            problems.append(f'summary.csv header: {needle!r} missing or not in the appended order')
            break
        at = where
    telemetry = (ROOT / 'Source/platforms/3ds/runtime/frame_telemetry.hpp').read_text()
    names = re.search(r'harnessColumnNames=\s*((?:"[^"]*"\s*)+);', telemetry)
    fmt = re.search(r'return std::snprintf\(out,capacity,"([^"]*)"', telemetry)
    if not names or not fmt:
        problems.append('frame_telemetry.hpp: harness columns or their format not found')
    else:
        columns = ''.join(re.findall(r'"([^"]*)"', names.group(1))).split(',')
        fields = fmt.group(1)
        if not fields.startswith(',') or fields.count('%') != len(columns):
            problems.append(f'harness columns: {len(columns)} names, format with {fields.count("%")} fields '
                            f'(must start with a comma: appended)')
        if set(columns) & set(FRAME_COLUMNS):
            problems.append('harness columns reuse a written play-frames.csv name')
        notes.append(f'{len(columns)} harness play-frames.csv columns appended')
    project = ROOT
    for _ in range(8):
        if (project / 'TOOLS/FORGE STORE').is_dir():
            break
        project = project.parent
    trace = project / 'TOOLS/FORGE STORE/tools/forge-test/ports/dusklight_trace.inc'
    original = trace.with_name('dusklight_trace.inc.orig')
    if trace.is_file() and original.is_file():
        header = re.search(r'std::fputs\("(frame,[^"]*)"', trace.read_text())
        old = re.search(r'std::fputs\("(frame,[^"]*?)\\n"', original.read_text())
        if not header or not old or header.group(1) != old.group(1) or header.group(1).split(',') != FRAME_COLUMNS:
            problems.append('dusklight_trace.inc: the play-frames.csv header is not the old one with columns appended')
        else:
            notes.append('forge trace writer: old header kept as the prefix')
    runs = Path.home() / 'Library/Application Support/forge.test/runs'
    if runs.is_dir():
        headers = {}
        for path in runs.glob('*/play-frames.csv'):
            with path.open(newline='') as source:
                first = source.readline().strip().split(',')
            headers.setdefault(tuple(first), 0)
            headers[tuple(first)] += 1
        bad = [h for h in headers if list(h[:len(FRAME_COLUMNS)]) != FRAME_COLUMNS]
        if bad:
            problems.append(f'{sum(headers[h] for h in bad)} recorded play-frames.csv headers do not start with the fixture columns')
        notes.append(f'{sum(headers.values())} recorded play-frames.csv files, {len(headers)} header(s)')
    return problems, notes


def main(argv=None):
    seeds = int((argv or sys.argv[1:] or ['6'])[0])
    problems, known = [], []
    cases = 0
    with tempfile.TemporaryDirectory(prefix='forge-readers-') as temp:
        temp = Path(temp)
        base = temp / 'base'
        base_runs(base, 1)
        reference = outputs(base)
        for name, (status, text) in reference.items():
            if status == 'exception' or not text.strip():
                problems.append(f'{name} gives no output on the written order ({text[:160]}) seed=1')
        # Rules 1 and 2.
        for seed in range(1, seeds + 1):
            for rule, change in (('shuffled columns', lambda folder, rnd: [reorder(folder / f, rnd) for f in CSV_FILES if (folder / f).is_file()]),
                                 ('appended unknown columns', lambda folder, rnd: [append_unknown(folder / f, rnd) for f in CSV_FILES if (folder / f).is_file()])):
                root = variant(base, temp / f'{rule[:4]}-{seed}', change, seed)
                got = outputs(root)
                for name, result in got.items():
                    cases += 1
                    if result != reference[name]:
                        problems.append(f'{name}: {rule} change the output ({str(result[1])[:120]}) seed={seed}')
                shutil.rmtree(root)
        # Rule 3: every column of every file dropped, one at a time.
        drops = stopped = 0
        for file in CSV_FILES:
            header, _ = read(base / 'run-a' / file)
            for column in header:
                root = variant(base, temp / 'drop', lambda folder, rnd, f=file, c=column: drop(folder / f, c), 0)
                got = outputs(root)
                drops += 1
                for name, (status, text) in got.items():
                    cases += 1
                    if status == 'exception':
                        problems.append(f'{name}: {file} without {column!r} raises {text[:100]} seed=0')
                    elif name == 'report_forge_situations' and status == 2:
                        stopped += 1
                        if repr(column) not in text:
                            problems.append(f'{name}: {file} without {column!r} stops without naming it ({text[:100]}) seed=0')
                shutil.rmtree(root)
        # Negative control (P48): the export's optional reads made strict and its required-column check
        # dropped, as before P48, raise an unhandled KeyError on a dropped column.
        saved = report_forge_situations.value, report_forge_situations.need
        report_forge_situations.value = lambda row, column, default='?': row[column]
        report_forge_situations.need = lambda *args, **kwargs: None
        try:
            raised = 0
            for file, column in (('play-frames.csv', 'yaw'), ('play-frames.csv', 'submit_tick'), ('summary.csv', 'status')):
                root = variant(base, temp / 'strict', lambda folder, rnd, f=file, c=column: drop(folder / f, c), 0)
                try:
                    situations_export(root / 'run-a')
                except KeyError:
                    raised += 1
                shutil.rmtree(root)
        finally:
            report_forge_situations.value, report_forge_situations.need = saved
        if raised != 3:
            problems.append(f'negative control: the strict export raised on {raised} of 3 dropped columns seed=0')
        # Negative control: a reader that takes the 22nd column by position (interval_ms when written).
        def by_position(folder):
            header, rows = read(folder / 'play-frames.csv')
            return [r[21] for r in rows]
        control = variant(base, temp / 'control', lambda folder, rnd: reorder(folder / 'play-frames.csv', rnd), 3)
        if by_position(control / 'run-a') == by_position(base / 'run-a'):
            problems.append('negative control: a positional reader was not caught by shuffled columns seed=3')
        write_problems, notes = writers()
        problems += [p + ' seed=0' for p in write_problems]
    for line in problems[:20]:
        print('COUNTEREXAMPLE', line)
    by_reader = {}
    for line in known:
        by_reader.setdefault(line.split(':')[0], []).append(line)
    for reader, lines in by_reader.items():
        columns = sorted({re.search(r"without '([^']*)'", l).group(1) for l in lines})
        print(f'KNOWN {reader}: a missing column ends the export with an unhandled exception ({len(lines)} of {drops} drops: '
              f'{", ".join(columns)}) seed=0')
    print('writers: ' + '; '.join(notes))
    print(f'report_forge_situations: {stopped} of {drops} drops stop with MissingColumn naming the column, the others export; '
          f'negative control (strict reads, before P48) raised KeyError on {raised} of 3')
    print(f'forge readers: {len(reference)} readers, {seeds} seeds x (shuffled, appended) + {drops} dropped columns = {cases} runs; '
          f'{len(known)} known, {len(problems)} counterexamples')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
