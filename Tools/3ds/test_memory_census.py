#!/usr/bin/env python3
"""memory_census.py on a synthetic report: parsing, owner chains and the table's sums."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import memory_census as mc  # noqa: E402

REPORT = """[memory]
x=1
[memory peaks]
region_bytes=130023424
region_free=2486272
image_bytes=26610280
libc_heap_bytes=77332480
libc_never_claimed=1179648
main_stack_bytes=262144
main_stack_deepest=50660
linear_heap_bytes=23068672
linear_free_lowest=6373616
lowest_heap_zelda=size 16624016 free 9278852 block 9276424 (now free 9279900 block 9276424) never_written 1 longest_run 1
lowest_heap_system=size 17436944 free 38420 block 38420 (now free 42040 block 42040)
aram_graph_free_lowest=1897952
[memory census]
census_libc=chunks 900 in_use 76024072 free 128760 top 4096 small_chunks 700 small_bytes 1200000 listed 5 unlisted 0 unlisted_bytes 0 walk ok arena 08100000 aram 0a600000
census_libc_chunk=08100000 39845888 owner 01000010 image
census_libc_chunk=0a600000 16777216 owner 01000020 image
census_libc_chunk=0b700000 1088504 owner 01000100 image
census_libc_chunk=0b800000 65536 owner 0b700010 chunk in 0b700000 1088504
census_libc_chunk=0b900000 32768 owner 0b9f0004 chunk in 0b9f0000 64
census_libc_container=0b9f0000 64 owner 01000200 image
census_linear=heap 23068672 used 16695056 listed 1 listed_bytes 3145728 unlisted 0
census_linear_block=14100000 3145728 owner 01000300 image
census_aram=audio_at 16384 audio_bytes 10485760 audio_never_written 245760 graph_at 10502144 graph_bytes 6275072 graph_never_written 1900544
census_aram_audio_child=offset 16384 bytes 4194304 children 3 free 0 never_written 0
census_ms=41
"""


class Census(unittest.TestCase):
    def setUp(self):
        self.peaks, self.census = mc.parse_report(REPORT)
        self.symbols = mc.Symbols([(0x01000000, 0x40, 'arena_pointer'), (0x01000100, 4, 'dusk::native::workerRecords'),
                                   (0x01000200, 4, 'gThreadTable'), (0x01000300, 4, 'staticGeometryPool')])

    def test_parse(self):
        self.assertEqual(len(self.census['chunks']), 5)
        self.assertEqual(self.census['chunks'][3]['container'], 0x0b700000)
        self.assertEqual(self.census['aram']['audio_never_written'], 245760)
        self.assertEqual(self.census['ms'], 41)
        self.assertEqual(self.peaks['region_free'], '2486272')

    def test_owner_chains(self):
        label = mc.owners(self.census, self.symbols)
        chunks = self.census['chunks']
        self.assertEqual(label(chunks[2]), 'workerRecords')
        self.assertEqual(label(chunks[3]), 'workerRecords >')        # held by a listed chunk
        self.assertEqual(label(chunks[4]), 'gThreadTable >')          # held by a small container
        self.assertEqual(label(self.census['blocks'][0]), 'staticGeometryPool')

    def test_table(self):
        text = mc.table(self.peaks, self.census, self.symbols, {'.text': 13347432, '.bss': 8875588}, 10)
        self.assertIn('JKR arena (game heaps)', text)
        self.assertIn('ARAM stand-in', text)
        self.assertIn('workerRecords', text)
        self.assertIn('staticGeometryPool', text)
        self.assertIn('census took 41 ms', text)
        native = [l for l in text.splitlines() if 'native chunks of 16 KiB or more' in l][0]
        self.assertIn(f'{(1088504 + 65536 + 32768) / 1024:10.0f}', native)

    def test_no_census(self):
        peaks, census = mc.parse_report('[memory peaks]\nregion_bytes=1\n')
        self.assertNotIn('libc', census)


if __name__ == '__main__':
    unittest.main()
