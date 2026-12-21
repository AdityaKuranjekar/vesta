#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

echo "[grafana_smoke] validating monitoring JSON/YAML files..."
python3 - <<'PY'
import json
from pathlib import Path

dash_path = Path("monitoring/grafana/dashboards/vesta-overview.json")
dash = json.loads(dash_path.read_text(encoding="utf-8"))
assert dash.get("uid") == "vesta-overview", f"unexpected uid: {dash.get('uid')}"
assert dash.get("style") == "dark", f"unexpected style: {dash.get('style')}"
panels = dash.get("panels", [])
assert len(panels) == 8, f"expected 8 panels, got {len(panels)}"
ann_exprs = [a.get("expr", "") for a in dash.get("annotations", {}).get("list", [])]
assert any("vesta_demo_event" in e for e in ann_exprs), "missing vesta_demo_event annotation"

try:
    import yaml
except ImportError:
    yaml = None

if yaml is not None:
    for yml in [
        "monitoring/prometheus.yml",
        "monitoring/grafana/provisioning/datasources/prometheus.yml",
        "monitoring/grafana/provisioning/dashboards/dashboards.yml",
    ]:
        yaml.safe_load(Path(yml).read_text(encoding="utf-8"))
print("static monitoring validation OK")
PY

if [ "${VESTA_STATIC_ONLY:-0}" = "1" ]; then
  echo "[grafana_smoke] static-only PASS"
  exit 0
fi

PROJECT_NAME="${VESTA_GRAFANA_SMOKE_PROJECT:-vesta-grafana-smoke-$$}"
COMPOSE=(docker compose -p "$PROJECT_NAME" -f compose.yaml --profile monitoring)

cleanup() {
  "${COMPOSE[@]}" down -v --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT

echo "[grafana_smoke] starting monitoring stack..."
"${COMPOSE[@]}" up -d --build vesta prometheus grafana

echo "[grafana_smoke] waiting for Prometheus on http://127.0.0.1:9090/-/ready..."
for i in $(seq 1 30); do
  if curl -fsS http://127.0.0.1:9090/-/ready >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 30 ]; then
    echo "ERROR: Prometheus failed to become ready" >&2
    exit 1
  fi
  sleep 1
done

echo "[grafana_smoke] waiting for Grafana on http://127.0.0.1:3000/api/health..."
for i in $(seq 1 30); do
  if curl -fsS http://127.0.0.1:3000/api/health >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 30 ]; then
    echo "ERROR: Grafana failed to become ready" >&2
    exit 1
  fi
  sleep 1
done

echo "[grafana_smoke] verifying provisioned dashboard vesta-overview..."
curl -fsS http://127.0.0.1:3000/api/dashboards/uid/vesta-overview | python3 -c '
import json, sys
payload = json.load(sys.stdin)
dash = payload["dashboard"]
assert dash["uid"] == "vesta-overview"
assert len(dash["panels"]) == 8
print("Grafana API dashboard OK: 8 panels")
'

echo "[grafana_smoke] verifying Prometheus scrape target vesta:9100..."
curl -fsS http://127.0.0.1:9090/api/v1/targets | python3 -c '
import json, sys
payload = json.load(sys.stdin)
targets = payload["data"]["activeTargets"]
assert any(t["labels"].get("job") == "vesta" for t in targets), "vesta scrape job missing"
print("Prometheus target vesta OK")
'

echo "[grafana_smoke] PASS"
