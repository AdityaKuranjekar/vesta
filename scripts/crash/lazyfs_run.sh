#!/usr/bin/env bash
# scripts/crash/lazyfs_run.sh: LazyFS page-cache drop & crash-recovery harness for Vesta (T154)
# SPEC: docs/spec.md (INV-1, ADR-012)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

LAZYFS_REPO="https://github.com/dsrhaslab/lazyfs.git"
LAZYFS_COMMIT="3edad01aa936b81fed9bd64e47e725fc5ef6c977"
LAZYFS_DIR="${HOME}/.local/lazyfs"
ROOT_DIR="/tmp/lazyfs-root"
MOUNT_DIR="/tmp/vesta-lazy"
CONFIG_TEMPLATE="${SCRIPT_DIR}/lazyfs.toml"
WORKLOAD_PY="${SCRIPT_DIR}/workload.py"

SEEDS=3
OPS=40
SESSIONS=4
PORT=17070
MGMT_PORT=19100
TENANT="lazyfs-tenant"
TOKEN="lazyfs-token"
DRY_RUN=0
SKIP_NEGCTL=0
INCLUDE_BLOBS=0
OUT_DIR=""
VESTAD_BIN="${VESTAD:-}"
NEGCTL_BIN="${NEGCTL_VESTAD:-}"

ACTIVE_VESTAD_PID=""
ACTIVE_LAZYFS_PID=""
ACTIVE_MOUNTED=0
FIFO_DONE_OPEN=0

usage() {
  cat <<'EOF'
Usage: scripts/crash/lazyfs_run.sh [options]

Options:
  --seeds N              Number of seeded crash cycles to run (default: 3; gate: 20)
  --ops N                Mutations per seed (default: 40)
  --sessions N           Sessions per seed (default: 4)
  --port P               TCP port for vestad (default: 17070)
  --mgmt-port P          Management HTTP port for vestad (default: 19100)
  --include-blobs        Include >16 KiB values to test blob durability
  --dry-run              Validate config/scripts and simulate seeds without FUSE or vestad
  --skip-negctl          Skip the VESTA_TEST_OMIT_SYNC negative-control pass
  --lazyfs-dir PATH      LazyFS clone/build directory (default: ~/.local/lazyfs)
  --root-dir PATH        LazyFS backing root directory (default: /tmp/lazyfs-root)
  --mount-dir PATH       LazyFS FUSE mountpoint (default: /tmp/vesta-lazy)
  --out-dir PATH         Output directory for summary.json and logs
  --vestad PATH          Path to normal vestad binary (or set VESTAD env var)
  --negctl-vestad PATH   Path to VESTA_TEST_OMIT_SYNC=ON vestad binary (or set NEGCTL_VESTAD)
  -h, --help             Show this help message
EOF
}

log() {
  printf '[lazyfs_run %s] %s\n' "$(date -u +"%Y-%m-%dT%H:%M:%SZ")" "$*"
}

die() {
  printf '[lazyfs_run %s] ERROR: %s\n' "$(date -u +"%Y-%m-%dT%H:%M:%SZ")" "$*" >&2
  exit 1
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --seeds) SEEDS="${2:?missing value for --seeds}"; shift 2 ;;
    --ops) OPS="${2:?missing value for --ops}"; shift 2 ;;
    --sessions) SESSIONS="${2:?missing value for --sessions}"; shift 2 ;;
    --port) PORT="${2:?missing value for --port}"; shift 2 ;;
    --mgmt-port) MGMT_PORT="${2:?missing value for --mgmt-port}"; shift 2 ;;
    --include-blobs) INCLUDE_BLOBS=1; shift ;;
    --dry-run) DRY_RUN=1; shift ;;
    --skip-negctl) SKIP_NEGCTL=1; shift ;;
    --lazyfs-dir) LAZYFS_DIR="${2:?missing value for --lazyfs-dir}"; shift 2 ;;
    --root-dir) ROOT_DIR="${2:?missing value for --root-dir}"; shift 2 ;;
    --mount-dir) MOUNT_DIR="${2:?missing value for --mount-dir}"; shift 2 ;;
    --out-dir) OUT_DIR="${2:?missing value for --out-dir}"; shift 2 ;;
    --vestad) VESTAD_BIN="${2:?missing value for --vestad}"; shift 2 ;;
    --negctl-vestad) NEGCTL_BIN="${2:?missing value for --negctl-vestad}"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown argument: $1" ;;
  esac
done

[[ "$SEEDS" =~ ^[1-9][0-9]*$ ]] || die "--seeds must be a positive integer"
[[ "$OPS" =~ ^[1-9][0-9]*$ ]] || die "--ops must be a positive integer"
[[ -f "$CONFIG_TEMPLATE" ]] || die "missing LazyFS config template: $CONFIG_TEMPLATE"
[[ -f "$WORKLOAD_PY" ]] || die "missing workload script: $WORKLOAD_PY"

GIT_SHA="$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || printf 'unknown')"
if [[ -z "$OUT_DIR" ]]; then
  if [[ "$DRY_RUN" -eq 1 ]]; then
    OUT_DIR="/tmp/vesta-lazyfs-dryrun-${GIT_SHA}"
  else
    OUT_DIR="${REPO_ROOT}/benchmarks/results/${GIT_SHA}/lazyfs"
  fi
fi

mkdir -p "$OUT_DIR"

stop_vestad() {
  if [[ -n "$ACTIVE_VESTAD_PID" ]] && kill -0 "$ACTIVE_VESTAD_PID" 2>/dev/null; then
    kill -TERM "$ACTIVE_VESTAD_PID" 2>/dev/null || true
    wait "$ACTIVE_VESTAD_PID" 2>/dev/null || true
  fi
  ACTIVE_VESTAD_PID=""
}

close_fifo_done() {
  if [[ "$FIFO_DONE_OPEN" -eq 1 ]]; then
    exec 3<&- 2>/dev/null || true
    FIFO_DONE_OPEN=0
  fi
}

unmount_lazyfs() {
  close_fifo_done
  if [[ "$ACTIVE_MOUNTED" -eq 1 ]]; then
    if command -v fusermount3 >/dev/null 2>&1; then
      fusermount3 -uz "$MOUNT_DIR" 2>/dev/null || true
    elif command -v fusermount >/dev/null 2>&1; then
      fusermount -uz "$MOUNT_DIR" 2>/dev/null || true
    fi
    ACTIVE_MOUNTED=0
  fi
  if [[ -n "$ACTIVE_LAZYFS_PID" ]] && kill -0 "$ACTIVE_LAZYFS_PID" 2>/dev/null; then
    kill -TERM "$ACTIVE_LAZYFS_PID" 2>/dev/null || true
    wait "$ACTIVE_LAZYFS_PID" 2>/dev/null || true
  fi
  ACTIVE_LAZYFS_PID=""
}

cleanup() {
  stop_vestad
  unmount_lazyfs
}
trap cleanup EXIT INT TERM

find_vestad() {
  local candidate
  for candidate in \
    "$VESTAD_BIN" \
    "${REPO_ROOT}/build/release/vestad" \
    "${REPO_ROOT}/build/asan/vestad" \
    "${REPO_ROOT}/build/debug/vestad"
  do
    if [[ -n "$candidate" && -x "$candidate" ]]; then
      printf '%s\n' "$candidate"
      return 0
    fi
  done
  return 1
}

ensure_lazyfs() {
  local bin_path="${LAZYFS_DIR}/lazyfs/build/lazyfs"
  if [[ -x "$bin_path" && -d "${LAZYFS_DIR}/.git" ]]; then
    local current_commit
    current_commit="$(git -C "$LAZYFS_DIR" rev-parse HEAD 2>/dev/null || true)"
    if [[ "$current_commit" == "$LAZYFS_COMMIT" ]]; then
      printf '%s\n' "$bin_path"
      return 0
    fi
  fi

  log "Cloning/building LazyFS (${LAZYFS_COMMIT}) into ${LAZYFS_DIR}" >&2
  mkdir -p "$(dirname "$LAZYFS_DIR")"
  if [[ ! -d "$LAZYFS_DIR/.git" ]]; then
    git clone "$LAZYFS_REPO" "$LAZYFS_DIR" >&2
  fi
  git -C "$LAZYFS_DIR" fetch --quiet origin >&2
  git -C "$LAZYFS_DIR" checkout --quiet "$LAZYFS_COMMIT" >&2

  if [[ -f "${LAZYFS_DIR}/libs/libpcache/build.sh" ]]; then
    (cd "${LAZYFS_DIR}/libs/libpcache" && bash ./build.sh) >&2
  fi
  if [[ -f "${LAZYFS_DIR}/lazyfs/build.sh" ]]; then
    (cd "${LAZYFS_DIR}/lazyfs" && bash ./build.sh) >&2
  else
    cmake -S "${LAZYFS_DIR}/lazyfs" -B "${LAZYFS_DIR}/lazyfs/build" -DLAZYFS_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Release >&2
    cmake --build "${LAZYFS_DIR}/lazyfs/build" -j"${CMAKE_BUILD_PARALLEL_LEVEL:-4}" >&2
  fi

  [[ -x "$bin_path" ]] || die "failed to locate built lazyfs binary at ${bin_path}"
  printf '%s\n' "$bin_path"
}

ensure_negctl_vestad() {
  if [[ -n "$NEGCTL_BIN" && -x "$NEGCTL_BIN" ]]; then
    printf '%s\n' "$NEGCTL_BIN"
    return 0
  fi
  local neg_build="${REPO_ROOT}/build/negctl-lazyfs"
  if [[ ! -x "${neg_build}/vestad" ]]; then
    log "Building negative-control vestad (-DVESTA_TEST_OMIT_SYNC=ON) into ${neg_build}" >&2
    cmake --preset release -B "$neg_build" -DVESTA_TEST_OMIT_SYNC=ON >&2
    cmake --build "$neg_build" --target vestad -j"${CMAKE_BUILD_PARALLEL_LEVEL:-4}" >&2
  fi
  [[ -x "${neg_build}/vestad" ]] || die "negative-control vestad not found at ${neg_build}/vestad"
  printf '%s\n' "${neg_build}/vestad"
}

render_lazyfs_toml() {
  local dst="$1"
  local fifo="$2"
  local fifo_done="$3"
  local logfile="$4"
  sed \
    -e "s|fifo_path = \".*\"|fifo_path = \"${fifo}\"|" \
    -e "s|fifo_path_completed = \".*\"|fifo_path_completed = \"${fifo_done}\"|" \
    -e "s|logfile = \".*\"|logfile = \"${logfile}\"|" \
    "$CONFIG_TEMPLATE" > "$dst"
}

write_vestad_config() {
  local conf_path="$1"
  local tenants_path="$2"
  local data_dir="$3"
  printf '%s = %s\n' "$TENANT" "$TOKEN" > "$tenants_path"
  cat > "$conf_path" <<EOF
data_dir = ${data_dir}
listen_addr = 127.0.0.1:${PORT}
mgmt_addr = 127.0.0.1:${MGMT_PORT}
tenants_file = ${tenants_path}
EOF
}

mount_lazyfs() {
  local lazyfs_bin="$1"
  local cfg_path="$2"
  local lazyfs_stdout="$3"
  local fifo="$4"
  local fifo_done="$5"
  if mountpoint -q "$MOUNT_DIR" 2>/dev/null; then
    if command -v fusermount3 >/dev/null 2>&1; then
      fusermount3 -uz "$MOUNT_DIR" 2>/dev/null || true
    elif command -v fusermount >/dev/null 2>&1; then
      fusermount -uz "$MOUNT_DIR" 2>/dev/null || true
    fi
  fi
  mkdir -p "$ROOT_DIR" "$MOUNT_DIR"
  rm -rf "${MOUNT_DIR:?}/vesta-data"
  rm -f "$fifo" "$fifo_done"
  "$lazyfs_bin" "$MOUNT_DIR" --config-path "$cfg_path" -o "modules=subdir,subdir=${ROOT_DIR}" -f \
    >"$lazyfs_stdout" 2>&1 &
  ACTIVE_LAZYFS_PID=$!
  ACTIVE_MOUNTED=1

  local tries=100
  while (( tries > 0 )); do
    kill -0 "$ACTIVE_LAZYFS_PID" 2>/dev/null || die "lazyfs failed to mount (see ${lazyfs_stdout})"
    if [[ -p "$fifo" && -p "$fifo_done" ]] && mountpoint -q "$MOUNT_DIR" 2>/dev/null; then
      break
    fi
    sleep 0.1
    tries=$((tries - 1))
  done
  mountpoint -q "$MOUNT_DIR" 2>/dev/null || die "LazyFS did not mount ${MOUNT_DIR} in time (see ${lazyfs_stdout})"
  [[ -p "$fifo" ]] || die "LazyFS fault FIFO missing after mount: ${fifo} (see ${lazyfs_stdout})"
  [[ -p "$fifo_done" ]] || die "LazyFS completed FIFO missing after mount: ${fifo_done} (see ${lazyfs_stdout})"

  exec 3<> "$fifo_done"
  FIFO_DONE_OPEN=1
  sleep 0.1
  kill -0 "$ACTIVE_LAZYFS_PID" 2>/dev/null || die "lazyfs exited after mount (see ${lazyfs_stdout})"
}

wait_for_port() {
  local port="$1"
  local tries=100
  while (( tries > 0 )); do
    if python3 -c "import socket, sys; s = socket.socket(); s.settimeout(0.2); rc = s.connect_ex(('127.0.0.1', int(sys.argv[1]))); s.close(); sys.exit(0 if rc == 0 else 1)" "$port"; then
      return 0
    fi
    sleep 0.05
    tries=$((tries - 1))
  done
  return 1
}

now_ms() {
  python3 -c 'import time; print(int(time.monotonic() * 1000))'
}

run_dry_mode() {
  log "Running in --dry-run mode (seeds=${SEEDS}, ops=${OPS}, out=${OUT_DIR})"
  python3 "$WORKLOAD_PY" --selftest

  local seed_reports=()
  local seed
  for seed in $(seq 1 "$SEEDS"); do
    local sdir="${OUT_DIR}/seed-${seed}"
    mkdir -p "$sdir"
    local cfg_rendered="${sdir}/lazyfs.toml"
    render_lazyfs_toml "$cfg_rendered" "${sdir}/lazyfs.fifo" "${sdir}/lazyfs.fifo.completed" "${sdir}/lazyfs.log"

    local extra_args=()
    if [[ "$INCLUDE_BLOBS" -eq 1 ]]; then
      extra_args+=(--include-blobs)
    fi

    python3 "$WORKLOAD_PY" \
      --dry-run \
      --seed "$seed" \
      --ops "$OPS" \
      --sessions "$SESSIONS" \
      --tenant "$TENANT" \
      --token "$TOKEN" \
      --acks "${sdir}/acks.json" \
      "${extra_args[@]}"

    python3 "$WORKLOAD_PY" \
      --dry-run \
      --verify "${sdir}/acks.json" \
      --report "${sdir}/verify.json"

    seed_reports+=("${sdir}/verify.json")
  done

  python3 - "$OUT_DIR" "$GIT_SHA" "$LAZYFS_REPO" "$LAZYFS_COMMIT" "$SEEDS" "$SKIP_NEGCTL" "${seed_reports[@]}" <<'PY'
import datetime
import json
from pathlib import Path
import sys

out_dir = Path(sys.argv[1])
git_sha = sys.argv[2]
repo = sys.argv[3]
commit = sys.argv[4]
seeds = int(sys.argv[5])
skip_negctl = bool(int(sys.argv[6]))
report_paths = [Path(p) for p in sys.argv[7:]]

per_seed = [json.loads(p.read_text(encoding="utf-8")) for p in report_paths]
total_acked = sum(r["acked_count"] for r in per_seed)
total_lost = sum(r["lost_acks"] for r in per_seed)
passed = sum(1 for r in per_seed if r["status"] == "PASS")
negctl_status = "skipped" if skip_negctl else "simulated-caught"

summary = {
    "schema_version": 1,
    "mode": "dry-run",
    "git_sha": git_sha,
    "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "lazyfs_repo": repo,
    "lazyfs_commit": commit,
    "seeds": seeds,
    "lost_acks": total_lost,
    "negative_control": negctl_status,
    "recovery_p50_ms": 0.0,
    "seeds_requested": seeds,
    "seeds_passed": passed,
    "total_acked": total_acked,
    "total_lost_acks": total_lost,
    "negative_control_status": negctl_status,
    "per_seed": per_seed,
}
(out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
print(
    f"[lazyfs_run] DRY-RUN PASS: {passed}/{seeds} seeds, "
    f"total_acked={total_acked}, total_lost_acks={total_lost}, "
    f"summary={out_dir / 'summary.json'}"
)
PY
}

run_single_live_cycle() {
  local init_vestad_path="$1"
  local vestad_path="$2"
  local lazyfs_bin="$3"
  local seed="$4"
  local cycle_dir="$5"
  local expect_failure="$6"

  mkdir -p "$cycle_dir"
  local fifo="${cycle_dir}/lazyfs.fifo"
  local fifo_done="${cycle_dir}/lazyfs.fifo.completed"
  local lazyfs_log="${cycle_dir}/lazyfs.log"
  local lazyfs_cfg="${cycle_dir}/lazyfs.toml"
  local vestad_cfg="${cycle_dir}/vestad.conf"
  local tenants_file="${cycle_dir}/tenants"
  local data_dir="${MOUNT_DIR}/vesta-data"

  rm -rf "${ROOT_DIR}/vesta-data"
  mkdir -p "${ROOT_DIR}/vesta-data"
  render_lazyfs_toml "$lazyfs_cfg" "$fifo" "$fifo_done" "$lazyfs_log"
  write_vestad_config "$vestad_cfg" "$tenants_file" "$data_dir"

  mount_lazyfs "$lazyfs_bin" "$lazyfs_cfg" "${cycle_dir}/lazyfs.stdout.log" "$fifo" "$fifo_done"

  if ! "$init_vestad_path" --init --config "$vestad_cfg" >"${cycle_dir}/vestad.init.log" 2>&1; then
    die "vestad --init failed with ${init_vestad_path} (see ${cycle_dir}/vestad.init.log)"
  fi

  "$vestad_path" --config "$vestad_cfg" >"${cycle_dir}/vestad.pre.log" 2>&1 &
  ACTIVE_VESTAD_PID=$!
  wait_for_port "$PORT" || die "vestad failed to listen on port ${PORT} (see ${cycle_dir}/vestad.pre.log)"

  local extra_args=()
  if [[ "$INCLUDE_BLOBS" -eq 1 ]]; then
    extra_args+=(--include-blobs)
  fi

  python3 "$WORKLOAD_PY" \
    --seed "$seed" \
    --ops "$OPS" \
    --sessions "$SESSIONS" \
    --host 127.0.0.1 \
    --port "$PORT" \
    --tenant "$TENANT" \
    --token "$TOKEN" \
    --acks "${cycle_dir}/acks.json" \
    "${extra_args[@]}"

  [[ -p "$fifo" ]] || die "LazyFS fault FIFO missing before clear-cache: ${fifo}"
  printf 'lazyfs::clear-cache\n' > "$fifo"
  local done_line=""
  if ! IFS= read -t 5 -r done_line <&3; then
    die "LazyFS did not acknowledge clear-cache via ${fifo_done}"
  fi
  if [[ "$done_line" != "finished::clear-cache" ]]; then
    die "unexpected LazyFS completion line: ${done_line}"
  fi

  if [[ -n "$ACTIVE_VESTAD_PID" ]] && kill -0 "$ACTIVE_VESTAD_PID" 2>/dev/null; then
    kill -9 "$ACTIVE_VESTAD_PID" 2>/dev/null || true
    wait "$ACTIVE_VESTAD_PID" 2>/dev/null || true
  fi
  ACTIVE_VESTAD_PID=""

  unmount_lazyfs
  mount_lazyfs "$lazyfs_bin" "$lazyfs_cfg" "${cycle_dir}/lazyfs.post.stdout.log" "$fifo" "$fifo_done"

  local t_start t_ready recovery_ms
  t_start="$(now_ms)"
  "$vestad_path" --config "$vestad_cfg" >"${cycle_dir}/vestad.post.log" 2>&1 &
  ACTIVE_VESTAD_PID=$!
  if ! wait_for_port "$PORT"; then
    stop_vestad
    unmount_lazyfs
    if [[ "$expect_failure" -eq 1 ]]; then
      log "Negative control failed to restart after clear-cache as expected (see ${cycle_dir}/vestad.post.log)"
      return 0
    fi
    die "vestad failed to restart on port ${PORT} (see ${cycle_dir}/vestad.post.log)"
  fi
  t_ready="$(now_ms)"
  recovery_ms=$((t_ready - t_start))

  local verify_rc=0
  python3 "$WORKLOAD_PY" \
    --verify "${cycle_dir}/acks.json" \
    --host 127.0.0.1 \
    --port "$PORT" \
    --tenant "$TENANT" \
    --token "$TOKEN" \
    --report "${cycle_dir}/verify.json" || verify_rc=$?

  stop_vestad
  unmount_lazyfs
  rm -f "$fifo" "$fifo_done"

  if [[ -f "${cycle_dir}/verify.json" ]]; then
    python3 - "${cycle_dir}/verify.json" "$recovery_ms" <<'PY'
import json
from pathlib import Path
import sys

p = Path(sys.argv[1])
data = json.loads(p.read_text(encoding="utf-8"))
data["recovery_ms"] = int(sys.argv[2])
p.write_text(json.dumps(data, indent=2, sort_keys=True) + "\n", encoding="utf-8")
PY
  fi

  if [[ "$expect_failure" -eq 1 ]]; then
    if [[ "$verify_rc" -eq 0 ]]; then
      die "negative control did NOT fail (omitted sync was not caught!)"
    fi
    log "Negative control caught omitted sync as expected (exit=${verify_rc})"
    return 0
  fi

  return "$verify_rc"
}

if [[ "$DRY_RUN" -eq 1 ]]; then
  run_dry_mode
  exit 0
fi

[[ -e /dev/fuse ]] || die "/dev/fuse not found; LazyFS requires FUSE3 on Linux/WSL2"
command -v python3 >/dev/null 2>&1 || die "python3 is required"

VESTAD_PATH="$(find_vestad)" || die "vestad binary not found; build with cmake --build --preset release (or pass --vestad)"
LAZYFS_BIN="$(ensure_lazyfs)"

log "Using vestad=${VESTAD_PATH} lazyfs=${LAZYFS_BIN} seeds=${SEEDS} out=${OUT_DIR}"

SEED_REPORTS=()
OVERALL_RC=0
for seed in $(seq 1 "$SEEDS"); do
  sdir="${OUT_DIR}/seed-${seed}"
  if ! run_single_live_cycle "$VESTAD_PATH" "$VESTAD_PATH" "$LAZYFS_BIN" "$seed" "$sdir" 0; then
    OVERALL_RC=1
  fi
  SEED_REPORTS+=("${sdir}/verify.json")
done

NEGCTL_STATUS="skipped"
if [[ "$SKIP_NEGCTL" -eq 0 ]]; then
  NEGCTL_PATH="$(ensure_negctl_vestad)"
  log "Running negative control with negctl_vestad=${NEGCTL_PATH} (init via ${VESTAD_PATH})"
  if run_single_live_cycle "$VESTAD_PATH" "$NEGCTL_PATH" "$LAZYFS_BIN" 1 "${OUT_DIR}/negctl" 1; then
    NEGCTL_STATUS="caught"
  else
    NEGCTL_STATUS="missed"
    OVERALL_RC=1
  fi
fi

python3 - "$OUT_DIR" "$GIT_SHA" "$LAZYFS_REPO" "$LAZYFS_COMMIT" "$SEEDS" "$NEGCTL_STATUS" "${SEED_REPORTS[@]}" <<'PY'
import datetime
import json
from pathlib import Path
import statistics
import sys

out_dir = Path(sys.argv[1])
git_sha = sys.argv[2]
repo = sys.argv[3]
commit = sys.argv[4]
seeds = int(sys.argv[5])
negctl_status = sys.argv[6]
report_paths = [Path(p) for p in sys.argv[7:]]

per_seed = [json.loads(p.read_text(encoding="utf-8")) for p in report_paths if p.exists()]
total_acked = sum(r["acked_count"] for r in per_seed)
total_lost = sum(r["lost_acks"] for r in per_seed)
passed = sum(1 for r in per_seed if r["status"] == "PASS")
rec_samples = [r["recovery_ms"] for r in per_seed if "recovery_ms" in r]
rec_p50 = round(float(statistics.median(rec_samples)), 2) if rec_samples else 0.0

summary = {
    "schema_version": 1,
    "mode": "live",
    "git_sha": git_sha,
    "timestamp_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    "lazyfs_repo": repo,
    "lazyfs_commit": commit,
    "seeds": seeds,
    "lost_acks": total_lost,
    "negative_control": negctl_status,
    "recovery_p50_ms": rec_p50,
    "seeds_requested": seeds,
    "seeds_passed": passed,
    "total_acked": total_acked,
    "total_lost_acks": total_lost,
    "negative_control_status": negctl_status,
    "per_seed": per_seed,
}
(out_dir / "summary.json").write_text(json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8")
print(
    f"[lazyfs_run] LIVE SUMMARY: {passed}/{seeds} seeds passed, "
    f"total_acked={total_acked}, total_lost_acks={total_lost}, "
    f"recovery_p50_ms={rec_p50}, negative_control={negctl_status}, "
    f"summary={out_dir / 'summary.json'}"
)
PY

exit "$OVERALL_RC"
