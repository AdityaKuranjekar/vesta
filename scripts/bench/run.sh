#!/usr/bin/env bash
# bench/run: execute cache benchmark grid (parallel hit/stall + serial throughput/RSS) and validate CSV
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

readonly CSV_HEADER="policy,budget_pct,cold_ms,seed,hit_rate,byte_hit_rate,stall_p50_ms,stall_p95_ms,stall_p99_ms,wasted_prefetch_bytes,throughput_ops,rss_mb"
readonly POLICIES=(lru gdsf arc retention prefetch)
readonly BUDGETS=(10 25 50)
readonly COLD_MS=(20 50)
readonly SEEDS=(1 2 3)
readonly EXPECTED_GRID_ROWS=90

usage() {
  cat >&2 <<'EOF'
Usage:
  run.sh --grid [--quick] [--out DIR] [--sim BIN]
  run.sh --scenario toolwait|noisy [--quick] [--out DIR] [--sim BIN]
  run.sh --check [RAW_CSV]
EOF
}

calc_parallelism() {
  local free_gb jobs
  if [[ -n "${VESTA_BENCH_JOBS:-}" ]]; then
    echo "$VESTA_BENCH_JOBS"
    return 0
  fi
  free_gb="$(free -g 2>/dev/null | awk '/^Mem:/{print $7}')"
  free_gb="${free_gb:-3}"
  jobs=$(( free_gb / 3 ))
  if (( jobs < 1 )); then
    jobs=1
  elif (( jobs > 6 )); then
    jobs=6
  fi
  echo "$jobs"
}

run_pinned() {
  local cores
  cores="$(nproc 2>/dev/null || echo 1)"
  if command -v taskset >/dev/null 2>&1 && (( cores >= 6 )); then
    taskset -c 2-5 "$@"
  else
    "$@"
  fi
}

find_sim_runner() {
  local explicit="$1"
  if [[ -n "$explicit" ]]; then
    echo "$explicit"
    return 0
  fi
  local candidate
  for candidate in \
    "$REPO_ROOT/build/release/sim_runner" \
    "$REPO_ROOT/build/release/benchmarks/sim_runner" \
    "$REPO_ROOT/build/debug/sim_runner" \
    "$REPO_ROOT/build/debug/benchmarks/sim_runner"; do
    if [[ -x "$candidate" ]]; then
      echo "$candidate"
      return 0
    fi
  done
  return 1
}

cell_done() {
  [[ -f "$1" ]] && awk -F, 'END { exit !(NR == 1 && NF == 12) }' "$1"
}

run_cell() {
  local sim="$1" tprefix="$2" dir="$3" pol="$4" bud="$5" cold="$6" seed="$7"
  local out="$dir/${pol}_${bud}_${cold}_${seed}.csv" rc=0
  if cell_done "$out"; then
    return 0
  fi
  "$sim" --trace "${tprefix}_s${seed}.jsonl" --policy "$pol" --budget "$bud" --cold "$cold" --seed "$seed" \
    >"$out.part" || rc=$?
  if (( rc != 0 )); then
    echo "run.sh: FAIL cell ${pol}_${bud}_${cold}_${seed} in ${dir##*/} phase (exit $rc)" >&2
    return "$rc"
  fi
  mv "$out.part" "$out"
}

emit_grid_cells() {
  local policy budget cold seed
  for policy in "${POLICIES[@]}"; do
    for budget in "${BUDGETS[@]}"; do
      for cold in "${COLD_MS[@]}"; do
        for seed in "${SEEDS[@]}"; do
          printf '%s %s %s %s\n' "$policy" "$budget" "$cold" "$seed"
        done
      done
    done
  done
}

emit_scenario_cells() {
  local scenario="$1"
  local quick="$2"
  local policy seed
  local seeds=("${SEEDS[@]}")
  if (( quick == 1 )); then
    seeds=(1)
  fi
  for policy in "${POLICIES[@]}"; do
    for seed in "${seeds[@]}"; do
      printf '%s 25 50 %s\n' "$policy" "$seed"
    done
  done
}

validate_csv() {
  local csv_path="$1"
  local expected_rows="${2:-$EXPECTED_GRID_ROWS}"
  python3 - "$csv_path" "$CSV_HEADER" "$expected_rows" <<'PY'
import csv
import sys

path, expected_header, expected_rows_s = sys.argv[1], sys.argv[2], sys.argv[3]
expected_rows = int(expected_rows_s)
expected_cols = expected_header.split(",")
policies = {"lru", "gdsf", "arc", "retention", "prefetch"}
budgets = {"10", "25", "50"}
colds = {"20", "50"}
seeds = {"1", "2", "3"}

with open(path, "r", encoding="utf-8", newline="") as f:
    reader = csv.reader(f)
    try:
        header = next(reader)
    except StopIteration:
        sys.exit(f"run.sh: FAIL empty CSV: {path}")
    if header != expected_cols:
        sys.exit(f"run.sh: FAIL header mismatch: got {header}, expected {expected_cols}")

    seen = set()
    rows = 0
    for idx, row in enumerate(reader, start=2):
        if len(row) != 12:
            sys.exit(f"run.sh: FAIL line {idx}: expected 12 columns, got {len(row)}")
        pol, bud, cold, seed = row[0], row[1], row[2], row[3]
        if pol not in policies:
            sys.exit(f"run.sh: FAIL line {idx}: unknown policy '{pol}'")
        if expected_rows == 90:
            if bud not in budgets or cold not in colds or seed not in seeds:
                sys.exit(f"run.sh: FAIL line {idx}: out-of-grid key {(pol, bud, cold, seed)}")
        key = (pol, bud, cold, seed)
        if key in seen:
            sys.exit(f"run.sh: FAIL line {idx}: duplicate cell {key}")
        seen.add(key)

        try:
            hit = float(row[4])
            bhit = float(row[5])
            p50 = float(row[6])
            p95 = float(row[7])
            p99 = float(row[8])
            wasted = float(row[9])
            tput = float(row[10])
            rss = float(row[11])
        except ValueError as exc:
            sys.exit(f"run.sh: FAIL line {idx}: non-numeric metric: {exc}")

        if not (0.0 <= hit <= 1.0 and 0.0 <= bhit <= 1.0):
            sys.exit(f"run.sh: FAIL line {idx}: hit rates out of [0,1]")
        if not (0.0 <= p50 <= p95 <= p99):
            sys.exit(f"run.sh: FAIL line {idx}: stall percentiles out of order")
        if wasted < 0.0 or tput < 0.0 or rss < 0.0:
            sys.exit(f"run.sh: FAIL line {idx}: negative metric value")
        rows += 1

    if rows != expected_rows:
        sys.exit(f"run.sh: FAIL expected {expected_rows} data rows, got {rows}")

print(f"run.sh: OK ({path}: {rows} rows, 12 cols)")
PY
}

merge_phase_outputs() {
  local hit_dir="$1"
  local perf_dir="$2"
  local cells_file="$3"
  local out_csv="$4"
  python3 - "$hit_dir" "$perf_dir" "$cells_file" "$out_csv" "$CSV_HEADER" <<'PY'
import os
import sys

hit_dir, perf_dir, cells_file, out_csv, header = sys.argv[1:6]

def read_row(path):
    with open(path, "r", encoding="utf-8") as f:
        lines = [ln.strip() for ln in f if ln.strip()]
    if not lines:
        raise RuntimeError(f"empty cell output: {path}")
    row = lines[-1].split(",")
    if len(row) != 12:
        raise RuntimeError(f"expected 12 cols in {path}, got {len(row)}")
    return row

with open(out_csv, "w", encoding="utf-8", newline="\n") as out:
    out.write(header + "\n")
    with open(cells_file, "r", encoding="utf-8") as cf:
        for line in cf:
            parts = line.split()
            if not parts:
                continue
            pol, bud, cold, seed = parts
            tag = f"{pol}_{bud}_{cold}_{seed}.csv"
            hit_row = read_row(os.path.join(hit_dir, tag))
            perf_row = read_row(os.path.join(perf_dir, tag))
            merged = hit_row[:10] + perf_row[10:12]
            out.write(",".join(merged) + "\n")
PY
}

write_summary() {
  local raw_csv="$1"
  local summary_md="$2"
  local scenario_label="$3"
  local git_sha
  git_sha="$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
  python3 - "$raw_csv" "$summary_md" "$scenario_label" "$git_sha" <<'PY'
import csv
import statistics
import sys
from collections import defaultdict

raw_csv, summary_md, scenario_label, git_sha = sys.argv[1:5]

groups = defaultdict(list)
with open(raw_csv, "r", encoding="utf-8", newline="") as f:
    for row in csv.DictReader(f):
        key = (row["policy"], int(row["budget_pct"]), int(row["cold_ms"]))
        groups[key].append(row)

lines = [
    f"# Vesta Benchmark Summary ({scenario_label})",
    "",
    f"- Commit SHA: `{git_sha}`",
    "- Cold tier: **simulated** (`DelayedFs`)",
    "- Hardware details: see `machine.txt`",
    "- Throughput and RSS measured serially under `taskset -c 2-5` (R41).",
    "",
    "| Policy | Budget % | Cold ms | Hit Rate | Byte Hit | Stall p50 ms | Stall p95 ms | Stall p99 ms | Wasted Prefetch B | Throughput ops/s | RSS MiB |",
    "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
]

for (pol, bud, cold) in sorted(groups.keys(), key=lambda x: (x[1], x[2], x[0])):
    rows = groups[(pol, bud, cold)]
    mean = lambda col: statistics.mean(float(r[col]) for r in rows)
    lines.append(
        f"| {pol} | {bud} | {cold} | {mean('hit_rate'):.4f} | {mean('byte_hit_rate'):.4f} "
        f"| {mean('stall_p50_ms'):.2f} | {mean('stall_p95_ms'):.2f} | {mean('stall_p99_ms'):.2f} "
        f"| {mean('wasted_prefetch_bytes'):.0f} | {mean('throughput_ops'):.1f} | {mean('rss_mb'):.1f} |"
    )

with open(summary_md, "w", encoding="utf-8", newline="\n") as f:
    f.write("\n".join(lines) + "\n")
PY
}

run_self_test() {
  CLEANUP_DIR="$(mktemp -d)"
  trap 'rm -rf -- "${CLEANUP_DIR:-}"' EXIT
  local tmp_dir="$CLEANUP_DIR"

  local jobs
  jobs="$(calc_parallelism)"
  if (( jobs < 1 || jobs > 6 )); then
    echo "run.sh: FAIL invalid parallelism cap: $jobs" >&2
    return 1
  fi

  local cells_file="$tmp_dir/cells.txt"
  local hit_dir="$tmp_dir/hit"
  local perf_dir="$tmp_dir/perf"
  mkdir -p "$hit_dir" "$perf_dir"
  emit_grid_cells >"$cells_file"

  local mock_sim="$tmp_dir/mock_sim.sh"
  cat >"$mock_sim" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
pol="$1"; bud="$2"; cold="$3"; seed="$4"; out="$5"
case "$pol" in
  lru)       base=45; waste=0 ;;
  gdsf)      base=55; waste=0 ;;
  arc)       base=52; waste=0 ;;
  retention) base=68; waste=0 ;;
  prefetch)  base=74; waste=16384 ;;
  *)         base=50; waste=0 ;;
esac
hit_num=$(( base + bud / 3 + seed ))
if (( hit_num > 98 )); then hit_num=98; fi
hit="$(printf '0.%02d' "$hit_num")"
bhit="$(printf '0.%02d' $(( hit_num - 3 )))"
p50="$(awk -v c="$cold" -v h="$hit_num" 'BEGIN{printf "%.2f", c * (100 - h) / 250.0}')"
p95="$(awk -v c="$cold" -v h="$hit_num" 'BEGIN{printf "%.2f", c * (100 - h) / 100.0}')"
p99="$(awk -v c="$cold" -v h="$hit_num" 'BEGIN{printf "%.2f", c * (100 - h) / 70.0}')"
tput=$(( 12000 + bud * 40 + seed * 10 ))
rss=$(( 128 + bud * 8 ))
printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' \
  "$pol" "$bud" "$cold" "$seed" "$hit" "$bhit" "$p50" "$p95" "$p99" "$waste" "$tput" "$rss" >"$out"
EOF
  chmod +x "$mock_sim"

  xargs -P "$jobs" -n 4 bash -c '"$1" "$3" "$4" "$5" "$6" "$2/${3}_${4}_${5}_${6}.csv"' _ "$mock_sim" "$hit_dir" <"$cells_file"

  while read -r pol bud cold seed; do
    run_pinned "$mock_sim" "$pol" "$bud" "$cold" "$seed" "$perf_dir/${pol}_${bud}_${cold}_${seed}.csv"
  done <"$cells_file"

  merge_phase_outputs "$hit_dir" "$perf_dir" "$cells_file" "$tmp_dir/raw.csv"
  validate_csv "$tmp_dir/raw.csv" "$EXPECTED_GRID_ROWS"

  head -n 10 "$tmp_dir/raw.csv" >"$tmp_dir/short.csv"
  if validate_csv "$tmp_dir/short.csv" "$EXPECTED_GRID_ROWS" >/dev/null 2>&1; then
    echo "run.sh: FAIL negative check accepted truncated CSV" >&2
    return 1
  fi
  echo "run.sh: self-test OK (parallelism=$jobs, 90-cell pipeline verified)"
}

generate_traces() {
  local trace_dir="$1"
  local scenario="$2"
  local quick="$3"
  local tracegen="$SCRIPT_DIR/tracegen.py"
  if [[ ! -f "$tracegen" ]]; then
    echo "run.sh: FAIL missing trace generator: $tracegen" >&2
    return 1
  fi
  mkdir -p "$trace_dir"
  local seed extra_args=()
  if [[ "$scenario" == "noisy" ]]; then
    extra_args+=(--noisy)
  fi
  if (( quick == 1 )); then
    extra_args+=(--quick)
  fi
  for seed in "${SEEDS[@]}"; do
    local tfile="$trace_dir/trace_${scenario}_s${seed}.jsonl"
    if [[ ! -f "$tfile" ]]; then
      python3 "$tracegen" --seed "$seed" "${extra_args[@]}" --out "$tfile" >/dev/null
    fi
  done
}

run_benchmark() {
  local mode="$1"
  local scenario="$2"
  local quick="$3"
  local out_dir="$4"
  local sim_explicit="$5"

  local sim_bin
  if ! sim_bin="$(find_sim_runner "$sim_explicit")"; then
    echo "run.sh: FAIL sim_runner binary not found (build release/debug preset or pass --sim)" >&2
    return 1
  fi

  local git_short
  git_short="$(git -C "$REPO_ROOT" rev-parse --short HEAD 2>/dev/null || echo unknown)"
  if [[ -z "$out_dir" ]]; then
    out_dir="$REPO_ROOT/benchmarks/results/$git_short"
  fi
  mkdir -p "$out_dir"

  local work_dir="$out_dir/tmp"
  local hit_dir="$work_dir/hit"
  local perf_dir="$work_dir/perf"
  local trace_dir="$work_dir/traces"
  mkdir -p "$hit_dir" "$perf_dir" "$trace_dir"

  local cells_file="$work_dir/cells.txt"
  local scenario_label="$mode"
  local expected_rows="$EXPECTED_GRID_ROWS"

  if [[ "$mode" == "grid" ]]; then
    emit_grid_cells >"$cells_file"
    generate_traces "$trace_dir" "toolwait" "$quick"
  else
    scenario_label="scenario:${scenario}"
    emit_scenario_cells "$scenario" "$quick" >"$cells_file"
    expected_rows="$(wc -l <"$cells_file" | tr -d ' ')"
    generate_traces "$trace_dir" "$scenario" "$quick"
  fi

  local trace_prefix="$trace_dir/trace_$( [[ "$mode" == "grid" ]] && echo toolwait || echo "$scenario" )"
  local jobs
  jobs="$(calc_parallelism)"

  export -f cell_done run_cell
  xargs -P "$jobs" -n 4 bash -c 'run_cell "$@"' _ "$sim_bin" "$trace_prefix" "$hit_dir" <"$cells_file"

  while read -r pol bud cold seed; do
    run_pinned bash -c 'run_cell "$@"' _ \
      "$sim_bin" "$trace_prefix" "$perf_dir" "$pol" "$bud" "$cold" "$seed"
  done <"$cells_file"

  merge_phase_outputs "$hit_dir" "$perf_dir" "$cells_file" "$out_dir/raw.csv"
  bash "$SCRIPT_DIR/machine.sh" --out "$out_dir/machine.txt"
  write_summary "$out_dir/raw.csv" "$out_dir/summary.md" "$scenario_label"
  validate_csv "$out_dir/raw.csv" "$expected_rows"
}

main() {
  local mode="grid"
  local scenario="toolwait"
  local quick=0
  local out_dir=""
  local sim_bin=""
  local check_file=""

  while [[ $# -gt 0 ]]; do
    case "$1" in
      --grid)
        mode="grid"
        shift
        ;;
      --scenario)
        [[ $# -ge 2 ]] || { usage; exit 2; }
        mode="scenario"
        scenario="$2"
        if [[ "$scenario" != "toolwait" && "$scenario" != "noisy" ]]; then
          echo "run.sh: FAIL unknown scenario '$scenario' (expected toolwait|noisy)" >&2
          exit 2
        fi
        shift 2
        ;;
      --quick)
        quick=1
        shift
        ;;
      --out)
        [[ $# -ge 2 ]] || { usage; exit 2; }
        out_dir="$2"
        shift 2
        ;;
      --sim)
        [[ $# -ge 2 ]] || { usage; exit 2; }
        sim_bin="$2"
        shift 2
        ;;
      --check)
        mode="check"
        shift
        if [[ $# -gt 0 && "$1" != --* ]]; then
          check_file="$1"
          shift
        fi
        ;;
      -h|--help)
        usage
        exit 0
        ;;
      *)
        echo "run.sh: unknown argument '$1'" >&2
        usage
        exit 2
        ;;
    esac
  done

  if [[ "$mode" == "check" ]]; then
    if [[ -n "$check_file" ]]; then
      validate_csv "$check_file" "$EXPECTED_GRID_ROWS"
    else
      run_self_test
    fi
  else
    run_benchmark "$mode" "$scenario" "$quick" "$out_dir" "$sim_bin"
  fi
}

main "$@"
