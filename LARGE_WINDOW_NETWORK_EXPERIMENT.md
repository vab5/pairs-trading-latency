# Large-window stress test with network delay

Run date: 2026-12-06

## Question

Does the optimized rolling-statistics implementation keep an end-to-end latency or throughput advantage when the 4,096-sample stress test also has emulated network delay?

## Method

- Used the same 4,096-sample window, tree exchange book, 2.5 entry threshold, one-unit order quantity, and 20,000 deterministic feed events as the prior large-window stress test.
- Compared baseline and optimized clients at a paced 50,000 events/s and with an unpaced burst. The two clients shared the feed and exchange in each run.
- Kept the previous direct-network results as the control and added fixed Toxiproxy delays of 1, 2, and 5 ms, with zero jitter. Each condition has three repetitions, for 24 run folders total across direct and delayed conditions.
- Configured the fixed delay in each direction on each client's proxied feed and exchange TCP connections. The configured 1/2/5 ms is a per-direction link delay, not a target for total event-to-fill latency. Queueing and multiple network exchanges add to end-to-end time.
- Reported the median of the three run-level summaries for each client and condition. The combined CSV contains the per-run values.

## Results

Throughput is in events/s. Completion is event-to-completion latency in milliseconds, shown as p50 / p99 for baseline and optimized clients. Values are medians across three repetitions.

| Network condition | Offered workload | Throughput, baseline / optimized | Completion p50, baseline / optimized | Completion p99, baseline / optimized |
|---|---|---:|---:|---:|
| Direct | 50,000 events/s | 50,001 / 50,007 | 0.045 / 0.027 | 0.181 / 0.128 |
| Direct | Burst | 78,289 / 141,014 | 77.617 / 35.893 | 187.513 / 75.574 |
| Toxiproxy, 1 ms each direction | 50,000 events/s | 13,724 / 14,968 | 353.816 / 326.384 | 1,041.531 / 923.533 |
| Toxiproxy, 1 ms each direction | Burst | 14,134 / 15,402 | 487.220 / 449.390 | 1,335.981 / 1,222.404 |
| Toxiproxy, 2 ms each direction | 50,000 events/s | 7,748 / 8,041 | 767.873 / 740.850 | 2,149.682 / 2,059.048 |
| Toxiproxy, 2 ms each direction | Burst | 7,756 / 7,992 | 916.257 / 885.670 | 2,481.275 / 2,409.513 |
| Toxiproxy, 5 ms each direction | 50,000 events/s | 3,355 / 3,362 | 2,039.358 / 2,029.849 | 5,488.167 / 5,476.543 |
| Toxiproxy, 5 ms each direction | Burst | 3,344 / 3,351 | 2,206.632 / 2,206.613 | 5,844.466 / 5,832.847 |

The decision-stage improvement remained large: baseline p50 was about 5.1–7.5 μs across these runs, while optimized p50 was about 0.041–0.042 μs. The overall result changed with network delay, though. At 1 ms, optimized throughput was about 9% higher than baseline. At 2 ms, the gap was about 3–4%. At 5 ms, it was about 0.2%, and p50/p99 completion latencies were nearly the same.

Both clients fell behind the offered rate once delay was enabled. For example, at 50,000 events/s with 5 ms configured delay each way, measured throughput was only about 3,355–3,362 events/s and p99 completion latency was about 5.5 seconds. That latency includes the accumulated input queue; it is not caused by a single 5 ms network hop. The network and queueing costs overwhelmed most of the compute-stage advantage at the higher delays.

All 24 run comparisons retained equivalent signals and z-scores; the comparison artifacts report no signal or z-score mismatches. This confirms the optimization changed execution cost without changing the strategy decisions on the tested input.

## Interpretation and limits

This experiment extends the direct large-window result: reducing rolling-statistics work can improve throughput under a speed-sensitive load, but the end-to-end benefit shrinks when the emulated links become the bottleneck. It does not show increased trading profit or predict live-market fills. Prices and liquidity are synthetic, Toxiproxy is a controlled local emulator, and the project still has no inventory accounting, closing trades, fees, or P&L model.

## Data

- Combined run-by-run metrics: [results/large_window_network_comparison_summary.csv](results/large_window_network_comparison_summary.csv)
- Master run ledger, including all earlier runs and raw artifact links: [EXPERIMENT_LOG.md](EXPERIMENT_LOG.md)
- Direct control sweep: [results/sweep_20261205-104500_summary.csv](results/sweep_20261205-104500_summary.csv)
- 1 ms runs: [results/sweep_20261206-102513_summary.csv](results/sweep_20261206-102513_summary.csv)
- 2 ms runs: [results/sweep_20261206-102603_summary.csv](results/sweep_20261206-102603_summary.csv)
- 5 ms runs: [results/sweep_20261206-102707_summary.csv](results/sweep_20261206-102707_summary.csv)
