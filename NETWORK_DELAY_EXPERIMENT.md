# Controlled network-delay experiment

## Question

How does a fixed one-way delay on the local TCP links affect latency from the market update to the strategy and from the strategy to an exchange fill?

This report isolates the network-delay question for a 256-sample window at 1,000 events/s. It is not the overall verdict on the optimization. The separate large-window stress tests did show higher burst throughput and a substantial advantage in the deliberately competitive fill-race; see the speed-sensitive section in RESULTS.md.

## Method

- Each run used the same 10,000-event trace, a 1,000 events/s feed rate, a 256-sample rolling window, a tree book, and quantity one.
- The direct condition reuses five matching runs from the main load sweep. Each Toxiproxy delay condition has three repetitions.
- Toxiproxy applied the selected delay in both directions on each client's feed and exchange link. Jitter was zero, so the experiment changes fixed delay only.
- Every run had zero baseline/optimized signal mismatches and zero z-score mismatches. Both clients emitted 305 signals and filled 610 orders per run.
- The values below are medians of the run-level p50 or p99 summaries, not percentiles calculated by pooling all events across runs.

## Results

Throughput cells list baseline / optimized. Latency cells list baseline p50/p99 · optimized p50/p99.

| Added delay per link direction | Repetitions | Throughput events/s | Queue p50 / p99 ms | Event-to-fill p50 / p99 ms | Meaningful end-to-end evidence that optimization helps in this network-delay condition? |
|---:|---:|---:|---:|---:|---|
| Direct | 5 | 1,000 / 1,000 | 0.058 / 0.297 · 0.058 / 0.295 | 0.259 / 0.817 · 0.259 / 0.724 | No clear gain in this workload: fill p50 ties; the small p99 edge for optimized is not consistent evidence. |
| 1 ms | 3 | 1,000 / 1,000 | 1.165 / 7.054 · 1.165 / 7.516 | 3.541 / 10.658 · 3.542 / 12.695 | No clear gain here: fill p50 ties and p99 favors baseline in the median summaries. |
| 2 ms | 3 | 1,000 / 1,000 | 2.178 / 7.866 · 2.177 / 8.171 | 6.566 / 13.750 · 6.557 / 13.786 | No clear gain here: p50 and p99 are effectively tied. |
| 5 ms | 3 | 1,000 / 1,000 | 5.218 / 17.089 · 5.218 / 16.358 | 15.619 / 26.544 · 15.622 / 22.778 | Inconclusive here: p50 ties; the p99 median favors optimized, but paired repetitions are inconsistent. |

The p50 queue delay tracks the configured delay closely. Event-to-fill p50 rises by roughly three milliseconds for each additional one millisecond of configured delay. A filled trade traverses the feed link, sends orders over the exchange link, and receives exchange responses over that link.

Throughput remained near the 1,000 events/s offered rate at every condition. At these settings, added network latency affected response time much more than the difference between the baseline and optimized calculations. This sweep shows no consistent end-to-end latency improvement across p50 and p99 for this particular workload. The 4,096-sample, high-load and fill-race results in RESULTS.md answer a different question and do show positive effects when computation speed is more consequential.

The p99 values have noticeable run-to-run variation even with Toxiproxy jitter disabled. Local process scheduling, TCP buffering, and queueing still affect the tail. Use the run-by-run rows in the experiment log when examining that variation.

## Limits

These are controlled loopback tests with delay injected by Toxiproxy. They do not represent a measured exchange route, a full network topology, packet loss, bandwidth constraints, or a universal real-world latency profile.

## Data

- Combined per-run comparison: results/network_delay_comparison_summary.csv
- Direct control runs: results/sweep_20261204-221422_direct_tree_1000hz_*
- 1 ms runs: results/sweep_20261206-095609_toxiproxy_tree_1000hz_*
- 2 ms runs: results/sweep_20261206-095706_toxiproxy_tree_1000hz_*
- 5 ms runs: results/sweep_20261206-095804_toxiproxy_tree_1000hz_*
- Complete history and links to every run artifact: EXPERIMENT_LOG.md
