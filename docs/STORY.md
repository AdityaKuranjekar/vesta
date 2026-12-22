# The Story of Vesta

Vesta is a single-node C++23 storage engine for versioned AI agent state, immutable content-addressed blobs, and lifecycle-aware payload caching. It exists to answer two systems questions that show up whenever an agent runs real tools on real hardware: how to keep state consistent across crashes without losing or doubling work, and how to stop paused sessions from thrashing scarce memory while waiting on slow external calls.

---

## 1. The Problem

An AI agent calls an external tool—charging a payment ledger, updating a ticket, sending a message. The tool completes its side effect. Before the agent records the result in its session store, the process dies or the machine loses power.

When a replacement worker restarts, it faces two bad failure modes:

- **Lost state:** The store acknowledged an earlier commit that sat in the OS page cache without a durable barrier. After power loss, that step vanishes, and the agent repeats work it already finished.
- **Doubled side effects:** The intent to call the tool was never durably paired with a reconciliation boundary, or a dropped network reply causes the client to submit the same mutation twice under a new identity. The card is charged twice, or the state diverges.

A second problem appears at scale. Agents spend a large fraction of their lifetime blocked in `WAITING_TOOL` while external APIs, sandboxes, or human approvals respond. During those pauses, each session's working payloads (conversation history, tool outputs, intermediate artifacts) occupy RAM. Under a standard recency cache like LRU, active sessions evict waiting sessions just before their tools return, forcing cold-tier reloads right on the critical path of resume.

NVIDIA's write-up on full-stack optimizations for agentic inference with [NVIDIA Dynamo](https://developer.nvidia.com/blog/full-stack-optimizations-for-agentic-inference-with-nvidia-dynamo/) inspired this second question. Vesta investigates application-layer state payloads independently; no NVIDIA product requirement, adoption, or affiliation is claimed.

---

## 2. The Promise

Vesta's contract fits in one sentence: **a confirmed write is never lost, and an unconfirmed write is never silently doubled.**

Four mechanisms enforce that contract:

1. **Post-sync publication as the linearization point.** Every mutation flows through a single writer thread. The writer stages the next immutable session version in a private batch view, writes any new external blobs to disk with file and directory `fsync`, appends the encoded WAL records for the batch, and calls `fdatasync` once for the batch. Only after that sync succeeds does the writer swap the published root pointer under a short publication mutex and post replies to the network layer. Readers pin the published root; they never observe staged, unsynced state.
2. **Fail-closed `OUTCOME_UNKNOWN` semantics.** If any persistence write, `fdatasync`, `fsync`, or directory sync fails, Vesta permanently closes the write path (`write_path_open = false`), rejects new mutations with `UNAVAILABLE`, and completes affected admitted requests with `OUTCOME_UNKNOWN`. Vesta never retries a failed `fsync` (Linux can mark pages clean after `EIO`, causing a second `fsync` to falsely succeed) and never appends another record after uncertain persistence. Recovery decides whether a complete record survived on disk.
3. **Bounded `operation_id` retries.** Every mutation carries a 16-byte `operation_id` and a SHA-256 fingerprint of its exact wire JSON bytes. The retry table is keyed by `(tenant_id, operation_id)` and retained for the last `R` committed WAL records (`entry_seq + R - 1`), across both crashes and snapshots. A retry with the same fingerprint returns the original `(version, wal_seq)` before CAS. A retry with different payload bytes returns `OP_ID_REUSED`. After `R` records, the entry expires and ordinary version compare-and-swap (CAS) applies.
4. **Ambiguous tool reconciliation (`INV-16`).** No storage engine can make an arbitrary external API exactly-once on its own. Instead, Vesta makes the boundary explicit: the agent commits a durable intent containing an idempotency key before invoking the tool, executes the tool, and then commits the result. If the caller crashes between the external side effect and the result commit, restart sees the intent without a matching result, queries the external ledger by idempotency key, and commits the reconciled result without running the tool a second time.

---

## 3. Inside the Engine

### Architecture

```mermaid
flowchart LR
  SDK["Client / Python SDK"] --> A["Asio Network & Tenant Auth"]
  A --> Q["Bounded Mutation Queue"]
  Q --> W["Single Writer & Striped CAS"]
  W --> B["Durable Immutable Blobs (SHA-256)"]
  B --> L["Group WAL Sync (fdatasync)"]
  L --> P["Publish Index (Linearization Point)"]
  A --> R["Pinned Reads (GET / GET_BLOB)"]
  P --> R
  R --> C["Tenant Payload Cache (Counting Arena)"]
  C --> B
  P --> S["Snapshot Worker (VESTASNP)"]
  P -. "v1.1" .-> F["Peer Stream & Follower ACK"]
```

Standalone source: [`docs/architecture/architecture.mmd`](architecture/architecture.mmd).

Asio I/O threads frame length-prefixed JSON requests, check byte caps before allocation, and authenticate each connection to one tenant via constant-time token comparison (`CRYPTO_memcmp`). Mutations enter a bounded MPSC queue (capped by count and bytes; excess load gets `BUSY` at admission). The single writer collects a batch up to `batch_max_records` or `batch_max_us` (default 1 ms), validates retry identity and version CAS under striped session locks, and executes all disk I/O outside the publication lock.

### The Commit Barrier

```mermaid
sequenceDiagram
  participant C as Client (SDK)
  participant N as Asio Network
  participant W as Single Writer
  participant B as Blob Store (Fs)
  participant L as WAL Segment (Fs)
  participant P as Published Root

  C->>N: COMMIT (expected_version, operation_id, patches)
  N->>W: Enqueue mutation (bounded queue)
  W->>W: Retry lookup + striped CAS + stage private batch view
  alt Value exceeds blob_inline_threshold
    W->>B: Write .tmp -> fsync(file) -> rename -> fsync(dir)
  end
  W->>L: Append VREC records (checked write_all loop)
  W->>L: fdatasync(active segment) — single batch barrier
  alt Sync succeeds
    W->>P: Lock publication mutex -> swap root -> unlock
    W->>N: Post MutationResult (version, wal_seq)
    N->>C: OK (version, wal_seq)
  else Any I/O or sync error
    W->>W: Close write path (write_path_open = false)
    W->>N: Complete admitted batch with OUTCOME_UNKNOWN
    N->>C: OUTCOME_UNKNOWN (new writes get UNAVAILABLE)
  end
```

### On-Disk WAL Layout and Recovery: Torn Tail vs. Mid-File Corruption

All on-disk integers are unsigned little-endian, encoded with explicit byte shifts (no native struct serialization). Each segment file `<first_seq>.wal` starts with a 48-byte `VESTAWAL` header followed by zero or more `52 + P`-byte `VREC` records, each protected by both a 4-byte header CRC32C (covering bytes `0..43`) and a 4-byte trailing CRC32C (covering bytes `0..47+P`). Standalone byte layout: [`docs/architecture/wal_layout.mmd`](architecture/wal_layout.mmd).

Recovery draws a strict line between an interrupted append and real corruption:

- **Torn tail (repaired):** A short record header whose present prefix matches `VREC`, or a complete valid header whose declared body or trailing CRC runs past physical EOF—**only in the final active segment**, starting at an otherwise valid record boundary. Recovery truncates the active segment to the last verified boundary and calls `fdatasync` plus directory `fsync` before opening the listener.
- **Corruption (fail-closed startup stop):** A full header that fails magic, version, kind, or header CRC32C validation; a corrupted `total_size` field; a complete record with a bad trailing CRC32C or invalid JSON/transition payload; any truncation or damage in a sealed segment; a short segment header; a missing segment; an unexpected epoch; or a missing/mismatched referenced blob. Any of these stops startup with `kCorruption`.

Metadata snapshots (`VESTASNP` v1) cut only at segment boundaries `S`. The snapshot worker streams pinned metadata to `snapshot.tmp`, calls `fsync`, atomically renames to `snapshot`, and calls `fsync` on the snapshot directory. Only after that barrier completes can sealed WAL segments covered by `S` be unlinked. Startup replays from `S + 1`, and a mark-sweep garbage collector under one GC gate deletes unreferenced tenant-local blobs only after their grace period clears all live, snapshot, WAL-segment, and pinned-read roots.

---

## 4. How It Is Proven

Testing durability with `kill -9` alone misses almost every `fsync` bug. When a process dies, the Linux kernel keeps its dirty pages in the page cache; restarting `vestad` reads those unsynced bytes straight back from RAM and declares victory.

Vesta proves durability and correctness across six layers:

1. **`CrashFs` (modeled power loss).** All persistence syscalls are isolated behind `vesta::fs::Fs` (`src/fs/posix_fs.cpp` is the only file allowed to call POSIX persistence syscalls, enforced by `scripts/verify/syscall_guard.sh`). `CrashFs` maintains durable and volatile inode byte overlays plus a volatile directory-operation log separately. `sync_data` and `sync_all` promote file bytes; `sync_dir` promotes `create`/`rename`/`unlink`/`mkdir`. Calling `crash()` reverts unsynced directory entries and keeps only a seed-chosen prefix of volatile file bytes. `INV-1` crashes at every persistence op boundary across 200 seeds and compares recovery against an independent acknowledged-plus-in-flight prefix oracle.
2. **Negative control (`VESTA_TEST_OMIT_SYNC=1`).** `scripts/verify/negative_control.sh` compiles Vesta with `-DVESTA_TEST_OMIT_SYNC=ON`, which omits the batch WAL `sync()`, and runs `INV-1`. The script passes **only if `INV-1` fails**, proving that the crash harness actually catches a missing sync barrier.
3. **LazyFS on WSL2 `ext4`.** `scripts/crash/lazyfs_run.sh` mounts a FUSE-backed [LazyFS](https://github.com/dsrhaslab/lazyfs) volume over native WSL2 `ext4`, runs real `vestad` workloads via the Python SDK, sends `lazyfs::clear-cache` to drop un-fsynced page-cache writes, kills `vestad` with `kill -9`, remounts, and verifies zero lost acknowledgments—plus a matching LazyFS negative-control run.
4. **Fuzzing.** Four libFuzzer targets (`fuzz_wal`, `fuzz_frame`, `fuzz_json`, `fuzz_snapshot`) run under ASan/UBSan via `scripts/fuzz/run_all.sh` against golden fixtures and mutated corpora.
5. **Sanitizers and static analysis.** Every candidate runs `debug` (GCC 14), `asan` (Clang 19 ASan + UBSan), `tsan` (Clang 19 TSan), `clang-tidy` (zero new warnings via `scripts/verify/tidy_diff.sh`), `scripts/lint/vesta_lint.py`, and `scripts/verify/syscall_guard.sh`.
6. **Executable invariants (`INV-1`..`INV-16`).** Every guarantee in `docs/testing/invariants.md` is registered verbatim as a CTest target (`INV-1`..`INV-12` and `INV-16` gate v1.0.0; `INV-13`..`INV-15` gate v1.1 replication). Every seeded failure prints a copy-pasteable reproduction line:

```text
REPRO: ctest --preset asan -R '^INV-1$' -- --seed=<n>
```

---

## 5. The Cache Study

The cache study tests whether lifecycle hints (`RUNNING`, `WAITING_TOOL` with optional `expected_resume_at`, `IDLE`, `COMPLETE`) reduce foreground resume stalls compared to standard eviction policies at identical memory budgets.

### What Is Real vs. Simulated

| Component | Real or Simulated | Implementation |
|---|---|---|
| Server, WAL, `fdatasync`, recovery, blobs | Real | `vestad` on native WSL2 `ext4` |
| Lost unsynced writes and directory entries | Real fault injection | `CrashFs` model + LazyFS on `ext4` |
| Process crash and restart | Real | `kill -9` / `docker compose kill` |
| Metrics and dashboard | Real | Prometheus + Grafana (`vesta-overview`) |
| Fuzzing and sanitizers | Real | libFuzzer, ASan/UBSan, TSan, `clang-tidy` |
| Agent traffic (1,000 sessions) | Simulated, deterministic | `scripts/bench/tracegen.py --seed N` |
| Slow cold tier (object storage) | Simulated | `DelayedFs` (20 ms or 50 ms seek + bytes / 150 MiB/s) |

### Fair Budget Accounting and Policies

Every policy runs inside the same per-tenant counting allocator (`std::pmr::memory_resource` arena in `src/cache/arena.cpp`) that charges payloads, allocator headers, alignment, keys, hash/tree nodes, ARC ghost entries, and prefetch metadata against the same byte cap. Shared bookkeeping is reserved first; oversized objects bypass admission.

Five policies are evaluated on paired traces:

- **LRU:** Standard least-recently-used baseline.
- **GDSF:** Greedy Dual-Size Frequency (`H = Lbase + freq * C / allocated_bytes`, frequency capped at 256, cost `C = seek_ms + bytes / bandwidth`).
- **ARC:** Byte-adapted Adaptive Replacement Cache (T1/T2/B1/B2 with ghost entries charged to the arena).
- **Retention:** GDSF weighted by session lifecycle (`x2` `RUNNING`, `x4` unexpired `WAITING_TOOL`, `x1` `IDLE`, `x0.05` `COMPLETE`), with waiting bonuses capped at half the tenant quota and dropped on expiry.
- **Prefetch:** Halves the waiting weight and schedules a low-priority background reload of the session's last demanded blob at `expected_resume_at - 2 * predicted_read_cost`, yielding to foreground demand and counting unused fills on eviction or invalidation.

### Workloads (S3 and S4)

- **S3 (Tool-wait eviction storm):** 1,000 simulated agents, 30% steady-state `WAITING_TOOL` (lognormal tool latency, median 2 s), payload sizes log-uniform 4 KiB–8 MiB (~4 GiB working set), evaluated across budgets of 10%, 25%, and 50% of working set, cold-tier latencies of 20 ms and 50 ms, and 3 seeds (90 grid cells). Headline cell: 25% budget, 50 ms cold tier.
- **S4 (Noisy tenant):** A second tenant marks every session `WAITING_TOOL` under churn to verify that per-tenant arena quotas protect the well-behaved tenant's hit rate and resume stall.

Every cell—including cells where LRU or GDSF wins—is published with raw CSVs, commit SHA, and machine specs (`machine.txt`).

---

## 6. The Tool Stack

All components run locally on WSL2 Ubuntu (`ext4`) with zero cloud or paid API spend:

| Layer | Tooling |
|---|---|
| Language & Compilers | C++23 (`std::expected`, `std::span`, `std::byteswap`), GCC 14, Clang 19 |
| Build & Presets | CMake, Ninja, `ccache`, `CMakePresets.json` (`debug`, `asan`, `tsan`, `fuzz`, `release`) |
| Networking & Crypto | Standalone Asio (header-only), OpenSSL 3 SHA-256, `google/crc32c` |
| Durability & Fault Injection | POSIX `pwrite`/`fdatasync`/`fsync`, `CrashFs`, `DelayedFs`, LazyFS (FUSE) |
| Testing & Quality | GoogleTest, Google Benchmark, ASan/UBSan, TSan, libFuzzer, `clang-tidy`, `vesta_lint.py`, `syscall_guard.sh` |
| SDK & Demos | Python 3.11+ stdlib-only SDK (`sdk/python`), SQLite payment ledger (`INV-16`), `scripts/demo/` |
| Containers & Observability | Docker Engine, Docker Compose, Prometheus, Grafana (`monitoring/grafana/dashboards/vesta-overview.json`) |
| Visuals & CI | Mermaid CLI (`mmdc`), Playwright, VHS, matplotlib, GitHub Actions |

---

## 7. Results Ledger

Figures match the README "Benchmarks" section and come from `benchmarks/results/2026-12-21/` (commit path, recovery), `benchmarks/results/2026-12-22/` (cache, noisy neighbour) and `docs/testing/crash-report.md`. Anything not measured says `not run`.

<!-- VESTA_STORY_RESULTS:START -->
### Provenance

| Field | Value |
|---|---|
| Commit SHA (commit path, recovery) | `67541c2` (dirty tree) |
| Hardware | Intel i7-14700HX, 28 cores, 15 GiB RAM ([`machine.txt`](../benchmarks/results/2026-12-21/machine.txt)) |
| Kernel / Filesystem | Linux 6.18.33.2 WSL2, `ext4` |
| Build Preset | Release |

Caveats: WSL2 timing noise (10% to 49% cv in `bench_commit`), a dirty working tree, and single 5 s latency runs with no repetitions.

### Durability & Crash Verification

| Check | Scope / Seeds | Result | Artifact |
|---|---|---|---|
| `CrashFs` (`INV-1`) | 200 seeds | 0 failures, 0 lost acks | `docs/testing/crash-report.md` |
| `CrashFs` (`INV-3`, `INV-4`, `INV-9`, `INV-10`, `INV-11`) | ASan/UBSan CTest at `67541c2` | passed | `docs/testing/crash-report.md` |
| Negative Control (`VESTA_TEST_OMIT_SYNC=1`) | LazyFS run | caught | `benchmarks/results/c50b6a3/lazyfs/summary.json` |
| LazyFS on WSL2 `ext4` | 20 seeds, 800 acked ops | 20 of 20 passed, 0 lost acks | `benchmarks/results/c50b6a3/lazyfs/summary.json` |
| libFuzzer (`wal`, `frame`, `json`, `snapshot`) | not run in this item | not run | n/a |
| Sanitizers (`asan`, `tsan`) & `clang-tidy` | ASan/UBSan CTest only | TSan and tidy not run in this item | `docs/testing/crash-report.md` |

![Crash-testing proof card](../assets/readme/proof_card.png)

### Commit Path Benchmark

![Commit throughput](../assets/readme/commit_throughput.png)

![Commit latency](../assets/readme/commit_latency.png)

| Metric | Value | Source |
|---|---|---|
| Commit throughput, batch 1 (records/s, median of 5) | 849 | `benchmarks/results/2026-12-21/bench_commit.json` |
| Commit throughput, batch 64 (records/s, median of 5) | 13.2k (cv 49%, range 8.6k to 25.9k) | `benchmarks/results/2026-12-21/bench_commit.json` |
| Syncs per batch | 1 | `benchmarks/results/2026-12-21/bench_commit.json` |
| Peak closed-loop throughput | 9.9k ops/s at batch 64, 64 clients, 0.012 fsyncs/op | `benchmarks/results/2026-12-21/commit_latency.csv` |
| Latency p50 / p99 / p999, batch 64, 64 clients | 6.16 ms / 10.7 ms / 22.9 ms | `benchmarks/results/2026-12-21/commit_latency.csv` |
| Latency p50 / p99 / p999, batch 1, 1 client | 1.34 ms / 3.04 ms / 6.56 ms | `benchmarks/results/2026-12-21/commit_latency.csv` |

### Recovery Time

![Recovery time](../assets/readme/recovery_time.png)

| WAL size | Recovery (3 runs) | Source |
|---:|---:|---|
| 1.7 MB | 25 to 27 ms | `benchmarks/results/2026-12-21/recovery_time.csv` |
| 88.6 MB | 1.01 to 1.08 s | `benchmarks/results/2026-12-21/recovery_time.csv` |
| 889 MB | 9.8 to 10.8 s | `benchmarks/results/2026-12-21/recovery_time.csv` |

### Cache Policy Comparison (S3 `toolwait`, Simulated Cold Tier)

![Cache hit rate by policy and budget](../assets/readme/cache_hit.png)

*Server, WAL, blobs and cache arenas run real `vestad` code; the slow cold tier is **simulated** via `DelayedFs` and agent lifecycles come from seeded synthetic `toolwait` traces (`scripts/bench/tracegen.py`). Measured at `196c18e` on a **dirty** tree with other work loading the machine ([`machine.txt`](../benchmarks/results/2026-12-22/machine.txt), [`STATUS.md`](../benchmarks/results/2026-12-22/STATUS.md)).*

Hit rate, mean of 3 seeds, 50 ms cold tier ([`hit_cells.csv`](../benchmarks/results/2026-12-22/cache-grid/hit_cells.csv), 90 of 90 cells):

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

The full 90-cell throughput/RSS grid has **not completed**: 54 of 90 serial cells ran, covering `lru`, `arc` and `gdsf` only, so `raw.csv` and `summary.md` were not produced and there is no throughput or RSS result for `retention` or `prefetch`. The run was stopped twice from outside the benchmark (low host memory, then a time limit). Means of 6 cells (3 seeds x 2 cold latencies), noisy because of the other load ([`perf_cells.csv`](../benchmarks/results/2026-12-22/cache-grid/perf_cells.csv)):

| Policy | 10% budget | 25% budget | 50% budget |
|---|---:|---:|---:|
| `lru` | 712 ops/s, 302 MB | 747 ops/s, 542 MB | 657 ops/s, 889 MB |
| `arc` | 712 ops/s, 267 MB | 813 ops/s, 536 MB | 869 ops/s, 886 MB |
| `gdsf` | 583 ops/s, 269 MB | 480 ops/s, 528 MB | 618 ops/s, 927 MB |

#### Noisy-neighbour isolation (one run)

With tenant-b marking every session `WAITING_TOOL`, tenant-a's hit rate (28.7%), byte hit rate and resume stall p50/p95/p99 (0 / 86.5 / 98.8 ms) were identical to the run without it ([`retention_1.csv`](../benchmarks/results/2026-12-22/noisy-isolation/retention_1.csv): 1000 sessions, 60 s, 25% budget, 50 ms cold). This is the `retention` policy with one seed; the 15-cell noisy scenario and the other 14 isolation runs were not run. Rerun this check with `scripts/demo/noisy.sh --policy retention --sessions 1000 --duration 60 --budget 25 --cold 50 --seed 1`.
<!-- VESTA_STORY_RESULTS:END -->
