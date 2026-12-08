#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the native lab with disposable root-owned worker binaries."""
import argparse
import csv
import math
import os
from collections import defaultdict
from pathlib import Path
import statistics
import subprocess


def populated_scopes():
    populated = set()
    for path in Path("/sys/fs/cgroup/user.slice").rglob("holonight-images-*.scope"):
        try:
            if "populated 1" in (path / "cgroup.events").read_text().splitlines():
                populated.add(path)
        except FileNotFoundError:
            continue
    return populated


def report(raw, output):
    groups = defaultdict(list)
    with raw.open() as stream:
        for row in csv.DictReader(stream):
            groups[tuple(row[key] for key in ("fixture", "dpr", "path", "step"))].append(row)
    with output.open("w") as stream:
        writer = csv.writer(stream)
        writer.writerow(("fixture", "dpr", "path", "step", "trials", "failures", "launches",
                         "median_ms", "p95_ms", "startup_median_ms", "operation_median_ms"))
        for key, rows in groups.items():
            valid = [row for row in rows if row["frame"] == "1"]
            samples = sorted(float(row["ms"]) for row in valid)
            writer.writerow((*key, len(rows), len(rows) - len(valid), sum(int(row["launches"]) for row in rows),
                             statistics.median(samples) if samples else "",
                             samples[math.ceil(.95 * len(samples)) - 1] if samples else "",
                             *(statistics.median(float(row[field]) for row in valid) if valid else ""
                               for field in ("startup_ms", "operation_ms"))))


def runtime(root, name):
    managed = root / name
    return managed / "generations" / (managed / "current").read_text().strip()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("staging", type=Path)
    parser.add_argument("lab", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--diagnostic-only", action="store_true")
    parser.add_argument("--sudo", choices=("-A", "-n"), default="-A")
    args = parser.parse_args()
    args.output.mkdir()
    images = Path(__file__).resolve().parents[3] / "holonight-images"
    baseline, clipped = (args.staging.resolve() / name / "libexec/holonight-images/runtime"
                         for name in ("baseline", "clipped"))
    command = ["sudo", args.sudo, "python3", images / "scripts/stage-gif-test-runtime.py", baseline, clipped]
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               QT_LOGGING_RULES="holonight.svg.grid.phases.debug=false")
    env.pop("QT_LOGGING_CONF", None)
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as staging:
        directory = ""
        try:
            directory = staging.stdout.readline().strip()
            if not directory:
                raise RuntimeError("protected fixture staging failed")
            root = Path(directory)
            runtimes = [runtime(root, name) for name in ("production", "pause")]
            for installed in runtimes:
                subprocess.run([installed / "usr/libexec/holonight-images-helper",
                                "--verify-protected-runtime", installed], check=True)
            preexisting = populated_scopes()
            lab = [args.lab.resolve(), *runtimes]
            with (args.output / "verify.log").open("w") as log:
                verified = subprocess.run([*lab, "verify"], env=env, stderr=log, stdout=log, timeout=120)
            if populated_scopes() - preexisting:
                raise RuntimeError("verification left a populated worker scope")
            if verified.returncode:
                raise RuntimeError("correctness or lifecycle verification failed; see verify.log")
            if args.diagnostic_only:
                return
            with (args.output / "trials.csv").open("w") as raw, (args.output / "trials.log").open("w") as log:
                subprocess.run([*lab, "20"], env=env, stdout=raw, stderr=log, check=True, timeout=900)
            if populated_scopes() - preexisting:
                raise RuntimeError("timed trials left a populated worker scope")
            report(args.output / "trials.csv", args.output / "summary.csv")
        finally:
            staging.stdin.close()
            if staging.wait() or (directory and Path(directory).exists()):
                raise RuntimeError("protected fixture cleanup failed")


if __name__ == "__main__":
    main()
