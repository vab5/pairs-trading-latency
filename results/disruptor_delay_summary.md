| Network | Rate | Pipeline | Opt events/s | Opt completion p50 / p99 ms | Opt fill p50 ms | Base completion p50 ms | Summary CSV |
|---|---:|---|---:|---:|---:|---:|---|
| direct | 1000 | single+yield | 1,000 | 0.067 / 0.271 | 0.250 | 0.076 | `results/sweep_20261206-162620_summary.csv` |
| direct | 10000 | single+yield | 10,001 | 0.023 / 0.083 | 0.080 | 0.028 | `results/sweep_20261206-162620_summary.csv` |
<!-- direct 0 single yield: 210 s -->
| direct | 1000 | disruptor+yield | 1,000 | 0.054 / 0.163 | 0.164 | 0.052 | `results/sweep_20261206-162951_summary.csv` |
| direct | 10000 | disruptor+yield | 10,005 | 0.025 / 0.100 | 0.093 | 0.029 | `results/sweep_20261206-162951_summary.csv` |
<!-- direct 0 disruptor yield: 218 s -->
| direct | 1000 | disruptor+spin | 1,000 | 0.053 / 0.172 | 0.172 | 0.058 | `results/sweep_20261206-163330_summary.csv` |
| direct | 10000 | disruptor+spin | 10,005 | 0.025 / 0.091 | 0.089 | 0.029 | `results/sweep_20261206-163330_summary.csv` |
<!-- direct 0 disruptor spin: 35 s -->
| toxiproxy 0 ms | 1000 | single+yield | 1,000 | 0.140 / 0.491 | 0.476 | 0.149 | `results/sweep_20261206-163406_summary.csv` |
| toxiproxy 0 ms | 10000 | single+yield | 10,002 | 0.052 / 0.184 | 0.182 | 0.057 | `results/sweep_20261206-163406_summary.csv` |
<!-- toxiproxy 0 single yield: 36 s -->
| toxiproxy 0 ms | 1000 | disruptor+yield | 1,000 | 0.127 / 0.417 | 0.416 | 0.128 | `results/sweep_20261206-163443_summary.csv` |
| toxiproxy 0 ms | 10000 | disruptor+yield | 10,005 | 0.058 / 0.201 | 0.190 | 0.058 | `results/sweep_20261206-163443_summary.csv` |
<!-- toxiproxy 0 disruptor yield: 36 s -->
| toxiproxy 0 ms | 1000 | disruptor+spin | 1,000 | 0.104 / 0.318 | 0.325 | 0.107 | `results/sweep_20261206-163520_summary.csv` |
| toxiproxy 0 ms | 10000 | disruptor+spin | 10,007 | 0.047 / 0.183 | 0.177 | 0.052 | `results/sweep_20261206-163520_summary.csv` |
<!-- toxiproxy 0 disruptor spin: 36 s -->
| toxiproxy 1 ms | 1000 | single+yield | 1,000 | 1.148 / 3.555 | 3.554 | 1.158 | `results/sweep_20261206-163557_summary.csv` |
| toxiproxy 1 ms | 10000 | single+yield | 9,986 | 1.079 / 3.219 | 3.217 | 1.089 | `results/sweep_20261206-163557_summary.csv` |
<!-- toxiproxy 1 single yield: 35 s -->
| toxiproxy 1 ms | 1000 | disruptor+yield | 1,000 | 1.138 / 3.457 | 3.455 | 1.139 | `results/sweep_20261206-163633_summary.csv` |
| toxiproxy 1 ms | 10000 | disruptor+yield | 9,992 | 1.102 / 3.250 | 3.240 | 1.097 | `results/sweep_20261206-163633_summary.csv` |
<!-- toxiproxy 1 disruptor yield: 36 s -->
| toxiproxy 1 ms | 1000 | disruptor+spin | 1,000 | 1.109 / 3.353 | 3.358 | 1.113 | `results/sweep_20261206-163710_summary.csv` |
| toxiproxy 1 ms | 10000 | disruptor+spin | 9,991 | 1.079 / 3.228 | 3.228 | 1.090 | `results/sweep_20261206-163710_summary.csv` |
<!-- toxiproxy 1 disruptor spin: 36 s -->
| toxiproxy 2 ms | 1000 | single+yield | 1,000 | 2.169 / 6.627 | 6.632 | 2.179 | `results/sweep_20261206-163747_summary.csv` |
| toxiproxy 2 ms | 10000 | single+yield | 8,069 | 37.293 / 235.405 | 112.984 | 44.581 | `results/sweep_20261206-163747_summary.csv` |
<!-- toxiproxy 2 single yield: 37 s -->
| toxiproxy 2 ms | 1000 | disruptor+yield | 1,000 | 2.138 / 6.469 | 6.470 | 2.138 | `results/sweep_20261206-163825_summary.csv` |
| toxiproxy 2 ms | 10000 | disruptor+yield | 8,163 | 35.727 / 222.154 | 108.059 | 44.298 | `results/sweep_20261206-163825_summary.csv` |
<!-- toxiproxy 2 disruptor yield: 36 s -->
| toxiproxy 2 ms | 1000 | disruptor+spin | 1,000 | 2.106 / 6.337 | 6.340 | 2.109 | `results/sweep_20261206-163902_summary.csv` |
| toxiproxy 2 ms | 10000 | disruptor+spin | 8,130 | 36.022 / 226.846 | 109.242 | 44.073 | `results/sweep_20261206-163902_summary.csv` |
<!-- toxiproxy 2 disruptor spin: 37 s -->

equivalent=true in 72 of 72 runs
