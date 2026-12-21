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
    "${VESTA_BIN_DIR:-}/$name" \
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
  raw="${raw//$'\n'/ }"
  printf '%s' "$raw"
}

vesta_demo_event() {
  local scenario="${1:-unknown}"
  local event="${2:-step}"
  local detail="${3:-}"
  local ts epoch key count
  ts="$(vesta_demo_ts)"
  epoch="$(vesta_demo_epoch)"
  key="${scenario}:${event}"
  count=$(( ${VESTA_DEMO_EVENT_COUNTS["$key"]:-0} + 1 ))
  VESTA_DEMO_EVENT_COUNTS["$key"]="$count"

  local esc_scenario esc_event
  esc_scenario="$(vesta_demo_sanitize_label "$scenario")"
  esc_event="$(vesta_demo_sanitize_label "$event")"

  printf '[vesta_demo_event] ts=%s scenario=%s event=%s count=%d%s\n' \
    "$ts" "$scenario" "$event" "$count" "${detail:+ detail=$detail}"

  if [[ -n "${VESTA_DEMO_EVENT_LOG:-}" ]]; then
    mkdir -p "$(dirname "$VESTA_DEMO_EVENT_LOG")"
    printf '{"ts":"%s","epoch":%s,"scenario":"%s","event":"%s","count":%d,"detail":"%s"}\n' \
      "$ts" "$epoch" "$esc_scenario" "$esc_event" "$count" "$(vesta_demo_sanitize_label "$detail")" \
      >> "$VESTA_DEMO_EVENT_LOG"
  fi

  if [[ -n "${VESTA_TEXTFILE_DIR:-}" && -d "${VESTA_TEXTFILE_DIR}" ]]; then
    local prom_tmp="${VESTA_TEXTFILE_DIR}/vesta_demo_event.prom.$$"
    local prom_dst="${VESTA_TEXTFILE_DIR}/vesta_demo_event.prom"
    {
      printf '# HELP vesta_demo_event Counter of demo lifecycle events for Grafana annotations.\n'
      printf '# TYPE vesta_demo_event counter\n'
      local k s e
      for k in "${!VESTA_DEMO_EVENT_COUNTS[@]}"; do
        s="${k%%:*}"
        e="${k#*:}"
        printf 'vesta_demo_event{scenario="%s",event="%s"} %d\n' \
          "$(vesta_demo_sanitize_label "$s")" \
          "$(vesta_demo_sanitize_label "$e")" \
          "${VESTA_DEMO_EVENT_COUNTS[$k]}"
      done
    } > "$prom_tmp" && mv "$prom_tmp" "$prom_dst"
  fi

  if [[ -n "${VESTA_PUSHGATEWAY_URL:-}" ]] && command -v curl >/dev/null 2>&1; then
    printf 'vesta_demo_event{scenario="%s",event="%s"} %d\n' \
      "$esc_scenario" "$esc_event" "$count" \
      | curl -fsS --max-time 2 --data-binary @- \
        "${VESTA_PUSHGATEWAY_URL%/}/metrics/job/vesta_demo/scenario/${scenario}" >/dev/null 2>&1 || true
  fi

  if [[ -n "${VESTA_GRAFANA_URL:-}" ]] && command -v curl >/dev/null 2>&1; then
    local auth_args=()
    if [[ -n "${VESTA_GRAFANA_TOKEN:-}" ]]; then
      auth_args=(-H "Authorization: Bearer ${VESTA_GRAFANA_TOKEN}")
    fi
    local payload
    payload="$(printf '{"time":%s000,"tags":["vesta_demo_event","%s","%s"],"text":"%s: %s%s"}' \
      "$epoch" "$esc_scenario" "$esc_event" "$esc_scenario" "$esc_event" \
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
