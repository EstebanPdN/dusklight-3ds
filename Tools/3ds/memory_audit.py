#!/usr/bin/env python3
"""What a run really used of every fixed memory budget, read from a full dump of that run.

Reads a symbol file (the diagnostic ELF of the build that made the dump) and the RAM of a packed
application dump extracted with `verify_application_dump.py --extract`, and prints three tables:

1. Static buffers: every data object of at least --min bytes with the part of it that differs
   from its initial contents (zero for .bss, the ELF's bytes for .data): bytes changed, 4 KiB
   pages changed, and the extent (offset one past the last changed byte).  A table that is cleared
   when it empties, or one that holds only zeros, reads lower than its use: a low figure says
   "look at the code", a high one is proof of use.
2. The game's heaps (JKernel) and the libc heap: size, pages never written since the start (the
   arena comes from fresh zero pages and nothing fills it, so this is the most each heap ever
   held, to the page), the longest never-written run, and the peak of the libc break that newlib
   keeps itself.
3. The blocks of the libc heap of at least --min bytes, with their never-written share.

Game-derived data: the dump never leaves this machine; the output holds only names and counts.

usage: memory_audit.py <debug.elf> <extracted dump folder> [--min 65536] [--tsv out.tsv]
"""
import argparse
import pathlib
import struct
import subprocess

PAGE = 4096


def sections(elf):
    """(name, address, size, file offset or None for NOBITS) of the allocated sections."""
    (shoff,) = struct.unpack_from('<I', elf, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from('<HHH', elf, 0x2E)
    raw = [struct.unpack_from('<IIIIIIIIII', elf, shoff + n * shentsize) for n in range(shnum)]
    names = raw[shstrndx]
    out = []
    for name, kind, flags, address, offset, size, *_ in raw:
        if not flags & 2 or not size:  # SHF_ALLOC
            continue
        end = elf.index(b'\0', names[4] + name)
        out.append((elf[names[4] + name:end].decode(), address, size, None if kind == 8 else offset))
    return out


def objects(path, nm, sized=True):
    """(address, size, kind, demangled name) of every data object (only those with a size by default)."""
    text = subprocess.run([nm, '-S', '-C', '--defined-only', str(path)], check=True,
                          capture_output=True, text=True).stdout
    out = []
    for line in text.splitlines():
        parts = line.split(' ', 3)
        if len(parts) == 4 and parts[2] in 'bBdD' and len(parts[1]) == 8:
            out.append((int(parts[0], 16), int(parts[1], 16), parts[2], parts[3]))
        elif not sized and len(parts) >= 3 and parts[1] in 'bBdD':
            out.append((int(parts[0], 16), 0, parts[1], line.split(' ', 2)[2]))
    return out


def regions(folder):
    """Extracted RAM regions: (base, bytes)."""
    out = []
    for path in sorted(folder.glob('ram-*.bin')):
        base = int(path.stem.split('-')[1], 16)
        out.append((base, path.read_bytes()))
    return out


def changed(now, initial):
    """bytes changed, pages changed, extent."""
    if now == initial:
        return 0, 0, 0
    count = pages = extent = 0
    for at in range(0, len(now), PAGE):
        a, b = now[at:at + PAGE], initial[at:at + PAGE]
        if a == b:
            continue
        pages += 1
        different = [n for n in range(len(a)) if a[n] != b[n]]
        count += len(different)
        extent = at + different[-1] + 1
    return count, pages, extent


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('elf', type=pathlib.Path)
    parser.add_argument('dump', type=pathlib.Path)
    parser.add_argument('--min', type=int, default=65536)
    parser.add_argument('--tsv', type=pathlib.Path)
    parser.add_argument('--nm', default=str(pathlib.Path.home() / 'devkitpro/devkitARM/bin/arm-none-eabi-nm'))
    args = parser.parse_args()
    elf = args.elf.read_bytes()
    loaded = sections(elf)
    ram = regions(args.dump)

    def initial(address, size):
        for _, base, length, offset in loaded:
            if base <= address and address + size <= base + length:
                return bytes(size) if offset is None else elf[offset + address - base:offset + address - base + size]
        return None

    def current(address, size):
        for base, data in ram:
            if base <= address and address + size <= base + len(data):
                return data[address - base:address - base + size]
        return None

    rows = []
    for address, size, kind, name in objects(args.elf, args.nm):
        if size < args.min:
            continue
        before, now = initial(address, size), current(address, size)
        if before is None or now is None:
            rows.append((size, kind, name, None))
            continue
        rows.append((size, kind, name, changed(now, before)))
    rows.sort(key=lambda row: -row[0])
    lines = ['bytes\tsection\tchanged_bytes\tchanged_pages\textent\textent_percent\tname']
    for size, kind, name, result in rows:
        section = '.bss' if kind in 'bB' else '.data'
        if result is None:
            lines.append(f'{size}\t{section}\t-\t-\t-\t-\t{name}')
            continue
        count, pages, extent = result
        lines.append(f'{size}\t{section}\t{count}\t{pages}\t{extent}\t{100.0 * extent / size:.1f}\t{name}')
    text = '\n'.join(lines) + '\n'
    if args.tsv:
        args.tsv.write_text(text)
    print(text, end='')
    total = sum(row[0] for row in rows)
    print(f'{len(rows)} objects of {args.min} bytes or more, {total} bytes together\n')
    heaps(args, current)


def never_written(current, start, end):
    """(bytes in all-zero pages, longest run of them) inside [start, end)."""
    zero, count, run, longest = bytes(PAGE), 0, 0, 0
    for at in range((start + PAGE - 1) & ~(PAGE - 1), (end & ~(PAGE - 1)), PAGE):
        if current(at, PAGE) == zero:
            count += 1
            run += 1
            longest = max(longest, run)
        else:
            run = 0
    return count * PAGE, longest * PAGE


def heaps(args, current):
    names = {}
    for address, _, _, name in objects(args.elf, args.nm, sized=False):
        names.setdefault(name, address)

    def word(address):
        data = current(address, 4)
        return struct.unpack('<I', data)[0] if data else None

    print('heap\tbytes\tnever_written\tlongest_run\tmost_ever_held')
    for label, symbol in (('root (the game arena)', 'JKRHeap::sRootHeap'), ('system', 'JKRHeap::sSystemHeap'),
                          ('zelda', 'zeldaHeap'), ('archive', 'archiveHeap'), ('j2d', 'j2dHeap'), ('game', 'gameHeap')):
        heap = word(names[symbol]) if symbol in names else None
        if not heap:
            continue
        # mStart, mEnd, mSize follow the heap's mutex: found by their own consistency.
        for offset in range(0, 0x100, 4):
            start, end, size = word(heap + offset), word(heap + offset + 4), word(heap + offset + 8)
            if start and end and size and end - start == size and 0 < start - heap < 0x400:
                zero, longest = never_written(current, start, end)
                print(f'{label}\t{size}\t{zero}\t{longest}\t{size - zero}')
                break
    try:
        base, top = word(names['__malloc_sbrk_base']), word(names['heap_start.0'])
        limit, peak = word(names['fake_heap_end']), word(names['__malloc_max_sbrked_mem'])
    except KeyError:
        return
    print(f'\nlibc heap: {limit - base} bytes, claimed now {top - base}, claimed at most {peak}, '
          f'never claimed {limit - base - peak}\n')
    chunks, at = [], base
    while at < top - 8:
        size = word(at + 4)
        length = size & ~7 if size else 0
        if length < 16 or at + length > top:
            break
        following = at + length
        chunks.append((at + 8, length, bool(word(following + 4) & 1) if following < top - 8 else False))
        at = following
    print('libc_block\tbytes\tstate\tnever_written')
    for address, length, used in sorted(chunks, key=lambda chunk: -chunk[1]):
        if length < args.min:
            break
        zero, _ = never_written(current, address, address + length - 8)
        print(f'{address:08x}\t{length}\t{"in use" if used else "free"}\t{zero}')
    small = [length for _, length, used in chunks if used and length < args.min]
    print(f'{len(small)} blocks in use under {args.min} bytes: {sum(small)} bytes; '
          f'free chunks {sum(length for _, length, used in chunks if not used)} bytes')


if __name__ == '__main__':
    main()
