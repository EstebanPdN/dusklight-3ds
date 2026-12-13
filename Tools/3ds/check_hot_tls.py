#!/usr/bin/env python3
"""Audit direct ARM soft-TLS calls in the linked DuskLight image."""
import argparse
import re
import subprocess
import sys
from collections import Counter


FUNCTION = re.compile(r'^[0-9a-f]+ <(.+)>:$')
TLS_BRANCH = re.compile(r'\b(?:blx?|b)(?:\.w)?\s+[0-9a-f]+\s+<__aeabi_read_tp>$')

# Per emitted body, including compiler clones. Multiple exit paths can
# duplicate a call site even when only one is executed. Keep the hot loops
# free of inline overflow/revalidation code that reads TLS again.
LIMITS = (
    (r'^GDSetArraySized$', 0),
    (r'^GDSetVtxDescv$', 0),
    (r'^GDNativeTryWrite$', 1),
    (r'^GDPadCurr32$', 1),
    (r'^GDNativeWriteSlow$', 0),
    (r'::CommandStream::write\(', 1),
    (r'::CommandStream::writeCommands\(', 0),
    (r'::CommandProcessor::execute\(', 2),
    (r'::CommandProcessor::executeQueued\(', 2),
    (r'::CommandProcessor::executeList\(', 4),
    (r'::gxworker::Queue::consumeOne\(', 2),
    (r'::gxworker::Queue::drain\(', 8),
    (r'::GxProfileScope::(?:~?GxProfileScope)\(', 1),
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('objdump')
    parser.add_argument('elf')
    parser.add_argument('--inventory', action='store_true')
    parser.add_argument('--report', action='store_true',
                        help='print what is over a limit and pass (a profile-guided build inlines by its counts:'
                             ' the call sites of a body no longer tell what its hot path runs)')
    args = parser.parse_args()

    calls = Counter()
    symbol = None
    with subprocess.Popen([args.objdump, '-d', '-C', args.elf], stdout=subprocess.PIPE, text=True) as disassembly:
        for line in disassembly.stdout:
            line = line.rstrip()
            if match := FUNCTION.match(line):
                symbol = match[1]
                calls.setdefault(symbol, 0)
            elif symbol and TLS_BRANCH.search(line):
                calls[symbol] += 1
        if disassembly.wait():
            return 2
    if '__aeabi_read_tp' not in calls:
        print('check_hot_tls.py: soft thread-pointer helper missing from disassembly', file=sys.stderr)
        return 2
    if args.inventory:
        for name, count in sorted(calls.items(), key=lambda entry: (-entry[1], entry[0])):
            if count:
                print(f'{count}\t{name}')
        return 0
    problems = 0
    for expression, limit in LIMITS:
        for name, count in calls.items():
            if count > limit and re.search(expression, name):
                print(f'check_hot_tls.py: {name}: {count} thread-pointer calls, limit {limit}', file=sys.stderr)
                problems += 1
    return 0 if args.report else int(bool(problems))


if __name__ == '__main__':
    sys.exit(main())
