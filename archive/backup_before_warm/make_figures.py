#!/usr/bin/env python3
"""Builds the report figures (figures/*.png) and their data (figures/data/*.csv).

Reads the batch logs in results/round2_logs/ (which name each block's summary
CSV), the fill-race run folders, the exchange load-test folders,
results/book_benchmark_mac.csv and the profiling summary numbers. Needs
matplotlib. Run from the project root:  python3 scripts/make_figures.py
"""
import csv
import glob
import os
import re
import statistics as st

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
FIG = "figures"
DATA = os.path.join(FIG, "data")
os.makedirs(DATA, exist_ok=True)

# Consistent identity colours (validated categorical slots, light mode).
OPT = "#257de0"      # optimized client: slot 1 blue
BASE = "#f47230"     # baseline client: slot 2 orange
C3 = "#00b894"       # aqua
C4 = "#6a4ce2"       # violet
C5 = "#f2a600"       # yellow
INK = "#191919"
INK2 = "#666666"
GRID = "#e6e6e6"

plt.rcParams.update({
    "font.size": 10, "axes.edgecolor": INK2, "axes.labelcolor": INK, "xtick.color": INK2,
    "ytick.color": INK2, "axes.spines.top": False, "axes.spines.right": False,
    "axes.grid": True, "grid.color": GRID, "grid.linewidth": 0.8, "axes.axisbelow": True,
    "legend.frameon": False, "figure.dpi": 100, "savefig.dpi": 200, "savefig.bbox": "tight",
    "axes.titlesize": 11, "axes.titleweight": "bold", "axes.titlelocation": "left",
})


import sys
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from loop_throughput import loop_events_per_second  # noqa: E402


def blocks(log, tag):
    text = open(log).read()
    out = {}
    for name, body in re.findall(r"=== " + tag + r" ([^\n]*?) \d{10}\n(.*?)(?==== |\Z)", text, re.S):
        m = re.search(r"Wrote (\S+_summary\.csv)", body)
        if m:
            rows = list(csv.DictReader(open(m.group(1))))
            for r in rows:
                # Loop throughput: excludes a buffered metrics write after the run.
                r["events_per_second"] = str(loop_events_per_second(f"results/{r['run_id']}/{r['client']}.csv"))
            out[name] = rows
    return out


def vals(rows, client, key, rate=None):
    return [float(r[key]) for r in rows if r["client"] == client and (rate is None or r["rate_hz"] == rate)
            and r.get(key) not in ("", None)]


def mmm(v):
    return st.median(v), min(v), max(v)


def write_csv(name, header, rows):
    with open(os.path.join(DATA, name), "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(header)
        w.writerows(rows)


def bars_with_range(ax, xs, data, color, width, label):
    med = [d[0] for d in data]
    lo = [d[0] - d[1] for d in data]
    hi = [d[2] - d[0] for d in data]
    ax.bar(xs, med, width, color=color, label=label, edgecolor="white", linewidth=1)
    ax.errorbar(xs, med, yerr=[lo, hi], fmt="none", ecolor=INK, elinewidth=1, capsize=3)


# (a) Optimization ladder ----------------------------------------------------
def fig_ladder():
    L = blocks("results/round2_logs/step4.log", "L")
    order = [("R0_none", "none"), ("R1_rolling", "+1\nz-score"), ("R2_orders", "+2\norders"),
             ("R3_nodelay", "+4\nNODELAY"), ("R4_opt6", "+6\nmetrics,\nparse"), ("R5_opt7", "+7\nasync*")]
    rows_out = []
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(12, 4.2))
    xs = list(range(len(order)))
    w = 0.38
    for client, color, off in (("baseline", BASE, -w / 2), ("optimized", OPT, w / 2)):
        thr = [mmm(vals(L[k], client, "events_per_second")) for k, _ in order]
        p50 = [mmm(vals(L[k], client, "event_to_completion_ms_p50")) for k, _ in order]
        bars_with_range(a1, [x + off for x in xs], [(t[0] / 1e3, t[1] / 1e3, t[2] / 1e3) for t in thr], color, w, client + " client")
        bars_with_range(a2, [x + off for x in xs], p50, color, w, client + " client")
        for (k, _), t, p in zip(order, thr, p50):
            rows_out.append([k, client, *t, *p])
    for ax in (a1, a2):
        ax.set_xticks(xs)
        ax.set_xticklabels([lbl for _, lbl in order], fontsize=8.5)
        ax.grid(axis="x", visible=False)
    a1.set_ylabel("events / s (thousands)")
    a1.set_title("Burst throughput by cumulative optimization")
    a2.set_ylabel("event-to-completion p50 (ms)")
    a2.set_title("Burst completion latency p50")
    a1.legend(loc="upper left")
    fig.text(0, -0.04, "Burst feed (decoupled), 20,000 events, window 4,096, tree book. Bars: median of 8 runs; "
             "whiskers: min–max. The baseline client is unchanged in every rung (run-to-run noise).\n"
             "Burst latency mostly measures how far the feed outruns the client; see the 50 kHz figures for latency.\n"
             "* With async on, about 140 of 498 order pairs per run are skipped because a pair is still in flight. "
             "Events/s is measured from the first receive to the last completion (the deferred CSV write is excluded).",
             fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "a_ladder_throughput_latency.png"))
    plt.close(fig)
    write_csv("a_ladder.csv", ["rung", "client", "events_per_s_median", "min", "max",
                               "completion_p50_ms_median", "min", "max"], rows_out)


# (b) Nagle ------------------------------------------------------------------
def fig_nagle():
    rows_out = []
    lg = {}
    for nd in (0, 1):
        rtt50, rtt99 = [], []
        for d in glob.glob(f"results/exchange_load_nagle_nd{nd}_r[0-9]"):
            m = re.search(r"^SUMMARY (.*)$", open(d + "/loadgen.log").read(), re.M)
            kv = dict(x.split("=", 1) for x in m.group(1).split())
            rtt50.append(float(kv["rtt_us_p50"]))
            rtt99.append(float(kv["rtt_us_p99"]))
        lg[nd] = (mmm(rtt50), mmm(rtt99))
    N = blocks("results/round2_logs/step4b.log", "N")
    fill = {}
    for nd in (0, 1):
        rows = N[f"nodelay={nd}"]
        fill[nd] = {c: mmm([v * 1e3 for v in vals(rows, c, "event_to_fill_ms_p50")]) for c in ("baseline", "optimized")}
    groups = [("Exchange round trip p50\n(load generator, 1 order\nin flight)", lg[0][0], lg[1][0]),
              ("Exchange round trip p99\n(load generator)", lg[0][1], lg[1][1]),
              ("Event-to-fill p50,\nbaseline client\n(50 kHz feed)", fill[0]["baseline"], fill[1]["baseline"]),
              ("Event-to-fill p50,\noptimized client\n(50 kHz feed)", fill[0]["optimized"], fill[1]["optimized"])]
    fig, ax = plt.subplots(figsize=(9, 4))
    xs = list(range(len(groups)))
    w = 0.38
    bars_with_range(ax, [x - w / 2 for x in xs], [g[1] for g in groups], C5, w, "Nagle on (TCP_NODELAY=0)")
    bars_with_range(ax, [x + w / 2 for x in xs], [g[2] for g in groups], C4, w, "Nagle off (TCP_NODELAY=1)")
    for x, g in zip(xs, groups):
        for off, d in ((-w / 2, g[1]), (w / 2, g[2])):
            ax.text(x + off, d[2] + 1.5, f"{d[0]:.0f}", ha="center", fontsize=8, color=INK)
        rows_out.append([g[0].replace("\n", " "), *g[1], *g[2]])
    ax.set_xticks(xs)
    ax.set_xticklabels([g[0] for g in groups], fontsize=8.5)
    ax.grid(axis="x", visible=False)
    ax.set_ylabel("latency (µs)")
    ax.set_title("Disabling Nagle's algorithm (TCP_NODELAY)")
    ax.legend(loc="upper left")
    fig.text(0, -0.12, "Bars: median of 3 runs; whiskers: min–max. Loopback on one Mac; decoupled feed, window 4,096, tree book.",
             fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "b_nagle_latency.png"))
    plt.close(fig)
    write_csv("b_nagle.csv", ["measure", "nagle_on_median_us", "min", "max", "nagle_off_median_us", "min", "max"], rows_out)


# (c) Book benchmark -----------------------------------------------------------
def fig_books():
    rows = list(csv.DictReader(open("results/book_benchmark_mac.csv")))
    fig, axes = plt.subplots(1, 2, figsize=(10, 3.8), sharey=True)
    colors = {"tree": C3, "bounded": C5, "array": C4}
    for ax, scen, title in ((axes[0], "top", "Order fills at the top of the book"),
                            (axes[1], "sweep4", "Order sweeps 4 price levels")):
        levels = sorted({int(r["levels"]) for r in rows if r["scenario"] == scen})
        w = 0.26
        for i, book in enumerate(("tree", "bounded", "array")):
            ys = [float(next(r["ns_per_match"] for r in rows if r["scenario"] == scen and r["book"] == book
                             and int(r["levels"]) == lv)) for lv in levels]
            ax.bar([x + (i - 1) * w for x in range(len(levels))], ys, w, color=colors[book], label=book,
                   edgecolor="white", linewidth=1)
        ax.set_xticks(range(len(levels)))
        ax.set_xticklabels([f"{lv:,}" for lv in levels])
        ax.set_xlabel("price levels in the book")
        ax.set_yscale("log")
        ax.grid(axis="x", visible=False)
        ax.set_title(title)
    axes[0].set_ylabel("match() time per order (ns, log scale)")
    axes[0].legend(title="book", loc="upper left")
    fig.text(0, -0.05, "make bench on the Mac (results/book_benchmark_mac.csv). Single run of a tight loop per cell.",
             fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "c_book_match_ns.png"))
    plt.close(fig)


# (d) Fill race share ----------------------------------------------------------
def race_share(folder):
    r = list(csv.DictReader(open(folder + "/fill_race_summary.csv")))[0]
    b, o = int(r["baseline_full_pair"]), int(r["optimized_full_pair"])
    return 100.0 * o / (b + o)


def fig_race():
    left = [("single\nyield", "race8_single_yield"), ("Disruptor\nyield", "race8_disruptor_yield"),
            ("Disruptor\nspin", "race8_disruptor_spin")]
    right_old = [(d, f"colo_race_warm_{d}us") for d in (0, 10, 50)]
    rows_out = []
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(10.5, 4), gridspec_kw={"width_ratios": [1, 1.3]})
    data = []
    for lbl, pre in left:
        v = [race_share(f) for f in sorted(glob.glob(f"results/{pre}_[0-9]"))]
        data.append(mmm(v))
        rows_out.append(["no warm-up, window 16, 500 trials", lbl.replace("\n", " "), len(v), *mmm(v)])
    bars_with_range(a1, range(3), data, OPT, 0.55, None)
    for x, d in enumerate(data):
        a1.text(x, d[2] + 2, f"{d[0]:.0f}%", ha="center", fontsize=9)
    a1.set_xticks(range(3))
    a1.set_xticklabels([l for l, _ in left])
    a1.set_title("Optimized client's pipeline (8 runs each)")
    # right: warm-up race by delay, previous best vs everything on
    series = [("opts 1+2 + TCP_NODELAY (earlier runs, coupled feed)", lambda d: f"colo_race_warm_{d}us", (0, 10, 50), C3),
              ("opts 1+2 + TCP_NODELAY, decoupled feed", lambda d: f"r2_race_warm_PREV_{d}us", (0, 50), OPT),
              ("+ opt 6 + opt 7 (all on)", lambda d: f"r2_race_warm_ALL_{d}us", (0, 50), C4)]
    allx = [0, 10, 50]
    w = 0.26
    for i, (lbl, pre, ds, color) in enumerate(series):
        xs, dd = [], []
        for d in ds:
            v = [race_share(f) for f in sorted(glob.glob(f"results/{pre(d)}_[0-9]"))]
            if not v:
                continue
            xs.append(allx.index(d) + (i - 1) * w)
            dd.append(mmm(v))
            rows_out.append(["warm-up excluded, window 4096", f"{lbl} @ {d} us", len(v), *mmm(v)])
        bars_with_range(a2, xs, dd, color, w, lbl)
    a2.set_xticks(range(3))
    a2.set_xticklabels([f"{d} µs" for d in allx])
    a2.set_xlabel("added one-way delay per link (delay proxy)")
    a2.set_title("Warm-up excluded, window 4,096 (3 runs each)")
    a2.legend(loc="upper center", bbox_to_anchor=(0.5, -0.17), fontsize=8, ncol=1)
    for ax in (a1, a2):
        ax.set_ylim(0, 100)
        ax.axhline(50, color=INK2, linewidth=1, linestyle=(0, (4, 3)))
        ax.grid(axis="x", visible=False)
    a1.set_ylabel("optimized share of full-pair wins (%)")
    fig.text(0, -0.24, "Share = optimized full-pair wins / (baseline + optimized full-pair wins); dashed line = a fair coin. "
             "Bars: median; whiskers: min–max.", fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "d_fill_race_share.png"))
    plt.close(fig)
    write_csv("d_fill_race.csv", ["experiment", "condition", "runs", "share_median_pct", "min", "max"], rows_out)


# (e) Colocation delay ---------------------------------------------------------
def fig_colocation():
    C = blocks("results/round2_logs/step4.log", "C")
    D = blocks("results/round2_logs/step4.log", "D")
    delays = [0, 10, 25, 50, 100]
    rows_out = []
    fig, (a1, a2) = plt.subplots(1, 2, figsize=(11, 4))
    specs = [("baseline client", "PREV", "baseline", BASE, "o", "-"),
             ("optimized: opts 1+2 + NODELAY", "PREV", "optimized", OPT, "o", "--"),
             ("optimized: + opt 6 + opt 7 (async)", "ALL", "optimized", OPT, "s", "-")]
    for lbl, cfg, client, color, marker, ls in specs:
        for ax, rate, key, scale in ((a1, "50000", "event_to_completion_ms_p50", 1e3),
                                     (a2, "50000", "event_to_completion_ms_p99", 1.0)):
            d3 = [mmm([v * scale for v in vals(C[f"{cfg} delay_us={d}"], client, key, rate)]) for d in delays]
            ax.plot(delays, [x[0] for x in d3], color=color, marker=marker, linestyle=ls, linewidth=2,
                    markersize=6, label=lbl)
            ax.fill_between(delays, [x[1] for x in d3], [x[2] for x in d3], color=color, alpha=0.10, linewidth=0)
            for d, x in zip(delays, d3):
                rows_out.append([lbl, "50 kHz completion p50 us" if ax is a1 else "50 kHz completion p99 ms", d, *x])
    for d_key, d in (("ALL_disruptor_spin delay_us=0", 0), ("ALL_disruptor_spin delay_us=100", 100)):
        if d_key in D:
            y1 = mmm([v * 1e3 for v in vals(D[d_key], "optimized", "event_to_completion_ms_p50", "50000")])
            y2 = mmm(vals(D[d_key], "optimized", "event_to_completion_ms_p99", "50000"))
            for ax, y in ((a1, y1), (a2, y2)):
                ax.errorbar([d], [y[0]], yerr=[[y[0] - y[1]], [y[2] - y[0]]], fmt="D", color=C4, markersize=7,
                            capsize=3, label="optimized: all on + Disruptor/spin" if d == 0 else None)
            rows_out.append(["all on + disruptor spin", "50 kHz completion p50 us", d, *y1])
            rows_out.append(["all on + disruptor spin", "50 kHz completion p99 ms", d, *y2])
    a1.set_ylabel("event-to-completion p50 (µs, log scale)")
    a1.set_yscale("log")
    a2.set_yscale("log")
    a1.set_title("Latency at a 50 kHz feed")
    a2.set_ylabel("event-to-completion p99 (ms, log scale)")
    a2.set_title("Tail latency at a 50 kHz feed")
    for ax in (a1, a2):
        ax.set_xlabel("added one-way delay per link (µs, delay proxy)")
        ax.set_xticks(delays)
    a1.legend(loc="upper center", bbox_to_anchor=(1.1, -0.17), fontsize=8.5, ncol=2)
    fig.text(0, -0.28, "Delay proxy on every client link (feed and exchange, both directions). 0 µs still pays the proxy's own "
             "~50–70 µs hop. Lines: median of 3 runs; band: min–max.\n20,000 events, window 4,096, tree book, decoupled feed.",
             fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "e_colocation_delay.png"))
    plt.close(fig)
    write_csv("e_colocation.csv", ["series", "measure", "delay_us", "median", "min", "max"], rows_out)


# (f) Exchange capacity ----------------------------------------------------------
def fig_exchange():
    rows_out = []
    fig, ax = plt.subplots(figsize=(6.5, 4))
    conns = [1, 2, 4]
    for w, color, lbl in ((1, C3, "1 order in flight per connection"), (32, C4, "32 orders in flight per connection")):
        d3 = []
        for c in conns:
            v = []
            for d in glob.glob(f"results/exchange_load_capacity_tree_L2_c{c}_w{w}_r[0-9]"):
                m = re.search(r"^SUMMARY (.*)$", open(d + "/loadgen.log").read(), re.M)
                v.append(float(dict(x.split("=", 1) for x in m.group(1).split())["orders_per_second"]) / 1e3)
            d3.append(mmm(v))
            rows_out.append([w, c, *d3[-1]])
        ax.errorbar(conns, [x[0] for x in d3], yerr=[[x[0] - x[1] for x in d3], [x[2] - x[0] for x in d3]],
                    color=color, marker="o", linewidth=2, capsize=3, label=lbl)
        ax.annotate(f"{d3[-1][0]:.0f}k", (conns[-1], d3[-1][0]), textcoords="offset points", xytext=(8, -3), fontsize=9)
    ax.set_xticks(conns)
    ax.set_xlabel("client connections")
    ax.set_ylabel("orders / s (thousands)")
    ax.set_ylim(0, None)
    ax.set_title("Mock exchange capacity")
    ax.legend(loc="lower right", fontsize=8.5)
    fig.text(0, -0.06, "exchange_loadgen, tree book, 2 levels, closed loop, 50,000 orders per connection. "
             "Median of 3 runs; whiskers: min–max.", fontsize=8, color=INK2)
    fig.savefig(os.path.join(FIG, "f_exchange_capacity.png"))
    plt.close(fig)
    write_csv("f_exchange_capacity.csv", ["window", "connections", "orders_per_s_k_median", "min", "max"], rows_out)


# (g) Profiling breakdown ---------------------------------------------------------
def fig_profile():
    # Shares of samples on the client's main thread (results/profiling/PROFILING_SUMMARY.md).
    cats = ["Rolling window + signal logic", "Metrics CSV (format + write)", "Market parsing",
            "send() for orders", "Clock reads", "Waiting in recv() / poll()"]
    colors = [C3, C4, C5, "#008a17", "#ee7fac", "#cfcfcf"]
    bars = [("Original config:\nbaseline client", [38.5, 33.8, 7.3, 1.0, 0.9, 16.9]),
            ("Default config:\nbaseline client", [46.8, 31.1, 8.2, 2.1, 1.0, 9.3]),
            ("Default config:\noptimized client\n(opts 1+2)", [0.2, 29.0, 7.4, 0.7, 0.4, 61.2]),
            # results/profiling/profile_allon: metrics are written after the loop (buffered), so that
            # segment is the deferred dump that fell inside the 5 s sample window.
            ("All on:\noptimized client\n(opts 1-7, decoupled feed)", [1.6, 39.1, 2.5, 1.8, 1.2, 53.3])]
    fig, ax = plt.subplots(figsize=(10, 4.4))
    for i, (lbl, shares) in enumerate(bars):
        left = 0
        y = len(bars) - 1 - i
        for c, s, color in zip(cats, shares, colors):
            ax.barh(y, s, left=left, color=color, edgecolor="white", linewidth=2, height=0.6,
                    label=c if i == 0 else None)
            if s >= 6:
                ax.text(left + s / 2, y, f"{s:.0f}%", ha="center", va="center", fontsize=8.5,
                        color="white" if color == C4 else INK)
            left += s
    ax.set_yticks(range(len(bars)))
    ax.set_yticklabels([b[0] for b in reversed(bars)], fontsize=8.5)
    ax.set_xlim(0, 100)
    ax.set_xlabel("share of samples on the client's main thread (%)")
    ax.grid(axis="y", visible=False)
    ax.set_title("Where the client's time goes (macOS sample, burst, 1,000,000 events)")
    ax.legend(ncol=3, loc="upper center", bbox_to_anchor=(0.5, -0.22), fontsize=8.5)
    fig.savefig(os.path.join(FIG, "g_profile_breakdown.png"))
    plt.close(fig)
    write_csv("g_profile.csv", ["config_client"] + cats, [[b[0].replace("\n", " ")] + b[1] for b in bars])


# (h) Pairs in flight ----------------------------------------------------------------
def fig_inflight():
    path = os.path.join(DATA, "h_inflight.csv")  # written by scripts/inflight_table.py
    rows = list(csv.DictReader(open(path)))
    conds = ["50 kHz, 0 µs", "50 kHz, 100 µs", "burst, 0 µs", "burst, 1000 µs"]
    titles = {"50 kHz, 0 µs": "50 kHz feed, 0 µs delay", "50 kHz, 100 µs": "50 kHz feed, 100 µs delay",
              "burst, 0 µs": "Burst, 0 µs delay", "burst, 1000 µs": "Burst, 1 ms delay"}
    fig, axes = plt.subplots(2, 4, figsize=(14, 6), sharex=True)
    for j, c in enumerate(conds):
        rr = sorted((r for r in rows if r["condition"] == c), key=lambda r: int(r["n"]))
        if not rr:
            continue
        ns = [int(r["n"]) for r in rr]
        for i, (key, color, label) in enumerate((("coverage_pct", C3, "signal coverage (%)"),
                                                  ("fill_p50_us", OPT, "event-to-fill p50 (µs)"))):
            ax = axes[i][j]
            med = [float(r[key]) for r in rr]
            lo = [m - float(r[key + "_min"]) for m, r in zip(med, rr)]
            hi = [float(r[key + "_max"]) - m for m, r in zip(med, rr)]
            ax.errorbar(ns, med, yerr=[lo, hi], color=color, marker="o", linewidth=2, capsize=3)
            ax.set_xscale("log", base=2)
            ax.set_xticks(ns)
            ax.set_xticklabels([str(n) for n in ns])
            if key == "coverage_pct":
                ax.set_ylim(0, 105)
                ax.set_title(titles[c])
            else:
                ax.set_ylim(0, None)
                ax.set_xlabel("max pairs in flight (N)")
            if j == 0:
                ax.set_ylabel(label)
    fig.text(0, -0.04, "Optimized client with all optimizations on, async orders, decoupled feed, TCP_NODELAY, delay proxy on every link. "
             "Coverage = pairs sent / entry signals.\n20,000 events, window 4,096, tree book. Median of 3 runs; whiskers: min–max.",
             fontsize=8, color=INK2)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "h_inflight_tradeoff.png"))
    plt.close(fig)


# (i) Paper techniques: loop unrolling, cache warming, busy-polling ----------------
def fig_warm():
    a = list(csv.DictReader(open(os.path.join(DATA, "i_warm_rolling.csv"))))   # scripts/warm_table.py
    b = list(csv.DictReader(open(os.path.join(DATA, "i_warm_50khz.csv"))))
    c = list(csv.DictReader(open(os.path.join(DATA, "i_warm_race.csv"))))
    fig, axes = plt.subplots(1, 3, figsize=(14, 4.2))
    names = {"baseline": "deque\n(baseline)", "array": "fixed array", "unrolled": "fixed array\n+ 4x unrolled", "optimized": "O(1) running\nsums (opt 1)"}
    ax = axes[0]
    xs = range(len(a))
    vals = [float(r["decision_us_p50_median"]) for r in a]
    ax.bar(xs, vals, color=[BASE, C5, C4, OPT], width=0.6, edgecolor="white", linewidth=2)
    for x, v in zip(xs, vals):
        ax.text(x, v * 1.15, f"{v:.2f} µs" if v >= 0.1 else f"{v:.3f} µs", ha="center", fontsize=8.5, color=INK)
    ax.set_yscale("log")
    ax.set_ylim(0.02, 30)
    ax.set_xticks(list(xs))
    ax.set_xticklabels([names.get(r["rolling"], r["rolling"]) for r in a], fontsize=8.5)
    ax.set_ylabel("decision time p50 (µs, log scale)")
    ax.set_title("Rolling z-score, window 4,096")
    ax.grid(axis="x", visible=False)

    labels = [f"warm {r['warm']}\nidle {r['idle']}" for r in b]
    ax = axes[1]
    x = list(range(len(b)))
    for off, key, lo, hi, color, lab in ((-0.18, "fill_us_p50_median", "min", "max", OPT, "event-to-fill p50"),
                                         (0.18, "completion_us_p50_median", None, None, C3, "completion p50")):
        vals = [float(r[key]) for r in b]
        ax.bar([i + off for i in x], vals, width=0.34, color=color, edgecolor="white", linewidth=2, label=lab)
        if lo:
            ax.errorbar([i + off for i in x], vals,
                        yerr=[[v - float(r["min"]) for v, r in zip(vals, b)], [float(r["max"]) - v for v, r in zip(vals, b)]],
                        fmt="none", ecolor=INK, capsize=3, linewidth=1)
        for i, v, r in zip(x, vals, b):
            top = float(r["max"]) if lo else v
            ax.text(i + off, top + 2, f"{v:.0f}", ha="center", fontsize=8, color=INK)
    ax.set_xticks(x)
    ax.set_xticklabels(labels, fontsize=8.5)
    ax.set_ylabel("µs (median of 5 runs)")
    ax.set_title("50 kHz feed, all on, direct")
    ax.legend(loc="upper center", bbox_to_anchor=(0.5, -0.2), ncol=2, fontsize=8.5)
    ax.grid(axis="x", visible=False)

    ax = axes[2]
    x = list(range(len(c)))
    vals = [float(r["share_median_pct"]) for r in c]
    ax.bar(x, vals, width=0.6, color=OPT, edgecolor="white", linewidth=2)
    ax.errorbar(x, vals, yerr=[[v - float(r["min"]) for v, r in zip(vals, c)], [float(r["max"]) - v for v, r in zip(vals, c)]],
                fmt="none", ecolor=INK, capsize=3, linewidth=1)
    for i, v, r in zip(x, vals, c):
        ax.text(i, float(r["max"]) + 1.2, f"{v:.1f}%", ha="center", fontsize=8.5, color=INK)
    ax.set_xticks(x)
    ax.set_xticklabels([f"warm {r['warm']}\nidle {r['idle']}" for r in c], fontsize=8.5)
    ax.set_ylim(50, 100)
    ax.set_ylabel("optimized share of full-pair wins (%)")
    ax.set_title("Warm-up fill race, delay proxy 0 µs")
    ax.grid(axis="x", visible=False)
    fig.text(0, -0.06, "Left: burst, 20,000 events, 5 runs. Middle: 20,000 events at 50 kHz, 5 runs, whiskers min–max. "
             "Right: 10,000 events (5,904 trials), 3 runs, whiskers min–max.\n"
             "warm on = build a dummy order pair and parse canned replies on every non-trading event; idle spin = busy-poll the feed socket instead of blocking.",
             fontsize=8, color=INK2)
    fig.tight_layout()
    fig.savefig(os.path.join(FIG, "i_paper_techniques.png"))
    plt.close(fig)


if __name__ == "__main__":
    for f in (fig_ladder, fig_nagle, fig_books, fig_race, fig_colocation, fig_exchange, fig_profile, fig_inflight, fig_warm):
        try:
            f()
            print("ok", f.__name__)
        except Exception as e:  # keep going; report which figure failed
            print("FAILED", f.__name__, repr(e))
