#!/usr/bin/env python3
"""Beta 03 A1: no feature mask is narrowed to 32 bits.

perf_features.hpp has more than 32 improvements, so features::Mask is 64-bit. A copy into an
`unsigned` (dev_console.cpp's in-run A/B until 37415ce) turned maskOf("hudchange") and
maskOf("glowend") into 0, and ab= left them out as "no switch". This scans the source for any
maskOf/without/chosenMask value stored in a 32-bit integer.
"""
import re, sys
from pathlib import Path

root = Path(__file__).resolve().parents[2]
features = (root / 'Source/platforms/3ds/runtime/perf_features.hpp').read_text()
names = re.findall(r'"([^"]+)"', re.search(r'names\[unsigned\(Id::count\)\]\{(.*?)\};', features, re.S).group(1))
assert len(names) > 32, 'the check matters only with more than 32 improvements'
narrow = re.compile(r'\b(unsigned|u32|std::uint32_t|int)\s+(\w+)\s*(\{\}|=\s*features::(maskOf|chosenMask|appliedMask|chosenOne)\b|=\s*features::without\b)')
field = re.compile(r'\b(unsigned|u32|std::uint32_t)\s+abSaved(Without)?\b(?!More)')
bad = []
for path in sorted((root / 'Source').rglob('*')):
    if path.suffix not in ('.cpp', '.hpp', '.h', '.inc'):
        continue
    text = path.read_text(errors='replace')
    for n, line in enumerate(text.splitlines(), 1):
        if 'features::' in line and narrow.search(line) and '{}' not in narrow.search(line).group(3):
            bad.append(f'{path.relative_to(root)}:{n}: {line.strip()[:120]}')
        if field.search(line):
            bad.append(f'{path.relative_to(root)}:{n}: {line.strip()[:120]}')
# planted mutant: the old line must be caught
assert narrow.search('    const unsigned mask=features::maskOf(name);'), 'the scan misses the old A/B line'
assert field.search('    unsigned abSavedWithout{};'), 'the scan misses the old saved mask'
if bad:
    print('feature masks narrowed to 32 bits:\n' + '\n'.join(bad))
    sys.exit(1)
print(f'feature mask width: {len(names)} improvements, no 32-bit copy of a mask; 2 planted mutants caught')
