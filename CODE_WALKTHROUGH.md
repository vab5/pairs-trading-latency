# Code walkthrough: the C++ pairs-trading system

All snippets are copied from the current code on your Mac (`src/`, `include/project.hpp`), as of 2026-12-07. Line numbers are `file:line`. Long snippets are trimmed with `...`.

---

## 0. The big picture: 4 processes on one machine

```
                 MARKET|seq|emit_ns|a|b               ORDER|... (2 legs)
 market_feed ───────────────────────────► strategy_client (baseline) ───────► mock_exchange
   (1 proc)  ───────────────────────────► strategy_client (optimized) ──────►   (1 proc)
                                                          ◄────── FILL|... / DONE|...
```

- **Four separate programs** run at once: `market_feed`, `mock_exchange`, and two copies of `strategy_client` (one started with `--mode baseline`, one with `--mode optimized`). `scripts/run_local.sh` launches them all in the background with `&`.
- **They talk only over TCP on loopback (127.0.0.1).** Nothing is shared in memory between processes. Each client opens **two** sockets: one to the feed (port 7410) and one to the exchange (port 7420).
- **One clock for everyone.** Every timestamp is `steady_clock` (a monotonic clock). Because all processes are on the same machine, they read the same clock, so the client can subtract the feed's timestamp from its own. That is the only reason cross-process latency numbers make sense here.
- **They share CPU cores.** The two clients, the feed and the exchange (plus any extra threads) all compete for the Mac's cores. That's why busy-spinning threads can hurt other processes.

### TCP helpers (`include/project.hpp`)

```cpp
// include/project.hpp:255
inline int listen_tcp(int port, int backlog = 32,
                      const std::string& bind_address = "127.0.0.1") {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ...
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    ...
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) { ... }
    if (::listen(fd, backlog) < 0) { ... }
    return fd;
}

// include/project.hpp:285
inline int connect_tcp(const std::string& host, int port, int attempts = 40) {
    for (int attempt = 0; attempt < attempts; ++attempt) {
        ...
            if (::connect(fd, item->ai_addr, item->ai_addrlen) == 0) {
                maybe_set_nodelay(fd);
                connected = fd;
                break;
            }
        ...
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
```

**What it means.** The feed and exchange are *servers*: they `socket → bind → listen`, then `accept` connections. The strategy clients are *clients*: they `connect`. `connect_tcp` retries 40 times, 100 ms apart, so it doesn't matter if a client starts a moment before the server is ready. `SO_REUSEADDR` lets you rerun immediately without "address already in use".

### TCP_NODELAY (optimization 4)

```cpp
// include/project.hpp:244
inline void maybe_set_nodelay(int fd) {
    static const bool enabled = [] {
        const char* value = std::getenv("PENG_TCP_NODELAY");
        return value != nullptr && std::string(value) == "1";
    }();
    if (enabled && fd >= 0) {
        int flag = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &flag, sizeof(flag));
    }
}
```

**What it means.** By default TCP uses **Nagle's algorithm**: if you send a small packet while an earlier one is still un-acknowledged, the kernel holds the new bytes back to batch them. Combined with *delayed ACKs* on the other side, a tiny message (like the second order leg, or `DONE` right after `FILL`) can sit waiting for tens of milliseconds. Setting `TCP_NODELAY` turns Nagle off so every `send()` goes out immediately. It is read once from the env var `PENG_TCP_NODELAY` (set by `TCP_NODELAY=1` in `run_local.sh`) and applied on **every** socket, both on `connect` (clients) and right after `accept` (feed, exchange). Trade-off you measured: much lower latency, but more, smaller packets → lower burst throughput.

### Line-based reading (`LineReader`)

```cpp
// include/project.hpp:109  (baseline reader)
bool read_line(std::string& line) {
    compact();
    for (;;) {
        const auto newline = pending_.find('\n');
        if (newline != std::string::npos) {
            line = pending_.substr(0, newline);   // new string per line
            pending_.erase(0, newline + 1);       // shifts the whole buffer
            ...
            return true;
        }
        char buffer[4096];
        const ssize_t count = ::recv(fd_, buffer, sizeof(buffer), 0);
        ...
        pending_.append(buffer, static_cast<std::size_t>(count));
    }
}

// include/project.hpp:145  (optimized: no copy, no erase)
bool pop_line_view(std::string_view& line) {
    const auto newline = pending_.find('\n', head_);
    ...
    line = std::string_view(pending_.data() + head_, size);
    head_ = newline + 1;      // just move an index forward
    return true;
}
```

**What it means.** TCP is a byte stream, not messages, so every program needs to cut the stream at `\n`. The baseline reader allocates a new `std::string` per line and `erase`s the front of the buffer (a memmove). The optimized version returns a `string_view` (a pointer + length into the existing buffer) and just advances `head_`; it only compacts the buffer occasionally. Same bytes, far fewer allocations.

---

## 1. Wire formats (text, `|`-separated, one per line)

| From → To | Message | Built at |
|---|---|---|
| client → feed/exchange | `HELLO|<id>|<mode>` → reply `READY|...` | `strategy_client.cpp:814` |
| feed → client | `MARKET|seq|emit_ns|a_mid|b_mid` | `market_feed.cpp:279` |
| feed → client | `END|<event_count>` | `market_feed.cpp:316/331` |
| client → exchange | `ORDER|client|order_id|seq|feed_emit_ns|strategy_receive_ns|strategy_start_ns|order_create_ns|order_send_ns|symbol|side|limit|qty|z` (14 fields) | `strategy_client.cpp:152` |
| exchange → client | `FILL|order_id|seq|symbol|side|qty|price|exch_receive_ns|match_ns` | `mock_exchange.cpp:376` |
| exchange → client | `DONE|order_id|filled|remaining|exch_receive_ns|match_ns` | `mock_exchange.cpp:385` |
| fill race only | client → feed `ACK|seq`; feed → exchange `RESET|seq|depth`, reply `RESET_DONE|seq` | `strategy_client.cpp:1508`, `market_feed.cpp:264` |

```cpp
// src/market_feed.cpp:275
const long long emit_ns = peng::monotonic_ns();
const auto [a_mid, b_mid] = prices_for_event(seq, seed);
std::ostringstream event;
event.precision(10);
event << "MARKET|" << seq << '|' << emit_ns << '|' << a_mid << '|' << b_mid;
```

**What it means.** Timestamps *travel inside the messages*. The feed stamps `emit_ns`, the client copies it (and its own stamps) into every ORDER, and the exchange echoes its own receive/match times back in FILL/DONE. So when DONE arrives, the client has every timestamp along the path and can compute each stage's delay. The order id is `<client>-<seq>-<symbol>-<leg>`, e.g. `optimized-42-ALPHA-0`, which is how replies are matched to legs.

---

## 2. Market feed (`src/market_feed.cpp`)

### Deterministic price generator

```cpp
// src/market_feed.cpp:100
std::pair<double, double> prices_for_event(long long seq, long long seed) {
    const long long phase = (seq + seed) % 64;
    const double common = static_cast<double>((seq * 7 + seed) % 31) * 0.25;
    const double noise = static_cast<double>((seq * 17 + seed * 3) % 13 - 6) * 0.3;
    double shock = 0.0;
    if (phase == 24) {
        shock = 8.0;
    } else if (phase == 48) {
        shock = -8.0;
    }
    const double b_mid = 5000.0 + common;
    const double a_mid = 10000.0 + common + noise + shock;
    return {a_mid, b_mid};
}
```

**What it means.** No randomness at all: prices are a pure function of `seq` and `seed`, so every run (and both clients) see exactly the same numbers. That makes baseline vs optimized directly comparable, and lets you check the z-scores match.
- `common` moves **both** ALPHA and BETA together (it cancels out of the spread A − B).
- `noise` (−1.8 … +1.8) only moves ALPHA, so the spread wiggles.
- Every 64 events there is a `+8` shock (phase 24) and a `−8` shock (phase 48) to ALPHA only. Those big spread jumps are what push |z| past the entry threshold and create trade signals at a predictable rate.

### Accepting clients

```cpp
// src/market_feed.cpp:172
while (static_cast<int>(subscribers.size()) < client_count) {
    const int fd = ::accept(server, reinterpret_cast<sockaddr*>(&peer), &peer_size);
    peng::maybe_set_nodelay(fd);
    ...
    const auto fields = peng::split(hello, '|');   // expects HELLO|id|mode
    ...
    subscribers.push_back({fd, id, std::make_unique<peng::LineReader>(fd)});
    peng::send_line(fd, "READY|" + std::to_string(subscribers.size()));
}
```

The feed waits until **both** clients (`--clients 2`) have said HELLO before it emits anything, so both start from event 0.

### Main loop: coupled mode (default)

```cpp
// src/market_feed.cpp:262
for (long long seq = 0; seq < event_count; ++seq) {
    ...
    const long long emit_ns = peng::monotonic_ns();
    ... build "MARKET|..." ...
    // Rotate the first recipient to avoid always favoring the same client.
    for (std::size_t offset = 0; !decoupled && offset < subscribers.size(); ++offset) {
        const std::size_t i = (static_cast<std::size_t>(seq) + offset) % subscribers.size();
        if (!peng::send_line(subscribers[i].fd, event.str())) { ... }
    }
    ...
    if (rate_hz > 0.0) {
        std::this_thread::sleep_until(start + interval * (seq + 1));
    }
}
```

**What it means.** One thread does everything: make the event, then `send()` it to client 0 and client 1 in turn (the first recipient alternates each event so nobody always gets it first). Pacing: with `--rate-hz 50000` it sleeps until the next 20 µs slot (`sleep_until` against the start time, so drift doesn't accumulate); with rate 0 ("burst") it goes as fast as possible.

**The coupling problem.** `send()` blocks when a socket's kernel buffer is full. If the baseline client is slow and its buffer fills, the feed thread is stuck inside `send()` to baseline and **can't send to the optimized client either**. So in burst mode the fast client is dragged down to the slow client's pace. That's why coupled burst throughput for the optimized client is only a lower bound.

### Decoupled mode (`--send-mode decoupled`, `FEED_MODE=decoupled`)

```cpp
// src/market_feed.cpp:281  (generator side)
if (decoupled) {
    std::string text = event.str();
    text.push_back('\n');
    ...
    for (std::size_t offset = 0; offset < subscribers.size(); ++offset) {
        const std::size_t i = (static_cast<std::size_t>(seq) + offset) % subscribers.size();
        queues[i]->push(text.data(), text.size(), false);
    }
}

// src/market_feed.cpp:213  (one sender thread per subscriber)
senders.emplace_back([&, i] {
    SenderQueue& queue = *queues[i];
    const int fd = subscribers[i].fd;
    for (;;) {
        const FeedMessage& message = queue.wait_front();
        ... ::send(fd, message.bytes.data() + sent, message.size - sent, 0) ...
        queue.pop();
        ...
    }
});

// src/market_feed.cpp:206  (queue size)
std::size_t capacity = 1024;
while (capacity < static_cast<std::size_t>(std::min<long long>(event_count + 2, 1LL << 20))) {
    capacity <<= 1;
}
```

**What it means.** The main thread still generates each event **once**: one `seq`, one `emit_ns`, one price pair. It then copies the **identical bytes** into a separate queue for each client. Each client has its own **sender thread** that pops from its queue and calls `send()`. If the baseline client is slow, only *its* sender thread blocks and only *its* queue grows; the optimized client's sender keeps going.

The queue is sized to at least `events + 2` (up to 2^20 ≈ 1M slots), so for normal runs the generator never waits for a slow client. (Above ~1M events it would eventually wait if a client fell a full queue behind.)

> **Correction to the earlier summary.** Decoupled mode does **not** give each client its own independent stream. Both clients get the **same** stream: same events, same prices, same `emit_ns` timestamps, generated at the same pace by one generator thread. What is independent is the **delivery**: each client is sent to by its own thread, so each one reads at its own pace and a slow client can't hold up the other. Also note `emit_ns` is stamped *before* the event goes into the queue, so any time an event sits in a slow client's queue counts toward that client's queue delay, which is the honest thing to measure.

### The SPSC queue inside the feed

```cpp
// src/market_feed.cpp:42
void push(const char* data, std::size_t size, bool end) {
    const long long next = write_.load(std::memory_order_relaxed);
    while (next - read_.load(std::memory_order_acquire) > static_cast<long long>(mask_)) {
        std::this_thread::yield();                 // full: wait
    }
    FeedMessage& slot = slots_[static_cast<std::size_t>(next) & mask_];
    std::memcpy(slot.bytes.data(), data, size);
    ...
    write_.store(next + 1, std::memory_order_release);   // publish
    if (sleeping_.load(std::memory_order_seq_cst)) { ... cv_.notify_one(); }
}

// src/market_feed.cpp:61
const FeedMessage& wait_front() {
    ...
    while (write_.load(std::memory_order_acquire) <= next) {
        if (++spins < 2000)      feed_cpu_relax();            // spin
        else if (spins < 2200)   std::this_thread::yield();   // then yield
        else { ... cv_.wait_for(lock, std::chrono::milliseconds(1)); }  // then sleep
    }
```

**What it means.** Single producer (generator), single consumer (that client's sender). They coordinate with two counters, `write_` and `read_`, each `alignas(64)` so they sit on different cache lines. The idle sender spins a little, then yields, then sleeps on a condition variable, so at low rates it doesn't burn a whole core.

---

## 3. Strategy client (`src/strategy_client.cpp`)

### Startup: two connections, two handshakes

```cpp
// src/strategy_client.cpp:810
const int feed_fd = peng::connect_tcp(host, feed_port);
const int exchange_fd = peng::connect_tcp(host, exchange_port);
peng::LineReader feed_reader(feed_fd);
peng::LineReader exchange_reader(exchange_fd);
if (!peng::send_line(feed_fd, "HELLO|" + id + "|" + mode)) { ... }
if (!peng::send_line(exchange_fd, "HELLO|" + id)) { ... }
```

Each optimization is its own flag (`--rolling`, `--orders`, `--pipeline`, `--wait`, `--metrics-mode`, `--parse`, `--async`, `--max-inflight`, `--warm`, `--idle`); `--mode` only sets the default for `--rolling` and `--orders` (`strategy_client.cpp:722`). That's how you measured each one in isolation.

### The spread and the z-score

```cpp
// src/strategy_client.cpp:1293
// A constant shift leaves the z-score unchanged and avoids subtracting
// large, nearly equal squared means in the rolling variance calculation.
const double spread = a_mid - b_mid - (a_bid - b_bid);
const auto zscore_value = rolling.evaluate_and_add(spread);
```

**What it means.** Pairs trading watches the **spread** between two related prices. Subtracting the constant `(a_bid − b_bid)` = 5000 centers the spread near 0, which keeps `sum_squares/N − mean²` numerically stable (no big nearly-equal numbers cancelling). Shifting by a constant doesn't change z. The z-score is `(spread − mean) / stddev` over the last `window` spreads (default 16): "how many standard deviations away from normal is the spread right now".

### Rolling stats, baseline: O(window) every event

```cpp
// src/strategy_client.cpp:41
std::optional<double> baseline(double value) {
    if (history_.size() < window_) {
        history_.push_back(value);
        return std::nullopt;                 // still warming up
    }
    double sum = 0.0;
    double sum_squares = 0.0;
    for (const double sample : history_) {   // walk the whole deque
        sum += sample;
        sum_squares += sample * sample;
    }
    const double mean = sum / static_cast<double>(window_);
    const double variance = std::max(0.0, sum_squares / static_cast<double>(window_) - mean * mean);
    const double standard_deviation = std::sqrt(variance);
    const double zscore = standard_deviation < 1e-9 ? 0.0 : (value - mean) / standard_deviation;
    history_.pop_front();
    history_.push_back(value);
    return zscore;
}
```

**What it means.** Every event re-adds all `window` values from a `std::deque` (deque storage is chunked, so it's not one contiguous array) and does push/pop. Note the z-score compares the **new** value against the **previous** window, then adds it. The profile showed this loop was ~47% of the baseline client's time.

### Rolling stats, optimized (optimization 1): O(1) running sums

```cpp
// src/strategy_client.cpp:104
std::optional<double> optimized(double value) {
    if (count_ < window_) {
        ring_[count_++] = value;
        sum_ += value;
        sum_squares_ += value * value;
        return std::nullopt;
    }
    const double mean = sum_ / static_cast<double>(window_);
    const double variance = std::max(0.0, sum_squares_ / static_cast<double>(window_) - mean * mean);
    const double standard_deviation = std::sqrt(variance);
    const double zscore = standard_deviation < 1e-9 ? 0.0 : (value - mean) / standard_deviation;

    const double oldest = ring_[next_];
    ring_[next_] = value;                              // overwrite oldest slot
    sum_ += value - oldest;                            // update sums in O(1)
    sum_squares_ += value * value - oldest * oldest;
    next_ = (next_ + 1) % window_;
    return zscore;
}
```

**What it means.** Keep `sum` and `sum_squares` as running totals. When a new value comes in, add it and subtract the one falling out of the window. A fixed `std::vector` used as a **ring buffer** (`next_` wraps around) replaces the deque, so there's no allocation and memory is contiguous. Work per event no longer depends on the window size. Same formula, same order of "evaluate then add", so the signals match the baseline.

### The unrolled variant (`--rolling unrolled`): still O(window), but faster

```cpp
// src/strategy_client.cpp:74
if (unrolled) {
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    double q0 = 0.0, q1 = 0.0, q2 = 0.0, q3 = 0.0;
    std::size_t i = 0;
    for (; i + 4 <= window_; i += 4) {
        const double a = data[i], b = data[i + 1], c = data[i + 2], d = data[i + 3];
        s0 += a; s1 += b; s2 += c; s3 += d;
        q0 += a * a; q1 += b * b; q2 += c * c; q3 += d * d;
    }
    for (; i < window_; ++i) { s0 += data[i]; q0 += data[i] * data[i]; }   // leftovers
    sum = (s0 + s1) + (s2 + s3);
    sum_squares = (q0 + q1) + (q2 + q3);
}
```

**What it means.** A plain sum loop is one long dependency chain: each `sum +=` must wait for the previous add to finish (floating-point add latency is several cycles). With **four independent accumulators**, the CPU can run four adds in parallel (and the compiler can use SIMD). It still touches every element, so it's O(window), but each pass is ~4× faster. You measured decision time 6.88 → 1.75 µs, while the O(1) version is still much faster. Because the addition order changes, results can differ in the last bits of the double (checked to 1e-6).

### Signal logic (entry / exit with re-arming)

```cpp
// src/strategy_client.cpp:1296
std::string signal;
if (!zscore_value) {
    signal = "WARMUP";                                  // window not full yet
} else if (!armed && std::abs(*zscore_value) <= exit_z) {
    armed = true;
    signal = "REARM";                                   // spread back to normal
} else if (armed && *zscore_value <= -entry_z) {
    signal = "BUY_ALPHA_SELL_BETA";                     // spread unusually low
    armed = false;
} else if (armed && *zscore_value >= entry_z) {
    signal = "SELL_ALPHA_BUY_BETA";                     // spread unusually high
    armed = false;
} else {
    signal = "HOLD";
}
```

**What it means.** If the spread (A − B) is unusually **low** (z ≤ −entry), ALPHA is cheap relative to BETA: buy ALPHA, sell BETA. If it's unusually **high**, do the opposite. After a trade the strategy **disarms** and won't trade again until |z| drops back to ≤ exit_z (default entry 2.5, exit 1.0). This hysteresis stops it firing on every event while the spread stays stretched. For the fill race, `--force-signal` overrides this so every event (or every event after warm-up) trades (`strategy_client.cpp:1311`).

### Order path, baseline

```cpp
// src/strategy_client.cpp:1398
std::vector<std::tuple<std::string, std::string, long long>> orders;
if (signal == "BUY_ALPHA_SELL_BETA") {
    orders.emplace_back("ALPHA", "BUY", a_ask + tick);
    orders.emplace_back("BETA", "SELL", b_bid - tick);
} ...
for (const auto& [symbol, side, limit_price] : orders) {
    const std::string order_id = id + "-" + std::to_string(seq) + "-" +
                                 symbol + "-" + std::to_string(leg++);
    latest_order_send_ns = send_order(exchange_fd, id, order_id, ...);   // ostringstream + send()
    ...
}
const auto results = read_order_results(exchange_reader, order_ids);   // blocks until both DONE
```

**What it means.** Two legs, each priced one tick through the book (buy at ask+1, sell at bid−1) so they cross and fill immediately. Each leg: build a string with `ostringstream`, allocate an order id string, one `send()` per leg. Then **block** reading replies, parsing with `split()` (vector of strings) into an `unordered_map<string, OrderResult>`. Lots of small heap allocations.

### Order path, optimized (optimization 2)

```cpp
// src/strategy_client.cpp:226  (FastOrderWriter: fixed 1 KB buffer)
void put(long long value) {
    ensure(24);
    const auto result = std::to_chars(buffer_.data() + size_,
                                      buffer_.data() + buffer_.size(), value);
    size_ = static_cast<std::size_t>(result.ptr - buffer_.data());
}

// src/strategy_client.cpp:1355
build_pair(order_writer, fast_legs, seq, feed_emit_ns, strategy_receive_ns,
           strategy_start_ns, order_create_ns, stamp_ns, zscore_field);
orders_send_start_ns = peng::monotonic_ns();
// One send() for both legs instead of one per leg.
if (!send_all(exchange_fd, order_writer.data(), order_writer.size())) { ... }
```

**What it means.** Both legs are written straight into one reusable `std::array<char,1024>` with `std::to_chars` (fast integer → text, no allocation). The order id isn't a separate string: the code remembers where it sits inside the buffer (`id_begin`, `id_size`) and compares replies against that slice. Both legs go out in **one `send()` syscall** instead of two. Replies are parsed with `split_view` into a fixed `std::array<std::string_view,10>` and stored in a 2-slot array (`read_order_results_fast`, line 309). The bytes on the wire are identical, so the exchange can't tell the difference. Your profile showed the `send()` syscall is most of what's left (~4.2 of 5.1 µs).

### Async / in-flight orders (optimization 7, `--async on`, `--max-inflight N`)

```cpp
// src/strategy_client.cpp:1335
if ((signal == "BUY_ALPHA_SELL_BETA" || signal == "SELL_ALPHA_BUY_BETA") &&
    async_orders && inflight_count >= inflight.size()) {
    orders_skipped = 1;            // limit reached: log the signal, don't trade
    ++orders_skipped_total;
} ...
    if (async_orders) {
        // Do not wait: replies are matched up as they arrive.
        ... find a free InflightPair slot ...
        slot->active = true;
        slot->row = rows.size();
        slot->writer = order_writer;      // keep a copy of the bytes for id matching
        slot->legs = fast_legs;
        ++inflight_count;
        pair_in_flight = true;
        deferred = true;
    } else {
        read_order_results_fast(...);     // synchronous: block here
    }

// src/strategy_client.cpp:1211  (waiting for the next event while orders are out)
while (pair_in_flight && !feed_eof && !feed_reader.has_line()) {
    pollfd fds[2] = {{feed_fd, POLLIN, 0}, {exchange_fd, POLLIN, 0}};
    const int ready = ::poll(fds, 2, -1);
    ...
    if (fds[1].revents != 0) { exchange_reader.recv_some(true); process_exchange_buffer(); }
    if (fds[0].revents != 0 && feed_reader.recv_some(true) == 0) { feed_eof = true; }
}
```

**What it means.** Synchronous mode sends a pair and then sits idle until both DONEs come back, so market data piles up during every round trip (that's the burst collapse you saw under Toxiproxy delay). In async mode the client sends and **moves on to the next market event**. Up to N pairs can be outstanding, each in its own `InflightPair` slot. When there's no market data to process, it uses `poll()` on **both** sockets, so a FILL/DONE is stamped the moment it arrives rather than after the next market event. If all slots are busy, a new signal is still computed and logged but its orders are skipped (`orders_skipped`). The metrics row for that event is finished later in `complete_pair` (line 1003), and rows are only flushed to the CSV once all older pairs are done, so the CSV stays in order.

### Disruptor pipeline (optimization 5, `--pipeline disruptor`)

```cpp
// src/strategy_client.cpp:396
void publish(const T& value) {                         // network thread
    const long long next = write_local_;
    int spins = 0;
    while (next - read_cache_ >= static_cast<long long>(Capacity)) {   // full?
        read_cache_ = read_seq_.value.load(std::memory_order_acquire);
        backoff(spins);
    }
    slots_[static_cast<std::size_t>(next) & (Capacity - 1)] = value;
    write_local_ = next + 1;
    write_seq_.value.store(write_local_, std::memory_order_release);
}

// src/strategy_client.cpp:454
static void backoff(int& spins) {
    if (busy_spin || ++spins < 256) {
        cpu_relax();                   // PAUSE / ARM "yield" instruction
    } else {
        std::this_thread::yield();     // give the core to someone else
    }
}

// src/strategy_client.cpp:462
struct alignas(64) PaddedSequence { std::atomic<long long> value{0}; };
PaddedSequence write_seq_;  // written by producer
PaddedSequence read_seq_;   // written by consumer
alignas(64) long long write_local_ = 0;  long long read_cache_ = 0;   // producer-only
alignas(64) long long read_local_ = 0;   long long write_cache_ = 0;  // consumer-only
alignas(64) std::array<T, Capacity> slots_{};                          // 65,536 slots
```

```cpp
// src/strategy_client.cpp:865  (the receiver thread)
receiver = std::thread([&feed_reader, &ring, &receiver_error, fast_parse] {
    ...
    while (feed_reader.read_line_view(view)) {
        ...
        if (!parse_market_view(view, event)) break;
        ring->publish(event);
    }
    ...
    MarketEvent end; end.end = true; ring->publish(end);
});
```

**What it means.** Normally one thread does recv → parse → strategy → orders. With the Disruptor, a **receiver thread** does recv + parse and drops a `MarketEvent` struct into a preallocated ring; the **strategy thread** takes them out in order. There are no locks: just two counters. Ideas worth saying out loud:
- **Power-of-two capacity**, so `seq & (Capacity-1)` replaces a slow `%`.
- **`release`/`acquire`** ordering: the producer writes the slot, *then* publishes the counter with `release`; the consumer reads the counter with `acquire`, so it's guaranteed to see the slot's contents.
- **Cache-line padding (`alignas(64)`)** so the two counters don't sit on the same cache line (false sharing: two cores fighting over one line even though they write different variables).
- **Cached counters** (`read_cache_`, `write_cache_`): each side only re-reads the other's counter when it looks full/empty, so it rarely touches the shared line.
- **Waiting.** `--wait yield` (default): spin with a CPU pause hint 256 times, then `yield()`. `--wait spin`: never yield, just spin; lowest wake-up latency but burns a core at 100%. On a machine where 4+ processes share cores, that hurts others, which fits your result that the Disruptor didn't add throughput and lost the fill race (yield 41%, spin 62% vs single 80%): the extra handoff between threads costs more than it saves when the strategy work is already tiny.
- `handoff_ns = strategy_start_ns − strategy_receive_ns` (line 1289) measures how long an event sat in the ring.

---

## 4. Mock exchange (`src/mock_exchange.cpp`)

### One thread per connection, one shared mutex

```cpp
// src/mock_exchange.cpp:431
for (;;) {
    const int fd = ::accept(server, reinterpret_cast<sockaddr*>(&peer), &peer_size);
    peng::maybe_set_nodelay(fd);
    ...
    std::thread(serve_client, fd, std::ref(exchange), std::ref(orders),
                std::ref(fills)).detach();
}

// src/mock_exchange.cpp:86
std::vector<Fill> match(const Order& order) {
    std::lock_guard<std::mutex> lock(mutex_);
    ...
```

**What it means.** The exchange's main thread only accepts. Each connection (baseline client, optimized client, and in race mode the feed's "controller" connection) gets its own **detached thread** running `serve_client`. All those threads share **one** `Exchange` object, and `match()` locks **one mutex** for the whole match. So two clients' orders can never be matched at the same time; whichever thread grabs the lock first gets the liquidity. That's the fairness mechanism behind the fill race, and also the scaling limit you found (~107k orders/s, flat beyond 2 connections).

### Handling an order

```cpp
// src/mock_exchange.cpp:362
while (reader.read_line(line)) {
    ...
    const Order order = parse_order(peng::split(line, '|'));
    const long long receive_ns = peng::monotonic_ns();
    const auto fills = exchange.match(order);
    const long long match_ns = peng::monotonic_ns();
    for (const auto& fill : fills) {
        ... message << "FILL|" << order.order_id << ... << receive_ns << '|' << match_ns;
        peng::send_line(fd, message.str());
    }
    done << "DONE|" << order.order_id << '|' << total_filled << ... << receive_ns << '|' << match_ns;
    peng::send_line(fd, done.str());
}
```

**What it means.** Read a line, parse 14 fields, match, then send one FILL per fill plus one DONE (each its own `send()`, which is where Nagle bites). Note `receive_ns` is taken **after** parsing, so `match_ns − receive_ns` (the "match service time") includes the lock wait + matching but not the exchange's own parsing. The exchange still uses the slow `split`/`stoll` parse; it was not optimized.

### Three order book implementations (optimization 3)

```cpp
// src/mock_exchange.cpp:23
struct Book {
    std::map<long long, std::deque<RestingLiquidity>> asks;                          // "tree"
    std::map<long long, std::deque<RestingLiquidity>, std::greater<long long>> bids;
    long long minimum_price = 0;
    std::vector<std::deque<RestingLiquidity>> ask_slots;                             // "bounded"
    std::vector<std::deque<RestingLiquidity>> bid_slots;
    std::vector<ArrayLevel> ask_levels;                                              // "array"
    std::vector<ArrayLevel> bid_levels;
    long long best_ask = 0;
    long long best_bid = -1;
};

// src/mock_exchange.cpp:16
struct alignas(64) ArrayLevel {
    static constexpr int kCapacity = 6;
    long long quantity[kCapacity];
    int32_t head = 0;
    int32_t count = 0;
};
```

- **tree** (default): `std::map` (a red-black tree) keyed by price, each level a `deque` of resting orders with a `std::string` id. Finding the best price = `begin()`. Every node is a separate heap allocation → pointer chasing.
- **bounded**: a `vector` indexed by `price − minimum_price` (direct indexing instead of a tree), but each slot is still a `deque`, and it **scans from the start** to find the best price.
- **array** (optimized): each price level is one 64-byte, cache-line-aligned block holding up to 6 quantities inline as a tiny circular FIFO; no strings, no pointers. It remembers `best_ask` / `best_bid` as an index so matching starts right at the best price:

```cpp
// src/mock_exchange.cpp:200
if (order.side == "BUY") {
    const long long last = std::min(order.limit_price - book.minimum_price, slots - 1);
    long long index = book.best_ask;
    while (index <= last && remaining > 0) {
        if (consume_level(book.ask_levels[static_cast<std::size_t>(index)], remaining,
                          book.minimum_price + index, fills) > 0) {
            break;  // level still has liquidity, so the order is done
        }
        ++index;    // level emptied: skip to the next non-empty level
        while (index < slots && book.ask_levels[static_cast<std::size_t>(index)].count == 0) {
            ++index;
        }
    }
    book.best_ask = index;
}
```

`make test` (`tests/book_equivalence_test.cpp`) checks all three books give identical fills.

### Fill-race reset

```cpp
// src/mock_exchange.cpp:76
void reset_depth(long long depth) {
    ...
    std::lock_guard<std::mutex> lock(mutex_);
    depth_ = depth;
    reset_book("ALPHA", a_bid_, a_ask_);
    reset_book("BETA", b_bid_, b_ask_);
}

// src/mock_exchange.cpp:341  (the "controller" connection)
if (hello[1] == "controller") {
    while (reader.read_line(line)) {
        ...
        if (fields.size() == 3 && fields[0] == "RESET") {
            exchange.reset_depth(std::stoll(fields[2]));
            peng::send_line(fd, "RESET_DONE|" + fields[1]);
        }
```

```cpp
// src/market_feed.cpp:263  (feed, once per trial, in --barrier mode)
if (barrier) {
    peng::send_line(control_fd, "RESET|" + std::to_string(seq) + "|" + std::to_string(reset_depth));
    ... wait for "RESET_DONE|seq" ...
}
... send MARKET to both clients ...
if (barrier) {
    for (const auto& subscriber : subscribers) {
        ... wait for "ACK|seq" from every client ...
    }
}

// src/strategy_client.cpp:1504  (client)
if (acknowledge_events) {
    finish_pair();          // wait until this client's pair is fully done
    peng::send_line(feed_fd, "ACK|" + std::to_string(seq));
}
```

**What it means.** The race runs with `FILL_RACE=1`, which sets `DEPTH=1 LEVELS=1 QTY=1`: the book has exactly **one** unit at the best price. Each trial:
1. The feed connects to the exchange as a special client named `controller` and sends `RESET`; the exchange rebuilds the book (under the same mutex).
2. The feed sends the same MARKET event to both clients; both are forced to trade on it.
3. Whichever client's order gets through the exchange mutex first takes the one unit; the other gets `DONE` with 0 filled.
4. The feed waits for **both** clients to `ACK` (each only ACKs once its own pair is finished, even in async mode) before starting the next trial.

> **Correction to the earlier summary ("the fill race stays coupled").** The race isn't hard-wired to coupled mode: `run_local.sh` passes `--send-mode "$FEED_MODE"` in race mode too (line ~207), so it uses whatever `FEED_MODE` you set (coupled is just the default). What keeps every trial **in lockstep** is the `--barrier` handshake above (RESET → send → wait for both ACKs), not the send mode. In either mode, no client can get ahead by even one trial. In coupled mode the first recipient alternates by `seq`; in decoupled mode the two sender threads send in parallel.

---

## 5. Where latency timestamps are taken

| Stamp | Taken in | Meaning |
|---|---|---|
| `feed_emit_ns` | `market_feed.cpp:275` | feed creates the event (before sending/queuing) |
| `strategy_receive_ns` | `strategy_client.cpp:493` / `:545` | client has read and parsed the line |
| `strategy_start_ns` | `:1288` | strategy thread starts on it (differs from receive only with Disruptor) |
| `decision_complete_ns` | `:1315` | z-score + signal done |
| `order_build_start_ns`, `order_create_ns`, `orders_send_start_ns` | `:1342`, `:1352`, `:1357` | order building and sending |
| `latest_order_send_ns` | `:1362` (fast) / `:160` (baseline) | `send()` returned |
| `receive_ns`, `match_ns` | `mock_exchange.cpp:368`, `:370` | exchange parsed the order / finished matching |
| `fill_return_ns` | `strategy_client.cpp:186`, `:347`, `:1060` | client parsed `DONE` |
| `done_ns` | `:1463` | client finished the event (sync mode) |

Derived numbers (`strategy_client.cpp:1465`): **queue delay** = receive − emit (time on the wire + waiting to be read), **completion** = done − emit (or `complete_pair` time − emit in async), **decision** = decision_complete − start, **event-to-fill** = fill_return − emit. Percentiles are computed at the end (`project.hpp:322`) and printed in the `SUMMARY` line. All stamps use `steady_clock`, which is valid across processes only because they share one machine.

Metrics output (optimization 6a): `--metrics-mode stream` writes each CSV row with `ofstream` as it goes; `buffered` stores rows as plain structs and formats everything after the run (`strategy_client.cpp:1524`), so no formatting or file I/O happens on the hot path.

---

## 6. Threads at a glance

| Process | Threads |
|---|---|
| market_feed | 1 main thread (coupled), or 1 generator + 1 sender per client (decoupled) |
| strategy_client | 1 thread (single pipeline), or receiver + strategy (Disruptor) |
| mock_exchange | 1 accept thread + 1 detached thread per connection (2 clients, + controller in race), all sharing one mutex |
