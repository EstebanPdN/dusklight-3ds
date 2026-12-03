import csv
import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from report_forge_situations import CLOCK, report, situations, windows


class ForgeSituationsTest(unittest.TestCase):
    def test_single_stall_is_distinct_from_sustained_slow_frames(self):
        worst, sustained = windows([CLOCK * 2] + [CLOCK // 30] * 80)
        self.assertLess(worst[0], 20)
        self.assertIsNone(sustained)
        self.assertIsNotNone(windows([CLOCK // 16] * 40)[1])
        self.assertEqual(windows([CLOCK // 16] * 20), (None, None))

    def test_each_visit_uses_its_own_outcome(self):
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            files = {}

            def write(name, columns, rows):
                path = folder / name
                with path.open('w', newline='') as out:
                    writer = csv.writer(out)
                    writer.writerow(columns.split())
                    writer.writerows(rows)
                files[name] = {'sha256': hashlib.sha256(path.read_bytes()).hexdigest()}

            phases = ['loading', 'play', 'play', 'loading', 'still']
            write('play-frames.csv', 'frame stage room scenario phase scene_flags submit_tick proc item yaw exec_ms gpu_ms draws',
                  [(i, 'F_SP00', 0, 3, phase, 0, (CLOCK // 30) * i, 111, 255, 0, 20, 15, 100)
                   for i, phase in enumerate(phases, 1)])
            write('frames.csv', 'frame flags', [(i, int(i == 3)) for i in range(1, 6)])
            write('summary.csv', 'zone stage room point form status',
                  [(3, 'F_SP00', 0, 99, 'human', status) for status in ['unexpected-transition', 'pass']])
            keys = [key for key, _, _ in situations(folder, {'files': files}) if key]
            self.assertEqual([key[-1] for key in keys], ['0', '1', '0'])
            self.assertIn('unexpected-transition, visit 1', keys[0][1])
            self.assertIn('pass, visit 2', keys[-1][1])
            # A scripted throw can occur during a camera hold.
            receipt = {'files': files, 'run': folder.name, 'state': 'passed',
                       'cia_sha256': 'build', 'source_sha256': 'source'}
            (folder / 'receipt.json').write_text(json.dumps(receipt))
            phases = {row[3] for row in report(folder, 'test', player_states=True)}
            self.assertIn('still / GRAB_THROW / NONE mean', phases)


if __name__ == '__main__':
    unittest.main()
