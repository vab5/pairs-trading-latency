#!/usr/bin/env bash
# Live demo: build + test, baseline vs optimized burst with the identical-decision
# check, a fill race, and an optimization ladder. See demo.md.
#
#   ./demo.sh            run straight through (about 25 s of runs)
#   ./demo.sh --pause    wait for Enter before each section (for presenting)
#   ./demo.sh --quick    one run per ladder cell instead of three (about 10 s)
#   ./demo.sh --reps N   N runs per ladder cell (median is shown)
#
# Everything goes to demo_runs/<timestamp>/ (not results/, and EXPERIMENT_LOG.md
# is not touched). Per-event CSVs are gzipped to save disk.
set -euo pipefail

PROJECT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$PROJECT_DIR"

PAUSE=0
REPS=3
while [[ $# -gt 0 ]]; do
  case "$1" in
    --pause) PAUSE=1 ;;
    --quick) REPS=1 ;;
    --reps) REPS="${2:?--reps needs a number}"; shift ;;
    -h|--help) sed -n '2,11p' "$0"; exit 0 ;;
    *) echo "unknown option: $1 (try --help)" >&2; exit 2 ;;
  esac
  shift
done
[[ "$REPS" =~ ^[1-9][0-9]*$ ]] || { echo "--reps must be a positive integer" >&2; exit 2; }

# Keep the Mac awake for the whole demo.
if [[ -z "${DEMO_CAFFEINATED:-}" ]] && command -v caffeinate >/dev/null 2>&1; then
  DEMO_CAFFEINATED=1 exec caffeinate -i "$0" "$@" $([[ $PAUSE == 1 ]] && echo --pause) --reps "$REPS"
fi

if [[ -t 1 && -z "${NO_COLOR:-}" ]]; then
  BOLD=$'\033[1m'; DIM=$'\033[2m'; CYAN=$'\033[36m'; RED=$'\033[31m'; RESET=$'\033[0m'
else
  BOLD=""; DIM=""; CYAN=""; RED=""; RESET=""
fi

STAMP="$(date +%Y%m%d-%H%M%S)"
DEMO_DIR="$PROJECT_DIR/demo_runs/$STAMP"
LOG_DIR="$DEMO_DIR/logs"
START=$SECONDS
FAILED=0

section() {
  echo
  echo "${BOLD}${CYAN}== $1 ==${RESET}"
  [[ -n "${2:-}" ]] && echo "${DIM}$2${RESET}"
  if [[ "$PAUSE" == 1 && -t 0 ]]; then read -r -p "${DIM}   [Enter to run]${RESET}" _; fi
  return 0
}

# run NAME [VAR=value ...]: one run_local.sh run into demo_runs/<stamp>/NAME.
run() {
  local name="$1"; shift
  if ! env RUN_ID="../demo_runs/$STAMP/$name" SKIP_LEDGER=1 "$@" \
        ./scripts/run_local.sh >"$LOG_DIR/$name.log" 2>&1; then
    echo "${RED}run $name failed; last lines of $LOG_DIR/$name.log:${RESET}" >&2
    tail -15 "$LOG_DIR/$name.log" >&2
    exit 1
  fi
  gzip -1 -f "$DEMO_DIR/$name/baseline.csv" "$DEMO_DIR/$name/optimized.csv"
}

# ---------------------------------------------------------------- 0. setup
section "0. Setup" "Build, check the three order books agree, check nothing else is running"
for tool in make python3 lsof; do
  command -v "$tool" >/dev/null || { echo "missing: $tool" >&2; exit 1; }
done
if pgrep -x strategy_client >/dev/null || pgrep -x market_feed >/dev/null || pgrep -x mock_exchange >/dev/null; then
  echo "${RED}another experiment is running (strategy_client/market_feed/mock_exchange); stop it first${RESET}" >&2
  exit 1
fi
if lsof -nP -iTCP:7410-7422 -sTCP:LISTEN >/dev/null 2>&1; then
  echo "${RED}ports 7410-7422 are in use:${RESET}" >&2
  lsof -nP -iTCP:7410-7422 -sTCP:LISTEN >&2
  exit 1
fi
FREE_KB=$(df -k . | awk 'NR==2 {print $4}')
if (( FREE_KB < 2 * 1024 * 1024 + 300 * 1024 )); then
  echo "${RED}less than 2.3 GB free on this disk; free some space first${RESET}" >&2
  exit 1
fi
mkdir -p "$LOG_DIR"
make -s >"$LOG_DIR/build.log" 2>&1 || { cat "$LOG_DIR/build.log"; exit 1; }
make -s test 2>&1 | tail -1 | sed 's/^/  /'
echo "  $(sysctl -n machdep.cpu.brand_string 2>/dev/null || uname -m), $(sysctl -n hw.ncpu 2>/dev/null || nproc) cores, $(( FREE_KB / 1024 / 1024 )) GB free"
echo "  output: demo_runs/$STAMP/"

COMMON=(EVENTS=20000 WINDOW=4096 FEED_MODE=decoupled)
ALL_ON=(TCP_NODELAY=1 OPT_METRICS=buffered OPT_PARSE=optimized)

# ---------------------------------------------------------------- 1. burst
section "1. Burst: baseline vs optimized" \
  "20,000 events as fast as the feed can send, window 4,096. Both clients get the same events."
run burst "${COMMON[@]}" "${ALL_ON[@]}"
python3 scripts/demo_summary.py burst "$DEMO_DIR/burst" || FAILED=1

# ---------------------------------------------------------------- 2. fill race
section "2. Fill race" \
  "One unit of liquidity per trial; both clients send the same order pair. Who gets it?"
run race EVENTS=10000 WINDOW=4096 FEED_MODE=decoupled BOOK=array FILL_RACE=1 FILL_RACE_AFTER_WARMUP=1 \
  "${ALL_ON[@]}" OPT_ASYNC=1 OPT_IDLE=spin
python3 scripts/demo_summary.py race "$DEMO_DIR/race" || FAILED=1

# ---------------------------------------------------------------- 3. ladder
section "3. Optimization ladder" \
  "Flags turned on one at a time in the optimized client. Burst = throughput; 50 kHz paced feed = latency."
LADDER_TSV="$DEMO_DIR/ladder.tsv"
: >"$LADDER_TSV"
STEP_LABELS=("none (= baseline code)" "+ O(1) rolling stats" "+ order path" "+ TCP_NODELAY" "+ metrics & parsing" "+ BOOK=array" "+ idle spin")
STEP_FLAGS=(
  "OPT_ROLLING=baseline OPT_ORDERS=baseline"
  "OPT_ROLLING=optimized OPT_ORDERS=baseline"
  "OPT_ROLLING=optimized OPT_ORDERS=optimized"
  "TCP_NODELAY=1"
  "OPT_METRICS=buffered OPT_PARSE=optimized"
  "BOOK=array"
  "OPT_IDLE=spin"
)
FLAGS=()
for i in "${!STEP_LABELS[@]}"; do
  read -r -a add <<<"${STEP_FLAGS[$i]}"
  FLAGS+=("${add[@]}")   # later entries override earlier ones (env takes the last)
  printf "  %-26s" "${STEP_LABELS[$i]}"
  for r in $(seq 1 "$REPS"); do
    run "ladder_${i}_burst_$r" "${COMMON[@]}" "${FLAGS[@]}"
    printf '%s\t%s\t%s\t%s\n' "$i" "${STEP_LABELS[$i]}" burst "$DEMO_DIR/ladder_${i}_burst_$r" >>"$LADDER_TSV"
    run "ladder_${i}_paced_$r" "${COMMON[@]}" RATE_HZ=50000 "${FLAGS[@]}"
    printf '%s\t%s\t%s\t%s\n' "$i" "${STEP_LABELS[$i]}" paced "$DEMO_DIR/ladder_${i}_paced_$r" >>"$LADDER_TSV"
    printf "."
  done
  echo " ${DIM}${STEP_FLAGS[$i]}${RESET}"
done
echo
python3 scripts/demo_summary.py ladder "$LADDER_TSV" || FAILED=1

# ---------------------------------------------------------------- summary
echo
if [[ "$FAILED" == 0 ]]; then
  echo "${BOLD}Done in $(( SECONDS - START )) s. Every run made identical decisions in both clients.${RESET}"
else
  echo "${BOLD}${RED}Done in $(( SECONDS - START )) s, but a check failed (see above).${RESET}"
fi
echo "${DIM}Runs on one laptop vary run to run (5-15% for burst); FINAL_REPORT.md uses 3-8 runs per condition.${RESET}"
echo "${DIM}Run folders and logs: demo_runs/$STAMP/${RESET}"
exit "$FAILED"
