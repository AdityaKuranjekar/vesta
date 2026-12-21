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

## ITEM-7A2 update (Release preset, same WSL2 host, closed-loop, 5 s per cell, 1 KiB patch per commit)
- commit_latency.csv: batch_max_records {1,16,64} x concurrent clients {1,4,16,64}; ops/s, p50/p99/p999 (us), WAL fdatasyncs and fsyncs/op. Harness: benchmarks/bench_latency.cpp, driver scripts/bench/run_latency_recovery.sh. One run per cell, no repetitions, so treat as indicative (WSL2 noise was 12-42% cv in bench_commit).
  - Peak: 9.9k ops/s at batch 64 / 64 clients (0.012 fsyncs/op). 1 client: 708 ops/s at batch 1 (1 fsync/op); batch 16/64 with a single client is slower (378 / 192 ops/s) because the writer waits up to batch_max_us (1000 us) for more records that never arrive.
  - Latency at batch 1 grows with clients (p50 1.3 ms to 83.8 ms) as fsyncs serialize; at batch 64 it stays 5.2-6.2 ms p50 for 1-64 clients.
- recovery_time.csv: WAL size vs Engine::open time, 3 runs per size, on a copy of a live store taken after all acks (no snapshot). 1.7 MB: ~25 ms; 17.6 MB: ~262 ms; 88.6 MB: ~1.04 s; 355 MB: ~4.17 s; 889 MB: 9.8-10.8 s. Roughly linear, about 85 MB/s replay.
- cache-grid/cache_hit.csv: summary of all 90 hit-rate cells (toolwait scenario); perf_done marks the 44/90 cells with a perf result.

## Not run in ITEM-7A2
- Cache perf phase (throughput/RSS): 46 of 90 cells still missing.
- Noisy scenario.
- Crash-sweep re-run.
