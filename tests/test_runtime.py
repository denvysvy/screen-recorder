import tempfile
import importlib
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, patch

import build


class Runtime(unittest.TestCase):
    def test_package_runtime(self):
        with tempfile.TemporaryDirectory() as root:
            base = Path(root)
            sdk = base / "sdk"
            target = base / "package"
            sdk.mkdir()
            target.mkdir()
            engine = base / "recorder_engine.dll"
            engine.write_bytes(b"release")
            for name in ("ffmpeg.exe", "avcodec-62.dll", "avutil-60.dll", engine.name):
                (sdk / name).write_bytes(b"sdk")
            listing = "\n".join(" V..... " + name for name in
                                ("libx264", "aac", "libvpx-vp9", "libopus", "libtheora", "libvorbis"))
            with patch.object(build.ctypes, "CDLL") as load, \
                    patch.object(build.subprocess, "check_output", return_value=listing) as cli:
                build.package_runtime(sdk, target, engine)
                load.assert_called_once()
                self.assertEqual((target / engine.name).read_bytes(), b"release")
                self.assertEqual(set(p.name for p in target.iterdir()), set(p.name for p in sdk.iterdir()))
                build.package_runtime(sdk, target, None)
                self.assertFalse((target / engine.name).exists())
                cli.return_value = ""
                with self.assertRaisesRegex(RuntimeError, "libtheora"):
                    build.package_runtime(sdk, target, None)

    def test_python_workers(self):
        import numpy as np
        with patch.dict(sys.modules, {key: MagicMock() for key in ("cv2", "mss", "LogManager")}):
            screen = importlib.import_module("ScreenRecord")
            region = dict(left=0, top=0, width=8, height=8)
            screen.mss.mss.return_value.__enter__.return_value.monitors = [region]
            writer = screen.cv2.VideoWriter.return_value
            writer.isOpened.return_value = False
            with self.assertRaisesRegex(RuntimeError, "MJPEG"):
                screen.start_recording("capture/test.avi", region)
            writer.isOpened.return_value = True
            with patch.object(screen, "capture_frame", side_effect=RuntimeError("grab failed")):
                with self.assertRaisesRegex(RuntimeError, "grab failed"):
                    screen.start_recording("capture/test.avi", region)
            with patch.object(screen, "capture_frame", return_value=np.zeros((8, 8, 3))):
                for _ in range(2):
                    screen.start_recording("capture/test.avi", region)
                    screen.stop_recording()
                    self.assertFalse(screen.writer_thread.is_alive())
                    self.assertFalse(screen.record_thread.is_alive())
