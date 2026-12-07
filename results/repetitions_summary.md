# Repetition summary (2026-12-06, Apple M2 Pro)

Cells are median (min–max) across runs. Burst feed (rate 0), 20,000 events, window 4,096, tree book. Each run is one row per client in the summary CSV.

## A1: optimization ladder (8 runs per condition)

| Condition (optimized client) | Client | Events/s | Completion p50 ms | Completion p99 ms | Runs | Summary CSV |
|---|---|---:|---:|---:|---:|---|
| rolling=baseline orders=baseline nodelay=0 | baseline | 73,154 (71,367–74,160) | 86.243 (84.107–88.456) | 206.132 (202.812–215.381) | 8 | `results/sweep_20261206-155816_summary.csv` |
| rolling=baseline orders=baseline nodelay=0 | optimized | 72,972 (71,507–73,632) | 86.241 (84.526–89.338) | 206.940 (203.803–214.803) | 8 | `results/sweep_20261206-155816_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 | baseline | 74,974 (74,257–76,832) | 82.600 (79.656–85.135) | 201.686 (198.045–203.961) | 8 | `results/sweep_20261206-160101_summary.csv` |
| rolling=baseline orders=optimized nodelay=0 | optimized | 76,916 (75,921–78,391) | 79.796 (77.362–83.423) | 195.353 (193.354–198.585) | 8 | `results/sweep_20261206-160101_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 | baseline | 75,438 (72,674–76,239) | 84.850 (82.282–85.494) | 198.630 (193.768–208.624) | 8 | `results/sweep_20261206-160357_summary.csv` |
| rolling=optimized orders=baseline nodelay=0 | optimized | 131,812 (125,532–137,892) | 44.159 (39.969–45.669) | 87.806 (80.187–94.515) | 8 | `results/sweep_20261206-160357_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 | baseline | 74,586 (73,048–75,152) | 84.893 (83.006–88.197) | 202.152 (201.044–205.521) | 8 | `results/sweep_20261206-160707_summary.csv` |
| rolling=optimized orders=optimized nodelay=0 | optimized | 135,662 (132,645–145,004) | 40.972 (37.173–43.817) | 83.210 (75.541–86.555) | 8 | `results/sweep_20261206-160707_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 | baseline | 72,824 (70,694–74,993) | 30.422 (26.619–34.293) | 83.427 (78.793–90.544) | 8 | `results/sweep_20261206-161029_summary.csv` |
| rolling=optimized orders=optimized nodelay=1 | optimized | 105,348 (98,862–112,264) | 0.139 (0.079–0.329) | 7.932 (3.654–9.349) | 8 | `results/sweep_20261206-161029_summary.csv` |

## A2: fill race (8 runs per pipeline, 500 trials, array book, TCP_NODELAY=1)

Optimized share = optimized full-pair wins / (baseline + optimized full-pair wins).

| Pipeline | Optimized share median (min–max) | Per-run baseline / optimized / split | Folders |
|---|---:|---|---|
| single, yield | 79.5 (72.0–83.5) % | 87/224/189; 81/241/178; 63/253/184; 81/247/172; 62/270/168; 75/281/144; 57/288/155; 62/286/152 | `results/race8_single_yield_1..8` |
| disruptor, yield | 40.7 (31.0–42.4) % | 176/126/198; 182/99/219; 191/133/176; 177/109/214; 178/131/191; 185/131/184; 171/77/252; 181/122/197 | `results/race8_disruptor_yield_1..8` |
| disruptor, spin | 62.4 (56.0–66.2) % | 105/206/189; 103/174/223; 115/187/198; 116/188/196; 103/182/215; 120/203/177; 123/179/198; 132/168/200 | `results/race8_disruptor_spin_1..8` |

All 64 runs (40 ladder + 24 race) wrote equivalent=true in comparison.txt: zero signal and z-score mismatches.

Notes:
- The ladder conditions without TCP_NODELAY ran first, in the order shown, each as one block of 8 runs; the TCP_NODELAY=1 block ran last. The baseline client is identical in every condition, so its spread (about 71k-77k events/s) shows the run-to-run noise.
- Fill-race runs use the default window (16) and force the signal from the first event, so they measure the order path and thread hand-off, not the rolling-window computation.
- Console output: results/disruptor_logs/partA.log.
