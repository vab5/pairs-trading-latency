#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
EVENTS="${EVENTS:-10000}"
REPETITIONS="${REPETITIONS:-5}"
RATES="${RATES:-1000 10000 0}"
NETWORK_MODE="${NETWORK_MODE:-direct}"
BOOKS="${BOOKS:-tree bounded}"
DELAY_MS="${DELAY_MS:-0}"
JITTER_MS="${JITTER_MS:-0}"
DELAY_US="${DELAY_US:-0}"
JITTER_US="${JITTER_US:-0}"
SWEEP_ID="$(date +%Y%m%d-%H%M%S)"
RUN_DIRS=()

for book in $BOOKS; do
  for rate in $RATES; do
    for rep in $(seq 1 "$REPETITIONS"); do
      RUN_ID="sweep_${SWEEP_ID}_${NETWORK_MODE}_${book}_${rate}hz_${rep}"
      echo "Run $RUN_ID: events=$EVENTS rate_hz=$rate network=$NETWORK_MODE book=$book delay_ms=$DELAY_MS delay_us=$DELAY_US"
      EVENTS="$EVENTS" RATE_HZ="$rate" NETWORK_MODE="$NETWORK_MODE" BOOK="$book" \
        DELAY_MS="$DELAY_MS" JITTER_MS="$JITTER_MS" DELAY_US="$DELAY_US" JITTER_US="$JITTER_US" SKIP_LEDGER="${SKIP_LEDGER:-0}" RUN_ID="$RUN_ID" \
        WINDOW="${WINDOW:-16}" LEVELS="${LEVELS:-2}" DEPTH="${DEPTH:-1000000}" QTY="${QTY:-1}" \
        OPT_ROLLING="${OPT_ROLLING:-optimized}" OPT_ORDERS="${OPT_ORDERS:-optimized}" OPT_PIPELINE="${OPT_PIPELINE:-single}" OPT_WAIT="${OPT_WAIT:-yield}" TCP_NODELAY="${TCP_NODELAY:-0}" \
        OPT_METRICS="${OPT_METRICS:-stream}" OPT_PARSE="${OPT_PARSE:-baseline}" OPT_ASYNC="${OPT_ASYNC:-0}" OPT_INFLIGHT="${OPT_INFLIGHT:-1}" OPT_WARM="${OPT_WARM:-off}" OPT_IDLE="${OPT_IDLE:-block}" FEED_MODE="${FEED_MODE:-coupled}" \
        "$PROJECT_DIR/scripts/run_local.sh"
      RUN_DIRS+=("$PROJECT_DIR/results/$RUN_ID")
    done
  done
done

python3 "$PROJECT_DIR/scripts/summarize_runs.py" \
  --output "$PROJECT_DIR/results/sweep_${SWEEP_ID}_summary.csv" \
  "${RUN_DIRS[@]}"

# SKIP_LEDGER=1 skips the EXPERIMENT_LOG.md rebuild (for long batches;
# rebuild once afterwards with scripts/build_run_ledger.py).
if [[ "${SKIP_LEDGER:-0}" != "1" ]]; then
  python3 "$PROJECT_DIR/scripts/build_run_ledger.py" \
    --output "$PROJECT_DIR/EXPERIMENT_LOG.md"
fi
