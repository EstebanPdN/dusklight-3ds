import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_latency as fl
from forge_fixture import make_run

MS = fc.CLOCK / 1000.0
START = 10_000_000_000
FIRST = 'frame logic_tick system_tick event id code detail x y z call_ms'.split()


def event(frame, ms_from_start, kind, code, detail=0):
    return [frame, frame, int(START + ms_from_start * MS), kind, 0 if kind == 'pad_change' else 46, code, detail, 0, 0, 0, 0]


class LatencyTest(unittest.TestCase):
    def run_with(self, d, events, **kw):
        return fc.Run(make_run(Path(d) / 'r', [dict(phase='action', count=60, ms=30.0)], events=events, **kw))

    def test_rising_bits(self):
        self.assertEqual(fl.rising_bits(0x08000100, 0x100), 0x100)
        self.assertEqual(fl.rising_bits(0x08000000, 0x100), 0)       # a release: the bit is not held
        self.assertEqual(fl.bit_names(0x300), ['R', 'L'])

    def test_press_to_action(self):
        with tempfile.TemporaryDirectory() as d:
            events = [event(10, 300.0, 'pad_change', 0x100, 0x100), event(12, 365.0, 'player_action', 14, 255),
                      event(14, 430.0, 'pad_change', 0, 0x100),                           # release: not a press
                      event(20, 600.0, 'pad_change', 0x200, 0x200), event(20, 612.0, 'player_action', 15, 255),
                      event(40, 1200.0, 'pad_change', 0x1, 0x1)]                          # nothing answers it
            entries, source = fl.latencies(self.run_with(d, events))
            self.assertEqual(source, 'play-events.csv')
            self.assertEqual([e['button'] for e in entries], ['R', 'L', 'A'])
            self.assertEqual(entries[0]['pictures'], 2)
            self.assertAlmostEqual(entries[0]['ms'], 65.0, places=1)
            self.assertEqual(entries[1]['pictures'], 0)
            self.assertFalse(entries[2]['answered'])
            rows = {r['button']: r for r in fl.summarize(entries)}
            self.assertEqual(rows['A']['answered'], 0)
            self.assertIsNone(rows['A']['ms'])
            self.assertAlmostEqual(rows['R']['ms']['median'], 65.0, places=1)

    def test_next_press_of_another_button_ends_the_search(self):
        with tempfile.TemporaryDirectory() as d:
            events = [event(10, 300.0, 'pad_change', 0x100, 0x100), event(11, 330.0, 'pad_change', 0x300, 0x200),
                      event(12, 365.0, 'player_action', 15, 255)]
            entries, _ = fl.latencies(self.run_with(d, events))
            by = {e['button']: e for e in entries}
            self.assertFalse(by['R']['answered'])
            self.assertTrue(by['L']['answered'])

    def test_falls_back_to_the_pressed_column(self):
        with tempfile.TemporaryDirectory() as d:
            frames = dict(phase='action', count=60, ms=30.0, cols={'pressed': lambda i: '00000100' if i == 20 else '00000000'})
            folder = make_run(Path(d) / 'r', [frames], events=[event(23, 700.0, 'player_action', 14, 255)])
            run = fc.Run(folder)
            entries, source = fl.latencies(run)
            self.assertEqual(source, 'play-frames.csv pressed column')
            self.assertEqual(entries[0]['button'], 'R')
            self.assertEqual(entries[0]['pictures'], 2)      # index 20 is picture 21; the action is in picture 23

    def test_cli_json(self):
        with tempfile.TemporaryDirectory() as d:
            make_run(Path(d) / 'r', [dict(phase='action', count=60, ms=30.0)],
                     events=[event(10, 300.0, 'pad_change', 0x100, 0x100), event(11, 330.0, 'player_action', 14, 255)])
            out = io.StringIO()
            with contextlib.redirect_stdout(out):
                self.assertEqual(fl.main([d, '--json']), 0)
            self.assertEqual(json.loads(out.getvalue())[0]['buttons'][0]['button'], 'R')
            self.assertEqual(fl.main([str(Path(d) / 'nothing')]), 2)


if __name__ == '__main__':
    unittest.main()
