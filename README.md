![Vesta: crash-safe versioned state for AI agents](assets/readme/hero.png)

# Vesta

**A confirmed write is never lost; an unconfirmed write is never silently doubled.**

[![CI](https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml/badge.svg)](https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml)
[![Nightly](https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml/badge.svg)](https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml)
[![License](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](CMakeLists.txt)

Vesta is a C++23 crash-safe state engine for AI agent workflows: single-writer group-commit WAL, content-addressed blobs, deterministic crash recovery, and tenant-bounded lifecycle-aware caching. Demo recording script: [`demos/hero.tape`](demos/hero.tape), rendered by `bash scripts/demo/record_all.sh`.

---

## Why

An AI agent calls an external tool—charging a card, sending an email, or mutating a ticket. The tool finishes. Then the agent process or host crashes before the result is recorded. When the next worker starts, it has no durable record of whether the tool ran: it either drops the completed step or invokes the tool a second time and doubles the side effect.

A second problem shows up when hundreds of agents pause simultaneously waiting on slow tools. Keeping every paused agent's payloads in RAM starves active turns, while blindly evicting them causes foreground reload stalls the moment a tool returns. [NVIDIA Dynamo's work on agentic inference caching](https://developer.nvidia.com/blog/full-stack-optimizations-for-agentic-inference-with-nvidia-dynamo/) inspired this second question. Vesta investigates application-layer payload residency independently; no NVIDIA product requirement, adoption, or affiliation is claimed.

---

## What It Guarantees

**A confirmed write is never lost, and an unconfirmed write is never silently doubled.**

Vesta records versioned session state and immutable payloads under explicit compare-and-swap (CAS) and bounded operation-ID retries. Applications record intent before calling an external tool and record the result afterward; on an ambiguous restart, Vesta surfaces the uncommitted intent so the caller reconciles against the external system instead of guessing.

| Category | Vesta Guarantees | Explicit Non-Goals |
|---|---|---|
| **Durability** | Every acknowledged v1 mutation survives process or OS crash when the filesystem and device honor `fdatasync`/`fsync` (`INV-1`, `INV-3`). | Surviving silent disk corruption without stopping, or guaranteeing durability on filesystems that lie about sync (such as `/mnt/c` 9P mounts). |
| **Visibility & Concurrency** | Single-session version CAS with linearizable reads against post-sync publication (`INV-2`). No reader observes unsynced state. | Multi-session ACID transactions or cross-session snapshots. |
| **Retries & Side Effects** | Bounded `(tenant, operation_id)` retry table prevents silent double-application across dropped replies, crashes, and snapshots (`INV-5`). | Exactly-once execution of external tools. External side effects require intent recording plus reconciliation or tool-side idempotency (`INV-16`). |
| **Failure Handling** | Any write, `ENOSPC`, or sync error permanently closes the write path (`fail-closed`), returning `OUTCOME_UNKNOWN` to admitted callers (`INV-4`). | Retrying `fdatasync` after `EIO` or continuing to append after uncertain persistence. |
| **Caching & Isolation** | Per-tenant constant-time `AUTH`, tenant-scoped blobs and retry keys, and byte-bounded cache arenas charging full metadata overhead (`INV-12`). Cache eviction affects latency only. | Global cross-tenant deduplication, vector search, LLM inference, or internet-facing exposure without a trusted network boundary. |
| **Deployment Scope** | Single-node v1 engine on Linux/WSL2 `ext4`; manual fenced primary-follower replication in v1.1 (`INV-13`–`INV-15`). | Automatic leader election, consensus failover, or workflow-replay orchestration. |

---

## Quickstart

Native build, then `vestad --init` to create the data directory and `vestad` to serve it. [`docker/vestad.conf`](docker/vestad.conf) lists every config key; the tenant token file format is shown in [`docker/tenants.example`](docker/tenants.example):

```bash
cmake --preset release && cmake --build --preset release
./build/release/vestad --init --config vestad.conf
./build/release/vestad --config vestad.conf
```

Python SDK, session version v1 to v2 to v3 ([`sdk/python/examples/quickstart.py`](sdk/python/examples/quickstart.py)): `create` returns v1, `commit` with a checkpoint moves it to v2, `set_lifecycle` moves it to v3, and `get` reads the bound checkpoint back.

```bash
PYTHONPATH=sdk/python VESTA_PORT=<listen port> VESTA_TENANT=demo VESTA_TOKEN=vesta-dev-token-demo \
  python3 sdk/python/examples/quickstart.py
```

Full scenario suite (S1 to S6): `bash scripts/demo/all.sh`.

### Run with Docker

From the repository root, build the image and start vestad, Prometheus, and Grafana with Docker Compose v2.

```bash
docker compose --profile monitoring build vesta
docker compose --profile monitoring up -d
docker compose --profile monitoring ps
curl --retry 15 --retry-connrefused --retry-delay 1 -fsS http://127.0.0.1:9100/health
PYTHONPATH=sdk/python VESTA_PORT=7070 VESTA_TENANT=demo VESTA_TOKEN=vesta-dev-token-demo \
  python3 sdk/python/examples/quickstart.py
```

Open the [Vesta Overview dashboard](http://127.0.0.1:3000/d/vesta-overview) or [Prometheus](http://127.0.0.1:9090). The sample token is for the local demo.

```bash
docker compose --profile monitoring down
```

With the stack down, run the container crash and persistence check in an isolated Compose project with `bash scripts/verify/docker_smoke.sh`.

---

## How It Works

![Process view: thread ownership and the durability path](assets/readme/system.png)

### The fsync-Before-Publish Path

1. **Ingress and admission.** Standalone Asio worker threads parse length-prefixed frames, validate strict JSON against per-op schemas, authenticate the connection via constant-time `AUTH`, and enqueue mutations into a bounded MPSC queue (rejecting overflow early with `BUSY`).
2. **Staged validation under striped CAS.** One WAL writer thread collects a batch up to `batch_max_records` or `batch_max_us`. Under each session's striped lock, it checks the `(tenant, operation_id)` retry table before CAS, validates version and patch rules against a batch-private staged view, and releases the stripe before performing any disk I/O.
3. **Dependencies precede the WAL.** Payloads larger than `blob_inline_threshold` are hashed with OpenSSL SHA-256 and persisted under a tenant-local directory: write temp file, `fsync` file, atomic `rename`, and `fsync` parent directory. WAL segment creation follows the same barrier before any record appends.
4. **Group WAL sync.** The writer assigns consecutive sequences, encodes little-endian CRC32C records, appends the batch via checked `pwrite` loops, and issues one `fdatasync` for the entire batch.
5. **Atomic publication (linearization point).** Only after `fdatasync` returns success does the writer swap the immutable published root under a short publication lock and post success replies back to Asio. On any I/O or sync failure, the write path closes permanently, admitted requests receive `OUTCOME_UNKNOWN`, and no further appends occur.
6. **Pinned reads and snapshots.** Read workers pin the current published generation under the publication lock, release the lock, and serve inline state or cached/disk blobs. The snapshot worker pins a metadata root at a WAL segment cut `S`, writes `VESTASNP` atomically, and lets the writer unlink sealed segments covered by `S`.

### One Write, Step by Step

```mermaid
flowchart LR
    A["Agent sends a change"] --> B["Vesta checks it and puts it in line"]
    B --> C["Changes are grouped into one batch"]
    C --> D["Batch is written to the log on disk"]
    D --> E["Disk confirms it is saved"]
    E --> F["The new version becomes visible"]
    F --> G["Agent gets the OK"]
    D -. "disk fails" .-> X["Vesta stops accepting writes instead of guessing"]
    A -. "retry" .-> R["Retry with same ID -> same answer, never applied twice"]
    classDef safe fill:#e6f4ea,stroke:#1e7e34,color:#14532d
    class D,E,F,G safe
```

![Group commit timeline with crash points](assets/readme/group-commit.png)

![WAL segment header and VREC record byte layout](assets/readme/wal-format.png)

---

## How We Prove It

Killing a server with `kill -9` leaves the OS page cache intact, so tests pass even if every `fsync` is deleted. Vesta proves durability and recovery through four independent layers:

- **CrashFs volatile-vs-durable fault injection:** Every persistence call routes through `vesta::fs::Fs`. `CrashFs` maintains separate volatile and durable byte/directory tables, dropping unsynced writes and directory entries at every append, sync, rename, publication, and reply boundary across deterministic seeds, checked against an independent acknowledged-plus-in-flight prefix oracle.
- **LazyFS on WSL2 `ext4` + negative control (`VESTA_TEST_OMIT_SYNC=1`):** Nightly and release runs mount the data directory on FUSE-backed LazyFS to drop unsynced Linux page-cache writes on real POSIX syscalls. Before trusting any pass, a negative-control build compiled with `-DVESTA_TEST_OMIT_SYNC=ON` omits the batch `fdatasync` and verifies that `INV-1` fails.
- **libFuzzer targets:** `wal_fuzz`, `frame_fuzz`, and `json_fuzz` fuzz the binary WAL codec, TCP framing, and strict JSON parser under ASan/UBSan (`scripts/fuzz/run_all.sh`).
- **Sanitizers, static analysis, and syscall guard:** Every change builds and tests under GCC 14 Debug, Clang 19 ASan+UBSan, and Clang 19 TSan, gated by `clang-tidy`, `scripts/lint/vesta_lint.py`, and [`scripts/verify/syscall_guard.sh`](scripts/verify/syscall_guard.sh) (which fails the build if raw `fsync`, `fdatasync`, `rename`, `unlink`, or `pwrite` appears outside `src/fs/posix_fs.cpp`).

### Recovery Decision Path

```mermaid
flowchart TD
    A["Vesta restarts"] --> B["Loads the last snapshot"]
    B --> C["Replays the log"]
    C --> D{"Half-written last entry?"}
    D -- "yes" --> E["Drop it (never confirmed)"]
    D -- "no" --> F{"Damaged older entry?"}
    F -- "yes" --> G["Refuse to start and report it"]
    F -- "no" --> H["Ready: every confirmed write is back"]
    E --> H
    classDef safe fill:#e6f4ea,stroke:#1e7e34,color:#14532d
    class H safe
```

![Recovery state machine](assets/readme/recovery.png)

### Executable Invariants (`INV-1`–`INV-16`)

![Invariant verification matrix](assets/readme/proof.png)

Every invariant is registered verbatim as a CTest target (see [`docs/testing/invariants.md`](docs/testing/invariants.md)):

| CTest | Invariant | What It Verifies | Test File(s) |
|---|---|---|---|
| `INV-1` | Acknowledged durability | Crash at every append/sync/publish/reply boundary; group commit; negative control (`VESTA_TEST_OMIT_SYNC=1`); LazyFS clear-cache; recovery resync | `tests/crash/inv1_test.cpp`, `scripts/verify/negative_control.sh`, `scripts/crash/lazyfs_run.sh` |
| `INV-2` | Publication and CAS | Concurrent CAS contention; stalled WAL sync never exposes staged state; unpublished conflicts never leak; TSan clean | `tests/crash/inv2_test.cpp`, `tests/crash/inv2_conflict_test.cpp` |
| `INV-3` | Dependencies precede WAL | Exact CrashFs trace for segment creation, rotation seal, and blob persistence before WAL reference; unsynced dir-entry drop | `tests/unit/wal/segment_test.cpp`, `tests/crash/inv3_blob_test.cpp`, `tests/crash/inv3_rotation_test.cpp` |
| `INV-4` | Fail closed on I/O errors | Short-write retry loop; `EIO`/`ENOSPC` on write, file sync, or dir sync closes write path permanently with no further append | `tests/crash/inv4_test.cpp` |
| `INV-5` | Bounded retry identity | Concurrent duplicate `operation_id`, payload-reuse conflict (`OP_ID_REUSED`), window expiry (`entry_seq + R - 1`), crash, and snapshot | `tests/unit/storage/retry_table_test.cpp`, `tests/crash/inv5_snapshot_test.cpp` |
| `INV-6` | Version and patch semantics | Ordered patches, checkpoint bind/drop, `K`-version pruning, tombstones, lifecycle hints, and overflow checks against reference model | `tests/unit/session/apply_test.cpp`, `tests/support/ref_model.cpp` |
| `INV-7` | Wire and resource bounds | Golden binary fixtures, fragmented frames, strict JSON/base64/u64 parsing, pipelining, slow-consumer disconnect, and config cap checks | `tests/unit/net/net_codec_test.cpp`, `tests/unit/net/schema_test.cpp`, `tests/integration/limits_test.cpp`, `tests/fuzz/frame_fuzz.cpp`, `tests/fuzz/json_fuzz.cpp` |
| `INV-8` | Codec integrity | WAL v1 segment header and record exact byte layout, CRC32C vector, bit-flip rejection, size-field flip, and sequence overflow | `tests/unit/wal/format_test.cpp`, `tests/fuzz/wal_fuzz.cpp` |
| `INV-9` | Tail versus corruption | Active-EOF torn tail repaired from valid boundary; sealed-segment tear, bad CRC, zero-tail, missing blob/segment, or wrong epoch stops startup | `tests/crash/inv9_test.cpp` |
| `INV-10` | Snapshot cut | Crash around segment rotation, `VESTASNP` write/sync/rename/dir-sync, and sealed WAL unlink; once-only replay from `S+1` | `tests/crash/inv10_test.cpp`, `tests/fuzz/snapshot_fuzz.cpp` |
| `INV-11` | Reachability under GC | Concurrent dedup, commit, pinned read, checkpoint pruning, and snapshot transfer vs. mark-sweep GC under one gate | `tests/crash/inv11_test.cpp` |
| `INV-12` | Tenant isolation & cache budgets | Constant-time `AUTH`, cross-tenant isolation, secret-free logs, counting-allocator arenas, LRU/GDSF/ARC/Retention/Prefetch, reload fidelity | `tests/integration/limits_test.cpp`, `tests/unit/cache/cache_test.cpp`, `tests/unit/cache/policy_ref_test.cpp`, `tests/unit/cache/arc_test.cpp`, `tests/unit/cache/retention_test.cpp` |
| `INV-13` | Ordered replication *(v1.1)* | Primary sends only after local sync + publish; follower persists blobs before WAL records; cumulative durable ACKs | `tests/replication/inv13_test.cpp`, `tests/replication/inv13_follower_test.cpp` |
| `INV-14` | Bounded catch-up *(v1.1)* | Byte-capped replication WAL retention and atomic snapshot + blob generation install for lagging followers | `tests/replication/inv14_test.cpp` |
| `INV-15` | Fenced promotion *(v1.1)* | Manual fenced promotion with epoch advance, stale-epoch rejection, and former-primary rejoin from snapshot | `tests/replication/inv15_test.cpp`, `scripts/demo/failover.sh` |
| `INV-16` | Ambiguous tools | Crash between recorded intent and result reconciles via idempotent SQLite ledger with a single charge | `tests/integration/inv16_test.py`, `scripts/demo/ambiguous_tool.py`, `scripts/demo/ledger.py`, `scripts/demo/retry.py` |

---

## Benchmarks

<!-- VESTA_RESULTS:START -->
*Numbers below come from committed files under `benchmarks/results/2026-12-21/` (commit path, recovery), `benchmarks/results/2026-12-22/` (cache, noisy neighbour) and [`docs/testing/crash-report.md`](docs/testing/crash-report.md); anything not measured says `not run`.*

*Provenance for commit path and recovery: commit `67541c2` measured on a **dirty** tree (`machine.txt`: `git_dirty: dirty`), WSL2 Ubuntu 24.04 on `ext4`, Intel i7-14700HX, Release preset. Latency cells are single closed-loop 5 s runs with no repetitions; `bench_commit` has 5 repetitions with 10% to 49% cv on WSL2. Treat every figure as indicative, not a point estimate. Raw files: [`machine.txt`](benchmarks/results/2026-12-21/machine.txt), [`STATUS.md`](benchmarks/results/2026-12-21/STATUS.md).*

### Crash Durability

| Suite | Scope / Seeds | Confirmed Writes Lost | Negative Control (`VESTA_TEST_OMIT_SYNC=1`) | Median Recovery | Artifact |
|---|---|---:|---|---:|---|
| CrashFs (`INV-1`) | 200 seeds, 0 failures (ASan/UBSan CTest at `67541c2`) | 0 | not run in this item | not run | [`docs/testing/crash-report.md`](docs/testing/crash-report.md) |
| LazyFS on WSL2 `ext4` | 20 of 20 seeds passed, 800 acknowledged ops | 0 | caught | 107.5 ms | `benchmarks/results/c50b6a3/lazyfs/summary.json` (runner commit `c50b6a3`) |

![Crash-testing proof card](assets/readme/proof_card.png)

### Commit Throughput and Latency

![Commit throughput vs batch size and clients](assets/readme/commit_throughput.png)

![Commit latency p50/p99/p999](assets/readme/commit_latency.png)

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

[![Commit path flamegraph](assets/readme/flamegraph_commit.png)](assets/readme/flamegraph_commit.svg)

Latency CCDF from the `vesta_commit_latency_seconds` histogram exported by `bench_commit` (306 batches at 1 record, 263 at 64). Points sit at the histogram's power-of-two bucket bounds; nothing is interpolated.

![Commit latency CCDF](assets/readme/latency_ccdf_commit.png)

### Recovery Time

![Recovery time vs WAL size](assets/readme/recovery_time.png)

`Engine::open` on a copy of a live store, no snapshot, 3 runs per size ([`recovery_time.csv`](benchmarks/results/2026-12-21/recovery_time.csv)): 1.7 MB about 25 ms; 17.6 MB about 262 ms; 88.6 MB about 1.04 s; 355 MB about 4.17 s; 889 MB 9.8 to 10.8 s. Roughly linear, about 85 MB/s replay.

### S3 Cache Hit Rate (Cold Tier: Simulated via `DelayedFs`)

![Cache hit rate by policy and budget](assets/readme/cache_hit.png)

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

---

## Observability

`vestad` serves Prometheus text metrics and a health check on its management port. `docker compose --profile monitoring up -d --build` starts Prometheus and the Grafana dashboard `vesta-overview` ([`monitoring/grafana/dashboards/vesta-overview.json`](monitoring/grafana/dashboards/vesta-overview.json)). Metric names, labels and alert rules are documented in [`monitoring/README.md`](monitoring/README.md) and [`docs/reference/metrics.md`](docs/reference/metrics.md).

---

## Tool Stack

| Layer | Tool | Role in Vesta |
|---|---|---|
| Language | **C++23** | `std::expected`, `std::span`, `std::byteswap`, RAII ownership |
| Compilers | **GCC 14**, **Clang 19** | Debug/Release builds on GCC 14; sanitizers, fuzzing, and tidy on Clang 19 |
| Build System | **CMake / Ninja** | `CMakePresets.json` v8 presets shared identically by local builds and CI |
| Networking | **Standalone Asio** | Header-only async TCP event loop with zero Boost dependency |
| Hashing & Checksums | **OpenSSL SHA-256**, **google/crc32c** | Content-addressed blob digests, wire fingerprints, and WAL/snapshot CRC32C |
| Unit & Microbenchmarks | **GoogleTest**, **Google Benchmark** | Invariant CTest suite (`INV-1`–`INV-16`) and commit-path throughput benchmarks |
| Fuzzing | **libFuzzer** | Continuous fuzzing of WAL record decode, TCP framing, and strict JSON parsing |
| Sanitizers & Static Analysis | **ASan / UBSan / TSan**, **clang-tidy** | Memory safety, undefined behavior, data-race detection, and static lint gates |
| Durability Fault Injection | **CrashFs**, **LazyFS** | Deterministic in-process volatile-vs-durable model plus FUSE page-cache drops on `ext4` |
| Observability | **Prometheus**, **Grafana** | `/metrics` exposition and 8-panel live dashboard (`vesta-overview`) |
| Containers & CI | **Docker Compose**, **GitHub Actions** | Multi-stage non-root container stack, PR CI matrix, and nightly fuzz/bench runs |
| Client SDK | **Python stdlib SDK** | Zero-dependency Python 3.11+ TCP client (`sdk/python/vesta`) with idempotent retries |
| Demo Recordings | **VHS** | Reproducible terminal recordings from `demos/*.tape` to `assets/*.gif` |

---

## Project Layout

| Path | Contents |
|---|---|
| `include/vesta/`, `src/` | Engine: filesystem layer, WAL, storage, session apply, network, cache |
| `apps/vestad`, `apps/vestactl` | Server binary and operator CLI |
| `sdk/python/` | Stdlib-only Python client and examples |
| `tests/` | Unit, crash (`INV-*`), integration, fuzz and replication tests |
| `benchmarks/`, `scripts/bench/` | Benchmark binaries, workload generator, runner, plotting |
| `scripts/crash`, `scripts/verify`, `scripts/fuzz` | LazyFS harness, negative control and syscall guard, fuzz drivers |
| `monitoring/`, `docker/`, `compose.yaml` | Prometheus, Grafana, container stack |
| `docs/` | Spec, ADRs, invariants, generated wiki, [`STORY.md`](docs/STORY.md) |

---

## Roadmap

v1.1 adds one primary and one follower with ordered durable replication and manual fenced promotion (`INV-13` to `INV-15`, [ADR-010](docs/design/adr/ADR-010.md), [ADR-011](docs/design/adr/ADR-011.md)). Automatic failover and consensus are out of scope.

---

## Design Decisions

Further context lives in the engineering narrative ([`docs/STORY.md`](docs/STORY.md)), the normative specification ([`docs/spec.md`](docs/spec.md)), and the executable invariant matrix ([`docs/testing/invariants.md`](docs/testing/invariants.md)).

| ADR | Decision |
|---|---|
| [ADR-001](docs/design/adr/ADR-001.md) | Single-node v1 release boundary so local crash durability gates v1.1 replication |
| [ADR-002](docs/design/adr/ADR-002.md) | Versioned patches and named checkpoints instead of full-session overwrites |
| [ADR-003](docs/design/adr/ADR-003.md) | Bounded length-prefixed JSON wire framing for early admission checks and stdlib SDKs |
| [ADR-004](docs/design/adr/ADR-004.md) | Complete CRC32C WAL records as commit units with group-commit `fdatasync` |
| [ADR-005](docs/design/adr/ADR-005.md) | Single WAL writer, post-sync publication as linearization point, fail-closed on I/O error |
| [ADR-006](docs/design/adr/ADR-006.md) | Metadata snapshots (`VESTASNP`) cut at WAL segment boundaries for whole-segment GC |
| [ADR-007](docs/design/adr/ADR-007.md) | Tenant-local SHA-256 content-addressed blobs and pinned mark-sweep GC under one gate |
| [ADR-008](docs/design/adr/ADR-008.md) | WAL-sequence-bounded durable retry window (`entry_seq + R - 1`) for deterministic replay |
| [ADR-009](docs/design/adr/ADR-009.md) | Per-tenant connect-time `AUTH` with constant-time token comparison and secret-free logs |
| [ADR-010](docs/design/adr/ADR-010.md) | Primary-first durable replication ordering; follower persists blobs before WAL records |
| [ADR-011](docs/design/adr/ADR-011.md) | Manual fenced promotion with epoch advancement and byte-capped catch-up history |
| [ADR-012](docs/design/adr/ADR-012.md) | Simulated `CrashFs` unsynced-byte/dir loss plus FUSE-backed `LazyFS` and negative control |
| [ADR-013](docs/design/adr/ADR-013.md) | Equal-budget paired-trace cache comparison charging full metadata and allocator overhead |
| [ADR-014](docs/design/adr/ADR-014.md) | Mixed-model multi-agent work allocation with cross-family review on core storage paths |
| [ADR-015](docs/design/adr/ADR-015.md) | Hand-written strict JSON parser rejecting duplicate keys, floats, unknown fields, and bad UTF-8 |
| [ADR-016](docs/design/adr/ADR-016.md) | `CrashFs` zero-tail and non-prefix page-subset modes plus top-level `CrashPoint` boundary |

---

## Known Limits

- **Single-node v1:** v1 runs on one Linux/WSL2 `ext4` host. v1.1 adds one primary and one follower with manual operator fencing; automatic failover and quorum consensus are out of scope.
- **No exactly-once external tools:** Vesta cannot make an arbitrary third-party HTTP API transactional. It records durable intent and result steps and bounds mutation retries; callers still reconcile ambiguous tool executions against the external system or pass an idempotency key.
- **Local hardware measurements:** All benchmarks and crash runs execute on a single laptop (WSL2 Ubuntu on native `ext4`). Results reflect that hardware and are paired with `machine.txt`.
- **Simulated cold tier and synthetic agent traces:** In the S3/S4 cache study, `vestad`, WAL, blobs, and cache accounting are real, while the slow cold-tier latency (`DelayedFs`) and 1,000-agent lifecycle traces (`tracegen.py`) are simulated.

---

## How This Was Built

Vesta was designed and owned by Aditya Kuranjekar as a systems-engineering build executed with a multi-agent workflow (see [ADR-014](docs/design/adr/ADR-014.md)). Public interfaces (`include/vesta/**`), binary wire/WAL fixtures (`tests/fixtures/`), and the specification (`docs/spec.md`) were frozen up front; coding agents implemented isolated worktree tasks against those contracts and executable invariants (`INV-1`–`INV-16`). Every merge was gated by sanitizers (ASan/UBSan/TSan), `clang-tidy`, `vesta_lint.py`, `syscall_guard.sh`, and cross-family diff review on core persistence code (`src/fs`, `src/wal`, `src/storage`). The owner designed the architecture and invariants, reviewed every core storage change, and maintains full walkthrough ownership of the codebase.

---

## Contributing

Run `cmake --preset asan && cmake --build --preset asan && ctest --preset asan` and `python3 scripts/lint/vesta_lint.py` before opening a pull request. Code style and task rules are in [`CONTRIBUTING.md`](CONTRIBUTING.md).

---

## License

Licensed under the Apache License, Version 2.0. See [LICENSE](LICENSE).
