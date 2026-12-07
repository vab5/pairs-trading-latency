#!/usr/bin/env python3
"""Sample CPU and resident memory for project processes using macOS/Linux ps."""

import argparse
import csv
import subprocess
import time
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--interval", type=float, default=0.5)
    parser.add_argument("--process", action="append", default=[],
                        help="process name and PID, formatted NAME:PID")
    args = parser.parse_args()
    if args.interval <= 0:
        parser.error("interval must be positive")

    processes = []
    for value in args.process:
        name, separator, pid = value.partition(":")
        if not separator or not name or not pid.isdigit():
            parser.error("process must be NAME:PID")
        processes.append((name, int(pid)))

    args.output.parent.mkdir(parents=True, exist_ok=True)
    start = time.monotonic()
    with args.output.open("w", newline="") as output:
        writer = csv.writer(output)
        writer.writerow(["elapsed_s", "process", "pid", "cpu_percent", "rss_kb"])
        while True:
            elapsed = time.monotonic() - start
            any_alive = False
            for name, pid in processes:
                result = subprocess.run(
                    ["ps", "-p", str(pid), "-o", "%cpu=,rss="],
                    capture_output=True, text=True, check=False)
                values = result.stdout.strip().split()
                if result.returncode == 0 and len(values) == 2:
                    any_alive = True
                    writer.writerow([f"{elapsed:.6f}", name, pid, values[0], values[1]])
            output.flush()
            if not any_alive:
                break
            time.sleep(args.interval)


if __name__ == "__main__":
    main()
