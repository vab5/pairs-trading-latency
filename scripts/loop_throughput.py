#!/usr/bin/env python3
"""Events/s recomputed from a client's per-event CSV.

events / (last event completion - first event receive). This is the same
interval the client's SUMMARY line uses, but it never includes a buffered
metrics file written after the run (OPT_METRICS=buffered), so it is
comparable across metrics modes. Usage: loop_throughput.py RUN_DIR [client]
"""
import csv
import sys


def loop_events_per_second(path):
    first, last, n = None, 0, 0
    with open(path, newline="") as f:
        for r in csv.DictReader(f):
            n += 1
            rx = int(r["strategy_receive_ns"])
            done = int(r["feed_emit_ns"]) + int(float(r["event_to_completion_ns"]))
            first = rx if first is None else min(first, rx)
            last = max(last, done)
    return n / ((last - first) / 1e9) if n and last > first else 0.0


if __name__ == "__main__":
    run_dir = sys.argv[1]
    for client in sys.argv[2:] or ["baseline", "optimized"]:
        print(client, round(loop_events_per_second(f"{run_dir}/{client}.csv"), 1))
