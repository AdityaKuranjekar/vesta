# ITEM-7A benchmark results (2026-12-21), PARTIAL

Commit measured: 67541c2, Release preset, host in machine.txt (WSL2, ext4).

## Done
- machine.txt: host and toolchain info.
- bench_commit.json: BM_Commit, 5 repetitions, queued_records 1 and 64. Median records/s: 849 (1 record/batch), 13.2k (64 records/batch). syncs/batch = 1 in both. Results on WSL2 are noisy: the cv is 12% for batch 1 and 42% for batch 64, so treat the batch-64 figure as a range (8.6k to 25.9k records/s), not a point value.
- cache-grid/tmp/hit: all 90 hit-rate cells (5 policies x 3 budgets x 2 cold latencies x 3 seeds), written by scripts/bench/run.sh --grid.

## Failed or not done
- cache-grid throughput/RSS phase: only 44 of 90 cells in tmp/perf. Two runs ended early with no error output (the first was stopped for low memory; the second left no process or log). So raw.csv and summary.md were not produced. Re-run: bash scripts/bench/run.sh --grid --out <dir>.
- Throughput numbers in tmp/perf are partial and must not be quoted as a full grid.
- p50/p99/p999 commit latency vs batch size/concurrency: bench_commit does not measure latency; no harness exists. Not measured.
- Recovery time vs WAL size: no harness exists. Not measured.
- Group-commit fsyncs per op: syncs/batch = 1 (from bench_commit); per-op figure is 1/batch size.
- Crash-sweep results (seeds, lost acks, negative control): not re-run in this item. An earlier LazyFS run exists in benchmarks/results/c50b6a3/lazyfs (summary.json) from another commit.
- Cache hit rate on S3/S4 (toolwait / noisy) scenarios: only the default toolwait grid was started; the noisy scenario was not run.
- v1.0.0 is not tagged on origin (git tag is empty).
