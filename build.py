import argparse
import ctypes
import filecmp
from pathlib import Path
import shutil
import subprocess
import sys


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--python-only", action="store_true")
    args = parser.parse_args()
    root = Path(__file__).resolve().parent
    if not args.python_only:
        subprocess.run(["cmake", "-S", "native", "-B", "native/build",
                        "-G", "Visual Studio 17 2022", "-A", "x64"], cwd=root, check=True)
        subprocess.run(["cmake", "--build", "native/build", "--config", "Release"],
                       cwd=root, check=True)

    cmd = [sys.executable, "-m", "PyInstaller", "--onedir", "--noconsole",
           "--name", "recorder", "--icon", "recorder_icon.ico"]
    for package in ("cv2", "numpy", "mss", "PIL", "webview", "loguru", "soundfile", "sounddevice"):
        cmd.extend(["--collect-all", package])
    subprocess.run([*cmd, "recorder.py"], cwd=root, check=True)

    dist = root / "dist/recorder"
    shutil.copytree(root / "web", dist / "web", dirs_exist_ok=True,
                    ignore=shutil.ignore_patterns("capture"))
    (dist / "web/capture").mkdir(exist_ok=True)
    ffmpeg = root / "ffmpeg/bin"
    target = dist / "ffmpeg/bin"
    target.mkdir(parents=True, exist_ok=True)
    package_runtime(ffmpeg, target, None if args.python_only else
                    root / "native/build/Release/recorder_engine.dll")


def package_runtime(ffmpeg, target, engine):
    shutil.copy2(ffmpeg / "ffmpeg.exe", target)
    for dll in ffmpeg.glob("*.dll"):
        if dll.name.lower() != "recorder_engine.dll":
            shutil.copy2(dll, target)
    packaged = target / "recorder_engine.dll"
    if engine:
        shutil.copy2(engine, packaged)
        if not filecmp.cmp(engine, packaged, shallow=False):
            raise RuntimeError("Packaged engine differs from Release build")
        # Restrict dependency lookup to the staged DLL directory and System32.
        api = ctypes.CDLL(str(packaged), winmode=0x100 | 0x800)
        for name in ("start", "start_ex", "stop", "error", "report"):
            getattr(api, "recorder_" + name)
    else:
        packaged.unlink(missing_ok=True)
    encoders = subprocess.check_output(
        [str(target / "ffmpeg.exe"), "-hide_banner", "-encoders"],
        cwd=target, text=True, errors="replace")
    available = {parts[1] for line in encoders.splitlines() if len(parts := line.split()) >= 2}
    missing = {"libx264", "aac", "libvpx-vp9", "libopus", "libtheora", "libvorbis"} - available
    if missing:
        raise RuntimeError(f"Missing FFmpeg encoders: {sorted(missing)}")


if __name__ == "__main__":
    main()
