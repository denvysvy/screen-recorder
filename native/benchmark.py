"""Run paired Windows desktop benchmarks. Keep the same moving workload visible."""
import argparse
import csv
from pathlib import Path
import subprocess
import tempfile


def cases(runs, qhd):
    sizes = [(1920, 1080, fps) for fps in (30, 60, 120)]
    if qhd:
        sizes.append((2560, 1440, 60))
    for run in range(1, runs + 1):
        for width, height, fps in sizes:
            for mode in (("serial", "v2") if run % 2 else ("v2", "serial")):
                yield run, width, height, fps, mode


def summary(output):
    fields = {}
    for line in output.splitlines():
        if " captured=" in line:
            fields["encoder"] = line.split()[0]
        elif not line.startswith(("pipeline=", "frame_budget_ms=")):
            continue
        for item in line.split():
            if "=" in item:
                key, value = item.split("=", 1)
                fields[key] = value
    if not {"pipeline", "captured", "delivered_updates_s"} <= fields.keys():
        raise ValueError("Missing pipeline counters. Rebuild bench and the DLL together.")
    return fields


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, default=Path("native/build-msvc/Release/bench.exe"))
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--runs", type=int, default=2)
    parser.add_argument("--qhd", action="store_true")
    parser.add_argument("--left", type=int, default=0)
    parser.add_argument("--top", type=int, default=0)
    args = parser.parse_args()
    if args.runs < 1 or args.seconds < 1:
        parser.error("runs and seconds must be positive")
    exe = args.bench.resolve(strict=True)
    folder = Path(tempfile.mkdtemp(prefix="bench-", dir=exe.parent)).resolve()
    print(folder, flush=True)
    with (folder / "summary.csv").open("w", newline="", encoding="utf-8") as file:
        writer = None
        for run, w, h, fps, mode in cases(args.runs, args.qhd):
            stem = f"{run}-{w}x{h}-{fps}-{mode}"
            print(stem, flush=True)
            cmd = [str(exe), stem + ".mp4", *map(str, (args.left, args.top, w, h, fps, args.seconds)), mode]
            result = subprocess.run(cmd, cwd=folder, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
            (folder / (stem + ".log")).write_text(result.stdout, encoding="utf-8")
            print(result.stdout, flush=True)
            result.check_returncode()
            row = dict(run=run, width=w, height=h, **summary(result.stdout))
            if writer is None:
                writer = csv.DictWriter(file, fieldnames=list(row))
                writer.writeheader()
            writer.writerow(row)
            file.flush()


if __name__ == "__main__":
    main()
