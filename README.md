<p align="center"><img src="assets/readme/hero.png" alt="Vesta: crash-safe versioned state for AI agents" width="100%"></p>

# Vesta

**Vesta is a state store for AI agents that keeps its promise when the power goes out.** If Vesta tells an agent "saved", the change is on disk and survives any crash. If it never said "saved", a retry won't apply the change twice. Agents record what they're about to do before they call a tool, so after a crash the next worker knows exactly where things stood.

Under the hood it's three parts: one writer thread that owns every change, a log that is synced to disk before anyone hears yes, and tests that cut the power at every step that touches the disk and check that nothing confirmed went missing.

Written in C++23, from the storage layer up. Apache 2.0.

[![CI](https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml/badge.svg)](https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml)
[![Nightly](https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml/badge.svg)](https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](CMakeLists.txt)

| | |
|---|---|
| **Try it** | `docker compose --profile monitoring up -d`, then run the [Python quickstart](sdk/python/examples/quickstart.py). Steps in [Run It in 2 Commands](#run-it-in-2-commands). |
| **An agent that survives a crash** | [`examples/python/crash_resume_agent.py`](examples/python/crash_resume_agent.py) |
| **Vesta inside your own C++ program** | [`examples/cpp/embedded_engine.cpp`](examples/cpp/embedded_engine.cpp) |
| **Read the code with a guide** | Walkthroughs of the [filesystem layer](docs/architecture/walkthrough-fs.md), the [WAL](docs/architecture/walkthrough-wal.md) and [storage](docs/architecture/walkthrough-storage.md) |
| **The whole story** | [`docs/STORY.md`](docs/STORY.md), and the docs handbook in [`docs/`](docs/README.md) |

## The Problem

An agent charges a customer's card through a payment tool. The charge goes through. Then the agent's machine crashes before it writes down that the charge happened.

The next worker picks up the job with no record of the charge. It can skip the step and lose track of the money, or call the tool again and charge the customer twice. Neither is acceptable, and most agent frameworks keep this state in memory or in a store whose "saved" means "handed to the operating system", which isn't the same as on disk.

There's a second problem. Hundreds of agents can pause at once, each waiting on a slow tool. Keep all their data in memory and the agents that are working run out of room. Throw it away and every agent stalls when its tool returns. [NVIDIA Dynamo's write-up on agentic inference](https://developer.nvidia.com/blog/full-stack-optimizations-for-agentic-inference-with-nvidia-dynamo/) asks the same question one layer down, and inspired this part of Vesta. Vesta works on it independently; no NVIDIA product, adoption or affiliation is claimed.

**Who it's for.** Teams running agents that call tools with side effects (payments, emails, tickets, deploys) and need to know, after a crash, what actually happened.

## The Promise

**A confirmed write is never lost, and an unconfirmed write is never silently doubled.**

| Vesta promises | Vesta doesn't promise |
|---|---|
| Every confirmed change survives a process or OS crash, as long as the disk honours `fdatasync` (`INV-1`, `INV-3`). | Durability on filesystems that lie about syncing, such as `/mnt/c` on WSL. |
| No reader ever sees a change that isn't on disk yet. Each session moves by compare-and-swap on its version (`INV-2`). | Transactions across several sessions. |
| A retry with the same operation ID gets the same answer and is never applied twice, even across crashes and snapshots (`INV-5`). | Exactly-once calls to outside tools. Vesta records intent and result; your code checks the outside system after a crash (`INV-16`). |
| If the disk fails a write or a sync, Vesta stops taking writes for good instead of guessing (`INV-4`). | Retrying a failed `fdatasync`, which can silently lose data. |
| Each tenant gets its own login, blobs, retry keys and a hard memory budget (`INV-12`). | Sharing data across tenants, vector search or running models. |

## Architecture

<p><img src="assets/readme/system.png" width="49%" alt="Which thread owns what, and the path a write takes to disk"> <img src="assets/readme/group-commit.png" width="49%" alt="Group commit: many writes, one fdatasync, then publish"></p>

### One write, start to finish

```mermaid
flowchart LR
  A(["An agent sends a change"]) --> B["Vesta checks it<br/>and puts it in line"]
  B --> C["The writer groups<br/>waiting changes<br/>into one batch"]
  C --> D["The batch goes into<br/>the log on disk"]
  D --> E{"Did the disk<br/>confirm it?"}
  E -- yes --> F["The new version<br/>becomes visible"]
  F --> G(["The agent hears: saved"])
  E -- no --> X(["Vesta stops taking writes<br/>and says: outcome unknown"])
  classDef hot fill:#FF6A2B,stroke:#E8490F,color:#fff
  classDef dark fill:#15130F,stroke:#15130F,color:#F5F0E6
  class E hot
  class A,G dark
```

1. **Check at the door.** Network threads read each request, check it against a strict schema and the tenant's login, and put it in one bounded queue. When the queue is full the caller hears `BUSY` right away instead of waiting.
2. **One writer.** A single thread takes changes off the queue in batches. It checks the retry table first, then the session's version, against a private copy so nobody sees a half-done batch.
3. **Big payloads first.** Anything large is stored as its own file, named by its SHA-256 hash, and synced before the log mentions it.
4. **One sync for the whole batch.** The writer appends the batch to the log with a checksum on every record and calls `fdatasync` once. Sixty-four writers waiting means one sync, not sixty-four.
5. **Then, and only then, publish.** Once the disk confirms, the writer swaps in the new version and replies. If the disk says no, the write path closes for good and everyone waiting hears "outcome unknown".
6. **Snapshots keep restarts short.** A background worker saves a snapshot at a log boundary, and old log files covered by it are deleted.

### The hard parts

| The hard part | What Vesta does | Where | Proven by |
|---|---|---|---|
| "Saved" that isn't on disk | Nothing is visible and no reply goes out until `fdatasync` returns. | [`commit_pipeline.cpp`](src/storage/commit_pipeline.cpp), [`index.cpp`](src/storage/index.cpp) | [`inv1_test.cpp`](tests/crash/inv1_test.cpp), [`inv2_test.cpp`](tests/crash/inv2_test.cpp) |
| One sync per write is slow | Group commit: one `fdatasync` covers the whole batch. | [`commit_pipeline.cpp`](src/storage/commit_pipeline.cpp) | [`bench_commit.cpp`](benchmarks/bench_commit.cpp) |
| A retry that applies twice | A retry table keyed by tenant and operation ID, kept through crashes and snapshots. | [`retry_table.cpp`](src/storage/retry_table.cpp) | [`retry_table_test.cpp`](tests/unit/storage/retry_table_test.cpp), [`inv5_snapshot_test.cpp`](tests/crash/inv5_snapshot_test.cpp) |
| A disk that fails a sync | Fail closed: the write path shuts and stays shut. | [`commit_pipeline.cpp`](src/storage/commit_pipeline.cpp) | [`inv4_test.cpp`](tests/crash/inv4_test.cpp) |
| A torn last record or a damaged old one | A torn tail is dropped, since it was never confirmed. Damage anywhere else stops startup and says where. | [`recovery.cpp`](src/storage/recovery.cpp) | [`inv9_test.cpp`](tests/crash/inv9_test.cpp) |
| A log that points to a missing file | Blobs and new log files are synced, with their folder, before the log refers to them. | [`blob_store.cpp`](src/storage/blob_store.cpp), [`segment_writer.cpp`](src/wal/segment_writer.cpp) | [`inv3_blob_test.cpp`](tests/crash/inv3_blob_test.cpp) |
| A raw `fsync` sneaking into the code | Every disk call goes through one interface. A build check fails if a raw call appears anywhere else. | [`posix_fs.cpp`](src/fs/posix_fs.cpp) | [`syscall_guard.sh`](scripts/verify/syscall_guard.sh) |
| One tenant crowding out another | Constant-time login, per-tenant blobs and retry keys, and cache budgets that count every byte. | [`auth.cpp`](src/net/auth.cpp), [`arena.cpp`](src/cache/arena.cpp) | [`limits_test.cpp`](tests/integration/limits_test.cpp) |
| Paused agents hogging memory | Cache policies that know whether an agent is working or waiting on a tool. | [`retention.cpp`](src/cache/retention.cpp), [`prefetch.cpp`](src/cache/prefetch.cpp) | [`retention_test.cpp`](tests/unit/cache/retention_test.cpp) |

### The log, and what happens after a crash

<p><img src="assets/readme/wal-format.png" width="49%" alt="WAL segment header and record byte layout"> <img src="assets/readme/recovery.png" width="49%" alt="Recovery state machine"></p>

```mermaid
flowchart LR
  A(["Vesta restarts"]) --> B["Load the last snapshot"]
  B --> C["Replay the log after it"]
  C --> D{"Is the last record<br/>half written?"}
  D -- yes --> E["Drop it.<br/>Nobody was told it was saved."]
  D -- no --> F{"Is an older record<br/>damaged?"}
  F -- yes --> G(["Refuse to start<br/>and say where"])
  F -- no --> H(["Ready. Every confirmed<br/>write is back."])
  E --> H
  classDef hot fill:#FF6A2B,stroke:#E8490F,color:#fff
  classDef dark fill:#15130F,stroke:#15130F,color:#F5F0E6
  class D,F hot
  class A,H dark
```

Each log file starts with a 48-byte header (`VESTAWAL`), and each record carries 52 bytes of framing with a CRC32C checksum. Byte-level layout: [`walkthrough-wal.md`](docs/architecture/walkthrough-wal.md).

## How It Is Proven

Killing a server with `kill -9` doesn't test durability: the operating system still holds the unsynced data and writes it later, so the test passes even with every `fsync` deleted. Vesta tests the way real power loss behaves.

<p><img src="assets/readme/proof.png" width="49%" alt="Which test proves which invariant"> <img src="assets/readme/proof_card.png" width="49%" alt="Crash testing results"></p>

```mermaid
flowchart LR
  W(["Write a seeded workload"]) --> C["Cut power at a step<br/>that touches the disk"]
  C --> D["Throw away every byte<br/>that wasn't synced"]
  D --> R["Restart and recover"]
  R --> K{"Is every confirmed<br/>write still there?"}
  K -- yes --> N["Next crash point"]
  N --> C
  K -- no --> F(["Fail the build"])
  classDef hot fill:#FF6A2B,stroke:#E8490F,color:#fff
  classDef dark fill:#15130F,stroke:#15130F,color:#F5F0E6
  class K hot
  class W,F dark
```

| Check | Result | Run it |
|---|---|---|
| **CrashFs**: an in-process fake disk that keeps synced and unsynced bytes apart and drops the unsynced ones at every crash point | 200 seeds, 0 confirmed writes lost | `ctest --preset asan -R INV-1` |
| **LazyFS**: a real FUSE filesystem on `ext4` that drops the page cache on command | 20 of 20 seeds, 800 confirmed writes, 0 lost | `bash scripts/crash/lazyfs_run.sh` |
| **Negative control**: a build with the batch `fdatasync` removed, to prove the tests can fail | Caught: `INV-1` fails, as it should | `bash scripts/verify/negative_control.sh` |
| **13 v1 invariants**, each its own CTest target (`INV-1` to `INV-12`, `INV-16`) | All pass under ASan/UBSan and TSan in CI. `INV-13` to `INV-15` are for v1.1 replication. | `ctest --preset asan` |
| **libFuzzer** on the WAL decoder, network framing, JSON parser and snapshots | Runs nightly under ASan/UBSan | `bash scripts/fuzz/run_all.sh` |
| **Static checks**: clang-tidy on changed lines, a project linter and the syscall guard | Gate every pull request | `python3 scripts/lint/vesta_lint.py` |

<details>
<summary><b>All 16 invariants and the tests behind them</b></summary>

| CTest | Invariant | What it checks | Test files |
|---|---|---|---|
| `INV-1` | Confirmed writes survive | Crash at every append, sync, publish and reply step; group commit; negative control; LazyFS | [`inv1_test.cpp`](tests/crash/inv1_test.cpp), [`negative_control.sh`](scripts/verify/negative_control.sh), [`lazyfs_run.sh`](scripts/crash/lazyfs_run.sh) |
| `INV-2` | Publish after sync, CAS | Concurrent CAS; a stalled sync never shows staged state; TSan clean | [`inv2_test.cpp`](tests/crash/inv2_test.cpp), [`inv2_conflict_test.cpp`](tests/crash/inv2_conflict_test.cpp) |
| `INV-3` | Dependencies before the log | Segment creation, rotation and blobs synced before the log refers to them | [`segment_test.cpp`](tests/unit/wal/segment_test.cpp), [`inv3_blob_test.cpp`](tests/crash/inv3_blob_test.cpp), [`inv3_rotation_test.cpp`](tests/crash/inv3_rotation_test.cpp) |
| `INV-4` | Fail closed | Short writes, `EIO` and `ENOSPC` on write or sync close the write path for good | [`inv4_test.cpp`](tests/crash/inv4_test.cpp) |
| `INV-5` | Bounded retry identity | Duplicate operation IDs, reuse with a different payload, window expiry, crash and snapshot | [`retry_table_test.cpp`](tests/unit/storage/retry_table_test.cpp), [`inv5_snapshot_test.cpp`](tests/crash/inv5_snapshot_test.cpp) |
| `INV-6` | Versions and patches | Ordered patches, checkpoints, version pruning, tombstones, checked against a reference model | [`apply_test.cpp`](tests/unit/session/apply_test.cpp), [`ref_model.cpp`](tests/support/ref_model.cpp) |
| `INV-7` | Wire and resource limits | Golden frames, fragments, strict parsing, pipelining, slow-reader disconnect | [`net_codec_test.cpp`](tests/unit/net/net_codec_test.cpp), [`schema_test.cpp`](tests/unit/net/schema_test.cpp), [`limits_test.cpp`](tests/integration/limits_test.cpp) |
| `INV-8` | Codec integrity | Exact WAL byte layout, CRC32C vectors, bit flips, sequence overflow | [`format_test.cpp`](tests/unit/wal/format_test.cpp), [`wal_fuzz.cpp`](tests/fuzz/wal_fuzz.cpp) |
| `INV-9` | Torn tail vs damage | A torn active tail is repaired; damage in sealed segments stops startup | [`inv9_test.cpp`](tests/crash/inv9_test.cpp) |
| `INV-10` | Snapshot cut | Crash around rotation, snapshot write and log cleanup; replay exactly once | [`inv10_test.cpp`](tests/crash/inv10_test.cpp), [`snapshot_fuzz.cpp`](tests/fuzz/snapshot_fuzz.cpp) |
| `INV-11` | Nothing reachable is collected | Dedup, commit, pinned reads and snapshots racing garbage collection | [`inv11_test.cpp`](tests/crash/inv11_test.cpp) |
| `INV-12` | Tenants and cache budgets | Constant-time login, isolation, secret-free logs, byte-exact arenas, every policy | [`limits_test.cpp`](tests/integration/limits_test.cpp), [`cache_test.cpp`](tests/unit/cache/cache_test.cpp), [`arc_test.cpp`](tests/unit/cache/arc_test.cpp), [`retention_test.cpp`](tests/unit/cache/retention_test.cpp) |
| `INV-13` | Ordered replication *(v1.1, planned)* | Primary sends only after its own sync; follower stores blobs before records | not built yet |
| `INV-14` | Bounded catch-up *(v1.1, planned)* | Capped log history and snapshot install for a follower that fell behind | not built yet |
| `INV-15` | Fenced promotion *(v1.1, planned)* | Manual promotion, stale-epoch rejection, old primary rejoins from a snapshot | not built yet |
| `INV-16` | Ambiguous tools | Crash between intent and result; a ledger shows a single charge | [`ambiguous_tool.py`](scripts/demo/ambiguous_tool.py), [`ledger.py`](scripts/demo/ledger.py), [`retry.py`](scripts/demo/retry.py) |

Full matrix: [`docs/testing/invariants.md`](docs/testing/invariants.md).

</details>

## Results

<p><img src="assets/readme/commit_throughput.png" width="49%" alt="Commit throughput by batch size and clients"> <img src="assets/readme/commit_latency.png" width="49%" alt="Commit latency p50, p99, p999"></p>
<p><img src="assets/readme/recovery_time.png" width="49%" alt="Recovery time by WAL size"> <img src="assets/readme/cache_hit.png" width="49%" alt="Cache hit rate by policy and budget"></p>

**In one line each:** 64 clients get about 9,900 commits a second at 6 ms p50, with one `fdatasync` for every 83 commits. Recovery replays the log at about 85 MB/s. With paused agents, the lifecycle-aware policies hit 23% to 39% where LRU hits 0.4%, at a 10% memory budget. Every number below links to the file it came from.

**Where the CPU time goes:** encoding the log payload takes 60.9% of on-CPU time in the commit benchmark. Wider bars mean more CPU time. Waiting on `fdatasync` is off-CPU, so it does not show here. Click the image for the full SVG, or read [how it was measured](docs/operations/perf-commit-profile.md).

<p align="center"><a href="assets/readme/flamegraph_commit.svg"><img src="assets/readme/flamegraph_commit.png" width="70%" alt="CPU flamegraph of the Vesta commit path"></a></p>

<details>
<summary><b>Full benchmark tables, provenance and how to reproduce</b></summary>

<!-- VESTA_RESULTS:START -->
*Numbers below come from committed files under `benchmarks/results/2026-12-21/` (commit path, recovery), `benchmarks/results/2026-12-22/` (cache, noisy neighbour) and [`docs/testing/crash-report.md`](docs/testing/crash-report.md); anything not measured says `not run`.*

*Provenance for commit path and recovery: commit `67541c2` measured on a **dirty** tree (`machine.txt`: `git_dirty: dirty`), WSL2 Ubuntu 24.04 on `ext4`, Intel i7-14700HX, Release preset. Latency cells are single closed-loop 5 s runs with no repetitions; `bench_commit` has 5 repetitions with 10% to 49% cv on WSL2. Treat every figure as indicative, not a point estimate. Raw files: [`machine.txt`](benchmarks/results/2026-12-21/machine.txt), [`STATUS.md`](benchmarks/results/2026-12-21/STATUS.md).*

### Crash Durability

| Suite | Scope / Seeds | Confirmed Writes Lost | Negative Control (`VESTA_TEST_OMIT_SYNC=1`) | Median Recovery | Artifact |
|---|---|---:|---|---:|---|
| CrashFs (`INV-1`) | 200 seeds, 0 failures (ASan/UBSan CTest at `67541c2`) | 0 | not run in this item | not run | [`docs/testing/crash-report.md`](docs/testing/crash-report.md) |
| LazyFS on WSL2 `ext4` | 20 of 20 seeds passed, 800 acknowledged ops | 0 | caught | 107.5 ms | `benchmarks/results/c50b6a3/lazyfs/summary.json` (runner commit `c50b6a3`) |


### Commit Throughput and Latency



`bench_commit` (Google Benchmark, 5 repetitions, median; [`bench_commit.json`](benchmarks/results/2026-12-21/bench_commit.json)):

| Batch size (records queued) | Throughput (records/s, median) | cv | Syncs / Batch |
|---:|---:|---:|---:|
| 1 | 849 | 10% | 1 |
| 64 | 13.2k | 49% | 1 |

Closed loop, 1 KiB patch per commit, 5 s per cell ([`commit_latency.csv`](benchmarks/results/2026-12-21/commit_latency.csv)):

| `batch_max_records` | Clients | ops/s | p50 | p99 | p999 | fsyncs / op |
|---:|---:|---:|---:|---:|---:|---:|
| 1 | 1 | 708 | 1.34 ms | 3.04 ms | 6.56 ms | 1.0000 |
| 1 | 64 | 747 | 83.8 ms | 124.3 ms | 128.9 ms | 1.0000 |
| 16 | 1 | 378 | 2.53 ms | 4.58 ms | 9.30 ms | 1.0000 |
| 16 | 16 | 4,700 | 3.28 ms | 7.65 ms | 9.28 ms | 0.0625 |
| 64 | 1 | 192 | 5.16 ms | 8.48 ms | 10.9 ms | 1.0000 |
| 64 | 64 | 9,906 | 6.16 ms | 10.7 ms | 22.9 ms | 0.0120 |

All 12 cells are in the CSV. With one client, batch 16 and 64 are slower than batch 1 because the writer waits up to `batch_max_us` (1000 us) for records that never arrive.

### Commit Path Profile

`perf`-style CPU profile of `bench_commit` (Release,  999 Hz, DWARF call graphs, 409 samples) rendered with FlameGraph; most on-CPU time is WAL payload encoding ( 60.9%, of which JSON quoting 30.3% and Base64 21.8%). Time blocked in `fdatasync` is off-CPU and does not appear. Commands, provenance and full tables: [`perf-commit-profile.md`](docs/operations/perf-commit-profile.md).

Latency CCDF from the `vesta_commit_latency_seconds` histogram exported by `bench_commit` (306 batches at 1 record, 263 at 64). Points sit at the histogram's power-of-two bucket bounds; nothing is interpolated.

![Commit latency CCDF](assets/readme/latency_ccdf_commit.png)

### Recovery Time


`Engine::open` on a copy of a live store, no snapshot, 3 runs per size ([`recovery_time.csv`](benchmarks/results/2026-12-21/recovery_time.csv)): 1.7 MB about 25 ms; 17.6 MB about 262 ms; 88.6 MB about 1.04 s; 355 MB about 4.17 s; 889 MB 9.8 to 10.8 s. Roughly linear, about 85 MB/s replay.

### S3 Cache Hit Rate (Cold Tier: Simulated via `DelayedFs`)


*Server, WAL, blobs and cache arenas run real `vestad` code; the slow cold tier is **simulated** via `DelayedFs` and agent lifecycles come from seeded synthetic `toolwait` traces (`scripts/bench/tracegen.py`). Measured at `196c18e` on a **dirty** tree with other work loading the machine ([`machine.txt`](benchmarks/results/2026-12-22/machine.txt), [`STATUS.md`](benchmarks/results/2026-12-22/STATUS.md)).*

Hit rate, mean of 3 seeds, 50 ms cold tier ([`hit_cells.csv`](benchmarks/results/2026-12-22/cache-grid/hit_cells.csv), 90 of 90 cells):

| Policy | 10% budget | 25% budget | 50% budget |
|---|---:|---:|---:|
| `lru` | 0.4% | 2.6% | 11.0% |
| `arc` | 0.3% | 1.9% | 11.5% |
| `gdsf` | 18.9% | 24.8% | 29.6% |
| `retention` | 22.7% | 29.0% | 34.2% |
| `prefetch` | 38.5% | 40.1% | 40.1% |

25% budget, 50 ms cold tier, same file:

| Policy | Byte hit rate | Stall p50 / p95 / p99 (ms) | Wasted prefetch (MB) |
|---|---:|---:|---:|
| `lru` | 2.5% | 50.9 / 85.0 / 98.7 | 0.0 |
| `arc` | 1.8% | 51.0 / 85.3 / 98.7 | 0.0 |
| `gdsf` | 3.5% | 0.0 / 85.7 / 98.8 | 0.0 |
| `retention` | 7.4% | 0.0 / 85.2 / 98.7 | 0.0 |
| `prefetch` | 39.5% | 0.0 / 0.0 / 0.0 | 25.9 |

At a 10% budget `prefetch` wasted 1.06 GB of prefetched bytes and its p99 stall was 95.2 ms (means of 3 seeds).

#### Throughput and RSS (grid gate: not met)

The full 90-cell throughput/RSS grid has **not completed**: 54 of 90 serial cells ran, covering `lru`, `arc` and `gdsf` only, so `raw.csv` and `summary.md` were not produced and there is no throughput or RSS result for `retention` or `prefetch`. The run was stopped twice from outside the benchmark (low host memory, then a time limit). Means of 6 cells (3 seeds x 2 cold latencies), noisy because of the other load ([`perf_cells.csv`](benchmarks/results/2026-12-22/cache-grid/perf_cells.csv)):

| Policy | 10% budget | 25% budget | 50% budget |
|---|---:|---:|---:|
| `lru` | 712 ops/s, 302 MB | 747 ops/s, 542 MB | 657 ops/s, 889 MB |
| `arc` | 712 ops/s, 267 MB | 813 ops/s, 536 MB | 869 ops/s, 886 MB |
| `gdsf` | 583 ops/s, 269 MB | 480 ops/s, 528 MB | 618 ops/s, 927 MB |

#### Noisy-neighbour isolation (one run)

With tenant-b marking every session `WAITING_TOOL`, tenant-a's hit rate (28.7%), byte hit rate and resume stall p50/p95/p99 (0 / 86.5 / 98.8 ms) were identical to the run without it ([`retention_1.csv`](benchmarks/results/2026-12-22/noisy-isolation/retention_1.csv): 1000 sessions, 60 s, 25% budget, 50 ms cold). This is the `retention` policy with one seed; the 15-cell noisy scenario and the other 14 isolation runs were not run. Rerun this check with `scripts/demo/noisy.sh --policy retention --sessions 1000 --duration 60 --budget 25 --cold 50 --seed 1`.

Reproduce: `VESTA_BENCH_JOBS=1 bash scripts/bench/run.sh --grid --out <dir>` (reusing `<dir>` skips finished cells), `scripts/bench/run_latency_recovery.sh`, `scripts/crash/lazyfs_run.sh`.
<!-- VESTA_RESULTS:END -->

</details>

## What's real and what's simulated

| Real | Simulated, and labelled where it's used |
|---|---|
| The server, the log, `fdatasync`, recovery, blobs and cache accounting: all real `vestad` code | The slow cold tier in the cache study (`DelayedFs` adds a fixed delay) |
| LazyFS runs on real `ext4` with real system calls | Agent lifecycles in the cache study come from seeded synthetic traces ([`tracegen.py`](scripts/bench/tracegen.py)) |
| Every benchmark number, with its machine file and commit | The payment tool in the ambiguous-tool demo is a local SQLite ledger ([`ledger.py`](scripts/demo/ledger.py)) |
| Prometheus metrics and the Grafana dashboard | |

Not measured yet: other machines, other filesystems, and the full 90-cell throughput grid for the cache (54 of 90 cells ran).

## Run It in 2 Commands

With Docker (starts `vestad`, Prometheus and Grafana):

```bash
docker compose --profile monitoring build vesta
docker compose --profile monitoring up -d
```

Then talk to it from Python (no dependencies beyond the standard library):

```bash
PYTHONPATH=sdk/python VESTA_PORT=7070 VESTA_TENANT=demo VESTA_TOKEN=vesta-dev-token-demo \
  python3 sdk/python/examples/quickstart.py
```

The quickstart creates a session (version 1), commits a checkpoint (version 2), marks it as waiting on a tool (version 3) and reads the checkpoint back. Open the [Grafana dashboard](http://127.0.0.1:3000/d/vesta-overview) to watch it. The sample token is for local use only. Stop with `docker compose --profile monitoring down`.

Without Docker:

```bash
cmake --preset release && cmake --build --preset release
./build/release/vestad --init --config vestad.conf && ./build/release/vestad --config vestad.conf
```

Every config key is in [`docker/vestad.conf`](docker/vestad.conf), and the token file format is in [`docker/tenants.example`](docker/tenants.example). All six demo scenarios: `bash scripts/demo/all.sh`. A crash-and-restart check inside containers: `bash scripts/verify/docker_smoke.sh`.

## Tool Stack

| Layer | Tools |
|---|---|
| Language and build | C++23 (`std::expected`, `std::span`), GCC 14, Clang 19, CMake presets, Ninja |
| Network and hashing | Standalone Asio, OpenSSL SHA-256, google/crc32c |
| Tests | GoogleTest (one CTest target per invariant), Google Benchmark, libFuzzer |
| Crash testing | CrashFs (in-process), LazyFS (FUSE on `ext4`), a negative-control build |
| Code health | ASan, UBSan, TSan, clang-tidy, [`vesta_lint.py`](scripts/lint/vesta_lint.py), [`syscall_guard.sh`](scripts/verify/syscall_guard.sh) |
| Running it | Docker Compose, Prometheus, Grafana ([dashboard](monitoring/grafana/dashboards/vesta-overview.json), [metrics](docs/reference/metrics.md)), GitHub Actions |
| Clients and demos | A standard-library Python SDK ([`sdk/python`](sdk/python)), VHS recordings ([`demos/`](demos)) |

| Path | What's there |
|---|---|
| `include/vesta/`, `src/` | The engine: filesystem layer, WAL, storage, sessions, network, cache |
| `apps/vestad`, `apps/vestactl` | The server and the operator CLI |
| `sdk/python/`, `examples/` | The Python client and runnable examples |
| `tests/` | Unit, crash (`INV-*`), integration, fuzz and replication tests |
| `benchmarks/`, `scripts/bench/` | Benchmarks, the workload generator and plotting |
| `monitoring/`, `docker/`, `compose.yaml` | Prometheus, Grafana and the container stack |
| `docs/` | Spec, ADRs, walkthroughs, operations and testing notes |

## Design Decisions

Each big decision has a short record of what was chosen and why. The normative spec is [`docs/spec.md`](docs/spec.md).

<details>
<summary><b>All 16 ADRs</b></summary>

| ADR | Decision |
|---|---|
| [ADR-001](docs/design/adr/ADR-001.md) | Ship single-node first, so local crash safety is proven before replication |
| [ADR-002](docs/design/adr/ADR-002.md) | Versioned patches and named checkpoints instead of overwriting whole sessions |
| [ADR-003](docs/design/adr/ADR-003.md) | Length-prefixed JSON frames, so limits are checked early and SDKs need no libraries |
| [ADR-004](docs/design/adr/ADR-004.md) | Whole CRC32C records as the unit of commit, with group `fdatasync` |
| [ADR-005](docs/design/adr/ADR-005.md) | One writer, publish after sync, fail closed on I/O errors |
| [ADR-006](docs/design/adr/ADR-006.md) | Snapshots cut at log-file boundaries, so old files are deleted whole |
| [ADR-007](docs/design/adr/ADR-007.md) | Per-tenant SHA-256 blobs and pinned mark-sweep garbage collection |
| [ADR-008](docs/design/adr/ADR-008.md) | A retry window bounded by log sequence, so replay is deterministic |
| [ADR-009](docs/design/adr/ADR-009.md) | Per-tenant login at connect time, constant-time comparison, no secrets in logs |
| [ADR-010](docs/design/adr/ADR-010.md) | Primary syncs first; the follower stores blobs before records |
| [ADR-011](docs/design/adr/ADR-011.md) | Manual fenced promotion with epochs and capped catch-up history |
| [ADR-012](docs/design/adr/ADR-012.md) | CrashFs plus LazyFS plus a negative control |
| [ADR-013](docs/design/adr/ADR-013.md) | Compare cache policies on the same traces and the same byte budget |
| [ADR-014](docs/design/adr/ADR-014.md) | How work was split across AI coding agents, with review on core storage code |
| [ADR-015](docs/design/adr/ADR-015.md) | A hand-written strict JSON parser: no duplicate keys, floats or unknown fields |
| [ADR-016](docs/design/adr/ADR-016.md) | CrashFs zero-tail and partial-page crash modes |

</details>

## Known Limits

- **One machine in v1.** Replication (one follower, manual promotion) is designed for v1.1 but not built yet. There's no automatic failover or consensus.
- **No exactly-once outside tools.** Vesta can't make someone else's API transactional. It records intent and result; after a crash your code checks the outside system or passes an idempotency key.
- **One laptop's numbers.** Every benchmark and crash run is from WSL2 Ubuntu on `ext4` on one machine, with the machine file next to the results.
- **A simulated cold tier.** See [What's real and what's simulated](#whats-real-and-whats-simulated).

## What's next

- **Finish the cache grid.** Run the remaining 36 of 90 throughput cells and the 14 other noisy-neighbour runs.
- **More crash seeds.** Take LazyFS from 20 seeds to hundreds, on more than one machine.
- **Faster encoding.** Most of the commit path's CPU time is JSON quoting and Base64 in the log payload ([profile](docs/operations/perf-commit-profile.md)). A binary payload would cut it.
- **Replication.** Build the v1.1 follower ([ADR-010](docs/design/adr/ADR-010.md), [ADR-011](docs/design/adr/ADR-011.md)) and put it through the same crash tests as the primary.

## How This Was Built

Vesta was designed and is owned by Aditya Kuranjekar. The public headers (`include/vesta/**`), the binary formats and the spec were frozen first. AI coding agents then built isolated pieces against those contracts and the invariants, each in its own git worktree ([ADR-014](docs/design/adr/ADR-014.md)). Every change had to pass ASan, UBSan, TSan, clang-tidy, the project linter and the syscall guard, and core storage code (`src/fs`, `src/wal`, `src/storage`) was reviewed by a second model family and by the owner. The walkthroughs in [`docs/architecture`](docs/architecture) are how the owner keeps the whole codebase in their head.

## Contributing

Before a pull request, run `cmake --preset asan && cmake --build --preset asan && ctest --preset asan` and `python3 scripts/lint/vesta_lint.py`. Style and task rules: [`CONTRIBUTING.md`](CONTRIBUTING.md).

## License

Apache License 2.0. See [LICENSE](LICENSE).
