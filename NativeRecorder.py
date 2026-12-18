import ctypes as c
from pathlib import Path


REC_GPU_STRICT = 32


class Stats(c.Structure):
    _fields_ = [(name, c.c_int64) for name in (
        "captured", "encoded", "dropped", "duplicated", "coalesced", "elapsed_us"
    )] + [("encoder", c.c_char * 64)]


class NativeRecorder:
    def __init__(self, base):
        self.pipeline = "unknown"
        root = Path(base).resolve()
        dll = root / "native/build/Release/recorder_engine.dll"
        if not dll.is_file():
            dll = root / "native/build-msvc/Release/recorder_engine.dll"
        if not dll.is_file():
            dll = root / "ffmpeg/bin/recorder_engine.dll"
        self.lib = c.CDLL(str(dll))
        self.lib.recorder_start.argtypes = [c.c_char_p] + [c.c_int] * 5
        self.lib.recorder_start.restype = c.c_int
        self.extended = getattr(self.lib, "recorder_start_ex", None)
        if self.extended:
            self.extended.argtypes = [c.c_char_p] + [c.c_int] * 8
            self.extended.restype = c.c_int
        self.lib.recorder_stop.argtypes = [c.POINTER(Stats)]
        self.lib.recorder_stop.restype = c.c_int
        self.report = getattr(self.lib, "recorder_report", None)
        if self.report:
            self.report.argtypes = []
            self.report.restype = c.c_char_p
        self.lib.recorder_error.argtypes = []
        self.lib.recorder_error.restype = c.c_char_p

    def check(self, result):
        if result:
            raise RuntimeError(self.lib.recorder_error().decode("utf8", "replace"))

    def start(self, path, region, fps, pipeline="v2"):
        args = (
            str(path).encode("utf8"), region["left"], region["top"],
            region["width"], region["height"], fps
        )
        if pipeline == "gpu_nv12":
            if not self.extended:
                raise RuntimeError("DLL lacks recorder_start_ex")
            self.check(self.extended(*args, REC_GPU_STRICT, 0, 0))
        elif pipeline == "v2":
            self.check(self.lib.recorder_start(*args))
        else:
            raise ValueError(pipeline)
        self.pipeline = pipeline

    def stop(self):
        stats = Stats()
        result = self.lib.recorder_stop(c.byref(stats))
        values = {name: getattr(stats, name) for name, _ in stats._fields_}
        values["encoder"] = stats.encoder.decode("ascii")
        values["pipeline"] = self.pipeline
        values["capture_fps"] = round(stats.captured * 1e6 / stats.elapsed_us, 2) if stats.elapsed_us else 0
        if self.report:
            values["profile"] = self.report().decode("utf8", "replace")
        if result:
            raise RuntimeError(self.lib.recorder_error().decode("utf8", "replace"), values)
        return values
