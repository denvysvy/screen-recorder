"""Align independent PortAudio inputs on Python's monotonic clock (seconds)."""
from collections import deque
from math import isfinite
from statistics import median
from time import perf_counter

import numpy as np
import sounddevice as sd
import soundfile as sf

from LogManager import log

RATE = 44100
_inputs = {}


class Input:
    def __init__(self, name, rate):
        self.name = name
        self.rate = rate
        self.blocks = deque()
        self.frames = 0
        self.anchors = []
        self.status = set()
        self.stream = None
        self.started = None
        self.first_timing = None
        self.invalid = 0

    def callback(self, data, frames, timing, status):
        now = perf_counter()
        if status:
            self.status.add(str(status))
        if not frames:
            return
        # PortAudio clocks are stream-local. Only their difference is usable.
        # Windows hosts can leave ADC time zero or supply stale timestamps.
        current = getattr(timing, "currentTime", None)
        adc = getattr(timing, "inputBufferAdcTime", None)
        duration = frames / self.rate
        age = current - adc if current is not None and adc is not None else float("nan")
        if (not adc or not isfinite(age) or age <= 0 or
                age > now - self.started + duration or age > 1):
            self.invalid += 1
            sample = now - duration
            source = "callback_minus_block"
        else:
            sample = now - age
            source = "portaudio_delta"
        sample = max(self.started, sample)
        if self.first_timing is None:
            self.first_timing = (now, current, adc, source)
        self.anchors.append((self.frames, sample))
        self.frames += frames
        self.blocks.append(data.copy())

    def finalize(self):
        # Estimate clock rate from windows, not the stop call (which can block
        # on another device). Ignore short-term callback scheduling jitter.
        self.start = self.anchors[0][1]
        self.length = self.frames
        drift = 0.0
        if self.frames >= 30 * self.rate:
            window = min(len(self.anchors) // 2, 100)
            if window:
                def residual(points):
                    return median(t - n / self.rate for n, t in points)

                first, last = self.anchors[:window], self.anchors[-window:]
                span = median(n for n, _ in last) - median(n for n, _ in first)
                drift = (residual(last) - residual(first)) * self.rate / span
                if abs(drift) <= 0.005:
                    self.length = round(self.frames * (1 + drift))
                else:
                    self.status.add(f"Unreliable clock or dropped samples ({drift:.2%} deviation)")
        now, current, adc, source = self.first_timing
        log(log_type="AUDIO_CLOCK", input=self.name, clock="perf_counter_seconds",
            stream_start_s=self.started, callback_s=now, pa_current_s=current,
            pa_adc_s=adc, source=source, invalid_timestamps=self.invalid,
            start_s=self.start, last_block_s=self.anchors[-1][1],
            end_s=self.start + self.length / self.rate, sample_rate=self.rate,
            frames=self.frames, duration_s=self.length / self.rate,
            drift_ppm=round(drift * 1e6, 2), corrected_frames=self.length - self.frames)
        if self.invalid:
            log(level="warning", log_type="AUDIO_CLOCK", input=self.name,
                message="Invalid PortAudio timestamps, using callback time minus block duration",
                count=self.invalid)

    def chunks(self):
        # Resample only when a sustained rate difference was measured. Keep
        # interpolation continuous across blocks without a recording-sized copy.
        if self.length == self.frames:
            while self.blocks:
                yield self.blocks.popleft()
            return
        base = 0
        previous = None
        position = 0
        while self.blocks:
            block = self.blocks.popleft()
            end = base + len(block)
            limit = self.length if not self.blocks else (end - 1) * self.length // self.frames + 1
            x = np.arange(position, limit) * (self.frames / self.length)
            samples = block if previous is None else np.vstack((previous, block))
            indices = np.arange(end - len(samples), end)
            yield np.column_stack([np.interp(x, indices, channel) for channel in samples.T])
            previous = block[-1]
            base, position = end, limit


def _start(name, device, rate, channels):
    track = Input(name, rate)
    track.stream = sd.InputStream(device=device, samplerate=rate, channels=channels,
                                  blocksize=1024, callback=track.callback)
    track.started = perf_counter()
    try:
        track.stream.start()
    except Exception:
        try:
            track.stream.close()
        except Exception as exc:
            log(level="error", log_type="AUDIO", input=name, message=f"Close failed: {exc}")
        raise
    _inputs[name] = track
    log(log_type="AUDIO", input=name, device=device, start_request_s=track.started,
        ready_s=perf_counter(), clock="perf_counter_seconds", sample_rate=rate)


def start_recording_mic(device, fs=RATE, channels=1):
    _start("microphone", device, fs, channels)


def start_recording_system(device, fs=RATE, channels=2):
    _start("system", device, fs, channels)


def stop_audio():
    # Stop both before closing either. Closing a Windows driver may block.
    failures = []
    for operation in ("stop", "close"):
        for track in _inputs.values():
            if track.stream is None:
                continue
            try:
                getattr(track.stream, operation)()
            except Exception as exc:
                failures.append(f"{track.name} {operation}: {exc}")
            finally:
                log(log_type="AUDIO", input=track.name, operation=operation,
                    host_s=perf_counter(), frames=track.frames)
                if operation == "close":
                    track.stream = None
    if failures:
        raise RuntimeError("; ".join(failures))


# ---------------- DEVICE FINDERS ----------------

def find_mic() -> int:
    devices = sd.query_devices()
    for i, d in enumerate(devices):
        if d["max_input_channels"] >= 1 and "microphone" in d["name"].lower():
            log(log_type="FINDMIC", message="Found mic", name=d["name"], index=i)
            return i
    log(level="error", log_type="FINDMIC", message="Mic not found")
    raise RuntimeError("Mic not found")


def find_stereo_mix() -> int:
    devices = sd.query_devices()
    for i, d in enumerate(devices):
        if d["max_input_channels"] >= 2 and "stereo mix" in d["name"].lower():
            log(log_type="FINDSTEREO", message="Found stereo mix", name=d["name"], index=i)
            return i
    log(level="error", log_type="FINDSTEREO", message="Stereo Mix not found")
    raise RuntimeError("Stereo Mix not found")


# ---------------- SAVE ----------------

def _mix(output, tracks, rate, channels):
    # Write the union of the inputs in one-second windows. Silence fills gaps.
    # Average only where two inputs are present, preserving solo levels.
    windows = [(track.offset, iter(track.chunks())) for track in tracks]
    pending = [None] * len(windows)
    end = max(t.offset + t.length for t in tracks)
    for base in range(0, end, rate):
        size = min(rate, end - base)
        mixed = np.zeros((size, channels), dtype=np.float32)
        count = np.zeros((size, 1), dtype=np.uint8)
        for i, (pos, blocks) in enumerate(windows):
            while pos < base + size:
                block = pending[i] if pending[i] is not None else next(blocks, None)
                if block is None:
                    break
                n = min(len(block), base + size - pos)
                dest = slice(pos - base, pos - base + n)
                mixed[dest] += block[:n]
                count[dest] += 1
                pending[i] = block[n:] if n < len(block) else None
                pos += n
            windows[i] = (pos, blocks)
        mixed /= np.maximum(count, 1)
        output.write(mixed)


def save_audio(filename, ismic=True, issystem=True, *, video_start=None):
    tracks = []
    warnings = []
    for name, enabled in (("microphone", ismic), ("system", issystem)):
        track = _inputs.pop(name, None)
        if not enabled:
            continue
        if track is None or not track.frames:
            if track is not None:
                warnings.extend(f"{name}: {item}" for item in sorted(track.status))
            warnings.append(f"No {name} samples received")
            continue
        track.finalize()
        tracks.append(track)
        warnings.extend(f"{name}: {item}" for item in sorted(track.status))
    if not tracks:
        return None, warnings + ["No audio was captured. Video is available to save."]
    rate = tracks[0].rate
    if any(t.rate != rate for t in tracks):
        raise ValueError("Audio inputs require the same sample rate")
    start = min(t.start for t in tracks)
    for track in tracks:
        track.offset = round((track.start - start) * rate)
        log(log_type="AUDIO_SYNC", input=track.name, mix_offset_frames=track.offset,
            video_offset_s=None if video_start is None else track.start - video_start)
    if len(tracks) == 2:
        first, second = sorted(tracks, key=lambda t: t.offset)
        if first.length <= second.offset:
            warnings.append("Audio inputs did not overlap. Both retained with silence in the gap.")
    channels = max(track.blocks[0].shape[1] for track in tracks)
    with sf.SoundFile(filename, "w", samplerate=rate, channels=channels) as output:
        _mix(output, tracks, rate, channels)
        duration = output.tell() / rate
    log(log_type="AUDIO_SYNC", file=filename, clock="perf_counter_seconds",
        start_s=start, end_s=start + duration, duration_s=duration, channels=channels)
    return start, warnings
