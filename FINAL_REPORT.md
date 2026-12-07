# Latency and throughput of a mock pairs-trading pipeline: a performance-engineering study

Final report, 2026-12-06. Everything ran on one Apple M2 Pro laptop (10 cores: 6 performance and 4 efficiency), macOS 15.6, over loopback TCP.

## Quick start: how to read this report

This section is a short orientation: the setup, what the project set out to answer, what every number in the tables means, and where each experiment is described. The rest of the report assumes it.

### Q1. The setup

Everything runs on one laptop. The processes talk over loopback TCP with short text messages:

```
market_feed ──MARKET──▶ baseline client  ──ORDER pair──▶ mock_exchange
            ──MARKET──▶ optimized client ──ORDER pair──▶      │
                              ▲                               │
                              └──────── FILL / DONE ──────────┘
     (optional: a delay proxy on each client's feed link and exchange link)
```

| Process | What it does | Source |
|---|---|---|
| `market_feed` | Publishes a deterministic stream of ALPHA and BETA prices (`MARKET\|seq\|emit_ns\|alpha\|beta`), either as fast as it can (**burst**) or at a fixed rate (**paced**: 1k, 10k or 50k events/s). | `src/market_feed.cpp` |
| `strategy_client` (run twice) | The same pairs-trading strategy, run as two clients in the same run. The **baseline** client is always the naive version. The **optimized** client has optimizations switched on by flags. On a signal, a client sends a two-leg order pair and, by default, waits for its fills. | `src/strategy_client.cpp` |
| `mock_exchange` | Matches orders against a static book with price-time priority, one thread per connection and one global lock. Replies with a FILL line per filled level and a DONE line per order. | `src/mock_exchange.cpp` |
| Proxies (optional) | Add delay on all four client links, in both directions: Toxiproxy for whole milliseconds, my own `delay_proxy` for microseconds. | `tools/delay_proxy.cpp` |

**The strategy** is the same in both clients:
- spread = ALPHA − BETA
- rolling mean and standard deviation over the last *window* spreads (16, 256 or 4,096), and z = (spread − mean) / sd
- enter when |z| ≥ 2.5 (buy one instrument, sell the other) and re-arm when |z| ≤ 1.0
- at window 4,096 that is about 498 signals per 20,000 events

There are no positions, exits or P&L: the study is about speed, not profit.

**One run** (`scripts/run_local.sh`) starts the exchange, both clients and the feed, and writes a folder under `results/`: `run_config.txt` (every setting), each client's per-event CSV and log, CPU/RSS samples and `comparison.txt` (the equivalence check). `scripts/run_sweep.sh` repeats a run over rates, books and repetitions, and `scripts/summarize_runs.py` turns the folders into a summary CSV. Both clients see exactly the same events in every run, so each run is a paired comparison.

### Q2. Goals

The project asks five questions (§1):

1. **Correctness.** Do the baseline and optimized clients make exactly the same decisions? This is a gate on every run.
2. **Bottlenecks and optimizations.** Where does a client spend its time, and which changes move throughput and latency? (§5, §6)
3. **Exchange capacity.** How much load can the exchange take, and what limits it? (§7)
4. **Network delay.** How does delay change the picture, at millisecond scale and at colocation scale (5–100 µs)? (§8)
5. **Racing for liquidity.** When two clients chase the same single unit, who wins, and which optimization decides it? (§9)

The working rules:
- every optimization sits behind a flag whose default is the old behaviour
- an optimization must not change a single signal or z-score
- an effect is only claimed when it is larger than the run-to-run spread

### Q3. What is measured

**Timestamps.** All processes read the same monotonic clock (`steady_clock`, about 42 ns resolution on this Mac), so differences between processes on this one machine are meaningful. For every event, the client's CSV records:

| Timestamp (CSV column) | Taken when | Taken by |
|---|---|---|
| `feed_emit_ns` | the feed is about to write the event to the socket | feed (carried in the message) |
| `strategy_receive_ns` | the client has read and parsed the event | client (its network thread, in Disruptor mode) |
| `strategy_start_ns` | the strategy starts on the event | client |
| decision done | the z-score and signal are decided | client |
| `order_create_ns` | the order pair is built | client |
| `order_send_complete_ns` | the last `send()` for the pair has returned | client |
| `exchange_receive_ns` | the exchange has parsed the order, before taking its book lock | exchange (returned in the reply) |
| `match_complete_ns` | matching is finished | exchange (returned in the reply) |
| `fill_return_ns` | the FILL line is back at the client | client |

**Derived metrics** (the column names used in the tables):

| Metric | Definition | What it tells you |
|---|---|---|
| **Throughput** (events/s) | events ÷ (last event finished − first event received), per client | How fast the client works through the stream. The main metric in burst runs. Final-round values are recomputed from the per-event CSVs (§10). |
| **Queue delay** | strategy receive − feed emit | Time on the wire plus waiting in socket buffers. It grows without bound when a client falls behind. |
| **Decision time** | decision done − strategy start | Cost of the strategy maths, mainly the rolling window. |
| **Order path** | last `send()` returned − start of order build | Build, serialize and send both legs. About 4 µs of the 5 µs is the `send()` system call. |
| **Handoff** | strategy start − strategy receive | Disruptor only: time an event waits in the ring between the two threads. About 0 in single-thread mode. |
| **Exchange match** | match complete − exchange receive | Time inside the exchange, including waiting for the book lock. |
| **Exchange response** | fill return − match complete | The reply leg, exchange back to client. |
| **Event-to-completion** ("completion") | the client has finished the event − feed emit. For a signal event in synchronous mode this includes waiting for its fills. | The headline per-event latency. |
| **Event-to-fill** ("fill") | fill return − feed emit, for each filled leg | Tick to trade: market update to fill confirmation. |
| **Orders skipped** | signals that were computed but not traded because the in-flight limit was reached (async only) | Trade coverage given up for speed. |
| **Equivalent** | signals and z-scores identical between the two clients, event by event (tolerance 1e-6; the largest difference seen was 0) | The correctness gate. Every run reported here is `true`. |

**Fill-race metrics** (§9). Each trial ends with the baseline getting both legs, the optimized client getting both legs, a **split** (one leg each, an unhedged position) or no fill. The **optimized share** = optimized full pairs ÷ (baseline + optimized full pairs).

**Exchange load-test metrics** (§7): orders/s, **RTT** (from writing an order until its DONE line is read), match time and exchange CPU.

**Profiling** (§5): the share of macOS `sample` stack samples that fall in each part of the code.

### Q4. Workload settings and terms used in the tables

- **Window** (16, 256 or 4,096) sets how much work the baseline does per event, because its loop is O(window). At 4,096 the rolling statistics cost about 7 µs per event and dominate. At 16 they are negligible.
- **Rate.**
  - **Burst** measures throughput. Its latency is mostly backlog: how far the feed outruns the client.
  - **Paced 50 kHz** is the fair latency comparison, because both clients can keep up with it.
- **Events per run:** 10,000 or 20,000, and 1,000,000 for profiling.
- **Book:** `tree` (`std::map`), `bounded` (an older bounded array) or `array` (opt 3).
- **Feed mode:**
  - **coupled:** one loop sends each event to both clients in turn, so the slower client paces the feed. This was used in round 1.
  - **decoupled:** one sender thread per client. This was used in the final round (§6.9 explains why).
- **Network:**
  - direct loopback
  - Toxiproxy at 1, 2 or 5 ms, optionally with jitter
  - the delay proxy at 0–100 µs or 1 ms

  Delays are one way, per link, in both directions. **For proxied runs the 0 µs proxy run is the control**, because the proxy hop alone costs about 50–70 µs.
- **TCP_NODELAY** 0/1: Nagle's algorithm on or off.
- **Fill race:** `FILL_RACE=1` forces the signal from the first event, so it tests the order path. `FILL_RACE_AFTER_WARMUP=1` starts trials only once the window is full, so the rolling statistics are on the critical path.
- **PREV / ALL** (final round): PREV = opts 1 + 2 + TCP_NODELAY. ALL = PREV + opts 6 + 7.

The optimizations, each behind its own flag (details in §6 and [OPTIMIZATIONS.md](OPTIMIZATIONS.md)):

| # | Flag | Change |
|---|---|---|
| 1 | `OPT_ROLLING=optimized` | O(1) running sums instead of an O(window) loop (`array` and `unrolled` are the round-3 O(window) variants) |
| 2 | `OPT_ORDERS=optimized` | Allocation-free order path: one reused buffer and one `send()` for both legs |
| 3 | `BOOK=array` | Cache-line array order book |
| 4 | `TCP_NODELAY=1` | Nagle's algorithm off |
| 5 | `OPT_PIPELINE=disruptor`, `OPT_WAIT=yield\|spin` | Network thread and strategy thread connected by a lock-free ring |
| 6 | `OPT_METRICS=buffered`, `OPT_PARSE=optimized` | No per-event formatting or allocation in instrumentation and parsing |
| 7 | `OPT_ASYNC=1`, `OPT_INFLIGHT=N` | Do not block on fills; up to N pairs in flight |
| round 3 | `OPT_WARM=on`, `OPT_IDLE=spin` | Cache warming; busy-polling the feed socket |
| harness | `FEED_MODE=coupled\|decoupled` | How the feed sends to the two clients |

### Q5. How to read the numbers

- **Cells are medians across runs**, with min–max in brackets where shown. p50 and p99 are medians of the per-run percentiles, not percentiles of pooled events.
- **"Baseline" and "optimized" are two clients in the same run.** The baseline client never changes, so its spread between conditions shows the noise floor.
- **The work was done in three rounds between 4 and 6 December 2026:**
  - **Round 1:** first results, mostly with the coupled feed.
  - **Round 2, the final round:** decoupled feed, opts 6 and 7, then pairs in flight and the all-on profile.
  - **Round 3:** techniques from the literature.

  Where an earlier number and a later number disagree, the later one is authoritative, and the text says why. The four corrected readings are listed in the abstract.
- The full list of run folders, with configuration, equivalence status and links, is in [EXPERIMENT_LOG.md](EXPERIMENT_LOG.md) (665 folders).

### Q6. Experiment catalogue

| # | Experiment | Round | Runs | Main result | Section |
|---|---|---|---:|---|---|
| E1 | Correctness tests: book equivalence (`make test`), metrics byte-identity, parser bit-identity | all | n/a | 58,856 random orders with 0 mismatches; buffered CSV byte-identical to streamed | §3, §6.3, §6.6 |
| E2 | Load and book sweep, window 256: 1 kHz, 10 kHz and burst; tree vs bounded book | 1 | 30 | Opt 1 adds 6% in burst at window 256 and nothing at paced rates; the two books tie | §6.1 |
| E3 | Large-window stress, direct: window 4,096, 50 kHz and burst | 1 | 6 | Burst +80% (78k → 141k events/s); decision 6.9 → 0.04 µs | §6.1 |
| E4 | Toxiproxy first check (2 ms + 1 ms jitter) and a 500-trial race through it | 1 | 2 | Fill p50 0.26 → 5.6 ms; race share 51% (the clients were equally fast at window 16 with opt 1 only) | §8.1, §9 |
| E5 | Toxiproxy delay sweep, window 256, 1 kHz: 1, 2 and 5 ms | 1 | 9 (+5 direct) | Each 1 ms per hop adds about 3 ms to event-to-fill; the clients tie | §8.1 |
| E6 | Toxiproxy delay sweep, window 4,096, 50 kHz and burst: 1, 2 and 5 ms | 1 | 18 (+6 direct, E3) | The optimized advantage shrinks from +80% to +0.2%; both clients collapse to about 14k, 8k and 3k events/s | §8.1 |
| E7 | Direct warm-up race, window 16 vs 4,096 (opt 1 only) | 1 | 6 | 49.6% vs 93.9% | §9 |
| E8 | First per-optimization runs on the Mac (opts 1, 2 and 4, alone and combined) and the book micro-benchmark | 1 | 24 | Opt 1 alone +82%, opt 2 alone +5%; the apparent TCP_NODELAY trade-off | §6.3, §6.9 |
| E9 | Disruptor: first look in a Linux container, then the Mac (burst, 50 kHz, 500-trial race) | 1 | 27 | No throughput gain; race share 70% → 41% (yield) or 62% (spin) | §6.5 |
| E10 | Repetitions: ladder (A1) and Disruptor race (A2), 8 runs each | 1 | 64 | Confirms E8 and E9 with tighter ranges: 79.5 / 40.7 / 62.4% | §6.5, §6.9, §9 |
| E11 | Disruptor under Toxiproxy: direct and 0, 1, 2 ms at 1 kHz and 10 kHz | 1 | 72 | Differences of at most 40 µs; the 2 ms, 10 kHz slowdown is the same for every pipeline | §6.5 |
| E12 | Profiling: 1,000,000-event burst, baseline vs opts 1 + 2 | 1 | 3 | Baseline 39–47% in the rolling loop; optimized 29% metrics output, 61% blocked in `recv()` | §5 |
| E13 | Exchange-only load test: connections, pipelining, offered load, sweeps, Nagle | 1 | 162 | 26–28k orders/s per connection; peak about 107k at 2 connections | §7 |
| E14 | Delay proxy: validation, µs sweep at 50 kHz and burst, warm-up race (coupled feed) | 1 | 81 | The optimized client keeps up at every delay; the baseline falls behind from 25 µs; race 87–89% | §4, §8.2, §9 |
| E15 | Final round: feed decoupling, ladder, colocation PREV vs ALL, 1 ms burst, Disruptor + async, Nagle at 50 kHz, warm-up race | 2 | 174 | The headline numbers | §6, §8, §9 |
| E16 | Pairs in flight, N = 1 to 16 | 2 | 60 | Burst coverage 1.6% → 21%; no change at 50 kHz | §6.7b |
| E17 | All-on profile | 2 | 2 | 87% of the event loop waiting for data; the metrics dump is the largest CPU cost left | §5 |
| E18 | Round 3: loop unrolling, cache warming, busy-polling | 3 | 52 | Unrolling 3.9× faster, still 42× slower than O(1); warming no effect; spinning −7 µs and +4 points in the race | §6.8 |

There were also 9 bring-up runs on the first day, now in `archive/results/`. Every run in the table above wrote equivalent=true.

## Abstract

I built a small, deterministic trading pipeline: a market-data feed, two strategy clients and a mock exchange with price-time matching. I used it to measure where time goes between a market update and an exchange fill. The two clients run the same pairs-trading strategy, one in a deliberately naive baseline form and one with optimizations switched on one at a time. Every run checks that both clients produced identical signals and z-scores, so the optimizations change cost and never behavior. 100% of the runs reported here passed that check. That includes the 236 runs of the final round: 174 for the main tables, 60 for the pairs-in-flight study and 2 all-on profiles.

On a burst feed the optimized client's throughput rose from 73k to 190k events/s (2.6×). Almost all of that came from two changes:

- an O(1) rolling z-score (+56%)
- removing per-event text formatting and allocation from the instrumentation and parsing (+42%)

Disabling Nagle's algorithm cut about 10–20% off small-message round trips. Sending orders asynchronously cut median latency at a 50 kHz feed by 31–66%, depending on the added network delay. A Disruptor-style thread hand-off did not help on its own. It only paid off, in tail latency, once asynchronous orders gave the strategy thread something to overlap.

Asynchronous orders have a price in burst: with one pair in flight most signals are skipped. Allowing up to 16 pairs in flight raised burst coverage only from 1.6% to 21%, because on a single laptop the busy-polling client starves the threads that carry its own orders.

Two techniques from the low-latency literature (Bilokon & Gunduz 2023) were also tested (§6.8):
- Loop unrolling makes the O(window) loop 3.9× faster, but remains 42× slower than O(1) running sums.
- Cache warming had no measurable effect, because the order path is dominated by the `send()` system call.

Busy-polling the socket instead of blocking did help: 50 kHz completion p50 fell from 28 to 21 µs, and the fill-race share rose from 84% to 88%.

A final profile with everything on shows two things. The optimized client now waits for data 87% of the time in its event loop. And the largest CPU cost left is writing the metrics file after the run.

Four earlier readings were corrected along the way, and the report explains each:

- **Low burst latency with TCP_NODELAY.** The 0.13 ms burst p50 came from a coupled feed: the slow client paced the feed. Burst latency is backlog, so latency comparisons use a paced 50 kHz feed (§6.4).
- **Burst-throughput "collapse" under Toxiproxy.** This was not an emulator artifact. The strategy blocks for a full round trip on every signal (§8.1).
- **High async burst throughput.** It is not comparable with the synchronous client, because most pairs are skipped (§6.7).
- **Buffered metrics timing.** The first build counted the deferred CSV write in the run time. Final-round throughput was recomputed from the per-event CSVs (§10).

### Headline numbers: baseline vs everything on

| Measure | Baseline | All optimizations on | Runs | Where |
|---|---:|---:|---:|---|
| Burst throughput, 20,000 events, events/s (optimized client with no opts vs all on) | 73,118 (71,830–74,830) | 183,642 (161,429–198,309); 190,359 (179,672–201,449) without async | 8 + 8 | §6 |
| Burst throughput, 1,000,000 events, events/s (baseline vs optimized client in the same run) | 63,901 | 234,756 | 1 | §5 |
| Event-to-completion p50, 50 kHz feed, 0 µs proxy (both clients in the same runs) | 357 µs (274–436) | 87 µs (84–88) | 3 | §6.7, §8.2 |
| Event-to-fill p50, same runs | 436 µs (362–564) | 260 µs (250–262) | 3 | §8.2 |
| Warm-up fill race, share of full-pair wins at 0 µs / 50 µs delay | 16.6% / 9.8% | 83.4% (83.1–84.0) / 90.2% (89.9–91.1) | 3 × 5,904 trials each | §9 |
| Signals and z-scores identical to baseline (equivalent=true) | | 236 of 236 final-round runs, plus 52 of 52 round-3 runs | 288 | §3, §6.8 |

Medians, with min–max across runs in brackets. Events/s for the final round are recomputed from the per-event CSVs (§10). Burst throughput with async on is not a like-for-like comparison, because the async client skips pairs whose signals fire while a pair is in flight (§6.7). The no-async figure is the clean comparison.

## 1. Motivation and questions

Trading systems care about tick-to-trade latency and about not falling behind the market data. The course asks for a system, a bottleneck analysis, measured optimizations and an honest evaluation. The questions:

1. Do the baseline and optimized strategies make exactly the same decisions on the same input? (A correctness gate for every experiment.)
2. Where does a client spend its time, and which optimizations move throughput and latency?
3. How much can the mock exchange take, and which part of it is the bottleneck?
4. How does network delay change the picture, both at millisecond scale and at colocation scale (5–100 µs)?
5. When two clients race for the same scarce liquidity, how often does the faster one win, and how much does each optimization matter for that?

## 2. System design

```mermaid
flowchart LR
  F["market_feed<br/>deterministic ALPHA/BETA prices<br/>MARKET|seq|emit_ns|a|b"] -->|TCP| B["strategy_client<br/>baseline"]
  F -->|TCP| O["strategy_client<br/>optimized (flags)"]
  B -->|"ORDER pair"| X["mock_exchange<br/>price-time FIFO<br/>tree / bounded / array book"]
  O -->|"ORDER pair"| X
  X -->|"FILL / DONE"| B
  X -->|"FILL / DONE"| O
  F -. "RESET (fill race only)" .-> X
  P["optional per-link proxy<br/>Toxiproxy (ms) or delay_proxy (µs)"] -. "inserted on each client's feed and exchange link" .- O
```

- **Feed** (`src/market_feed.cpp`): generates prices from a closed-form function of the sequence number and seed:
  - BETA = 5000 + a common drift
  - ALPHA = 10000 + the same drift + small noise
  - ±8 shocks at fixed phases of a 64-event cycle

  The spread therefore mean-reverts and crosses the entry threshold regularly (about 498 signals per 20,000 events at window 4,096). The feed can be unpaced (burst) or paced at a fixed rate. It runs in `coupled` mode (one loop sends to each client in turn) or `decoupled` mode (one sender thread and queue per client).
- **Strategy** (`src/strategy_client.cpp`):
  - spread = ALPHA − BETA, with a rolling mean and standard deviation over a window of 16, 256 or 4,096 samples, and a z-score
  - enters when |z| ≥ 2.5 by sending a two-leg order pair (buy one instrument, sell the other) at a marketable limit price
  - re-arms when |z| ≤ 1.0

  There are no positions, exits or P&L. The study is about latency, not profitability.
- **Exchange** (`src/mock_exchange.cpp`):
  - one thread per connection, with one global lock around matching
  - three interchangeable book implementations
  - replies with a FILL line per filled level and a DONE line per order
  - a controller connection can reset the book, which the fill race uses
- **Instrumentation.** Each client writes one CSV row per event with timestamps from the same monotonic clock (`steady_clock`, about 42 ns resolution on this Mac): feed emit, strategy receive, decision done, order created, order sent, exchange receive, match complete, fill received. Each run folder holds `run_config.txt`, both clients' CSVs and logs, a CPU/RSS sample file and `comparison.txt` (the equivalence check).

## 3. Methodology

- **Deterministic input.** Both clients see the same price sequence. `scripts/compare_clients.py` compares them event by event: sequence numbers, signals, z-scores (tolerance 1e-6; the observed maximum difference was 0) and filled quantity. A run is valid only with `equivalent=true`. Fill quantities can legitimately differ in race runs, where the clients compete for the same unit.
- **Metrics.**
  - Throughput (events/s): from the first event received to the last event completed.
  - Queue delay: from feed emit to strategy receive.
  - Event-to-completion: from feed emit until the strategy has finished the event. For a signal event, that includes its fills.
  - Event-to-fill: from feed emit to the fill arriving back at the client, per filled leg.
  - Decision time and order-path time: separate stages within the client.
- **Repetitions.** 3 runs per condition (8 for the optimization ladder and the pipeline race). Tables report the median across runs, with min–max. p50/p99 values are medians of per-run percentiles, not percentiles of pooled events.
- **Burst vs paced.** In burst mode the feed sends as fast as it can, so the client's queue grows for the whole run. Burst therefore measures *throughput*, and burst latency mostly reflects how far the feed outruns the client. Latency comparisons use a paced 50 kHz feed, which both clients can sustain.
- **Toggles.** Every optimization is a flag with the old behavior as the default, recorded in `run_config.txt`, so every earlier result can be reproduced (see [OPTIMIZATIONS.md](OPTIMIZATIONS.md)). The full run history, with links to every folder, is in [EXPERIMENT_LOG.md](EXPERIMENT_LOG.md).

## 4. Environment, and the change of plan

The original plan was to emulate the network with Mininet inside a Linux VM. On an Apple Silicon Mac that means nested virtualization, and the timing noise from a VM would have been as large as the effects being measured. So I moved to running all processes natively on macOS over loopback, and inserted delay with proxies on each client link:

- **Toxiproxy** for millisecond delays (its latency setting only accepts whole milliseconds).
- **A custom microsecond delay proxy** (`tools/delay_proxy.cpp`) for colocation-scale delays. It sleeps until shortly before each chunk's deadline, then spins, and reports its own lateness. The hop itself costs about 50–70 µs at 0 µs added delay (macOS thread wake-ups), so every delay is read *relative to the 0 µs proxy run*, not relative to direct. At 1 ms it oversleeps by about 160 µs. At ≤100 µs its measured lateness is 1–9 µs. Details: [COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md).

The trade-off: all processes share one machine's cores and one kernel. That matters for tail latency and for anything that busy-polls (§6.7, §10).

## 5. Bottleneck analysis (profiling)

I sampled the clients and the exchange with macOS `sample` (5 s at 1 ms intervals, about 3,900 stacks per thread) during 1,000,000-event burst runs. Full method and tables: [results/profiling/PROFILING_SUMMARY.md](results/profiling/PROFILING_SUMMARY.md).

![Profile breakdown](figures/g_profile_breakdown.png)

- **Baseline client:** 39–47% of samples in the rolling-window loop (a full pass over 4,096 samples on every event).
- **Optimized client after opts 1 and 2:**
  - the strategy maths drops to 0.2%
  - the biggest remaining cost is its own instrumentation: 29% formatting and writing the per-event metrics CSV through `ostream`
  - another 7% goes to parsing market messages with `split()`, `stoll` and `stod`
  - it spends 61% of the time blocked in `recv()`

  That blocking was the first clue to a feed problem: the coupled feed was throttled by the slower client.
- **Exchange:** 94–97% idle in `recv()`. Matching shows up in at most 1 sample in about 3,900.

These findings set the agenda for optimizations 6 (instrumentation and parsing) and the feed decoupling.

**Profile again with everything on.** I repeated the profile with every optimization on: opts 1, 2, 6 and 7, the decoupled feed and TCP_NODELAY. There were two runs, one with a single pipeline and one with the Disruptor and busy-spin. Both had equivalent=true. Details are in [results/profiling/PROFILING_SUMMARY.md](results/profiling/PROFILING_SUMMARY.md), and this is the "All on" bar in the figure above.

- **Throughput.** The optimized client runs the 1,000,000-event loop at about 235k events/s, against 64k for the baseline. With buffered metrics, the CSV is written after the loop, so the 5 s sample window holds two phases.
- **In the loop, 87% of samples wait in `recv()`/`poll()`.** The rest is parsing (4%), `send()` (3%), strategy code (2.5%) and clock reads (2%). Metrics and parsing, about 37% before, are gone from the hot path. The client now mostly waits for data, so the per-event limit has moved upstream to the feed and loopback TCP. The feed itself was not sampled, so this is inferred.
- **After the loop, the deferred metrics dump takes 1.7 s**, about 28% of the client's wall time. Formatting doubles with `%.10g` is the largest part of it, followed by file writes and percentile sorting. This does not affect per-event latency, but it is the biggest CPU cost left.
- **The Disruptor with spin** adds a spinning core (45% of the strategy thread's loop samples) for under 3% more throughput.
- **The exchange** is still 88–95% idle, and matching still barely shows up.
- **In burst, async skips 9–15% of pairs** even on direct loopback, because only one pair can be in flight (§6.7).

## 6. Optimizations, one by one

The cumulative ladder below is from the final round: burst feed (decoupled), 20,000 events, window 4,096, tree book, 8 runs per step. Data: [results/final_rerun_summary.md §2](results/final_rerun_summary.md). Earlier ladders, and the feed-decoupling experiment that explains why this one uses a decoupled feed, are in §6.9.

![Optimization ladder](figures/a_ladder_throughput_latency.png)

| Step | Optimized client events/s, median (min–max) | Change vs previous step |
|---|---:|---:|
| none | 73,118 (71,830–74,830) | |
| +1 rolling z-score | 114,140 (99,360–132,081) | +56% |
| +2 order buffer | 126,607 (115,154–137,512) | +11% |
| +4 TCP_NODELAY | 133,731 (124,375–144,579) | +6% (ranges overlap) |
| +6 metrics & parsing | 190,359 (179,672–201,449) | +42% |
| +7 async orders | 183,642 (161,429–198,309) | not comparable: within noise, and about 140 of 498 pairs skipped |

The baseline client does not change between steps. Its medians (68k–76k) show the run-to-run noise. Events/s are recomputed from the per-event CSVs (loop start to loop end), because of the buffered-metrics timing bug described in §10.

### 6.1 Optimization 1: incremental rolling statistics

- **Method.** Instead of summing the whole window on every event (O(window)), keep a running sum and sum of squares over a fixed ring buffer (O(1)). A constant shift keeps the variance numerically stable, and z-scores match the baseline exactly (maximum difference 0).
- **Numbers.**
  - Decision time p50 drops from 6.8 µs to 0.04 µs at window 4,096 (the 0.04 µs is close to the timer floor).
  - Burst throughput rises 56%.
  - At a window of 256 and 1 kHz the end-to-end effect is invisible: both clients keep up, and latency is dominated by TCP and the exchange ([RESULTS.md](RESULTS.md), [NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md)).
- **Interpretation.** It is the right fix for the dominant cost, but it only matters when computation is on the critical path: a large window, high load, or a race.

**Earlier evidence (round 1, experiments E2 and E3).** The first sweep used window 256, 10,000 events, a coupled feed and 5 runs per cell (30 runs, [RESULTS.md](RESULTS.md)):

| Rate | Book | Events/s, baseline / optimized | Completion p50 ms, baseline / optimized | Completion p99 ms, baseline / optimized | Decision p50 µs, baseline / optimized |
|---|---|---:|---:|---:|---:|
| 1 kHz | tree | 1,000 / 1,000 | 0.060 / 0.059 | 0.387 / 0.401 | 0.708 / 0.125 |
| 1 kHz | bounded | 1,000 / 1,000 | 0.059 / 0.058 | 0.350 / 0.352 | 0.750 / 0.125 |
| 10 kHz | tree | 10,001 / 10,001 | 0.026 / 0.025 | 0.127 / 0.122 | 0.542 / 0.042 |
| 10 kHz | bounded | 10,001 / 10,001 | 0.026 / 0.025 | 0.128 / 0.124 | 0.542 / 0.042 |
| burst | tree | 131,177 / 139,214 | 22.0 / 19.8 | 43.7 / 39.1 | 0.458 / 0.041 |
| burst | bounded | 129,411 / 137,327 | 22.8 / 20.8 | 44.0 / 39.4 | 0.458 / 0.041 |

Then the same comparison at window 4,096, 20,000 events and 3 runs (E3):

| Rate | Events/s, baseline / optimized | Completion p50 ms | Completion p99 ms | Decision p50 µs |
|---|---:|---:|---:|---:|
| 50 kHz | 50,001 / 50,007 | 0.045 / 0.027 | 0.181 / 0.128 | 6.875 / 0.042 |
| burst | 78,289 / 141,014 | 77.6 / 35.9 | 187.5 / 75.6 | 6.834 / 0.041 |

**Analysis.**
- **At window 256 the loop costs only about 0.5–0.75 µs per event.** That is a small part of the about 7 µs a client spends per event in burst (1 / 135k events/s), so opt 1 adds only 6% there. At paced rates it changes nothing, because both clients are idle most of the time.
- **At window 4,096 the loop costs about 7 µs.** That is about half of the baseline's 13 µs per event at its 75–78k events/s. Removing the loop gives +80% here (coupled feed). In the final decoupled ladder it gives +56%, with a wide range of 99–132k.
- **Tree vs bounded book makes no difference end to end.** That anticipates §6.3.
- **The lower burst latency (p99 188 → 76 ms) is backlog**, not per-event speed (Q4). At 50 kHz the honest gain is about 18 µs at p50 (45 → 27 µs).

### 6.2 Optimization 2: allocation-free order path

- **Method.** Serialize both legs into one reused buffer with `to_chars`, send both legs in one `send()`, and parse the replies in place with `string_view`. The bytes on the wire are identical.
- **Numbers.**
  - Order path (build + serialize + send) p50 falls from 10.4 µs to 5.6–6.0 µs on the Mac.
  - Burst throughput rises 11%.
  - In the no-warm-up fill race (window 16, where rolling statistics barely matter) the optimized client wins about 79% of full pairs, mainly because of this change.
- **Interpretation.** A modest throughput gain, but a decisive one when two clients race to the exchange.

**Earlier evidence.**
- In an early Linux container (window 256, TCP_NODELAY=1), the order path p50 fell from 15.4 to 11.0 µs (−29%), mostly because both legs go in one `send()` instead of two. Building the pair fell from 0.219 to 0.048 µs.
- On the Mac with opt 2 alone (E8, 3 runs), burst throughput went from 73.3k to 76.8k events/s (+5%), and the order path p50 from 10.4 to 6.0 µs.
- So opt 2 saves one system call per signal. That matters little for throughput, because signals are only 2.5% of events, but a lot for a race, which is decided by one signal.

### 6.3 Optimization 3: array order book

- **Method.** Price levels in a preallocated array of 64-byte cache-line blocks with inline FIFOs, plus a tracked best price, compared with a `std::map` tree and an older bounded-array book. `make test` checks all three books give identical fills on 58,856 random orders (0 mismatches).
- **Numbers** (`make bench`):
  - Filling at the top of the book costs about 55 ns for tree and array at any depth. The bounded book grows to 531 ns at 1,024 levels.
  - Sweeping 4 levels: array about 185–189 ns, tree 830–920 ns, bounded 226–1,038 ns.

![Book benchmark](figures/c_book_match_ns.png)

- **Interpretation.** A real 4–5× gain inside `match()`, but irrelevant end to end. Matching takes 0.08–0.3 µs out of a round trip of about 40 µs (§7, point 1). This is a negative result in system terms, and the clearest Amdahl's-law example in the project.

**End to end.**
- In full pipeline runs with a 128-level book, the exchange's match p50 was about 0.17 µs for tree and array and 0.29 µs for bounded. That is close to the timer floor.
- The first load sweep (E2) and the exchange load test (§7) both show no throughput difference between books.
- The book choice would only matter on an exchange where matching, not messaging, takes most of the time.

### 6.4 Optimization 4: TCP_NODELAY (disable Nagle)

- **Method.** Set `TCP_NODELAY` on every socket (`TCP_NODELAY=1`). Nagle holds a small write until the previous segment is acknowledged. This protocol sends several tiny messages back to back (two order legs, then FILL followed by DONE).
- **Numbers.**

| Measure | Nagle on | Nagle off |
|---|---:|---:|
| Exchange load test, 1 connection, 1 order in flight: orders/s | 20.8k | 26.1k |
| Exchange load test: RTT p50 / p99 | 45 / 72 µs | 40 / 58 µs |
| 50 kHz feed, optimized client, event-to-fill p50 | 103 µs | 92 µs |
| 50 kHz feed, baseline client, event-to-fill p50 | 130 µs | 112 µs |

  In an early Linux container test, Nagle with delayed ACKs collapsed throughput to about 733 events/s. macOS did not reproduce that collapse.

![Nagle](figures/b_nagle_latency.png)

- **Correction to an earlier result.** In the first ladder, TCP_NODELAY seemed to cut burst completion p50 from about 37 ms to 0.13 ms while lowering throughput (E8: 143.9k → 110.4k events/s; E10, 8 runs: 135.7k → 105.3k, with p50 41.0 → 0.14 ms). The round-2 coupled-feed rerun reproduced it: 0.13–0.18 ms. That came from the coupled feed: the slow baseline client paced the feed at about 75k events/s, which the optimized client could just keep up with. With a decoupled feed, burst latency is high again (about 65 ms) and throughput is slightly higher (+6%). The real effect of TCP_NODELAY is the 10–20% round-trip reduction above. More generally, burst latency is backlog (how far the feed outruns the client), so all latency comparisons in this report use the paced 50 kHz feed.

### 6.5 Optimization 5: Disruptor-style pipeline (mostly a negative result)

- **Method.** A network thread receives and parses market messages and publishes them into a lock-free single-producer, single-consumer ring (65,536 slots, cache-line-padded sequence counters). The strategy thread consumes them. Waiting either spins and then yields (`yield`) or always spins (`spin`).
- **Numbers.**
  - Burst throughput: no gain.
  - 50 kHz latency: unchanged.
  - Fill race (no warm-up, 8 runs each): the optimized client's share drops from 79% (single thread) to 41% (Disruptor, yield) and 62% (Disruptor, spin).

![Fill race](figures/d_fill_race_share.png)

- **Why it lost.** With synchronous orders, the strategy thread still waits for each pair's fills, so there is nothing to overlap. The hand-off only adds a thread wake-up of 3–7 µs (yield) or about 0.7–2.8 µs (spin) to every event. In a race decided by microseconds, that loses.
- **Where it helps.** With asynchronous orders (opt 7), Disruptor + spin keeps the same median at 50 kHz but cuts **p99 by about 6×**: 0.56 vs 3.6 ms at 0 µs delay, and 0.92 vs 5.7 ms at 100 µs. The strategy thread can now drain fills while the network thread keeps receiving. The cost is two cores spinning. The general lesson: a pipeline stage only helps when there is independent work to overlap.

**All Disruptor measurements (E9, E10, E11).**

*First look, Linux cloud container (4 cores, single runs).* Spin appeared to double burst throughput (161k → 310k events/s) and to win the race (221 vs 53 full pairs). None of this reproduced on the Mac. A 4-core shared container is too noisy to judge a threading change.
*Mac, opts 1 + 2, TCP_NODELAY=1, coupled feed, 3 runs* (handoff = time an event waits in the ring):

| Pipeline | Burst events/s | Burst completion p50 / p99 ms | 50 kHz completion p50 / p99 ms | Handoff p50, burst / 50 kHz |
|---|---:|---:|---:|---:|
| single | 103,900 | 0.100 / 9.57 | 0.024 / 0.173 | 0.04 / 0.04 µs |
| Disruptor, yield | 97,430 | 0.051 / 9.18 | 0.028 / 0.147 | 7.5 / 2.8 µs |
| Disruptor, spin | 99,800 | 0.040 / 8.08 | 0.025 / 0.163 | 2.8 / 0.7 µs |

The low burst latencies here come from the coupled feed (§6.9). In the 500-trial race (array book, window 16, 3 runs) the optimized share was 69.6% (single), 40.8% (yield) and 61.6% (spin). The 8-run repeat (E10) gave 79.5%, 40.7% and 62.4%. Against Disruptor + yield, the baseline won more full pairs than the optimized client in all 11 runs.

*Under Toxiproxy (E11).* Window 4,096, 10,000 events, opts 1 + 2, TCP_NODELAY=1, 3 runs per cell, 72 runs. The table shows the optimized client's completion p50 in ms:

| Network | Rate | single | Disruptor, yield | Disruptor, spin |
|---|---:|---:|---:|---:|
| direct | 1 kHz | 0.067 | 0.054 | 0.053 |
| direct | 10 kHz | 0.023 | 0.025 | 0.025 |
| Toxiproxy 0 ms | 1 kHz | 0.140 | 0.127 | 0.104 |
| Toxiproxy 0 ms | 10 kHz | 0.052 | 0.058 | 0.047 |
| Toxiproxy 1 ms | 1 kHz | 1.148 | 1.138 | 1.109 |
| Toxiproxy 1 ms | 10 kHz | 1.079 | 1.102 | 1.079 |
| Toxiproxy 2 ms | 1 kHz | 2.169 | 2.138 | 2.106 |
| Toxiproxy 2 ms | 10 kHz | 37.3 (8,069 events/s) | 35.7 (8,163 events/s) | 36.0 (8,130 events/s) |

Analysis of the Disruptor runs:
- **At 1 kHz the Disruptor saves 10–60 µs.** Events are 1 ms apart, so a single-threaded client is asleep in `recv()` when each event arrives. The likely reason for the saving is that the network thread takes the wake-up and the parse, and with spin the strategy thread is already awake. That is the same wake-up cost that busy-polling removes in §6.8.
- **At 10 kHz the client is already awake**, and the hand-off costs about as much as it saves.
- **At 2 ms and 10 kHz all three pipelines fall to about 8.1k events/s.** Each signal blocks the strategy for a round trip of about 4–5 ms, the mechanism of §8.1, and no hand-off can overlap that.
- The Disruptor only matters once async orders remove that blocking ("Where it helps" above).

### 6.6 Optimization 6: cheap instrumentation and parsing

- **Method.** Two flags:
  - `OPT_METRICS=buffered`: each event's metrics go into a plain struct in a preallocated vector, and the CSV is written once after the run with `to_chars`/`%.10g`. A self-check writer confirmed the CSV is **byte-identical** to the streaming writer (`cmp`).
  - `OPT_PARSE=optimized`: market lines are parsed from `string_view`s, with `from_chars` for the integers. Apple clang 14's libc++ has no `from_chars` for double, so prices use `strtod` on a small stack copy. That is the same routine `std::stod` uses, so the parsed values are bit-identical. The line reader advances an offset instead of erasing the buffer on every line.
- **Numbers.**
  - Burst throughput: 134k → 190k events/s (+42%).
  - Warm-up fill race: share 79.0% → 83.4% (0 µs) and 87.5% → 90.2% (50 µs), with non-overlapping ranges.
- **Interpretation.** Measurement code was the biggest remaining cost, as the profile predicted. Keeping instrumentation off the hot path is itself a performance optimization. One caveat I found and fixed: the first version timed the deferred CSV write as part of the run (§10).

### 6.7 Optimization 7: asynchronous order handling

- **Method.** After sending a pair, the strategy keeps processing market events instead of blocking.
  - Replies are drained with a nonblocking `recv` before each event, or with `poll()` on both sockets when no market data is waiting.
  - At most one pair is in flight. A signal that fires while a pair is outstanding is still computed and logged (so equivalence holds), but its orders are skipped and counted in `orders_skipped`.
  - In the fill race the client finishes its pair before acknowledging the trial, so trials stay independent.
- **Numbers.** At a 50 kHz feed through the delay proxy, completion p50 falls:

| Added delay | Before | After async | Reduction |
|---|---:|---:|---:|
| 0 µs | 126 µs | 87 µs | −31% |
| 50 µs | 246 µs | 136 µs | −45% |
| 100 µs | 556 µs | 187 µs | −66% |

  Event-to-fill is unchanged (one round trip either way), and only 0–4 pairs were skipped. p99 is somewhat worse with single-thread async (for example 3.6 vs 2.0 ms at 0 µs), unless it is combined with the Disruptor (§6.5).

![Colocation delay](figures/e_colocation_delay.png)

- **The cost.** In burst through the proxies, the async client skipped about 98% of its pairs. Two things combine:
  - "One pair in flight" means every signal during a round trip is lost.
  - On one oversubscribed laptop, a client that never sleeps steals cores from the proxy threads carrying its own orders. Its orders took a median 758 µs to reach the exchange, against 37 µs for the synchronous client.

  At 1 ms delay, async "fixes" the burst collapse (12.7k → 123k events/s) only by trading 7 of 498 signals. Async burst throughput is therefore not comparable with the synchronous client's: it is high because the client traded almost nothing. So async improves the latency of the market-data path, but needs either more pairs in flight (with risk limits, §6.7b) or dedicated cores to keep its trade coverage.

#### 6.7b More pairs in flight (`OPT_INFLIGHT=N`)

- **Method.** A fixed table of N slots replaces the single pair slot. Replies are matched to their slot by order id, and each pair's latency is measured from its own event. `orders_skipped` counts only signals that arrive while all N slots are busy. The fill race still finishes the pair before ACKing, and N=1 is the old behaviour.
- **Experiment.** N = 1, 2, 4, 8, 16, with all optimizations on, a decoupled feed and TCP_NODELAY. Each run uses 20,000 events, window 4096 and 3 runs. Four conditions: 50 kHz at 0 and 100 µs delay, and burst at 0 µs and 1 ms. All 60 runs were equivalent. Full table: [results/final_rerun_summary.md](results/final_rerun_summary.md).

| Condition | N=1 | N=2 | N=4 | N=8 | N=16 |
|---|---:|---:|---:|---:|---:|
| 50 kHz, 0 µs: coverage / fill p50 | 100% / 280 µs | 100% / 266 µs | 100% / 272 µs | 100% / 265 µs | 100% / 270 µs |
| 50 kHz, 100 µs: coverage / fill p50 | 99.8% / 545 µs | 100% / 543 µs | 100% / 543 µs | 100% / 544 µs | 100% / 542 µs |
| Burst, 0 µs: coverage | 1.6% | 5.6% | 6.4% | 11.2% | 20.9% |
| Burst, 1 ms: coverage | 1.2% | 2.0% | 2.4% | 8.0% | 15.9% |

- **Result.** At 50 kHz one slot is already enough. Signals are about 0.8 ms apart and a round trip is under 0.2 ms, so N changes nothing.
- **Burst.** Coverage rises roughly linearly with N but stays low.
  - Signals cluster about 30–90 µs apart.
  - Orders take a median 1–4 ms (0 µs) or 6–9.5 ms (1 ms) to reach the exchange, because the busy-polling client and the burst feed starve the proxy threads of CPU.
  - Full coverage would need N in the hundreds.
- **Costs and side effects.**
  - Exchange response p99 stays at about 15 ms.
  - Burst fill p50 of about 100–160 ms is backlog and does not depend on N.
  - Events/s holds at about 118–130k.
- **Trade-off.** Extra slots buy coverage almost for free here. But they multiply open risk (up to N unhedged pairs) and add exchange queueing, and they cannot fix the real limit, which is CPU oversubscription. With dedicated cores the round trip would fall toward the 37 µs seen at 50 kHz, and a small N would suffice.

![In-flight trade-off](figures/h_inflight_tradeoff.png)

### 6.8 Techniques from the literature: loop unrolling, cache warming, busy-polling

Bilokon & Gunduz (2023), *C++ design patterns for low-latency applications including high-frequency trading* (arXiv:2309.04259), benchmark a catalogue of low-latency techniques and apply some of them to a pairs-trading z-score strategy. Several are already part of this project:
- a fixed array with a rolling index (opt 1)
- inlining (the compiler inlines the strategy into `main`, §5)
- lock-free programming and the Disruptor (opt 5)
- slow-path removal (opts 2 and 6)

I tested the two that were not, behind new flags. 52 runs, all equivalent. Full tables: [results/final_rerun_summary.md, Round 3](results/final_rerun_summary.md).

![Paper techniques](figures/i_paper_techniques.png)

- **Loop unrolling** (`OPT_ROLLING=array|unrolled`, the paper's approach).
  - The O(window) recomputation was kept, but run over a contiguous array, with the loop unrolled into four accumulators.
  - The array alone changed nothing (decision p50 6.83 vs 6.88 µs). Unrolling made the loop 3.9× faster (1.75 µs) and burst throughput +48% (73k → 109k events/s).
  - Our O(1) running sums are another 42× faster (0.042 µs, 128k events/s). Making the slow algorithm fast helps, but replacing it helps far more.
- **Cache warming** (`OPT_WARM=on`). On every event that does not trade, the client builds a dummy order pair and parses canned replies with the real code, so it stays in cache. **No measurable effect:**
  - At 50 kHz, order path p50 was 5.12 vs 5.08 µs and event-to-fill p50 92 vs 91 µs.
  - Fill-race share was 83.7% vs 83.8%.

  The order path is 5.1 µs, of which about 4.2 µs is the `send()` system call. Building the pair takes about 0.04 µs, so there is almost nothing in user space left to warm.
- **Busy-polling instead of blocking** (`OPT_IDLE=spin`). The thread-wake-up side of "keep the hot path hot" did help:
  - At 50 kHz, completion p50 fell from 28 to 21 µs and event-to-fill p50 from 91 to 85 µs.
  - The fill-race share rose from 83.8% to 88.0% (ranges 83.6–84.3 vs 87.1–88.7), with about 40% fewer split-leg trials.
  - Warming on top of spinning added nothing (88.2%).

  The cost is a core kept fully busy, which hurts when cores are oversubscribed (§6.7).
- **Not implemented: compile-time dispatch / `constexpr`.** The strategy code is about 2.5% of the event loop, and its decision time is at the 42 ns timer floor, so any gain would be unmeasurable here.

**Lesson.** The paper's micro-benchmarks show 20–90% gains for these techniques in tight loops. In an end-to-end pipeline they matter only where that code is on the critical path. Here that was the O(window) loop (before opt 1) and the thread wake-up, not the CPU caches.

### 6.9 Earlier ladders and the feed-decoupling experiment

Before the final ladder, the same optimizations were measured twice with the **coupled** feed: first with 3 runs (E8, [OPTIMIZATIONS.md](OPTIMIZATIONS.md)), then repeated with 8 runs (E10, [results/repetitions_summary.md](results/repetitions_summary.md)). Burst, 20,000 events, window 4,096, tree book; the table shows the optimized client:

| Optimizations on | E8 events/s (3 runs) | E8 completion p50 ms | E10 events/s, 8 runs, median (min–max) | E10 completion p50 ms |
|---|---:|---:|---:|---:|
| none | 73,310 | 86.7 | 72,972 (71,507–73,632) | 86.2 |
| 2 only | 76,750 | 81.0 | 76,916 (75,921–78,391) | 79.8 |
| 1 only | 133,600 | 40.2 | 131,812 (125,532–137,892) | 44.2 |
| 1 + 2 | 143,900 | 36.5 | 135,662 (132,645–145,004) | 41.0 |
| 1 + 2 + TCP_NODELAY | 110,400 | 0.131 | 105,348 (98,862–112,264) | 0.139 |

The last row looked like a trade-off: 280× lower latency for 22% less throughput. Profiling (§5) then showed the optimized client blocked in `recv()` 61% of the time, which pointed at the feed. So I added a decoupled feed mode and ran both modes back to back (E15, 3 runs each, [results/final_rerun_summary.md §1](results/final_rerun_summary.md)):

| Optimizations on | Optimized events/s, coupled → decoupled | Optimized completion p50 ms, coupled → decoupled |
|---|---:|---:|
| none | 72,277 → 69,337 | 89.1 → 102.5 |
| 2 | 74,736 → 74,306 | 82.9 → 103.0 |
| 1 | 121,687 → 126,854 | 44.7 → 62.7 |
| 1 + 2 | 121,027 → 125,366 | 44.3 → 59.0 |
| 1 + 2 + TCP_NODELAY | 110,981 → 129,373 | 0.18 → 74.3 |

**Analysis.**
- **The repeat confirms the first ladder's throughput.** The E8 and E10 medians agree within E10's range, and opts 1 and 2 add up roughly as expected: 1 alone +80%, 2 alone +5%, together +86%.
- **Decoupling hardly changes throughput** (−4% to +4%) except in the TCP_NODELAY row (+17%). So the client, not the feed, is the main limit on throughput.
- **Decoupling changes burst latency completely.** In coupled mode the feed sent each event to both clients in turn, so it could go no faster than the slower baseline client (about 75k events/s). Without Nagle, the optimized client could keep up with that pace, so its queue stayed empty (0.14–0.18 ms). Its events/s then measured how fast it was fed, not how fast it could go, which is why the row looked like lost throughput. With a decoupled feed (about 220k events/s) both clients queue, and the TCP_NODELAY step is +6% (§6 ladder).
- **This is why** burst is only used for throughput, latency comparisons use the 50 kHz feed, and the final ladder uses the decoupled feed.

## 7. Exchange capacity study

The exchange was tested on its own with a load generator (`tools/exchange_loadgen.cpp`), varying connections, orders in flight, book type, depth, offered rate and Nagle. Full results: [EXCHANGE_LOAD_EXPERIMENT.md](EXCHANGE_LOAD_EXPERIMENT.md).

![Exchange capacity](figures/f_exchange_capacity.png)

1. **One order at a time:** about 26–28k orders/s per connection, with a round trip of about 32–40 µs. Of that, the exchange spends only 0.08–0.3 µs matching. The rest is two loopback TCP hops, thread wake-ups, and text parsing and formatting. Book type and depth make no difference.
2. **Pipelining 32 orders:** about 76–79k orders/s on one connection. The round trip rises to about 430 µs, which is pure queueing and matches Little's law (32 / 76k ≈ 420 µs).
3. **Scaling across connections:**
   - 2 connections reach about 107k orders/s, the peak
   - 4 connections fall back to about 98k
   - at 4 connections the exchange uses about 200% CPU, and the p99 time spent waiting for the global matching lock rises to 7–14 µs

   The one-thread-per-connection design with a global lock stops scaling at about two cores.
4. **Latency vs offered load:** flat (RTT p50 about 40 µs) up to 50k orders/s per connection. Past about 85k, the backlog grows without bound (RTT 60–165 ms).
5. **Multi-level sweeps:** halve throughput, mainly because each filled level is its own reply line.

**Selected numbers** (162 runs, 3 per configuration, TCP_NODELAY=1, 50,000 orders per connection; tree book with 2 levels unless noted):

| Connections | Orders in flight | Orders/s | RTT p50 µs | Match p99 µs (includes lock wait) | Exchange CPU |
|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 26,501 | 38 | 0.4 | 42% |
| 1 | 32 | 75,480 | 437 | 0.2 | 84% |
| 2 | 1 | 39,625 | 43 | 2.0 | 82% |
| 2 | 32 | 106,733 | 574 | 0.5 | 144% |
| 4 | 1 | 53,020 | 53 | 8.4 | 143% |
| 4 | 32 | 97,643 | 1,282 | 9.2 | 200% |

| Test | Result |
|---|---|
| Offered load, 1 connection, array book | RTT p50 38 µs at 10k orders/s and 40 µs at 50k. At 100k the exchange delivers only about 87k and the RTT reaches 105 ms, because the backlog grows without bound. |
| Sweep cost: 4 levels per order vs 1 (128 levels of depth 1, window 32) | Array 82.3k → 40.5k orders/s, tree 67.5k → 36.3k. Match p50 rises from 0.08 to 0.29 µs (array) and from 0.25 to 0.92 µs (tree), but the throughput halves mainly because each order now gets four FILL lines. |
| Nagle (1 connection, 1 in flight) | 26.1k orders/s with TCP_NODELAY=1 vs 20.8k without; RTT p50 41 vs 45 µs, p99 58 vs 72 µs (§6.4) |

The match p50 stays at 0.08–0.4 µs in every configuration. Only the p99 grows, to 7–14 µs, when four connections contend for the global lock. Everything else in the 38 µs round trip is TCP, wake-ups and text handling. More connections help until the global lock and about two busy cores become the limit.

**In context:** the end-to-end pipeline sends about 2 orders per 40 events, far below these limits. The exchange is not the system's bottleneck. The per-message syscall and wake-up cost on the client side is.

## 8. Network delay

### 8.1 Millisecond scale (Toxiproxy)

At window 256 and 1 kHz, each extra 1 ms of one-way delay adds about 3 ms to event-to-fill: the feed hop, the order hop and the reply hop ([NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md)). The two clients tie, because neither is compute-bound.

At window 4,096 ([LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md)), the optimized client's throughput advantage shrinks from +80% (direct) to +9%, +3–4% and +0.2% at 1, 2 and 5 ms. Both clients fall far behind the offered 50 kHz.

**First check (E4).** Toxiproxy with 2 ms ± 1 ms jitter on every link, window 256, 1 kHz, 1 run. Event-to-fill p50 rose from 0.259 ms (direct) to 5.575 ms (baseline) and 5.562 ms (optimized), and queue p50 from about 0.06 to 2.1 ms.

**Toxiproxy sweep, window 256, 1 kHz (E5).** No jitter; 3 runs per delay and 5 direct runs ([NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md)):

| Delay per link, one way | Queue p50 ms, baseline / optimized | Event-to-fill p50 ms, baseline / optimized | Event-to-fill p99 ms, baseline / optimized |
|---:|---:|---:|---:|
| direct | 0.058 / 0.058 | 0.259 / 0.259 | 0.817 / 0.724 |
| 1 ms | 1.165 / 1.165 | 3.541 / 3.542 | 10.7 / 12.7 |
| 2 ms | 2.178 / 2.177 | 6.566 / 6.557 | 13.8 / 13.8 |
| 5 ms | 5.218 / 5.218 | 15.619 / 15.622 | 26.5 / 22.8 |

**Window 4,096, 50 kHz and burst (E6).** 3 runs per cell ([LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md)):

| Delay | Rate | Events/s, baseline / optimized | Completion p50 ms, baseline / optimized |
|---:|---|---:|---:|
| direct | 50 kHz | 50,001 / 50,007 | 0.045 / 0.027 |
| direct | burst | 78,289 / 141,014 | 77.6 / 35.9 |
| 1 ms | 50 kHz | 13,724 / 14,968 | 354 / 326 |
| 1 ms | burst | 14,134 / 15,402 | 487 / 449 |
| 2 ms | 50 kHz | 7,748 / 8,041 | 768 / 741 |
| 2 ms | burst | 7,756 / 7,992 | 916 / 886 |
| 5 ms | 50 kHz | 3,355 / 3,362 | 2,039 / 2,030 |
| 5 ms | burst | 3,344 / 3,351 | 2,207 / 2,207 |

**Analysis.**
- **Fill latency is about three hops of delay.** Event-to-fill p50 ≈ 0.26 ms + 3 × the one-way delay (the feed hop, the order hop and the reply hop), plus about 0.3 ms of Toxiproxy overhead. Queue delay ≈ one hop.
- **At 1 kHz the clients tie at every delay.** Neither is busy, so there is nothing for the optimization to save. The p99 differences flip sign between delays and are noise.
- **At window 4,096 the offered rate does not matter once there is delay.** 50 kHz and burst give the same throughput. Throughput ≈ 20,000 events ÷ (498 signals × round trip):
  - 1 ms: 498 × 2.9 ms ≈ 1.4 s, which gives about 14k events/s
  - 2 ms: 498 × 5.2 ms ≈ 2.6 s, about 7.8k events/s
  - 5 ms: 498 × 12 ms ≈ 6 s, about 3.3k events/s
- **As the round trip grows, the per-event saving matters less.** The optimized client's 7 µs saving per event shrinks to 9%, 3–4% and 0.2% of the total time.

**Corrected explanation of the "burst collapse".** With 1 ms of delay, burst throughput fell to about 14k events/s for both clients. I first suspected a Toxiproxy artifact. The microsecond delay proxy reproduces it exactly (13.9k / 12.5k events/s). The arithmetic shows the real cause:

- each of the 498 signals blocks for a fill round trip of about 2.6–2.9 ms
- 498 × 2.9 ms ≈ 1.44 s, which equals 20,000 events ÷ 13.9k events/s
- market events pile up behind every blocked signal

So the collapse is the synchronous order design, not the emulator. That is what motivated optimization 7.

### 8.2 Colocation scale (5–100 µs, delay proxy)

A colocated link is about 5–100 µs one way, so I swept that range ([COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md), [results/final_rerun_summary.md §3](results/final_rerun_summary.md)). At a 50 kHz feed:

- **Optimized client:** keeps up at every delay. With synchronous orders, its completion p50 grows with the delay (126 → 556 µs from 0 to 100 µs). With async it grows much less (87 → 187 µs).
- **Baseline client (window 4,096):** already near its limit, falls behind once any delay is added. Its completion p50 is about 1–2 ms at 10 µs, 8–14 ms at 25 µs and 31–42 ms at 100 µs. A small network delay pushes a nearly saturated client past capacity, and the queue then dominates its latency.

**First sweep, coupled feed (E14).** Opts 1 + 2, TCP_NODELAY=1, 20,000 events, 3 runs ([COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md)). At 50 kHz:

| Delay one way | Optimized completion p50 / p99 ms | Optimized fill p50 ms | Baseline events/s | Baseline queue p50 ms |
|---|---:|---:|---:|---:|
| direct | 0.024 / 0.170 | 0.082 | 50,008 | 0.031 |
| proxy 0 µs (control) | 0.097 / 5.97 | 0.253 | 50,000 | 1.09 |
| 5 µs | 0.095 / 5.62 | 0.252 | 49,963 | 0.78 |
| 10 µs | 0.114 / 5.97 | 0.274 | 49,577 | 6.05 |
| 25 µs | 0.124 / 2.47 | 0.305 | 48,221 | 5.04 |
| 50 µs | 0.183 / 5.57 | 0.378 | 45,665 | 20.8 |
| 100 µs | 0.362 / 8.77 | 0.545 | 42,962 | 35.0 |

In burst, the optimized client fell from 111k events/s (direct) to 79k (0 µs proxy) and 61k (100 µs), and the baseline from 75k to 58k and 46k. With Disruptor + spin, the 50 kHz p99 fell from 5.97 to 0.88 ms at 0 µs, and from 8.77 to 2.65 ms at 100 µs; the p50 did not change.

**Final round, PREV vs ALL (E15).** Decoupled feed, 3 runs, 50 kHz ([results/final_rerun_summary.md §3](results/final_rerun_summary.md)):

| Delay one way | PREV optimized completion p50 / p99 | ALL optimized completion p50 / p99 | ALL optimized fill p50 | Baseline events/s and completion p50 (ALL runs) |
|---:|---:|---:|---:|---:|
| 0 µs | 126 µs / 2.04 ms | 87 µs / 3.60 ms | 260 µs | 49,965; 0.36 ms |
| 10 µs | 142 µs / 2.31 ms | 98 µs / 3.18 ms | 290 µs | 49,940; 1.7 ms |
| 25 µs | 163 µs / 4.06 ms | 112 µs / 4.84 ms | 323 µs | 48,775; 8.4 ms |
| 50 µs | 246 µs / 4.66 ms | 136 µs / 6.02 ms | 393 µs | 46,361; 14.2 ms |
| 100 µs | 556 µs / 3.13 ms | 187 µs / 5.65 ms | 544 µs | 42,601; 31.3 ms |

**Analysis.**
- **Read every delay against the 0 µs proxy row, not against direct.** The proxy hop alone adds about 70 µs to the optimized p50 and 170 µs to the fill.
- **The optimized client's own work is about 5 µs per signal.** So network time takes over its latency at about 25–50 µs per hop. From 50 µs on, its p50 rises by at least the added delay.
- **The baseline's throughput limit is about 75k events/s**, so 50 kHz leaves it little slack. Each signal now blocks it for a longer round trip, and it falls behind from 25 µs on (48.2k, then 45.7k and 43.0k events/s in the first sweep). Once it falls behind, its latency is queueing: milliseconds instead of microseconds. **The cheaper the per-event work, the more network delay a client can absorb.**
- **Async cuts the p50 further** (126 → 87 µs at 0 µs, 556 → 187 µs at 100 µs), because events no longer wait behind a pair's round trip. The fill p50 hardly changes, since it is one round trip either way.
- **The p99 is 2–9 ms in almost every proxied row**, with or without async. That comes from scheduling on a shared machine (16 proxy threads), not from the strategy. Only Disruptor + spin brings it below 1 ms (§6.5).
- **Burst through the proxies.** PREV ran at 46–66k events/s and ALL at 119–127k, but ALL skipped about 490 of 498 pairs. So burst through the proxy is not a fair comparison for async (§6.7).

## 9. The fill-race experiment

**How it works.** The race turns "who is faster" into "who gets the fill":

- Before each trial, the feed resets the exchange (through a controller connection) to exactly one unit at one price level for each instrument.
- It then sends one market event to both clients.
- Both clients are forced to send the same pair (buy ALPHA, sell BETA), so both want the same two units.
- Each client acknowledges the trial once its pair is complete, and the feed waits for both before starting the next trial.

Each trial ends in one of four ways:

- the baseline client gets both legs
- the optimized client gets both legs
- the legs split, one per client (an unhedged position: the real risk this models)
- no fill

The headline is the optimized client's share of full-pair wins.

**No warm-up vs warm-up.** Without warm-up (`FILL_RACE=1`), the signal is forced from the first event. With window 16 that tests mainly the order path and the threading. With `FILL_RACE_AFTER_WARMUP=1`, trials start only once the rolling window is full. With window 4,096, the rolling-statistics cost is then on the critical path, about 7 µs per event for the baseline.

**Every race run, in order.** Shares are medians across runs, with min–max where there were several:

| # | Race | Optimized client | Network | Runs × trials | Optimized share | Split trials |
|---|---|---|---|---|---:|---:|
| E4 | no warm-up, window 16, bounded book | opt 1 only | Toxiproxy 2 ms ± 1 ms jitter | 1 × 500 | 51.3% (206 / 217 full pairs) | 15% |
| E7 | warm-up, window 16, bounded book | opt 1 only | direct | 3 × 9,984 | 49.6% | 46% |
| E7 | warm-up, window 4,096, bounded book | opt 1 only | direct | 3 × 5,904 | 93.9% | 20% |
| — | no warm-up, window 16, array book (Linux container) | opts 1 + 2 | direct | 1 × 500 | 78.0% | 11% |
| E9 | no warm-up, window 16, array book | opts 1 + 2, single / Disruptor yield / Disruptor spin | direct | 3 × 500 each | 69.6% / 40.8% / 61.6% | 32–43% |
| E10 | same as E9 | same | direct | 8 × 500 each | 79.5% (72.0–83.5) / 40.7% (31.0–42.4) / 62.4% (56.0–66.2) | 29–50% |
| E14 | warm-up, window 4,096, array book, coupled feed | opts 1 + 2 | proxy 0 / 10 / 50 µs | 3 × 5,904 each | 87.2% / 88.7% / 87.5% | 26–36% |
| E15 | warm-up, window 4,096, array book, decoupled feed | opts 1 + 2 (PREV) | proxy 0 / 50 µs | 3 × 5,904 each | 79.0% (77.4–79.8) / 87.5% (86.7–88.2) | 22–33% |
| E15 | same | all on (ALL) | proxy 0 / 50 µs | 3 × 5,904 each | 83.4% (83.1–84.0) / 90.2% (89.9–91.1) | 19–29% |
| E18 | same | all on; idle block / spin, warming off / on | proxy 0 µs | 3 × 5,904 each | 83.8% / 88.0% / 83.7% / 88.2% | about 20% (block), about 12% (spin) |

No race run ever had a trial with no fill.

**Analysis.** Three things decide the race.

1. **Whatever differs between the two clients on the critical path.**
   - With window 16 and opt 1 only (E7, 49.6%), the clients run identical order code, so the race is a coin flip.
   - Adding opt 2 (one `send()` instead of two, about 4–5 µs saved) gives 70–80%.
   - With window 4,096 and a warm window, the baseline's 7 µs loop decides it (79–94%).
2. **Anything that adds microseconds to the optimized client.**
   - The Disruptor's hand-off (3–7 µs with yield) flips the result to 41%.
   - Busy-polling removes a wake-up and adds 4 points (E18).
   - Cache warming, which saves nothing measurable, adds nothing.
3. **How the event reaches the two clients, and the noise on the path.**
   - E4 (1 ms of jitter) gave 51%. With opt 1 only and window 16 the clients were equally fast anyway (E7 direct: 49.6%), so that run cannot show whether jitter alone would also equalize them.
   - The coupled feed alternated which client got each event first, and gave 87% at 0 µs, against 79% when both get it at once (decoupled).
   - Equal delay on every link raises the share (79 → 87.5%). The baseline's compute then lands in a window where the optimized client's order is already on its way.

**Split legs.** 11–50% of trials end split, depending on the setup.
- The split share is highest when the clients are evenly matched (46% at window 16 in E7). It falls as one client becomes reliably faster (12% with busy-polling).
- It grows with delay, from about 20–28% at 0 µs to 29–36% at 50 µs, because more of the two clients' orders are in flight at the same time and interleave at the exchange.
- In a real market every split is an unhedged position. So a speed edge reduces risk as well as winning fills.

A race result is only meaningful together with a description of how the event was delivered.

## 10. Limitations

- **Synthetic data.** Deterministic, periodic prices, not market data. Signal frequency and timing are artificial.
- **Static exchange book.** The resting prices in the mock book (bid 9999 / ask 10001, and so on) do not follow the feed. Fills are therefore guaranteed, apart from liquidity, and say nothing about real execution quality.
- **Loopback on one host.** All processes, proxies and the load generator share 10 cores and one kernel. Tail latency, async busy-polling and the Disruptor's spinning all interact with that. Results on separate hosts with real NICs would differ.
- **Timer and scheduler.** `steady_clock` resolution is about 42 ns, so sub-microsecond stages (decision about 0.04 µs, match about 0.1 µs) sit near the floor. macOS scheduling (performance vs efficiency cores, wake-up latency, sleep overshoot) adds noise, especially at p99.
- **Proxy overhead.** The delay proxy's own hop costs about 50–70 µs, and it is about 160 µs late at 1 ms. Toxiproxy only supports milliseconds. Delays are only meaningful relative to the matching 0 µs control.
- **No positions, P&L, fees or risk.** The strategy only enters. The fill race measures who gets liquidity, not whether it is worth having.
- **Repetitions.** 3–8 runs per condition. Ranges are reported. Differences smaller than the min–max spread (for example TCP_NODELAY's +6% in burst) are not claimed as effects.
- **Measurement bug found and fixed.** With buffered metrics, the first build counted the deferred CSV write in the run time. Round-2 throughput was recomputed from the per-event CSVs (first receive to last completion; matches the client's own figure within 0.01% where both apply), and the client now times the write separately.

## 11. Conclusion and future work

The biggest gains came from removing work from the per-event path. That means the O(window) statistics loop, but also the instrumentation, which profiling showed to be the largest cost once the strategy was fast. Network-level tuning (Nagle) gives a steady 10–20% on small messages. Structural changes need care:

- A faster order book did not matter, because matching is about 0.3% of a round trip.
- A Disruptor hand-off hurt until async orders gave it something to overlap.
- Async orders cut latency sharply at realistic rates, but "one pair in flight" gives up most signals in a burst. More pairs in flight recover only part of them (21% at N=16), because on one host the limit is CPU, not the slot count.
- Techniques from the literature help only where their code is on the critical path. Loop unrolling speeds up the O(window) loop 3.9×, but O(1) is 42× faster still. Cache warming changes nothing, because the 5 µs order path is mostly a system call. Busy-polling, which removes the thread wake-up, gains 7 µs at 50 kHz and 4 points in the fill race (§6.8).
- With everything on, the client spends 87% of its event loop waiting. The remaining per-event limit is upstream (feed and loopback TCP), and the largest CPU cost left is the deferred metrics dump.

Several apparent results did not mean what they first seemed to:

- the coupled feed's low burst latency, which was a harness artifact
- the burst collapse under delay, which was the synchronous design and not the emulator
- async burst throughput, which comes from skipped pairs
- the deferred-write timing

Checking each surprising number against a simple model (Little's law, signals × round-trip time) is what caught them.

Future work:

1. Test the CPU-starvation explanation directly: let the async client block instead of spinning, and see whether order transit in burst drops back toward 37 µs and coverage rises (§6.7b). macOS cannot pin threads to cores, so this is the practical test on this machine.
2. Run on two or three machines with real NICs (or Linux with `tc netem`, with threads pinned to cores) to remove shared-core effects.
3. Turn "pairs in flight" into a real risk limit: a cap on open notional or unhedged legs, not just a slot count.
4. Make the deferred metrics dump cheaper (faster double formatting, a binary metrics file, or histogram percentiles). The all-on profile shows it as the largest CPU cost left (§5).
5. Use a binary wire format, and batch the exchange's FILL/DONE replies.
6. Replace the exchange's global lock with per-instrument books on their own threads.
7. Make the exchange book follow the feed prices, and add positions and P&L.

## Figures

| File | Shows |
|---|---|
| [figures/a_ladder_throughput_latency.png](figures/a_ladder_throughput_latency.png) | (a) Burst throughput and completion p50 by optimization step, min–max whiskers |
| [figures/b_nagle_latency.png](figures/b_nagle_latency.png) | (b) Latency with Nagle on vs off: exchange round trip and event-to-fill |
| [figures/c_book_match_ns.png](figures/c_book_match_ns.png) | (c) Book `match()` ns per order by type and depth (`make bench`) |
| [figures/d_fill_race_share.png](figures/d_fill_race_share.png) | (d) Fill-race optimized share: single vs Disruptor yield/spin; warm-up race by delay, before and after opts 6+7 |
| [figures/e_colocation_delay.png](figures/e_colocation_delay.png) | (e) Completion p50 and p99 vs colocation delay at 50 kHz, baseline and optimized, before and after async |
| [figures/f_exchange_capacity.png](figures/f_exchange_capacity.png) | (f) Exchange orders/s vs connections, 1 and 32 orders in flight |
| [figures/g_profile_breakdown.png](figures/g_profile_breakdown.png) | (g) Profile breakdown for the baseline and optimized clients, including the all-on profile |
| [figures/h_inflight_tradeoff.png](figures/h_inflight_tradeoff.png) | (h) Signal coverage and event-to-fill p50 vs max pairs in flight, four conditions |
| [figures/i_paper_techniques.png](figures/i_paper_techniques.png) | (i) Techniques from Bilokon & Gunduz (2023): O(window) variants vs O(1), cache warming and busy-polling at 50 kHz and in the fill race |

The data behind each figure is in `figures/data/*.csv`. Regenerate with `python3 scripts/make_figures.py` (needs matplotlib).

## Detailed documents

- [OPTIMIZATIONS.md](OPTIMIZATIONS.md): every optimization flag, with earlier per-optimization measurements
- [results/final_rerun_summary.md](results/final_rerun_summary.md): all final-round tables, with summary-CSV paths
- [results/profiling/PROFILING_SUMMARY.md](results/profiling/PROFILING_SUMMARY.md): profiling method and per-thread tables
- [EXCHANGE_LOAD_EXPERIMENT.md](EXCHANGE_LOAD_EXPERIMENT.md): exchange-only load test
- [COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md): delay-proxy validation and µs sweep
- [NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md), [LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md): Toxiproxy ms-scale experiments
- [RESULTS.md](RESULTS.md): first-round results
- [results/repetitions_summary.md](results/repetitions_summary.md), [results/disruptor_delay_summary.md](results/disruptor_delay_summary.md): repetition and Disruptor runs
- [EXPERIMENT_LOG.md](EXPERIMENT_LOG.md): ledger of every run folder, with configuration and equivalence status
