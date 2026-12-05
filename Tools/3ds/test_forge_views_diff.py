import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import forge_common as fc
import forge_views_diff as fv
from forge_fixture import make_run, read_png_size, write_bmp

STILL = [dict(phase='still', count=500, ms=40.0)]


def picture(shift=0, patch=None):
    def pixel(x, y):
        if patch and patch[0] <= x < patch[2] and patch[1] <= y < patch[3]:
            return (255, 255, 0)
        return ((x * 6 + shift) % 256, (y * 10) % 256, 90)
    return pixel


def run_with_views(folder, pose=None, pixel_for_view=None, **kw):
    folder = make_run(folder, STILL, views=pose or True, **kw)
    for view in range(4):
        write_bmp(folder / f'view-{view}.bmp', 40, 24, pixel_for_view or picture())
    return folder


class ViewsDiffTest(unittest.TestCase):
    def test_bmp_orientation_and_padding(self):
        with tempfile.TemporaryDirectory() as d:
            for bottom_up in (True, False):
                path = Path(d) / f'x{bottom_up}.bmp'
                write_bmp(path, 7, 3, lambda x, y: (x * 30, y * 80, 5), bottom_up=bottom_up)   # width 7: needs row padding
                width, height, rows = fv.read_bmp(path)
                self.assertEqual((width, height), (7, 3))
                self.assertEqual(tuple(rows[2][6 * 3:6 * 3 + 3]), (180, 160, 5))        # x = 6, y = 2 from the top
                self.assertEqual(tuple(rows[0][0:3]), (0, 0, 5))

    def test_identical_and_changed_pictures(self):
        with tempfile.TemporaryDirectory() as d:
            a = run_with_views(Path(d) / 'a')
            b = run_with_views(Path(d) / 'b', pixel_for_view=picture(patch=(0, 0, 10, 12)))
            same = fv.compare_run_views(fc.Run(a), fc.Run(a))
            self.assertEqual([r['percent_differing'] for r in same], [0.0] * 4)
            changed = fv.compare_run_views(fc.Run(a), fc.Run(b), Path(d) / 'out')
            self.assertAlmostEqual(changed[0]['percent_differing'], 100.0 * 120 / 960, places=1)
            self.assertEqual(changed[0]['bounding_box'], (0, 0, 9, 11))
            png = Path(d) / 'out' / 'view-0-diff.png'
            self.assertEqual(read_png_size(png), (40 * 3 + 8, 24 + 11))

    def test_threshold_ignores_small_differences(self):
        with tempfile.TemporaryDirectory() as d:
            a = run_with_views(Path(d) / 'a')
            b = run_with_views(Path(d) / 'b', pixel_for_view=picture(shift=5))
            self.assertGreater(fv.compare_run_views(fc.Run(a), fc.Run(b), threshold=2)[0]['percent_differing'], 90)
            self.assertEqual(fv.compare_run_views(fc.Run(a), fc.Run(b), threshold=16)[0]['percent_differing'], 0.0)

    def test_refuses_different_pose(self):
        with tempfile.TemporaryDirectory() as d:
            a = run_with_views(Path(d) / 'a')
            moved = run_with_views(Path(d) / 'b', pose=lambda view: (140.0, 5.0, 200.0, 10.0 * view))
            turned = run_with_views(Path(d) / 'c', pose=lambda view: (100.0, 5.0, 200.0, 10.0 * view + 6))
            for other in (moved, turned):
                result = fv.compare_run_views(fc.Run(a), fc.Run(other))
                self.assertTrue(all(r['status'] == 'refused' for r in result))
            self.assertIn('position differs by 40.0', fv.compare_run_views(fc.Run(a), fc.Run(moved))[0]['reason'])
            self.assertIn('yaw differs by 6.00', fv.compare_run_views(fc.Run(a), fc.Run(turned))[0]['reason'])
            forced = fv.compare_run_views(fc.Run(a), fc.Run(moved), pose_check=False)
            self.assertEqual(forced[0]['status'], 'compared')
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(fv.main([str(a), str(moved)]), 3)
                self.assertEqual(fv.main([str(a), str(a)]), 0)

    def test_missing_views_csv_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            a = run_with_views(Path(d) / 'a')
            b = run_with_views(Path(d) / 'b')
            (b / 'views.csv').unlink()
            self.assertEqual(fv.compare_run_views(fc.Run(a), fc.Run(b))[0]['status'], 'refused')

    def test_garbage_file_is_an_error(self):
        with tempfile.TemporaryDirectory() as d:
            a = run_with_views(Path(d) / 'a')
            (a / 'view-0.bmp').write_bytes(b'not a picture')
            with self.assertRaises(fv.ViewError):
                fv.compare_run_views(fc.Run(a), fc.Run(a))


if __name__ == '__main__':
    unittest.main()
