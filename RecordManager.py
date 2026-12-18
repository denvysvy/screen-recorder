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
                          find_mic, find_stereo_mix, save_audio, audio_start)

_lock = RLock()
_active = False
_native = None
_preserve = False
_audio_delay_ms = 0
_video_start = 0


def record(settings: dict, region: dict) -> None:
    global _native, _active, _preserve, _video_start, _audio_delay_ms
    with _lock:
        if _active:
            raise RuntimeError("Already recording")
        mic, sound = config_audio(settings["micro"], settings["volume"])
        fps = int(settings["fps"])
        paths.generate_time_id()
        paths.config_cap_dir()
        _preserve = False
        avi = Path(paths.video_cap())
        avi.parent.mkdir(parents=True, exist_ok=True)
        try:
            engine = NativeRecorder(paths.BASE_DIR)
            engine.start(avi.with_suffix(".mp4"), region, fps)
        except (OSError, AttributeError, RuntimeError) as exc:
            log(level="warning", log_type="VIDEO", message=f"Python fallback: {exc}")
            start_recording(str(avi), region, fps, debag=True)
        else:
            _native = engine
            paths.types["video"] = str(avi.with_suffix(".mp4"))
        _video_start = perf_counter()
        _audio_delay_ms = 0
        _active = True
        try:
            if mic is not None:
                start_recording_mic(mic)
            if sound is not None:
                start_recording_system(sound)
        except Exception:
            _preserve = True
            try:
                stop_audio()
            finally:
                _stop_video()
            raise


def _stop_video():
    global _active, _native
    try:
        if _native is None:
            stop_recording()
        else:
            log(log_type="NATIVE", **_native.stop())
    finally:
        _active = False
        _native = None


def stop_record(settings: dict) -> None:
    global _preserve, _audio_delay_ms
    with _lock:
        if not _active:
            return
        audio = settings["micro"] or settings["volume"]
        _preserve = True
        try:
            if audio:
                stop_audio()
                first = audio_start(settings["micro"], settings["volume"])
                if first is not None and _native is not None:
                    _audio_delay_ms = max(0, round((first - _video_start) * 1000))
        finally:
            try:
                _stop_video()
            finally:
                if audio:
                    save_audio(paths.audio_cap(), settings["micro"], settings["volume"])
        _preserve = False


def clean_recording():
    with _lock:
        if not _preserve and not _active:
            paths.clean_cap()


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
        paths.remove_cap("video")
        _preserve = False


def config_audio(isMic: bool, isSound: bool):
    return find_mic() if isMic else None, find_stereo_mix() if isSound else None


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
