#!/usr/bin/env bash
# demo-lib: shared demo helpers and vesta_demo_event emitter (R36)

if [[ -n "${VESTA_DEMO_LIB_LOADED:-}" ]]; then
  return 0
fi
VESTA_DEMO_LIB_LOADED=1

VESTA_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
export VESTA_ROOT

declare -gA VESTA_DEMO_EVENT_COUNTS=()

vesta_demo_ts() {
  date -u +"%Y-%m-%dT%H:%M:%SZ"
}

vesta_demo_epoch() {
  date -u +"%s"
}

vesta_demo_log() {
  printf '[vesta-demo %s] %s\n' "$(vesta_demo_ts)" "$*"
}

vesta_demo_die() {
  printf '[vesta-demo %s] ERROR: %s\n' "$(vesta_demo_ts)" "$*" >&2
  exit 1
}

vesta_demo_require_cmd() {
  local cmd="$1"
  command -v "$cmd" >/dev/null 2>&1 || vesta_demo_die "required command not found: $cmd"
}

vesta_demo_find_bin() {
  local name="$1"
  local candidate
  for candidate in \
    "${VESTA_BIN_DIR:+$VESTA_BIN_DIR/$name}" \
    "$VESTA_ROOT/build/release/$name" \
    "$VESTA_ROOT/build/release/benchmarks/$name" \
    "$VESTA_ROOT/build/debug/$name" \
    "$VESTA_ROOT/build/debug/benchmarks/$name" \
    "$VESTA_ROOT/build/asan/$name" \
    "$VESTA_ROOT/build/asan/benchmarks/$name"
  do
    if [[ -n "$candidate" && -x "$candidate" ]]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done
  if command -v "$name" >/dev/null 2>&1; then
    command -v "$name"
    return 0
  fi
  return 1
}

vesta_demo_sanitize_label() {
  local raw="$1"
  raw="${raw//\\/\\\\}"
  raw="${raw//\"/\\\"}"
  raw="${raw//$'\n'/\\n}"
  raw="${raw//$'\r'/\\r}"
  raw="${raw//$'\t'/\\t}"
  printf '%s' "$raw"
}

vesta_demo_export_event() (
  local dir="$1" sample="$2"
  local metric_file="$dir/vesta_demo_event.prom"
  local line previous count=1 tmp

  mkdir -p "$dir" || exit 1
  exec 9>"$dir/.vesta_demo_event.lock" || exit 1
  flock 9 || exit 1
  tmp="$(mktemp "$dir/.vesta_demo_event.XXXXXX")" || exit 1
  trap 'rm -f -- "$tmp"' EXIT
  if [[ -f "$metric_file" ]]; then
    while IFS= read -r line; do
      if [[ "$line" == "$sample "* ]]; then
        previous="${line##* }"
        [[ "$previous" =~ ^(0|[1-9][0-9]*)$ ]] || exit 1
        count=$(( previous + 1 ))
      else
        printf '%s\n' "$line" || exit 1
      fi
    done < "$metric_file"
  else
    printf '# HELP vesta_demo_event Counter of demo lifecycle events for Grafana annotations.\n'
    printf '# TYPE vesta_demo_event counter\n'
  fi > "$tmp" || exit 1
  printf '%s %d\n' "$sample" "$count" >> "$tmp" || exit 1
  chmod 0644 "$tmp" && mv -- "$tmp" "$metric_file" || exit 1

  if [[ -n "${VESTA_PUSHGATEWAY_URL:-}" ]] && command -v curl >/dev/null 2>&1; then
    curl -fsS --max-time 2 -X PUT --data-binary "@$metric_file" \
      "${VESTA_PUSHGATEWAY_URL%/}/metrics/job/vesta_demo" >/dev/null 2>&1 || true
  fi
  printf '%d\n' "$count"
)

vesta_demo_event() {
  local scenario="${1:-unknown}"
  local event="${2:-step}"
  local detail="${3:-}"
  local ts epoch key count sample
  local metric_dir="${VESTA_TEXTFILE_DIR:-}"
  if [[ ! "$scenario" =~ ^[a-zA-Z0-9_-]+$ || ! "$event" =~ ^[a-zA-Z0-9_-]+$ ]]; then
    vesta_demo_die "invalid scenario or event name"
  fi
  ts="$(vesta_demo_ts)"
  epoch="$(vesta_demo_epoch)"
  key="${scenario}:${event}"
  count=$(( ${VESTA_DEMO_EVENT_COUNTS["$key"]:-0} + 1 ))
  if [[ -n "${VESTA_PUSHGATEWAY_URL:-}" && -z "$metric_dir" ]]; then
    metric_dir="$VESTA_ROOT/build/tmp/demo-events"
  fi
  if [[ -n "$metric_dir" ]]; then
    printf -v sample 'vesta_demo_event{scenario="%s",event="%s"}' "$scenario" "$event"
    count="$(vesta_demo_export_event "$metric_dir" "$sample")" \
      || vesta_demo_die "could not publish demo event to $metric_dir"
  fi
  VESTA_DEMO_EVENT_COUNTS["$key"]="$count"

  printf '[vesta_demo_event] ts=%s scenario=%s event=%s count=%d%s\n' \
    "$ts" "$scenario" "$event" "$count" "${detail:+ detail=$detail}"

  if [[ -n "${VESTA_DEMO_EVENT_LOG:-}" ]]; then
    mkdir -p "$(dirname "$VESTA_DEMO_EVENT_LOG")"
    printf '{"ts":"%s","epoch":%s,"scenario":"%s","event":"%s","count":%d,"detail":"%s"}\n' \
      "$ts" "$epoch" "$scenario" "$event" "$count" "$(vesta_demo_sanitize_label "$detail")" \
      >> "$VESTA_DEMO_EVENT_LOG"
  fi

  if [[ -n "${VESTA_GRAFANA_URL:-}" ]] && command -v curl >/dev/null 2>&1; then
    local auth_args=()
    if [[ -n "${VESTA_GRAFANA_TOKEN:-}" ]]; then
      auth_args=(-H "Authorization: Bearer ${VESTA_GRAFANA_TOKEN}")
    fi
    local payload
    payload="$(printf '{"time":%s000,"tags":["vesta_demo_event","%s","%s"],"text":"%s: %s%s"}' \
      "$epoch" "$scenario" "$event" "$scenario" "$event" \
      "${detail:+ ($(vesta_demo_sanitize_label "$detail"))}")"
    curl -fsS --max-time 2 -X POST "${auth_args[@]}" \
      -H "Content-Type: application/json" \
      -d "$payload" \
      "${VESTA_GRAFANA_URL%/}/api/annotations" >/dev/null 2>&1 || true
  fi
}

vesta_demo_pass() {
  local scenario="$1"
  shift
  printf 'PASS %s: %s\n' "$scenario" "$*"
}

vesta_demo_fail() {
  local scenario="$1"
  shift
  printf 'FAIL %s: %s\n' "$scenario" "$*" >&2
  exit 1
}

VESTA_SIM_HEADER='policy,budget_pct,cold_ms,seed,hit_rate,byte_hit_rate,stall_p50_ms,stall_p95_ms,stall_p99_ms,wasted_prefetch_bytes,throughput_ops,rss_mb'

vesta_demo_sim_headline() {
  LC_ALL=C awk -F, -v name="$1" -v stall="$3" '
    NF != 12 || NR != 1 { exit 1 }
    {
      for (i = 2; i <= NF; i++)
        if ($i !~ /^[0-9]+([.][0-9]+)?([eE][-+]?[0-9]+)?$/) exit 1
      printf "%-10s %s p50/p95/p99 %.3f / %.3f / %.3f ms; aggregate hit rate %.1f%%; wasted prefetch %s B\n",
             name, stall, $7, $8, $9, 100 * $5, $10
    }
    END { if (!NR) exit 1 }
  ' <<< "$2"
}
