#!/usr/bin/env python3
"""The disc read-ahead windows (runtime/disc_read_ahead.hpp) under host ASan/UBSan.

Without arguments: random reads against a plain read (bytes, failures, file ends), a sequential stream.
--trace <disc-trace.bin> [config ...]: replay an emulator session's reads (SD switch disc-trace.txt) through
the windows; config = windows,windowKiB,firstKiB.  Prints SD calls and bytes per scene, plain against windows.
--against <other disc-trace.bin>: compare the delivered bytes of two sessions read by read (checksums of the
same file, offset and length), e.g. read-ahead on against disc-readahead-off.txt.
"""
import argparse
import collections
import os
from pathlib import Path
import struct
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'Source/platforms/3ds'
OUT = ROOT / 'Diagnostics/disc-read-ahead'
RECORD = struct.Struct('<10IHBB')


def records(path):
    data = Path(path).read_bytes()
    if data[:8] != b'DLDTRC01' or struct.unpack_from('<I', data, 8)[0] != RECORD.size:
        sys.exit(f'{path}: not a disc trace')
    body = data[12:]
    return [RECORD.unpack_from(body, i) for i in range(0, len(body) - RECORD.size + 1, RECORD.size)]


def compare(a_path, b_path):
    """Every (file, offset, length) read in both sessions must carry the same checksum."""
    def index(path):
        found = collections.defaultdict(set)
        for r in records(path):
            entry, offset, length, checksum = r[4], r[7], r[8], r[9]
            found[(entry, offset, length)].add(checksum)
        return found
    a, b = index(a_path), index(b_path)
    common = set(a) & set(b)
    differ = [k for k in common if a[k] != b[k]]
    unstable = [k for k in a if len(a[k]) > 1] + [k for k in b if len(b[k]) > 1]
    print(f'compare: {len(a)} distinct reads in {Path(a_path).name}, {len(b)} in {Path(b_path).name}, '
          f'{len(common)} in both, {len(differ)} with different bytes, {len(unstable)} read twice with different bytes')
    for k in differ[:10]:
        print(f'  differ: entry {k[0]} offset {k[1]} length {k[2]}')
    return 0 if not differ and not unstable else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--trace', type=Path)
    parser.add_argument('--against', type=Path)
    parser.add_argument('--output', type=Path, default=OUT)
    parser.add_argument('configs', nargs='*')
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    binary = args.output / 'disc-read-ahead-test'
    flags = ['-std=c++20', '-O1', '-g', '-fno-omit-frame-pointer', '-fsanitize=address,undefined',
             '-Wall', '-Wextra', '-Werror']
    build = subprocess.run(['clang++', *flags, str(SOURCE / 'tests/disc_read_ahead_test.cpp'), '-o', str(binary)],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    (args.output / 'build.log').write_text(build.stdout)
    if build.returncode:
        print(build.stdout)
        return 1
    env = {**os.environ, 'ASAN_OPTIONS': 'halt_on_error=1:abort_on_error=1',
           'UBSAN_OPTIONS': 'halt_on_error=1:print_stacktrace=1'}
    if args.trace:
        result = subprocess.run([str(binary), '--trace', str(args.trace), *args.configs], env=env, text=True,
                                capture_output=True, timeout=600)
        print(result.stdout, end='')
        if result.returncode:
            print(result.stderr)
            return result.returncode
        return compare(args.trace, args.against) if args.against else 0
    result = subprocess.run([str(binary)], env=env, text=True, capture_output=True, timeout=300)
    (args.output / 'test.log').write_text(result.stdout + result.stderr)
    print(result.stdout, end='')
    if result.returncode:
        print(result.stderr)
    return result.returncode


if __name__ == '__main__':
    sys.exit(main())
