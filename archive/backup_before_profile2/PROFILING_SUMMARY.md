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
