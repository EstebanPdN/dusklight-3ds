#!/usr/bin/env python3
"""Every write of the native log and of the GPU guard's session record is at a judged site (I-LOAD-10).

CL Alpha 11: "the log and the guard's heartbeat are written by the
low-priority SD writer, never on the game thread except on fatal paths". The
writer thread (main.cpp sdWriterMain) runs flushNativeLog when
flushNativeLogPeriodic asks for it and gpuCanaryWriteSessionRecord when
gpuCanaryFrameEnd kicks it. Each SD write costs tens of milliseconds on the
console, so one made by the game thread in ordinary play is a stall.

The gate lists every call that writes the log (flushNativeLog(),
durableLogAppend(sdLog, ...)) or the session record (the heartbeat:
gpuCanaryWriteSessionRecord(), durableSlotWrite(sessionSlot, ...),
finalSessionWrite(...)) in Source/platforms/3ds (tests excluded) and matches
it with Tools/3ds/sd_writer_sites_judged.tsv: file, line regex (optionally
`<line regex> @after <regex>`, searched in the three code lines before the
site, for sites whose line alone is the same), category, reason. Every site
must match exactly one judgement. The category says when the site runs:

  inner           inside flushNativeLog, finalSessionWrite or gpuCanaryWriteSessionRecord: as its callers
  writer          on the SD writer thread
  refused-writer  on the caller's thread only when the writer thread was refused
  fatal           a fatal error, an exception, abort/exit or a GPU hang: the process ends next
  shutdown        after the game loop has ended
  boot            before the game loop starts
  test            the automatic test (START+SELECT) between zones or at its end, not ordinary play
  dump            a dump the player asked for (L+R+A), which stops the game anyway
  diagnostics     only with diagnostics.txt (detailed diagnostics) or a DUSK_GAME_DIAGNOSTICS block

Any other category (`play`: ordinary play on the game thread) fails, as does
an unjudged site or a judgement that matches no site.

What it does not check: the callers of the functions that contain a site
(that `beginZone` runs only in the test, that `fatal` ends the process);
those are in the reasons, by reading.

  python3 -I Tools/3ds/check_sd_writer_sites.py
"""
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
TREE = ROOT / 'Source/platforms/3ds'
JUDGED = ROOT / 'Tools/3ds/sd_writer_sites_judged.tsv'
ALLOWED = {'inner', 'writer', 'refused-writer', 'fatal', 'shutdown', 'boot', 'test', 'dump', 'diagnostics'}
WRITES = [
    re.compile(r'\bflushNativeLog\s*\(\s*\)'),
    re.compile(r'\bdurableLogAppend\s*\(\s*sdLog\b'),
    re.compile(r'\bgpuCanaryWriteSessionRecord\s*\(\s*\)'),
    re.compile(r'\bdurableSlotWrite\s*\(\s*sessionSlot\b'),
    re.compile(r'\bfinalSessionWrite\s*\('),
]
# A definition or declaration of one of the functions above, not a call.
DEFINITION = re.compile(r'^\s*(?:\[\[noreturn\]\]\s*)?(?:void|bool)\s+(?:dusk::native::)?'
                        r'(?:flushNativeLog|gpuCanaryWriteSessionRecord|finalSessionWrite)\s*\([^)]*\)\s*[;{]')


def code_lines(path):
    text = path.read_text(errors='replace')
    text = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), text, flags=re.S)
    return [re.sub(r'//.*$', '', line) for line in text.splitlines()]


def sites(tree=TREE, root=ROOT):
    found = []
    for path in sorted(tree.rglob('*')):
        if path.suffix not in ('.cpp', '.hpp', '.h', '.inc', '.c') or not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if '/tests/' in rel:
            continue
        lines = code_lines(path)
        for number, line in enumerate(lines, 1):
            calls = sum(len(p.findall(line)) for p in WRITES)
            if not calls:
                continue
            if DEFINITION.match(line):
                # Only what the body on the same line calls is a site.
                body = line.split('{', 1)[1] if '{' in line else ''
                if not any(p.search(body) for p in WRITES):
                    continue
            before = '\n'.join(l.strip() for l in lines[max(0, number - 4):number - 1])
            found.append((rel, number, line.strip(), before))
    return found


def load_judged(path=JUDGED):
    judged = []
    for number, line in enumerate(path.read_text().splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        fields = line.split('\t')
        if len(fields) != 4:
            raise SystemExit(f'{path.name}:{number}: expected file<TAB>line regex<TAB>category<TAB>reason')
        line_regex, _, after = fields[1].partition(' @after ')
        judged.append({'file': fields[0], 'regex': re.compile(line_regex), 'after': re.compile(after) if after else None,
                       'pattern': fields[1], 'category': fields[2], 'reason': fields[3], 'hits': 0})
    return judged


def check(found, judged):
    failures, categories = [], {}
    for rel, number, line, before in found:
        matches = [j for j in judged if j['file'] == rel and j['regex'].search(line)
                   and (j['after'] is None or j['after'].search(before))]
        if not matches:
            failures.append(f'COUNTEREXAMPLE unjudged log or session-record write {rel}:{number}: {line}')
        if len(matches) > 1:
            failures.append(f'AMBIGUOUS {len(matches)} judgements match {rel}:{number}: {line}')
        for j in matches:
            j['hits'] += 1
            categories[j['category']] = categories.get(j['category'], 0) + 1
            if j['category'] not in ALLOWED:
                failures.append(f'COUNTEREXAMPLE {j["category"]} write on the game thread {rel}:{number}: {line}')
    for j in judged:
        if not j['hits']:
            failures.append(f'STALE judgement matches no site: {j["file"]} {j["pattern"]}')
    return failures, categories


def main():
    found = sites()
    judged = load_judged()
    failures, categories = check(found, judged)
    for line in failures:
        print(line)
    spread = ', '.join(f'{k} {categories[k]}' for k in sorted(categories))
    print(f'sd writer sites: {"FAIL" if failures else "pass"}: {len(found)} write sites, {len(judged)} judgements '
          f'({spread}), 0 allowed in ordinary play on the game thread')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
