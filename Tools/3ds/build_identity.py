#!/usr/bin/env python3
"""Build identity of a DuskLight ELF (Beta 03 protocol F2, guard R3).

The same value the game logs as `build_code` (runtime/build_identity.hpp): FNV-1a 64 over
the 32-bit words of the loaded image from 0x100000 up to __exidx_start, with the bytes the
ELF does not hold (page padding between segments) as zeros, as the loader maps them.

    build_identity.py GAME.elf      prints the 16-digit value
"""
import struct
import sys
from pathlib import Path

START = 0x100000


def code_hash(data: bytes) -> int:
    value = 0xcbf29ce484222325
    for (word,) in struct.iter_unpack('<I', data[: len(data) // 4 * 4]):
        value = ((value ^ word) * 0x100000001b3) & 0xFFFFFFFFFFFFFFFF
    return value


def _symbol(elf: bytes, name: str) -> int:
    shoff, = struct.unpack_from('<I', elf, 0x20)
    shentsize, shnum = struct.unpack_from('<HH', elf, 0x2E)
    sections = [struct.unpack_from('<IIIIIIIIII', elf, shoff + i * shentsize) for i in range(shnum)]
    wanted = name.encode()
    for sh in sections:
        if sh[1] != 2:  # SHT_SYMTAB
            continue
        strtab = sections[sh[6]]
        for off in range(sh[4], sh[4] + sh[5], 16):
            st_name, st_value = struct.unpack_from('<II', elf, off)
            begin = strtab[4] + st_name
            if elf[begin: begin + len(wanted) + 1] == wanted + b'\0':
                return st_value
    raise ValueError(f'no symbol {name}')


def image(elf: bytes) -> bytes:
    """The loaded bytes from START to __exidx_start (word-aligned down)."""
    if elf[:4] != b'\x7fELF' or elf[4] != 1:
        raise ValueError('not a 32-bit ELF')
    end = _symbol(elf, '__exidx_start') & ~3
    phoff, = struct.unpack_from('<I', elf, 0x1C)
    phentsize, phnum = struct.unpack_from('<HH', elf, 0x2A)
    out = bytearray(end - START)
    for i in range(phnum):
        p_type, p_offset, p_vaddr, _, p_filesz, _, _, _ = struct.unpack_from('<IIIIIIII', elf, phoff + i * phentsize)
        if p_type != 1:  # PT_LOAD
            continue
        lo, hi = max(p_vaddr, START), min(p_vaddr + p_filesz, end)
        if lo < hi:
            out[lo - START: hi - START] = elf[p_offset + lo - p_vaddr: p_offset + hi - p_vaddr]
    return bytes(out)


def build_code(elf_path) -> str:
    return f'{code_hash(image(Path(elf_path).read_bytes())):016x}'


if __name__ == '__main__':
    print(build_code(sys.argv[1]))
