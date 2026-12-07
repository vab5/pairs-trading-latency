# Profiling summary (2026-12-06, Apple M2 Pro, macOS 15.6)

## Question

Where does each process spend its time in a long burst run, and what is left to optimize after optimizations 1 (incremental rolling z-score) and 2 (single-buffer order building)?

## Method

- Tool: macOS `sample` (no sudo), 5 s at a 1 ms interval, attached about 1 s after the clients started. That gives about 3,900-4,300 stack samples per thread. The three processes (baseline client, optimized client, mock_exchange) were sampled at the same time.
- Workload: burst feed (rate 0), 1,000,000 events, window 4,096, tree book. The feed process was not sampled.
- Three runs. Every run wrote equivalent=true (identical signals and z-scores on all 1,000,000 events).
  - `profile_run`: the current default. Opts 1+2 are on in the optimized client, TCP_NODELAY=1, single pipeline.
  - `baseline_original`: the original configuration. Both clients are all-baseline, TCP_NODELAY=0.
  - `profile_disruptor_spin`: the same as the default, but the optimized client uses the Disruptor pipeline with busy-spin.
- Raw call trees: `results/profiling/<run>_<process>.sample.txt`. Run folders: `results/profile_run`, `results/baseline_original`, `results/profile_disruptor_spin`.
- Classification: for every sampled stack (its self time), a stack is put in a syscall bucket if its leaf frame is a syscall (recv, send, write). Otherwise it goes by the first named frame below `main` (or below `serve_client` in the exchange). Code the compiler inlined into `main` has no symbol of its own, so it shows up as "own code inlined into main". That includes the rolling-window loop, the signal logic and, in the Disruptor build, the ring-buffer wait loop.

## Headline numbers (share of samples on the client's main thread)

| Where the time goes | Baseline client (default run) | Optimized client (default run) | Original config (baseline client) | Disruptor+spin: strategy thread | Disruptor+spin: network thread |
|---|---:|---:|---:|---:|---:|
| Rolling-window loop and signal logic (inlined into main) | 46.8% | 0.2% | 38.5% | (55.4%, mostly ring-buffer spin, see below) | - |
| Per-event metrics CSV (ostream formatting + csv_number + write()) | 31.1% | 29.0% | 33.8% | 28.5% | - |
| Blocked in / copying from recv() | 9.3% | 61.2% | 16.9% | 13.0% | 90.4% |
| Market-message parsing (split/stoll/stod + line buffer) | 8.2% | 7.4% | 7.3% | 0.0% | 9.6% |
| send() for orders | 2.1% | 0.7% | 1.0% | 1.1% | - |
| Clock reads | 1.0% | 0.4% | 0.9% | 0.9% | - |

The baseline client's ostream bucket also includes its ostringstream order building. That is at most about 2.5 points: 31,122 signals × about 12 µs order path, over the 14.8 s run.

## What it says

1. **The baseline's cost is the rolling window.** Recomputing mean and variance over 4,096 samples per event takes about 40-47% of the baseline client's time. In the optimized client the same work is about 0.2% (`decision_us` p50 falls from 6.9 µs to 0.04 µs). That matches optimization 1 being the big throughput win.
2. **After optimization 1, the biggest CPU cost in the optimized client is its own instrumentation.** Writing one metrics CSV row per event takes about 29% of all samples. That's about three-quarters of the time it isn't waiting:
   - ostream `operator<<` for about 20 fields, with `snprintf`/`__dtoa` for every double
   - `csv_number`
   - a `write()` flush
   Parsing the market message with `split()` + `stoll`/`stod` (string allocations) is the next biggest, at about 7%. The strategy maths itself is now negligible.
3. **In long burst runs the optimized client mostly waits.** 61% of its samples are blocked in `recv()`. The feed sends every event to both clients in one loop, so once the baseline client's socket buffer is full, the feed blocks. Over 1,000,000 events, the feed (67.6k events/s) and both clients (65.6k and 67.6k events/s) end up at almost the same speed. So throughput in long burst runs is set by the slowest client and is not an independent measure of the optimized client. The 20,000-event sweeps are much less affected because most of the events fit in the socket buffers. Treat burst events/s as a lower bound for the optimized client.
4. **The exchange is idle.** Both exchange connection threads spend about 94-97% of their time blocked in `recv()` and about 1.5-3% in `send()`. Parsing and reply formatting take about 1-2%. `Exchange::match` shows up in at most 1 sample out of about 3,900. The accept thread is 100% idle. The exchange is not a bottleneck in end-to-end runs. Its capacity is measured separately in the exchange load test (EXCHANGE_LOAD_EXPERIMENT.md).
5. **Disruptor + spin moves the parsing onto the network thread.** That thread spends about 90% of its time in `recv()` and about 10% parsing. The strategy thread no longer parses, but about 55% of its samples are in code inlined into `main`. With the rolling window costing about 0.2% in the single-thread build, that 55% is almost all the busy-spin wait in `SpscRing::consume`. That's CPU burned waiting, not useful work. The metrics CSV is still about 28% of the strategy thread.
6. **TCP_NODELAY in the original configuration:** with TCP_NODELAY=0 the baseline client spends more time in `recv()` (16.9% vs 9.3%) and in `write()` for the metrics file (12.8% vs 8.2%). The client's work mix is otherwise the same. Nagle's effect is on waiting, not on CPU.

## Suggested next optimizations (from the profile)

- Make metrics logging cheap, or optional for throughput runs: keep rows in a preallocated array and write them at the end, or write numbers with `std::to_chars` into one buffer instead of ostream. Expected to free up to about 29% of the optimized client's busy time.
- Parse market messages without allocating, using `std::from_chars` on `string_view`s instead of `split()` + `stoll`/`stod`. About 7% of the optimized client, and the same in the exchange's order parsing.
- For throughput experiments, give each client its own feed, or a non-blocking feed, so one slow client does not throttle the other.

## Per-process tables

### Default config (opts 1+2 on, TCP_NODELAY=1, single pipeline) — `profile_run`

**baseline client** (3883 samples)

| Share | Category |
|---:|---|
| 46.8% | own code inlined into main (rolling window, signal logic, loop) |
| 13.0% | ostream formatting (metrics CSV; baseline also order text) |
| 9.9% | metrics CSV formatting |
| 9.3% | recv() syscall (blocked waiting for data, or copying it) |
| 8.2% | write() syscall (metrics CSV file flush) |
| 5.7% | market-message parsing (split/stoll/stod) |
| 2.1% | send() syscall |
| 1.5% | LineReader buffer handling (substr/erase/memmove) |
| 1.0% | clock reads |
| 1.0% | text parsing: split() |

Top self frames: main 46.8%; __recvfrom 9.3%; __write_nocancel 8.2%; __vfprintf 3.4%; __dtoa 2.4%; __sendto 2.1%

**optimized client** (3937 samples)

| Share | Category |
|---:|---|
| 61.2% | recv() syscall (blocked waiting for data, or copying it) |
| 13.5% | ostream formatting (metrics CSV; baseline also order text) |
| 8.3% | metrics CSV formatting |
| 7.2% | write() syscall (metrics CSV file flush) |
| 6.0% | market-message parsing (split/stoll/stod) |
| 1.4% | LineReader buffer handling (substr/erase/memmove) |
| 0.7% | send() syscall |

Top self frames: __recvfrom 61.2%; __write_nocancel 7.2%; __vfprintf 3.6%; _platform_memmove 1.7%; __dtoa 1.7%; std::__pad_and_output<char>(std::ostreambuf_iterator<char>, char const*, char co 1.4%

- mock_exchange, accept thread: 3926 samples, 100% idle in accept().

**mock_exchange, connection thread 1** (3926 samples)

| Share | Category |
|---:|---|
| 95.4% | recv() syscall (blocked waiting for data, or copying it) |
| 2.5% | send() syscall |
| 0.7% | ostringstream FILL/DONE reply formatting |
| 0.6% | text parsing: split() |

Top self frames: __recvfrom 95.4%; __sendto 2.5%; std::basic_string<char>::push_back(char) 0.2%; tiny_malloc_from_free_list 0.2%; tiny_free_no_lock 0.1%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.1%

**mock_exchange, connection thread 2** (3926 samples)

| Share | Category |
|---:|---|
| 94.7% | recv() syscall (blocked waiting for data, or copying it) |
| 2.9% | send() syscall |
| 0.9% | ostringstream FILL/DONE reply formatting |
| 0.6% | text parsing: split() |

Top self frames: __recvfrom 94.7%; __sendto 2.9%; DYLD-STUB$$std::basic_string<char>::push_back(char) 0.1%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.1%; std::basic_streambuf<char>::xsputn(char const*, long) 0.1%; _platform_memmove 0.1%

### Original config (all baseline, TCP_NODELAY=0) — `baseline_original`

**baseline client** (3911 samples)

| Share | Category |
|---:|---|
| 38.5% | own code inlined into main (rolling window, signal logic, loop) |
| 16.9% | recv() syscall (blocked waiting for data, or copying it) |
| 12.8% | write() syscall (metrics CSV file flush) |
| 12.3% | ostringstream FILL/DONE reply formatting |
| 8.7% | metrics CSV formatting |
| 4.8% | market-message parsing (split/stoll/stod) |
| 1.5% | LineReader buffer handling (substr/erase/memmove) |
| 1.0% | send() syscall |
| 1.0% | text parsing: split() |
| 0.9% | clock reads |

Top self frames: main 38.5%; __recvfrom 16.9%; __write_nocancel 12.8%; __vfprintf 3.2%; __dtoa 2.0%; _platform_memmove 1.5%

**optimized client** (3906 samples)

| Share | Category |
|---:|---|
| 40.0% | own code inlined into main (rolling window, signal logic, loop) |
| 17.3% | recv() syscall (blocked waiting for data, or copying it) |
| 12.3% | write() syscall (metrics CSV file flush) |
| 12.1% | ostringstream FILL/DONE reply formatting |
| 7.7% | metrics CSV formatting |
| 4.9% | market-message parsing (split/stoll/stod) |
| 1.4% | LineReader buffer handling (substr/erase/memmove) |
| 1.2% | text parsing: split() |
| 1.1% | send() syscall |
| 0.6% | clock reads |

Top self frames: main 40.0%; __recvfrom 17.3%; __write_nocancel 12.3%; __vfprintf 2.7%; __dtoa 2.0%; _platform_memmove 1.7%

- mock_exchange, accept thread: 3924 samples, 100% idle in accept().

**mock_exchange, connection thread 1** (3924 samples)

| Share | Category |
|---:|---|
| 96.8% | recv() syscall (blocked waiting for data, or copying it) |
| 1.4% | send() syscall |
| 0.7% | ostringstream FILL/DONE reply formatting |

Top self frames: __recvfrom 96.8%; __sendto 1.4%; _platform_memmove 0.2%; tiny_free_no_lock 0.1%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.1%; std::locale::use_facet(std::locale::id&) const 0.1%

**mock_exchange, connection thread 2** (3924 samples)

| Share | Category |
|---:|---|
| 96.2% | recv() syscall (blocked waiting for data, or copying it) |
| 1.4% | send() syscall |
| 0.9% | text parsing: split() |
| 0.9% | ostringstream FILL/DONE reply formatting |

Top self frames: __recvfrom 96.2%; __sendto 1.4%; std::basic_string<char>::push_back(char) 0.2%; _platform_memmove 0.2%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.2%; tiny_malloc_from_free_list 0.2%

### Disruptor + spin (opts 1+2 on, TCP_NODELAY=1) — `profile_disruptor_spin`

**baseline client** (4275 samples)

| Share | Category |
|---:|---|
| 48.7% | own code inlined into main (rolling window, signal logic, loop) |
| 14.1% | ostringstream FILL/DONE reply formatting |
| 10.5% | recv() syscall (blocked waiting for data, or copying it) |
| 10.0% | metrics CSV formatting |
| 5.5% | write() syscall (metrics CSV file flush) |
| 5.1% | market-message parsing (split/stoll/stod) |
| 1.9% | send() syscall |
| 1.4% | LineReader buffer handling (substr/erase/memmove) |
| 0.9% | text parsing: split() |
| 0.7% | clock reads |

Top self frames: main 48.7%; __recvfrom 10.5%; __write_nocancel 5.5%; __vfprintf 3.3%; __dtoa 2.5%; _platform_memmove 2.4%

**optimized client — strategy thread** (4229 samples)

| Share | Category |
|---:|---|
| 55.4% | own code inlined into main (rolling window, signal logic, loop) |
| 13.4% | ostringstream FILL/DONE reply formatting |
| 13.0% | recv() syscall (blocked waiting for data, or copying it) |
| 9.1% | metrics CSV formatting |
| 6.0% | write() syscall (metrics CSV file flush) |
| 1.1% | send() syscall |
| 0.9% | clock reads |

Top self frames: main 55.4%; __recvfrom 13.0%; __write_nocancel 6.0%; __vfprintf 3.3%; __dtoa 2.5%; std::__pad_and_output<char>(std::ostreambuf_iterator<char>, char const*, char co 1.3%

**optimized client — network (receiver) thread** (4229 samples)

| Share | Category |
|---:|---|
| 90.4% | recv() syscall (blocked waiting for data, or copying it) |
| 7.0% | market-message parsing (split/stoll/stod) |
| 2.6% | LineReader buffer handling (substr/erase/memmove) |

Top self frames: __recvfrom 90.4%; tiny_free_no_lock 0.7%; _platform_memmove 0.7%; tiny_malloc_should_clear 0.6%; tiny_malloc_from_free_list 0.5%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.5%

- mock_exchange, accept thread: 4347 samples, 100% idle in accept().

**mock_exchange, connection thread 1** (4347 samples)

| Share | Category |
|---:|---|
| 94.1% | recv() syscall (blocked waiting for data, or copying it) |
| 3.0% | send() syscall |
| 1.1% | ostringstream FILL/DONE reply formatting |
| 0.8% | text parsing: split() |

Top self frames: __recvfrom 94.1%; __sendto 3.0%; std::basic_string<char>::push_back(char) 0.2%; _platform_memmove 0.2%; tiny_malloc_from_free_list 0.1%; std::getline<char>(std::basic_istream<char>&, std::basic_string<char>&, char) 0.1%

**mock_exchange, connection thread 2** (4347 samples)

| Share | Category |
|---:|---|
| 93.3% | recv() syscall (blocked waiting for data, or copying it) |
| 3.9% | send() syscall |
| 1.0% | ostringstream FILL/DONE reply formatting |
| 0.8% | text parsing: split() |

Top self frames: __recvfrom 93.3%; __sendto 3.9%; std::basic_string<char>::push_back(char) 0.2%; strtoll_l 0.2%; _platform_memmove 0.1%; __vfprintf 0.1%


## Limits

- Sampling, not tracing: 5 s windows and about 4,000 samples per thread. Shares under about 1% are noise.
- The binaries are built with `-O2` and no debug info. Inlined functions are not separated: the rolling-window loop, the signal logic and the ring-buffer spin all appear as `main`.
- `recv()` time mixes waiting with copying data. On loopback almost all of it is waiting.
- Sampling itself slows each process slightly. The comparisons between processes and runs are more reliable than the absolute percentages.

## All optimizations on (round 2, 2026-12-06)

### Setup

The method is the same as above: macOS `sample` for 5 s at 1 ms, attached about 1 s after the clients start, with the baseline client, the optimized client and the exchange sampled at the same time. The workload is a burst feed of 1,000,000 events with window 4096 and the tree book. Settings: TCP_NODELAY=1, decoupled feed (`FEED_MODE=decoupled`), direct loopback (no proxy).

The optimized client has optimizations 1, 2, 6 and 7 on: `OPT_METRICS=buffered OPT_PARSE=optimized OPT_ASYNC=1 OPT_INFLIGHT=1`. There are two runs:

| Run | Pipeline | Optimized events/s (loop) | Baseline events/s | Deferred metrics write | Pairs skipped (async) | equivalent |
|---|---|---:|---:|---:|---:|---|
| `profile_allon` | single | 234,756 | 63,901 | 1,682 ms | 2,867 of 31,122 (9.2%) | true |
| `profile_allon_disruptor_spin` | Disruptor, busy-spin | 240,906 | 62,443 | 1,623 ms | 4,780 of 31,122 (15.4%) | true |

- Run folders: `results/profile_allon`, `results/profile_allon_disruptor_spin`.
- Raw call trees: `results/profiling/profile_allon*_<process>.sample.txt`.
- Log: `results/round2_logs/profile2.log`.

Signals and z-scores match on all 1,000,000 events. The fill-quantity mismatches equal the skipped pairs exactly. Async allows one pair in flight, so signals that fire during a round trip are logged but not traded. Even on direct loopback with no proxy, 9–15% of pairs are skipped in burst.

### Reading the sample window: two phases

With buffered metrics, the optimized client does the 1,000,000-event loop in about 4.3 s. It then writes the whole CSV and computes the summary percentiles, which takes about 1.7 s. The 5 s sample window covers about 3.3 s of the loop and all of the deferred write. The table below separates the two phases. Post-loop frames are identified by their callees: `snprintf`/`__dtoa`, `fwrite`/`write()`, `CsvBuffer`, `string::append` and `nth_element` partitioning.

**Optimized client, single pipeline (4,125 samples on the main thread)**

| Phase | Where the time goes | Share of all samples | Share of loop samples |
|---|---|---:|---:|
| loop | waiting in / copying from `recv()` (market data) | 47.1% | 77.3% |
| loop | waiting in `poll()` (feed + exchange sockets, async mode) | 6.2% | 10.1% |
| loop | market parsing (`parse_market_view`, `from_chars`) | 2.5% | 4.1% |
| loop | `send()` for orders | 1.8% | 2.9% |
| loop | own code inlined in `main` (strategy maths, signal, loop) | 1.6% | 2.5% |
| loop | clock reads | 1.2% | 2.0% |
| post-loop | formatting doubles with `%.10g` (`snprintf` → `__dtoa`) | 15.5% | |
| post-loop | file write (`fwrite` + `write()`) | 10.8% | |
| post-loop | building the CSV string (`append`/`push_back`) | 5.2% | |
| post-loop | percentile summary (`nth_element`) | 4.1% | |
| post-loop | formatting integers (`to_chars`) | 3.4% | |
| | **post-loop total** | **39.1%** (about 1.6 s, matching `deferred_metrics_write_ms`=1,682) | |

**Disruptor + busy-spin**

- **Strategy thread (3,928 samples).** In the loop, 45% is code inlined in `main`, almost all of it the busy-spin on the ring. Another 49% is `recv()`, from the async exchange socket. The post-loop share is the same as the single pipeline (40.8%).
- **Network thread (2,314 samples; it exits when the loop ends).** 92% `recv()`, 7% parsing.
- **Throughput** is within 3% of the single pipeline.

**Baseline client:** unchanged from the earlier profile.
- 45–46% rolling window
- 24% ostream metrics formatting
- 13–16% `recv()`
- 5–6% `split`/`stoll`/`stod` parsing
- 5% `write()`

**Exchange:**
- Connection threads spend 88–95% in `recv()` and 3–8% in `send()`.
- Parsing and formatting take about 2–3%.
- `Exchange::match` shows up in at most 2 samples in about 3,900.
- The accept thread is 100% idle.

### What is left

1. **During the loop the optimized client is mostly idle.** It spends 87% of loop samples waiting for data, and only about 13% doing work (parsing 4%, send 3%, strategy 2.5%, clocks 2%). Before optimizations 6 and 7 it spent about 37% on metrics and parsing; both are gone from the hot path.
   - At about 235k events/s the client keeps up with what arrives, so the per-event limit is now upstream. Candidates are the feed's sender thread and the loopback TCP path.
   - The feed process was not sampled, so this is an inference from the client's idle share and not a measured feed profile.
2. **The largest CPU cost left in the client is the deferred metrics dump: 1.7 s for 1,000,000 rows.** That is about 28% of the optimized client's wall time (4.3 s loop + 1.7 s write).
   - Within the dump, the biggest part is formatting doubles with `%.10g` (about 40% of it). Next come file writes (28%), string building (13%), percentiles (10%) and integers (9%).
   - It does not touch per-event latency, because it runs after the last event. But it is the next target:
     - a faster shortest-round-trip double formatter (Ryu-style, or `std::to_chars` once the toolchain supports it)
     - or a binary metrics file converted offline
     - or computing percentiles from histograms
3. **The exchange is still idle and matching is still negligible.** Optimizing the exchange would not pay off end to end.
4. **The Disruptor buys nothing at this point.** The client already waits 87% of the time, so moving the network work to another thread only adds a spinning core. Its effect on throughput is within noise.
