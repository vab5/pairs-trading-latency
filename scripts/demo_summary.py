#!/usr/bin/env python3
"""Short, readable summaries for demo.sh.

  demo_summary.py burst  RUN_DIR      baseline vs optimized + identical-decision check
  demo_summary.py race   RUN_DIR      fill-race outcome
  demo_summary.py ladder LADDER_TSV   one row per ladder step (median of repeats)

Events/s is recomputed from the per-event CSVs (scripts/loop_throughput.py), so
OPT_METRICS=buffered is not charged for the CSV it writes after the run.
Standard library only.
"""
import csv
import gzip
import os
import statistics
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

OK, BAD = "\033[32m✓\033[0m", "\033[31m✗\033[0m"
if not sys.stdout.isatty() or os.environ.get("NO_COLOR"):
    OK, BAD = "✓", "✗"


def open_csv(path):
    if os.path.exists(path):
        return open(path, newline="")
    return gzip.open(path + ".gz", "rt", newline="")


def loop_eps(run_dir, client):
    first, last, n = None, 0, 0
    with open_csv(f"{run_dir}/{client}.csv") as f:
        for r in csv.DictReader(f):
            n += 1
            rx = int(r["strategy_receive_ns"])
            done = int(r["feed_emit_ns"]) + int(float(r["event_to_completion_ns"]))
            first = rx if first is None else min(first, rx)
            last = max(last, done)
    return n / ((last - first) / 1e9) if n and last > first else 0.0


def kv_line(path, prefix):
    with open(path) as f:
        for line in f:
            if line.startswith(prefix):
                return dict(p.split("=", 1) for p in line.split()[1:] if "=" in p)
    raise SystemExit(f"no {prefix} line in {path}")


def summary(run_dir, client):
    return kv_line(f"{run_dir}/{client}.log", "SUMMARY")


def comparison(run_dir):
    return kv_line(f"{run_dir}/comparison.txt", "COMPARISON")


def check_line(c):
    same = c["equivalent"] == "true" and c["signal_mismatches"] == "0" and c["zscore_mismatches"] == "0"
    mark = OK if same else BAD
    return (f"  {mark} identical decisions: {c['paired_events']} events paired, "
            f"{c['signal_mismatches']} signal mismatches, {c['zscore_mismatches']} z-score mismatches "
            f"(max |Δz| = {c['max_abs_zscore_error']})"), same


def burst(run_dir):
    b, o = summary(run_dir, "baseline"), summary(run_dir, "optimized")
    eb, eo = loop_eps(run_dir, "baseline"), loop_eps(run_dir, "optimized")
    print(f"  {'':22}{'baseline':>14}{'optimized':>14}")
    print(f"  {'events/s':22}{eb:>14,.0f}{eo:>14,.0f}   ({eo / eb:.1f}x)")
    print(f"  {'decision p50 (µs)':22}{float(b['decision_us_p50']):>14.3f}{float(o['decision_us_p50']):>14.3f}")
    print(f"  {'order path p50 (µs)':22}{float(b['order_path_us_p50']):>14.1f}{float(o['order_path_us_p50']):>14.1f}")
    print(f"  {'trade signals':22}{b['signals']:>14}{o['signals']:>14}")
    print(f"  {'orders filled':22}{b['filled_orders']:>14}{o['filled_orders']:>14}")
    c = comparison(run_dir)
    line, same = check_line(c)
    print(line)
    fills = c.get("fill_quantity_mismatches", "?")
    print(f"  {OK if fills == '0' else BAD} identical fills: {fills} fill-quantity mismatches")
    return 0 if same and fills == "0" else 1


def race(run_dir):
    with open(f"{run_dir}/fill_race_summary.csv", newline="") as f:
        r = next(csv.DictReader(f))
    t = int(r["trials"])
    ob, bb, split = int(r["optimized_full_pair"]), int(r["baseline_full_pair"]), int(r["split_pair_trials"])
    print(f"  trials (one unit of liquidity each): {t:,}")
    print(f"  optimized got the full pair : {ob:>6,}  ({100 * ob / t:.1f}%)")
    print(f"  baseline got the full pair  : {bb:>6,}  ({100 * bb / t:.1f}%)")
    print(f"  split (one leg each)        : {split:>6,}  ({100 * split / t:.1f}%)  <- unhedged position")
    print(f"  a fair coin would give the optimized client 50%")
    line, same = check_line(comparison(run_dir))
    print(line)
    return 0 if same else 1


def ladder(tsv):
    steps = {}
    with open(tsv) as f:
        for line in f:
            idx, label, mode, run_dir = line.rstrip("\n").split("\t")
            s = steps.setdefault(int(idx), {"label": label, "burst": [], "paced": []})
            s[mode].append(run_dir)
    all_same = True
    first = None
    print(f"  {'step (cumulative)':26}{'burst events/s':>16}{'vs none':>9}{'50 kHz completion p50':>24}{'decisions':>11}")
    for idx in sorted(steps):
        s = steps[idx]
        eps = statistics.median(loop_eps(d, "optimized") for d in s["burst"]) if s["burst"] else 0
        lat = (statistics.median(float(summary(d, "optimized")["event_to_completion_ms_p50"]) * 1000
                                 for d in s["paced"]) if s["paced"] else float("nan"))
        same = all(check_line(comparison(d))[1] for d in s["burst"] + s["paced"])
        all_same &= same
        first = first or eps
        print(f"  {s['label']:26}{eps:>16,.0f}{eps / first:>8.2f}x{lat:>21.1f} µs{(OK + ' same') if same else (BAD + ' DIFF'):>11}")
    reps = max(len(s["burst"]) for s in steps.values())
    print(f"  median of {reps} run(s) per cell; the baseline client runs alongside every row as the control")
    return 0 if all_same else 1


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("burst", "race", "ladder"):
        raise SystemExit(__doc__)
    sys.exit({"burst": burst, "race": race, "ladder": ladder}[sys.argv[1]](sys.argv[2]))
