#!/usr/bin/env bash
set -euo pipefail
bin="${1:?bench_latency binary}"
out="${2:?output dir}"
work="${3:-$HOME/benchtmp}"
mkdir -p "$out" "$work"
echo "batch_max_records,threads,ops,seconds,ops_per_s,p50_us,p99_us,p999_us,wal_fsyncs,fsyncs_per_op,failures" > "$out/commit_latency.csv"
for batch in 1 16 64; do
  for threads in 1 4 16 64; do
    "$bin" latency "$work" "$batch" "$threads" 5 >> "$out/commit_latency.csv"
  done
done
echo "records,wal_bytes,recovery_ms,sessions_recovered,commits_counter" > "$out/recovery_time.csv"
for records in 1000 10000 50000 200000 500000; do
  for rep in 1 2 3; do
    "$bin" recovery "$work" "$records" >> "$out/recovery_time.csv"
  done
done
