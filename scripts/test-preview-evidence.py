import importlib.util
import unittest
from pathlib import Path


spec = importlib.util.spec_from_file_location('verify_preview', Path(__file__).with_name('verify-preview.py'))
verify_preview = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verify_preview)


class DesktopGapTests(unittest.TestCase):
    def setUp(self):
        self.pixels = [(0, 10_000), (2, 26_667)]
        self.unreadable = [15_700]
        self.submissions = [
            {'marker_id': 1, 'present_count': 2, 'present_call_qpc': 13_500, 'dxgi_status': 0},
        ]
        self.flips = [{'present_count': 2, 'present_refresh_count': 3, 'sync_refresh_count': 3, 'sync_qpc': 15_555}]

    def confirmed(self):
        return verify_preview.corroborate_desktop_gaps(
            self.pixels, self.unreadable, self.submissions, self.flips, frequency=1_000_000, refresh=180.076)

    def test_unreadable_pixel_is_tied_to_exact_flip(self):
        self.assertEqual(self.confirmed(), [
            {'marker_id': 1, 'present_id': 2, 'refresh_count': 3, 'sync_qpc': 15_555, 'unreadable_sample_qpc': 15_700},
        ])

    def test_submission_alone_does_not_confirm_a_frame(self):
        self.flips.clear()
        self.assertEqual(self.confirmed(), [])

    def test_flip_must_match_present_id_and_refresh(self):
        for field, value in [('present_count', 3), ('sync_refresh_count', 4), ('sync_qpc', 28_000)]:
            with self.subTest(field=field):
                original = self.flips[0][field]
                self.flips[0][field] = value
                self.assertEqual(self.confirmed(), [])
                self.flips[0][field] = original

    def test_flip_needs_unreadable_sample_near_the_vblank(self):
        self.unreadable = [23_000]
        self.assertEqual(self.confirmed(), [])

    def test_reordered_desktop_pixels_are_not_repaired(self):
        self.pixels = [(2, 10_000), (0, 26_667)]
        self.assertEqual(self.confirmed(), [])

    def test_no_extrapolation_past_the_observed_desktop(self):
        self.pixels = [(2, 26_667), (3, 32_222)]
        self.assertEqual(self.confirmed(), [])


if __name__ == '__main__':
    unittest.main()
