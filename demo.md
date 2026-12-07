# Live demo (3–4 minutes)

The demo is one command. It builds the project and checks the order books. Then it runs a short baseline-vs-optimized burst with the identical-decision check, a fill race, and an optimization ladder that turns flags on one at a time.

```bash
./demo.sh --pause
```

`--pause` waits for Enter before each section, so you can talk first and then run it. Without it, the whole demo runs straight through in about 25 seconds.

Other options:

- `--quick` does one run per ladder cell, which takes about 10 s.
- `--reps N` does N runs per cell and shows the median. The default is 3.

The script keeps the Mac awake with `caffeinate -i`. It refuses to start in three cases:

- another experiment is running
- ports 7410–7422 are in use
- less than 2.3 GB is free

It writes everything to `demo_runs/<timestamp>/`. It never writes to `results/` and never rebuilds `EXPERIMENT_LOG.md`. It gzips the per-event CSVs, so one demo takes about 55 MB.

The run settings are the report's: 20,000 events, window 4,096, decoupled feed, loopback TCP. Every number is a fresh measurement, so expect run-to-run variation. Burst throughput varies by about 5–15%.

## Before you present

1. Close heavy apps (browser tabs, video calls, Spotlight indexing). The clients share the CPU with everything else.
2. Run `./demo.sh --quick` once. This warms the build and the disk cache and confirms the ports are free.
3. Make the terminal wide (at least 100 columns), use a large font, and use a dark theme. The ✓ marks are green.

## Talk track

| Time      | Section          | What to say                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| --------- | ---------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 0:00–0:30 | **0. Setup**     | "One script builds the feed, the two strategy clients and the mock exchange. It also checks that the three order-book implementations give identical fills on 58,856 random orders. Everything runs on this laptop over loopback TCP."                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| 0:30–1:15 | **1. Burst**     | "The feed sends 20,000 price updates as fast as it can, and both clients get the same stream. The optimized client gets through about 2.5× more events per second. Its decision step drops from about 5 µs to 0.04 µs, because the rolling statistics are O(1) instead of a loop over 4,096 values. The two checks at the bottom matter most: every event is compared, both clients made the same 498 trade decisions with the same z-scores to the last bit, and they got the same fills. The optimizations change cost, never behaviour."                                                                                                                                                                     |
| 1:15–2:00 | **2. Fill race** | "Now there is only one unit of liquidity per trial, and both clients send the same order pair at the same moment. A fair coin would give each client 50%. The optimized client gets the full pair about 90% of the time. The splits are the dangerous case: each client gets one leg, which leaves an unhedged position."                                                                                                                                                                                                                                                                                                                                                                                       |
| 2:00–3:30 | **3. Ladder**    | "This turns the flags on one at a time in the optimized client. The baseline client runs next to it as the control. The first row is the same code in both clients, so it is our noise floor. O(1) rolling statistics nearly double throughput. The order path adds a little. Turning off Nagle doesn't help a burst, because the feed now sends one packet per event, but it lowers latency. Cheap metrics and parsing are the second big step. The array order book changes nothing end to end, because matching is under a microsecond of a ~40 µs round trip. Spinning instead of sleeping cuts the paced latency by about a quarter. The decisions column shows that every one of these runs was checked." |
| 3:30–4:00 | Wrap-up          | "Two changes did most of the work: O(1) statistics, and taking formatting and allocation off the per-event path. The rest only matters for latency, or not at all. The report has 3–8 runs per condition and the full analysis."                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |

## Example output (M2 Pro, 10 cores)

These come from tested runs on this Mac. Your numbers will differ; burst throughput varies by 5–15% from run to run.

```
== 1. Burst: baseline vs optimized ==
                              baseline     optimized
  events/s                      84,756       210,339   (2.5x)
  decision p50 (µs)              4.917         0.041
  order path p50 (µs)              8.9           4.5
  trade signals                    498           498
  orders filled                    996           996
  ✓ identical decisions: 20000 events paired, 0 signal mismatches, 0 z-score mismatches (max |Δz| = 0)
  ✓ identical fills: 0 fill-quantity mismatches

== 2. Fill race ==
  trials (one unit of liquidity each): 5,904
  optimized got the full pair :  5,349  (90.6%)
  baseline got the full pair  :    267  (4.5%)
  split (one leg each)        :    288  (4.9%)  <- unhedged position

== 3. Optimization ladder ==
  step (cumulative)           burst events/s  vs none   50 kHz completion p50  decisions
  none (= baseline code)             101,721    1.00x                 47.6 µs     ✓ same
  + O(1) rolling stats               190,692    1.87x                 34.0 µs     ✓ same
  + order path                       201,538    1.98x                 32.5 µs     ✓ same
  + TCP_NODELAY                      182,852    1.80x                 27.8 µs     ✓ same
  + metrics & parsing                237,052    2.33x                 24.7 µs     ✓ same
  + BOOK=array                       248,339    2.44x                 24.5 µs     ✓ same
  + idle spin                        236,481    2.32x                 18.2 µs     ✓ same
```

## What each section runs

All three sections call `scripts/run_local.sh` with these settings. `scripts/demo_summary.py` then prints the summaries.

| Section   | Settings                                                                                                                                                                                                                                                  |
| --------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Burst     | `EVENTS=20000 WINDOW=4096 FEED_MODE=decoupled TCP_NODELAY=1 OPT_METRICS=buffered OPT_PARSE=optimized` (O(1) rolling and the order path are on by default)                                                                                                 |
| Fill race | `EVENTS=10000 WINDOW=4096 BOOK=array FILL_RACE=1 FILL_RACE_AFTER_WARMUP=1` plus the burst flags, `OPT_ASYNC=1 OPT_IDLE=spin`. Direct connections, 5,904 trials after the window fills                                                                     |
| Ladder    | Each step adds flags to the previous one: `OPT_ROLLING`, `OPT_ORDERS`, `TCP_NODELAY=1`, `OPT_METRICS=buffered OPT_PARSE=optimized`, `BOOK=array`, `OPT_IDLE=spin`. Each cell runs a burst (throughput) and a 50 kHz paced feed (`RATE_HZ=50000`, latency) |

How the ladder is measured:

- **Throughput** is recomputed from the per-event CSVs, as in the report. This keeps buffered metrics from being charged for the CSV they write after the run.
- **Latency** is the optimized client's event-to-completion p50 at 50 kHz.
- `TCP_NODELAY` and `BOOK` apply to every process, so they also affect the baseline client.

## Why the numbers differ from the report

The demo is faster to run and simpler than the report's setup:

- **Single machine, few repeats.** The report uses 3–8 runs per condition. The demo uses 3, or 1 with `--quick`.
- **Direct connections.** The report's 50 kHz latency table (357 → 87 µs) used a 0 µs delay proxy on every link as its control. The proxy hop adds about 50–70 µs. The demo connects directly, so its 50 kHz latencies are lower (about 45 → 18 µs).
- **The burst ratio is similar** to the report's 2.6× (about 2.3–2.8× here). The fill race lands in the report's 83–90% range.

## If something goes wrong

| Message                         | Fix                                                                                                                 |
| ------------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| `another experiment is running` | Wait for it to finish, or stop it. Runs share ports and cores.                                                      |
| `ports 7410-7422 are in use`    | A previous run left a process behind. Run `pkill -x market_feed; pkill -x mock_exchange; pkill -x strategy_client`. |
| `run <name> failed`             | The last 15 lines of that run's log are printed. The full log is in `demo_runs/<timestamp>/logs/`.                  |
| Numbers look slow               | Close other apps and run again. Battery saver and thermal throttling both lower burst throughput.                   |
