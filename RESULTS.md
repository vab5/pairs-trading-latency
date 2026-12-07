# Initial experiment results

> **Note added 2026-12-06 (report accuracy check).** [FINAL_REPORT.md](FINAL_REPORT.md) is the authoritative account. These first-round results are kept as recorded, with these caveats:
>
> 1. **Burst runs used the coupled feed**, which sends to both clients in one loop, so the slower client throttles the feed. Burst latency (for example "p99 about 60% lower") is backlog, not per-event speed. Latency comparisons in the final report use a paced 50 kHz feed, and burst throughput was remeasured with a decoupled feed (FINAL_REPORT §6).
> 2. **The low throughput at 1 ms of Toxiproxy delay** is not an emulator artifact. The microsecond delay proxy reproduces it, and the cause is the strategy blocking for a full fill round trip on every signal (FINAL_REPORT §8.1).
> 3. **The direct fill-race result (93.9% at window 4,096)** comes from an early setup. Final-round race shares are 79–90%, depending on the feed mode, the delay and the optimizations (FINAL_REPORT §9).

Run dates: 2026-12-04 to 2026-12-06

## Overall finding

The optimization has a clear effect on the calculation stage, but its end-to-end impact depends on workload. At a 256-sample window and 1,000 events/s, the network-delay sweep did not show a consistent fill-latency improvement. Under the 4,096-sample stress workload, the optimized strategy processed substantially more burst traffic and won most full pairs in the direct scarce-liquidity race. These findings are complementary: one workload is dominated by link and exchange latency, while the other makes rolling-statistics computation a larger part of the critical path.

## Setup

The direct load sweep ran on the native Apple Silicon macOS host. Each run processed 10,000 deterministic events with a 256-sample rolling window and entry threshold 2.5. The experiment compared baseline and optimized strategy clients on both exchange-book implementations: a two-level tree book and a two-level bounded-array book. Offered rates were 1,000 events/s, 10,000 events/s, and an unpaced burst. Each combination had five repetitions.

The clients shared one feed and one exchange within each run. All 30 run directories report zero signal mismatches and zero z-score mismatches between clients; maximum absolute z-score difference was zero. Fill quantities also matched in these high-depth load runs.

The table shows the median across five run summaries. Throughput is events per second. Latencies are event-to-completion measurements; decision time is the strategy's per-event calculation and decision stage.

| Offered rate | Book | Throughput, baseline / optimized | Completion p50 ms, baseline / optimized | Completion p99 ms, baseline / optimized | Decision p50 μs, baseline / optimized |
|---:|---|---:|---:|---:|---:|
| Burst | Tree | 131,177 / 139,214 | 21.996 / 19.844 | 43.662 / 39.072 | 0.458 / 0.041 |
| Burst | Bounded | 129,411 / 137,327 | 22.774 / 20.825 | 43.953 / 39.445 | 0.458 / 0.041 |
| 1,000 | Tree | 1,000 / 1,000 | 0.060 / 0.059 | 0.387 / 0.401 | 0.708 / 0.125 |
| 1,000 | Bounded | 1,000 / 1,000 | 0.059 / 0.058 | 0.350 / 0.352 | 0.750 / 0.125 |
| 10,000 | Tree | 10,001 / 10,001 | 0.026 / 0.025 | 0.127 / 0.122 | 0.542 / 0.042 |
| 10,000 | Bounded | 10,001 / 10,001 | 0.026 / 0.025 | 0.128 / 0.124 | 0.542 / 0.042 |

At the paced rates, the feed set throughput and end-to-end p50 stayed below 0.06 ms without proxy delay. In burst mode, the feed published roughly 300,000 events/s but each strategy processed roughly 129,000–139,000 events/s. The resulting backlog raised p50 completion latency to about 20–23 ms and p99 to about 39–44 ms.

With a 256-sample window, the optimized client's median decision stage was lower than the baseline's in these runs. Decision times are sub-microsecond and close to timer and instrumentation overhead, so they show the expected direction of the algorithmic change more clearly than a reliable speedup factor. End-to-end latency at paced rates is mostly affected by the feed, TCP scheduling, and exchange request/response path.

The tree book had slightly higher burst throughput in this two-level setup, while the bounded book had overlapping latency values. This workload is too small to establish a general winner between the representations.

## Network emulation

One additional 10,000-event tree-book run used Toxiproxy at 1,000 events/s with 2 ms one-way latency and 1 ms jitter in each direction on both client links. It retained zero signal and z-score mismatches.

| Client | Direct event-to-fill p50 / p99 ms, median of five runs | Toxiproxy event-to-fill p50 / p99 ms |
|---|---:|---:|
| Baseline | 0.259 / 0.817 | 5.575 / 6.813 |
| Optimized | 0.259 / 0.724 | 5.562 / 6.811 |

The proxy run's queue-delay p50 was about 2.1 ms, compared with about 0.06 ms in the direct runs. Event-to-fill p50 rose to about 5.6 ms. The result reflects the configured synthetic links, not an Internet or exchange-network latency estimate.

A follow-up delay sweep compared direct loopback with 1, 2, and 5 ms fixed one-way delay, using three Toxiproxy repetitions per delay and the same 1 kHz workload. The complete method and table are in NETWORK_DELAY_EXPERIMENT.md.

## Scarce-liquidity race

The 500-trial race used the bounded book, one unit at one price level for each instrument, a forced paired signal, and Toxiproxy configured with 2 ms latency and 1 ms jitter. The feed reset both books before each event and waited for both clients before beginning the next trial.

| Outcome | Trials |
|---|---:|
| Baseline won a full pair | 206 |
| Optimized won a full pair | 217 |
| Liquidity split across clients, one leg each | 77 |
| No fills | 0 |

Thus 423 of 500 trials (84.6%) produced one full pair, while 77 (15.4%) split the two legs across clients. The split trials illustrate the unhedged-leg risk the experiment is intended to expose. The eleven-trial difference in full-pair wins is from one stochastic run and is not evidence that either strategy has a consistent execution advantage.

## Speed-sensitive follow-up

To stress the rolling-statistics work itself, I ran three direct-network repetitions at each of two offered rates with a 4,096-sample window, 20,000 events per run, and the tree book. No Toxiproxy delay was enabled. All six baseline/optimized comparisons had matching signals and z-scores.

| Offered rate | Throughput events/s, baseline / optimized | Completion p50 ms, baseline / optimized | Completion p99 ms, baseline / optimized | Decision p50 μs, baseline / optimized |
|---:|---:|---:|---:|---:|
| 50,000 | 50,001 / 50,007 | 0.045 / 0.027 | 0.181 / 0.128 | 6.875 / 0.042 |
| Burst | 78,289 / 141,014 | 77.617 / 35.893 | 187.520 / 75.574 | 6.834 / 0.041 |

At 50,000 events/s, both clients met the offered rate, while the optimized client had lower queue and completion latency. In burst mode the feed published about 300,000 events/s. The optimized client processed about 80% more events per second, and its p99 completion latency was about 60% lower. This is the condition where the rolling-window optimization has a clear systems-performance effect. The sub-microsecond optimized timing is near the timer's measurement floor, so the end-to-end result is more useful than an exact decision-time speedup ratio.

I also repeated the direct scarce-liquidity race three times at each window size. Each run had 10,000 feed events; the strategy was forced to send the same signal only after its rolling window was warm. The two order directions were represented in each group.

| Window | Active race trials | Baseline full pairs | Optimized full pairs | Split-leg trials | No-fill trials |
|---:|---:|---:|---:|---:|---:|
| 16 | 29,952 | 8,193 | 8,061 | 13,698 | 0 |
| 4,096 | 17,712 | 867 | 13,237 | 3,608 | 0 |

With the small window, full-pair wins were essentially even: 50.4% baseline and 49.6% optimized among full-pair winners. With the 4,096-sample window, the optimized client won 93.9% of full pairs. These runs isolate calculation speed in a direct, local, one-unit-liquidity race. They show that speed can change who gets the fill in this deliberately competitive setup; they still do not measure profitability or predict live-market fills.

## Large-window stress with network delay

I repeated the 4,096-sample stress workload with fixed Toxiproxy delays of 1, 2, and 5 ms in each direction and zero jitter. Each delay and workload has three repetitions. The complete method and results are in [LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md); [results/large_window_network_comparison_summary.csv](results/large_window_network_comparison_summary.csv) combines run-level measurements, and the experiment ledger links each raw run.

The optimized decision stage remained around 0.04 μs p50 while the baseline was around 5–8 μs. End-to-end gains became smaller as network delay increased: optimized throughput was roughly 9% higher at 1 ms, 3–4% higher at 2 ms, and about 0.2% higher at 5 ms. At 5 ms, both clients processed only about 3,350 events/s under a 50,000 events/s offer, and p99 completion latency exceeded 5 seconds because the input queue accumulated. This local emulated test shows how network and queueing costs can hide a computation improvement; it does not establish real-market latency or profitability.

## Limits and next steps

- All prices and liquidity are synthetic; no real market data or live order routing is involved.
- The strategy prototype measures entry and fill behavior. It does not maintain position inventory, send closing orders, model fees, or calculate P&L.
- The book comparison uses only two price levels and a small local book. Larger books and deeper price ranges are needed before drawing conclusions about scaling.
- Strategy CPU and resident-memory samples are saved with each run. Short burst runs have very few samples, so the current results do not support detailed CPU or peak-memory claims.
- The race outcome should be repeated with role order and network conditions varied before treating the win counts as a strategy comparison.
- The high-load network sweep is included in this report; more repetitions and other delay/jitter profiles could further test how stable the result is.

## Data files

- Direct load and book sweep summary: results/sweep_20261204-221422_summary.csv
- Large-window stress sweep summary: results/sweep_20261205-104500_summary.csv
- Direct versus proxy run summary: results/network_comparison_summary.csv
- Controlled 1/2/5 ms delay comparison: NETWORK_DELAY_EXPERIMENT.md and results/network_delay_comparison_summary.csv
- 4,096-sample direct and delayed stress comparison: LARGE_WINDOW_NETWORK_EXPERIMENT.md and results/large_window_network_comparison_summary.csv
- Run-by-run outputs and equivalence checks: results/sweep_20261204-221422_direct_*
- Large-window post-warmup races: results/speed_race_w4096_*/
- Small-window post-warmup control races: results/speed_race_w16_*/
- Direct and network comparison run: results/final_network_1khz/
- 500-trial race summary: results/final_fill_race/fill_race_summary.csv
- 500-trial race per-event metrics: results/final_fill_race/baseline.csv and optimized.csv
