#!/usr/bin/env python3
"""Aggregate strategy metrics from a list of local run directories."""

import argparse
import csv
import math
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from loop_throughput import loop_events_per_second  # noqa: E402


def percentile(values, fraction):
    if not values:
        return ""
    ordered = sorted(values)
    index = max(0, min(len(ordered) - 1, math.ceil(fraction * len(ordered)) - 1))
    return ordered[index]


def read_config(path):
    config = {}
    for line in path.read_text().splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            config[key] = value
    return config


def read_summary(path):
    summary = {}
    for line in path.read_text().splitlines():
        if not line.startswith("SUMMARY "):
            continue
        for item in line.split()[1:]:
            if "=" in item:
                key, value = item.split("=", 1)
                summary[key] = value
    return summary


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("run_dirs", nargs="+", type=Path)
    args = parser.parse_args()

    columns = [
        "run_id", "network_mode", "delay_ms", "jitter_ms", "delay_us", "jitter_us", "book", "fill_race",
        "rate_hz", "window", "entry_z", "quantity", "levels", "client", "mode",
        "events", "signals", "filled_orders", "events_per_second",
        "queue_ms_p50", "queue_ms_p95", "queue_ms_p99",
        "event_to_completion_ms_p50", "event_to_completion_ms_p95",
        "event_to_completion_ms_p99", "event_to_fill_ms_p50",
        "event_to_fill_ms_p95", "event_to_fill_ms_p99",
        "decision_us_p50", "decision_us_p95", "decision_us_p99",
        "order_build_us_p50", "order_build_us_p95", "order_build_us_p99",
        "orders_send_ms_p50", "orders_send_ms_p95", "orders_send_ms_p99",
        "order_path_us_p50", "order_path_us_p95", "order_path_us_p99",
        "handoff_us_p50", "handoff_us_p95", "handoff_us_p99",
        "exchange_match_us_p50", "exchange_match_us_p95", "exchange_match_us_p99",
        "exchange_response_ms_p50", "exchange_response_ms_p95", "exchange_response_ms_p99",
        "pair_exchange_span_ms_p50", "pair_exchange_span_ms_p95", "pair_exchange_span_ms_p99",
        "mean_cpu_percent", "max_rss_kb", "exchange_mean_cpu_percent",
        "exchange_max_rss_kb",
        "feed_mode", "tcp_nodelay", "opt_rolling", "opt_orders", "opt_pipeline", "opt_wait",
        "opt_metrics", "opt_parse", "opt_async", "orders_skipped", "events_per_second_loop", "opt_inflight", "opt_warm", "opt_idle",
    ]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with args.output.open("w", newline="") as output:
        writer = csv.DictWriter(output, fieldnames=columns)
        writer.writeheader()
        for run_dir in args.run_dirs:
            config = read_config(run_dir / "run_config.txt")
            for client in ("baseline", "optimized"):
                csv_path = run_dir / (client + ".csv")
                log_path = run_dir / (client + ".log")
                with csv_path.open(newline="") as source:
                    rows = list(csv.DictReader(source))
                queue = [float(row["queue_delay_ns"]) / 1e6 for row in rows if row.get("queue_delay_ns")]
                completion = [float(row["event_to_completion_ns"]) / 1e6 for row in rows
                              if row.get("event_to_completion_ns")]
                fills = [float(row["event_to_fill_ns"]) / 1e6 for row in rows
                         if row.get("event_to_fill_ns")]
                stage_specs = {
                    "decision_us": ("decision_ns", 1e3),
                    "order_build_us": ("order_build_ns", 1e3),
                    "orders_send_ms": ("orders_send_ns", 1e6),
                    "order_path_us": ("order_path_ns", 1e3),
                    "handoff_us": ("handoff_ns", 1e3),
                    "exchange_match_us": ("exchange_match_ns", 1e3),
                    "exchange_response_ms": ("exchange_response_ns", 1e6),
                    "pair_exchange_span_ms": ("pair_exchange_span_ns", 1e6),
                }
                stage_values = {}
                for prefix, (column, scale) in stage_specs.items():
                    values = [float(row[column]) / scale for row in rows
                              if row.get(column)]
                    for label, fraction in (("p50", 0.50), ("p95", 0.95), ("p99", 0.99)):
                        stage_values[prefix + "_" + label] = percentile(values, fraction)
                summary = read_summary(log_path)
                cpu_values = []
                rss_values = []
                exchange_cpu_values = []
                exchange_rss_values = []
                resource_path = run_dir / "resources.csv"
                if resource_path.exists():
                    with resource_path.open(newline="") as source:
                        for sample in csv.DictReader(source):
                            if sample.get("process") == client:
                                cpu_values.append(float(sample["cpu_percent"]))
                                rss_values.append(int(sample["rss_kb"]))
                            elif sample.get("process") == "exchange":
                                exchange_cpu_values.append(float(sample["cpu_percent"]))
                                exchange_rss_values.append(int(sample["rss_kb"]))
                writer.writerow({
                    "run_id": run_dir.name,
                    "network_mode": config.get("network_mode", ""),
                    "delay_ms": config.get("delay_ms", ""),
                    "jitter_ms": config.get("jitter_ms", ""),
                    "delay_us": config.get("delay_us", ""),
                    "jitter_us": config.get("jitter_us", ""),
                    "book": config.get("book", ""),
                    "fill_race": config.get("fill_race", ""),
                    "rate_hz": config.get("rate_hz", ""),
                    "window": config.get("window", ""),
                    "entry_z": config.get("entry_z", ""),
                    "quantity": config.get("quantity", ""),
                    "levels": config.get("levels", ""),
                    "client": client,
                    "mode": summary.get("mode", ""),
                    "events": summary.get("events", len(rows)),
                    "signals": summary.get("signals", ""),
                    "filled_orders": summary.get("filled_orders", ""),
                    "events_per_second": summary.get("events_per_second", ""),
                    "feed_mode": config.get("feed_mode", "coupled"),
                    "tcp_nodelay": config.get("tcp_nodelay", ""),
                    "opt_rolling": config.get("optimized_rolling", ""),
                    "opt_orders": config.get("optimized_orders", ""),
                    "opt_pipeline": config.get("optimized_pipeline", ""),
                    "opt_wait": config.get("optimized_wait", ""),
                    "opt_metrics": config.get("optimized_metrics", "stream"),
                    "opt_parse": config.get("optimized_parse", "baseline"),
                    "opt_async": config.get("optimized_async", "0"),
                    "opt_inflight": config.get("optimized_inflight", "1"),
                    "opt_warm": config.get("optimized_warm", "off"),
                    "opt_idle": config.get("optimized_idle", "block"),
                    "events_per_second_loop": loop_events_per_second(csv_path),
                    "orders_skipped": sum(int(row.get("orders_skipped") or 0) for row in rows),
                    "queue_ms_p50": percentile(queue, 0.50),
                    "queue_ms_p95": percentile(queue, 0.95),
                    "queue_ms_p99": percentile(queue, 0.99),
                    "event_to_completion_ms_p50": percentile(completion, 0.50),
                    "event_to_completion_ms_p95": percentile(completion, 0.95),
                    "event_to_completion_ms_p99": percentile(completion, 0.99),
                    "event_to_fill_ms_p50": percentile(fills, 0.50),
                    "event_to_fill_ms_p95": percentile(fills, 0.95),
                    "event_to_fill_ms_p99": percentile(fills, 0.99),
                    **stage_values,
                    "mean_cpu_percent": (sum(cpu_values) / len(cpu_values)
                                         if cpu_values else ""),
                    "max_rss_kb": max(rss_values) if rss_values else "",
                    "exchange_mean_cpu_percent": (
                        sum(exchange_cpu_values) / len(exchange_cpu_values)
                        if exchange_cpu_values else ""),
                    "exchange_max_rss_kb": max(exchange_rss_values)
                    if exchange_rss_values else "",
                })
    print("Wrote", args.output)


if __name__ == "__main__":
    main()
