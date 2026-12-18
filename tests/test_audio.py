import importlib
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import MagicMock, patch

import numpy as np
import soundfile as sf


class Audio(unittest.TestCase):
    def setUp(self):
        modules = {"sounddevice": MagicMock(), "LogManager": MagicMock()}
        with patch.dict(sys.modules, modules):
            self.audio = importlib.import_module("SystemRecord")
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "mixed.wav"
        self.clock = self.enterContext(patch.object(self.audio, "perf_counter"))

    def block(self, name, start, samples, rate=100, current=600, age=0.01):
        track = self.audio._inputs.setdefault(name, self.audio.Input(name, rate))
        if track.started is None:
            track.started = start - 0.1
        self.clock.return_value = start + age
        timing = SimpleNamespace(currentTime=current, inputBufferAdcTime=current - age)
        track.callback(np.asarray(samples, dtype="float32"), len(samples), timing, False)
        return track

    def save(self, mic=True, system=True):
        first, warnings = self.audio.save_audio(self.path, mic, system, video_start=4.5)
        data, _ = sf.read(self.path, always_2d=True)
        return first, warnings, data

    def test_microphone_only(self):
        self.block("microphone", 5, np.full((125, 1), 0.25))
        start, warnings, samples = self.save(system=False)
        self.assertAlmostEqual(start, 5)
        self.assertFalse(warnings)
        self.assertEqual(samples.shape, (125, 1))
        np.testing.assert_array_equal(samples, 0.25)

    def test_system_only(self):
        source = np.tile([0.25, -0.5], (50, 1))
        self.block("system", 6, source)
        _, warnings, samples = self.save(mic=False)
        self.assertFalse(warnings)
        np.testing.assert_array_equal(samples, source)

    def test_delayed_system_preserves_both_tails(self):
        self.block("microphone", 5, np.full((120, 1), 0.25))
        self.block("system", 5.1, np.tile([0.5, -0.5], (130, 1)), current=90000)
        first, warnings, samples = self.save()
        self.assertAlmostEqual(first, 5)
        self.assertFalse(warnings)
        self.assertEqual(samples.shape, (140, 2))
        np.testing.assert_array_equal(samples[:10], 0.25)
        np.testing.assert_array_equal(samples[10:120], np.tile([0.375, -0.125], (110, 1)))
        np.testing.assert_array_equal(samples[120:], np.tile([0.5, -0.5], (20, 1)))

    def test_non_overlapping_delayed_microphone(self):
        self.block("system", 5, np.full((20, 2), 0.25))
        self.block("microphone", 7, np.full((40, 1), 0.5))
        _, warnings, samples = self.save()
        self.assertIn("did not overlap", warnings[0])
        self.assertEqual(samples.shape, (240, 2))
        np.testing.assert_array_equal(samples[:20], 0.25)
        np.testing.assert_array_equal(samples[20:200], 0)
        np.testing.assert_array_equal(samples[200:], 0.5)

    def test_empty_or_missing_input(self):
        for empty in ("system", "microphone"):
            other = "system" if empty == "microphone" else "microphone"
            self.block(other, 5, np.full((40, 2 if other == "system" else 1), 0.25))
            self.audio._inputs[empty] = self.audio.Input(empty, 100)
            _, warnings, samples = self.save()
            self.assertIn(empty, warnings[0])
            np.testing.assert_array_equal(samples, 0.25)

    def test_both_empty_allow_video_save_without_fake_audio(self):
        self.audio._inputs["system"] = self.audio.Input("system", 100)
        first, warnings = self.audio.save_audio(self.path)
        self.assertIsNone(first)
        self.assertFalse(self.path.exists())
        self.assertIn("microphone", warnings[0])
        self.assertIn("system", warnings[1])

    def test_invalid_adc_time_does_not_create_giant_offset(self):
        for adc in (0, None, float("nan"), -2000, 9801):
            track = self.audio.Input("microphone", 100)
            self.audio._inputs["microphone"] = track
            self.clock.return_value = 100
            track.started = 99
            timing = SimpleNamespace(currentTime=9800, inputBufferAdcTime=adc)
            track.callback(np.full((10, 1), 0.25), 10, timing, False)
            self.block("system", 99.9, np.full((10, 2), 0.5))
            first, warnings, samples = self.save()
            self.assertAlmostEqual(first, 99.9)
            self.assertEqual(track.invalid, 1)
            self.assertFalse(warnings)
            self.assertEqual(samples.shape, (10, 2))
            np.testing.assert_array_equal(samples, 0.375)

    def test_drift_correction_for_one_hour(self):
        # Accelerated clock with a small sample rate. Each device has its own drift.
        for name, drift in (("microphone", 0.0002), ("system", -0.0002)):
            for second in range(3600):
                data = np.zeros((100, 1 if name == "microphone" else 2))
                # A simultaneous click occurs at different device sample indices.
                index = round(350000 / (1 + drift)) - second * 100
                if 0 <= index < 100:
                    data[index] = 0.5
                self.block(name, 5 + second * (1 + drift), data)
        first, warnings, samples = self.save()
        self.assertAlmostEqual(first, 5)
        self.assertFalse(warnings)
        self.assertEqual(len(samples), 360072)
        peaks = np.flatnonzero(samples[:, 0] > 0.1)
        np.testing.assert_array_equal(peaks, [350000])
        self.assertGreater(samples[350000, 0], 0.48)

    def test_stop_both_before_close_even_on_error(self):
        events = []
        for name in ("microphone", "system"):
            t = self.audio.Input(name, 100)
            self.audio._inputs[name] = t
            t.stream = MagicMock()
            t.stream.stop.side_effect = lambda name=name: events.append(("stop", name))
            t.stream.close.side_effect = lambda name=name: events.append(("close", name))
        self.audio._inputs["microphone"].stream.stop.side_effect = RuntimeError("unplugged")
        with self.assertRaisesRegex(RuntimeError, "unplugged"):
            self.audio.stop_audio()
        self.assertEqual(events, [("stop", "system"), ("close", "microphone"), ("close", "system")])

    def test_device_start_callbacks_and_repeated_stop_at_44100(self):
        for run in range(2):
            streams = []

            def open_stream(**kwargs):
                stream = MagicMock()
                streams.append(stream)

                def deliver():
                    channels = kwargs["channels"]
                    data = np.full((1024, channels), 0.25, dtype=np.float32)
                    timing = SimpleNamespace(currentTime=7000, inputBufferAdcTime=0)
                    self.clock.return_value += 1024 / 44100
                    kwargs["callback"](data, 1024, timing, False)

                stream.start.side_effect = deliver
                return stream

            self.audio.sd.InputStream.side_effect = open_stream
            self.clock.return_value = 10.0 + run
            self.audio.start_recording_mic(0)
            self.clock.return_value = 10.01 + run
            self.audio.start_recording_system(1)
            self.audio.stop_audio()
            for stream in streams:
                stream.stop.assert_called_once()
                stream.close.assert_called_once()
            first, warnings, samples = self.save()
            self.assertAlmostEqual(first, 10.0 + run)
            self.assertFalse(warnings)
            self.assertEqual(samples.shape, (1465, 2))
            np.testing.assert_array_equal(samples, 0.25)
            self.assertFalse(self.audio._inputs)
