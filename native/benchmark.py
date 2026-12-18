"""Compare conversion modes on the same continuously changing Windows desktop."""
import argparse
import csv
from pathlib import Path
import subprocess
import tempfile

MODES = ("serial", "v2", "cpu", "bgra", "gpu")


def cases(runs, qhd, modes=("serial", "v2"), rates=(30, 60, 120)):
    sizes = [(1920, 1080, fps) for fps in rates]
    if qhd:
        sizes.append((2560, 1440, 60))
    for run in range(1, runs + 1):
        for width, height, fps in sizes:
            for mode in (modes if run % 2 else modes[::-1]):
                yield run, width, height, fps, mode


def summary(output):
    fields = {}
    timings = False
    for line in output.splitlines():
        if line.startswith("stage count "):
            timings = True
            continue
        if timings:
            parts = line.split()
            if len(parts) == 6 and parts[1].isdigit():
                stage = parts[0]
                if stage in ("bgra_to_nv12", "ram_bgra_to_nv12"):
                    stage = "conversion"
                for stat, value in zip(("count", "mean_ms", "p95_ms", "max_ms", "total_ms"), parts[1:]):
                    fields[f"{stage}_{stat}"] = value
            continue
        if " captured=" in line:
            fields["encoder"] = line.split()[0]
        elif not line.startswith(("pipeline=", "frame_budget_ms=", "cpu_percent=")):
            continue
        for item in line.split():
            if "=" in item:
                key, value = item.split("=", 1)
                fields[key] = value
    if not {"pipeline", "captured", "delivered_updates_s"} <= fields.keys():
        raise ValueError("Missing pipeline counters. Rebuild bench and the DLL together.")
    return fields


def compare(rows):
    # Compare only matching runs, sizes, rates and encoders. Exclude fallbacks.
    pairs = {}
    for row in rows:
        mode = row["pipeline"]
        if mode not in ("v2", "cpu") or mode != row["requested_mode"]:
            continue
        key = tuple(row[k] for k in ("run", "width", "height", "requested_fps", "encoder"))
        pairs.setdefault(key, {})[mode] = row
    for key, pair in pairs.items():
        if len(pair) != 2:
            continue
        mapped, cpu = pair["v2"], pair["cpu"]
        if not int(mapped["conversion_count"]) or not int(cpu["conversion_count"]):
            continue
        baseline = float(mapped["conversion_mean_ms"])
        ram = float(cpu["conversion_mean_ms"])
        copy = float(cpu["cpu_memcpy_mean_ms"])
        yield dict(zip(("run", "width", "height", "fps", "encoder"), key),
                   mapped_sws_ms=baseline, aligned_sws_ms=ram, copy_ms=copy,
                   mapped_minus_aligned_ms=round(baseline-ram, 5),
                   mapped_minus_copy_and_aligned_ms=round(baseline-ram-copy, 5))


def write_csv(path, rows):
    if not rows:
        return
    with path.open("w", newline="", encoding="utf-8") as file:
        fields = dict.fromkeys(k for row in rows for k in row)
        writer = csv.DictWriter(file, fieldnames=list(fields))
        writer.writeheader()
        writer.writerows(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, default=Path("native/build-msvc/Release/bench.exe"))
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--runs", type=int, default=2)
    parser.add_argument("--qhd", action="store_true")
    parser.add_argument("--modes", nargs="+", choices=MODES, default=MODES)
    parser.add_argument("--fps", type=int, nargs="+", choices=(30, 60, 120), default=(30, 60, 120))
    parser.add_argument("--left", type=int, default=0)
    parser.add_argument("--top", type=int, default=0)
    args = parser.parse_args()
    if args.runs < 1 or args.seconds < 1:
        parser.error("runs and seconds must be positive")
    if len(set(args.modes)) != len(args.modes) or len(set(args.fps)) != len(args.fps):
        parser.error("do not repeat modes or rates")
    exe = args.bench.resolve(strict=True)
    folder = Path(tempfile.mkdtemp(prefix="bench-", dir=exe.parent)).resolve()
    print(folder, flush=True)
    rows = []
    failed = []
    for run, w, h, fps, mode in cases(args.runs, args.qhd, args.modes, args.fps):
        stem = f"{run}-{w}x{h}-{fps}-{mode}"
        print(stem, flush=True)
        cmd = [str(exe), stem + ".mp4", *map(str, (args.left, args.top, w, h, fps, args.seconds)), mode]
        result = subprocess.run(cmd, cwd=folder, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
        (folder / (stem + ".log")).write_text(result.stdout, encoding="utf-8")
        print(result.stdout, flush=True)
        if result.returncode:
            failed.append(stem)
            continue
        fields = summary(result.stdout)
        rows.append(dict(run=run, width=w, height=h, requested_mode=mode,
                         fallback=mode != fields["pipeline"], **fields))
        write_csv(folder / "summary.csv", rows)
        write_csv(folder / "readback.csv", list(compare(rows)))
    if failed:
        raise SystemExit("Failed benchmarks (see logs): " + ", ".join(failed))


if __name__ == "__main__":
    main()
