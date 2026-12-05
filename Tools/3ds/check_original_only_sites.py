#!/usr/bin/env python3
"""Original game code that the 3DS build drops is judged site by site (I-BUILD-3).

The 3DS build defines TARGET_PC=1 (it shares the desktop port's game code), so
`IF_NOT_DUSK(...)`, `DUSK_IF_ELSE(dusk, orig)` and `#if !TARGET_PC` blocks
drop the GameCube original there too. Where the desktop replacement is itself
left out of the 3DS build (desktop-only, `!defined(DUSK_TARGET_3DS)`), the
3DS build ran neither: the minimap alpha, the options index, the letters
menu, the explanation window, the item box and the name-entry cursor of
Alpha 4-5 (now `DUSK_ORIGINAL_ONLY` or `|| defined(DUSK_TARGET_3DS)`).

The gate finds every such site in Source/ (tests excluded) and decides with
the preprocessor itself, under the 3DS build's definitions (TARGET_PC=1,
DUSK_TARGET_3DS=1, PARTIAL_DEBUG=1, AVOID_UB=1, VERSION=0, global.h), which
branch of each `#if` group is compiled on 3DS:

  runs      the branch with the original code is compiled on 3DS: nothing lost;
  replaced  another branch is compiled on 3DS and it holds no 3DS exclusion
            (`!defined(DUSK_TARGET_3DS)`, `#ifndef DUSK_TARGET_3DS`);
  dropped   no branch is compiled on 3DS, or the compiled one excludes 3DS
            again, and every IF_NOT_DUSK / DUSK_IF_ELSE use.

A dropped site needs a verdict in Tools/3ds/original_only_judged.tsv (file,
kind, the site's key text, why dropping the original is right on 3DS). A new
dropped site fails the gate until it is judged, and a verdict that matches no
site fails too (the code moved: judge it again).

Conditions are evaluated with the global macros only: a macro defined inside
the file itself is not seen (such a site is reported as its global value
says; none of the current ones depends on one).

  python3 -I Tools/3ds/check_original_only_sites.py [--list] [--compiler c++]
"""
import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source'
JUDGED = ROOT / 'Tools/3ds/original_only_judged.tsv'
SKIP = {'Source/include/global.h', 'Source/include/helpers/platform_features.h'}
DIRECTIVE = re.compile(r'^\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)$')
NEGATED = re.compile(r'!\s*TARGET_PC\b|!\s*\(\s*TARGET_PC\s*\)|TARGET_PC\s*==\s*0|!\s*defined\s*\(?\s*TARGET_PC\b')
EXCLUDES_3DS = re.compile(r'^\s*#\s*(?:if|elif)\b.*!\s*defined\s*\(?\s*DUSK_TARGET_3DS|^\s*#\s*ifndef\s+DUSK_TARGET_3DS')
MACRO_USE = re.compile(r'\b(IF_NOT_DUSK|DUSK_IF_ELSE)\s*\(')
BUILD_DEFINES = ['-DAVOID_UB=1', '-DDUSK_BUILDING_GAME=1', '-DDUSK_SCENE_TEXTURES=1', '-DDUSK_TARGET_3DS=1',
                 '-DMTX_USE_PS=1', '-DPARTIAL_DEBUG=1', '-DTARGET_PC=1', '-DVERSION=0', '-D__3DS__']
# The GameCube original of the same version (VERSION=0, no port macros): a
# branch it does not compile either is no original code the 3DS loses.
ORIGINAL_DEFINES = ['-DVERSION=0']


def strip_comment(line):
    return re.sub(r'//.*$', '', re.sub(r'/\*.*?\*/', ' ', line)).rstrip()


def normalized(text):
    return re.sub(r'\s+', ' ', strip_comment(text)).strip()


def condition_of(kind, rest):
    rest = strip_comment(rest).strip()
    if kind == 'ifdef':
        return f'defined({rest})'
    if kind == 'ifndef':
        return f'!defined({rest})'
    return rest


def scan(path, rel):
    """Conditional groups with a negated TARGET_PC branch, and macro uses."""
    groups, uses, stack = [], [], []
    lines = path.read_text(errors='replace').splitlines()
    in_comment = False
    for number, raw in enumerate(lines, 1):
        line = raw
        if in_comment:
            if '*/' not in line:
                continue
            line = line.split('*/', 1)[1]
            in_comment = False
        if '/*' in line and '*/' not in line.split('/*', 1)[1]:
            in_comment = True
            line = line.split('/*', 1)[0]
        m = DIRECTIVE.match(line)
        if m:
            kind, rest = m.group(1), m.group(2)
            if kind in ('if', 'ifdef', 'ifndef'):
                stack.append({'line': number, 'branches': [{'kind': kind, 'cond': condition_of(kind, rest),
                                                            'text': normalized(line), 'body': []}]})
            elif kind in ('elif', 'else') and stack:
                stack[-1]['branches'].append({'kind': kind, 'cond': condition_of(kind, rest) if kind == 'elif' else '1',
                                              'text': normalized(line), 'body': []})
            elif kind == 'endif' and stack:
                group = stack.pop()
                if any(b['kind'] != 'else' and NEGATED.search(b['cond']) for b in group['branches']):
                    groups.append(group)
            for g in stack if kind == 'endif' else stack[:-1]:
                g['branches'][-1]['body'].append(line)
            continue
        for g in stack:
            g['branches'][-1]['body'].append(line)
        code = strip_comment(line)
        for use in MACRO_USE.finditer(code):
            if '#define' in code:
                continue
            uses.append({'line': number, 'kind': use.group(1), 'key': normalized(code)})
    return groups, uses


def evaluate(compiler, conditions, defines=BUILD_DEFINES):
    """Which conditions are true under the 3DS build's global macros."""
    if not conditions:
        return []
    with tempfile.TemporaryDirectory(prefix='original-only-') as work:
        probe = Path(work) / 'probe.cpp'
        body = []
        for n, cond in enumerate(conditions):
            body.append(f'#if {cond}\nDUSK_SITE_TRUE_{n}\n#endif\n')
        probe.write_text(''.join(body))
        s = SOURCE
        command = [compiler, '-x', 'c++', '-std=gnu++20', '-E', '-P', *defines,
                   f'-I{s}/include', f'-I{s}/libs/JSystem/include', f'-I{s}/extern/aurora/include',
                   f'-I{s}/extern/aurora/include/dolphin', f'-I{s}/sdk/include', f'-I{s}/src',
                   '-include', f'{s}/extern/aurora/include/dolphin/types.h', '-include', f'{s}/include/global.h',
                   str(probe)]
        result = subprocess.run(command, capture_output=True, text=True)
        if result.returncode:
            sys.stderr.write(result.stderr[-4000:])
            raise SystemExit('the preprocessor refused the condition probe')
        true = set(int(n) for n in re.findall(r'DUSK_SITE_TRUE_(\d+)', result.stdout))
    return [n in true for n in range(len(conditions))]


def source_files():
    for path in sorted(SOURCE.rglob('*')):
        if path.suffix not in ('.cpp', '.hpp', '.h', '.inc', '.c') or not path.is_file():
            continue
        rel = path.relative_to(ROOT).as_posix()
        if '/tests/' in rel or rel in SKIP:
            continue
        yield path, rel


def classify(compiler, paths=None):
    """Every site of `paths` ((path, name) pairs; default: Source/) with its verdict."""
    sites = []
    files = []
    for path, rel in (paths if paths is not None else source_files()):
        groups, uses = scan(path, rel)
        if groups or uses:
            files.append((rel, groups, uses))
    conditions = []
    for rel, groups, uses in files:
        for g in groups:
            for b in g['branches']:
                b['index'] = len(conditions)
                conditions.append(b['cond'])
    truth = evaluate(compiler, conditions)
    original_truth = evaluate(compiler, conditions, ORIGINAL_DEFINES)
    for rel, groups, uses in files:
        for g in groups:
            active = None
            for b in g['branches']:  # the first true branch is the compiled one
                if truth[b['index']]:
                    active = b
                    break
            original = next(b for b in g['branches'] if b['kind'] != 'else' and NEGATED.search(b['cond']))
            first = next((normalized(l) for l in original['body'] if normalized(l) and not DIRECTIVE.match(l)), '')
            key = f'{original["text"]} | {first}'
            if active is original:
                verdict = 'runs'
            elif not original_truth[original['index']]:
                verdict = 'not original'
            elif active is not None and not any(EXCLUDES_3DS.match(l) for l in active['body']):
                verdict = 'replaced'
            else:
                verdict = 'dropped'
            sites.append({'file': rel, 'line': g['line'], 'kind': 'block', 'key': key, 'verdict': verdict})
        for u in uses:
            # DUSK_IF_ELSE(dusk, orig) compiles its first argument on 3DS: a
            # replacement by construction. IF_NOT_DUSK leaves nothing.
            verdict = 'replaced' if u['kind'] == 'DUSK_IF_ELSE' else 'dropped'
            sites.append({'file': rel, 'line': u['line'], 'kind': u['kind'], 'key': u['key'], 'verdict': verdict})
    return sites


def load_judged():
    judged = []
    for number, line in enumerate(JUDGED.read_text().splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        fields = line.split('\t')
        if len(fields) != 4:
            raise SystemExit(f'{JUDGED.name}:{number}: expected file<TAB>kind<TAB>key<TAB>reason')
        judged.append({'file': fields[0], 'kind': fields[1], 'key': fields[2], 'reason': fields[3], 'hits': 0})
    return judged


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--compiler', default=os.environ.get('CXX') or shutil.which('clang++') or 'c++')
    parser.add_argument('--list', action='store_true', help='print every dropped site as a judgement line')
    args = parser.parse_args()
    sites = classify(args.compiler)
    if args.list:
        for s in sites:
            if s['verdict'] == 'dropped':
                print(f'{s["file"]}\t{s["kind"]}\t{s["key"]}\t?  (line {s["line"]})')
        return 0
    judged = load_judged()
    failures = []
    for s in sites:
        if s['verdict'] != 'dropped':
            continue
        matches = [j for j in judged if j['file'] == s['file'] and j['kind'] == s['kind'] and j['key'] == s['key']]
        if not matches:
            failures.append(f'COUNTEREXAMPLE unjudged original code dropped on 3DS: {s["file"]}:{s["line"]} '
                            f'{s["kind"]} {s["key"]}')
        for j in matches:
            j['hits'] += 1
    for j in judged:
        if not j['hits']:
            failures.append(f'STALE judgement matches no site: {j["file"]} {j["kind"]} {j["key"]}')
    for line in failures:
        print(line)
    count = {v: sum(1 for s in sites if s['verdict'] == v) for v in ('runs', 'not original', 'replaced', 'dropped')}
    open_ = [j for j in judged if j['reason'].startswith('OPEN')]
    for j in open_:
        print(f'KNOWN COUNTEREXAMPLE (judged open) {j["file"]} {j["kind"]} {j["key"]}: {j["reason"]}')
    print(f'original-only sites: {"FAIL" if failures else "pass"}: {len(sites)} sites, {count["runs"]} run on 3DS, '
          f'{count["not original"]} not compiled by the original either, {count["replaced"]} replaced by a branch '
          f'compiled on 3DS (DUSK_IF_ELSE included), {count["dropped"]} dropped and judged ({len(judged)} verdicts, '
          f'{len(open_)} open)')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
