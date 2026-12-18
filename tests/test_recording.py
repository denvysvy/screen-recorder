import ctypes
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import Mock, patch

# Isolate GUI, device and logging dependencies.
with patch.dict(sys.modules, {name: Mock() for name in
                              ("ScreenRecord", "SystemRecord", "LogManager", "tkinter")}):
    import RecordManager as rm
    from NativeRecorder import Stats


class Recording(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        for key in ("BASE_DIR", "CAPTURE_DIR", "directory"):
            self.enterContext(patch.object(rm.paths, key, str(self.root)))
        self.enterContext(patch.object(rm.paths, "types", {}))
        self.enterContext(patch.object(rm, "_preserve", False))
        self.enterContext(patch.object(rm, "_audio_delay_ms", 0))
        rm.paths.generate_time_id()
        rm.paths.config_cap_dir()
        self.settings = dict(fps="60", micro=False, volume=False)

    def test_native(self):
        self.assertEqual(ctypes.sizeof(Stats), 112)
        with patch.object(rm, "NativeRecorder") as dll:
            dll.return_value.stop.return_value = {"captured": 10}
            rm.record(self.settings, {})
            self.assertTrue(rm.paths.video_cap().endswith(".mp4"))
            rm.stop_record(self.settings)
            dll.return_value.stop.assert_called_once()

    def test_native_audio_offset_and_device_zero(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "find_mic", return_value=0), \
                patch.object(rm, "start_recording_mic") as mic, patch.object(rm, "perf_counter", return_value=10), \
                patch.object(rm, "audio_start", return_value=10.05):
            dll.return_value.stop.return_value = {"captured": 10}
            self.settings["micro"] = True
            rm.record(self.settings, {})
            mic.assert_called_once_with(0)
            rm.stop_record(self.settings)
            self.assertEqual(rm._audio_delay_ms, 50)

    def test_fallback(self):
        with patch.object(rm, "NativeRecorder", side_effect=OSError()), \
                patch.object(rm, "start_recording") as start:
            rm.record(self.settings, {})
            start.assert_called_once()
            self.assertTrue(rm.paths.video_cap().endswith(".avi"))
            rm.stop_record(self.settings)

    def test_failed_export_survives_exit(self):
        for file in rm.paths.types.values():
            Path(file).touch()
        failure = subprocess.CalledProcessError(1, "ffmpeg", stderr=b"failed")
        with patch.object(subprocess, "run", side_effect=failure):
            with self.assertRaises(subprocess.CalledProcessError):
                rm.save_video("test.mp4")
        rm.clean_recording()
        self.assertTrue(all(Path(f).exists() for f in rm.paths.types.values()))

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "FFmpeg CLI")
    def test_formats(self):
        # Exercise the actual export command with the local FFmpeg binary.
        run = subprocess.run

        def local(cmd, **kwargs):
            return run(["ffmpeg", *cmd[1:]], **kwargs)

        rm._audio_delay_ms = 50
        src = self.root / "video.mp4"
        rm.paths.types["video"] = str(src)
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "testsrc2=s=160x96:r=10:d=1",
             "-c:v", "libx264", str(src)], check=True)
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=d=1",
             rm.paths.audio_cap()], check=True)
        for ext, codec in (("mp4", "h264"), ("webm", "vp9"), ("ogg", "theora")):
            for audio in (False, True):
                out = str(self.root / f"out{audio}.{ext}")
                with patch.object(subprocess, "run", wraps=local) as call:
                    rm._export(out, audio)
                    cmd = call.call_args.args[0]
                    self.assertEqual("copy" in cmd, ext == "mp4")
                streams = subprocess.check_output([
                    "ffprobe", "-v", "error", "-show_entries", "stream=codec_name",
                    "-of", "csv=p=0", out], text=True).splitlines()
                self.assertIn(codec, streams)
                self.assertEqual(len(streams), 1 + audio)
