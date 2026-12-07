#!/usr/bin/env python3
"""Per-N table for the multi-pair-in-flight batch (results/round2_logs/inflight.log).

For each N and condition: median (min-max) over runs of the optimized client's
events/s (loop throughput), pairs sent, skipped signals, signal coverage
(pairs sent / signals), completion p50/p99, event-to-fill p50/p99 and
exchange response p50/p99. Writes figures/data/h_inflight.csv and prints a
markdown table.
"""
import csv
import math
import os
import re
import statistics as st
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from loop_throughput import loop_events_per_second  # noqa: E402


def pct(values, p):
    if not values:
        return float("nan")
    v = sorted(values)
    return v[max(0, min(len(v) - 1, math.ceil(p * len(v)) - 1))]


def run_stats(run_dir):
    rows = list(csv.DictReader(open(run_dir + "/optimized.csv")))
    signals = sum(1 for r in rows if r["signal"] in ("BUY_ALPHA_SELL_BETA", "SELL_ALPHA_BUY_BETA"))
    sent = sum(1 for r in rows if r["orders_sent"] == "2")
    skipped = sum(int(r["orders_skipped"] or 0) for r in rows)
    comp = [float(r["event_to_completion_ns"]) / 1e3 for r in rows if r["event_to_completion_ns"]]
    fill = [float(r["event_to_fill_ns"]) / 1e3 for r in rows if r["event_to_fill_ns"]]
    resp = [float(r["exchange_response_ns"]) / 1e3 for r in rows if r["exchange_response_ns"]]
    return {
        "events_per_s": loop_events_per_second(run_dir + "/optimized.csv"),
        "signals": signals, "pairs_sent": sent, "skipped": skipped,
        "coverage_pct": 100.0 * sent / signals if signals else float("nan"),
        "completion_p50_us": pct(comp, 0.5), "completion_p99_us": pct(comp, 0.99),
        "fill_p50_us": pct(fill, 0.5), "fill_p99_us": pct(fill, 0.99),
        "response_p50_us": pct(resp, 0.5), "response_p99_us": pct(resp, 0.99),
    }


def main():
    text = open("results/round2_logs/inflight.log").read()
    out = []
    for n, d, body in re.findall(r"=== I n=(\d+) delay_us=(\d+) \d+\n(.*?)(?==== |\Z)", text, re.S):
        m = re.search(r"Wrote (\S+_summary\.csv)", body)
        if not m:
            continue
        summary = list(csv.DictReader(open(m.group(1))))
        eq = 0
        for rate in sorted({r["rate_hz"] for r in summary}, key=lambda x: -float(x)):
            runs = sorted({r["run_id"] for r in summary if r["rate_hz"] == rate})
            stats = [run_stats("results/" + rid) for rid in runs]
            eq = sum("equivalent=true" in open(f"results/{rid}/comparison.txt").read() for rid in runs)
            cond = ("50 kHz" if rate == "50000" else "burst") + f", {d} µs"
            row = {"n": int(n), "condition": cond, "runs": len(runs), "equivalent": eq}
            for k in stats[0]:
                v = [s[k] for s in stats]
                row[k] = st.median(v)
                row[k + "_min"] = min(v)
                row[k + "_max"] = max(v)
            out.append(row)
    order = ["50 kHz, 0 µs", "50 kHz, 100 µs", "burst, 0 µs", "burst, 1000 µs"]
    out.sort(key=lambda r: (order.index(r["condition"]), r["n"]))
    os.makedirs("figures/data", exist_ok=True)
    with open("figures/data/h_inflight.csv", "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(out[0].keys()))
        w.writeheader()
        w.writerows(out)
    print("| Condition | N | Events/s | Signals | Pairs sent | Skipped | Coverage | Completion p50 / p99 µs | Event-to-fill p50 / p99 µs | Exchange response p50 / p99 µs | equivalent |")
    print("|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|")
    for r in out:
        print(f"| {r['condition']} | {r['n']} | {r['events_per_s']:,.0f} ({r['events_per_s_min']:,.0f}–{r['events_per_s_max']:,.0f}) "
              f"| {r['signals']:.0f} | {r['pairs_sent']:.0f} | {r['skipped']:.0f} "
              f"| {r['coverage_pct']:.1f}% ({r['coverage_pct_min']:.1f}–{r['coverage_pct_max']:.1f}) "
              f"| {r['completion_p50_us']:,.0f} / {r['completion_p99_us']:,.0f} "
              f"| {r['fill_p50_us']:,.0f} / {r['fill_p99_us']:,.0f} "
              f"| {r['response_p50_us']:,.0f} / {r['response_p99_us']:,.0f} | {r['equivalent']}/{r['runs']} |")


if __name__ == "__main__":
    main()
