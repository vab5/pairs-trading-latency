# End-to-end latency in a mock pairs-trading system

This project measures how long it takes to get from a market update to an exchange fill in a small, deterministic trading pipeline: a market-data feed, two strategy clients and a mock exchange, all in C++ over TCP. It also measures what each optimization changes.

The two clients run the same pairs-trading strategy, one in a naive baseline form and one with optimizations switched on by flags. Every run checks that both clients made identical decisions, so the optimizations change cost and never behavior. Everything runs natively on macOS (or Linux); no VM, Docker or Mininet is needed.

This is a systems experiment on generated prices, liquidity and latency. It says nothing about live-market execution or profitability.

## Start here

1. **[FINAL_REPORT.md](FINAL_REPORT.md)** is the full write-up and the authoritative account. It has the headline table near the top, then the design, the profiling, each optimization, the exchange capacity, network delay, the fill race, limitations and conclusions.
2. **[figures/](figures/)** holds the nine charts (a–i) used in the report. The data behind each one is in `figures/data/*.csv`.
3. **[REPORT_CHANGES.md](REPORT_CHANGES.md)** lists what was corrected in the final accuracy check, and why.

## Documents

| Document | Question it answers |
|---|---|
| [FINAL_REPORT.md](FINAL_REPORT.md) | What was built, where the time goes, what each optimization buys, and what was learned |
| [results/final_rerun_summary.md](results/final_rerun_summary.md) | The final-round tables: feed decoupling, the optimization ladder, the colocation delay sweep, the 1 ms burst, Disruptor + async, Nagle, the warm-up fill race, pairs in flight. Each table links its summary CSV |
| [results/profiling/PROFILING_SUMMARY.md](results/profiling/PROFILING_SUMMARY.md) | Where each process spends its CPU time (macOS `sample`), before and after all optimizations |
| [OPTIMIZATIONS.md](OPTIMIZATIONS.md) | What each optimization flag does, and the earlier per-optimization measurements (see the note at its top) |
| [EXCHANGE_LOAD_EXPERIMENT.md](EXCHANGE_LOAD_EXPERIMENT.md) | How many orders/s the mock exchange takes, and what limits it |
| [COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md) | How a 5–100 µs link delay changes latency; validation of the microsecond delay proxy |
| [NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md) | How a 1–5 ms Toxiproxy delay changes event-to-fill at a 256-sample window |
| [LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md) | The same, at a 4,096-sample window, where computation matters |
| [RESULTS.md](RESULTS.md) | First-round results (see the note at its top for what was superseded) |
| [results/repetitions_summary.md](results/repetitions_summary.md), [results/disruptor_delay_summary.md](results/disruptor_delay_summary.md) | Repetition runs and Disruptor-under-delay runs from the middle round |
| [EXPERIMENT_LOG.md](EXPERIMENT_LOG.md) | One row per run folder (about 600): configuration, throughput, latency, equivalence, links to the raw CSVs and logs |
| [PROJECT_PLAN.md](PROJECT_PLAN.md) | The original plan |

## Folder layout

| Folder | Contents |
|---|---|
| `src/` | `market_feed.cpp` (deterministic ALPHA/BETA prices, coupled or decoupled sending), `strategy_client.cpp` (both clients; every optimization is a flag), `mock_exchange.cpp` (price-time FIFO matching with tree, bounded and array books) |
| `include/` | `project.hpp`: shared sockets, line reader, clock and order-book code |
| `tools/` | `delay_proxy.cpp` (microsecond-delay TCP proxy), `exchange_loadgen.cpp` (exchange-only load generator) |
| `tests/` | `book_equivalence_test.cpp` (the three books give identical fills), `book_benchmark.cpp` (ns per match) |
| `scripts/` | Run and sweep drivers, the summarizers, `build_run_ledger.py` (EXPERIMENT_LOG.md), `make_figures.py`, `inflight_table.py`, `warm_table.py`, `loop_throughput.py`, `check_links.py` |
| `results/` | One folder per run (CSVs, logs, `run_config.txt`, `comparison.txt`), sweep summary CSVs, the round-2 logs (`round2_logs/`), profiles (`profiling/`) and the summary Markdown files |
| `figures/` | Report charts (PNG) and their data (`figures/data/`) |
| `archive/` | Not needed for grading. `archive/results/` holds the earliest runs (2026-12-04 and the first `codex_*` checks); they are still indexed in EXPERIMENT_LOG.md. `archive/backup_before_*` holds copies of files taken before each round of changes |
| `build/`, `logs/` | Build output and console logs (generated) |

## Build and test

Requirements:

- a C++17 compiler (Apple clang or GCC) and `make`
- Python 3 (standard library only) for the run scripts and summaries
- optionally, Toxiproxy for millisecond delays: `./scripts/fetch_toxiproxy.sh` downloads a pinned, checksum-verified binary
- matplotlib, only for regenerating figures

```bash
make
```

```bash
make test
```

`make test` checks that the tree, bounded and array books give identical fills on 58,856 random orders. `make bench` prints ns per match for each book, and `make loadgen` builds the exchange load generator.

## Reproducing the experiments

A single run starts the exchange, the feed and both clients, then writes everything to `results/<RUN_ID>/`. That includes `comparison.txt`, which must say `equivalent=true`.

```bash
./scripts/run_local.sh
```

A sweep repeats runs over rates and books, and writes `results/sweep_<id>_summary.csv`:

```bash
EVENTS=20000 WINDOW=4096 RATES="50000 0" BOOKS=tree REPETITIONS=3 ./scripts/run_sweep.sh
```

### Settings (environment variables)

Defaults keep the original behavior. Every setting is recorded in each run's `run_config.txt`.

| Variable | Values (default first) | Meaning |
|---|---|---|
| `EVENTS`, `RATE_HZ`, `WINDOW` | 1024; 0 (burst); 16 | Events per run; feed rate (0 = unpaced burst); rolling-window length |
| `OPT_ROLLING` | optimized \| baseline \| array \| unrolled | Opt 1: O(1) rolling z-score in the optimized client. `array`/`unrolled` are O(window) variants from the literature (§6.8) |
| `OPT_ORDERS` | optimized \| baseline | Opt 2: allocation-free order path |
| `BOOK` (`LEVELS`, `DEPTH`) | tree \| bounded \| array | Opt 3: exchange order-book implementation |
| `TCP_NODELAY` | 0 \| 1 | Opt 4: disable Nagle on every socket |
| `OPT_PIPELINE`, `OPT_WAIT` | single \| disruptor; yield \| spin | Opt 5: network thread and a lock-free ring into the strategy thread, and how the consumer waits |
| `OPT_METRICS` | stream \| buffered | Opt 6a: keep per-event metrics in memory, write the CSV after the run (byte-identical) |
| `OPT_PARSE` | baseline \| optimized | Opt 6b: allocation-free market-message parsing |
| `OPT_ASYNC` | 0 \| 1 | Opt 7: keep processing events while an order pair is in flight |
| `OPT_INFLIGHT` | 1 \| 1..1024 | Opt 7b: maximum pairs in flight (with `OPT_ASYNC=1`) |
| `OPT_WARM` | off \| on | Cache warming of the order path on non-trading events (§6.8) |
| `OPT_IDLE` | block \| spin | Busy-poll the feed socket instead of blocking while idle (§6.8) |
| `FEED_MODE` | coupled \| decoupled | Feed sends to both clients in one loop, or one sender thread per client |
| `NETWORK_MODE` | direct \| toxiproxy \| delayproxy | Insert a proxy on each client's feed and exchange link |
| `DELAY_MS`, `JITTER_MS` | 0 | One-way delay and jitter in ms (Toxiproxy) |
| `DELAY_US`, `JITTER_US` | 0 | One-way delay and jitter in µs (delay proxy) |
| `FILL_RACE` | 0 \| 1 | Fill race: one unit of liquidity per trial, both clients forced to send the same pair |
| `FILL_RACE_AFTER_WARMUP` | 0 \| 1 | Start race trials only once the rolling window is full |
| `SKIP_LEDGER` | 0 \| 1 | Skip the EXPERIMENT_LOG.md rebuild after a run (for long batches) |

### Key experiments

Run one at a time; runs share ports and cores.

**Optimization ladder (FINAL_REPORT §6).** Burst, decoupled feed, 8 runs per step. Turn the options on cumulatively; this is the last step:

```bash
EVENTS=20000 WINDOW=4096 RATES=0 BOOKS=tree REPETITIONS=8 FEED_MODE=decoupled TCP_NODELAY=1 OPT_METRICS=buffered OPT_PARSE=optimized OPT_ASYNC=1 ./scripts/run_sweep.sh
```

**Colocation delay at 50 kHz (§6.7, §8.2).** Repeat with `DELAY_US` set to 0, 10, 25, 50 and 100:

```bash
EVENTS=20000 WINDOW=4096 RATES="50000 0" BOOKS=tree REPETITIONS=3 FEED_MODE=decoupled TCP_NODELAY=1 NETWORK_MODE=delayproxy DELAY_US=50 OPT_METRICS=buffered OPT_PARSE=optimized OPT_ASYNC=1 ./scripts/run_sweep.sh
```

**Pairs in flight (§6.7b).** The same as above with `OPT_INFLIGHT` set to 1, 2, 4, 8 and 16. Then build the table and data CSV:

```bash
python3 scripts/inflight_table.py
```

**Techniques from the literature (§6.8).** Loop unrolling: run the ladder's opt-1 rung with `OPT_ROLLING` set to `baseline`, `array`, `unrolled` and `optimized`. Cache warming and busy-polling at 50 kHz: set `OPT_WARM` to `off`/`on` and `OPT_IDLE` to `block`/`spin`:

```bash
EVENTS=20000 WINDOW=4096 RATES=50000 BOOKS=tree REPETITIONS=5 FEED_MODE=decoupled TCP_NODELAY=1 OPT_METRICS=buffered OPT_PARSE=optimized OPT_ASYNC=1 OPT_WARM=on OPT_IDLE=spin ./scripts/run_sweep.sh
```

The tables come from `python3 scripts/warm_table.py`.

**Warm-up fill race (§9):**

```bash
EVENTS=10000 WINDOW=4096 BOOK=array FILL_RACE=1 FILL_RACE_AFTER_WARMUP=1 TCP_NODELAY=1 FEED_MODE=decoupled NETWORK_MODE=delayproxy DELAY_US=0 ./scripts/run_local.sh
```

**Millisecond delay with Toxiproxy (§8.1):**

```bash
./scripts/fetch_toxiproxy.sh
```

```bash
EVENTS=20000 WINDOW=4096 RATES="50000 0" BOOKS=tree REPETITIONS=3 NETWORK_MODE=toxiproxy DELAY_MS=1 ./scripts/run_sweep.sh
```

**Exchange capacity (§7).** Settings include `CONNECTIONS`, `WINDOW` (orders in flight), `BOOK`, `LEVELS`, `RATE` and `TCP_NODELAY`:

```bash
CONNECTIONS=2 WINDOW=32 BOOK=array ./scripts/run_exchange_load.sh
```

**Profiling (§5).** Start a 1,000,000-event burst run, then attach macOS `sample` to each process for 5 s:

```bash
sample <pid> 5 -file out.txt
```

The method is in `results/profiling/PROFILING_SUMMARY.md`.

**After experiments:**

```bash
python3 scripts/build_run_ledger.py
```

This rebuilds EXPERIMENT_LOG.md and also indexes `archive/results/`.

```bash
python3 scripts/make_figures.py
```

This regenerates `figures/`; it needs matplotlib.

```bash
python3 scripts/check_links.py
```

This checks every relative link in the Markdown files.

## Measurements in brief

- **Clock.** All timestamps come from one monotonic clock (about 42 ns resolution on the test Mac).
- **Per-event CSV.** Each client writes one row per event: feed emit, receive, decision, order build, send, exchange receive, match and fill.
- **SUMMARY line.** Each log ends with a `SUMMARY` line giving p50, p95 and p99 for each stage.
- **Equivalence.** `comparison.txt` compares the two clients event by event: signals, z-scores (tolerance 1e-6) and fills.
- **Repetitions.** Results are medians of 3–8 runs with min–max ranges.
- **Paced vs burst.** Latency is compared at a paced 50 kHz feed. In burst mode latency mostly measures backlog, so burst runs are used for throughput.
