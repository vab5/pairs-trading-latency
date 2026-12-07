# Final project goals and implementation plan

## Project goal

Build a reproducible mock pairs-trading system and use it to measure how strategy implementation, order-book representation, offered load, and network delay affect the path from a market update to an exchange fill.

The project is about systems performance and execution contention. It uses synthetic prices and a mock exchange; it does not claim to make money or predict real markets.

## System

1. A deterministic market-feed process publishes two synthetic instrument prices over TCP.
2. Two independent strategy clients consume the same feed and calculate a rolling z-score of the ALPHA-minus-BETA spread. The baseline recalculates statistics from a history window. The optimized client updates sums incrementally and stores the window in a fixed-size ring.
3. Entry thresholds emit opposite-side ALPHA/BETA orders; a mean-reversion threshold re-arms the next entry. This project measures entry and execution latency and does not maintain positions, submit closing trades, or calculate P&L.
4. Each strategy can send a two-leg ALPHA/BETA order pair to a mock exchange.
5. The exchange performs price-time matching with FIFO liquidity. It supports a tree-of-price-levels implementation and a bounded-array implementation.
6. A runner records event metrics, logs, run configuration, and sampled process CPU and resident memory.
7. Toxiproxy can add repeatable one-way delay and jitter to each client's feed and exchange TCP links on macOS. No Linux VM or Docker setup is required.

## Questions the experiments answer

- Do the baseline and optimized rolling-window strategies produce equivalent signals on identical input?
- How do strategy decision cost and end-to-end p50, p95, and p99 latency change as the offered event rate rises?
- How do the tree and bounded-array exchange books compare under the same workload?
- How much does controlled link delay affect queue, response, and event-to-fill latency?
- When two clients compete for one unit of liquidity, which gets a full pair, which gets only one leg, and how often does liquidity split between them?

## Implementation status

- [x] Deterministic synthetic market feed and two TCP strategy clients.
- [x] Baseline rolling-window calculation and incremental ring-buffer calculation.
- [x] Mock exchange with FIFO price-time matching, selectable tree or bounded-array book, and reset control.
- [x] Per-event stage timestamps and p50/p95/p99 summaries.
- [x] Automatic baseline/optimized signal and z-score comparison artifact.
- [x] Native macOS runner with CPU/RSS sampling.
- [x] Toxiproxy integration for per-client feed and exchange links.
- [x] Repeatable rate and book sweep with combined CSV output.
- [x] Fill-race barrier that resets shallow liquidity for every trial and waits for both strategies.
- [x] Run the repeated direct sweep for both books at three offered rates with five repetitions.
- [x] Add a selected 1,000 events/s Toxiproxy run and compare it with the direct measurements.
- [x] Sweep fixed 1, 2, and 5 ms Toxiproxy delays with three repetitions per condition.
- [x] Run the 500-trial Toxiproxy fill-race and record full-pair and split-leg outcomes.
- [x] Stress-test a 4,096-sample window at 50,000 events/s and at burst load.
- [x] Repeat the 4,096-sample high-load stress test with fixed 1, 2, and 5 ms Toxiproxy delay and record the comparison.
- [x] Compare post-warmup direct fill-races for 16-sample and 4,096-sample windows.
- [x] Maintain a Markdown experiment ledger with an artifact link for every run.
- [x] Write an initial results section using the saved CSVs, with interpretation and limitations.

## Experiment sequence

1. Run a deterministic trace and compare the two clients' signals, fills, and rolling-window values.
2. Sweep offered rates for both exchange-book implementations. Use multiple repetitions and compare p50/p95/p99 latency, throughput, CPU, and RSS.
3. Repeat a selected 1,000 events/s load with Toxiproxy delay and jitter to measure the network-path effect.
4. Run 500 fill-race trials with shallow liquidity. Report full-pair wins, one-leg fills, split trials, and no-fill trials.
5. Stress large rolling windows at high offered rates, repeat with network delay, and test whether decision-time savings affect scarce-liquidity race outcomes.
6. Select representative runs, explain the observed trade-offs, and state that these synthetic measurements do not establish real-market profitability or performance.

## Running the project

Build and run a normal local experiment:

    make
    ./scripts/run_local.sh

Run the book/load sweep:

    EVENTS=10000 REPETITIONS=5 RATES="1000 10000 0" BOOKS="tree bounded" \
      ./scripts/run_sweep.sh

Run a network-emulated scarce-liquidity trial:

    EVENTS=500 FILL_RACE=1 NETWORK_MODE=toxiproxy DELAY_MS=2 JITTER_MS=1 \
      ./scripts/run_local.sh

Each run is saved in a uniquely named folder under results/. run_config.txt records the settings; client CSVs contain per-event measurements; process logs contain percentile summaries; resources.csv contains sampled process usage; and fill-race runs also write fill_race_summary.csv. Sweeps write a combined CSV into results/.
