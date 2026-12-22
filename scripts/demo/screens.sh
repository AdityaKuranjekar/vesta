#!/usr/bin/env bash
# demo-screens: render Mermaid SVGs and capture Grafana screenshot at 1440x900 (T257)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/demo/lib.sh
source "$SCRIPT_DIR/lib.sh"

CHECK_ONLY=0
DIAGRAMS_ONLY=0
GRAFANA_ONLY=0
OUT_DIR="$VESTA_ROOT/assets"
GRAFANA_URL="${VESTA_GRAFANA_DASHBOARD_URL:-http://127.0.0.1:3000/d/vesta-overview?kiosk&from=now-5m}"
VIEWPORT="1440,900"

ARCH_MMD="$VESTA_ROOT/docs/architecture/architecture.mmd"
WAL_MMD="$VESTA_ROOT/docs/architecture/wal_layout.mmd"

usage() {
  cat <<'EOF'
Usage: scripts/demo/screens.sh [--check] [--diagrams-only] [--grafana-only]
                               [--grafana-url URL] [--out-dir DIR]

Renders docs/architecture/architecture.mmd -> assets/architecture.svg and
docs/architecture/wal_layout.mmd -> assets/wal_layout.svg via mmdc, and captures the Grafana
vesta-overview dashboard at 1440x900 via Playwright.

Options:
  --check          Validate Mermaid sources, rendered SVGs, and script syntax offline
  --diagrams-only  Render only architecture.svg and wal_layout.svg
  --grafana-only   Capture only assets/grafana.png
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --check) CHECK_ONLY=1; shift ;;
    --diagrams-only) DIAGRAMS_ONLY=1; shift ;;
    --grafana-only) GRAFANA_ONLY=1; shift ;;
    --grafana-url) GRAFANA_URL="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) vesta_demo_die "unknown argument: $1" ;;
  esac
done

if [[ "$DIAGRAMS_ONLY" -eq 1 && "$GRAFANA_ONLY" -eq 1 ]]; then
  vesta_demo_die "--diagrams-only and --grafana-only are mutually exclusive"
fi

validate_mermaid_file() {
  local file="$1"
  shift
  local expected_tokens=("$@")

  [[ -f "$file" ]] || vesta_demo_die "missing Mermaid source: $file"
  [[ -s "$file" ]] || vesta_demo_die "empty Mermaid source: $file"

  local first_line
  first_line="$(grep -m1 -v '^[[:space:]]*$' "$file" | tr -d '\r')"
  if [[ ! "$first_line" =~ ^(flowchart|graph|sequenceDiagram|stateDiagram|classDiagram|erDiagram)[[:space:]] ]]; then
    vesta_demo_die "$file: first non-empty line is not a valid Mermaid diagram header: $first_line"
  fi

  local subgraphs ends
  subgraphs="$(grep -cE '^[[:space:]]*subgraph[[:space:]]' "$file" || true)"
  ends="$(grep -cE '^[[:space:]]*end[[:space:]]*$' "$file" || true)"
  if [[ "$subgraphs" -ne "$ends" ]]; then
    vesta_demo_die "$file: unbalanced subgraph/end blocks (${subgraphs} subgraph vs ${ends} end)"
  fi

  local tok
  for tok in "${expected_tokens[@]}"; do
    grep -qF "$tok" "$file" || vesta_demo_die "$file: missing expected token '$tok'"
  done

  vesta_demo_log "validated Mermaid source: ${file#"$VESTA_ROOT/"}"
}

validate_svg_file() {
  local file="$1"
  shift
  local expected_tokens=("$@")

  [[ -f "$file" ]] || vesta_demo_die "missing SVG asset: $file"
  [[ -s "$file" ]] || vesta_demo_die "empty SVG asset: $file"

  if command -v python3 >/dev/null 2>&1; then
    python3 - "$file" "${expected_tokens[@]}" <<'PY'
import pathlib
import sys
import xml.etree.ElementTree as ET

path = pathlib.Path(sys.argv[1])
tokens = sys.argv[2:]
text = path.read_text(encoding="utf-8")
root = ET.fromstring(text)
if not root.tag.endswith("svg"):
    sys.stderr.write(f"{path}: root element is not svg: {root.tag}\n")
    sys.exit(1)
missing = [tok for tok in tokens if tok not in text]
if missing:
    sys.stderr.write(f"{path}: missing expected SVG labels: {missing}\n")
    sys.exit(1)
PY
  else
    grep -q '<svg' "$file" || vesta_demo_die "$file: missing <svg> root"
    local tok
    for tok in "${expected_tokens[@]}"; do
      grep -qF "$tok" "$file" || vesta_demo_die "$file: missing expected token '$tok'"
    done
  fi

  vesta_demo_log "validated SVG asset: ${file#"$VESTA_ROOT/"}"
}

if [[ "$CHECK_ONLY" -eq 1 ]]; then
  bash -n "${BASH_SOURCE[0]}"
  validate_mermaid_file "$ARCH_MMD" "Asio" "WAL" "Publish" "Snapshot"
  validate_mermaid_file "$WAL_MMD" "VESTAWAL" "VREC" "CRC32C" "48" "52 + P"

  SVG_STATUS="missing"
  if [[ -f "$OUT_DIR/architecture.svg" || -f "$OUT_DIR/wal_layout.svg" ]]; then
    validate_svg_file "$OUT_DIR/architecture.svg" "Asio" "WAL" "Publish" "Snapshot"
    validate_svg_file "$OUT_DIR/wal_layout.svg" "VESTAWAL" "VREC" "CRC32C" "48" "52 + P"
    SVG_STATUS="ok"
  fi

  if command -v mmdc >/dev/null 2>&1; then
    vesta_demo_log "mmdc found: $(command -v mmdc)"
  else
    vesta_demo_log "mmdc not installed locally (install @mermaid-js/mermaid-cli to render SVGs)"
  fi
  if command -v npx >/dev/null 2>&1; then
    vesta_demo_log "npx found: $(command -v npx)"
  else
    vesta_demo_log "npx not installed locally (install Node.js + Playwright to capture Grafana)"
  fi

  vesta_demo_event screens check "arch=ok wal=ok svg=${SVG_STATUS} syntax=ok"
  vesta_demo_pass screens "offline --check passed (Mermaid sources, SVGs=${SVG_STATUS}, and script syntax valid)"
  exit 0
fi

render_mermaid() {
  local src="$1"
  local dst="$2"
  shift 2
  if command -v mmdc >/dev/null 2>&1; then
    mmdc -i "$src" -o "$dst" -b transparent
  elif command -v npx >/dev/null 2>&1; then
    npx -y @mermaid-js/mermaid-cli -i "$src" -o "$dst" -b transparent
  else
    vesta_demo_die "neither mmdc nor npx found; install @mermaid-js/mermaid-cli"
  fi
  validate_svg_file "$dst" "$@"
  vesta_demo_log "rendered ${dst#"$VESTA_ROOT/"}"
}

mkdir -p "$OUT_DIR"
vesta_demo_event screens start "out_dir=${OUT_DIR}"

if [[ "$GRAFANA_ONLY" -eq 0 ]]; then
  validate_mermaid_file "$ARCH_MMD" "Asio" "WAL" "Publish" "Snapshot"
  validate_mermaid_file "$WAL_MMD" "VESTAWAL" "VREC" "CRC32C" "48" "52 + P"
  render_mermaid "$ARCH_MMD" "$OUT_DIR/architecture.svg" "Asio" "WAL" "Publish" "Snapshot"
  render_mermaid "$WAL_MMD" "$OUT_DIR/wal_layout.svg" "VESTAWAL" "VREC" "CRC32C" "48" "52 + P"
fi

if [[ "$DIAGRAMS_ONLY" -eq 0 ]]; then
  vesta_demo_require_cmd npx
  GRAFANA_PNG="$OUT_DIR/grafana.png"
  vesta_demo_log "capturing Grafana screenshot (${VIEWPORT}) from ${GRAFANA_URL}"
  npx --yes playwright@1.58.2 screenshot \
    --wait-for-selector "[data-testid='data-testid Panel header Commit Latency (p50 / p99)']" \
    --viewport-size="$VIEWPORT" \
    "$GRAFANA_URL" \
    "$GRAFANA_PNG"
  [[ -s "$GRAFANA_PNG" ]] || vesta_demo_die "failed to capture non-empty screenshot: $GRAFANA_PNG"
  vesta_demo_log "captured ${GRAFANA_PNG#"$VESTA_ROOT/"}"
fi

vesta_demo_event screens complete "out_dir=${OUT_DIR}"
vesta_demo_pass screens "assets generated in ${OUT_DIR}"
