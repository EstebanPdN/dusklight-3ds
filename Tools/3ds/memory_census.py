#!/usr/bin/env python3
"""Where the bytes of the application region go, from one zone report and the build's ELF.

A zone report (or memory-peaks-report.txt) carries "[memory peaks]" (each budget's size and lowest
free bytes) and "[memory census]" (runtime/memory_census_ctru.cpp: every libc chunk and linear block
of 16 KiB or more with the address of a word that points into it).  This tool names those addresses
with the ELF's symbols and prints one table: the load image by section, the libc heap (main stack,
JKR arena by heap, ARAM stand-in by heap, native chunks by owner, free), the linear heap (blocks by
owner, free) and the region's free pages.

The ELF must be the one of the build that wrote the report (the owner addresses are its addresses).

usage: memory_census.py <elf> <report> [--top N] [--nm arm-none-eabi-nm]
"""
import argparse
import bisect
import collections
import os
import pathlib
import re
import struct
import subprocess
import sys


def parse_report(text):
    """(peaks: {key: value}, census: {...}) of the last [memory peaks]/[memory census] pair."""
    if '[memory peaks]' not in text:
        raise ValueError('no [memory peaks] section')
    tail = text.rsplit('[memory peaks]', 1)[1]
    peaks_text, _, census_text = tail.partition('[memory census]')
    peaks = {}
    for line in peaks_text.splitlines():
        if line.startswith('['):
            break
        if '=' in line:
            k, v = line.split('=', 1)
            peaks[k.strip()] = v.strip()
    census = {'chunks': [], 'containers': [], 'blocks': [], 'aram_children': []}
    for line in census_text.splitlines():
        if line.startswith('['):
            break
        if '=' not in line:
            continue
        k, v = line.split('=', 1)
        f = v.split()
        if k == 'census_libc':
            census['libc'] = dict(zip(f[0::2], f[1::2]))
        elif k in ('census_libc_chunk', 'census_linear_block'):
            item = {'at': int(f[0], 16), 'bytes': int(f[1]), 'owner': int(f[3], 16), 'where': f[4]}
            if len(f) >= 8 and f[5] == 'in':
                item['container'] = int(f[6], 16)
                item['container_bytes'] = int(f[7])
            census['chunks' if k == 'census_libc_chunk' else 'blocks'].append(item)
        elif k == 'census_libc_container':
            census['containers'].append({'at': int(f[0], 16), 'bytes': int(f[1]), 'owner': int(f[3], 16)})
        elif k == 'census_linear':
            census['linear'] = dict(zip(f[0::2], f[1::2]))
        elif k == 'census_aram':
            census['aram'] = {a: int(b) for a, b in zip(f[0::2], f[1::2])}
        elif k == 'census_aram_audio_child':
            census['aram_children'].append({a: int(b) for a, b in zip(f[0::2], f[1::2])})
        elif k == 'census_ms':
            census['ms'] = int(f[0])
    return peaks, census


def heap_line(value):
    """'size S free F block B ...' of a lowest_heap_* line: (size, lowest free)."""
    m = re.match(r'size (\d+) free (\d+)', value)
    return (int(m[1]), int(m[2])) if m else None


class Symbols:
    def __init__(self, entries):
        self.entries = sorted(entries)
        self.starts = [e[0] for e in self.entries]

    @classmethod
    def from_elf(cls, elf, nm):
        out = subprocess.run([nm, '-S', '-C', '--defined-only', str(elf)], check=True,
                             capture_output=True, text=True).stdout
        entries = []
        for line in out.splitlines():
            p = line.split(' ', 3)
            if len(p) == 4 and p[2] in 'bBdDvVrRgGsS':
                entries.append((int(p[0], 16), int(p[1], 16), p[3]))
        return cls(entries)

    def name(self, address):
        i = bisect.bisect_right(self.starts, address) - 1
        while i >= 0:
            start, size, name = self.entries[i]
            if start <= address < start + max(size, 1):
                return name
            if address - start > 1 << 20:
                break
            i -= 1
        return f'static {address:08x}'


def sections(elf_bytes):
    """{name: size} of the allocated sections of an ELF32."""
    (shoff,) = struct.unpack_from('<I', elf_bytes, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', elf_bytes, 0x2E)
    raw = [struct.unpack_from('<IIIIIIIIII', elf_bytes, shoff + n * shentsize) for n in range(shnum)]
    names = raw[shstrndx]
    out = {}
    for name, kind, flags, address, offset, size, *_ in raw:
        if flags & 2 and size:
            end = elf_bytes.index(b'\0', names[4] + name)
            out[elf_bytes[names[4] + name:end].decode()] = size
    return out


def short(name, width=72):
    name = re.sub(r'\(anonymous namespace\)::', '', name)
    name = re.sub(r'dusk::native::', '', name)
    return name if len(name) <= width else name[:width - 3] + '...'


def owners(census, symbols):
    """label of every listed chunk and block."""
    containers = {c['at']: c for c in census['containers']}
    chunk_at = {c['at']: c for c in census['chunks']}

    def label(item, depth=0):
        where = item['where']
        if where == 'image':
            return short(symbols.name(item['owner']))
        if where == 'arena':
            return 'object in the JKR arena'
        if where == 'chunk' and depth < 4:
            holder = chunk_at.get(item.get('container'))
            if holder is not None:
                return label(holder, depth + 1) + ' >'
            c = containers.get(item.get('container'))
            if c is not None and c['owner']:
                return short(symbols.name(c['owner'])) + ' >'
            return f'libc chunk of {item.get("container_bytes", 0)} bytes >'
        return 'no owner found'
    return label


def table(peaks, census, symbols, image_sections, top):
    kib = lambda n: f'{n / 1024:10.0f}'
    rows = []

    def row(part, bytes_, source, note=''):
        rows.append((part, bytes_, source, note))

    region = int(peaks['region_bytes'])
    row('region (124 MiB mode)', region, 'console', 'osGetMemRegionSize')
    image = int(peaks['image_bytes'])
    row('load image', image, 'console', 'image_bytes')
    for name in ('.text', '.rodata', '.ARM.extab', '.ARM.exidx', '.data', '.bss'):
        if name in image_sections:
            row('  ' + name, image_sections[name], 'ELF', '')
    stack = int(peaks.get('main_stack_bytes', 0))
    row('main thread stack (start of the libc heap)', stack, 'console', f'deepest {peaks.get("main_stack_deepest")}')
    libc = int(peaks['libc_heap_bytes'])
    row('libc heap (after the stack)', libc, 'console', 'libc_heap_bytes')
    heaps = {k[12:]: heap_line(v) for k, v in peaks.items() if k.startswith('lowest_heap_') and heap_line(v)}
    chunks = census['chunks']
    arena_at = int(census['libc'].get('arena', '0'), 16)
    aram_at = int(census['libc'].get('aram', '0'), 16)
    arena = next((c for c in chunks if c['at'] == arena_at), None)
    aram = next((c for c in chunks if c['at'] == aram_at), None)
    if arena:
        row('  JKR arena (game heaps)', arena['bytes'], 'census', '')
        for name in ('zelda', 'game', 'archive', 'j2d', 'command'):
            if name in heaps:
                size, free = heaps[name]
                row(f'    {name} heap: used at its lowest free / free', size - free, 'console', f'free {free}')
        if 'system' in heaps and 'zelda' in heaps:
            row('    system heap own blocks (outside zelda)', heaps['system'][0] - heaps['zelda'][0] - heaps['system'][1], 'console', '')
    if aram:
        row('  ARAM stand-in (aram.cpp)', aram['bytes'], 'census', '')
        a = census.get('aram', {})
        if a:
            row('    audio heap (sound sections)', a['audio_bytes'], 'census', f'never written {a["audio_never_written"]}')
            row('    graph heap (JKRAram archives)', a['graph_bytes'], 'census',
                f'never written {a["graph_never_written"]}, lowest free {peaks.get("aram_graph_free_lowest")}')
    label = owners(census, symbols)
    native = [c for c in chunks if c is not arena and c is not aram]
    groups = collections.defaultdict(lambda: [0, 0])
    for c in native:
        g = groups[label(c)]
        g[0] += 1
        g[1] += c['bytes']
    native_total = sum(c['bytes'] for c in native)
    small = int(census['libc'].get('small_bytes', 0))
    row('  native chunks of 16 KiB or more', native_total, 'census', f'{len(native)} chunks')
    for name, (count, bytes_) in sorted(groups.items(), key=lambda kv: -kv[1][1])[:top]:
        row(f'    {name}', bytes_, 'census', f'{count} chunk(s)')
    rest = sorted(groups.items(), key=lambda kv: -kv[1][1])[top:]
    if rest:
        row(f'    {len(rest)} other owners', sum(v[1] for _, v in rest), 'census', '')
    row('  native chunks under 16 KiB', small, 'census', f'{census["libc"].get("small_chunks")} chunks')
    if int(census['libc'].get('unlisted', 0)):
        row('  chunks beyond the census table', int(census['libc']['unlisted_bytes']), 'census', '')
    row('  libc free chunks', int(census['libc'].get('free', 0)), 'census', '')
    row('  libc top chunk (claimed, free)', int(census['libc'].get('top', 0)), 'census', '')
    row('  libc never claimed (since start)', int(peaks.get('libc_never_claimed', 0)), 'console', '')
    lin = census.get('linear', {})
    linear = int(peaks['linear_heap_bytes'])
    row('linear heap', linear, 'console', '')
    lgroups = collections.defaultdict(lambda: [0, 0])
    for b in census['blocks']:
        g = lgroups[label(b)]
        g[0] += 1
        g[1] += b['bytes']
    for name, (count, bytes_) in sorted(lgroups.items(), key=lambda kv: -kv[1][1])[:top]:
        row(f'    {name}', bytes_, 'census', f'{count} block(s)')
    if lin:
        row('  linear used now, not in a listed block', int(lin['used']) - int(lin['listed_bytes']), 'census', 'blocks < 16 KiB')
        row('  linear free now', linear - int(lin['used']), 'console', f'lowest {peaks.get("linear_free_lowest")}')
    row('region free', int(peaks['region_free']), 'console', '')
    lines = [f'{"part":66} {"KiB":>10}  source   note']
    for part, bytes_, source, note in rows:
        lines.append(f'{part[:66]:66} {kib(bytes_)}  {source:7}  {note}')
    if 'ms' in census:
        lines.append(f'(census took {census["ms"]} ms on the console)')
    return '\n'.join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('elf', type=pathlib.Path)
    ap.add_argument('report', type=pathlib.Path)
    ap.add_argument('--top', type=int, default=40)
    ap.add_argument('--nm', default=os.path.expanduser('~/devkitpro/devkitARM/bin/arm-none-eabi-nm'))
    a = ap.parse_args(argv)
    peaks, census = parse_report(a.report.read_text(errors='replace'))
    if 'libc' not in census:
        sys.exit('the report has no [memory census] section (build before memory_census_ctru.cpp)')
    symbols = Symbols.from_elf(a.elf, a.nm)
    print(table(peaks, census, symbols, sections(a.elf.read_bytes()), a.top))


if __name__ == '__main__':
    main()
