#!/usr/bin/env python3
"""Tables for the round-3 paper-technique runs (results/round3_logs/warm.log).

Part A: O(window) rolling variants (baseline deque, fixed array, unrolled) vs O(1).
Part B: cache warming x idle mode at a 50 kHz feed.
Part C: warm-up fill race, cache warming x idle mode.
Writes figures/data/i_warm_*.csv and prints Markdown tables.
"""
import csv, os, re, statistics as st, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from loop_throughput import loop_events_per_second  # noqa: E402

os.chdir(ROOT)
log = open("results/round3_logs/warm.log").read()


def agg(v, fmt):
    v = [x for x in v if x is not None]
    if not v:
        return "n/a"
    return f"{fmt.format(st.median(v))} ({fmt.format(min(v))}–{fmt.format(max(v))})"


def blocks(tag):
    out = []
    for m in re.finditer(r"=== %s ([^\n]*?) \d{10}\n(.*?)(?==== |\Z)" % tag, log, re.S):
        w = re.search(r"Wrote (\S+_summary\.csv)", m.group(2))
        if w:
            out.append((m.group(1), os.path.relpath(w.group(1), ROOT)))
    return out


def rows_for(path, client="optimized"):
    return [r for r in csv.DictReader(open(path)) if r["client"] == client]


def f(r, k):
    try:
        return float(r[k])
    except (KeyError, ValueError):
        return None


eq = [0, 0]


def check_eq(run_id):
    p = f"results/{run_id}/comparison.txt"
    if os.path.exists(p):
        eq[1] += 1
        eq[0] += "equivalent=true" in open(p).read()


# ---- Part A
print("## A. O(window) variants vs O(1) (burst, decoupled feed, 20,000 events, window 4,096, 5 runs)\n")
print("| Rolling mode | Events/s (loop) | Decision p50 / p99 µs | Speed-up of decision p50 vs baseline | Summary CSV |")
print("|---|---:|---:|---:|---|")
a_rows = []
base_dec = None
for name, path in blocks("A"):
    rr = rows_for(path)
    for r in rr:
        check_eq(r["run_id"])
    ev = [loop_events_per_second(f"results/{r['run_id']}/optimized.csv") for r in rr]
    d50 = [f(r, "decision_us_p50") for r in rr]
    d99 = [f(r, "decision_us_p99") for r in rr]
    mode = name.split("=")[1]
    if mode == "baseline":
        base_dec = st.median(d50)
    sp = f"{base_dec / st.median(d50):.1f}×" if base_dec else ""
    print(f"| {mode} | {agg(ev, '{:,.0f}')} | {st.median(d50):.3f} / {st.median(d99):.3f} | {sp} | `{path}` |")
    a_rows.append([mode, st.median(ev), min(ev), max(ev), st.median(d50), min(d50), max(d50), st.median(d99)])
with open("figures/data/i_warm_rolling.csv", "w", newline="") as out:
    w = csv.writer(out)
    w.writerow(["rolling", "events_per_s_median", "min", "max", "decision_us_p50_median", "min", "max", "decision_us_p99_median"])
    w.writerows(a_rows)

# ---- Part B
print("\n## B. Cache warming × idle mode at 50 kHz (all on, direct, 20,000 events, window 4,096, 5 runs)\n")
print("| Warm | Idle | Order path p50 / p99 µs | Send p50 µs | Event-to-fill p50 / p99 µs | Completion p50 / p99 µs | Summary CSV |")
print("|---|---|---:|---:|---:|---:|---|")
b_rows = []
for name, path in blocks("B"):
    rr = rows_for(path)
    for r in rr:
        check_eq(r["run_id"])
    warm = re.search(r"warm=(\w+)", name).group(1)
    idle = re.search(r"idle=(\w+)", name).group(1)
    g = lambda k: [f(r, k) for r in rr]
    op50, op99 = g("order_path_us_p50"), g("order_path_us_p99")
    snd = [x * 1000 for x in g("orders_send_ms_p50")]
    fl50 = [x * 1000 for x in g("event_to_fill_ms_p50")]
    fl99 = [x * 1000 for x in g("event_to_fill_ms_p99")]
    c50 = [x * 1000 for x in g("event_to_completion_ms_p50")]
    c99 = [x * 1000 for x in g("event_to_completion_ms_p99")]
    cpu = g("mean_cpu_percent")
    print(f"| {warm} | {idle} | {agg(op50, '{:.2f}')} / {st.median(op99):.2f} | {st.median(snd):.2f} | {agg(fl50, '{:.0f}')} / {st.median(fl99):.0f} | {agg(c50, '{:.0f}')} / {st.median(c99):.0f} | `{path}` |")
    b_rows.append([warm, idle, st.median(op50), min(op50), max(op50), st.median(op99), st.median(fl50), min(fl50), max(fl50), st.median(fl99), st.median(c50), st.median(c99), st.median([c for c in cpu if c is not None]) if any(cpu) else ""])
with open("figures/data/i_warm_50khz.csv", "w", newline="") as out:
    w = csv.writer(out)
    w.writerow(["warm", "idle", "order_path_us_p50_median", "min", "max", "order_path_us_p99_median", "fill_us_p50_median", "min", "max", "fill_us_p99_median", "completion_us_p50_median", "completion_us_p99_median", "client_cpu_pct_median"])
    w.writerows(b_rows)

# ---- Part C
print("\n## C. Warm-up fill race (all on, delay proxy 0 µs, window 4,096, 10,000 events, array book, 3 runs)\n")
print("| Warm | Idle | Run | Trials | Baseline full pairs | Optimized full pairs | Split | No fill | Optimized share | Optimized order path p50 µs | equivalent |")
print("|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|")
c_rows = []
for w_ in ("off", "on"):
    for i_ in ("block", "spin"):
        shares = []
        for n in (1, 2, 3):
            rd = f"results/r3_race_warm_{w_}_{i_}_0us_{n}"
            fp = rd + "/fill_race_summary.csv"
            if not os.path.exists(fp):
                print(f"| {w_} | {i_} | {n} | missing | | | | | | | |")
                continue
            r = list(csv.DictReader(open(fp)))[0]
            b, o = int(r["baseline_full_pair"]), int(r["optimized_full_pair"])
            share = o / (b + o) if b + o else float("nan")
            shares.append(share)
            check_eq(os.path.basename(rd))
            e = "equivalent=true" in open(rd + "/comparison.txt").read()
            m = re.search(r"client=optimized.*?order_path_us_p50=([0-9.]+)", open(rd + "/optimized.log").read())
            print(f"| {w_} | {i_} | {n} | {r['trials']} | {b} | {o} | {r['split_pair_trials']} | {r['no_fill_trials']} | {100*share:.1f}% | {m.group(1) if m else ''} | {str(e).lower()} |")
        if shares:
            print(f"| {w_} | {i_} | **median** | | | | | | **{100*st.median(shares):.1f}%** ({100*min(shares):.1f}–{100*max(shares):.1f}) | | |")
            c_rows.append([w_, i_, 100 * st.median(shares), 100 * min(shares), 100 * max(shares)])
with open("figures/data/i_warm_race.csv", "w", newline="") as out:
    w = csv.writer(out)
    w.writerow(["warm", "idle", "share_median_pct", "min", "max"])
    w.writerows(c_rows)
print(f"\nequivalent=true in {eq[0]} of {eq[1]} runs")
