import os
import subprocess
from pathlib import Path
from threading import RLock
from time import perf_counter

import DirManager as paths
from LogManager import log
from NativeRecorder import NativeRecorder
from ScreenRecord import start_recording, stop_recording
from SystemRecord import (start_recording_mic, start_recording_system, stop_audio,
                          find_mic, find_stereo_mix, save_audio)

_lock = RLock()
_active = False
_session_settings = None
_native = None
_preserve = False
_audio_delay_ms = 0
_video_start = 0
_audio_warnings = []


def normalize_region(area: dict, monitor: dict | None = None) -> dict:
    """Keep the top-left physical pixel and trim only the right/bottom edges."""
    result = {}
    for axis, size in (("left", "width"), ("top", "height")):
        origin, length = area.get(axis), area.get(size)
        if type(origin) is not int or not -2**31 <= origin < 2**31:
            raise ValueError(f"Invalid capture region {axis}: {origin}")
        if type(length) is not int or not 2 <= length <= 16384:
            raise ValueError(f"Invalid capture region {size}: {length}")
        end = origin + length
        if monitor is not None:
            origin = max(origin, monitor[axis])
            end = min(end, monitor[axis] + monitor[size])
        if end - origin < 2:
            raise ValueError("Select at least two pixels on each axis within one monitor")
        result[axis] = origin
        result[size] = (end - origin) // 2 * 2
    log(log_type="REGION", original=f"{area['width']}x{area['height']}",
        normalized=f"{result['width']}x{result['height']}", left=result["left"], top=result["top"])
    return result


def record(settings: dict, region: dict) -> None:
    global _native, _active, _session_settings, _preserve, _video_start, _audio_delay_ms
    with _lock:
        if _active:
            raise RuntimeError("Already recording")
        fps = int(settings["fps"])
        if not 1 <= fps <= 240:
            raise ValueError("Expected 1..240 FPS")
        region = normalize_region(region)
        _audio_warnings.clear()
        devices = []
        for enabled, name, find, start in (
                (settings["micro"], "microphone", find_mic, start_recording_mic),
                (settings["volume"], "system", find_stereo_mix, start_recording_system)):
            if enabled:
                try:
                    devices.append((name, start, find()))
                except (RuntimeError, OSError) as exc:
                    _warn(f"{name} unavailable: {exc}")
        if _audio_warnings and not devices:
            raise RuntimeError(", ".join(_audio_warnings))
        paths.generate_time_id()
        paths.config_cap_dir()
        _preserve = False
        avi = Path(paths.video_cap())
        avi.parent.mkdir(parents=True, exist_ok=True)
        try:
            engine = NativeRecorder(paths.BASE_DIR)
        except (OSError, AttributeError) as exc:
            log(level="warning", log_type="VIDEO", message=f"Native load failed: {exc}")
        else:
            for pipeline in ("gpu_nv12", "v2"):
                try:
                    engine.start(avi.with_suffix(".mp4"), region, fps, pipeline)
                except (OSError, RuntimeError) as exc:
                    log(level="warning", log_type="VIDEO", pipeline=pipeline,
                        message=f"Initialization failed: {exc}")
                    continue
                _native = engine
                paths.types["video"] = str(avi.with_suffix(".mp4"))
                break
        if _native is None:
            pipeline = "python"
            try:
                _video_start = start_recording(str(avi), region, fps)
            except Exception as exc:
                log(level="error", log_type="VIDEO", pipeline=pipeline, message=str(exc))
                raise
        else:
            _video_start = perf_counter()
        log(log_type="VIDEO", pipeline=pipeline, requested_fps=fps,
            start_s=_video_start, clock="perf_counter_seconds",
            anchor="first_frame" if _native is None else "native_start_return")
        _audio_delay_ms = 0
        _session_settings = settings.copy()
        _active = True
        started = 0
        for name, start, device in devices:
            try:
                start(device)
                started += 1
            except Exception as exc:
                _warn(f"{name} initialization failed: {exc}")
        if devices and not started:
            _preserve = True
            try:
                stop_audio()
            finally:
                _stop_video()
            raise RuntimeError(", ".join(_audio_warnings))


def _warn(message):
    _audio_warnings.append(message)
    log(level="warning", log_type="AUDIO", message=message)


def _stop_video():
    global _active, _native, _video_start
    end = perf_counter()
    try:
        if _native is None:
            stop_recording()
            clock = "perf_counter"
        else:
            stats = _native.stop()
            log(log_type="NATIVE", **stats)
            clock = "steady_clock elapsed_us"
            # The native epoch predates the DLL's return. Anchor its elapsed
            # duration to our stop request, before draining the encoder.
            if stats.get("elapsed_us", 0) > 0:
                _video_start = end - stats["elapsed_us"] / 1e6
        log(log_type="VIDEO_CLOCK", clock="perf_counter_seconds", source=clock,
            start_s=_video_start, end_s=end, duration_s=end - _video_start)
    except Exception as exc:
        log(level="error", log_type="VIDEO", message=str(exc))
        raise
    finally:
        _active = False
        _native = None


def stop_record(settings: dict) -> list[str]:
    global _preserve, _audio_delay_ms
    with _lock:
        if not _active:
            return []
        mic, system = _session_settings["micro"], _session_settings["volume"]
        _preserve = True
        if mic or system:
            try:
                stop_audio()
            except Exception as exc:
                _warn(f"Audio shutdown error: {exc}")
        try:
            _stop_video()
        finally:
            if mic or system:
                try:
                    first, warnings = save_audio(paths.audio_cap(), mic, system,
                                                 video_start=_video_start)
                    for message in warnings:
                        _warn(message)
                    if first is not None:
                        _audio_delay_ms = max(0, round((first - _video_start) * 1000))
                        log(log_type="AUDIO_SYNC", video_start_s=_video_start,
                            audio_start_s=first, delay_ms=_audio_delay_ms)
                except Exception as exc:
                    log(level="error", log_type="AUDIO", message=str(exc), video=paths.video_cap())
                    raise
        _preserve = False
        return _audio_warnings.copy()


def clean_recording():
    with _lock:
        if _active:
            stop_record(_session_settings)
            log(log_type="RECORDING", message="Interrupted recording retained", file=paths.video_cap())
        elif not _preserve:
            _remove_preview()
            paths.clean_cap()


def preview_video():
    with _lock:
        if _active:
            raise RuntimeError("Recording in progress")
        source = Path(paths.video_cap())
        if not paths.is_file_cap_exists("audio"):
            return str(source)
        preview = source.with_suffix(".preview.mp4")
        if not preview.exists():
            temporary = source.with_suffix(".pending.mp4")
            try:
                _export(str(temporary), True)
                temporary.replace(preview)
            finally:
                temporary.unlink(missing_ok=True)
        return str(preview)


def _remove_preview():
    try:
        Path(paths.video_cap()).with_suffix(".preview.mp4").unlink(missing_ok=True)
    except OSError as exc:
        log(level="warning", log_type="PREVIEW", message=str(exc))


def save_video(filename: str) -> None:
    global _preserve
    with _lock:
        if _active:
            raise RuntimeError("Recording in progress")
        _preserve = True
        if not paths.is_file_cap_exists("video"):
            raise FileNotFoundError(paths.video_cap())
        out = paths.combine_filename_with_dir(paths.correct_name(filename))
        audio = paths.is_file_cap_exists("audio")
        _export(out, audio)
        if audio:
            paths.remove_cap("audio")
        _remove_preview()
        paths.remove_cap("video")
        _preserve = False


def _export(out, audio):
    ext = Path(out).suffix.lower()
    codecs = {".mp4": ("libx264", "aac"), ".webm": ("libvpx-vp9", "libopus"),
              ".ogg": ("libtheora", "libvorbis")}
    if ext not in codecs:
        raise ValueError(f"Unsupported format: {ext}")
    video, sound = codecs[ext]
    source = paths.video_cap()
    if ext == ".mp4" and Path(source).suffix == ".mp4":
        video = "copy"  # Native captures are always H.264.
    cmd = [os.path.join(paths.BASE_DIR, "ffmpeg/bin/ffmpeg.exe"),
           "-nostdin", "-n", "-v", "error", "-xerror", "-i", source]
    if audio:
        cmd += ["-i", paths.audio_cap(), "-c:a", sound]
        if _audio_delay_ms:
            cmd += ["-af", f"adelay={_audio_delay_ms}:all=1"]
    else:
        cmd += ["-an"]
    cmd += ["-c:v", video]
    if ext == ".mp4":
        cmd += ["-movflags", "+faststart"]
    try:
        subprocess.run([*cmd, out], check=True, stderr=subprocess.PIPE,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))
        if not os.path.getsize(out):
            raise OSError("Empty export")
    except subprocess.CalledProcessError as exc:
        log(level="error", log_type="EXPORT", message=exc.stderr.decode(errors="replace"))
        raise
    log(log_type="EXPORT", file=out, vcodec=video)


def merge_video_audio(out: str) -> None:
    _export(out, True)


def convert_video_no_audio(out: str) -> None:
    _export(out, False)
