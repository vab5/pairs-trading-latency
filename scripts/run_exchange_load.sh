#!/usr/bin/env bash
# Exchange-only load test: starts mock_exchange alone, drives it with
# build/bin/exchange_loadgen, and saves logs and settings to
# results/exchange_load_<timestamp>_<conditions>/.
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
BOOK="${BOOK:-tree}"
LEVELS="${LEVELS:-2}"
DEPTH="${DEPTH:-1000000000000}"     # very deep so liquidity never runs out
CONNECTIONS="${CONNECTIONS:-1}"
WINDOW="${WINDOW:-1}"
RATE="${RATE:-0}"
ORDERS="${ORDERS:-50000}"           # per connection
WARMUP="${WARMUP:-2000}"            # per connection
SYMBOL="${SYMBOL:-ALPHA}"
LEVELS_SWEEP="${LEVELS_SWEEP:-1}"
QTY="${QTY:-1}"
RESET_EVERY="${RESET_EVERY:-0}"
RESET_DEPTH="${RESET_DEPTH:-$DEPTH}"
TCP_NODELAY="${TCP_NODELAY:-1}"
PORT="${PORT:-7520}"
PER_ORDER_CSV="${PER_ORDER_CSV:-0}"
export PENG_TCP_NODELAY="$TCP_NODELAY"

CONDITIONS="${BOOK}_L${LEVELS}_c${CONNECTIONS}_w${WINDOW}_r${RATE}_q${QTY}_s${LEVELS_SWEEP}_nd${TCP_NODELAY}"
RUN_ID="${RUN_ID:-exchange_load_$(date +%Y%m%d-%H%M%S)_${CONDITIONS}}"
RUN_DIR="$PROJECT_DIR/results/$RUN_ID"
if [[ -e "$RUN_DIR" ]]; then
  echo "Refusing to overwrite existing $RUN_DIR" >&2
  exit 1
fi
mkdir -p "$RUN_DIR"

make -C "$PROJECT_DIR" build/bin/mock_exchange build/bin/exchange_loadgen >/dev/null

cat >"$RUN_DIR/run_config.txt" <<EOF
book=$BOOK
levels=$LEVELS
depth=$DEPTH
connections=$CONNECTIONS
window=$WINDOW
rate=$RATE
orders_per_connection=$ORDERS
warmup_per_connection=$WARMUP
symbol=$SYMBOL
levels_sweep=$LEVELS_SWEEP
qty=$QTY
reset_every=$RESET_EVERY
reset_depth=$RESET_DEPTH
tcp_nodelay=$TCP_NODELAY
port=$PORT
EOF

EXCHANGE_PID=""
SAMPLER_PID=""
cleanup() {
  if [[ -n "$SAMPLER_PID" ]]; then kill "$SAMPLER_PID" 2>/dev/null || true; wait "$SAMPLER_PID" 2>/dev/null || true; fi
  if [[ -n "$EXCHANGE_PID" ]]; then kill "$EXCHANGE_PID" 2>/dev/null || true; wait "$EXCHANGE_PID" 2>/dev/null || true; fi
}
trap cleanup EXIT

"$PROJECT_DIR/build/bin/mock_exchange" --port "$PORT" --book "$BOOK" --levels "$LEVELS" \
  --depth "$DEPTH" >"$RUN_DIR/exchange.log" 2>&1 &
EXCHANGE_PID=$!

python3 "$PROJECT_DIR/scripts/sample_processes.py" --output "$RUN_DIR/resources.csv" \
  --process "exchange:$EXCHANGE_PID" &
SAMPLER_PID=$!

CSV_ARGS=()
if [[ "$PER_ORDER_CSV" == "1" ]]; then
  CSV_ARGS=(--csv "$RUN_DIR/orders.csv")
fi

status=0
"$PROJECT_DIR/build/bin/exchange_loadgen" --port "$PORT" --connections "$CONNECTIONS" \
  --orders "$ORDERS" --warmup "$WARMUP" --window "$WINDOW" --rate "$RATE" \
  --symbol "$SYMBOL" --levels-sweep "$LEVELS_SWEEP" --qty "$QTY" \
  --reset-every "$RESET_EVERY" --reset-depth "$RESET_DEPTH" --label "$RUN_ID" \
  "${CSV_ARGS[@]+"${CSV_ARGS[@]}"}" >"$RUN_DIR/loadgen.log" 2>&1 || status=$?

cleanup
EXCHANGE_PID=""
SAMPLER_PID=""
grep -h 'SUMMARY\|FIRST_ERROR\|exchange_loadgen:' "$RUN_DIR/loadgen.log" || true
echo "Run artifacts: $RUN_DIR"
exit "$status"
