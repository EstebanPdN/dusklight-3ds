#!/usr/bin/env python3
"""Refuse code statements hidden at the end of a trailing ``//`` comment.

The batch-1203 merge (5f4c459) rewrote one line of gx_pica.cpp as

    std::memset(...);  // all-zero is the empty entrycullBlocksUsed=0;cullRefinementUsed=0;cullEpoch=epoch;

so three statements became comment text. The cull cache epoch then never
matched again: every resident draw after the first index-pool refill cleared
80 KB and culled nothing (24-40 ms a picture in cases 82 and 194 on the console).

A line is refused when it has code before ``//`` and its comment ends with an
assignment statement (``name=value;``). A comment that quotes another file on
purpose starts with that file's name and a colon (``// game_startup.cpp: x=1;``).

    python3 -I Tools/3ds/check_hidden_statements.py [--root DIR] [--self-test]
"""
import argparse
import pathlib
import re
import sys

SUFFIXES = {'.c', '.cc', '.cpp', '.h', '.hpp', '.inc'}
ASSIGNMENT = re.compile(r'[A-Za-z_][\w\]\)\.>-]*\s*[-+*/|&]?=\s*[^=;][^;]*;\s*$')
QUOTED_FILE = re.compile(r'^\s*[\w./-]+\.(?:c|cc|cpp|h|hpp|inc):')


def hidden(line):
    at = line.find('//')
    if at < 0 or not line[:at].strip() or line[:at].count('"') % 2:
        return False
    comment = line[at + 2:].rstrip()
    if not comment.endswith(';') or QUOTED_FILE.match(comment):
        return False
    return bool(ASSIGNMENT.search(comment))


def scan(root):
    found = []
    for path in sorted(pathlib.Path(root, 'Source').rglob('*')):
        if path.suffix not in SUFFIXES or not path.is_file():
            continue
        for number, line in enumerate(path.read_text(errors='ignore').splitlines(), 1):
            if hidden(line):
                found.append(f'{path.relative_to(root)}:{number}: {line.strip()[:160]}')
    return found


def self_test():
    bad = '        std::memset(p,0,n);  // all-zero is the empty entrycullBlocksUsed=0;cullEpoch=epoch;'
    good = [
        '    unsigned previousTicks = 1;  // game_startup.cpp: unsigned previousTicks=1;',
        '    x = 1;  // keep the old value',
        '    // whole-line comment: a=b;',
        '    const char* s = "http://a=b;";',
    ]
    assert hidden(bad), 'the 5f4c459 line must be refused'
    for line in good:
        assert not hidden(line), line
    print('check_hidden_statements self-test: ok (1 refused, 4 allowed)')


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('--root', default=pathlib.Path(__file__).resolve().parents[2])
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    found = scan(args.root)
    if found:
        print('check_hidden_statements: code after a trailing // comment (it never runs):')
        print('\n'.join(found))
        return 1
    print('check_hidden_statements: ok')
    return 0


if __name__ == '__main__':
    sys.exit(main())
