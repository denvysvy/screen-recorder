import argparse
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
    shutil.copy2(ffmpeg / "ffmpeg.exe", target)
    for dll in ffmpeg.glob("*.dll"):
        shutil.copy2(dll, target)
    if not args.python_only:
        shutil.copy2(root / "native/build/Release/recorder_engine.dll", target)


if __name__ == "__main__":
    main()
