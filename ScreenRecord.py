import cv2
import numpy as np
import mss
import queue
import time
import threading
import os
from LogManager import log



capture_counter = 0
write_counter = 0
dropped_frames = 0
duplicated_frames = 0


stop_event = threading.Event()
video_queue = queue.Queue(maxsize=30)

record_thread = None
writer_thread = None




_errors = []
_ready = threading.Event()
_capture_done = threading.Event()
_started = 0


def _worker(action, *args):
    try:
        action(*args)
    except Exception as exc:
        _errors.append(exc)
        stop_event.set()
        _ready.set()
    finally:
        if action is record_screen:
            _capture_done.set()


def start_recording(filename: str, region: dict, fps: int = 24, debag: bool = True) -> float:
    global record_thread, writer_thread, video_queue, _started
    global capture_counter, write_counter, dropped_frames, duplicated_frames
    out = create_video_writer(region["width"], region["height"], filename, fps)
    if not out.isOpened():
        out.release()
        raise RuntimeError("Could not initialize MJPEG writer")
    capture_counter = write_counter = dropped_frames = duplicated_frames = 0
    video_queue = queue.Queue(maxsize=30)
    _errors.clear()
    _ready.clear()
    _capture_done.clear()
    stop_event.clear()
    record_thread = threading.Thread(target=_worker, args=(record_screen, region, fps), daemon=True)
    writer_thread = threading.Thread(target=_worker, args=(write_video, out, fps), daemon=True)
    _started = time.perf_counter()
    try:
        record_thread.start()
        writer_thread.start()
    except Exception:
        stop_event.set()
        if record_thread.is_alive():
            record_thread.join()
        out.release()
        raise
    if not _ready.wait(10) or _errors:
        stop_recording()
        raise RuntimeError("Timed out waiting for first desktop frame")
    return _started


def stop_recording() -> None:
    elapsed = time.perf_counter() - _started
    stop_event.set()
    record_thread.join()
    writer_thread.join()
    log(log_type="VIDEO", pipeline="python", encoder="MJPG",
        capture_fps=round(capture_counter / max(elapsed, 1e-6), 2),
        dropped=dropped_frames, duplicated=duplicated_frames)
    if _errors:
        raise RuntimeError(f"Python recording failed: {_errors[0]}") from _errors[0]


def record_screen(region: dict, fps: int) -> None:
    log(log_type="VIDEORECORD", message="Video started")
    with mss.mss() as sct:
        bounds = sct.monitors[0]
        for axis, size in (("left", "width"), ("top", "height")):
            if (region[axis] < bounds[axis] or
                    region[axis] + region[size] > bounds[axis] + bounds[size]):
                raise ValueError("Capture region outside desktop")
        frame_time = 1 / fps
        next_frame_time = time.perf_counter()
        while not stop_event.is_set():
            now = time.perf_counter()
            if now < next_frame_time:
                time.sleep(next_frame_time - now)
            frame = capture_frame(sct, region)
            timestamp = time.perf_counter()
            try:
                video_queue.put((frame, timestamp), block=False)
            except queue.Full:
                global dropped_frames
                dropped_frames += 1
            next_frame_time += frame_time

def capture_frame(sct, region: dict) -> None:
    global capture_counter
    img = sct.grab(region)
    capture_counter += 1
    frame = np.asarray(img)
    frame = frame[..., :3]
    return frame


def write_video(out, fps):
    try:
        _write_frames(out, fps)
    finally:
        out.release()


def _write_frames(out, fps):
    global write_counter, duplicated_frames, _started
    frame_time = 1 / fps
    expected_ts = None
    last_frame = None
    while not _capture_done.is_set() or not video_queue.empty():
        try:
            frame, ts = video_queue.get(timeout=0.1)
            if expected_ts is None:
                expected_ts = _started = ts
            delta = ts - expected_ts
            missed = int(delta / frame_time)
            if missed < 0:
                missed = 0
            if missed > fps:
                missed = fps
            for _ in range(missed):
                if last_frame is not None:
                    out.write(last_frame)
                    duplicated_frames += 1
                expected_ts += frame_time
            out.write(frame)
            expected_ts += frame_time
            last_frame = frame
            _ready.set()
            write_counter += 1
        except queue.Empty:
            continue

def create_video_writer(width: int, height: int, filename: str, fps: int) -> cv2.VideoWriter:
    log(log_type="VIDEOWRITER", fourcc="MJPG")
    os.makedirs(os.path.dirname(filename), exist_ok=True)
    fourcc = cv2.VideoWriter_fourcc(*"MJPG")
    return cv2.VideoWriter(filename, fourcc, fps, (width, height))
