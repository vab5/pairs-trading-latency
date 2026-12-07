# Exchange-only load test

## Question

How many orders per second can `mock_exchange` handle on this Mac, and how does its response time change with load, book type, book depth, number of connections and TCP_NODELAY? In the end-to-end runs the exchange only sees orders as fast as the strategy clients produce them, and its profile (results/profiling/PROFILING_SUMMARY.md) showed it idle about 95% of the time. So this test drives the exchange directly.

## Method

- `tools/exchange_loadgen.cpp` (built as `build/bin/exchange_loadgen`, Makefile target `loadgen`) connects N TCP connections to the exchange. On each connection it sends `HELLO|loadgen<i>`, waits for `READY|loadgen<i>`, then sends orders in the exact 14-field `ORDER|...` format the exchange parses, with one sender thread and one receiver thread.
  - Round trip (RTT) is measured from just before an order is written to the socket until its `DONE` line is read.
  - Match time is the exchange's own `match_ns - receive_ns` from the `DONE` line. The exchange takes `receive_ns` after parsing and before taking its book lock, so match time includes waiting for that lock.
  - The first 2,000 orders of each connection are warm-up and are excluded.
- Load modes:
  - closed loop with `--window` orders in flight per connection (1 = send and wait; 32 = pipelined)
  - open loop at a fixed total `--rate`
  Orders alternate buy and sell on ALPHA.
- `scripts/run_exchange_load.sh` starts the exchange alone with a very deep book (`--depth 1000000000000`, so liquidity never runs out), runs the generator, samples exchange CPU and RSS, and saves everything to `results/exchange_load_<...>/`. It also writes `run_config.txt`, `exchange.log`, `loadgen.log` and `resources.csv` there.
- Matrix, 3 repetitions each, TCP_NODELAY=1 unless noted. Tables show median (min–max) across the 3 runs.
  - Capacity: tree, bounded and array books × 2 and 128 levels × 1, 2 and 4 connections × window 1 and 32. Qty 1 (fills at the touch), 50,000 orders per connection.
  - Latency vs load: 1 connection, array and tree, 2 levels, open loop at 10k, 50k, 100k and 200k orders/s, plus "max" (closed loop, window 32). The 100k and 200k runs send rate × 1 s orders, so they last about 1 s or longer.
  - Sweep cost: 1 connection, window 32, 128 price levels with depth 1 each. Two order types:
    - qty 4, so every order sweeps 4 levels
    - qty 1 (one level) as the control
    The limit price reaches all 128 levels. Alternating buy and sell, 64 orders use up the whole book (32 buys × 4 levels per side). So the generator resets the book every 64 orders through the exchange's controller connection (`RESET|seq|1`), after waiting for all replies. Reset time is not part of RTT but is part of orders/s. Both order types use the same reset schedule, so they can be compared.
  - Nagle: 1 connection, window 1, tree, with TCP_NODELAY=1 vs 0 (5,000 orders, 500 warm-up).
- All 162 runs completed with 0 errors. Every order got its DONE, and every fill count matched what was expected (1 or 4 fills per order).

## Capacity

| Book | Levels | Conns | Window | Orders/s | RTT p50 µs | RTT p99 µs | Match p50 µs | Match p99 µs | Exchange CPU max % |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| tree | 2 | 1 | 1 | 26,501 (25,742–28,169) | 38.2 (31.2–38.6) | 61.1 (60.7–64.8) | 0.125 (0.125–0.125) | 0.375 (0.375–0.417) | 42 |
| tree | 2 | 1 | 32 | 75,480 (71,952–76,858) | 437.3 (432.2–447.7) | 506.2 (500.9–508.2) | 0.083 (0.042–0.083) | 0.167 (0.167–0.167) | 84 |
| tree | 2 | 2 | 1 | 39,625 (38,373–39,829) | 43.1 (40.7–43.3) | 69.5 (69.5–70.6) | 0.166 (0.125–0.208) | 2.041 (1.750–3.375) | 82 |
| tree | 2 | 2 | 32 | 106,733 (104,233–106,818) | 574.1 (571.8–586.6) | 709.2 (700.2–720.5) | 0.167 (0.166–0.208) | 0.500 (0.459–0.542) | 144 |
| tree | 2 | 4 | 1 | 53,020 (52,682–55,293) | 52.6 (52.5–54.9) | 99.1 (97.8–106.8) | 0.209 (0.209–0.250) | 8.375 (7.292–9.541) | 143 |
| tree | 2 | 4 | 32 | 97,643 (93,484–97,796) | 1282.4 (1281.1–1349.7) | 1492.6 (1478.8–1552.2) | 0.209 (0.208–0.209) | 9.209 (8.500–10.583) | 200 |
| tree | 128 | 1 | 1 | 26,660 (26,213–27,868) | 38.1 (31.5–38.3) | 61.5 (61.0–64.4) | 0.125 (0.084–0.166) | 0.334 (0.333–0.375) | 42 |
| tree | 128 | 1 | 32 | 76,326 (71,851–76,985) | 434.4 (433.3–449.1) | 505.1 (487.8–508.1) | 0.083 (0.042–0.083) | 0.167 (0.167–0.167) | 80 |
| tree | 128 | 2 | 1 | 39,926 (37,819–39,938) | 43.3 (40.9–43.4) | 69.6 (69.2–71.7) | 0.166 (0.166–0.208) | 1.959 (1.833–3.292) | 82 |
| tree | 128 | 2 | 32 | 107,208 (103,765–107,359) | 574.3 (570.4–590.0) | 712.4 (693.5–718.7) | 0.208 (0.125–0.208) | 0.500 (0.458–0.500) | 139 |
| tree | 128 | 4 | 1 | 54,060 (53,179–54,161) | 52.5 (52.1–54.7) | 93.5 (92.2–109.2) | 0.209 (0.208–0.209) | 6.708 (6.042–8.834) | 138 |
| tree | 128 | 4 | 32 | 97,279 (92,696–98,533) | 1289.9 (1269.3–1363.8) | 1486.1 (1474.1–1560.7) | 0.209 (0.209–0.209) | 7.958 (6.458–8.291) | 198 |
| bounded | 2 | 1 | 1 | 27,654 (26,670–28,143) | 32.4 (31.1–37.8) | 60.4 (57.8–61.2) | 0.125 (0.125–0.125) | 0.334 (0.334–0.375) | 42 |
| bounded | 2 | 1 | 32 | 75,968 (72,271–77,496) | 436.4 (430.1–446.4) | 503.6 (493.2–507.1) | 0.083 (0.083–0.083) | 0.167 (0.167–0.167) | 83 |
| bounded | 2 | 2 | 1 | 40,063 (38,184–40,496) | 43.1 (41.3–43.1) | 69.0 (66.6–73.2) | 0.166 (0.166–0.208) | 2.666 (2.166–3.542) | 83 |
| bounded | 2 | 2 | 32 | 106,276 (103,917–107,751) | 569.2 (568.1–588.5) | 710.1 (691.8–744.5) | 0.208 (0.166–0.208) | 0.542 (0.417–0.583) | 145 |
| bounded | 2 | 4 | 1 | 54,778 (54,618–55,017) | 52.4 (52.0–54.1) | 96.1 (90.2–105.5) | 0.209 (0.209–0.209) | 8.333 (7.375–8.625) | 141 |
| bounded | 2 | 4 | 32 | 98,412 (97,342–98,761) | 1275.0 (1264.0–1285.0) | 1473.7 (1454.5–1475.1) | 0.209 (0.208–0.209) | 7.000 (6.834–7.083) | 198 |
| bounded | 128 | 1 | 1 | 26,074 (26,057–27,416) | 39.7 (33.8–39.8) | 60.0 (56.1–63.6) | 0.291 (0.291–0.291) | 0.500 (0.458–0.500) | 41 |
| bounded | 128 | 1 | 32 | 76,827 (75,693–83,544) | 434.0 (340.5–438.5) | 509.8 (504.0–511.3) | 0.167 (0.167–0.167) | 0.292 (0.250–0.292) | 85 |
| bounded | 128 | 2 | 1 | 40,244 (39,460–40,374) | 43.5 (43.5–43.8) | 68.5 (66.6–70.8) | 0.292 (0.292–0.292) | 8.208 (7.833–8.958) | 83 |
| bounded | 128 | 2 | 32 | 107,555 (107,008–107,816) | 568.5 (564.7–572.4) | 687.8 (686.3–727.5) | 0.333 (0.333–0.334) | 4.292 (4.250–5.292) | 141 |
| bounded | 128 | 4 | 1 | 54,604 (54,387–54,624) | 52.4 (52.3–52.6) | 91.1 (91.0–94.6) | 0.375 (0.375–0.375) | 13.416 (13.375–13.417) | 140 |
| bounded | 128 | 4 | 32 | 98,524 (97,621–98,562) | 1269.9 (1269.7–1280.5) | 1457.2 (1455.0–1480.1) | 0.375 (0.334–0.375) | 14.167 (14.000–15.375) | 200 |
| array | 2 | 1 | 1 | 27,605 (25,771–27,725) | 34.3 (33.2–39.7) | 55.6 (55.1–62.4) | 0.125 (0.125–0.125) | 0.292 (0.292–0.334) | 43 |
| array | 2 | 1 | 32 | 79,132 (73,923–86,029) | 423.9 (333.7–434.8) | 504.2 (500.2–588.7) | 0.083 (0.083–0.083) | 0.166 (0.125–0.167) | 83 |
| array | 2 | 2 | 1 | 40,437 (40,049–40,722) | 43.2 (42.8–43.2) | 67.0 (65.6–69.0) | 0.125 (0.125–0.166) | 0.833 (0.542–2.166) | 83 |
| array | 2 | 2 | 32 | 107,503 (105,817–108,036) | 569.0 (566.3–582.2) | 693.8 (688.0–711.9) | 0.209 (0.208–0.209) | 0.500 (0.459–0.500) | 136 |
| array | 2 | 4 | 1 | 54,047 (53,200–54,416) | 52.2 (52.1–52.6) | 93.3 (90.2–95.0) | 0.250 (0.250–0.250) | 10.792 (10.416–10.833) | 138 |
| array | 2 | 4 | 32 | 97,926 (97,796–98,710) | 1273.2 (1267.6–1279.8) | 1466.4 (1465.9–1471.9) | 0.250 (0.250–0.250) | 8.541 (7.167–10.959) | 198 |
| array | 128 | 1 | 1 | 26,605 (26,378–27,934) | 37.8 (30.3–38.2) | 60.1 (55.9–63.0) | 0.125 (0.125–0.125) | 0.333 (0.292–0.334) | 42 |
| array | 128 | 1 | 32 | 76,504 (74,444–85,889) | 431.6 (332.0–441.7) | 503.0 (498.2–508.9) | 0.083 (0.083–0.083) | 0.167 (0.167–0.167) | 81 |
| array | 128 | 2 | 1 | 39,634 (39,289–40,594) | 43.4 (43.2–43.4) | 71.2 (66.7–71.7) | 0.166 (0.125–0.166) | 1.333 (0.542–1.792) | 82 |
| array | 128 | 2 | 32 | 107,013 (106,385–107,525) | 572.0 (569.2–574.9) | 689.8 (688.8–705.5) | 0.208 (0.208–0.209) | 0.500 (0.459–0.500) | 142 |
| array | 128 | 4 | 1 | 54,644 (53,039–54,751) | 52.2 (52.1–53.0) | 93.4 (90.5–102.1) | 0.250 (0.250–0.250) | 8.417 (8.375–9.916) | 137 |
| array | 128 | 4 | 32 | 98,253 (97,050–99,188) | 1274.0 (1259.1–1288.6) | 1462.5 (1460.1–1492.3) | 0.250 (0.250–0.250) | 11.125 (8.375–11.208) | 198 |

## Latency vs offered load (1 connection, 2 levels)

| Book | Offered rate | Achieved orders/s | RTT p50 µs | RTT p95 µs | RTT p99 µs | RTT max µs |
|---|---:|---:|---:|---:|---:|---:|
| array | 10,000 | 10,000 (10,000–10,000) | 38.1 (37.9–38.8) | 49.2 (48.9–49.5) | 66.3 (66.0–66.8) | 346 (304–360) |
| array | 50,000 | 49,999 (49,999–49,999) | 40.1 (39.7–40.9) | 53.0 (52.5–56.2) | 60.3 (59.3–69.3) | 183 (169–418) |
| array | 100,000 | 87,171 (78,296–87,620) | 105140.0 (99919.9–112013.0) | 118545.0 (117693.0–118698.0) | 120153.0 (119773.0–123677.0) | 121491 (120584–124218) |
| array | 200,000 | 82,837 (82,160–90,606) | 142301.0 (63015.9–147192.0) | 163837.0 (76521.4–216110.0) | 165194.0 (81737.0–239989.0) | 166380 (87973–242577) |
| array | max (closed loop, window 32) | 83,731 (78,764–84,996) | 340.9 (333.7–421.2) | 488.8 (487.1–491.2) | 499.2 (498.4–502.2) | 587 (585–607) |
| tree | 10,000 | 10,000 (10,000–10,000) | 38.2 (38.0–38.5) | 49.2 (49.1–49.2) | 65.4 (64.7–67.9) | 670 (270–1227) |
| tree | 50,000 | 49,999 (49,999–49,999) | 40.2 (40.0–40.6) | 53.2 (53.0–55.0) | 62.9 (61.0–158.0) | 318 (275–860) |
| tree | 100,000 | 85,288 (85,194–88,697) | 90255.2 (70049.2–94919.2) | 115207.0 (101604.0–156004.0) | 117818.0 (103386.0–160694.0) | 119322 (104476–162410) |
| tree | 200,000 | 87,628 (78,437–91,204) | 104970.0 (62171.7–107815.0) | 116757.0 (74157.6–120055.0) | 118246.0 (80073.5–124769.0) | 119826 (86236–125936) |
| tree | max (closed loop, window 32) | 84,055 (78,405–84,958) | 337.6 (335.1–424.7) | 488.8 (485.6–493.2) | 500.4 (496.2–507.7) | 679 (561–1001) |

## Sweep cost (1 connection, window 32, 128 levels of depth 1, reset every 64 orders)

| Book | Order | Orders/s | RTT p50 µs | RTT p99 µs | Match p50 µs | Match p99 µs | Fills per order |
|---|---|---:|---:|---:|---:|---:|---:|
| tree | qty 1 (1 level) | 67,465 (65,587–69,197) | 239.8 (236.7–249.5) | 467.3 (457.6–481.6) | 0.250 (0.250–0.250) | 0.958 (0.792–1.084) | 1.0 |
| tree | qty 4 (sweeps 4 levels) | 36,310 (35,739–36,687) | 647.9 (647.0–650.8) | 1071.9 (1069.6–1079.0) | 0.917 (0.917–0.917) | 2.167 (2.166–2.167) | 4.0 |
| bounded | qty 1 (1 level) | 71,798 (71,667–73,321) | 228.0 (219.7–237.8) | 458.5 (456.0–461.5) | 0.209 (0.209–0.250) | 0.583 (0.583–0.625) | 1.0 |
| bounded | qty 4 (sweeps 4 levels) | 36,987 (36,447–38,936) | 635.4 (617.9–635.5) | 1071.2 (1028.5–1072.5) | 0.500 (0.500–0.500) | 1.000 (1.000–1.042) | 4.0 |
| array | qty 1 (1 level) | 82,311 (80,307–83,018) | 276.8 (273.7–277.9) | 458.0 (457.5–471.9) | 0.084 (0.084–0.125) | 0.334 (0.333–0.375) | 1.0 |
| array | qty 4 (sweeps 4 levels) | 40,489 (39,950–43,411) | 633.0 (621.2–637.6) | 1083.5 (1001.3–1087.7) | 0.291 (0.291–0.291) | 0.542 (0.542–0.583) | 4.0 |

## Nagle (1 connection, window 1, tree, 2 levels, 5,000 orders)

| TCP_NODELAY | Orders/s | RTT p50 µs | RTT p99 µs | RTT max µs |
|---:|---:|---:|---:|---:|
| 1 | 26,133 (25,498–26,253) | 40.5 (38.7–40.6) | 57.7 (49.0–60.8) | 101 (92–116) |
| 0 | 20,772 (20,721–21,041) | 44.8 (42.4–45.1) | 72.4 (71.3–75.2) | 129 (129–172) |


## Interpretation

1. **The bottleneck is TCP and the thread wake-ups, not matching.** With one connection sending one order at a time, every book type handles about 26-28k orders/s at about 32-40 µs RTT p50. The exchange spends only 0.08-0.3 µs of that matching. More than 99% of the round trip is two loopback TCP hops, waking the threads on each side, and text parsing and formatting. That's why book type and depth (2 vs 128 levels) make no difference when orders fill at the touch.
2. **Pipelining roughly triples throughput.** Keeping 32 orders in flight on one connection lifts throughput to about 76-79k orders/s, because the exchange thread stays awake and reads many orders per `recv()`. RTT rises to about 430 µs, which is pure queueing: 32 orders ÷ 76k/s ≈ 420 µs, as Little's law predicts.
3. **Connections scale to 2, then stop.** With window 32:
   - 1 connection: about 76k orders/s
   - 2 connections: about 107k orders/s
   - 4 connections: about 98k orders/s
   With window 1: 27k → 40k → 54k orders/s.
   The exchange uses one thread per connection but a single mutex around the whole book. At 4 connections its CPU reaches about 200%, and match time p99 climbs from about 0.2-0.5 µs to 7-14 µs. That increase is time spent waiting for the lock, since match time includes lock wait. So the single lock (plus per-connection thread switching) is what limits scaling, and the bounded book shows the worst lock-wait tail (p99 13-14 µs at 128 levels).
4. **Latency stays flat until close to capacity.** On one connection, RTT p50 is about 38-40 µs at both 10k and 50k orders/s. The single-connection limit is about 85k orders/s. Offered 100k or 200k orders/s, the exchange can't keep up: the backlog grows for the whole run, and RTT reaches about 60-165 ms. So the knee sits between 50k and about 85k orders/s per connection.
5. **Sweeping 4 levels halves throughput, but mostly because of the extra reply messages.** Every filled level is a separate `FILL` line, so a 4-level sweep sends 5 lines (4 FILLs + DONE) instead of 2. Throughput falls from 67-82k to 36-40k orders/s for all three books.
   Matching time itself does follow the microbenchmark's order: per 4-level sweep, array 0.29 µs, bounded 0.50 µs, tree 0.92 µs (vs 0.08-0.25 µs for one level). But even the tree's 0.9 µs is under 0.2% of the round trip.
6. **Nagle costs about 20% here.** With TCP_NODELAY=0, one connection at window 1 drops from 26.1k to 20.8k orders/s, with p50 +4 µs and p99 +15 µs. There's no 40 ms delayed-ACK stall, because the generator sends each order in a single write. The cost comes from the exchange's two separate writes per order (FILL, then DONE): the second waits for the first to be acknowledged.

**Bottleneck, in one line:** per-message cost (syscalls, thread wake-ups, text parsing with `split()`/`stoll`, and `ostringstream` replies) limits the exchange to about 27k orders/s per connection unpipelined, and about 76k pipelined. The single book mutex stops it scaling past about 2 connections (about 107k orders/s). The order-book data structure barely matters. This matches the profile, where `Exchange::match` hardly appears.

## How this relates to the end-to-end runs

The strategy clients send one pair of orders per signal and wait for the replies, which is like this test's window-1 case. The exchange_response p50 of about 27 µs seen end to end matches the single-connection RTT here. Signals are a few percent of events, so even a burst of 100k events/s produces only a few thousand orders/s. The exchange runs far below its capacity in every strategy experiment. It would only matter in a multi-client or high-signal-rate setup.

## Limits

- Loopback TCP on one Mac. Real exchanges use kernel-bypass networking and binary protocols, so their per-message cost is far lower.
- The exchange uses one thread per connection and a single global mutex, parses text with `split()`/`stoll`/`stod`, and formats replies with `ostringstream`. These design choices are what's being measured.
- The load generator runs on the same machine and competes for CPU (each connection uses 2 threads). At 4 connections, 8 generator threads plus 4 exchange threads share 10 cores, so some of the flattening at 4 connections may come from the generator itself.
- Open-loop runs above capacity are short (about 1 s), so their latency figures show how fast the backlog grows, not a steady state.
- Timer resolution is about 42 ns, so match times under about 0.1 µs are only approximate.
- Data: `results/exchange_load_*` (capacity, latency, sweep4, touch1, nagle; `_r1.._r3`). Console log: `results/exchange_load_logs/partD.log`. Smoke tests: `results/exchange_load_smoketest_{1,2,3}`.
