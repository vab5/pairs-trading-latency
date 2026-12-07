#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
EVENTS="${EVENTS:-1024}"
RATE_HZ="${RATE_HZ:-0}"
DEPTH="${DEPTH:-1000000}"
LEVELS="${LEVELS:-2}"
WINDOW="${WINDOW:-16}"
ENTRY_Z="${ENTRY_Z:-2.5}"
QTY="${QTY:-1}"
NETWORK_MODE="${NETWORK_MODE:-direct}"
BOOK="${BOOK:-tree}"
FILL_RACE="${FILL_RACE:-0}"
FILL_RACE_AFTER_WARMUP="${FILL_RACE_AFTER_WARMUP:-0}"
RACE_SIGNAL="${RACE_SIGNAL:-BUY_ALPHA_SELL_BETA}"
# Which optimizations the "optimized" client uses. Set one to baseline to
# measure the other in isolation. The baseline client always uses baseline.
OPT_ROLLING="${OPT_ROLLING:-optimized}"
OPT_ORDERS="${OPT_ORDERS:-optimized}"
# OPT_PIPELINE=disruptor gives the optimized client a separate network thread
# that hands events to the strategy thread through a lock-free ring buffer.
OPT_PIPELINE="${OPT_PIPELINE:-single}"
# OPT_WAIT=spin makes the disruptor threads busy-spin instead of yielding.
OPT_WAIT="${OPT_WAIT:-yield}"
# OPT_METRICS=buffered keeps per-event metrics rows in memory and writes them
# with to_chars after the run (optimization 6a). stream = original behaviour.
OPT_METRICS="${OPT_METRICS:-stream}"
# OPT_PARSE=optimized parses market lines with string_view/from_chars (6b).
OPT_PARSE="${OPT_PARSE:-baseline}"
# OPT_ASYNC=1 lets the optimized client keep processing market data while its
# order pair is outstanding (optimization 7; at most one pair in flight).
OPT_ASYNC="${OPT_ASYNC:-0}"
# OPT_INFLIGHT=N lets async mode keep up to N order pairs outstanding (default 1).
OPT_INFLIGHT="${OPT_INFLIGHT:-1}"
# OPT_WARM=on keeps the optimized client's order path warm on non-trading
# events (cache warming); OPT_IDLE=spin busy-polls the feed socket while idle.
OPT_WARM="${OPT_WARM:-off}"
OPT_IDLE="${OPT_IDLE:-block}"
# FEED_MODE=decoupled gives every subscriber its own sender thread and queue
# in market_feed, so a slow client cannot hold back the other one.
FEED_MODE="${FEED_MODE:-coupled}"
# TCP_NODELAY=1 disables Nagle's algorithm on every connection (all processes).
TCP_NODELAY="${TCP_NODELAY:-0}"
export PENG_TCP_NODELAY="$TCP_NODELAY"
DELAY_MS="${DELAY_MS:-0}"
JITTER_MS="${JITTER_MS:-0}"
# NETWORK_MODE=delayproxy: microsecond one-way delay per link direction
# through build/bin/delay_proxy (Toxiproxy only supports whole milliseconds).
DELAY_US="${DELAY_US:-0}"
JITTER_US="${JITTER_US:-0}"
FEED_PORT="${FEED_PORT:-7410}"
EXCHANGE_PORT="${EXCHANGE_PORT:-7420}"
RUN_ID="${RUN_ID:-$(date +%Y%m%d-%H%M%S)}"
RUN_DIR="$PROJECT_DIR/results/$RUN_ID"

if [[ "$FILL_RACE" == "1" ]]; then
  DEPTH=1
  LEVELS=1
  QTY=1
fi
if [[ "$FILL_RACE" != "0" && "$FILL_RACE" != "1" ]]; then
  echo "FILL_RACE must be 0 or 1" >&2
  exit 1
fi
if [[ "$FILL_RACE_AFTER_WARMUP" != "0" && "$FILL_RACE_AFTER_WARMUP" != "1" ]]; then
  echo "FILL_RACE_AFTER_WARMUP must be 0 or 1" >&2
  exit 1
fi

if [[ "$OPT_ASYNC" != "0" && "$OPT_ASYNC" != "1" ]]; then
  echo "OPT_ASYNC must be 0 or 1" >&2
  exit 1
fi
if [[ "$OPT_ASYNC" == "1" ]]; then ASYNC_FLAG=on; else ASYNC_FLAG=off; fi
mkdir -p "$RUN_DIR" "$PROJECT_DIR/logs"
make -C "$PROJECT_DIR"
cat >"$RUN_DIR/run_config.txt" <<EOF
network_mode=$NETWORK_MODE
book=$BOOK
fill_race=$FILL_RACE
fill_race_after_warmup=$FILL_RACE_AFTER_WARMUP
race_signal=$RACE_SIGNAL
events=$EVENTS
rate_hz=$RATE_HZ
delay_ms=$DELAY_MS
jitter_ms=$JITTER_MS
delay_us=$DELAY_US
jitter_us=$JITTER_US
depth=$DEPTH
levels=$LEVELS
window=$WINDOW
entry_z=$ENTRY_Z
quantity=$QTY
optimized_rolling=$OPT_ROLLING
optimized_orders=$OPT_ORDERS
optimized_pipeline=$OPT_PIPELINE
optimized_wait=$OPT_WAIT
optimized_metrics=$OPT_METRICS
optimized_parse=$OPT_PARSE
optimized_async=$OPT_ASYNC
optimized_inflight=$OPT_INFLIGHT
optimized_warm=$OPT_WARM
optimized_idle=$OPT_IDLE
feed_mode=$FEED_MODE
tcp_nodelay=$TCP_NODELAY
EOF

FEED_EXTRA=()
CLIENT_EXTRA=()
if [[ "$FILL_RACE" == "1" ]]; then
  FEED_EXTRA=(--barrier --control-port "$EXCHANGE_PORT" --reset-depth 1)
  CLIENT_EXTRA=(--force-signal "$RACE_SIGNAL" --ack-events)
  if [[ "$FILL_RACE_AFTER_WARMUP" == "1" ]]; then
    CLIENT_EXTRA+=(--force-after-warmup)
  fi
fi

TOXIPROXY_PID=""
DELAY_PROXY_PIDS=()
EXCHANGE_PID=""
FEED_PID=""
BASELINE_PID=""
OPTIMIZED_PID=""
SAMPLER_PID=""
cleanup() {
  if [[ -n "$FEED_PID" ]]; then kill "$FEED_PID" 2>/dev/null || true; fi
  if [[ -n "$EXCHANGE_PID" ]]; then kill "$EXCHANGE_PID" 2>/dev/null || true; fi
  if [[ -n "$BASELINE_PID" ]]; then kill "$BASELINE_PID" 2>/dev/null || true; fi
  if [[ -n "$OPTIMIZED_PID" ]]; then kill "$OPTIMIZED_PID" 2>/dev/null || true; fi
  if [[ -n "$TOXIPROXY_PID" ]]; then kill "$TOXIPROXY_PID" 2>/dev/null || true; fi
  for pid in "${DELAY_PROXY_PIDS[@]+"${DELAY_PROXY_PIDS[@]}"}"; do kill "$pid" 2>/dev/null || true; done
  if [[ -n "$SAMPLER_PID" ]]; then kill "$SAMPLER_PID" 2>/dev/null || true; fi
}
trap cleanup EXIT INT TERM

BASELINE_FEED_PORT="$FEED_PORT"
OPTIMIZED_FEED_PORT="$FEED_PORT"
BASELINE_EXCHANGE_PORT="$EXCHANGE_PORT"
OPTIMIZED_EXCHANGE_PORT="$EXCHANGE_PORT"
if [[ "$NETWORK_MODE" == "toxiproxy" ]]; then
  TOXIPROXY_SERVER="${TOXIPROXY_SERVER:-}"
  if [[ -z "$TOXIPROXY_SERVER" ]]; then
    if command -v toxiproxy-server >/dev/null 2>&1; then
      TOXIPROXY_SERVER="$(command -v toxiproxy-server)"
    elif [[ -x "$PROJECT_DIR/build/tools/toxiproxy-server" ]]; then
      TOXIPROXY_SERVER="$PROJECT_DIR/build/tools/toxiproxy-server"
    fi
  fi
  if [[ -z "$TOXIPROXY_SERVER" ]]; then
    echo "Toxiproxy is not installed. Run ./scripts/fetch_toxiproxy.sh first." >&2
    exit 1
  fi
  if ! python3 -c 'import urllib.request; urllib.request.urlopen("http://127.0.0.1:8474/version", timeout=1).read()' >/dev/null 2>&1; then
    "$TOXIPROXY_SERVER" -host 127.0.0.1 -port 8474 >"$RUN_DIR/toxiproxy-server.log" 2>&1 &
    TOXIPROXY_PID=$!
    READY=false
    for attempt in {1..40}; do
      if python3 -c 'import urllib.request; urllib.request.urlopen("http://127.0.0.1:8474/version", timeout=1).read()' >/dev/null 2>&1; then
        READY=true
        break
      fi
      sleep 0.1
    done
    if [[ "$READY" != "true" ]]; then
      echo "Toxiproxy server did not start; see $RUN_DIR/toxiproxy-server.log" >&2
      exit 1
    fi
  fi
  BASELINE_FEED_PORT=$((FEED_PORT + 1))
  OPTIMIZED_FEED_PORT=$((FEED_PORT + 2))
  BASELINE_EXCHANGE_PORT=$((EXCHANGE_PORT + 1))
  OPTIMIZED_EXCHANGE_PORT=$((EXCHANGE_PORT + 2))
  python3 "$PROJECT_DIR/scripts/configure_toxiproxy.py" \
    --feed-port "$FEED_PORT" --exchange-port "$EXCHANGE_PORT" \
    --delay-ms "$DELAY_MS" --jitter-ms "$JITTER_MS" >"$RUN_DIR/toxiproxy.json"
elif [[ "$NETWORK_MODE" == "delayproxy" ]]; then
  # Same port layout as toxiproxy: one proxy per client per link.
  BASELINE_FEED_PORT=$((FEED_PORT + 1))
  OPTIMIZED_FEED_PORT=$((FEED_PORT + 2))
  BASELINE_EXCHANGE_PORT=$((EXCHANGE_PORT + 1))
  OPTIMIZED_EXCHANGE_PORT=$((EXCHANGE_PORT + 2))
  for spec in "baseline_feed:$BASELINE_FEED_PORT:$FEED_PORT" \
              "optimized_feed:$OPTIMIZED_FEED_PORT:$FEED_PORT" \
              "baseline_exchange:$BASELINE_EXCHANGE_PORT:$EXCHANGE_PORT" \
              "optimized_exchange:$OPTIMIZED_EXCHANGE_PORT:$EXCHANGE_PORT"; do
    IFS=: read -r proxy_name listen_port target_port <<<"$spec"
    "$PROJECT_DIR/build/bin/delay_proxy" --name "$proxy_name" \
      --listen-port "$listen_port" --target-port "$target_port" \
      --delay-us "$DELAY_US" --jitter-us "$JITTER_US" \
      >"$RUN_DIR/delay_proxy_${proxy_name}.log" 2>&1 &
    DELAY_PROXY_PIDS+=($!)
  done
elif [[ "$NETWORK_MODE" != "direct" ]]; then
  echo "NETWORK_MODE must be direct, toxiproxy or delayproxy" >&2
  exit 1
fi

"$PROJECT_DIR/build/bin/mock_exchange" \
  --port "$EXCHANGE_PORT" --depth "$DEPTH" --levels "$LEVELS" --book "$BOOK" \
  >"$RUN_DIR/exchange.log" 2>&1 &
EXCHANGE_PID=$!

if [[ "$FILL_RACE" == "1" ]]; then
  "$PROJECT_DIR/build/bin/market_feed" \
    --port "$FEED_PORT" --clients 2 --events "$EVENTS" --rate-hz "$RATE_HZ" \
    --send-mode "$FEED_MODE" "${FEED_EXTRA[@]}" \
    >"$RUN_DIR/feed.log" 2>&1 &
else
  "$PROJECT_DIR/build/bin/market_feed" \
    --port "$FEED_PORT" --clients 2 --events "$EVENTS" --rate-hz "$RATE_HZ" \
    --send-mode "$FEED_MODE" >"$RUN_DIR/feed.log" 2>&1 &
fi
FEED_PID=$!

if [[ "$FILL_RACE" == "1" ]]; then
  "$PROJECT_DIR/build/bin/strategy_client" \
    --id baseline --mode baseline --feed-port "$BASELINE_FEED_PORT" \
    --exchange-port "$BASELINE_EXCHANGE_PORT" --window "$WINDOW" --entry-z "$ENTRY_Z" \
    --qty "$QTY" --metrics "$RUN_DIR/baseline.csv" "${CLIENT_EXTRA[@]}" \
    >"$RUN_DIR/baseline.log" 2>&1 &
else
  "$PROJECT_DIR/build/bin/strategy_client" \
    --id baseline --mode baseline --feed-port "$BASELINE_FEED_PORT" \
    --exchange-port "$BASELINE_EXCHANGE_PORT" --window "$WINDOW" --entry-z "$ENTRY_Z" \
    --qty "$QTY" --metrics "$RUN_DIR/baseline.csv" \
    >"$RUN_DIR/baseline.log" 2>&1 &
fi
BASELINE_PID=$!

if [[ "$FILL_RACE" == "1" ]]; then
  "$PROJECT_DIR/build/bin/strategy_client" \
    --id optimized --mode optimized --rolling "$OPT_ROLLING" --orders "$OPT_ORDERS" --pipeline "$OPT_PIPELINE" --wait "$OPT_WAIT" --metrics-mode "$OPT_METRICS" --parse "$OPT_PARSE" --async "$ASYNC_FLAG" --max-inflight "$OPT_INFLIGHT" --warm "$OPT_WARM" --idle "$OPT_IDLE" --reserve "$EVENTS" --feed-port "$OPTIMIZED_FEED_PORT" \
    --exchange-port "$OPTIMIZED_EXCHANGE_PORT" --window "$WINDOW" --entry-z "$ENTRY_Z" \
    --qty "$QTY" --metrics "$RUN_DIR/optimized.csv" "${CLIENT_EXTRA[@]}" \
    >"$RUN_DIR/optimized.log" 2>&1 &
else
  "$PROJECT_DIR/build/bin/strategy_client" \
    --id optimized --mode optimized --rolling "$OPT_ROLLING" --orders "$OPT_ORDERS" --pipeline "$OPT_PIPELINE" --wait "$OPT_WAIT" --metrics-mode "$OPT_METRICS" --parse "$OPT_PARSE" --async "$ASYNC_FLAG" --max-inflight "$OPT_INFLIGHT" --warm "$OPT_WARM" --idle "$OPT_IDLE" --reserve "$EVENTS" --feed-port "$OPTIMIZED_FEED_PORT" \
    --exchange-port "$OPTIMIZED_EXCHANGE_PORT" --window "$WINDOW" --entry-z "$ENTRY_Z" \
    --qty "$QTY" --metrics "$RUN_DIR/optimized.csv" \
    >"$RUN_DIR/optimized.log" 2>&1 &
fi
OPTIMIZED_PID=$!

python3 "$PROJECT_DIR/scripts/sample_processes.py" --output "$RUN_DIR/resources.csv" \
  --process "exchange:$EXCHANGE_PID" --process "feed:$FEED_PID" \
  --process "baseline:$BASELINE_PID" --process "optimized:$OPTIMIZED_PID" &
SAMPLER_PID=$!

wait "$BASELINE_PID"
BASELINE_PID=""
wait "$OPTIMIZED_PID"
OPTIMIZED_PID=""
wait "$FEED_PID"
FEED_PID=""

# Stop the delay proxies so they write their timing-accuracy totals.
if [[ ${#DELAY_PROXY_PIDS[@]} -gt 0 ]]; then
  for pid in "${DELAY_PROXY_PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done
  for pid in "${DELAY_PROXY_PIDS[@]}"; do wait "$pid" 2>/dev/null || true; done
  DELAY_PROXY_PIDS=()
  grep -h '^TOTAL' "$RUN_DIR"/delay_proxy_*.log >"$RUN_DIR/delay_proxy_summary.txt" || true
fi

if [[ -n "$SAMPLER_PID" ]]; then
  kill "$SAMPLER_PID" 2>/dev/null || true
  wait "$SAMPLER_PID" 2>/dev/null || true
  SAMPLER_PID=""
fi

if [[ "$FILL_RACE" == "1" ]]; then
  python3 "$PROJECT_DIR/scripts/summarize_fill_race.py" \
    --output "$RUN_DIR/fill_race_summary.csv" "$RUN_DIR"
fi
python3 "$PROJECT_DIR/scripts/compare_clients.py" \
  --output "$RUN_DIR/comparison.txt" \
  "$RUN_DIR/baseline.csv" "$RUN_DIR/optimized.csv"

# SKIP_LEDGER=1 skips the EXPERIMENT_LOG.md rebuild (for long batches;
# rebuild once afterwards with scripts/build_run_ledger.py).
if [[ "${SKIP_LEDGER:-0}" != "1" ]]; then
  python3 "$PROJECT_DIR/scripts/build_run_ledger.py" \
    --output "$PROJECT_DIR/EXPERIMENT_LOG.md"
fi

echo "Run artifacts: $RUN_DIR"
cat "$RUN_DIR/baseline.log"
cat "$RUN_DIR/optimized.log"
cat "$RUN_DIR/feed.log"
