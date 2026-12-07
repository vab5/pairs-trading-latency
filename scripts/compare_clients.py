#!/usr/bin/env python3
"""Compare baseline and optimized event-by-event strategy outputs."""

import argparse
import csv
from pathlib import Path


def read_rows(path):
    with path.open(newline="") as source:
        return list(csv.DictReader(source))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--tolerance", type=float, default=1e-6)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("optimized", type=Path)
    args = parser.parse_args()

    baseline = read_rows(args.baseline)
    optimized = read_rows(args.optimized)
    paired = min(len(baseline), len(optimized))
    signal_mismatches = 0
    zscore_mismatches = 0
    fill_quantity_mismatches = 0
    maximum_zscore_error = 0.0
    sequence_mismatches = 0

    for left, right in zip(baseline, optimized):
        sequence_mismatches += left["seq"] != right["seq"]
        signal_mismatches += left["signal"] != right["signal"]
        fill_quantity_mismatches += left["filled_qty"] != right["filled_qty"]
        if bool(left["zscore"]) != bool(right["zscore"]):
            zscore_mismatches += 1
        elif left["zscore"] and right["zscore"]:
            error = abs(float(left["zscore"]) - float(right["zscore"]))
            maximum_zscore_error = max(maximum_zscore_error, error)
            zscore_mismatches += error > args.tolerance

    equivalent = (
        len(baseline) == len(optimized)
        and sequence_mismatches == 0
        and signal_mismatches == 0
        and zscore_mismatches == 0
    )
    output = (
        f"COMPARISON events_baseline={len(baseline)} events_optimized={len(optimized)} "
        f"paired_events={paired} signal_mismatches={signal_mismatches} "
        f"zscore_mismatches={zscore_mismatches} "
        f"max_abs_zscore_error={maximum_zscore_error:.12g} "
        f"fill_quantity_mismatches={fill_quantity_mismatches} "
        f"equivalent={str(equivalent).lower()}\n"
    )
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(output)
    print(output, end="")
    if not equivalent:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
