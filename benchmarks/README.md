# Vesta benchmarks

Every benchmark result on this page comes from the files in [`results/2026-12-21/`](results/2026-12-21/) (commit path, recovery) and [`results/2026-12-22/`](results/2026-12-22/) (cache grid, noisy-neighbour isolation). All runs are from one laptop under WSL2, so read them as indicative measurements, not as capacity figures.

| Benchmark | What it measures | Status |
|---|---|---|
| `bench_commit` | Durable commit throughput through the storage engine | 5 repetitions |
| `bench_latency latency` | Commit latency and throughput by batch cap and client count | All 12 cells, one run each |
| `bench_latency recovery` | `Engine::open` time against WAL size | 5 sizes, 3 runs each |
| `sim_runner` cache grid | Hit rate, simulated resume stall, throughput and RSS of 5 cache policies | Hit and stall phase complete (90 of 90 cells); serial throughput and RSS phase incomplete (54 of 90 cells, `lru`/`arc`/`gdsf` only — grid gate not met) |
| Noisy-neighbour cache scenario | Tenant isolation under load | 1 isolation run (`retention`, 25% budget, 50 ms cold, seed 1); 15-cell noisy scenario and other 14 isolation runs not run |

## Machine

From [`2026-12-21/machine.txt`](results/2026-12-21/machine.txt) and [`2026-12-22/machine.txt`](results/2026-12-22/machine.txt):

| | |
|---|---|
| CPU | Intel(R) Core(TM) i7-14700HX, 28 logical CPUs visible to WSL2 |
| RAM | 15 GiB visible to WSL2 |
| OS | Ubuntu 24.04.1 LTS (Linux 6.18.33.2-microsoft-standard-WSL2 x86_64 GNU/Linux) |
| Filesystem | ext4 |
| Compiler | g++-14 (Ubuntu 14.2.0-4ubuntu2~24.04.2) 14.2.0 |
| CMake, Python | 3.28.3, 3.12.3 |
| Build | `release` preset (CMake `RelWithDebInfo`) |

Provenance: `bench_commit` ran at commit `67541c2` on a dirty tree; the latency and recovery harness was committed afterwards and the commit those two CSV files were measured at was not recorded. The `2026-12-22` cache grid and noisy-neighbour isolation runs ran at commit `196c18e` on a dirty tree while other work was loading the machine ([`STATUS.md`](results/2026-12-22/STATUS.md), [`load.log`](results/2026-12-22/load.log)).

## Methodology

- **Commit throughput** ([`bench_commit.cpp`](bench_commit.cpp)): Google Benchmark drives the engine with a manual writer. Each iteration queues 1 or 64 records and steps the writer until all are acknowledged. Every commit after the initial create patches 1 KiB. Wall-clock time, 5 repetitions, median reported.
- **Commit latency** ([`bench_latency.cpp`](bench_latency.cpp)): closed loop, each client thread owns one session and submits its next 1 KiB patch after the previous one is acknowledged. 5 s per cell, one run per cell. `batch_max_us` is the default 1000.
- **Recovery** (same binary): fills 64 sessions, copies the live store after all acknowledgements (no snapshot), then times `Engine::open` on the copy. The harness does not drop the page cache, so these are not cold-disk times.
- **Cache** ([`sim_runner.cpp`](sim_runner.cpp)): seeded synthetic agent traces ([workload model](workloads/README.md)), policies `lru`, `arc`, `gdsf`, `retention`, `prefetch`, budgets of 10, 25 and 50% of the working set, 3 seeds. The slow cold tier is **simulated** (`DelayedFs`, 20 or 50 ms). Stall times are read from a simulated clock that advances by the modelled cold-tier delay, so they exclude real I/O and CPU time.

## Results

### Commit throughput

![Commit throughput by batch size: median of 5 repetitions with each repetition as a dot](../assets/readme/commit_throughput.png)

| Records queued per batch | Median records/s | Min | Max | cv | WAL data syncs per batch |
|---:|---:|---:|---:|---:|---:|
| 1 | 849 | 665 | 872 | 10% | 1 |
| 64 | 13,193 | 8,575 | 25,870 | 49% | 1 |

The spread at 64 records is large. Quote it as a range, not as the median alone. Source: [`bench_commit.json`](results/2026-12-21/bench_commit.json).

### Commit latency

![Commit p50 and p99 latency against concurrent clients for batch caps 1, 16 and 64](../assets/readme/commit_latency.png)

| `batch_max_records` | Clients | ops/s | p50 ms | p99 ms | p999 ms | fsyncs/op |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 708 | 1.34 | 3.04 | 6.56 | 1.0000 |
| 1 | 4 | 730 | 5.30 | 9.23 | 13.30 | 1.0000 |
| 1 | 16 | 699 | 22.48 | 29.73 | 31.80 | 1.0000 |
| 1 | 64 | 747 | 83.81 | 124.31 | 128.92 | 1.0000 |
| 16 | 1 | 378 | 2.53 | 4.58 | 9.30 | 1.0000 |
| 16 | 4 | 1,418 | 2.72 | 4.82 | 9.34 | 0.2500 |
| 16 | 16 | 4,700 | 3.28 | 7.65 | 9.28 | 0.0625 |
| 16 | 64 | 3,746 | 16.74 | 24.28 | 26.99 | 0.0625 |
| 64 | 1 | 192 | 5.16 | 8.48 | 10.93 | 1.0000 |
| 64 | 4 | 670 | 5.77 | 9.39 | 11.32 | 0.2500 |
| 64 | 16 | 2,663 | 5.79 | 9.39 | 13.37 | 0.0625 |
| 64 | 64 | 9,906 | 6.16 | 10.68 | 22.87 | 0.0120 |

The 0.0120 fsyncs per operation entry is the raw value from the CSV, and a known undercount: the reported syncs times the batch cap of 64 is smaller than the number of operations, which is impossible. The likely cause is that the harness stops counting after the WAL rotates to a new segment (64 MiB by default). Do not quote this value.

With one client, a higher batch cap is slower: the writer holds an unfilled batch for up to `batch_max_us` waiting for more records. That wait alone does not account for the whole gap at cap 64, whose cause has not been investigated. Source: [`commit_latency.csv`](results/2026-12-21/commit_latency.csv).

### Recovery time

![Engine open time against WAL size: three runs per size and the median](../assets/readme/recovery_time.png)

| Records | WAL MB | Median ms | Min ms | Max ms |
|---:|---:|---:|---:|---:|
| 1,000 | 1.7 | 25 | 25 | 27 |
| 10,000 | 17.6 | 264 | 252 | 269 |
| 50,000 | 88.6 | 1,038 | 1,011 | 1,079 |
| 200,000 | 355.2 | 4,164 | 4,134 | 4,208 |
| 500,000 | 888.6 | 10,308 | 9,752 | 10,782 |

Source: [`recovery_time.csv`](results/2026-12-21/recovery_time.csv).

### Cache policies (simulated cold tier)

Hit rate at a 25% budget and 50 ms cold tier, mean of 3 seeds:

```mermaid
xychart-beta
    title "Hit rate, 25% budget, 50 ms simulated cold tier"
    x-axis [lru, arc, gdsf, retention, prefetch]
    y-axis "Hit rate (%)" 0 --> 50
    bar [2.6, 1.9, 24.8, 29.0, 40.1]
```

All cells, mean of 3 seeds. Stall is the simulated time of the `get` that resumes a session after a tool call. For the percentiles, the table shows the mean across seeds. Wasted is prefetched data evicted before anything read it, in MiB.

| Budget | Cold ms | Policy | Hit rate | Byte hit rate | Sim. stall p50 ms | Sim. stall p95 ms | Sim. stall p99 ms | Wasted MiB |
|---:|---:|---|---:|---:|---:|---:|---:|---:|
| 10% | 20 | `lru` | 0.4% | 0.2% | 21.1 | 56.0 | 68.9 | 0.0 |
| 10% | 20 | `arc` | 0.3% | 0.2% | 21.1 | 56.0 | 68.9 | 0.0 |
| 10% | 20 | `gdsf` | 17.9% | 1.0% | 20.9 | 55.9 | 68.9 | 0.0 |
| 10% | 20 | `retention` | 21.7% | 2.0% | 0.0 | 55.8 | 68.9 | 0.0 |
| 10% | 20 | `prefetch` | 39.7% | 37.2% | 0.0 | 0.0 | 41.7 | 317.5 |
| 10% | 50 | `lru` | 0.4% | 0.2% | 51.1 | 86.0 | 98.9 | 0.0 |
| 10% | 50 | `arc` | 0.3% | 0.2% | 51.1 | 86.0 | 98.9 | 0.0 |
| 10% | 50 | `gdsf` | 18.9% | 1.2% | 50.8 | 85.9 | 98.9 | 0.0 |
| 10% | 50 | `retention` | 22.7% | 2.3% | 0.0 | 85.8 | 98.9 | 0.0 |
| 10% | 50 | `prefetch` | 38.5% | 31.2% | 0.0 | 0.0 | 95.2 | 1009.6 |
| 25% | 20 | `lru` | 2.6% | 2.5% | 20.9 | 55.0 | 68.7 | 0.0 |
| 25% | 20 | `arc` | 1.9% | 1.8% | 21.0 | 55.4 | 68.7 | 0.0 |
| 25% | 20 | `gdsf` | 24.0% | 3.2% | 0.0 | 55.7 | 68.8 | 0.0 |
| 25% | 20 | `retention` | 28.3% | 7.4% | 0.0 | 54.9 | 68.7 | 0.0 |
| 25% | 20 | `prefetch` | 40.2% | 39.8% | 0.0 | 0.0 | 0.0 | 1.8 |
| 25% | 50 | `lru` | 2.6% | 2.5% | 50.9 | 85.0 | 98.7 | 0.0 |
| 25% | 50 | `arc` | 1.9% | 1.8% | 51.0 | 85.3 | 98.7 | 0.0 |
| 25% | 50 | `gdsf` | 24.8% | 3.5% | 0.0 | 85.7 | 98.8 | 0.0 |
| 25% | 50 | `retention` | 29.0% | 7.4% | 0.0 | 85.2 | 98.7 | 0.0 |
| 25% | 50 | `prefetch` | 40.1% | 39.5% | 0.0 | 0.0 | 0.0 | 24.7 |
| 50% | 20 | `lru` | 11.0% | 10.4% | 20.3 | 50.8 | 67.5 | 0.0 |
| 50% | 20 | `arc` | 11.5% | 11.2% | 20.3 | 50.1 | 67.4 | 0.0 |
| 50% | 20 | `gdsf` | 29.0% | 8.1% | 0.0 | 54.7 | 68.6 | 0.0 |
| 50% | 20 | `retention` | 34.0% | 18.3% | 0.0 | 49.9 | 67.4 | 0.0 |
| 50% | 20 | `prefetch` | 40.2% | 39.8% | 0.0 | 0.0 | 0.0 | 0.0 |
| 50% | 50 | `lru` | 11.0% | 10.4% | 50.3 | 80.8 | 97.5 | 0.0 |
| 50% | 50 | `arc` | 11.5% | 11.2% | 50.3 | 80.1 | 97.4 | 0.0 |
| 50% | 50 | `gdsf` | 29.6% | 8.1% | 0.0 | 84.9 | 98.6 | 0.0 |
| 50% | 50 | `retention` | 34.2% | 17.4% | 0.0 | 81.3 | 97.9 | 0.0 |
| 50% | 50 | `prefetch` | 40.1% | 39.6% | 0.0 | 0.0 | 0.0 | 0.0 |

Sources: [`hit_cells.csv`](results/2026-12-22/cache-grid/hit_cells.csv) (90 of 90 cells, `toolwait` scenario; throughput and RSS columns in this file come from the parallel phase and must not be quoted).

#### Throughput and RSS (grid gate: not met)

The full 90-cell serial throughput and RSS grid has **not completed**: 54 of 90 cells ran, covering `lru`, `arc` and `gdsf` only, so `raw.csv` and `summary.md` were not produced and there is no serial throughput or RSS result for `retention` or `prefetch`. The run was stopped twice from outside the benchmark (low host memory, then a time limit). Means of 6 cells (3 seeds x 2 cold latencies), noisy because of other host load; source: [`perf_cells.csv`](results/2026-12-22/cache-grid/perf_cells.csv).

| Policy | 10% budget | 25% budget | 50% budget |
|---|---:|---:|---:|
| `lru` | 712 ops/s, 302 MB | 747 ops/s, 542 MB | 657 ops/s, 889 MB |
| `arc` | 712 ops/s, 267 MB | 813 ops/s, 536 MB | 869 ops/s, 886 MB |
| `gdsf` | 583 ops/s, 269 MB | 480 ops/s, 528 MB | 618 ops/s, 927 MB |

#### Noisy-neighbour isolation (one run)

With `tenant-b` marking every session `WAITING_TOOL`, `tenant-a`'s hit rate (`28.7%`), byte hit rate (`7.0%`) and simulated resume stall p50/p95/p99 (`0.0 / 86.5 / 98.8 ms`) were identical to the baseline run without it (1,000 sessions, 60 s, 25% budget, 50 ms cold). Source: [`retention_1.csv`](results/2026-12-22/noisy-isolation/retention_1.csv). This covers the `retention` policy with one seed only; the 15-cell noisy scenario and the other 14 isolation runs were not run.

## Reproduce

Run from the repository root. Write to a new directory so the committed results stay untouched.

```bash
cmake --preset release
cmake --build --preset release --target bench_commit bench_latency sim_runner
OUT=build/bench-results
mkdir -p "$OUT" build/bench-work
bash scripts/bench/machine.sh --out "$OUT/machine.txt"

TMPDIR="$PWD/build/bench-work" ./build/release/bench_commit \
  --benchmark_repetitions=5 \
  --benchmark_out="$OUT/bench_commit.json" --benchmark_out_format=json

bash scripts/bench/run_latency_recovery.sh ./build/release/bench_latency "$OUT" build/bench-work

VESTA_BENCH_JOBS=1 bash scripts/bench/run.sh --grid --out "$OUT/cache-grid"

bash scripts/demo/noisy.sh --policy retention --sessions 1000 --duration 60 --budget 25 --cold 50 --seed 1
```

- Keep the work directory on the disk you want to measure, not on `tmpfs` or a Windows mount.
- The recovery sweep goes up to 500,000 records, which is about 0.9 GB of WAL plus a copy of it.
- The cache grid is resumable (reusing `--out` skips finished cells) and writes `raw.csv` and `summary.md` only when both phases finish all 90 cells.

## Related

- Crash testing is a correctness check, not a benchmark. The LazyFS run at commit `b464192` (20 seeds, 0 lost acknowledged writes, negative control caught) is recorded in [`summary.json`](results/b464192/lazyfs/summary.json); its harness is [`lazyfs_run.sh`](../scripts/crash/lazyfs_run.sh).
- CPU profile of the commit path and a latency CCDF, from a separate run: [`perf-commit-profile.md`](../docs/operations/perf-commit-profile.md).
