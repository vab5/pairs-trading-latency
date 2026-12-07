# Colocation-scale network delay experiment

## Question

What does end-to-end latency look like when each link adds a colocation-scale delay of about 5-100 µs one way, instead of the 1-5 ms used in the Toxiproxy experiments? At what delay does network time start to outweigh the strategy optimizations? And does the optimized client's fill-race edge survive?

## Why a custom proxy

Toxiproxy's latency toxic only accepts whole milliseconds, and 1 ms is already 10-200× a colocated link. So I wrote `tools/delay_proxy.cpp` (built as `build/bin/delay_proxy`, part of `make`). It is a TCP relay that adds `--delay-us` (plus optional `--jitter-us`) in each direction.

- In each direction a reader thread time-stamps every chunk as it arrives. A writer thread sends each chunk at arrival time + delay: it sleeps until about 50 µs before that deadline, then busy-spins to it.
- Many chunks can be in flight at once, so the delay adds latency without capping throughput. Deadlines never decrease, so jitter never reorders bytes.
- When its queue empties, the writer polls for 50 µs before blocking.
- When it exits, the proxy reports its own accuracy ("lateness" = actual send time minus intended send time).

`scripts/run_local.sh` has a new `NETWORK_MODE=delayproxy` with `DELAY_US`/`JITTER_US`, passed through by `run_sweep.sh`. It uses the same four-proxy layout and ports as Toxiproxy: one feed proxy and one exchange proxy per client. The delays are recorded in run_config.txt, and the proxies are stopped at the end of each run. Their accuracy totals go to `delay_proxy_summary.txt` in each run folder.

## Validation

1. **Microsecond scale, 2,000 events at 1 kHz** (`results/colo_validate_*`, all equivalent=true). Queue p50 (feed to strategy, one way):
   - direct: 62 µs
   - proxy at 0 µs: 114 µs, so the proxy hop alone costs about 52 µs
   - proxy at 50 µs: 174 µs, +60 µs over the 0 µs proxy
   At 50 µs the writer hits its deadline almost exactly (lateness p50 0.08 µs). The extra about 10 µs and the 0 µs hop cost both come from macOS waking blocked threads: at 1 kHz the proxy threads go to sleep between events. **So every delay must be read as an increase over the 0 µs proxy run, not over direct.**
2. **1 ms vs Toxiproxy 1 ms at 1 kHz** (10,000 events, window 256, TCP_NODELAY=0, same settings as `sweep_20261206-095609`):
   - delay proxy: queue p50 1.276 ms, event-to-fill p50 3.99 ms
   - Toxiproxy (from NETWORK_DELAY_EXPERIMENT.md): 1.165 ms and 3.54 ms
   The delay proxy runs about 0.1 ms slower per hop. With 1 ms waits, macOS oversleeps the sleep before the final spin, and the proxy reports a mean lateness of about 160 µs. At the microsecond delays used below (sleep ≤ 50 µs, then spin), the measured lateness is 1-9 µs.
3. **The burst throughput collapse is not a Toxiproxy artifact.** At 1 ms (20,000 events, window 4096, TCP_NODELAY=0, same as `sweep_20261206-102513`), the delay proxy gives:
   - optimized client: 13.9k events/s in burst, 13.7k at an offered 50k
   - baseline client: 12.5k and 12.3k
   That's almost the same as Toxiproxy (about 15k / 14k). So the collapse comes from the strategy itself, not from the proxy:
   - Each of the 498 signals waits for its fills, a full exchange round trip of about 2.6-2.9 ms at 1 ms each way.
   - 498 × about 2.9 ms ≈ 1.44 s, which matches 20,000 / 13.9k events/s = 1.44 s.
   - While the strategy waits, events pile up behind it.

## Results (20,000 events, window 4096, tree, TCP_NODELAY=1, opts 1+2 on, 3 runs each)

Optimized client unless noted. Each cell is median (min–max); completion p50 and p99 are medians only. Queue p50 is the feed-to-strategy time. Proxy lateness is the delay proxy's own scheduling error.

### Offered 50,000 events/s

| Network | Opt events/s | Opt queue p50 ms | Opt completion p50 / p99 ms | Opt fill p50 ms | Baseline events/s | Baseline queue p50 ms |
|---|---:|---:|---:|---:|---:|---:|
| direct | 50,010 | 0.024 | 0.024 / 0.170 | 0.082 | 50,008 | 0.031 |
| proxy 0 µs (control) | 50,031 | 0.094 (0.084–0.094) | 0.097 / 5.97 | 0.253 | 50,000 | 1.09 (0.26–1.83) |
| proxy 5 µs | 50,006 | 0.092 (0.082–0.111) | 0.095 / 5.62 | 0.252 | 49,963 | 0.78 (0.24–12.0) |
| proxy 10 µs | 50,028 | 0.110 (0.099–0.160) | 0.114 / 5.97 | 0.274 | 49,577 | 6.05 (0.30–25.2) |
| proxy 25 µs | 50,009 | 0.119 (0.116–0.119) | 0.124 / 2.47 | 0.305 | 48,221 | 5.04 (4.33–14.1) |
| proxy 50 µs | 50,016 | 0.172 (0.160–0.174) | 0.183 / 5.57 | 0.378 | 45,665 | 20.8 (13.1–29.0) |
| proxy 100 µs | 49,998 | 0.347 (0.322–0.353) | 0.362 / 8.77 | 0.545 | 42,962 | 35.0 (33.9–36.9) |
| disruptor+spin, proxy 0 µs | 50,091 | (not comparable) | 0.097 / 0.879 | 0.269 | 49,445 | 4.06 |
| disruptor+spin, proxy 25 µs | 50,049 | (not comparable) | 0.125 / 2.39 | 0.314 | 47,509 | 11.8 |
| disruptor+spin, proxy 100 µs | 50,038 | (not comparable) | 0.341 / 2.65 | 0.558 | 41,894 | 33.4 |

### Burst (as fast as possible)

| Network | Opt events/s | Opt completion p50 / p99 ms | Opt fill p50 ms | Baseline events/s | Baseline completion p50 ms |
|---|---:|---:|---:|---:|---:|
| direct | 111,099 (101,511–111,811) | 0.139 / 3.10 | 0.106 | 75,164 | 30.4 |
| proxy 0 µs (control) | 79,006 (74,331–80,753) | 24.4 / 48.3 | 32.9 | 57,891 | 68.4 |
| proxy 5 µs | 79,747 (79,449–80,207) | 23.3 / 46.6 | 31.7 | 58,057 | 70.6 |
| proxy 10 µs | 76,187 (75,927–77,423) | 24.8 / 49.7 | 34.8 | 55,763 | 73.9 |
| proxy 25 µs | 76,791 (75,448–76,922) | 28.2 / 53.7 | 38.5 | 55,280 | 77.9 |
| proxy 50 µs | 68,727 (68,375–70,637) | 48.4 / 76.1 | 65.7 | 51,222 | 95.7 |
| proxy 100 µs | 61,157 (61,146–61,977) | 59.3 / 110.4 | 80.1 | 46,296 | 105.2 |
| disruptor+spin, proxy 0 µs | 78,616 (75,087–80,878) | 27.2 / 55.6 | 39.1 | 56,910 | 77.4 |
| disruptor+spin, proxy 25 µs | 76,631 (52,113–77,803) | 34.0 / 60.6 | 47.1 | 54,511 | 88.5 |
| disruptor+spin, proxy 100 µs | 64,009 (63,722–64,833) | 57.2 / 103.1 | 79.0 | 47,070 | 104.7 |

### Warm-up fill race (FILL_RACE_AFTER_WARMUP=1, window 4096, 10,000 events of which 5,904 are race trials, array book, TCP_NODELAY=1)

| Delay each way | Optimized share of full-pair wins, median (min–max) | Per run: baseline / optimized / split |
|---:|---:|---|
| proxy 0 µs | 87.2% (85.9–87.5%) | 597/3648/1659; 561/3820/1523; 532/3736/1636 |
| proxy 10 µs | 88.7% (88.3–89.3%) | 492/3871/1541; 512/3860/1532; 461/3850/1593 |
| proxy 50 µs | 87.5% (87.4–87.7%) | 478/3330/2096; 479/3339/2086; 485/3470/1949 |

No trial ended with no fill. All 78 Part E runs (sweeps, races and the 1 ms checks) wrote equivalent=true, as did the 3 validation runs.

## Interpretation

1. **For the optimized client, network time takes over at about 25-50 µs per hop.** Its own per-event work is tiny: decision about 0.04 µs, order path about 5 µs. At an offered 50k events/s its median latency is flat from 0 to 5 µs and rises to +16-25 µs at 10-25 µs. From 50 µs on it tracks the added delay, at about 1-2.5× the nominal value, because the proxy wakes up more slowly at higher delays. Past roughly 25 µs one way, the network is the larger part of the optimized client's latency.
2. **For the baseline client, small delays turn into large backlogs.** Every signal blocks the strategy for a full exchange round trip, and the baseline also spends about 7 µs per event on the rolling window. So it has no slack to catch up afterwards. At 50k events/s it falls below the offered rate from 25 µs on (48.2k, then 45.7k at 50 µs and 43.0k at 100 µs), and its median queue grows from about 1 ms to 35 ms. The optimized client keeps up at every delay. **The optimization matters more as the link gets slower,** because cheap per-event work leaves room to absorb the signal stalls.
3. **In burst, throughput falls in line with the number of signals × the round trip.** The optimized client drops from 79k (0 µs) to 61k events/s (100 µs), and the baseline from 58k to 46k. The extra time is roughly 498 signals × (2 × delay + proxy overhead), the same mechanism that causes the collapse at 1 ms. Asynchronous order handling, meaning not blocking on fills, would be the fix.
4. **The Disruptor helps the 50k tail a little, but not the median.** At 50k events/s with disruptor+spin, completion p99 falls from 5.97 to 0.88 ms at 0 µs, and from 8.77 to 2.65 ms at 100 µs. The p50 doesn't change. In burst at 100 µs it's about 5% faster (64.0k vs 61.2k). This is the "network thread keeps reading while the strategy waits" effect. It's real but small, because the strategy thread still blocks on each signal.
5. **The fill-race edge survives at colocation delays.** With the rolling window included (warm-up race), the optimized client wins 87-89% of full pairs at 0, 10 and 50 µs. The delay is symmetric, so it doesn't change who arrives first. The race is decided by the baseline's O(window) recomputation of about 7 µs. At 50 µs more trials are split (about 2,000 vs about 1,600): with more time in flight, more of the two clients' orders interleave at the exchange. The edge is larger than in the earlier no-warm-up races (79.5%), because those didn't include the rolling-window work.

## Limits

- **The proxy hop is not free.** Even at 0 µs it adds about 50-70 µs one way at low and medium rates. Under burst it cuts the optimized client from about 111k to about 79k events/s (and the baseline from 75k to 58k), because every message passes through two extra threads and two extra copies. Delays are therefore reported relative to the 0 µs proxy control, and burst results through the proxy should not be compared directly with direct runs. A kernel-level delay (dummynet/pfctl, which needs sudo) or delays built into the clients would avoid this.
- **macOS timer granularity and wake-up latency:**
  - At microsecond delays (≤ 100 µs), the proxy's measured lateness averages 1-9 µs at 50k events/s.
  - At 1 ms it averages about 160 µs, because macOS oversleeps.
  - At 1 kHz the threads sleep between events, and waking them adds roughly 10-40 µs that the lateness figure doesn't capture.
  - Under burst, lateness also includes back-pressure from slow clients (the send blocks). Large figures there don't mean the timer was wrong.
- **It's all loopback on one 10-core machine.** The four proxies (16 threads, some spinning), two clients, feed and exchange all share the CPU.
- **The two clients share one feed loop.** A client that falls behind can slow the feed for both (see results/profiling/PROFILING_SUMMARY.md).
- **Small samples:** 3 runs per condition, 20,000 events per run. Throughput ranges are tight, but the baseline's latency at 50k with delay varies a lot between runs.

## Data

- Validation: `results/colo_validate_{direct_0us,delayproxy_0us,delayproxy_50us}`
- 1 ms checks: `results/sweep_20261206-164644_summary.csv` (1 kHz), `results/sweep_20261206-164715_summary.csv` (50k + burst)
- Sweeps: `results/sweep_20261206-1647{28,32,37,42,47,52,58}_summary.csv` (direct, 0, 5, 10, 25, 50, 100 µs) and `results/sweep_20261206-1648{03,08,13}_summary.csv` (disruptor+spin at 0, 25, 100 µs)
- Races: `results/colo_race_warm_{0,10,50}us_{1,2,3}`
- Console logs: `results/colocation_logs/` (validate.log, partE.log)

## Full per-block table (both clients)

| Block | Rate | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Proxy lateness mean µs | Summary CSV |
|---|---:|---|---:|---:|---:|---:|---:|---|
| E3 1000us at 1 kHz (matches sweep_20261206-095609) | 1000 | optimized | 1,000 (1,000–1,000) | 1.276 (1.272–1.278) | 1.277 / 4.040 | 3.991 (3.983–4.003) | 163.5 (152.6–182.8) | `results/sweep_20261206-164644_summary.csv` |
| E3 1000us at 1 kHz (matches sweep_20261206-095609) | 1000 | baseline | 1,000 (1,000–1,000) | 1.276 (1.272–1.278) | 1.278 / 4.049 | 4.001 (3.996–4.017) |  | `results/sweep_20261206-164644_summary.csv` |
| E3 1000us 50k+burst (matches sweep_20261206-102513) | burst | optimized | 13,896 (13,774–14,053) | 484.029 (483.297–492.516) | 484.029 / 1340.278 | 659.127 (652.189–667.751) | 6548.3 (169.7–16785.3) | `results/sweep_20261206-164715_summary.csv` |
| E3 1000us 50k+burst (matches sweep_20261206-102513) | burst | baseline | 12,524 (12,267–12,747) | 529.810 (527.763–544.965) | 529.817 / 1493.972 | 728.592 (713.345–743.669) |  | `results/sweep_20261206-164715_summary.csv` |
| E3 1000us 50k+burst (matches sweep_20261206-102513) | 50000 | optimized | 13,666 (13,574–13,819) | 356.000 (354.047–356.329) | 356.031 / 1047.286 | 487.105 (486.345–487.256) | 73.4 (0.3–156.8) | `results/sweep_20261206-164715_summary.csv` |
| E3 1000us 50k+burst (matches sweep_20261206-102513) | 50000 | baseline | 12,250 (12,227–12,516) | 403.988 (400.572–407.202) | 404.025 / 1216.274 | 558.500 (552.665–558.565) |  | `results/sweep_20261206-164715_summary.csv` |
| E4 direct control | burst | optimized | 111,099 (101,511–111,811) | 0.136 (0.047–0.140) | 0.139 / 3.100 | 0.106 (0.075–0.111) |  | `results/sweep_20261206-164728_summary.csv` |
| E4 direct control | burst | baseline | 75,164 (74,921–76,104) | 30.432 (30.056–33.756) | 30.440 / 81.732 | 41.078 (38.559–44.556) |  | `results/sweep_20261206-164728_summary.csv` |
| E4 direct control | 50000 | optimized | 50,010 (50,009–50,016) | 0.024 (0.023–0.024) | 0.024 / 0.170 | 0.082 (0.081–0.084) |  | `results/sweep_20261206-164728_summary.csv` |
| E4 direct control | 50000 | baseline | 50,008 (50,007–50,014) | 0.031 (0.030–0.031) | 0.038 / 0.340 | 0.104 (0.103–0.104) |  | `results/sweep_20261206-164728_summary.csv` |
| E4 single delay_us=0 | burst | optimized | 79,006 (74,331–80,753) | 24.421 (22.230–50.074) | 24.429 / 48.288 | 32.876 (31.586–54.097) | 8.4 (4.2–16.1) | `results/sweep_20261206-164732_summary.csv` |
| E4 single delay_us=0 | burst | baseline | 57,891 (55,177–58,876) | 68.368 (68.098–89.888) | 68.378 / 128.200 | 90.730 (90.690–105.216) |  | `results/sweep_20261206-164732_summary.csv` |
| E4 single delay_us=0 | 50000 | optimized | 50,031 (49,992–50,046) | 0.094 (0.084–0.094) | 0.097 / 5.968 | 0.253 (0.237–0.262) | 8.9 (3.6–14.6) | `results/sweep_20261206-164732_summary.csv` |
| E4 single delay_us=0 | 50000 | baseline | 50,000 (49,984–50,102) | 1.088 (0.260–1.833) | 1.099 / 5.970 | 1.687 (0.347–2.162) |  | `results/sweep_20261206-164732_summary.csv` |
| E4 single delay_us=5 | burst | optimized | 79,747 (79,449–80,207) | 23.250 (20.269–25.652) | 23.257 / 46.597 | 31.691 (31.128–35.282) | 6.8 (2.9–12.4) | `results/sweep_20261206-164737_summary.csv` |
| E4 single delay_us=5 | burst | baseline | 58,057 (57,766–58,663) | 70.553 (70.404–71.480) | 70.560 / 127.527 | 91.828 (91.582–93.227) |  | `results/sweep_20261206-164737_summary.csv` |
| E4 single delay_us=5 | 50000 | optimized | 50,006 (50,005–50,023) | 0.092 (0.082–0.111) | 0.095 / 5.615 | 0.252 (0.243–0.268) | 6.1 (1.8–10.0) | `results/sweep_20261206-164737_summary.csv` |
| E4 single delay_us=5 | 50000 | baseline | 49,963 (48,828–49,987) | 0.780 (0.244–12.035) | 0.793 / 6.498 | 1.562 (0.344–14.170) |  | `results/sweep_20261206-164737_summary.csv` |
| E4 single delay_us=10 | burst | optimized | 76,187 (75,927–77,423) | 24.836 (23.936–32.886) | 24.843 / 49.700 | 34.788 (30.133–42.067) | 5.0 (3.0–8.4) | `results/sweep_20261206-164742_summary.csv` |
| E4 single delay_us=10 | burst | baseline | 55,763 (55,742–56,444) | 73.927 (69.162–81.408) | 73.934 / 138.041 | 94.715 (92.704–101.272) |  | `results/sweep_20261206-164742_summary.csv` |
| E4 single delay_us=10 | 50000 | optimized | 50,028 (50,016–50,037) | 0.110 (0.099–0.160) | 0.114 / 5.970 | 0.274 (0.261–0.320) | 4.6 (1.4–8.4) | `results/sweep_20261206-164742_summary.csv` |
| E4 single delay_us=10 | 50000 | baseline | 49,577 (46,877–49,947) | 6.047 (0.296–25.174) | 6.058 / 9.981 | 6.749 (0.395–28.882) |  | `results/sweep_20261206-164742_summary.csv` |
| E4 single delay_us=25 | burst | optimized | 76,791 (75,448–76,922) | 28.183 (22.347–35.015) | 28.196 / 53.709 | 38.452 (33.376–48.527) | 3.5 (2.5–5.7) | `results/sweep_20261206-164747_summary.csv` |
| E4 single delay_us=25 | burst | baseline | 55,280 (54,893–56,566) | 77.847 (70.703–83.850) | 77.856 / 148.217 | 98.835 (93.806–102.847) |  | `results/sweep_20261206-164747_summary.csv` |
| E4 single delay_us=25 | 50000 | optimized | 50,009 (50,002–50,029) | 0.119 (0.116–0.119) | 0.124 / 2.472 | 0.305 (0.300–0.309) | 1.7 (0.8–3.2) | `results/sweep_20261206-164747_summary.csv` |
| E4 single delay_us=25 | 50000 | baseline | 48,221 (47,963–49,458) | 5.039 (4.333–14.073) | 5.054 / 19.106 | 9.888 (5.535–18.183) |  | `results/sweep_20261206-164747_summary.csv` |
| E4 single delay_us=50 | burst | optimized | 68,727 (68,375–70,637) | 48.441 (38.590–53.606) | 48.445 / 76.077 | 65.650 (54.452–70.102) | 3.2 (1.6–8.8) | `results/sweep_20261206-164752_summary.csv` |
| E4 single delay_us=50 | burst | baseline | 51,222 (50,812–51,476) | 95.718 (87.520–102.580) | 95.725 / 174.349 | 115.619 (110.554–120.348) |  | `results/sweep_20261206-164752_summary.csv` |
| E4 single delay_us=50 | 50000 | optimized | 50,016 (49,994–50,019) | 0.172 (0.160–0.174) | 0.183 / 5.572 | 0.378 (0.359–0.383) | 1.1 (0.4–2.5) | `results/sweep_20261206-164752_summary.csv` |
| E4 single delay_us=50 | 50000 | baseline | 45,665 (45,600–47,076) | 20.822 (13.134–28.966) | 20.831 / 43.376 | 29.561 (21.901–38.187) |  | `results/sweep_20261206-164752_summary.csv` |
| E4 single delay_us=100 | burst | optimized | 61,157 (61,146–61,977) | 59.284 (58.267–59.945) | 59.297 / 110.367 | 80.066 (79.626–80.680) | 4.2 (2.0–6.2) | `results/sweep_20261206-164758_summary.csv` |
| E4 single delay_us=100 | burst | baseline | 46,296 (46,099–46,957) | 105.232 (105.186–109.098) | 105.239 / 215.960 | 127.840 (127.318–131.359) |  | `results/sweep_20261206-164758_summary.csv` |
| E4 single delay_us=100 | 50000 | optimized | 49,998 (49,985–50,002) | 0.347 (0.322–0.353) | 0.362 / 8.772 | 0.545 (0.538–0.546) | 1.6 (1.3–2.4) | `results/sweep_20261206-164758_summary.csv` |
| E4 single delay_us=100 | 50000 | baseline | 42,962 (42,537–43,005) | 34.967 (33.862–36.942) | 34.980 / 65.775 | 45.832 (44.201–47.525) |  | `results/sweep_20261206-164758_summary.csv` |
| E4 disruptor_spin delay_us=0 | burst | optimized | 78,616 (75,087–80,878) | 0.114 (0.103–0.114) | 27.218 / 55.630 | 39.066 (33.044–43.438) | 10.7 (4.2–23.9) | `results/sweep_20261206-164803_summary.csv` |
| E4 disruptor_spin delay_us=0 | burst | baseline | 56,910 (54,075–56,925) | 77.373 (76.737–94.483) | 77.380 / 135.325 | 99.133 (98.000–112.513) |  | `results/sweep_20261206-164803_summary.csv` |
| E4 disruptor_spin delay_us=0 | 50000 | optimized | 50,091 (50,060–50,175) | 0.073 (0.071–0.074) | 0.097 / 0.879 | 0.269 (0.265–0.270) | 9.5 (5.0–14.4) | `results/sweep_20261206-164803_summary.csv` |
| E4 disruptor_spin delay_us=0 | 50000 | baseline | 49,445 (49,442–49,760) | 4.057 (2.087–6.636) | 4.071 / 9.553 | 4.900 (2.601–7.528) |  | `results/sweep_20261206-164803_summary.csv` |
| E4 disruptor_spin delay_us=25 | burst | optimized | 76,631 (52,113–77,803) | 0.130 (0.128–0.193) | 33.983 / 60.590 | 47.081 (42.949–82.879) | 4.6 (2.6–35.5) | `results/sweep_20261206-164808_summary.csv` |
| E4 disruptor_spin delay_us=25 | burst | baseline | 54,511 (40,476–55,246) | 88.492 (82.157–133.565) | 88.499 / 152.582 | 107.955 (102.737–138.718) |  | `results/sweep_20261206-164808_summary.csv` |
| E4 disruptor_spin delay_us=25 | 50000 | optimized | 50,049 (49,987–50,058) | 0.093 (0.092–0.093) | 0.125 / 2.393 | 0.314 (0.308–0.321) | 2.2 (0.8–3.3) | `results/sweep_20261206-164808_summary.csv` |
| E4 disruptor_spin delay_us=25 | 50000 | baseline | 47,509 (47,232–48,293) | 11.825 (8.703–17.365) | 11.846 / 26.243 | 16.228 (13.459–22.046) |  | `results/sweep_20261206-164808_summary.csv` |
| E4 disruptor_spin delay_us=100 | burst | optimized | 64,009 (63,722–64,833) | 0.198 (0.197–0.200) | 57.212 / 103.072 | 78.999 (73.390–79.548) | 2.5 (1.9–3.5) | `results/sweep_20261206-164813_summary.csv` |
| E4 disruptor_spin delay_us=100 | burst | baseline | 47,070 (46,618–47,125) | 104.721 (104.670–108.990) | 104.728 / 213.192 | 128.867 (128.286–132.502) |  | `results/sweep_20261206-164813_summary.csv` |
| E4 disruptor_spin delay_us=100 | 50000 | optimized | 50,038 (50,027–50,039) | 0.167 (0.167–0.168) | 0.341 / 2.646 | 0.558 (0.542–0.643) | 1.6 (1.2–2.5) | `results/sweep_20261206-164813_summary.csv` |
| E4 disruptor_spin delay_us=100 | 50000 | baseline | 41,894 (39,672–42,896) | 33.413 (30.831–57.387) | 33.422 / 77.562 | 46.548 (41.983–66.381) |  | `results/sweep_20261206-164813_summary.csv` |

