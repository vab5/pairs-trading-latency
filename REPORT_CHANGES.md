# Report changes (accuracy check, 2026-12-06)

These edits are to FINAL_REPORT.md and related documents. Every number below was checked against its source: the summary CSVs, `results/*.md`, `figures/data/*.csv`, the per-run `comparison.txt` and `fill_race_summary.csv`, and the profiler output. No experiments were run for this check.

The pre-check versions are in `archive/backup_before_report_check/` (FINAL_REPORT.md, RESULTS.md, OPTIMIZATIONS.md, README.md and figures/).

## FINAL_REPORT.md

| Section | Old | New | Reason |
|---|---|---|---|
| Abstract | "including all 174 runs of the final round" | 236 final-round runs: 174 main, 60 pairs-in-flight and 2 all-on profiles | The in-flight study and the profiles were added after the text was written. |
| Abstract | (none) | One paragraph on pairs in flight (coverage 1.6% → 21% at N=16, limited by CPU) and one on the all-on profile (87% of the loop spent waiting; the metrics dump is the largest CPU cost left) | Newest results. |
| Abstract | "Two earlier conclusions turned out to be measurement artifacts", listing the coupled feed and the Toxiproxy collapse | "Four earlier readings were corrected": (a) coupled-feed 0.13 ms burst p50, so latency comparisons use 50 kHz; (b) the Toxiproxy collapse is the client blocking on each round trip, not an emulator artifact; (c) async burst throughput is not comparable; (d) the buffered-metrics timing bug, with events/s recomputed | The collapse was not an artifact, so the old heading was wrong. Points (c) and (d) were missing. |
| New, before §1 | (none) | Headline table, baseline vs all on: 20k-event burst events/s (8 runs), 1M-event burst events/s (1 run), 50 kHz completion and fill p50 (3 runs), warm-up fill-race share (3 × 5,904 trials), equivalence 236/236. Medians with min–max | Requested headline table. |
| §5 | (added in the previous step) | Subsection "Profile again with everything on" | New profile. |
| §6 ladder table | 73,114 (71,828–74,828); 114,134 (99,357–132,074); 126,601 (115,149–137,505); 133,724 (124,370–144,571) | 73,118 (71,830–74,830); 114,140 (99,360–132,081); 126,607 (115,154–137,512); 133,731 (124,375–144,579) | The report had the client's SUMMARY figures. The source table (`results/final_rerun_summary.md` §2, `figures/data/a_ladder.csv`) uses events/s recomputed from the CSVs. Percent changes are unchanged. |
| §6 ladder, +7 row | "within noise; about 140 of 498 pairs skipped" | "not comparable: within noise, and about 140 of 498 pairs skipped" | Correction (c). |
| §6 under the ladder | (none) | Note that events/s are recomputed from the per-event CSVs (§10) | Correction (d). |
| §6.4 correction | "burst p50 from about 37 ms to 0.13 ms" | "burst completion p50 … 0.13 ms; the round-2 coupled-feed rerun reproduced it: 0.13–0.18 ms", plus "burst latency is backlog, so latency comparisons use 50 kHz" | Correction (a), stated precisely. Source: OPTIMIZATIONS.md round-1 table; `final_rerun_summary.md` §1. |
| §6.7 cost | (none) | "Async burst throughput is therefore not comparable with the synchronous client's" | Correction (c). |
| §6.7 | "needs either more pairs in flight (with risk limits)" | adds a pointer to §6.7b | Cross-reference to the new result. |
| §7 point 3 | "4 connections reach about 98k, the knee" | "2 connections reach about 107k, the peak; 4 connections fall back to about 98k" | The old wording put the knee at 4 connections. The source (EXCHANGE_LOAD_EXPERIMENT.md) has the peak at 2. |
| §8.2 baseline | "Its p50 reaches tens of milliseconds by 25–100 µs" | "about 1–2 ms at 10 µs, 8–14 ms at 25 µs and 31–42 ms at 100 µs" | At 25 µs the medians are 8.4 and 14.1 ms, which is not "tens of ms". Source: `final_rerun_summary.md` §3. |
| §11 conclusion | (none) | Bullets on pairs in flight (21% at N=16; the limit is CPU) and on the all-on profile | Newest results. |
| §11 conclusion | "artifacts of the harness: the coupled feed, the burst collapse, and the deferred-write timing" | Four separate readings, with the collapse described as the synchronous design, not the emulator, and with async burst throughput added | Corrections (b) and (c). |
| §11 future work | Item 1 "Allow N pairs in flight…" and item 3 "Pin threads…" | Item 1 is now a test of the CPU-starvation explanation (blocking vs spinning). Pinning is folded into the multi-machine item. Item 3 is a real risk limit instead of a slot count | N pairs in flight is done (§6.7b). macOS cannot pin threads. |
| §11 future work | "Profile the all-on client" | "Make the deferred metrics dump cheaper" | The profile is done (§5). |
| Figure index | (g) without the all-on bar; no (h) | (g) mentions the all-on profile; (h) added | New figures. |

These numbers were checked and are unchanged:
- §2: 498 signals per 20k events.
- §4: proxy 50–70 µs, 160 µs late at 1 ms, 1–9 µs lateness.
- §6.1: 6.8 → 0.04 µs, +56%.
- §6.2: 10.4 → 5.6–6.0 µs.
- §6.3: book benchmark (`results/book_benchmark_mac.csv`).
- §6.4: Nagle table (`figures/data/b_nagle.csv`).
- §6.5: race 79 / 41 / 62% (`figures/data/d_fill_race.csv`); p99 0.56 vs 3.6 ms and 0.92 vs 5.7 ms.
- §6.6: 134k → 190k; race 79.0 → 83.4% and 87.5 → 90.2%.
- §6.7: 126/87, 246/136, 556/187 µs; p99 3.6 vs 2.0 ms; 758 vs 37 µs; 12.7k → 123k events/s and 7 of 498 (recomputed from `sweep_20261206-170659/170706`).
- §6.7b: table (`figures/data/h_inflight.csv`).
- §7: 26–28k, 76–79k, 107k, 200% CPU, 7–14 µs.
- §8.1: +80% / +9% / +3–4% / +0.2%; 13.9k / 12.5k; 498 × 2.9 ms.
- §9: race table and 15–50% split legs.
- §10.

## Figures

- All eight figures were regenerated with `scripts/make_figures.py`.
- All seven data CSVs in `figures/data/` came out byte-identical to the pre-check copies.
- Every figure and relative link in FINAL_REPORT.md resolves.

## Other documents

| File | Change | Reason |
|---|---|---|
| `results/final_rerun_summary.md` §4 (1 ms burst) | Filled in the four missing table rows from `sweep_20261206-170659_summary.csv` and `sweep_20261206-170706_summary.csv`, with events/s recomputed; added a dated note | The table header was there, but the rows were missing. |
| `results/final_rerun_summary.md` "Not done" | Points to the all-on profile | The profile was done later. |
| `OPTIMIZATIONS.md` | Dated note at the top: FINAL_REPORT.md is authoritative; lists five superseded claims (the opt-4 trade-off, the Disruptor burst p50, coupled-feed round-1 burst numbers, async burst throughput and the timing bug, the Linux first look) | Requested. The body is unchanged apart from link updates after the move to archive/. |
| `RESULTS.md` | Dated note at the top listing three caveats (coupled-feed burst latency, the 1 ms collapse cause, the early fill-race share) | Requested. The body is unchanged apart from link updates. |
| `results/profiling/PROFILING_SUMMARY.md` | Section "All optimizations on" (previous step) | New profile. |

## Folder tidy (same day)

- **Deleted (junk only):** `./.DS_Store` and `scripts/__pycache__/`.
- **Kept:** the Word lock file `~$oject_status.docx`. Word had `project_status.docx` open (checked with `lsof`), so it was left alone.
- **Moved with `mv` into `archive/`:**
  - `backup_before_disruptor/`, `backup_before_opt6_7/`, `backup_before_inflight/`, `backup_before_profile2/`, `backup_before_report_check/`
  - `results/20261204-21*` (5 folders) and `results/codex_*` (4 folders plus `codex_equivalence_summary.csv`), now in `archive/results/`
- **Ledger:** `scripts/build_run_ledger.py` now also indexes `archive/results/`. EXPERIMENT_LOG.md was rebuilt and still lists 606 run folders, with links pointing into `archive/results/`.
- **Links updated:** `OPTIMIZATIONS.md` and `results/final_rerun_summary.md` now point backup references to `archive/`.
- **New script:** `scripts/check_links.py` checks every relative Markdown link, skipping the frozen `archive/backup_before_*` snapshots. Result: 0 broken.
- **README.md** was rewritten as a guide for the grader. The original is in `archive/backup_before_report_check/README.md`.
- **Build and tests:** `make` and `make test` pass (book equivalence: 58,856 orders, 0 mismatches). All run scripts pass `bash -n`, and all Python scripts compile.
- **`.gitignore`:** the project is not a git repository, so `.gitignore` has no effect. Note that it lists `/results/`, so if the project is ever committed to git, the results would be left out.

## Round 3 additions (same day)

These are new results, not corrections:
- **FINAL_REPORT.md:**
  - new §6.8, "Techniques from the literature" (Bilokon & Gunduz 2023: loop unrolling, cache warming, busy-polling)
  - one paragraph in the abstract and one conclusion bullet
  - the headline equivalence row now adds 52 of 52 round-3 runs
  - figure (i) in the index
- **results/final_rerun_summary.md:** new "Round 3" section with tables A–C.
- **OPTIMIZATIONS.md:** new "Round 3" flag table.
- **README.md:** flags `OPT_WARM`, `OPT_IDLE`, and `OPT_ROLLING=array|unrolled`, plus the command for these runs.
- **New code and scripts:** `scripts/warm_table.py` and the `fig_warm` function in `scripts/make_figures.py`.
- **Backups:** `archive/backup_before_warm/`.

## Completeness pass and quick start (same day)

This pass added material, not corrections. Every number was copied or derived from the source documents listed. The pre-edit copy is `archive/backup_before_warm/FINAL_REPORT.before_complete.md`.

| Where in FINAL_REPORT.md | Added | Source |
|---|---|---|
| New section before the abstract | **Quick start**, with six parts: Q1 setup (processes, strategy, what a run writes), Q2 goals and working rules, Q3 what is measured (every timestamp and every derived metric, checked against `src/strategy_client.cpp`), Q4 workload settings and terms, including an optimization/flag table, Q5 how to read the numbers, and Q6 a catalogue of all 18 experiments (E1–E18) with runs, main result and section | code, all experiment documents |
| §6 intro | Pointer to §6.9 | — |
| §6.1 | Round-1 window-256 load and book sweep (E2, 30 runs) and window-4,096 direct stress (E3), with analysis | RESULTS.md |
| §6.2 | Linux order-path numbers and the Mac opt-2-alone run | OPTIMIZATIONS.md |
| §6.3 | End-to-end match times at 128 levels | OPTIMIZATIONS.md |
| §6.4 | Coupled-feed numbers behind the apparent TCP_NODELAY trade-off (E8, E10) | OPTIMIZATIONS.md, results/repetitions_summary.md |
| §6.5 | All Disruptor measurements: Linux first look, Mac 3-run table with handoff times, 3-run and 8-run races, and the 72-run Disruptor-under-Toxiproxy sweep (E11), with analysis | OPTIMIZATIONS.md, results/repetitions_summary.md, results/disruptor_delay_summary.md |
| New §6.9 | Earlier ladders (E8, E10) and the feed-decoupling experiment (E15 §1), with the explanation of why the final ladder uses a decoupled feed | same, results/final_rerun_summary.md §1 |
| §7 | Capacity table by connections and orders in flight, plus offered-load, sweep-cost and Nagle results | EXCHANGE_LOAD_EXPERIMENT.md |
| §8.1 | First Toxiproxy check (E4), the window-256 delay sweep (E5) and the window-4,096 delay sweep (E6), with the signals × round-trip check for each delay | RESULTS.md, NETWORK_DELAY_EXPERIMENT.md, LARGE_WINDOW_NETWORK_EXPERIMENT.md |
| §8.2 | First (coupled-feed) colocation sweep (E14) and the final-round PREV vs ALL table at 50 kHz, with analysis | COLOCATION_DELAY_EXPERIMENT.md, results/final_rerun_summary.md §3 |
| §9 | The results table now lists every race run in order (E4, E7, Linux, E9, E10, E14, E15, E18), with split-trial shares. A three-part analysis and a paragraph on split legs replace the old interpretation | RESULTS.md, OPTIMIZATIONS.md, results/repetitions_summary.md, COLOCATION_DELAY_EXPERIMENT.md, results/final_rerun_summary.md |

Derived figures, such as race shares and split percentages computed from the win counts, and the per-signal round trip computed as events ÷ events/s ÷ 498, were computed in Python from the counts in the sources. `scripts/check_links.py` reports 0 broken links.
