# Latency and throughput of a mock pairs-trading pipeline: a performance-engineering study

Final report, 2026-12-06. Everything ran on one Apple M2 Pro laptop (10 cores: 6 performance and 4 efficiency), macOS 15.6, over loopback TCP.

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

The cumulative ladder below is from the final round: burst feed (decoupled), 20,000 events, window 4,096, tree book, 8 runs per step. Data: [results/final_rerun_summary.md §2](results/final_rerun_summary.md).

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

### 6.2 Optimization 2: allocation-free order path

- **Method.** Serialize both legs into one reused buffer with `to_chars`, send both legs in one `send()`, and parse the replies in place with `string_view`. The bytes on the wire are identical.
- **Numbers.**
  - Order path (build + serialize + send) p50 falls from 10.4 µs to 5.6–6.0 µs on the Mac.
  - Burst throughput rises 11%.
  - In the no-warm-up fill race (window 16, where rolling statistics barely matter) the optimized client wins about 79% of full pairs, mainly because of this change.
- **Interpretation.** A modest throughput gain, but a decisive one when two clients race to the exchange.

### 6.3 Optimization 3: array order book

- **Method.** Price levels in a preallocated array of 64-byte cache-line blocks with inline FIFOs, plus a tracked best price, compared with a `std::map` tree and an older bounded-array book. `make test` checks all three books give identical fills on 58,856 random orders (0 mismatches).
- **Numbers** (`make bench`):
  - Filling at the top of the book costs about 55 ns for tree and array at any depth. The bounded book grows to 531 ns at 1,024 levels.
  - Sweeping 4 levels: array about 185–189 ns, tree 830–920 ns, bounded 226–1,038 ns.

![Book benchmark](figures/c_book_match_ns.png)

- **Interpretation.** A real 4–5× gain inside `match()`, but irrelevant end to end. Matching takes 0.08–0.3 µs out of a round trip of about 40 µs (§7, point 1). This is a negative result in system terms, and the clearest Amdahl's-law example in the project.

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

- **Correction to an earlier result.** In the first ladder, TCP_NODELAY seemed to cut burst completion p50 from about 37 ms to 0.13 ms while lowering throughput. The round-2 coupled-feed rerun reproduced it: 0.13–0.18 ms. That came from the coupled feed: the slow baseline client paced the feed at about 75k events/s, which the optimized client could just keep up with. With a decoupled feed, burst latency is high again (about 65 ms) and throughput is slightly higher (+6%). The real effect of TCP_NODELAY is the 10–20% round-trip reduction above. More generally, burst latency is backlog (how far the feed outruns the client), so all latency comparisons in this report use the paced 50 kHz feed.

### 6.5 Optimization 5: Disruptor-style pipeline (mostly a negative result)

- **Method.** A network thread receives and parses market messages and publishes them into a lock-free single-producer, single-consumer ring (65,536 slots, cache-line-padded sequence counters). The strategy thread consumes them. Waiting either spins and then yields (`yield`) or always spins (`spin`).
- **Numbers.**
  - Burst throughput: no gain.
  - 50 kHz latency: unchanged.
  - Fill race (no warm-up, 8 runs each): the optimized client's share drops from 79% (single thread) to 41% (Disruptor, yield) and 62% (Disruptor, spin).

![Fill race](figures/d_fill_race_share.png)

- **Why it lost.** With synchronous orders, the strategy thread still waits for each pair's fills, so there is nothing to overlap. The hand-off only adds a thread wake-up of 3–7 µs (yield) or about 0.7–2.8 µs (spin) to every event. In a race decided by microseconds, that loses.
- **Where it helps.** With asynchronous orders (opt 7), Disruptor + spin keeps the same median at 50 kHz but cuts **p99 by about 6×**: 0.56 vs 3.6 ms at 0 µs delay, and 0.92 vs 5.7 ms at 100 µs. The strategy thread can now drain fills while the network thread keeps receiving. The cost is two cores spinning. The general lesson: a pipeline stage only helps when there is independent work to overlap.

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

**In context:** the end-to-end pipeline sends about 2 orders per 40 events, far below these limits. The exchange is not the system's bottleneck. The per-message syscall and wake-up cost on the client side is.

## 8. Network delay

### 8.1 Millisecond scale (Toxiproxy)

At window 256 and 1 kHz, each extra 1 ms of one-way delay adds about 3 ms to event-to-fill: the feed hop, the order hop and the reply hop ([NETWORK_DELAY_EXPERIMENT.md](NETWORK_DELAY_EXPERIMENT.md)). The two clients tie, because neither is compute-bound.

At window 4,096 ([LARGE_WINDOW_NETWORK_EXPERIMENT.md](LARGE_WINDOW_NETWORK_EXPERIMENT.md)), the optimized client's throughput advantage shrinks from +80% (direct) to +9%, +3–4% and +0.2% at 1, 2 and 5 ms. Both clients fall far behind the offered 50 kHz.

**Corrected explanation of the "burst collapse".** With 1 ms of delay, burst throughput fell to about 14k events/s for both clients. I first suspected a Toxiproxy artifact. The microsecond delay proxy reproduces it exactly (13.9k / 12.5k events/s). The arithmetic shows the real cause:

- each of the 498 signals blocks for a fill round trip of about 2.6–2.9 ms
- 498 × 2.9 ms ≈ 1.44 s, which equals 20,000 events ÷ 13.9k events/s
- market events pile up behind every blocked signal

So the collapse is the synchronous order design, not the emulator. That is what motivated optimization 7.

### 8.2 Colocation scale (5–100 µs, delay proxy)

A colocated link is about 5–100 µs one way, so I swept that range ([COLOCATION_DELAY_EXPERIMENT.md](COLOCATION_DELAY_EXPERIMENT.md), [results/final_rerun_summary.md §3](results/final_rerun_summary.md)). At a 50 kHz feed:

- **Optimized client:** keeps up at every delay. With synchronous orders, its completion p50 grows with the delay (126 → 556 µs from 0 to 100 µs). With async it grows much less (87 → 187 µs).
- **Baseline client (window 4,096):** already near its limit, falls behind once any delay is added. Its completion p50 is about 1–2 ms at 10 µs, 8–14 ms at 25 µs and 31–42 ms at 100 µs. A small network delay pushes a nearly saturated client past capacity, and the queue then dominates its latency.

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

**Results.**

| Race | Condition | Optimized share of full-pair wins |
|---|---|---:|
| No warm-up, window 16 | opts 1+2, single thread | 79% |
| No warm-up, window 16 | Disruptor, yield | 41% |
| No warm-up, window 16 | Disruptor, spin | 62% |
| Warm-up, window 4,096 | earlier coupled feed, 0–50 µs delay | 87–89% |
| Warm-up, window 4,096 | decoupled feed, opts 1+2 | 79.0% (0 µs), 87.5% (50 µs) |
| Warm-up, window 4,096 | all on | 83.4% (0 µs), 90.2% (50 µs) |
| Window 16, warm-up, early direct run | | about 50% |
| Window 4,096, warm-up, early direct run | | 93.9% |

Split-leg trials are common: about 15–50% of trials, depending on the setup.

**Interpretation.** Speed advantages of a few microseconds decide the race when both clients see the event at the same time. Adding a delay *on every link* raises the optimized share, because the same delay applies to both clients, and the baseline's compute cost then falls in a window where the optimized client's order is already in flight.

The feed mode affects the result. The coupled feed sent each event to the clients one after the other, alternating the order. The decoupled feed sends to both in parallel. That is the likely reason the 0 µs share differs (87% vs 79%). A race result is only meaningful together with the description of how the event was delivered.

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
