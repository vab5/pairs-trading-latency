#!/usr/bin/env python3
"""Build a Markdown index of every individual experiment under results/."""

import argparse
import csv
import json
import math
import re
from pathlib import Path


PROJECT_DIR = Path(__file__).resolve().parent.parent
RESULTS_DIR = PROJECT_DIR / "results"
ARCHIVE_RESULTS_DIR = PROJECT_DIR / "archive" / "results"  # early runs moved out of results/
ORDERS = {"BUY_ALPHA_SELL_BETA", "SELL_ALPHA_BUY_BETA"}


def read_config(path):
    values = {}
    if path.exists():
        for line in path.read_text().splitlines():
            if "=" in line:
                key, value = line.split("=", 1)
                values[key] = value
    return values


def read_summary(path):
    values = {}
    if path.exists():
        for line in path.read_text().splitlines():
            if line.startswith("SUMMARY "):
                row = {}
                for item in line.split()[1:]:
                    if "=" in item:
                        key, value = item.split("=", 1)
                        row[key] = value
                values[row.get("client", "")] = row
    return values


def read_rows(path):
    if not path.exists():
        return []
    with path.open(newline="") as source:
        return list(csv.DictReader(source))


def percentile(values, fraction):
    if not values:
        return None
    ordered = sorted(values)
    index = max(0, min(len(ordered) - 1, math.ceil(fraction * len(ordered)) - 1))
    return ordered[index]


def measurement(rows, column, scale):
    values = []
    for row in rows:
        value = row.get(column, "")
        if value:
            try:
                values.append(float(value) / scale)
            except ValueError:
                pass
    p50 = percentile(values, 0.50)
    p99 = percentile(values, 0.99)
    if p50 is None:
        return "—"
    return f"{p50:.3f}/{p99:.3f}"


def summary_pair(summaries, key, precision=1):
    result = []
    for client in ("baseline", "optimized"):
        value = summaries.get(client, {}).get(key, "")
        if not value:
            result.append("—")
            continue
        try:
            result.append(f"{float(value):,.{precision}f}")
        except ValueError:
            result.append(value)
    return " / ".join(result)


def load_toxiproxy(path):
    if not path.exists():
        return {}
    try:
        return json.loads(path.read_text())
    except (OSError, json.JSONDecodeError):
        return {}


def infer_comparison(path, baseline, optimized, baseline_rows, optimized_rows):
    if path.exists():
        text = path.read_text()
        match = re.search(r"equivalent=(true|false)", text)
        if match:
            status = "pass" if match.group(1) == "true" else "mismatch"
            fill_match = re.search(r"fill_quantity_mismatches=(\d+)", text)
            if fill_match and int(fill_match.group(1)):
                status += f"; fill qty diffs {fill_match.group(1)}"
            return status
    if not baseline_rows or not optimized_rows:
        return "not available"
    paired = min(len(baseline_rows), len(optimized_rows))
    signal_errors = 0
    zscore_errors = 0
    fill_errors = 0
    for left, right in zip(baseline_rows, optimized_rows):
        signal_errors += left.get("signal", "") != right.get("signal", "")
        fill_errors += left.get("filled_qty", "") != right.get("filled_qty", "")
        left_z, right_z = left.get("zscore", ""), right.get("zscore", "")
        if bool(left_z) != bool(right_z):
            zscore_errors += 1
        elif left_z and right_z:
            zscore_errors += abs(float(left_z) - float(right_z)) > 1e-6
    if (len(baseline_rows) != len(optimized_rows) or
            signal_errors or zscore_errors):
        return f"mismatch (sig {signal_errors}, z {zscore_errors})"
    suffix = f"; fill qty diffs {fill_errors}" if fill_errors else ""
    return "pass (derived)" + suffix


def artifact_links(run_dir, files):
    links = []
    for filename, label in files:
        if (run_dir / filename).exists():
            relative = (run_dir / filename).relative_to(PROJECT_DIR).as_posix()
            links.append(f"[{label}]({relative})")
    return " · ".join(links) if links else "—"


def run_row(run_dir):
    config = read_config(run_dir / "run_config.txt")
    toxiproxy = load_toxiproxy(run_dir / "toxiproxy.json")
    summaries = read_summary(run_dir / "baseline.log")
    summaries.update(read_summary(run_dir / "optimized.log"))
    baseline_rows = read_rows(run_dir / "baseline.csv")
    optimized_rows = read_rows(run_dir / "optimized.csv")

    network = config.get("network_mode")
    if not network:
        network = "toxiproxy (inferred)" if toxiproxy else "direct (inferred)"
    delay = config.get("delay_ms", toxiproxy.get("delay_ms_each_direction"))
    jitter = config.get("jitter_ms", toxiproxy.get("jitter_ms"))
    network_text = network
    if network == "delayproxy":
        network_text += f", {config.get('delay_us', '?')} us delay"
        if config.get("jitter_us") not in (None, "", "0"):
            network_text += f", {config.get('jitter_us')} us jitter"
    elif delay is not None:
        network_text += f", {delay} ms delay"
        if jitter is not None:
            network_text += f", {jitter} ms jitter"

    exchange_log = (run_dir / "exchange.log").read_text(errors="replace") \
        if (run_dir / "exchange.log").exists() else ""
    book = config.get("book")
    if not book:
        book = "bounded (inferred)" if "using bounded book" in exchange_log else "tree (inferred)"
    rate = config.get("rate_hz")
    if rate == "0":
        rate_text = "burst"
    elif rate:
        rate_text = rate + " Hz"
    else:
        rate_text = "unrecorded"
    if config.get("window"):
        window_text = config["window"]
    else:
        window_text = "unrecorded"
    race = config.get("fill_race", "1" if (run_dir / "fill_race_summary.csv").exists() else "0")
    if race == "1":
        race_text = "race"
        if config.get("fill_race_after_warmup") == "1":
            race_text += ", post-warmup"
    else:
        race_text = "load"
    setup = f"{network_text}; {book}; {rate_text}; window {window_text}; {race_text}"
    extras = []
    if config.get("feed_mode", "coupled") != "coupled":
        extras.append("feed " + config["feed_mode"])
    if config.get("optimized_pipeline", "single") != "single":
        extras.append(config["optimized_pipeline"] + "/" + config.get("optimized_wait", "yield"))
    if config.get("optimized_metrics", "stream") != "stream":
        extras.append("metrics " + config["optimized_metrics"])
    if config.get("optimized_parse", "baseline") != "baseline":
        extras.append("parse " + config["optimized_parse"])
    if config.get("optimized_async", "0") == "1":
        extras.append("async" if config.get("optimized_inflight", "1") == "1"
                      else "async, " + config["optimized_inflight"] + " in flight")
    if config.get("optimized_rolling", "optimized") in ("array", "unrolled"):
        extras.append("rolling " + config["optimized_rolling"])
    if config.get("optimized_warm", "off") != "off":
        extras.append("warm " + config["optimized_warm"])
    if config.get("optimized_idle", "block") != "block":
        extras.append("idle " + config["optimized_idle"])
    if extras:
        setup += "; " + ", ".join(extras)

    baseline_count = len(baseline_rows) or summaries.get("baseline", {}).get("events", "")
    optimized_count = len(optimized_rows) or summaries.get("optimized", {}).get("events", "")
    event_count = baseline_count or optimized_count or "—"
    queue = (
        measurement(baseline_rows, "queue_delay_ns", 1e6),
        measurement(optimized_rows, "queue_delay_ns", 1e6),
    )
    completion = (
        measurement(baseline_rows, "event_to_completion_ns", 1e6),
        measurement(optimized_rows, "event_to_completion_ns", 1e6),
    )
    decision = (
        measurement(baseline_rows, "decision_ns", 1e3),
        measurement(optimized_rows, "decision_ns", 1e3),
    )
    fills = summary_pair(summaries, "filled_orders", precision=0)
    signals = summary_pair(summaries, "signals", precision=0)

    race_summary = read_rows(run_dir / "fill_race_summary.csv")
    if race_summary:
        row = race_summary[0]
        race_result = (
            f"{row.get('trials','?')} trials; full pairs "
            f"{row.get('baseline_full_pair','?')}/{row.get('optimized_full_pair','?')}; "
            f"split {row.get('split_pair_trials','?')}; no fill {row.get('no_fill_trials','?')}"
        )
    elif race == "1":
        race_result = "summary unavailable"
    else:
        race_result = "—"

    comparison = infer_comparison(
        run_dir / "comparison.txt", None, None, baseline_rows, optimized_rows)
    links = artifact_links(run_dir, [
        ("run_config.txt", "config"),
        ("baseline.csv", "baseline CSV"),
        ("optimized.csv", "optimized CSV"),
        ("baseline.log", "baseline log"),
        ("optimized.log", "optimized log"),
        ("comparison.txt", "comparison"),
        ("fill_race_summary.csv", "race summary"),
        ("toxiproxy.json", "proxy config"),
    ])
    return [
        run_dir.name,
        setup,
        str(event_count),
        summary_pair(summaries, "events_per_second"),
        f"{queue[0]} / {queue[1]}",
        f"{completion[0]} / {completion[1]}",
        f"{decision[0]} / {decision[1]}",
        signals,
        fills,
        comparison,
        race_result,
        links,
    ]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, default=PROJECT_DIR / "EXPERIMENT_LOG.md")
    args = parser.parse_args()
    args.output.parent.mkdir(parents=True, exist_ok=True)

    run_dirs = sorted(
        (path for base in (RESULTS_DIR, ARCHIVE_RESULTS_DIR) if base.exists()
         for path in base.iterdir()
         if path.is_dir() and any((path / name).exists() for name in (
             "baseline.csv", "baseline.log", "optimized.csv", "optimized.log"
         ))),
        key=lambda path: path.name,
    )
    rows = [run_row(path) for path in run_dirs]

    lines = [
        "# Experiment run log",
        "",
        "This ledger indexes every individual run folder found under results/ and archive/results/ (early runs). "
        "The per-event CSV and log links contain the full raw measurements; "
        "the table summarizes throughput, queue latency, completion latency, "
        "decision-stage timing, strategy equivalence, and race outcomes.",
        "",
        "For older runs created before run_config.txt and comparison.txt were added, "
        "configuration values are inferred where possible and otherwise marked unrecorded. "
        "A dash means that the older run did not save that metric.",
        "",
        f"Indexed run folders: {len(rows)}.",
        "",
        "| Run | Conditions | Events | Throughput events/s (base / optimized) | Queue p50/p99 ms (base / optimized) | Completion p50/p99 ms (base / optimized) | Decision p50/p99 μs (base / optimized) | Signals (base / optimized) | Filled orders (base / optimized) | Equivalence | Fill-race outcomes | Artifacts |",
        "|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|---|",
    ]
    for row in rows:
        lines.append("| " + " | ".join(str(value).replace("|", "\\|").replace("\n", " ") for value in row) + " |")

    aggregate_files = sorted(
        (path for base in (RESULTS_DIR, ARCHIVE_RESULTS_DIR) if base.exists()
         for path in base.glob("*summary.csv") if path.is_file()),
        key=lambda path: path.name,
    )
    lines.extend([
        "",
        "## Aggregate summary tables",
        "",
        "These CSVs combine runs or record a specialized experiment summary:",
        "",
    ])
    if aggregate_files:
        for path in aggregate_files:
            relative = path.relative_to(PROJECT_DIR).as_posix()
            lines.append(f"- [{path.name}]({relative})")
    else:
        lines.append("- No aggregate CSVs found.")

    args.output.write_text("\n".join(lines) + "\n")
    print(f"Wrote {args.output} with {len(rows)} run folders.")


if __name__ == "__main__":
    main()
