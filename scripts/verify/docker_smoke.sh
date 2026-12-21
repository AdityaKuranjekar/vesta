#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

PROJECT_NAME="${VESTA_SMOKE_PROJECT:-vesta-smoke-$$}"
COMPOSE=(docker compose -p "$PROJECT_NAME" -f compose.yaml)

cleanup() {
  "${COMPOSE[@]}" down -v --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT

echo "[docker_smoke] validating compose.yaml..."
"${COMPOSE[@]}" config --quiet

echo "[docker_smoke] building and starting vesta..."
"${COMPOSE[@]}" up -d --build vesta

echo "[docker_smoke] waiting for readiness on http://127.0.0.1:9100/health..."
for i in $(seq 1 30); do
  if curl -fsS http://127.0.0.1:9100/health >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 30 ]; then
    echo "ERROR: vesta failed to become healthy within 30s" >&2
    "${COMPOSE[@]}" logs vesta >&2 || true
    exit 1
  fi
  sleep 1
done

SESSION_ID="smoke-sess-$(date +%s)"
export PYTHONPATH="${ROOT_DIR}/sdk/python:${PYTHONPATH:-}"

echo "[docker_smoke] creating and committing session ${SESSION_ID}..."
EXPECTED_VER="$(python3 - "$SESSION_ID" <<'PY'
import sys
from vesta import VestaClient

sess_id = sys.argv[1]
with VestaClient(host="127.0.0.1", port=7070, tenant="demo", token="vesta-dev-token-demo") as client:
    created = client.create_session(sess_id, {"step": "init"})
    committed = client.commit(sess_id, expected_version=created["version"], patch={"step": "persisted"})
    print(committed["version"])
PY
)"
echo "[docker_smoke] committed version=${EXPECTED_VER}"

echo "[docker_smoke] replacing vesta container (preserving vesta-data volume)..."
"${COMPOSE[@]}" rm -sf vesta
"${COMPOSE[@]}" up -d vesta

for i in $(seq 1 30); do
  if curl -fsS http://127.0.0.1:9100/health >/dev/null 2>&1; then
    break
  fi
  if [ "$i" -eq 30 ]; then
    echo "ERROR: vesta failed to recover after container replacement" >&2
    "${COMPOSE[@]}" logs vesta >&2 || true
    exit 1
  fi
  sleep 1
done

echo "[docker_smoke] verifying committed version survives replacement..."
python3 - "$SESSION_ID" "$EXPECTED_VER" <<'PY'
import sys
from vesta import VestaClient

sess_id, expected_ver = sys.argv[1], int(sys.argv[2])
with VestaClient(host="127.0.0.1", port=7070, tenant="demo", token="vesta-dev-token-demo") as client:
    got = client.get(sess_id)
    assert int(got["version"]) == expected_ver, f"version mismatch: {got['version']} != {expected_ver}"
PY

echo "[docker_smoke] PASS"
