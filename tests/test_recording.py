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
        self.region = dict(left=-160, top=0, width=160, height=96)
        self.settings = dict(fps="60", micro=False, volume=False)

    def test_native(self):
        self.assertEqual(ctypes.sizeof(Stats), 112)
        with patch.object(rm, "NativeRecorder") as dll:
            dll.return_value.stop.return_value = {"captured": 10}
            rm.record(self.settings, self.region)
            self.assertTrue(rm.paths.video_cap().endswith(".mp4"))
            rm.stop_record(self.settings)
            dll.return_value.stop.assert_called_once()

    def test_native_audio_offset_and_device_zero(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "find_mic", return_value=0), \
                patch.object(rm, "start_recording_mic") as mic, patch.object(rm, "perf_counter", return_value=10), \
                patch.object(rm, "save_audio", return_value=(10.05, [])):
            dll.return_value.stop.return_value = {"captured": 10}
            self.settings["micro"] = True
            rm.record(self.settings, self.region)
            mic.assert_called_once_with(0)
            rm.stop_record(self.settings)
            self.assertEqual(rm._audio_delay_ms, 50)

    def test_fallback(self):
        with patch.object(rm, "NativeRecorder", side_effect=OSError()), \
                patch.object(rm, "start_recording", return_value=10.0) as start:
            rm.record(self.settings, self.region)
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

    def test_binding_and_repeated_sessions(self):
        api = Mock()
        api.recorder_start_ex.return_value = 0
        api.recorder_report.return_value = b"pipeline=gpu"

        def stop(ptr):
            stats = ctypes.cast(ptr, ctypes.POINTER(Stats)).contents
            stats.captured, stats.elapsed_us = 110, 2000000
            stats.dropped, stats.duplicated = 1, 10
            stats.encoder = b"h264_nvenc"
            return 0

        api.recorder_stop.side_effect = stop
        with patch.object(ctypes, "CDLL", return_value=api), patch.object(rm, "log") as log:
            for _ in range(3):
                rm.record(self.settings, self.region)
                self.assertEqual(api.recorder_start_ex.call_args.args,
                                 (rm.paths.video_cap().encode(), -160, 0, 160, 96, 60, 32, 0, 0))
                with self.assertRaises(RuntimeError):
                    rm.record(self.settings, self.region)
                rm.stop_record(self.settings)
                rm.stop_record(self.settings)
                result = next(c.kwargs for c in reversed(log.call_args_list)
                              if c.kwargs.get("log_type") == "NATIVE")
                self.assertEqual(result["capture_fps"], 55)
                self.assertEqual(result["pipeline"], "gpu_nv12")
                self.assertEqual(result["encoder"], "h264_nvenc")
                self.assertEqual((result["dropped"], result["duplicated"]), (1, 10))
        self.assertEqual(api.recorder_stop.call_count, 3)
        api.recorder_start.assert_not_called()

    def test_initialization_order(self):
        for legacy, failed in ((False, False), (True, False), (False, True)):
            api = Mock()
            if legacy:
                del api.recorder_start_ex
            else:
                api.recorder_start_ex.return_value = 1
            api.recorder_error.return_value = b"unavailable"
            api.recorder_start.return_value = int(failed)
            api.recorder_stop.return_value = 0
            del api.recorder_report
            with patch.object(ctypes, "CDLL", return_value=api), patch.object(rm, "start_recording", return_value=10.0) as start:
                rm.record(self.settings, self.region)
                rm.stop_record(self.settings)
                if not legacy:
                    api.recorder_start_ex.assert_called_once()
                api.recorder_start.assert_called_once()
                self.assertEqual(start.called, failed)
                self.assertEqual(api.recorder_stop.called, not failed)

    def test_invalid_regions(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "start_recording", return_value=10.0) as start:
            for region in ({}, dict(width=0), dict(height=-2), dict(left=2**32), dict(top=2.3)):
                with self.assertRaises(ValueError):
                    rm.record(self.settings, self.region | region if region else {})
            dll.assert_not_called()
            start.assert_not_called()

    def test_device_loss_preserves_partial_without_retry(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "start_recording", return_value=10.0) as start:
            dll.return_value.stop.side_effect = RuntimeError("device lost")
            rm.record(self.settings, self.region)
            partial = Path(rm.paths.video_cap())
            partial.touch()
            with self.assertRaisesRegex(RuntimeError, "device lost"):
                rm.stop_record(self.settings)
            rm.clean_recording()
            self.assertTrue(partial.exists())
            self.assertFalse(rm._active)
            dll.return_value.start.assert_called_once()
            start.assert_not_called()

    @unittest.skipUnless(shutil.which("ffmpeg"), "FFmpeg CLI")
    def test_preview_sync(self):
        import array
        import wave
        run = subprocess.run
        for seconds in (2, 600):
            src = self.root / f"clip{seconds}.mp4"
            rm.paths.types["video"] = str(src)
            run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
                 f"color=s=64x64:r=10:d={seconds}", "-vf",
                 f"drawbox=color=white:t=fill:enable='eq(n,1)+eq(n,{seconds*10-9})'", "-c:v", "libx264", str(src)], check=True)
            rm._audio_delay_ms = 100
            with wave.open(rm.paths.audio_cap(), "wb") as wav:
                wav.setparams((1, 2, 8000, 0, "NONE", ""))
                pulse = b"\x00\x40\x00\xc0" * 200
                wav.writeframes(pulse + bytes(16000 * (seconds - 1) - len(pulse)) + pulse)
            with patch.object(subprocess, "run", side_effect=lambda cmd, **kw: run(["ffmpeg", *cmd[1:]], **kw)):
                preview = rm.preview_video()
                self.assertEqual(preview, rm.preview_video())
            raw = subprocess.check_output(["ffmpeg", "-v", "error", "-i", preview,
                                           "-f", "s16le", "-ar", "8000", "-"])
            samples = array.array("h", raw)
            frames = subprocess.check_output(["ffmpeg", "-v", "error", "-i", preview,
                                              "-vf", "scale=1:1", "-pix_fmt", "gray", "-f", "rawvideo", "-"])
            self.assertEqual(len(frames), seconds * 10)
            for second in (0, seconds - 1):
                start = second * 8000
                onset = next(i for i, v in enumerate(samples[start:start+8000]) if abs(v) > 4000)
                flash = next(i for i, v in enumerate(frames[second*10:second*10+10]) if v > 200)
                self.assertAlmostEqual(onset / 8000, flash / 10, delta=0.02)
            self.assertTrue(src.exists())

    def test_shutdown_stops_and_keeps_interrupted_capture(self):
        with patch.object(rm, "NativeRecorder") as dll:
            dll.return_value.stop.return_value = {"captured": 10}
            rm.record(self.settings, self.region)
            source = Path(rm.paths.video_cap())
            source.touch()
            rm.clean_recording()
            self.assertTrue(source.exists())
            self.assertFalse(rm._active)
            dll.return_value.stop.assert_called_once()

    def test_audio_start_failure_stops_video(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "find_mic", return_value=0), \
                patch.object(rm, "start_recording_mic", side_effect=RuntimeError("busy")), \
                patch.object(rm, "start_recording") as fallback:
            dll.return_value.stop.return_value = {"captured": 1}
            with self.assertRaisesRegex(RuntimeError, "busy"):
                rm.record(self.settings | {"micro": True}, self.region)
            dll.return_value.stop.assert_called_once()
            self.assertFalse(rm._active)
            fallback.assert_not_called()

    def test_native_clock_uses_elapsed_microseconds_before_drain(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "find_mic", return_value=0), \
                patch.object(rm, "perf_counter", side_effect=[100.02, 3700.0]), \
                patch.object(rm, "save_audio", return_value=(100.075, [])) as save:
            dll.return_value.stop.return_value = {"elapsed_us": 3600000000}
            rm.record(self.settings | {"micro": True}, self.region)
            rm.stop_record(self.settings)
            self.assertEqual(save.call_args.kwargs["video_start"], 100)
            self.assertEqual(rm._audio_delay_ms, 75)

    def test_python_fallback_uses_frame_timestamp_and_surviving_audio(self):
        with patch.object(rm, "NativeRecorder", side_effect=OSError()), \
                patch.object(rm, "start_recording", return_value=100.25), \
                patch.object(rm, "find_mic", side_effect=RuntimeError("unplugged")), \
                patch.object(rm, "find_stereo_mix", return_value=0), \
                patch.object(rm, "start_recording_system") as start, \
                patch.object(rm, "save_audio", return_value=(100.5, ["No microphone samples"])):
            rm.record(self.settings | {"micro": True, "volume": True}, self.region)
            messages = rm.stop_record(self.settings)
            self.assertIn("unplugged", messages[0])
            self.assertIn("No microphone samples", messages)
            self.assertEqual(rm._audio_delay_ms, 250)
            start.assert_called_once_with(0)

    def test_failed_second_stream_keeps_first_and_reports_error(self):
        with patch.object(rm, "NativeRecorder") as dll, patch.object(rm, "find_mic", return_value=0), \
                patch.object(rm, "find_stereo_mix", return_value=1), \
                patch.object(rm, "start_recording_system", side_effect=RuntimeError("device busy")), \
                patch.object(rm, "save_audio", return_value=(100, [])) as save:
            dll.return_value.stop.return_value = {}
            rm.record(self.settings | {"micro": True, "volume": True}, self.region)
            messages = rm.stop_record(self.settings)
            self.assertIn("device busy", messages[0])
            save.assert_called_once()

    def test_normalize_physical_region(self):
        for width, height in ((1309, 742), (1308, 743), (1309, 743), (1308, 742)):
            with self.subTest(width=width, height=height):
                area = dict(left=29, top=198, width=width, height=height)
                normalized = rm.normalize_region(area)
                self.assertEqual(normalized, dict(left=29, top=198, width=1308, height=742))
                self.assertEqual(rm.normalize_region(normalized), normalized)
                self.assertEqual((area["width"], area["height"]), (width, height))

    def test_normalize_monitor_boundaries(self):
        monitor = dict(left=-2560, top=-360, width=2560, height=1440)
        for area, expected in (
                ((-1309, 337, 1309, 743), (-1309, 337, 1308, 742)),
                ((-101, 977, 109, 130), (-101, 977, 100, 102)),
                ((-2561, -361, 202, 202), (-2560, -360, 200, 200)),
                ((-2, 1078, 2, 2), (-2, 1078, 2, 2))):
            with self.subTest(area=area):
                crop = rm.normalize_region(dict(zip(monitor, area)), monitor)
                self.assertEqual(crop, dict(zip(monitor, expected)))
        for x in (-1, 0, 100):
            with self.assertRaises(ValueError):
                rm.normalize_region(dict(left=x, top=0, width=20, height=20), monitor)

    def test_windows_odd_crop_reaches_gpu_without_fallback(self):
        original = dict(left=29, top=198, width=1309, height=743)
        api = Mock()
        api.recorder_start_ex.return_value = api.recorder_stop.return_value = 0
        del api.recorder_report
        with patch.object(ctypes, "CDLL", return_value=api), patch.object(rm, "log") as log, \
                patch.object(rm, "start_recording") as python:
            rm.record(self.settings, original)
            rm.stop_record(self.settings)
            self.assertEqual(api.recorder_start_ex.call_args.args[1:], (29, 198, 1308, 742, 60, 32, 0, 0))
            api.recorder_start.assert_not_called()
            python.assert_not_called()
            log.assert_any_call(log_type="REGION", original="1309x743",
                                normalized="1308x742", left=29, top=198)

    def test_odd_crop_identical_for_all_engines(self):
        with patch.object(rm, "NativeRecorder") as dll, \
                patch.object(rm, "start_recording", return_value=10.0) as python:
            dll.return_value.start.side_effect = RuntimeError("no DXGI")
            area = dict(left=-1309, top=337, width=1309, height=743)
            rm.record(self.settings, area)
            rm.stop_record(self.settings)
            expected = dict(left=-1309, top=337, width=1308, height=742)
            self.assertEqual([call.args[1] for call in dll.return_value.start.call_args_list],
                             [expected, expected])
            self.assertEqual(python.call_args.args[1], expected)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "FFmpeg CLI")
    def test_normalized_preview_and_export_dimensions(self):
        area = rm.normalize_region(dict(left=29, top=198, width=1309, height=743))
        src = self.root / "crop.mp4"
        rm.paths.types["video"] = str(src)
        run = subprocess.run
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i",
             f"testsrc2=s={area['width']}x{area['height']}:r=10:d=0.3",
             "-c:v", "libx264", str(src)], check=True)
        run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "sine=d=0.3",
             rm.paths.audio_cap()], check=True)
        with patch.object(subprocess, "run", side_effect=lambda cmd, **kw: run(["ffmpeg", *cmd[1:]], **kw)):
            files = [rm.preview_video()]
            for ext in ("mp4", "webm", "ogg"):
                files.append(str(self.root / f"export.{ext}"))
                rm._export(files[-1], True)
        for file in files:
            with self.subTest(file=file):
                size = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0",
                                                "-show_entries", "stream=width,height",
                                                "-of", "csv=p=0", file], text=True)
                self.assertEqual(size.strip(), "1308,742")
