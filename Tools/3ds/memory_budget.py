#!/usr/bin/env python3
"""The application region of a DuskLight build, computed from its ELF before it is packaged.

The New 3DS gives the game one region (124 MB mode: 130,023,424 bytes).  The kernel fills it at
start, before the first line of the log: the load image (whole pages of each segment), the libc
heap and the linear heap that libctru asks for (`__ctru_heap_size`, `__ctru_linear_heap_size`,
read from the ELF), the stack of the executable's header (`StackSize` of the RSF) and one page.
A build whose parts do not fit dies at boot with an empty log, so the packager refuses it here
and keeps a reserve free.

Measured (osGetMemRegionUsed in tour.txt, emulator; Alpha 25 on the console read the same way):
Alpha 26 used 130,002,944 bytes, the first Alpha 27 image 128,167,936: both are this sum exactly.

usage: memory_budget.py <elf> [--rsf <file with StackSize>] [--reserve BYTES]
"""
import argparse
import pathlib
import re
import struct

REGION = 130_023_424  # osGetMemRegionSize(MEMREGION_APPLICATION), SystemModeExt 124MB
PAGE = 4096
FIXED = PAGE          # always in use besides the parts below (measured on two images)
RESERVE = 256 * 1024  # kept free: the kernel's own bookkeeping of a console is not in the sum
STACK = 0x40000       # StackSize of dusklight-startup.rsf


def pages(size):
    return (size + PAGE - 1) & ~(PAGE - 1)


def segments(elf):
    """(virtual address, bytes in memory) of every loadable segment of a little-endian ELF32."""
    if elf[:7] != b'\x7fELF\x01\x01\x01':
        raise ValueError('expected a little-endian ELF32')
    (phoff,) = struct.unpack_from('<I', elf, 28)
    phentsize, phnum = struct.unpack_from('<HH', elf, 42)
    out = []
    for n in range(phnum):
        kind, _, vaddr, _, _, memsz, _, _ = struct.unpack_from('<8I', elf, phoff + n * phentsize)
        if kind == 1:
            out.append((vaddr, memsz))
    return out


def sections(elf):
    (shoff,) = struct.unpack_from('<I', elf, 32)
    shentsize, shnum, _ = struct.unpack_from('<HHH', elf, 46)
    return [struct.unpack_from('<10I', elf, shoff + n * shentsize) for n in range(shnum)]


def word(elf, name):
    """The initial value of the 32-bit object `name` (needs the symbol table: the unstripped ELF)."""
    table = sections(elf)
    for _, kind, _, _, offset, size, link, _, _, entry in table:
        if kind != 2:  # SHT_SYMTAB
            continue
        strings = table[link][4]
        for at in range(offset, offset + size, entry or 16):
            st_name, value, _, _, _, index = struct.unpack_from('<IIIBBH', elf, at)
            end = elf.index(b'\0', strings + st_name)
            if elf[strings + st_name:end] != name.encode() or index >= len(table):
                continue
            _, held, _, address, start, length, *_ = table[index]
            if held == 8 or not address <= value <= address + length - 4:  # NOBITS: no initial value
                raise ValueError(f'{name} has no initial value in the file')
            return struct.unpack_from('<I', elf, start + value - address)[0]
    raise ValueError(f'{name} is not in the symbol table (a stripped ELF?)')


def stack_size(rsf_text):
    found = re.search(r'^\s*StackSize:\s*(0x[0-9a-fA-F]+|\d+)\s*$', rsf_text, re.M)
    if not found:
        raise ValueError('no StackSize in the RSF')
    return int(found.group(1), 0)


def budget(elf, stack=STACK, region=REGION, reserve=RESERVE):
    """Every part of the region for this ELF, and what is left of it."""
    loaded = segments(elf)
    image = sum(pages(size) for _, size in loaded)
    heap, linear = word(elf, '__ctru_heap_size'), word(elf, '__ctru_linear_heap_size')
    used = image + heap + linear + stack + FIXED
    return {
        'region': region, 'image_pages': image,
        'image_span': max(a + s for a, s in loaded) - min(a for a, _ in loaded),
        'heap': heap, 'linear': linear, 'stack': stack, 'fixed': FIXED,
        'used': used, 'free': region - used, 'reserve': reserve,
        # What the image may still grow by: code, .data and .bss together.
        'image_room': region - used - reserve,
    }


def describe(result):
    return (f"region {result['region']:,} = image {result['image_pages']:,} + libc heap {result['heap']:,} + "
            f"linear heap {result['linear']:,} + stack {result['stack']:,} + {result['fixed']:,}; "
            f"free {result['free']:,} (reserve {result['reserve']:,}: image room {result['image_room']:,})")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('elf', type=pathlib.Path)
    parser.add_argument('--rsf', type=pathlib.Path)
    parser.add_argument('--reserve', type=int, default=RESERVE)
    args = parser.parse_args()
    stack = stack_size(args.rsf.read_text()) if args.rsf else STACK
    result = budget(args.elf.read_bytes(), stack=stack, reserve=args.reserve)
    print(describe(result))
    return 0 if result['image_room'] >= 0 else 1


if __name__ == '__main__':
    raise SystemExit(main())
