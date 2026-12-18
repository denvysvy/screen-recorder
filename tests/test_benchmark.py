import tempfile
import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from NativeRecorder import NativeRecorder

from native.benchmark import cases, summary


class Benchmark(unittest.TestCase):
    def test_dll_compatibility(self):
        for profile in (False, True):
            with tempfile.TemporaryDirectory() as root:
                dll = Path(root) / "native/build-msvc/Release/recorder_engine.dll"
                dll.parent.mkdir(parents=True)
                dll.touch()
                api = Mock()
                api.recorder_stop.return_value = 0
                if profile:
                    api.recorder_report.return_value = b"pipeline=v2"
                else:
                    del api.recorder_report
                with patch("NativeRecorder.c.CDLL", return_value=api) as load:
                    stats = NativeRecorder(root).stop()
                    load.assert_called_once_with(str(dll.resolve()))
                    self.assertEqual(stats.get("profile"), "pipeline=v2" if profile else None)

    def test_pairs(self):
        matrix = list(cases(2, True))
        self.assertEqual(len(matrix), 16)
        for i in range(0, len(matrix), 2):
            self.assertEqual(matrix[i][:-1], matrix[i+1][:-1])
            expected = ["serial", "v2"] if i < 8 else ["v2", "serial"]
            self.assertEqual([x[-1] for x in matrix[i:i+2]], expected)
        self.assertEqual([x[3] for x in list(cases(1, False))[::2]], [30, 60, 120])

    def test_counters(self):
        fields = summary("""DXGI requested physical pixels DPI=per-monitor-v2
h264_nvenc captured=42 encoded=60 dropped=2 duplicated=18 coalesced=3 elapsed_us=1000000
pipeline=v2 requested_fps=60 capture_fps=42 delivered_updates_s=42
frame_budget_ms=16.67 highest_measured_worker_time=processing
stage count mean_ms p95_ms max_ms total_ms
""")
        self.assertEqual(fields["encoder"], "h264_nvenc")
        self.assertEqual(fields["delivered_updates_s"], "42")
        self.assertNotIn("DPI", fields)
        with self.assertRaises(ValueError):
            summary("old binary")
