#!/usr/bin/env python3
"""Summarize paired-order outcomes from a controlled race run."""

import argparse
import csv
from collections import defaultdict
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("run_dir", type=Path)
    args = parser.parse_args()

    trials = defaultdict(dict)
    for client in ("baseline", "optimized"):
        with (args.run_dir / (client + ".csv")).open(newline="") as source:
            for row in csv.DictReader(source):
                if row.get("signal") not in (
                    "BUY_ALPHA_SELL_BETA", "SELL_ALPHA_BUY_BETA"
                ):
                    continue
                trials[int(row["seq"])][client] = {
                    "quantity": int(row["filled_qty"] or 0),
                    "latency": float(row["event_to_fill_ns"] or 0),
                }

    baseline_full = optimized_full = 0
    baseline_partial = optimized_partial = 0
    split = neither = 0
    baseline_only = optimized_only = 0
    for clients in trials.values():
        baseline = clients.get("baseline", {}).get("quantity", 0)
        optimized = clients.get("optimized", {}).get("quantity", 0)
        baseline_full += baseline >= 2
        optimized_full += optimized >= 2
        baseline_partial += baseline == 1
        optimized_partial += optimized == 1
        split += baseline == 1 and optimized == 1
        neither += baseline == 0 and optimized == 0
        baseline_only += baseline >= 2 and optimized == 0
        optimized_only += optimized >= 2 and baseline == 0

    fields = [
        "run_id", "trials", "baseline_full_pair", "optimized_full_pair",
        "baseline_one_leg", "optimized_one_leg", "split_pair_trials", "no_fill_trials",
        "baseline_only_full_wins", "optimized_only_full_wins",
    ]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=fields)
        writer.writeheader()
        writer.writerow({
            "run_id": args.run_dir.name,
            "trials": len(trials),
            "baseline_full_pair": baseline_full,
            "optimized_full_pair": optimized_full,
            "baseline_one_leg": baseline_partial,
            "optimized_one_leg": optimized_partial,
            "split_pair_trials": split,
            "no_fill_trials": neither,
            "baseline_only_full_wins": baseline_only,
            "optimized_only_full_wins": optimized_only,
        })
    print("Wrote", args.output)


if __name__ == "__main__":
    main()
