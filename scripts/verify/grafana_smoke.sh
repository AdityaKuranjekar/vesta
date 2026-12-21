#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

echo "[grafana_smoke] validating monitoring JSON/YAML files..."
python3 - <<'PY'
import json
import re
from pathlib import Path
import yaml

FORBIDDEN_LABELS = ("token", "session_id", "payload")


def check_balanced(expr: str, ctx: str) -> None:
    pairs = {"(": ")", "{": "}", "[": "]"}
    stack = []
    in_str = None
    escaped = False
    for ch in expr:
        if in_str:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == in_str:
                in_str = None
            continue
        if ch in ("'", '"', "`"):
            in_str = ch
        elif ch in pairs:
            stack.append(pairs[ch])
        elif ch in pairs.values():
            assert stack and stack.pop() == ch, f"unbalanced brackets in {ctx}: {expr}"
    assert not in_str, f"unterminated string in {ctx}: {expr}"
    assert not stack, f"unclosed bracket in {ctx}: {expr}"


def check_no_forbidden_labels(text: str, ctx: str) -> None:
    for bad in FORBIDDEN_LABELS:
        assert not re.search(rf"\b{bad}\b", text, re.IGNORECASE), (
            f"forbidden unbounded label/term '{bad}' in {ctx}: {text}"
        )


# 1. Validate Prometheus config
prom = yaml.safe_load(Path("monitoring/prometheus.yml").read_text(encoding="utf-8"))
assert prom["global"]["scrape_interval"] == "5s", "prometheus global scrape_interval must be 5s"
rule_files = prom.get("rule_files", [])
assert "/etc/prometheus/rules/*.yml" in rule_files, "prometheus rule_files missing /etc/prometheus/rules/*.yml"

jobs = {j["job_name"]: j for j in prom.get("scrape_configs", [])}
assert "vesta" in jobs, "prometheus missing vesta scrape job"
assert jobs["vesta"].get("metrics_path", "/metrics") == "/metrics"
vesta_targets = [t for sc in jobs["vesta"].get("static_configs", []) for t in sc.get("targets", [])]
assert "vesta:9100" in vesta_targets, "vesta job missing vesta:9100 target"

assert "vesta-follower" in jobs, "prometheus missing optional vesta-follower scrape job"
follower_targets = [t for sc in jobs["vesta-follower"].get("static_configs", []) for t in sc.get("targets", [])]
assert "vesta-follower:9100" in follower_targets, "vesta-follower job missing vesta-follower:9100 target"

# 2. Validate alert and recording rules
rules_doc = yaml.safe_load(Path("monitoring/rules/vesta-alerts.yml").read_text(encoding="utf-8"))
groups = rules_doc.get("groups", [])
assert groups, "vesta-alerts.yml has no groups"
records = {}
alerts = {}
for g in groups:
    for r in g.get("rules", []):
        expr = r.get("expr", "").strip()
        assert expr, f"empty expr in rule {r}"
        check_balanced(expr, f"rule {r.get('record') or r.get('alert')}")
        check_no_forbidden_labels(expr, f"rule expr {r.get('record') or r.get('alert')}")
        for k, v in (r.get("labels") or {}).items():
            check_no_forbidden_labels(f"{k}={v}", f"rule labels {r.get('alert')}")
        if "record" in r:
            records[r["record"]] = expr
        if "alert" in r:
            alerts[r["alert"]] = r

expected_records = {
    "vesta:commit_latency:p50",
    "vesta:commit_latency:p99",
    "vesta:resume_stall:p95",
    "vesta:cache_utilization_ratio",
}
assert expected_records.issubset(records), f"missing recording rules: {expected_records - set(records)}"

expected_alerts = {
    "VestaWritePathClosed",
    "VestaCommitLatencyHigh",
    "VestaQueueBackpressure",
    "VestaRecoverySlow",
    "VestaCacheQuotaNearLimit",
}
assert expected_alerts.issubset(alerts), f"missing alert rules: {expected_alerts - set(alerts)}"
assert "vesta_write_path_open == 0" in alerts["VestaWritePathClosed"]["expr"], (
    "VestaWritePathClosed must trigger on vesta_write_path_open == 0"
)

# 3. Validate Grafana provisioning YAMLs
ds_doc = yaml.safe_load(
    Path("monitoring/grafana/provisioning/datasources/prometheus.yml").read_text(encoding="utf-8")
)
ds_list = ds_doc.get("datasources", [])
assert any(
    d.get("uid") == "prometheus" and d.get("url") == "http://prometheus:9090" and d.get("type") == "prometheus"
    for d in ds_list
), "Grafana prometheus datasource provisioning invalid"

db_prov = yaml.safe_load(
    Path("monitoring/grafana/provisioning/dashboards/dashboards.yml").read_text(encoding="utf-8")
)
providers = db_prov.get("providers", [])
assert any(
    p.get("options", {}).get("path") == "/var/lib/grafana/dashboards"
    for p in providers
), "Grafana dashboard provider path invalid"


# 4. Validate both Grafana dashboards
def validate_dashboard(path_str: str, expected_uid: str, expected_panels: int, required_metrics: list[str]) -> None:
    dash = json.loads(Path(path_str).read_text(encoding="utf-8"))
    assert dash.get("uid") == expected_uid, f"{path_str}: unexpected uid {dash.get('uid')}"
    assert dash.get("style") == "dark", f"{path_str}: expected dark theme"
    panels = dash.get("panels", [])
    assert len(panels) == expected_panels, f"{path_str}: expected {expected_panels} panels, got {len(panels)}"
    ann_exprs = [a.get("expr", "") for a in dash.get("annotations", {}).get("list", [])]
    assert any("vesta_demo_event" in e for e in ann_exprs), f"{path_str}: missing vesta_demo_event annotation"

    all_exprs = []
    panel_ids = set()
    for p in panels:
        pid = p.get("id")
        assert pid not in panel_ids, f"{path_str}: duplicate panel id {pid}"
        panel_ids.add(pid)
        assert p.get("title", "").strip(), f"{path_str}: panel {pid} missing title"
        assert p.get("description", "").strip(), f"{path_str}: panel {pid} missing description"
        assert p.get("datasource", {}).get("uid") == "prometheus", f"{path_str}: panel {pid} wrong datasource"
        targets = p.get("targets", [])
        assert targets, f"{path_str}: panel {pid} has no targets"
        for t in targets:
            expr = t.get("expr", "").strip()
            assert expr, f"{path_str}: panel {pid} empty expr"
            check_balanced(expr, f"{path_str} panel {pid}")
            check_no_forbidden_labels(expr, f"{path_str} panel {pid}")
            all_exprs.append(expr)

    joined = "\n".join(all_exprs)
    for metric in required_metrics:
        assert metric in joined, f"{path_str}: missing expected metric {metric}"


validate_dashboard(
    "monitoring/grafana/dashboards/vesta-overview.json",
    expected_uid="vesta-overview",
    expected_panels=8,
    required_metrics=[
        "vesta_commit_latency_seconds_bucket",
        "vesta_fsync_batch_records",
        "vesta_queue_depth",
        "vesta_queue_bytes",
        "vesta_write_path_open",
        "vesta_recovery_seconds",
        "vesta_cache_bytes",
        "vesta_resume_stall_seconds_bucket",
        "vesta_prefetch_wasted_bytes_total",
    ],
)

validate_dashboard(
    "monitoring/grafana/dashboards/vesta-cache-study.json",
    expected_uid="vesta-cache-study",
    expected_panels=5,
    required_metrics=[
        "vesta_cache_bytes",
        "vesta_resume_stall_seconds_bucket",
        "vesta_prefetch_wasted_bytes_total",
        "vesta_commit_latency_seconds_bucket",
    ],
)

# 5. Validate compose.yaml mounts
compose = yaml.safe_load(Path("compose.yaml").read_text(encoding="utf-8"))
prom_vols = compose["services"]["prometheus"].get("volumes", [])
assert "./monitoring/prometheus.yml:/etc/prometheus/prometheus.yml:ro" in prom_vols, (
    "compose.yaml missing prometheus.yml mount"
)
assert "./monitoring/rules:/etc/prometheus/rules:ro" in prom_vols, (
    "compose.yaml missing ./monitoring/rules:/etc/prometheus/rules:ro mount"
)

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
curl -fsS --retry 30 --retry-delay 1 --retry-all-errors http://127.0.0.1:3000/api/dashboards/uid/vesta-overview | python3 -c '
import json, sys
payload = json.load(sys.stdin)
dash = payload["dashboard"]
assert dash["uid"] == "vesta-overview"
assert len(dash["panels"]) == 8
print("Grafana API dashboard vesta-overview OK: 8 panels")
'

echo "[grafana_smoke] verifying provisioned dashboard vesta-cache-study..."
curl -fsS --retry 30 --retry-delay 1 --retry-all-errors http://127.0.0.1:3000/api/dashboards/uid/vesta-cache-study | python3 -c '
import json, sys
payload = json.load(sys.stdin)
dash = payload["dashboard"]
assert dash["uid"] == "vesta-cache-study"
assert len(dash["panels"]) == 5
print("Grafana API dashboard vesta-cache-study OK: 5 panels")
'

echo "[grafana_smoke] verifying Prometheus scrape target vesta:9100 and loaded rules..."
curl -fsS http://127.0.0.1:9090/api/v1/targets | python3 -c '
import json, sys
payload = json.load(sys.stdin)
targets = payload["data"]["activeTargets"]
assert any(t["labels"].get("job") == "vesta" for t in targets), "vesta scrape job missing"
print("Prometheus target vesta OK")
'

curl -fsS http://127.0.0.1:9090/api/v1/rules | python3 -c '
import json, sys
payload = json.load(sys.stdin)
groups = payload["data"]["groups"]
names = {r["name"] for g in groups for r in g.get("rules", [])}
assert "VestaWritePathClosed" in names, "VestaWritePathClosed alert rule not loaded"
assert "vesta:commit_latency:p99" in names, "vesta:commit_latency:p99 recording rule not loaded"
print("Prometheus rules loaded OK")
'

echo "[grafana_smoke] PASS"
