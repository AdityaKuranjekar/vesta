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
"${COMPOSE[@]}" up -d --build --wait --wait-timeout 30 vesta

SESSION_ID="smoke-sess-$$"
export PYTHONPATH="${ROOT_DIR}/sdk/python:${PYTHONPATH:-}"

echo "[docker_smoke] creating and committing session ${SESSION_ID}..."
EXPECTED_VER="$(python3 - "$SESSION_ID" <<'PY'
import sys
from vesta import Patch, VestaClient

sess_id = sys.argv[1]
with VestaClient(host="127.0.0.1", port=7070, tenant_id="demo", token="vesta-dev-token-demo") as client:
    created = client.create(sess_id)
    committed = client.commit(sess_id, created.version, [Patch("set", "step", b"persisted")])
    print(committed.version)
PY
)"
echo "[docker_smoke] committed version=${EXPECTED_VER}"

echo "[docker_smoke] killing and replacing vesta (preserving vesta-data volume)..."
"${COMPOSE[@]}" kill -s SIGKILL vesta
"${COMPOSE[@]}" rm -f vesta
"${COMPOSE[@]}" up -d --wait --wait-timeout 30 vesta

echo "[docker_smoke] verifying committed version survives replacement..."
python3 - "$SESSION_ID" "$EXPECTED_VER" <<'PY'
import sys
from vesta import VestaClient

sess_id, expected_ver = sys.argv[1], int(sys.argv[2])
with VestaClient(host="127.0.0.1", port=7070, tenant_id="demo", token="vesta-dev-token-demo") as client:
    got = client.get(sess_id)
    assert got["version"] == expected_ver, f"version mismatch: {got['version']} != {expected_ver}"
    assert got["state"]["step"][0]["inline"] == b"persisted"
PY

echo "[docker_smoke] PASS"
