# Optimizations 2 and 3: order path and array book

Added 2026-12-06. Original files are backed up outside the project folder.

## What changed

**Order generation (`--orders optimized`, strategy_client.cpp).** The baseline builds each leg with `std::ostringstream`, a new `std::vector` of tuples and new `std::string` order ids, calls `send()` once per leg, and parses exchange replies with `split()` into an `unordered_map<std::string, ...>`. The optimized path serializes both legs into one preallocated, reused 1 KB buffer with `std::to_chars`, sends the pair with one `send()` call, and parses replies in place with `std::string_view` into a fixed two-slot array. The bytes on the wire are the same.

**Array book (`--book array`, mock_exchange.cpp).** Each price level is one 64-byte, cache-line-aligned block holding a small inline FIFO of resting quantities (no `std::deque`, no strings). Levels are allocated once and reset in place. The book tracks the best bid and best ask index, so matching never scans empty slots. The old `bounded` book is unchanged so earlier results stay reproducible.

**Toggles for one-at-a-time measurement.** `strategy_client --mode` sets the default for both `--rolling` and `--orders`; each flag can be overridden on its own. In the runner, `OPT_ROLLING` and `OPT_ORDERS` (default `optimized`) control the optimized client, and both are recorded in run_config.txt. New CSV column `order_path_ns` = build + serialize + send, which is the comparable metric (baseline's `order_build_ns` does not include serialization).

**Optional `TCP_NODELAY=1`** disables Nagle's algorithm on every connection. It is off by default so earlier runs stay comparable.

**Tests.** `make test` checks that tree, bounded and array books give identical fills on 58,856 random orders (deep books, multi-level sweeps, resets): 0 mismatches. `make bench` times `match()` per book.

## Early numbers (Linux cloud container, NOT the Mac; rerun on the Mac for the report)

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

## Suggested Mac runs for the report

    make && make test && make bench
    # one optimization at a time, then combined (burst, 4,096 window)
    for r in baseline optimized; do for o in baseline optimized; do
      EVENTS=20000 WINDOW=4096 REPETITIONS=3 RATES="0" BOOKS="tree" \
        OPT_ROLLING=$r OPT_ORDERS=$o ./scripts/run_sweep.sh; done; done
    # deeper books
    EVENTS=20000 REPETITIONS=3 RATES="0" BOOKS="tree bounded array" LEVELS=128 ./scripts/run_sweep.sh
