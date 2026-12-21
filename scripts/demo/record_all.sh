#!/usr/bin/env bash
# demo-record: run or validate VHS v2 demo tapes into assets/ (T254)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/demo/lib.sh
source "$SCRIPT_DIR/lib.sh"

CHECK_ONLY=0
MAX_GIF_BYTES=$((5 * 1024 * 1024))
MAX_SLEEP_MS=30000

TAPES=(
  "demos/hero.tape"
  "demos/s2_corruption.tape"
  "demos/s5_ambiguous.tape"
  "demos/s3_cache.tape"
)

usage() {
  cat <<'EOF'
Usage: scripts/demo/record_all.sh [--check] [tape ...]
EOF
}

SELECTED=()
while [[ $# -gt 0 ]]; do
  case "$1" in
    --check) CHECK_ONLY=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) SELECTED+=("$1"); shift ;;
  esac
done

if [[ "${#SELECTED[@]}" -gt 0 ]]; then
  TAPES=("${SELECTED[@]}")
fi

validate_tape() {
  local rel_tape="$1"
  local tape="$VESTA_ROOT/$rel_tape"
  [[ -f "$tape" ]] || vesta_demo_die "missing tape file: $rel_tape"
  [[ -s "$tape" ]] || vesta_demo_die "empty tape file: $rel_tape"

  local base
  base="$(basename "$rel_tape" .tape)"
  local expected_out="Output assets/${base}.gif"

  grep -qxF "$expected_out" "$tape" \
    || vesta_demo_die "$rel_tape: missing exact directive '$expected_out'"
  grep -qxF 'Set Width 1200' "$tape" \
    || vesta_demo_die "$rel_tape: missing 'Set Width 1200'"
  grep -qxF 'Set Height 650' "$tape" \
    || vesta_demo_die "$rel_tape: missing 'Set Height 650'"
  grep -qxF 'Set FontSize 18' "$tape" \
    || vesta_demo_die "$rel_tape: missing 'Set FontSize 18'"
  grep -qxF 'Set Theme "Catppuccin Mocha"' "$tape" \
    || vesta_demo_die "$rel_tape: missing 'Set Theme \"Catppuccin Mocha\"'"

  local total_sleep_ms=0
  local line dur val
  while IFS= read -r line || [[ -n "$line" ]]; do
    line="${line%$'\r'}"
    [[ -z "$line" || "$line" =~ ^[[:space:]]*# ]] && continue
    if [[ "$line" =~ ^[[:space:]]*Sleep[[:space:]]+([0-9]+)(ms|s)[[:space:]]*$ ]]; then
      val="${BASH_REMATCH[1]}"
      dur="${BASH_REMATCH[2]}"
      if [[ "$dur" == "s" ]]; then
        total_sleep_ms=$((total_sleep_ms + val * 1000))
      else
        total_sleep_ms=$((total_sleep_ms + val))
      fi
    elif [[ ! "$line" =~ ^[[:space:]]*(Output|Require|Set|Type|Enter|Backspace|Delete|Tab|Escape|Space|Up|Down|Left|Right|Hide|Show|Screenshot|Copy|Paste|Source|Env|Ctrl\+) ]]; then
      vesta_demo_die "$rel_tape: unrecognized VHS directive: $line"
    fi
  done < "$tape"

  if (( total_sleep_ms > MAX_SLEEP_MS )); then
    vesta_demo_die "$rel_tape: total Sleep ${total_sleep_ms}ms exceeds ${MAX_SLEEP_MS}ms (30s)"
  fi

  case "$base" in
    hero)
      grep -qF 'scripts/demo/os_crash.sh' "$tape" \
        || vesta_demo_die "$rel_tape: must run scripts/demo/os_crash.sh (R16)"
      ;;
    s2_corruption)
      grep -qF 'scripts/demo/corruption.sh' "$tape" \
        || vesta_demo_die "$rel_tape: must run scripts/demo/corruption.sh"
      ;;
    s5_ambiguous)
      grep -qF 'scripts/demo/ambiguous_tool.py' "$tape" \
        || vesta_demo_die "$rel_tape: must run scripts/demo/ambiguous_tool.py"
      ;;
    s3_cache)
      grep -qF 'chafa' "$tape" \
        || vesta_demo_die "$rel_tape: must include chafa fallback"
      ;;
  esac

  vesta_demo_log "validated $rel_tape (sleep=${total_sleep_ms}ms)"
}

for t in "${TAPES[@]}"; do
  validate_tape "$t"
done

if [[ "$CHECK_ONLY" -eq 1 ]]; then
  vesta_demo_event record_all check "tapes=${#TAPES[@]}"
  vesta_demo_pass record_all "validated ${#TAPES[@]} VHS tapes"
  exit 0
fi

vesta_demo_require_cmd vhs
mkdir -p "$VESTA_ROOT/assets"
vesta_demo_event record_all start "tapes=${#TAPES[@]}"

cd "$VESTA_ROOT"
for t in "${TAPES[@]}"; do
  vesta_demo_log "recording $t"
  vhs "$t"
  base="$(basename "$t" .tape)"
  gif="$VESTA_ROOT/assets/${base}.gif"
  [[ -f "$gif" ]] || vesta_demo_fail record_all "expected output missing: $gif"
  size_bytes="$(stat -c%s "$gif")"
  if (( size_bytes >= MAX_GIF_BYTES )); then
    vesta_demo_fail record_all "$gif is ${size_bytes} bytes (>= 5 MiB limit)"
  fi
  vesta_demo_log "recorded assets/${base}.gif (${size_bytes} bytes)"
done

vesta_demo_event record_all complete "tapes=${#TAPES[@]}"
vesta_demo_pass record_all "recorded ${#TAPES[@]} GIFs to assets/"
