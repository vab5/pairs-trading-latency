# Round 2 re-run summary: feed decoupling, optimizations 6 and 7 (2026-12-06)

Apple M2 Pro, macOS 15.6, loopback. All runs used SKIP_LEDGER=1, with `caffeinate -i` around each batch. Each cell is the median across runs, with (min–max) where shown; completion p50/p99 are medians of the per-run percentiles.

**Equivalence: all 174 round-2 runs wrote equivalent=true** (30 feed-validation, 48 ladder, 60 colocation, 6 at 1 ms, 12 Disruptor+async, 6 Nagle, 12 fill race). Signals and z-scores were identical to the baseline client in every run.

## What changed

| Flag (env) | Values (default first) | What it does |
|---|---|---|
| `FEED_MODE` (`market_feed --send-mode`) | coupled \| decoupled | decoupled: each subscriber gets its own sender thread with a preallocated queue, so a slow client no longer blocks the feed for the other one. Event content and emit_ns are unchanged. The fill-race barrier works in both modes. |
| `OPT_METRICS` (`--metrics-mode`) | stream \| buffered | Opt 6a. buffered keeps each event's metrics in a plain struct in a preallocated vector and formats the whole CSV with `to_chars`/`%.10g` after the run. The output is byte-identical to stream mode (checked with `cmp` using the `PENG_METRICS_SELFTEST=1` writer). |
| `OPT_PARSE` (`--parse`) | baseline \| optimized | Opt 6b. Parses the MARKET line from `string_view` fields, with `from_chars` for integers. Apple clang 14 / libc++ has no `from_chars` for double, so prices use `strtod` on a stack copy. That is the same routine `std::stod` uses, so parsed values are bit-identical. The line reader advances an offset instead of erasing per line. |
| `OPT_ASYNC` (`--async`) | 0 \| 1 | Opt 7. The optimized client sends a pair and keeps processing market events, at most one pair in flight. Replies are drained with a nonblocking `recv` before each event, or `poll()` on both sockets when no market data is buffered. A signal that fires while a pair is outstanding is still computed and logged, but its orders are skipped (new CSV column `orders_skipped`). With `--ack-events` (fill race), the client finishes its pair before ACKing, so trials stay independent. |

Run IDs, summary CSVs and per-run folders are listed in `results/round2_logs/step1.log`, `step4.log` and `step4b.log`. Backups of every changed file are in `archive/backup_before_opt6_7/`.

### Measurement note (fixed during this round)

In buffered mode the first build stamped the client's run-end time after the deferred CSV write. That counted about 30 ms of post-run formatting against throughput, and made the all-on client look about 7% slower at 50 kHz. The client now stamps the end of the loop before the write and reports the write separately (`deferred_metrics_write_ms` in SUMMARY). For the runs already made, **every events/s figure in this file is recomputed from the per-event CSV**: events ÷ (last event's completion − first event's receive), with `scripts/loop_throughput.py`. For stream-mode runs this matches the client's own figure to within 0.01%. `summarize_runs.py` now writes it as `events_per_second_loop`.

## 1. Feed decoupling: coupled vs decoupled (burst, 20,000 events, window 4,096, tree, 3 runs each)

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| rolling=baseline orders=baseline nodelay=0 feed=coupled | optimized | 72,277 (71,795–74,714) | 89.098 (87.480–90.837) | 89.105 / 209.420 | 114.489 (112.924–117.487) | 0 (0–0) | `results/sweep_20261206-170359_summary.csv` |
| rolling=baseline orders=baseline nodelay=0 feed=coupled | baseline | 72,283 (72,021–74,586) | 87.855 (87.049–91.578) | 87.861 / 208.076 | 113.045 (112.524–118.593) |  | `results/sweep_20261206-170359_summary.csv` |
| rolling=baseline orders=baseline nodelay=0 feed=decoupled | optimized | 69,337 (64,357–73,800) | 102.460 (102.220–143.120) | 102.467 / 262.960 | 134.321 (131.623–173.705) | 0 (0–0) | `results/sweep_20261206-170402_summary.csv` |
| rolling=baseline orders=baseline nodelay=0 feed=decoupled | baseline | 69,396 (64,758–73,874) | 103.721 (101.377–141.448) | 103.728 / 262.729 | 133.770 (132.616–172.111) |  | `results/sweep_20261206-170402_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 feed=coupled | optimized | 74,736 (64,190–76,276) | 82.913 (81.534–134.330) | 82.920 / 202.516 | 108.220 (105.443–159.987) | 0 (0–0) | `results/sweep_20261206-170406_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 feed=coupled | baseline | 73,043 (62,185–74,734) | 85.717 (83.476–138.036) | 85.724 / 208.856 | 112.252 (108.584–164.841) |  | `results/sweep_20261206-170406_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 feed=decoupled | optimized | 74,306 (68,932–76,070) | 103.030 (98.710–123.552) | 103.037 / 242.127 | 132.254 (127.558–154.176) | 0 (0–0) | `results/sweep_20261206-170409_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 feed=decoupled | baseline | 72,853 (67,679–74,129) | 104.827 (101.171–126.243) | 104.834 / 247.088 | 134.661 (130.880–157.413) |  | `results/sweep_20261206-170409_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 feed=coupled | optimized | 121,687 (118,544–137,335) | 44.663 (42.458–57.356) | 44.663 / 100.840 | 57.753 (53.652–68.071) | 0 (0–0) | `results/sweep_20261206-170412_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 feed=coupled | baseline | 70,981 (70,515–74,293) | 88.596 (82.750–96.972) | 88.603 / 207.471 | 116.330 (106.602–122.803) |  | `results/sweep_20261206-170412_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 feed=decoupled | optimized | 126,854 (121,719–127,274) | 62.684 (59.146–65.391) | 62.684 / 133.293 | 79.555 (74.661–79.681) | 0 (0–0) | `results/sweep_20261206-170415_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 feed=decoupled | baseline | 71,652 (70,856–72,637) | 107.152 (103.285–108.211) | 107.159 / 251.694 | 135.169 (133.710–138.729) |  | `results/sweep_20261206-170415_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 feed=coupled | optimized | 121,027 (112,518–122,845) | 44.264 (43.668–59.978) | 44.264 / 100.938 | 59.967 (56.593–70.629) | 0 (0–0) | `results/sweep_20261206-170418_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 feed=coupled | baseline | 71,407 (67,412–71,899) | 91.956 (90.355–103.068) | 91.963 / 214.224 | 118.590 (117.941–131.796) |  | `results/sweep_20261206-170418_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 feed=decoupled | optimized | 125,366 (122,779–140,726) | 59.028 (54.334–62.195) | 59.028 / 135.016 | 73.153 (67.152–79.497) | 0 (0–0) | `results/sweep_20261206-170422_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 feed=decoupled | baseline | 71,581 (69,960–74,547) | 108.644 (98.260–110.542) | 108.650 / 253.355 | 139.342 (127.073–139.429) |  | `results/sweep_20261206-170422_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 feed=coupled | optimized | 110,981 (109,514–112,124) | 0.175 (0.129–0.682) | 0.176 / 2.792 | 0.133 (0.109–0.663) | 0 (0–0) | `results/sweep_20261206-170425_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 feed=coupled | baseline | 75,096 (70,905–76,124) | 36.376 (31.149–43.597) | 36.383 / 84.912 | 46.314 (44.216–56.785) |  | `results/sweep_20261206-170425_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 feed=decoupled | optimized | 129,373 (126,139–131,823) | 74.312 (66.295–74.716) | 74.312 / 131.813 | 85.329 (81.990–89.004) | 0 (0–0) | `results/sweep_20261206-170428_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 feed=decoupled | baseline | 75,632 (73,685–76,003) | 114.792 (109.691–114.876) | 114.799 / 240.297 | 141.458 (137.839–145.149) |  | `results/sweep_20261206-170428_summary.csv` |


**Reading.** Decoupling barely changes the optimized client's throughput (+3–5% without TCP_NODELAY, +17% with it, 111k → 129k). The client, not the feed, is the main limit.

It does change burst latency. In coupled mode the slow baseline client paced the feed at about 75k events/s, which the optimized client could keep up with. That explains the earlier 0.14–0.18 ms burst p50 with TCP_NODELAY. Decoupled, the feed runs at about 220k events/s, faster than either client, so both queue. **Burst latency therefore measures how far the feed outruns a client. Latency comparisons below use the 50 kHz feed.**

## 2. Optimization ladder (burst, decoupled feed, 20,000 events, window 4,096, tree, 8 runs per rung)

Rungs are cumulative: R0 none, R1 +opt 1, R2 +opt 2, R3 +TCP_NODELAY, R4 +opt 6 (buffered metrics + fast parse), R5 +opt 7 (async).

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| R0_none | optimized | 73,118 (71,830–74,830) | 102.948 (99.693–107.821) | 102.955 / 245.961 | 132.592 (128.389–136.047) | 0 (0–0) | `results/sweep_20261206-170531_summary.csv` |
| R0_none | baseline | 73,189 (71,516–75,106) | 103.947 (99.276–108.181) | 103.954 / 245.749 | 133.084 (127.951–136.454) |  | `results/sweep_20261206-170531_summary.csv` |
| R1_rolling | optimized | 114,140 (99,360–132,081) | 70.957 (60.001–94.971) | 70.958 / 146.220 | 92.972 (74.912–115.069) | 0 (0–0) | `results/sweep_20261206-170536_summary.csv` |
| R1_rolling | baseline | 67,783 (60,541–75,074) | 118.051 (102.725–143.575) | 118.058 / 264.402 | 149.098 (130.928–175.174) |  | `results/sweep_20261206-170536_summary.csv` |
| R2_orders | optimized | 126,607 (115,154–137,512) | 58.441 (56.976–70.286) | 58.441 / 132.227 | 73.575 (70.562–84.377) | 0 (0–0) | `results/sweep_20261206-170542_summary.csv` |
| R2_orders | baseline | 72,561 (68,587–75,680) | 104.130 (101.137–114.764) | 104.137 / 248.149 | 135.023 (129.451–145.232) |  | `results/sweep_20261206-170542_summary.csv` |
| R3_nodelay | optimized | 133,731 (124,375–144,579) | 65.066 (59.543–75.725) | 65.066 / 126.383 | 78.912 (72.118–87.788) | 0 (0–0) | `results/sweep_20261206-170548_summary.csv` |
| R3_nodelay | baseline | 76,226 (74,765–79,481) | 107.453 (102.146–116.404) | 107.460 / 237.100 | 136.423 (128.811–143.885) |  | `results/sweep_20261206-170548_summary.csv` |
| R4_opt6 | optimized | 190,359 (179,672–201,449) | 47.779 (43.765–53.873) | 47.781 / 82.521 | 55.444 (50.363–60.884) | 0 (0–0) | `results/sweep_20261206-170553_summary.csv` |
| R4_opt6 | baseline | 72,838 (71,098–75,817) | 118.428 (115.082–135.239) | 118.435 / 250.392 | 147.994 (140.754–160.503) |  | `results/sweep_20261206-170553_summary.csv` |
| R5_opt7 | optimized | 183,642 (161,429–198,309) | 46.687 (41.445–58.023) | 46.688 / 86.019 | 62.353 (46.979–76.355) | 140 (131–239) | `results/sweep_20261206-170559_summary.csv` |
| R5_opt7 | baseline | 67,701 (52,986–72,234) | 137.673 (116.425–225.456) | 137.680 / 270.270 | 166.485 (148.062–253.806) |  | `results/sweep_20261206-170559_summary.csv` |


**Reading.** Opt 1 (+56%) and opt 6 (+42% on top of R3: 134k → 190k events/s) are the two big throughput steps. Opt 6 removes the per-event ostream formatting and `write()` that profiling showed was 29% of the optimized client's samples.

In burst, opt 7 does not add throughput. 184k is within R4's range, and the client skipped about 140 of its 498 pairs because the previous pair was still in flight. The baseline client does not change between rungs, so its spread (medians 68k–76k per rung, single runs 53k–79k) is the run-to-run noise.

## 3. Colocation delay sweep: previous best vs all on (delay proxy, 20,000 events, window 4,096, tree, decoupled feed, 3 runs each)

PREV = opts 1+2 + TCP_NODELAY (stream metrics, baseline parse, sync orders). ALL = PREV + opt 6 + opt 7. "@50000" is the paced 50 kHz feed; "@burst" is unpaced. Delay is one way, on every client link, in both directions. The 0 µs row still pays the proxy's own hop of about 50–70 µs.

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| PREV delay_us=0 @burst | optimized | 61,587 (60,904–70,834) | 225.894 (185.358–229.643) | 225.894 / 302.242 | 241.999 (199.700–244.710) | 0 (0–0) | `results/sweep_20261206-170605_summary.csv` |
| PREV delay_us=0 @burst | baseline | 45,280 (45,239–49,753) | 271.620 (231.365–273.349) | 271.627 / 417.526 | 304.064 (262.249–305.317) |  | `results/sweep_20261206-170605_summary.csv` |
| PREV delay_us=0 @50000 | optimized | 49,988 (49,982–49,990) | 0.123 (0.120–0.128) | 0.126 / 2.038 | 0.278 (0.269–0.280) | 0 (0–0) | `results/sweep_20261206-170605_summary.csv` |
| PREV delay_us=0 @50000 | baseline | 49,981 (49,956–49,987) | 0.462 (0.380–2.051) | 0.475 / 3.415 | 0.572 (0.570–2.904) |  | `results/sweep_20261206-170605_summary.csv` |
| ALL delay_us=0 @burst | optimized | 126,349 (121,986–131,195) | 85.435 (83.187–102.423) | 85.436 / 137.060 | 90.204 (88.577–105.373) | 489 (488–490) | `results/sweep_20261206-170610_summary.csv` |
| ALL delay_us=0 @burst | baseline | 47,174 (40,962–48,786) | 245.411 (240.605–300.990) | 245.418 / 397.678 | 281.229 (270.826–339.262) |  | `results/sweep_20261206-170610_summary.csv` |
| ALL delay_us=0 @50000 | optimized | 49,986 (49,983–49,992) | 0.086 (0.082–0.086) | 0.087 / 3.603 | 0.260 (0.250–0.262) | 0 (0–0) | `results/sweep_20261206-170610_summary.csv` |
| ALL delay_us=0 @50000 | baseline | 49,965 (49,924–49,983) | 0.343 (0.260–0.422) | 0.357 / 3.651 | 0.436 (0.362–0.564) |  | `results/sweep_20261206-170610_summary.csv` |
| PREV delay_us=10 @burst | optimized | 66,104 (63,206–68,955) | 205.280 (192.013–218.989) | 205.280 / 277.328 | 220.036 (207.638–236.714) | 0 (0–0) | `results/sweep_20261206-170615_summary.csv` |
| PREV delay_us=10 @burst | baseline | 47,765 (46,005–49,105) | 247.154 (236.904–263.485) | 247.161 / 392.280 | 278.297 (269.081–294.252) |  | `results/sweep_20261206-170615_summary.csv` |
| PREV delay_us=10 @50000 | optimized | 49,987 (49,980–49,994) | 0.138 (0.126–0.139) | 0.142 / 2.310 | 0.298 (0.289–0.303) | 0 (0–0) | `results/sweep_20261206-170615_summary.csv` |
| PREV delay_us=10 @50000 | baseline | 49,961 (49,246–49,972) | 1.224 (0.999–11.946) | 1.238 / 6.509 | 1.733 (1.164–13.205) |  | `results/sweep_20261206-170615_summary.csv` |
| ALL delay_us=10 @burst | optimized | 121,495 (121,114–121,769) | 95.534 (84.415–112.709) | 95.535 / 143.691 | 101.514 (89.244–142.861) | 489 (487–491) | `results/sweep_20261206-170621_summary.csv` |
| ALL delay_us=10 @burst | baseline | 48,225 (46,683–48,563) | 244.692 (243.164–256.212) | 244.700 / 390.026 | 274.849 (273.251–287.461) |  | `results/sweep_20261206-170621_summary.csv` |
| ALL delay_us=10 @50000 | optimized | 49,985 (49,978–49,988) | 0.096 (0.093–0.097) | 0.098 / 3.182 | 0.290 (0.277–0.293) | 0 (0–1) | `results/sweep_20261206-170621_summary.csv` |
| ALL delay_us=10 @50000 | baseline | 49,940 (49,504–49,971) | 1.718 (0.451–3.001) | 1.732 / 7.129 | 2.108 (0.562–3.817) |  | `results/sweep_20261206-170621_summary.csv` |
| PREV delay_us=25 @burst | optimized | 64,456 (63,747–65,716) | 203.111 (194.585–205.228) | 203.111 / 286.616 | 220.520 (211.615–221.583) | 0 (0–0) | `results/sweep_20261206-170626_summary.csv` |
| PREV delay_us=25 @burst | baseline | 46,757 (46,640–47,483) | 247.479 (239.513–249.075) | 247.486 / 402.536 | 281.529 (273.791–283.438) |  | `results/sweep_20261206-170626_summary.csv` |
| PREV delay_us=25 @50000 | optimized | 49,988 (49,973–49,988) | 0.157 (0.157–0.191) | 0.163 / 4.062 | 0.342 (0.327–0.366) | 0 (0–0) | `results/sweep_20261206-170626_summary.csv` |
| PREV delay_us=25 @50000 | baseline | 48,036 (46,669–48,641) | 14.058 (4.149–14.970) | 14.071 / 20.276 | 18.016 (8.645–19.861) |  | `results/sweep_20261206-170626_summary.csv` |
| ALL delay_us=25 @burst | optimized | 125,390 (124,828–139,691) | 93.889 (87.588–100.183) | 93.890 / 138.355 | 122.141 (98.297–135.823) | 485 (482–489) | `results/sweep_20261206-170631_summary.csv` |
| ALL delay_us=25 @burst | baseline | 47,362 (47,275–47,717) | 243.378 (240.691–243.931) | 243.385 / 397.562 | 275.227 (271.366–276.633) |  | `results/sweep_20261206-170631_summary.csv` |
| ALL delay_us=25 @50000 | optimized | 49,984 (49,975–49,986) | 0.111 (0.110–0.114) | 0.112 / 4.840 | 0.323 (0.319–0.334) | 0 (0–1) | `results/sweep_20261206-170631_summary.csv` |
| ALL delay_us=25 @50000 | baseline | 48,775 (47,928–49,229) | 8.374 (4.054–17.580) | 8.390 / 12.823 | 11.425 (5.665–21.457) |  | `results/sweep_20261206-170631_summary.csv` |
| PREV delay_us=50 @burst | optimized | 45,869 (42,953–60,429) | 312.557 (208.886–342.025) | 312.558 / 412.287 | 333.876 (229.419–362.490) | 0 (0–0) | `results/sweep_20261206-170637_summary.csv` |
| PREV delay_us=50 @burst | baseline | 35,870 (34,440–44,734) | 361.889 (251.770–383.502) | 361.896 / 532.426 | 399.191 (287.218–420.334) |  | `results/sweep_20261206-170637_summary.csv` |
| PREV delay_us=50 @50000 | optimized | 49,969 (49,954–49,984) | 0.234 (0.220–0.322) | 0.246 / 4.656 | 0.424 (0.409–0.472) | 0 (0–0) | `results/sweep_20261206-170637_summary.csv` |
| PREV delay_us=50 @50000 | baseline | 45,068 (43,359–46,150) | 27.160 (15.085–27.618) | 27.181 / 49.061 | 37.533 (24.197–37.724) |  | `results/sweep_20261206-170637_summary.csv` |
| ALL delay_us=50 @burst | optimized | 127,249 (119,910–131,115) | 94.771 (93.836–98.416) | 94.771 / 136.138 | 100.187 (97.579–132.944) | 490 (488–490) | `results/sweep_20261206-170642_summary.csv` |
| ALL delay_us=50 @burst | baseline | 44,734 (43,263–44,889) | 255.962 (251.003–267.399) | 255.969 / 422.639 | 290.405 (287.248–302.499) |  | `results/sweep_20261206-170642_summary.csv` |
| ALL delay_us=50 @50000 | optimized | 49,984 (49,978–49,991) | 0.134 (0.132–0.135) | 0.136 / 6.022 | 0.393 (0.386–0.393) | 0 (0–0) | `results/sweep_20261206-170642_summary.csv` |
| ALL delay_us=50 @50000 | baseline | 46,361 (45,792–46,689) | 14.214 (12.309–24.368) | 14.229 / 32.535 | 21.949 (21.622–32.052) |  | `results/sweep_20261206-170642_summary.csv` |
| PREV delay_us=100 @burst | optimized | 52,233 (50,652–52,915) | 221.560 (218.291–238.833) | 221.561 / 356.258 | 250.228 (247.601–266.372) | 0 (0–0) | `results/sweep_20261206-170648_summary.csv` |
| PREV delay_us=100 @burst | baseline | 39,379 (38,709–40,187) | 268.779 (266.592–283.474) | 268.786 / 482.963 | 311.334 (308.783–326.725) |  | `results/sweep_20261206-170648_summary.csv` |
| PREV delay_us=100 @50000 | optimized | 49,958 (49,479–49,963) | 0.544 (0.523–0.641) | 0.556 / 3.126 | 0.746 (0.710–0.923) | 0 (0–0) | `results/sweep_20261206-170648_summary.csv` |
| PREV delay_us=100 @50000 | baseline | 41,313 (41,054–41,772) | 42.100 (40.729–45.347) | 42.119 / 84.007 | 53.560 (53.375–58.651) |  | `results/sweep_20261206-170648_summary.csv` |
| ALL delay_us=100 @burst | optimized | 118,553 (97,251–126,235) | 99.381 (91.055–137.465) | 99.381 / 147.350 | 147.867 (95.514–201.809) | 490 (490–497) | `results/sweep_20261206-170653_summary.csv` |
| ALL delay_us=100 @burst | baseline | 39,869 (35,748–40,051) | 278.410 (269.454–336.341) | 278.417 / 476.345 | 319.822 (312.154–377.514) |  | `results/sweep_20261206-170653_summary.csv` |
| ALL delay_us=100 @50000 | optimized | 49,965 (49,965–49,972) | 0.185 (0.182–0.186) | 0.187 / 5.653 | 0.544 (0.533–0.551) | 1 (1–4) | `results/sweep_20261206-170653_summary.csv` |
| ALL delay_us=100 @50000 | baseline | 42,601 (41,679–43,094) | 31.300 (29.477–34.242) | 31.318 / 69.235 | 41.936 (39.785–45.095) |  | `results/sweep_20261206-170653_summary.csv` |


**Reading at 50 kHz (the fair latency comparison).** Both optimized configs keep up with the feed (about 49,990 events/s, 0–4 skipped pairs).

Async lowers completion p50 at every delay, and the gap grows with delay:

| Delay | PREV p50 | ALL p50 | Reduction |
|---|---:|---:|---:|
| 0 µs | 126 µs | 87 µs | −31% |
| 50 µs | 246 µs | 136 µs | −45% |
| 100 µs | 556 µs | 187 µs | −66% |

The reason is that events arriving while a pair is in flight no longer wait behind that pair's round trip. Event-to-fill p50 is essentially unchanged (it is one round trip either way). The cost is a somewhat higher p99 (for example 3.6 vs 2.0 ms at 0 µs). The async loop polls the exchange socket once per event and keeps a core busy, which competes with the proxy and exchange threads on this 10-core laptop.

The baseline client (window 4,096, O(window) per event) falls behind the 50 kHz feed once delay is added, and its p50 reaches tens of milliseconds.

**Reading in burst: async is not comparable here.** In every proxied burst run, ALL skipped about 485–497 of its 498 pairs. Its orders took about 0.76 ms just to reach the exchange, compared with 37 µs in sync mode (see the next section). So its higher burst events/s mostly means it traded almost nothing. Burst throughput through the proxies is not a fair metric for async.

## 4. 1 ms delay, burst (delay proxy, 3 runs)

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| PREV delay_us=1000 @burst | optimized | 12,722 (12,549–12,723) | 650.607 (644.138–654.763) | 650.608 / 1533.134 | 832.419 (828.354–837.620) | 0 (0–0) | `results/sweep_20261206-170659_summary.csv` |
| PREV delay_us=1000 @burst | baseline | 11,626 (11,551–11,636) | 701.779 (690.989–708.151) | 701.785 / 1679.415 | 911.921 (902.652–931.244) |  | `results/sweep_20261206-170659_summary.csv` |
| ALL delay_us=1000 @burst | optimized | 122,848 (48,118–127,312) | 125.247 (100.303–142.503) | 125.247 / 140.916 | 132.529 (105.604–414.247) | 491 (490–497) | `results/sweep_20261206-170706_summary.csv` |
| ALL delay_us=1000 @burst | baseline | 11,350 (11,275–11,441) | 704.575 (696.827–772.682) | 704.590 / 1722.550 | 923.377 (910.461–970.618) |  | `results/sweep_20261206-170706_summary.csv` |

(The rows of this table were missing from the first version of this file; they were filled in on 2026-12-06 during the report accuracy check, from the same summary CSVs, with events/s recomputed from the per-event CSVs.)
| PREV delay_us=1000 | optimized | 12,722 (12,549–12,723) | 650.607 (644.138–654.763) | 650.608 / 1533.134 | 832.419 (828.354–837.620) | 0 (0–0) | `results/sweep_20261206-170659_summary.csv` |
| PREV delay_us=1000 | baseline | 11,626 (11,551–11,636) | 701.779 (690.989–708.151) | 701.785 / 1679.415 | 911.921 (902.652–931.244) |  | `results/sweep_20261206-170659_summary.csv` |
| ALL delay_us=1000 | optimized | 122,848 (48,118–127,312) | 125.247 (100.303–142.503) | 125.247 / 140.916 | 132.529 (105.604–414.247) | 491 (490–497) | `results/sweep_20261206-170706_summary.csv` |
| ALL delay_us=1000 | baseline | 11,350 (11,275–11,441) | 704.575 (696.827–772.682) | 704.590 / 1722.550 | 923.377 (910.461–970.618) |  | `results/sweep_20261206-170706_summary.csv` |


The previous best collapses to about 12.7k events/s because every signal blocks for a fill round trip of about 2.6–2.9 ms (the explanation in COLOCATION_DELAY_EXPERIMENT.md). Async removes that collapse (123k events/s), but only by skipping about 491 of 498 pairs.

So async trades signal coverage for throughput. With one pair in flight and multi-millisecond round trips, most signals in a burst cannot trade. That is a design limit of "one pair in flight", not a free win.

**Why so many skips?** One pair should need about 3 ms, and signals are about 300 µs apart, which would allow roughly 1 in 10 signals to trade. The observed rate is about 1 in 70. In burst, the async client never sleeps: four proxies (16 relay threads), the feed's sender threads and two busy clients oversubscribe the cores. The proxy threads that carry the async client's orders are then scheduled late. In the 0 µs burst run, the median order-to-exchange time was 758 µs against 37 µs for the sync client. This is a single-host artifact, but it is a real effect: a busy-polling client competes with its own network path when both share cores.

## 5. Disruptor+spin with async (delay proxy, 3 runs each)

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| ALL_disruptor_spin delay_us=0 @burst | optimized | 111,585 (102,016–111,725) | 110.581 (109.926–156.220) | 111.280 / 144.079 | 174.798 (169.198–175.042) | 497 (493–497) | `results/sweep_20261206-170712_summary.csv` |
| ALL_disruptor_spin delay_us=0 @burst | baseline | 45,422 (44,852–48,814) | 271.368 (244.563–273.974) | 271.375 / 415.705 | 301.138 (273.574–304.625) |  | `results/sweep_20261206-170712_summary.csv` |
| ALL_disruptor_spin delay_us=0 @50000 | optimized | 49,990 (49,987–49,994) | 0.093 (0.091–0.099) | 0.095 / 0.557 | 0.271 (0.270–0.280) | 0 (0–3) | `results/sweep_20261206-170712_summary.csv` |
| ALL_disruptor_spin delay_us=0 @50000 | baseline | 47,022 (46,758–48,067) | 14.435 (14.327–19.465) | 14.453 / 31.687 | 22.344 (17.632–24.353) |  | `results/sweep_20261206-170712_summary.csv` |
| ALL_disruptor_spin delay_us=100 @burst | optimized | 119,576 (114,664–125,940) | 90.505 (76.953–116.977) | 90.665 / 145.379 | 104.551 (96.097–122.847) | 491 (490–493) | `results/sweep_20261206-170718_summary.csv` |
| ALL_disruptor_spin delay_us=100 @burst | baseline | 39,625 (38,609–40,455) | 279.562 (270.046–286.769) | 279.569 / 479.851 | 322.101 (311.083–330.860) |  | `results/sweep_20261206-170718_summary.csv` |
| ALL_disruptor_spin delay_us=100 @50000 | optimized | 49,965 (49,962–49,968) | 0.189 (0.186–0.192) | 0.192 / 0.922 | 0.546 (0.536–0.551) | 3 (2–4) | `results/sweep_20261206-170718_summary.csv` |
| ALL_disruptor_spin delay_us=100 @50000 | baseline | 41,243 (40,942–41,663) | 44.449 (40.379–45.784) | 44.460 / 84.667 | 58.244 (53.099–63.430) |  | `results/sweep_20261206-170718_summary.csv` |


Compared with single-thread async at the same delay:

| Measure | Delay | Single + async | Disruptor + spin + async |
|---|---|---:|---:|
| 50 kHz p50 | 0 µs | 87 µs | 95 µs |
| 50 kHz p50 | 100 µs | 187 µs | 192 µs |
| 50 kHz p99 | 0 µs | 3.6 ms | 0.56 ms |
| 50 kHz p99 | 100 µs | 5.7 ms | 0.92 ms |

The median is the same, but **p99 is about 6× lower**. With async, the strategy thread has useful work to overlap (draining fills while the network thread keeps receiving), and the spinning consumer avoids wake-up delays. This is the first configuration where the Disruptor clearly helps. It costs two cores spinning.

## 6. Nagle at a 50 kHz feed (direct, decoupled feed, opts 1+2, 3 runs each)

| Condition | Client | Events/s | Queue p50 ms | Completion p50 / p99 ms | Fill p50 ms | Skipped pairs | Summary CSV |
|---|---|---:|---:|---:|---:|---:|---|
| nodelay=0 | optimized | 49,999 (49,998–50,000) | 0.038 (0.036–0.040) | 0.039 / 0.310 | 0.103 (0.103–0.104) | 0 (0–0) | `results/sweep_20261206-170804_summary.csv` |
| nodelay=0 | baseline | 49,982 (49,939–49,985) | 0.058 (0.055–0.059) | 0.066 / 0.807 | 0.130 (0.125–0.132) |  | `results/sweep_20261206-170804_summary.csv` |
| nodelay=1 | optimized | 49,995 (49,994–49,995) | 0.031 (0.030–0.031) | 0.032 / 0.227 | 0.092 (0.088–0.094) | 0 (0–0) | `results/sweep_20261206-170806_summary.csv` |
| nodelay=1 | baseline | 49,995 (49,994–49,995) | 0.044 (0.043–0.051) | 0.051 / 0.617 | 0.112 (0.109–0.115) |  | `results/sweep_20261206-170806_summary.csv` |


With TCP_NODELAY=1, event-to-fill p50 is 11 µs lower for the optimized client (103 → 92 µs) and 18 µs lower for the baseline (130 → 112 µs). That is the same direction and size as the exchange load test (RTT p50 45 → 40 µs, p99 72 → 58 µs).

## 7. Warm-up fill race (FILL_RACE_AFTER_WARMUP=1, window 4,096, 10,000 events, array book, delay proxy)

| Config | Delay µs | Run | Trials | Baseline full pairs | Optimized full pairs | Split | No fill | Optimized share | equivalent |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| opts 1+2 + NODELAY, decoupled feed | 0 | 1 | 5904 | 966 | 3625 | 1313 | 0 | 79.0% | true |
| opts 1+2 + NODELAY, decoupled feed | 0 | 2 | 5904 | 922 | 3632 | 1350 | 0 | 79.8% | true |
| opts 1+2 + NODELAY, decoupled feed | 0 | 3 | 5904 | 1031 | 3533 | 1340 | 0 | 77.4% | true |
| opts 1+2 + NODELAY, decoupled feed | 0 | **median** | | | | | | **79.0%** (77.4–79.8) | |
| opts 1+2 + NODELAY, decoupled feed | 50 | 1 | 5904 | 474 | 3534 | 1896 | 0 | 88.2% | true |
| opts 1+2 + NODELAY, decoupled feed | 50 | 2 | 5904 | 536 | 3488 | 1880 | 0 | 86.7% | true |
| opts 1+2 + NODELAY, decoupled feed | 50 | 3 | 5904 | 499 | 3478 | 1927 | 0 | 87.5% | true |
| opts 1+2 + NODELAY, decoupled feed | 50 | **median** | | | | | | **87.5%** (86.7–88.2) | |
| all on (+6, +7) | 0 | 1 | 5904 | 811 | 3999 | 1094 | 0 | 83.1% | true |
| all on (+6, +7) | 0 | 2 | 5904 | 765 | 4014 | 1125 | 0 | 84.0% | true |
| all on (+6, +7) | 0 | 3 | 5904 | 781 | 3927 | 1196 | 0 | 83.4% | true |
| all on (+6, +7) | 0 | **median** | | | | | | **83.4%** (83.1–84.0) | |
| all on (+6, +7) | 50 | 1 | 5904 | 421 | 3760 | 1723 | 0 | 89.9% | true |
| all on (+6, +7) | 50 | 2 | 5904 | 408 | 3769 | 1727 | 0 | 90.2% | true |
| all on (+6, +7) | 50 | 3 | 5904 | 372 | 3816 | 1716 | 0 | 91.1% | true |
| all on (+6, +7) | 50 | **median** | | | | | | **90.2%** (89.9–91.1) | |

All 12 runs had equivalent=true, and every one of the 5,904 trials per run completed with 0 no-fill trials. That confirms the ACK barrier keeps trials independent with async on (in race mode, async waits for its pair before ACKing, so it behaves synchronously).

The all-on client wins a larger share than the previous best: 83.4% vs 79.0% at 0 µs, and 90.2% vs 87.5% at 50 µs, with non-overlapping ranges. Because async is effectively off under the barrier, the gain comes from opt 6 (fast parse, no per-event formatting).

Note the decoupled-feed PREV share at 0 µs (79.0%) is lower than the earlier coupled-feed runs (`colo_race_warm_0us_*`, 87.2%; at 50 µs both feeds give 87.5%). In decoupled mode both clients receive each trial's event at the same moment from parallel sender threads. In coupled mode the event was sent to the two clients one after the other, alternating which went first.

## Not done in this round

- (Done afterwards: the all-on profile is in `results/profiling/PROFILING_SUMMARY.md`, section "All optimizations on".) No new `sample` profile with opt 6 on in this round. A 1,000,000-event profile run takes about 260 MB, which would have pushed free disk below the 2 GB limit. The ladder's throughput gain (+42%) measures opt 6's effect instead.
- The exchange still parses orders with `split()`/`stoll`. The optional exchange-side parse fix was not made, because profiling showed the exchange is 94–97% idle in end-to-end runs.

## Optimization 7b: multiple pairs in flight (`OPT_INFLIGHT=N`)

Setup: the optimized client has every optimization on, plus async orders with `--max-inflight N`. The feed is decoupled, TCP_NODELAY is on, and the delay proxy sits on every link. Each run uses window 4096, 20,000 events and the tree book, repeated 3 times. Coverage is pairs sent divided by entry signals. Events/s is the median with the min–max range in brackets. Latencies are medians of the per-run p50 and p99. Logs are in `results/round2_logs/inflight.log`, and the data is in `figures/data/h_inflight.csv` (from `scripts/inflight_table.py`).

| Condition | N | Events/s | Signals | Pairs sent | Skipped | Coverage | Completion p50 / p99 µs | Event-to-fill p50 / p99 µs | Exchange response p50 / p99 µs | equivalent |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|
| 50 kHz, 0 µs | 1 | 49,987 (49,986–49,992) | 498 | 498 | 0 | 100.0% (99.4–100.0) | 92 / 2,650 | 280 / 452 | 94 / 189 | 3/3 |
| 50 kHz, 0 µs | 2 | 49,992 (49,987–49,993) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 91 / 4,543 | 266 / 416 | 89 / 170 | 3/3 |
| 50 kHz, 0 µs | 4 | 49,994 (49,987–49,995) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 92 / 3,270 | 272 / 422 | 91 / 169 | 3/3 |
| 50 kHz, 0 µs | 8 | 49,986 (49,982–50,001) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 90 / 4,151 | 265 / 399 | 92 / 161 | 3/3 |
| 50 kHz, 0 µs | 16 | 49,990 (49,989–49,993) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 93 / 4,774 | 270 / 402 | 93 / 174 | 3/3 |
| 50 kHz, 100 µs | 1 | 49,961 (49,959–49,969) | 498 | 497 | 1 | 99.8% (99.4–99.8) | 189 / 6,191 | 545 / 686 | 182 / 249 | 3/3 |
| 50 kHz, 100 µs | 2 | 49,964 (49,961–49,977) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 187 / 7,706 | 543 / 691 | 180 / 262 | 3/3 |
| 50 kHz, 100 µs | 4 | 49,968 (49,959–49,970) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 189 / 6,357 | 543 / 691 | 182 / 258 | 3/3 |
| 50 kHz, 100 µs | 8 | 49,968 (49,963–49,979) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 189 / 6,569 | 544 / 700 | 181 / 258 | 3/3 |
| 50 kHz, 100 µs | 16 | 49,972 (49,966–49,976) | 498 | 498 | 0 | 100.0% (100.0–100.0) | 187 / 5,850 | 542 / 676 | 180 / 252 | 3/3 |
| burst, 0 µs | 1 | 124,248 (121,766–133,633) | 498 | 8 | 490 | 1.6% (1.4–2.4) | 89,960 / 139,919 | 99,586 / 142,120 | 1,230 / 15,041 | 3/3 |
| burst, 0 µs | 2 | 130,340 (121,841–132,294) | 498 | 28 | 470 | 5.6% (0.4–8.6) | 84,695 / 132,560 | 132,426 / 134,969 | 72 / 17,176 | 3/3 |
| burst, 0 µs | 4 | 119,095 (117,933–130,207) | 498 | 32 | 466 | 6.4% (0.8–11.8) | 108,544 / 146,584 | 132,540 / 149,969 | 87 / 14,665 | 3/3 |
| burst, 0 µs | 8 | 118,132 (111,486–126,276) | 498 | 56 | 442 | 11.2% (1.6–11.2) | 93,589 / 137,874 | 102,903 / 151,467 | 2,074 / 15,234 | 3/3 |
| burst, 0 µs | 16 | 124,150 (122,454–141,918) | 498 | 104 | 394 | 20.9% (20.9–25.5) | 86,088 / 139,674 | 100,387 / 143,146 | 1,792 / 15,916 | 3/3 |
| burst, 1000 µs | 1 | 121,815 (106,881–122,684) | 498 | 6 | 492 | 1.2% (0.6–1.2) | 112,519 / 142,976 | 124,863 / 146,529 | 2,652 / 15,448 | 3/3 |
| burst, 1000 µs | 2 | 118,306 (95,031–125,928) | 498 | 10 | 488 | 2.0% (1.6–2.8) | 108,933 / 147,797 | 125,138 / 150,814 | 2,424 / 16,640 | 3/3 |
| burst, 1000 µs | 4 | 117,546 (103,195–126,720) | 498 | 12 | 486 | 2.4% (0.8–5.6) | 101,293 / 136,752 | 159,520 / 168,534 | 3,658 / 10,103 | 3/3 |
| burst, 1000 µs | 8 | 122,742 (109,459–128,116) | 498 | 40 | 458 | 8.0% (6.4–10.4) | 103,623 / 142,599 | 123,965 / 145,550 | 5,557 / 15,383 | 3/3 |
| burst, 1000 µs | 16 | 125,328 (97,317–126,650) | 498 | 79 | 419 | 15.9% (9.6–16.1) | 108,423 / 138,322 | 116,505 / 142,466 | 5,852 / 17,278 | 3/3 |

All 60 runs had equivalent=true.

**How to read it**

**At 50 kHz, N does not matter.** Signals arrive about 40 events (about 0.8 ms) apart, and one round trip is under 0.2 ms. So one slot already covers every signal, and completion, fill and exchange response stay flat from N=1 to N=16.

**In burst, coverage grows roughly linearly with N but stays low.**
- At 0 µs, coverage is 1.6% at N=1 and 20.9% at N=16. At 1 ms it goes from 1.2% to 15.9%.
- Entry signals cluster: the median gap between them is only about 30–90 µs.
- An order takes milliseconds to reach the exchange. The order→exchange p50 is 1–4 ms at 0 µs and 6–9.5 ms at 1 ms, with p90 10–38 ms. The ideal would be about 37 µs and about 1 ms.
- Full coverage needs N ≈ round trip / signal gap, which here is in the hundreds.

**Why the round trip is so long: CPU oversubscription.** The burst feed and the busy-polling async client keep several cores fully busy. The delay-proxy threads carrying the client's own orders then wait to be scheduled. More slots also mean more simultaneous orders at the exchange: its response p99 sits at about 15 ms whatever N is.

**Latency figures in burst are backlog, not speed.** Burst fill p50 of about 100–160 ms is the time an event waits in the socket backlog. It does not improve with N. Events/s stays at about 118–130k for every N, so extra slots cost no throughput.

**Trade-off.** More pairs in flight buy signal coverage almost for free on this setup, but:
1. They multiply open risk: up to N unhedged pairs at once.
2. They add exchange queueing.
3. They cannot fix the real limit, which is cores.

On dedicated hardware (pinned cores, no co-located proxies) the round trip would shrink toward the 37 µs seen at 50 kHz, and a small N would cover burst too.

![In-flight trade-off](../figures/h_inflight_tradeoff.png)

## Round 3: techniques from Bilokon & Gunduz (2023), "C++ design patterns for low-latency applications including HFT"

New flags. All default to the old behavior; backups are in `archive/backup_before_warm/`.

| Flag (env) | Values (default first) | What it does |
|---|---|---|
| `OPT_ROLLING` (`--rolling`) | optimized \| baseline \| array \| unrolled | `array` is the paper's "fixed array": the O(window) recomputation over a contiguous ring instead of a deque. `unrolled` is the same with the loop unrolled into 4 independent accumulators (the paper's loop unrolling / SIMD idea; the compiler may vectorize it). |
| `OPT_WARM` (`--warm`) | off \| on | Cache warming. On every event that does not trade, the client builds a dummy order pair into a scratch buffer and parses a canned FILL and DONE reply with the real code, so the hot path stays in cache. Nothing extra is sent. |
| `OPT_IDLE` (`--idle`) | block \| spin | While waiting for the next market message, busy-poll the feed socket (nonblocking `recv`) instead of sleeping in `recv()`. With `--warm on`, the hot path is also re-warmed about every 10 µs while idle. |

Commands are in `results/round3_logs/warm.log`. The tables come from `python3 scripts/warm_table.py`, and the figure is `figures/i_paper_techniques.png`.

## A. O(window) variants vs O(1) (burst, decoupled feed, 20,000 events, window 4,096, 5 runs)

| Rolling mode | Events/s (loop) | Decision p50 / p99 µs | Speed-up of decision p50 vs baseline | Summary CSV |
|---|---:|---:|---:|---|
| baseline | 73,391 (72,193–74,368) | 6.875 / 8.375 | 1.0× | `results/sweep_20261206-180312_summary.csv` |
| array | 73,780 (73,512–74,046) | 6.834 / 8.334 | 1.0× | `results/sweep_20261206-180317_summary.csv` |
| unrolled | 108,619 (108,232–111,446) | 1.750 / 2.125 | 3.9× | `results/sweep_20261206-180321_summary.csv` |
| optimized | 128,356 (127,509–129,224) | 0.042 / 0.084 | 163.7× | `results/sweep_20261206-180325_summary.csv` |

## B. Cache warming × idle mode at 50 kHz (all on, direct, 20,000 events, window 4,096, 5 runs)

| Warm | Idle | Order path p50 / p99 µs | Send p50 µs | Event-to-fill p50 / p99 µs | Completion p50 / p99 µs | Summary CSV |
|---|---|---:|---:|---:|---:|---|
| off | block | 5.08 (5.04–5.21) / 14.50 | 4.17 | 91 (91–92) / 156 | 28 (28–28) / 113 | `results/sweep_20261206-180330_summary.csv` |
| off | spin | 5.12 (4.92–5.17) / 11.29 | 4.21 | 85 (82–89) / 175 | 21 (20–22) / 104 | `results/sweep_20261206-180335_summary.csv` |
| on | block | 5.12 (5.00–5.17) / 15.67 | 4.17 | 92 (91–100) / 195 | 29 (28–36) / 118 | `results/sweep_20261206-180340_summary.csv` |
| on | spin | 5.12 (4.79–5.21) / 9.92 | 4.33 | 85 (83–91) / 155 | 20 (20–25) / 109 | `results/sweep_20261206-180345_summary.csv` |

## C. Warm-up fill race (all on, delay proxy 0 µs, window 4,096, 10,000 events, array book, 3 runs)

| Warm | Idle | Run | Trials | Baseline full pairs | Optimized full pairs | Split | No fill | Optimized share | Optimized order path p50 µs | equivalent |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| off | block | 1 | 5904 | 742 | 3990 | 1172 | 0 | 84.3% | 4.792 | true |
| off | block | 2 | 5904 | 784 | 4069 | 1051 | 0 | 83.8% | 4.875 | true |
| off | block | 3 | 5904 | 775 | 3965 | 1164 | 0 | 83.6% | 4.917 | true |
| off | block | **median** | | | | | | **83.8%** (83.6–84.3) | | |
| off | spin | 1 | 5904 | 625 | 4562 | 717 | 0 | 88.0% | 4.708 | true |
| off | spin | 2 | 5904 | 578 | 4529 | 797 | 0 | 88.7% | 4.708 | true |
| off | spin | 3 | 5904 | 668 | 4518 | 718 | 0 | 87.1% | 4.792 | true |
| off | spin | **median** | | | | | | **88.0%** (87.1–88.7) | | |
| on | block | 1 | 5904 | 839 | 3911 | 1154 | 0 | 82.3% | 4.875 | true |
| on | block | 2 | 5904 | 784 | 4021 | 1099 | 0 | 83.7% | 4.958 | true |
| on | block | 3 | 5904 | 732 | 4012 | 1160 | 0 | 84.6% | 4.833 | true |
| on | block | **median** | | | | | | **83.7%** (82.3–84.6) | | |
| on | spin | 1 | 5904 | 612 | 4553 | 739 | 0 | 88.2% | 4.584 | true |
| on | spin | 2 | 5904 | 616 | 4580 | 708 | 0 | 88.1% | 4.625 | true |
| on | spin | 3 | 5904 | 571 | 4606 | 727 | 0 | 89.0% | 4.667 | true |
| on | spin | **median** | | | | | | **88.2%** (88.1–89.0) | | |

equivalent=true in 52 of 52 runs

**Reading**

**A. Loop unrolling helps the slow algorithm, but cannot replace the fast one.**
- A fixed contiguous array alone changes nothing (6.83 vs 6.88 µs): the deque was not the problem, because walking 4,096 doubles is prefetch-friendly either way.
- Unrolling into four accumulators makes the O(window) loop 3.9× faster (1.75 µs) and burst throughput +48% (73k → 109k events/s). It does this by breaking the floating-point add dependency chain.
- The O(1) running sums are still 42× faster than the unrolled loop (0.042 µs), and reach 128k events/s.
- This matches the paper's own pairs-trading result (fixed array + SIMD + unrolling + inlining: −87%). Fixing the algorithm beats optimizing the loop.

**B. Cache warming has no measurable effect.**
- With blocking waits, warm on vs off gives:
  - order path p50: 5.12 vs 5.08 µs
  - event-to-fill p50: 92 vs 91 µs
  - completion p50: 29 vs 28 µs

  All within run-to-run noise.
- The reason is visible in the breakdown: about 4.2 µs of the 5.1 µs order path is the `send()` system call, which is kernel work that no user-space warming can touch. Building the pair itself takes about 0.04 µs.

**Busy-polling the feed does help.**
- It cuts completion p50 from 28 to 21 µs and event-to-fill p50 from 91 to 85 µs, because the client no longer pays a thread wake-up for each event.
- Warm + spin matches spin alone (20 vs 21 µs; 85 vs 85 µs).

**C. Fill race: the same picture.**
- Warming with blocking waits: 83.7% (82.3–84.6) vs 83.8% (83.6–84.3) without. No change; the control also reproduces round 2's 83.4%.
- Busy-polling raises the optimized client's share to 88.0% (87.1–88.7). Spin + warm gives 88.2% (88.1–89.0). The ranges do not overlap with blocking, but they overlap each other.
- Split-leg trials fall from about 1,160 to about 720 per run, because the spinning client reacts sooner.

**Conclusion.** The part of "keep the hot path hot" that matters here is not the CPU caches but the thread's wake-up: sleeping in `recv()` costs microseconds, while the order-building code takes only tens of nanoseconds. The cost of spinning is one core kept fully busy, which §6.7 showed can hurt badly when cores are oversubscribed (burst through proxies).

Compile-time dispatch / `constexpr` was not implemented. The strategy code is about 2.5% of the event loop and its decision time (0.04 µs) is at the timer floor, so the gain could not be measured.
