# Optimizations

> **Note added 2026-12-06 (report accuracy check).** [FINAL_REPORT.md](FINAL_REPORT.md) is the authoritative account. This file keeps the earlier measurements as they were recorded. The following claims below are superseded:
>
> 1. **"Optimization 4 trade-off, still to explain"** (completion p50 36.5 ms → 0.13 ms, throughput 143.9k → 110.4k). This was a coupled-feed artifact: the slower baseline client paced the feed. With the decoupled feed, TCP_NODELAY gives +6% burst throughput (within noise) and burst latency stays high (about 65 ms). Its real effect is a 10–20% shorter round trip at 50 kHz (FINAL_REPORT §6.4).
> 2. **"Disruptor Mac results": the burst completion p50 of 0.100 → 0.051 / 0.040 ms.** These runs used the coupled feed with TCP_NODELAY=1, so the burst p50 reflects a paced feed and not the Disruptor. Burst latency is backlog, and latency comparisons should use the 50 kHz feed. There the Disruptor leaves the median unchanged. It only cuts p99 (about 6×) when combined with async orders (FINAL_REPORT §6.5).
> 3. **All round-1 burst events/s in this file** come from the coupled feed, where the slower client throttles the feed. The final ladder (decoupled feed, 8 runs per step) is in FINAL_REPORT §6.
> 4. **Round 2: async burst throughput is not comparable** with the synchronous client, because most pairs are skipped. Events/s for buffered-metrics runs were recomputed from the per-event CSVs, because of the run-end timing bug (FINAL_REPORT §10).
> 5. **The "Disruptor first look" numbers** come from a noisy 4-core Linux container and were not reproduced on the Mac.

Added 2026-12-06. Original files are backed up outside the project folder.

## The four optimizations

| # | Optimization | How to switch it | Where |
|---|---|---|---|
| 1 | Incremental rolling statistics in a fixed ring buffer | `OPT_ROLLING=baseline\|optimized` (`--rolling`) | strategy_client.cpp |
| 2 | Allocation-free order path: one reused buffer, one `send()` per pair, in-place reply parsing | `OPT_ORDERS=baseline\|optimized` (`--orders`) | strategy_client.cpp |
| 3 | Cache-friendly array order book with tracked best price | `BOOK=tree\|bounded\|array` (`--book`) | mock_exchange.cpp |
| 4 | Disable Nagle's algorithm (TCP_NODELAY) on every connection | `TCP_NODELAY=0\|1` | project.hpp, all processes |
| 5 | Disruptor-style pipeline: network thread hands events to the strategy thread through a lock-free ring buffer | `OPT_PIPELINE=single\|disruptor`, `OPT_WAIT=yield\|spin` (`--pipeline`, `--wait`) | strategy_client.cpp |

Optimization 4 is system-wide: it applies to the feed, the exchange and both clients at once, so it is measured as an on/off comparison of whole runs, not baseline client vs optimized client.

## What changed (details)

**Order generation (`--orders optimized`, strategy_client.cpp).** The baseline builds each leg with `std::ostringstream`, a new `std::vector` of tuples and new `std::string` order ids, calls `send()` once per leg, and parses exchange replies with `split()` into an `unordered_map<std::string, ...>`. The optimized path serializes both legs into one preallocated, reused 1 KB buffer with `std::to_chars`, sends the pair with one `send()` call, and parses replies in place with `std::string_view` into a fixed two-slot array. The bytes on the wire are the same.

**Array book (`--book array`, mock_exchange.cpp).** Each price level is one 64-byte, cache-line-aligned block holding a small inline FIFO of resting quantities (no `std::deque`, no strings). Levels are allocated once and reset in place. The book tracks the best bid and best ask index, so matching never scans empty slots. The old `bounded` book is unchanged so earlier results stay reproducible.

**Toggles for one-at-a-time measurement.** `strategy_client --mode` sets the default for both `--rolling` and `--orders`; each flag can be overridden on its own. In the runner, `OPT_ROLLING` and `OPT_ORDERS` (default `optimized`) control the optimized client, and both are recorded in run_config.txt. New CSV column `order_path_ns` = build + serialize + send, which is the comparable metric (baseline's `order_build_ns` does not include serialization).

**Disable Nagle (`TCP_NODELAY=1`, optimization 4).** By default TCP's Nagle algorithm holds back a small write until the previous one is acknowledged. This system sends many tiny messages (two order legs, then a FILL and a DONE reply), so Nagle plus delayed ACKs stalls them. Setting `TCP_NODELAY=1` makes every process set the TCP_NODELAY socket option on each connection. It is off by default so earlier runs stay comparable.

**Disruptor pipeline (`--pipeline disruptor`, optimization 5).** In the default single-thread pipeline the strategy client receives a market message, runs the strategy, sends orders and waits for the exchange before it reads the next message. With the disruptor pipeline a separate network thread receives and parses market messages and publishes them into a preallocated 65,536-slot (power-of-two) ring buffer; the strategy thread consumes them in order. The threads share only two sequence counters, each padded to its own 64-byte cache line to avoid false sharing, and each side caches the other's counter. There are no locks. `--wait yield` (default) spins 256 times and then yields the CPU; `--wait spin` never yields, which wakes up fastest but keeps a core 100% busy. Market parsing is identical in both pipelines, so only the threading differs. New CSV columns: `handoff_ns` (receive thread to strategy thread) and `ring_depth` (events waiting in the ring). With the disruptor, waiting moves from the TCP socket buffer (queue delay) into the ring (handoff), so compare end-to-end completion latency, not queue delay alone. `OPT_PIPELINE` defaults to `single`, so earlier commands behave as before.

**Tests.** `make test` checks that tree, bounded and array books give identical fills on 58,856 random orders (deep books, multi-level sweeps, resets): 0 mismatches. `make bench` times `match()` per book.

## Mac results (2026-12-06)

All 24 runs: equivalent=true, 0 signal and z-score mismatches. Burst load, 20,000 events, tree book, median of 3 runs, optimized client unless noted. Order path = build + serialize + send.

| Optimizations on | Events/s | Completion p50 / p99 ms | Decision us | Order path us | Summary CSV |
|---|---:|---:|---:|---:|---|
| None (window 4096) | 73,310 | 86.7 / 206.0 | 6.833 | 10.38 | sweep_20261206-152929 |
| 2 only | 76,750 | 81.0 / 198.5 | 6.833 | 5.958 | sweep_20261206-153013 |
| 1 only | 133,600 | 40.2 / 85.7 | 0.041 | 10.25 | sweep_20261206-153052 |
| 1 + 2 | 143,900 | 36.5 / 78.0 | 0.041 | 5.625 | sweep_20261206-153141 |
| 1 + 2 + 4 | 110,400 | 0.131 / 7.0 | 0.041 | 5.167 | sweep_20261206-153444 |

Baseline client in the TCP_NODELAY run (only 4 on): 74,730 events/s, completion p50 / p99 31.2 / 83.8 ms (vs 81.9 / 199.7 ms without it).

Optimization 4 trade-off, still to explain: completion p50 falls from 36.5 ms to 0.13 ms (about 280x), but throughput drops from 143,900 to 110,400 events/s. A likely reason is that without Nagle every small message becomes its own TCP segment and syscall, so per-message cost rises even as waiting disappears. Worth a paced-rate sweep (for example 50,000 events/s) with and without it.

Book `match()` on the Mac, ns per order (`make bench`, results/book_benchmark_mac.csv):

| Scenario | Levels | tree | bounded | array |
|---|---:|---:|---:|---:|
| Fill at best level | 2 | 56.2 | 61.6 | 55.1 |
| Fill at best level | 128 | 55.7 | 133.0 | 54.5 |
| Fill at best level | 1024 | 55.3 | 531.5 | 54.5 |
| Sweep 4 levels | 16 | 892.0 | 225.6 | 189.4 |
| Sweep 4 levels | 128 | 832.9 | 316.7 | 184.7 |
| Sweep 4 levels | 1024 | 919.3 | 1038.4 | 187.3 |

In end-to-end runs at 128 levels (sweep_20261206-153233) exchange_match p50 is about 0.17 us for tree and array and 0.29 us for bounded; that is near the Mac timer's ~42 ns resolution, so use the benchmark for the book comparison.

## Disruptor first look (Linux cloud container, 4 cores, noisy; rerun on the Mac)

Burst, 20,000 events, window 4,096, TCP_NODELAY=1, optimizations 1+2 on, single run each:

| Pipeline | Events/s | Completion p50 / p99 ms |
|---|---:|---:|
| single | 161,496 | 6.62 / 10.61 |
| disruptor, yield | 167,735 | 1.77 / 7.73 |
| disruptor, spin | 309,525 | 8.65 / 10.74 |

Fill race (300 trials, array book, TCP_NODELAY=1), optimized full pairs vs baseline: single 136 vs 127; disruptor yield 104 vs 183; disruptor spin 221 vs 53. When the system is idle between race trials, a yielding consumer pays an extra thread wake-up per event and loses; a busy-spinning consumer does not. Signals and z-scores matched in every run.

## Disruptor Mac results (2026-12-06)

20,000 events, window 4,096, tree book, TCP_NODELAY=1, optimizations 1+2 on, 3 runs each. The table shows the optimized client, median of 3 runs. The baseline client always uses the single pipeline.

| Pipeline | Rate | Events/s | Completion p50 / p99 ms | Handoff p50 us |
|---|---|---:|---:|---:|
| single | burst | 103,900 | 0.100 / 9.57 | 0.042 |
| disruptor, yield | burst | 97,430 | 0.051 / 9.18 | 7.458 |
| disruptor, spin | burst | 99,800 | 0.040 / 8.08 | 2.834 |
| single | 50k | 50,010 | 0.024 / 0.173 | 0.042 |
| disruptor, yield | 50k | 50,080 | 0.028 / 0.147 | 2.833 |
| disruptor, spin | 50k | 50,070 | 0.025 / 0.163 | 0.708 |

Summary CSVs: `results/sweep_20261206-154507_summary.csv` (single), `results/sweep_20261206-154653_summary.csv` (disruptor yield), `results/sweep_20261206-154842_summary.csv` (disruptor spin).

Fill race (500 trials, array book, TCP_NODELAY=1). Each entry is baseline full pairs / optimized full pairs / split trials. No run had a no-fill trial.

| Pipeline | Run 1 | Run 2 | Run 3 | Folders |
|---|---|---|---|---|
| single, yield | 99 / 227 / 174 | 119 / 213 / 168 | 81 / 259 / 160 | `results/race_single_yield_{1,2,3}` |
| disruptor, yield | 177 / 141 / 182 | 193 / 90 / 217 | 197 / 136 / 167 | `results/race_disruptor_yield_{1,2,3}` |
| disruptor, spin | 113 / 181 / 206 | 105 / 197 / 198 | 124 / 180 / 196 | `results/race_disruptor_spin_{1,2,3}` |

All 27 runs had equivalent=true. On the Mac the disruptor gives no throughput gain: burst events/s is slightly lower than single, and at 50k all three keep up. It lowers burst completion latency (p50 0.100 -> 0.051 ms with yield, 0.040 ms with spin; p99 9.57 -> 9.18 / 8.08 ms), but at 50k the differences are small. In the fill race the thread handoff costs about 3-7 us with yield, enough that the baseline client wins more full pairs in all three runs; busy-spin recovers part of the lead but stays behind single. queue_ms is not comparable across pipelines: in disruptor mode the receive timestamp is taken on the network thread, so time spent waiting in the ring is counted in handoff_us instead. Compare pipelines on completion time. Console logs are in `results/disruptor_logs/`.

## Earlier numbers (Linux cloud container)

Book `match()` time, ns per order (`make bench`):

| Scenario | Levels | tree | bounded | array |
|---|---:|---:|---:|---:|
| Fill at best level | 2 | 24.8 | 26.6 | 22.5 |
| Fill at best level | 128 | 25.0 | 68.5 | 22.5 |
| Fill at best level | 1024 | 25.3 | 481.1 | 21.8 |
| Sweep 4 levels | 16 | 230.8 | 122.9 | 75.6 |
| Sweep 4 levels | 1024 | 353.2 | 831.2 | 74.5 |

Order path, 20,000 events, window 256, TCP_NODELAY=1, only `--orders` differing: build p50 0.219 -> 0.048 us, build+serialize+send p50 15.4 -> 11.0 us (about 29% less, mostly from one `send()` instead of two). Signals and z-scores still match exactly.

Fill race (500 trials, array book, window 16, TCP_NODELAY=1, both optimizations): baseline 98 full pairs, optimized 348, split 54. With window 16 the rolling-stats gap is tiny, so this advantage comes mainly from the order path.

Nagle finding: without TCP_NODELAY on Linux, both clients ran at about 733 events/s with event-to-fill p50 around 13.6 s. With it, about 222,000-226,000 events/s. The Mac runs did not show this collapse, but rerun a sweep with TCP_NODELAY=1 on the Mac to see whether it changes the numbers there.

## Commands used for the Mac runs

    make && make test && make bench
    # one optimization at a time, then combined (burst, 4,096 window)
    for r in baseline optimized; do for o in baseline optimized; do
      EVENTS=20000 WINDOW=4096 REPETITIONS=3 RATES="0" BOOKS="tree" \
        OPT_ROLLING=$r OPT_ORDERS=$o ./scripts/run_sweep.sh; done; done
    # deeper books
    EVENTS=20000 REPETITIONS=3 RATES="0" BOOKS="tree bounded array" LEVELS=128 ./scripts/run_sweep.sh
    # optimization 4
    EVENTS=20000 WINDOW=4096 REPETITIONS=3 RATES="0" BOOKS="tree" TCP_NODELAY=1 ./scripts/run_sweep.sh
    # optimization 5 (run each with TCP_NODELAY=1)
    for wt in yield spin; do EVENTS=20000 WINDOW=4096 REPETITIONS=3 RATES="0 50000" BOOKS="tree" \
      TCP_NODELAY=1 OPT_PIPELINE=disruptor OPT_WAIT=$wt ./scripts/run_sweep.sh; done

## Round 2 (2026-12-06): feed decoupling, optimizations 6 and 7

| # | Change | How to switch it | Where |
|---|---|---|---|
| feed | Per-client sender thread and preallocated queue in the feed | `FEED_MODE=coupled\|decoupled` (`market_feed --send-mode`) | market_feed.cpp |
| 6a | Metrics rows kept in a preallocated array, CSV written with `to_chars` after the run (byte-identical output) | `OPT_METRICS=stream\|buffered` (`--metrics-mode`) | strategy_client.cpp |
| 6b | Market parsing from `string_view` with `from_chars` (`strtod` for prices: Apple clang 14 lacks double `from_chars`); offset-based line reader | `OPT_PARSE=baseline\|optimized` (`--parse`) | strategy_client.cpp, project.hpp |
| 7 | Asynchronous orders, at most one pair in flight; skipped pairs logged in `orders_skipped` | `OPT_ASYNC=0\|1` (`--async off\|on`, needs `--orders optimized`) | strategy_client.cpp |

Defaults keep the old behavior. All four settings are written to run_config.txt and shown in EXPERIMENT_LOG.md. The baseline client always uses stream metrics, baseline parsing and synchronous orders. `PENG_METRICS_SELFTEST=1` also writes `optimized.csv.stream_check` through the original writer, for a byte comparison with `cmp`. The client's SUMMARY line now ends the run before a buffered CSV write and reports that write as `deferred_metrics_write_ms`. `summarize_runs.py` adds `events_per_second_loop` (`scripts/loop_throughput.py`), which is comparable across metrics modes.

Results (burst ladder: opt 6 +42%, 134k → 190k events/s; async: 50 kHz p50 −31% to −66% under 0–100 µs delay, but most pairs skipped in burst) are in [results/final_rerun_summary.md](results/final_rerun_summary.md) and [FINAL_REPORT.md](FINAL_REPORT.md).

Example:

    EVENTS=20000 WINDOW=4096 RATES="50000 0" BOOKS=tree TCP_NODELAY=1 FEED_MODE=decoupled \
      OPT_METRICS=buffered OPT_PARSE=optimized OPT_ASYNC=1 ./scripts/run_sweep.sh

### 7b. Multiple pairs in flight (`OPT_INFLIGHT=N`, client flag `--max-inflight N`, 1..1024, default 1)

- Applies only with `OPT_ASYNC=1`; N=1 behaves exactly as before.
- Each pair gets one of N fixed slots, and replies are matched to their slot by order id.
- A signal is skipped (`orders_skipped`) only when all N slots are busy.
- The setting is recorded in `run_config` and in the SUMMARY fields `max_inflight` and `max_inflight_seen`.
- Results are in `results/final_rerun_summary.md` and FINAL_REPORT §6.7b.
- Backups are in `archive/backup_before_inflight/`.

## Round 3 (2026-12-06): techniques from Bilokon & Gunduz (2023)

| Flag | Values (default first) | What it does |
|---|---|---|
| `OPT_ROLLING` (`--rolling`) | optimized \| baseline \| array \| unrolled | `array`: the O(window) recomputation over a fixed contiguous ring. `unrolled`: the same with 4 accumulators. |
| `OPT_WARM` (`--warm`) | off \| on | Cache warming: build a dummy pair and parse canned replies on every non-trading event (needs `--orders optimized`) |
| `OPT_IDLE` (`--idle`) | block \| spin | Busy-poll the feed socket while idle (needs `--parse optimized`, single pipeline) |

These settings are recorded in `run_config.txt` (`optimized_warm`, `optimized_idle`) and in SUMMARY (`warm`, `idle`, `warm_calls`).

Results are in `results/final_rerun_summary.md` (Round 3) and FINAL_REPORT §6.8:
- unrolled: 3.9× faster than deque, but 42× slower than O(1)
- cache warming: no effect
- busy-polling: completion p50 28 → 21 µs at 50 kHz, fill race 83.8% → 88.0%

Backups are in `archive/backup_before_warm/`.
