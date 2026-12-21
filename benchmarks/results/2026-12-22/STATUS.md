# Cache and noisy-tenant benchmarks (2026-12-22), PARTIAL

WSL2, simulated cold tier (DelayedFs), build preset release (RelWithDebInfo). See machine.txt and load.log.

## Done
- cache-grid/hit_cells.csv: 90 of 90 hit-rate and stall cells (toolwait). Throughput and RSS columns in this file come from the parallel phase and must not be quoted.
- cache-grid/perf_cells.csv: 54 of 90 serial throughput and RSS cells.
- noisy-isolation/retention_1.csv: 1000 sessions, 60 s, budget 25%, cold 50 ms. Tenant-a hit rate (28.7%), byte hit rate and resume stall p50/p95/p99 (0 / 86.5 / 98.8 ms) are identical with and without tenant-b marked WAITING_TOOL. One policy and one seed only.

## Not done
- 36 throughput/RSS cells, raw.csv and summary.md.
- The 15-cell noisy scenario and the other 14 isolation runs.

## Why the grid stopped
The run was stopped twice from outside the benchmark: first when the session ran low on host memory (about 1.7 GB free of 31.7 GB, WSL holding 13.6 GB), then at a time limit. No simulator cell reported an error. Other work was loading the machine, so throughput is noisy.

## Resume
    VESTA_BENCH_JOBS=1 bash scripts/bench/run.sh --grid --out <dir>
Finished cells are skipped when the same --out directory is reused.
