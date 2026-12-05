#!/usr/bin/env python3
"""The application region computed from an ELF: the two images that were measured, and the parser."""
import struct
import unittest

import memory_budget as mb


def elf32(loads, words):
    """A minimal ELF32: `loads` = [(vaddr, memsz)], `words` = {symbol: value} held in one .data section."""
    names = b'\0' + b''.join(name.encode() + b'\0' for name in words)
    data = b''.join(struct.pack('<I', value) for value in words.values())
    shstr = b'\0.data\0.symtab\0.strtab\0.shstrtab\0'
    ehsize, phsize, shsize = 52, 32, 40
    phoff = ehsize
    data_at = phoff + phsize * len(loads)
    data_address = 0x00E7B000
    symtab_at = data_at + len(data)
    symbols = struct.pack('<IIIBBH', 0, 0, 0, 0, 0, 0)
    offset = 1
    for index, name in enumerate(words):
        symbols += struct.pack('<IIIBBH', offset, data_address + 4 * index, 4, 0x11, 0, 1)
        offset += len(name) + 1
    strtab_at = symtab_at + len(symbols)
    shstr_at = strtab_at + len(names)
    shoff = shstr_at + len(shstr)
    header = b'\x7fELF\x01\x01\x01' + bytes(9) + struct.pack('<HHIIIIIHHHHHH', 2, 40, 1, 0x100000, phoff, shoff, 0,
                                                              ehsize, phsize, len(loads), shsize, 5, 4)
    program = b''.join(struct.pack('<8I', 1, 0, vaddr, vaddr, 0, memsz, 6, mb.PAGE) for vaddr, memsz in loads)
    section = lambda name, kind, flags, address, at, size, link=0, entry=0: struct.pack(
        '<10I', shstr.index(name), kind, flags, address, at, size, link, 0, 4, entry)
    table = (bytes(shsize) + section(b'.data', 1, 3, data_address, data_at, len(data)) +
             section(b'.symtab', 2, 0, 0, symtab_at, len(symbols), 3, 16) +
             section(b'.strtab', 3, 0, 0, strtab_at, len(names)) +
             section(b'.shstrtab', 3, 0, 0, shstr_at, len(shstr)))
    return header + program + data + symbols + names + shstr + table


MIB = 1024 * 1024
ALPHA26 = [(0x00100000, 0xC25F14), (0x00D26000, 0x1547DC), (0x00E7B000, 0xA3EE08)]
PHASE1 = [(0x00100000, 0xC26064), (0x00D27000, 0x154824), (0x00E7C000, 0x87DE08)]
HEAPS = {'__ctru_linear_heap_size': 20 * MIB, '__ctru_heap_size': 80 * MIB, '__stacksize__': 256 * 1024}


class MemoryBudgetTests(unittest.TestCase):
    def test_measured_images(self):
        # osGetMemRegionUsed of the two images (tour.txt, emulator).
        alpha26 = mb.budget(elf32(ALPHA26, HEAPS))
        self.assertEqual(alpha26['used'], 130_002_944)
        self.assertEqual(alpha26['free'], 20_480)
        self.assertEqual(alpha26['image_span'], 24_878_600)
        self.assertLess(alpha26['image_room'], 0)  # under the reserve: it was packaged with one page to spare
        phase1 = mb.budget(elf32(PHASE1, HEAPS))
        self.assertEqual(phase1['used'], 128_167_936)
        self.assertEqual(phase1['image_span'], 23_043_592)
        self.assertEqual(phase1['image_room'], 130_023_424 - 128_167_936 - mb.RESERVE)

    def test_heap_sizes_move_the_room(self):
        before = mb.budget(elf32(PHASE1, HEAPS))
        after = mb.budget(elf32(PHASE1, dict(HEAPS, __ctru_heap_size=76 * MIB)))
        self.assertEqual(after['image_room'] - before['image_room'], 4 * MIB)
        self.assertEqual(mb.budget(elf32(PHASE1, HEAPS), stack=0x8000)['used'], before['used'] - 0x38000)

    def test_current_arena_reduction_releases_two_mib(self):
        old = dict(HEAPS, __ctru_heap_size=76 * MIB, __ctru_linear_heap_size=22 * MIB)
        reduced = dict(old, __ctru_heap_size=74 * MIB)
        self.assertEqual(mb.budget(elf32(PHASE1, reduced))['free'] - mb.budget(elf32(PHASE1, old))['free'], 2 * MIB)

    def test_whole_pages(self):
        one = mb.budget(elf32([(0x100000, 1), (0x200000, mb.PAGE), (0x300000, mb.PAGE + 1)], HEAPS))
        self.assertEqual(one['image_pages'], 4 * mb.PAGE)
        self.assertEqual(one['image_span'], 0x200000 + mb.PAGE + 1)

    def test_refusals(self):
        with self.assertRaises(ValueError):
            mb.budget(b'not an elf')
        with self.assertRaises(ValueError):  # a stripped ELF has no heap sizes to read
            mb.budget(elf32(PHASE1, {'unrelated': 1}))

    def test_rsf(self):
        self.assertEqual(mb.stack_size('  RemasterVersion: 1\n  StackSize: 0x40000\n'), 0x40000)
        self.assertEqual(mb.stack_size('StackSize: 65536\n'), 65536)
        with self.assertRaises(ValueError):
            mb.stack_size('SystemMode: 64MB\n')


if __name__ == '__main__':
    unittest.main()
