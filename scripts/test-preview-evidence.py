import importlib.util
import unittest
from pathlib import Path
from unittest.mock import patch

import live_presentmon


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


class PresentMonEvidenceTests(unittest.TestCase):
    def setUp(self):
        self.calls = [dict(present_call_qpc=100*i, present_return_qpc=100*i+10,
                           present_count=10+i, video_index=i-1, video_pts_ms=i*33) for i in (1, 2, 3)]
        self.events = [dict(ProcessID=58, Runtime="DXGI", SwapChainAddress="A", QPCTime=t,
                            PresentMode="Composed: Flip", Dropped=str(drop), msUntilDisplayed=ms)
                       for t, drop, ms in [(202, 1, 0), (305, 0, 1)]]

    def join(self, events):
        return live_presentmon.correlate(self.calls, {11, 12}, events, 58, 1000)

    def test_pid_qpc_and_chain_are_all_required(self):
        alien = self.events[0]
        rows = self.join(self.events + [dict(alien, ProcessID=59, QPCTime=102),
                                        dict(alien, QPCTime=111),
                                        dict(alien, QPCTime=101, SwapChainAddress="B")])
        self.assertEqual([r["status"] for r in rows], ["missing", "dropped", "displayed"])
        self.assertFalse(rows[2]["dxgi_observed"])
        self.assertEqual(rows[2]["display_qpc"], 306)

    def test_duplicate_or_equally_likely_matches_cannot_be_used(self):
        self.assertEqual(self.join(self.events + [self.events[0]])[1]["status"], "unresolved")
        with self.assertRaises(ValueError):
            self.join(self.events + [dict(e, SwapChainAddress="B") for e in self.events])
        self.assertEqual(self.join([dict(self.events[1], msUntilDisplayed="NA")])[2]["status"], "unresolved")

    def measure(self, ids=(1, 2, 3), points=9):
        tables = {".presentmon.csv": self.events,
                  ".visibility.csv": [dict(qpc=210, points=str(points), foreground="1", visible="1")],
                  ".desktop.csv": [dict(sample_status="marker", protected_content=0, marker_id=i,
                                        qpc_ticks=i*100+19) for i in ids]}
        with patch.object(Path, "read_text", side_effect=['{"pid":58,"exit":0}', ""]), \
                patch.object(live_presentmon, "read_rows", lambda path: tables[path.name.removeprefix("case")]):
            data, pixels = live_presentmon.evidence(Path("case.mkv"), self.calls, {11, 12}, 1000)
        return dict(data, frames=3), pixels

    def test_desktop_stamp_resolves_an_incorrect_drop_but_keeps_the_conflict(self):
        data, pixels = self.measure()
        self.assertEqual(pixels, {11, 12, 13})
        self.assertEqual(data["pm_dropped_on_desktop"], 1)
        self.assertEqual(data["pm_missing_on_desktop"], 1)
        self.assertEqual(data["dxgi_missing_on_desktop"], 1)
        live_presentmon.check_coverage(data)

    def test_obstructed_or_incomplete_records_cannot_certify_playback(self):
        for data, _ in (self.measure((1, 3)), self.measure((2, 3)), self.measure(points=6)):
            with self.assertRaises(ValueError):
                live_presentmon.check_coverage(data)
        with self.assertRaises(ValueError):
            live_presentmon.check_coverage(dict(self.measure()[0], pm_missing_after_first=1))
        with self.assertRaises(ValueError):
            self.measure((1, 3, 2))


if __name__ == '__main__':
    unittest.main()
