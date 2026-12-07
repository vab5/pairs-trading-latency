# End-to-End Latency in a Mock Trading System

This project measures how strategy implementation, order-book representation, offered load, and network delay affect a synthetic pairs-trading path from market update to exchange fill. It runs natively on macOS or Linux. A Linux VM and Docker are not required.

## System and comparison

- A market-feed process publishes deterministic synthetic prices for ALPHA and BETA over TCP.
- Two independent strategy clients consume the same events. The baseline recalculates rolling statistics from a history window. The optimized client updates sums incrementally and stores the window in a fixed-size ring.
- Each client computes a rolling z-score for the ALPHA-minus-BETA spread. A high or low threshold emits opposite-side ALPHA/BETA entry orders; a mean-reversion threshold re-arms the next entry. The prototype does not maintain positions or submit closing trades.
- Both strategies can submit the same two-leg paired orders to a mock exchange.
- The exchange uses FIFO queues and price-time matching. Select either a tree of price levels or a bounded array of price slots.
- Toxiproxy can add delay and jitter to each client's feed and exchange TCP link.

This is a systems experiment using generated prices, liquidity, fills, and latency. It does not establish live-market execution quality or trading profitability.

## Build and run locally

Requirements: Apple Clang or GCC with C++17 support, make, and a POSIX-compatible operating system.

    make
    ./scripts/run_local.sh

The runner writes CSV metrics, process logs, run configuration, and sampled resource usage in a per-run folder under results/. Defaults are 1,024 deterministic events, a tree book, and direct local TCP. Set EVENTS, RATE_HZ, DEPTH, WINDOW, ENTRY_Z, QTY, BOOK, or LEVELS to change the run.

Run one component with --help to see its command-line options. The normal local ports are 7410 for the market feed and 7420 for exchange orders.

## Repeatable load and book sweep

    EVENTS=10000 REPETITIONS=5 RATES="1000 10000 0" \
      BOOKS="tree bounded" ./scripts/run_sweep.sh

The sweep compares both book implementations by default. It creates one run directory per book, offered rate, and repetition, then writes a combined CSV summary under results/. Use BOOKS="tree" to run only one engine. Summary rows include p50, p95, and p99 latency by stage, plus sampled CPU and resident memory when the run lasts long enough to collect samples.

## Network emulation

Mininet and a Linux VM are not required. The project uses Toxiproxy to emulate link delay on macOS. Fetch its pinned server binary and verify the release checksum:

    ./scripts/fetch_toxiproxy.sh

The runner starts Toxiproxy bound to loopback when needed, then routes both clients through four local proxies: one feed link and one exchange link per strategy. Delay applies in each direction.

    NETWORK_MODE=toxiproxy DELAY_MS=0 ./scripts/run_local.sh
    NETWORK_MODE=toxiproxy DELAY_MS=5 JITTER_MS=2 ./scripts/run_local.sh

JITTER_MS must be no greater than DELAY_MS. The current runner emulates TCP-link delay and jitter; it does not model a full multi-hop topology or bandwidth limits. Run configuration and proxy settings are saved alongside the results.

## Controlled fill-race

    EVENTS=500 FILL_RACE=1 NETWORK_MODE=toxiproxy \
      DELAY_MS=2 JITTER_MS=1 ./scripts/run_local.sh

Each trial resets both books to one unit at one price level, sends both clients the same event, forces the same paired signal, and waits for both clients to acknowledge completion before the next reset. The summary records full-pair wins, one-leg outcomes, split trials, and no-fill trials. This measures synthetic execution contention.

To make rolling-window computation part of each race, set FILL_RACE_AFTER_WARMUP=1. The clients wait until their configured window is full before submitting forced signals; warm-up events are excluded from the race summary:

    EVENTS=10000 FILL_RACE=1 FILL_RACE_AFTER_WARMUP=1 \
      WINDOW=4096 NETWORK_MODE=direct ./scripts/run_local.sh

Every individual run is indexed in EXPERIMENT_LOG.md, which the runner refreshes after a run or sweep. The ledger links each row to its per-event CSVs and logs.

## Measurements

Each client writes one CSV row per event. Fields include feed-to-strategy queue delay, strategy decision time, order construction, paired order send time, per-order exchange matching duration, exchange response time, pair exchange span, event-to-completion latency, and event-to-fill latency. Process logs summarize p50, p95, and p99. resources.csv samples process CPU percentage and resident memory in KB using the system ps command.

Normal runs also write comparison.txt, which checks that the two strategies see the same event sequence and emit the same signals, allowing a 1e-6 z-score tolerance for floating-point differences. It reports fill-quantity differences separately because both clients share one exchange book and compete for liquidity.

The strategy comparison checks whether baseline and optimized versions emit the same signals and fills on a deterministic trace. Load sweeps change offered event rate and book representation. Network runs show the effect of controlled one-way delay and jitter. Fill-race runs show which client consumes scarce liquidity and whether the two legs split across clients.
