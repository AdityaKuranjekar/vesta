# Requirements: Vesta

**Core value:** A confirmed write is never lost, and an unconfirmed write is never silently doubled.
**Normative detail:** byte layouts, ordering and error codes are in `../final.md` §5–§7. A requirement below cites the section (`§5.3`) instead of copying it; workers read only the cited lines.

**Rules for this file**
- ID = `CAT-NN`. IDs are never renumbered or reused. A dropped requirement is struck through and moved to Out of Scope with a reason.
- Every v1 requirement has: **Verify** (exact CTest name or script; the one deterministic check) and **Phase** (from `ROADMAP.md`).
- A requirement is checked `[x]` only when its Verify passes on `main` and the SHA + artifact path are added to the Traceability table.
- `INV-n` = CTest name registered verbatim (`final.md` §7). Sub-cases use GoogleTest names `INV_n.<Case>` inside that one CTest.

---

## v1 Requirements

### Durability: WAL and commit path (DUR)
- [ ] **DUR-01**: WAL v1 segment header (48 B) and record layout (52 B overhead + JSON payload) encode/decode exactly as §5 "WAL format v1"; integers little-endian; CRC32C Castagnoli (check value of `"123456789"` = `0xE3069283`). **Verify:** `INV-8` (`INV_8.GoldenSegmentHeader`, `INV_8.GoldenRecord`, `INV_8.Crc32cVector`). **Phase:** 2
- [ ] **DUR-02**: Any bit flip in a complete header, payload or trailer is rejected; length/sequence overflow is rejected. **Verify:** `INV-8` (`INV_8.BitFlipEveryByte`, `INV_8.Overflow`) + `fuzz_wal_decode` 60 s clean. **Phase:** 2
- [ ] **DUR-03**: Segment creation = temp header → fsync file → rename → fsync dir; appends only after; a record never crosses a segment; rotation seals before successor. **Verify:** `INV-3` (`INV_3.SegmentCreateOrder`, `INV_3.RotationSeal`). **Phase:** 3
- [ ] **DUR-04**: Single writer collects a batch up to N records or ~1 ms (config `batch_max_records`, `batch_max_us`), appends with checked write loops, one `fdatasync` per batch. **Verify:** `INV-1` (`INV_1.GroupCommitOneSyncPerBatch`) + bench `bench_commit` reports syncs/batch. **Phase:** 3
- [ ] **DUR-05**: Success reply is sent only after successful sync **and** publication; publication is the linearization point; no reader sees a version before its sync. **Verify:** `INV-2` (`INV_2.NoPreSyncVisibility`). **Phase:** 3
- [ ] **DUR-06**: Every acknowledged write survives a crash at every append/sync/publish/reply boundary; surviving unacknowledged writes form a valid prefix. **Verify:** `INV-1` (`INV_1.CrashAtEveryBoundary`, seeds 1..200) + negative control `INV_1.NegativeControlOmittedSyncLoses` must FAIL-as-expected. **Phase:** 3
- [ ] **DUR-07**: Short writes retried; write error, ENOSPC, or any fsync/fdatasync error closes the write path permanently (D-06); in-flight admitted requests complete `OUTCOME_UNKNOWN`; no further append. **Verify:** `INV-4`. **Phase:** 3
- [ ] **DUR-08**: Only `src/fs/posix_fs.cpp` issues persistence syscalls. **Verify:** `scripts/verify/syscall_guard.sh` exits 0. **Phase:** 2

### Sessions and versions (SES)
- [ ] **SES-01**: CREATE requires expected_version 0 and unused ID → version 1, empty state, IDLE. **Verify:** `INV-6` (`INV_6.Create`). **Phase:** 3
- [ ] **SES-02**: Each mutation requires current version and increments it by exactly one; concurrent clients at the same version → exactly one winner, others `VERSION_CONFLICT` with current version. **Verify:** `INV-2` (`INV_2.CasSingleWinner`, TSan preset). **Phase:** 3
- [ ] **SES-03**: COMMIT applies `set` / `append` / `delete-key` in request order; empty patch list requires a checkpoint action. **Verify:** `INV-6` (`INV_6.PatchOrder`, reference-model property test 10k ops). **Phase:** 3
- [ ] **SES-04**: Checkpoint bind (new name → resulting version) and drop (existing name); run after patches, before pruning. **Verify:** `INV-6` (`INV_6.Checkpoints`). **Phase:** 3
- [ ] **SES-05**: Index retains last K live versions + all named versions; GET resolves latest / retained version / checkpoint; pruned → `NOT_FOUND`. **Verify:** `INV-6` (`INV_6.RetentionBoundary`). **Phase:** 3
- [ ] **SES-06**: DELETE leaves a permanent tombstone, drops history + bindings; reuse of the ID fails `ALREADY_EXISTS`. **Verify:** `INV-6` (`INV_6.Tombstone`). **Phase:** 3
- [ ] **SES-07**: SET_LIFECYCLE accepts RUNNING, WAITING_TOOL, IDLE, COMPLETE (+ optional `expected_resume_at`); timers and reads never mutate durable lifecycle. **Verify:** `INV-6` (`INV_6.LifecycleNoTimerMutation`). **Phase:** 3
- [ ] **SES-08**: Version and sequence exhaustion fail closed before wraparound. **Verify:** `INV-6` (`INV_6.VersionExhaustion`). **Phase:** 3

### Idempotency (IDM)
- [ ] **IDM-01**: Retry key `(tenant, operation_id)` checked before session lookup/CAS; same fingerprint (SHA-256 of exact request JSON) → original result. **Verify:** `INV-5` (`INV_5.SameBytesSameResult`). **Phase:** 3
- [ ] **IDM-02**: Different fingerprint for a retained ID → `OP_ID_REUSED`. **Verify:** `INV-5` (`INV_5.Reuse`). **Phase:** 3
- [ ] **IDM-03**: Entries retained for last R committed WAL records (`entry_seq + R - 1`); identical across replay and snapshot; after expiry ordinary CAS. **Verify:** `INV-5` (`INV_5.ExpiryWindow`, `INV_5.AcrossCrashAndSnapshot`). **Phase:** 4
- [ ] **IDM-04**: Concurrent identical op IDs execute once; pending duplicates share the original publication barrier. **Verify:** `INV-5` (`INV_5.ConcurrentDuplicates`, TSan). **Phase:** 3

### Network protocol (NET)
- [ ] **NET-01**: Frame = u32 BE length, u8 version=1, u8 kind, u64 BE request ID, one UTF-8 JSON object, no trailing bytes. **Verify:** `INV-7` (`INV_7.GoldenFrames`). **Phase:** 2
- [ ] **NET-02**: One request at a time per connection in wire order; request ID echoed. **Verify:** `INV-7` (`INV_7.Pipelining`). **Phase:** 3
- [ ] **NET-03**: Ops AUTH, CREATE, DELETE, COMMIT, SET_LIFECYCLE, GET, GET_BLOB, HEALTH, STATS with fields/results exactly as §5 table. **Verify:** `tests/integration/test_ops.cpp` → CTest `IT-OPS`. **Phase:** 3 (GET_BLOB: 4)
- [ ] **NET-04**: Strict JSON: reject duplicate/unknown fields, invalid UTF-8, unpaired surrogates, wrong types, noncanonical base64; u64 as canonical decimal strings. **Verify:** `INV-7` (`INV_7.StrictJson`) + `fuzz_json` 60 s clean. **Phase:** 2
- [ ] **NET-05**: Error codes exactly: FRAME_TOO_LARGE, BAD_FRAME, UNSUPPORTED_VERSION, UNAUTHENTICATED, INVALID_ARGUMENT, NOT_FOUND, ALREADY_EXISTS, VERSION_CONFLICT, OP_ID_REUSED, LIMIT_EXCEEDED, BUSY, UNAVAILABLE, OUTCOME_UNKNOWN; messages never contain tokens, paths, payload bytes. **Verify:** `INV-7` (`INV_7.ErrorTable`, `INV_7.NoSecretsInErrors`). **Phase:** 3
- [ ] **NET-06**: Every config cap (final.md §5 "Startup configuration") enforced at and above boundary; lengths checked before allocation; inconsistent limits rejected at startup; stalled consumers disconnected. **Verify:** `INV-7` (`INV_7.EveryLimitAtAndAbove`, `INV_7.InconsistentConfig`, `INV_7.SlowConsumer`). **Phase:** 3

### Recovery and snapshots (REC)
- [ ] **REC-01**: Snapshot envelope `VESTASNP` + u16 v1 + u64 len + JSON body + CRC32C; written tmp → fsync → rename → fsync dir; metadata only. **Verify:** `INV-10` (`INV_10.EnvelopeGolden`). **Phase:** 4
- [ ] **REC-02**: Snapshot cuts at segment boundary S; covered sealed segments unlinked after barrier + dir fsync. **Verify:** `INV-10` (`INV_10.CrashAroundEveryStep`). **Phase:** 4
- [ ] **REC-03**: Startup: exclusive store lock, validate manifest + snapshot + WAL before listener opens; replay from S+1. **Verify:** `INV-10` (`INV_10.ReplayOnce`). **Phase:** 4
- [ ] **REC-04**: Torn tail tolerated **only** at the final active segment's EOF from a valid record boundary; truncated + fsynced before serving. **Verify:** `INV-9` (`INV_9.CutEveryOffsetActive`). **Phase:** 4
- [ ] **REC-05**: Bad full CRC, damage in sealed segment, short segment header, missing segment/blob, wrong epoch, sequence gap → startup fails with a named error. **Verify:** `INV-9` (`INV_9.CorruptionStops`). **Phase:** 4
- [ ] **REC-06**: Recovery fsyncs accepted active WAL and directories before serving (makes interrupted-sync survivors durable). **Verify:** `INV-1` (`INV_1.RecoveryResyncs`). **Phase:** 4

### Blobs and GC (BLB)
- [ ] **BLB-01**: Values above `blob_inline_threshold` stored as tenant-local SHA-256 blobs: tmp in final dir → fsync → rename → fsync dir, **before** the WAL record that references them. **Verify:** `INV-3` (`INV_3.BlobBeforeWal`). **Phase:** 4
- [ ] **BLB-02**: Dedup by digest within a tenant only; existing blob reused after length/durable check. **Verify:** `INV-11` (`INV_11.TenantLocalDedup`). **Phase:** 4
- [ ] **BLB-03**: GET returns blob refs (`blob`, `length`); GET_BLOB returns a range-checked slice. **Verify:** `IT-OPS` (`GetBlobRange`). **Phase:** 4
- [ ] **BLB-04**: Mark-sweep GC: roots = retained versions, checkpoints, snapshot, replayable WAL, in-flight reads/commits/snapshots; sweep only unmarked blobs past grace; one GC gate; dir fsync after unlink. **Verify:** `INV-11` (`INV_11.RaceSweep`, TSan). **Phase:** 4

### Security and tenancy (SEC)
- [ ] **SEC-01**: AUTH first frame only; per-tenant pre-shared token; constant-time compare (`CRYPTO_memcmp`). **Verify:** `INV-12` (`INV_12.BadToken`). **Phase:** 3
- [ ] **SEC-02**: Tenant derived from the socket for every lookup, retry key, checkpoint, blob, stat and cache charge; identical IDs/digests across tenants never collide. **Verify:** `INV-12` (`INV_12.CrossTenant`). **Phase:** 3
- [ ] **SEC-03**: Client listener binds 127.0.0.1 by default; logs and metrics omit tokens, session IDs, payloads. **Verify:** `INV-12` (`INV_12.NoSecretsInLogs`) + `scripts/verify/log_scan.sh`. **Phase:** 3

### Cache (CCH)
- [ ] **CCH-01**: Byte-bounded cache charges payload + keys + maps + allocator headers + ghost entries + prefetch metadata via a counting allocator; reserved vs occupied reported separately from RSS. **Verify:** `INV-12` (`INV_12.OverheadCharged`). **Phase:** 5
- [ ] **CCH-02**: Per-tenant arena quotas; sum of quotas ≤ capacity after shared bookkeeping; noisy tenant cannot evict another tenant. **Verify:** `INV-12` (`INV_12.NoisyTenant`). **Phase:** 5
- [ ] **CCH-03**: Policies LRU, GDSF, ARC, Retention, Prefetch behind one `CachePolicy` interface; GDSF victim order matches reference with modifiers off. **Verify:** `INV-12` (`INV_12.GdsfReferenceOrder`, `INV_12.LruOrder`, `INV_12.ArcReference`). **Phase:** 5
- [ ] **CCH-04**: Retention priority H = L + W·C/bytes with lifecycle multipliers RUNNING×2, WAITING_TOOL×4 (unexpired), IDLE×1, COMPLETE×0.05; waiting bonus capped at ½ tenant quota; expires at `expected_resume_at` or `updated_at + hint_ttl`. **Verify:** `INV-12` (`INV_12.RetentionHint`, `INV_12.BonusCap`, `INV_12.HintExpiry` with fake clock). **Phase:** 5
- [ ] **CCH-05**: Prefetch schedules the last demanded blob at resume − 2×predicted cost on one low-priority worker sharing the quota; invalidated on version change/delete/expiry; counts wasted fills. **Verify:** `INV-12` (`INV_12.PrefetchTrigger`, `INV_12.PrefetchCancel`, `INV_12.ZeroForegroundReadOnHit`). **Phase:** 5
- [ ] **CCH-06**: Eviction affects residency only; reload after eviction returns identical bytes. **Verify:** `INV-12` (`INV_12.ReloadSameBytes`). **Phase:** 5

### Testing infrastructure (TST)
- [ ] **TST-01**: `CrashFs` model keeps volatile vs durable bytes per inode and volatile vs durable directory entries; `crash(seed)` drops unsynced state per seed; deterministic. **Verify:** `UT-CRASHFS` self-tests. **Phase:** 2
- [ ] **TST-02**: Independent oracle = acknowledged set ∪ in-flight prefix; compares recovered sessions, sequence, retry results. **Verify:** `UT-ORACLE`. **Phase:** 2
- [ ] **TST-03**: Negative control: build flag `VESTA_TEST_OMIT_SYNC=1` must make `INV_1.NegativeControlOmittedSyncLoses` detect a lost ack. **Verify:** `scripts/verify/negative_control.sh` exits 0 (meaning the bug was caught). **Phase:** 3
- [ ] **TST-04**: LazyFS run on ext4 under WSL2: workload → `lazyfs::clear-cache` → kill → restart → oracle; negative control repeated under LazyFS. Archived under `benchmarks/results/<sha>/lazyfs/`. **Verify:** `scripts/crash/lazyfs_run.sh --seeds 20`. **Phase:** 4
- [ ] **TST-05**: libFuzzer targets `fuzz_wal_decode`, `fuzz_frame`, `fuzz_json`, `fuzz_snapshot` under ASan+UBSan; corpora committed; CI runs 60 s each, nightly 30 min. **Verify:** CI job `fuzz`. **Phase:** 2–4
- [ ] **TST-06**: Presets debug, asan (ASan+UBSan), tsan, fuzz, release; `scripts/verify/ci.sh` = format check + clang-tidy (no new warnings) + build/test debug, asan, tsan + Python SDK tests. **Verify:** `scripts/verify/ci.sh` exits 0. **Phase:** 0
- [ ] **TST-07**: Every failing randomized test prints `REPRO: <ctest cmd> --seed=<n>`. **Verify:** `UT-REPRO-LINE`. **Phase:** 2

### Simulation and benchmarks (SIM)
- [ ] **SIM-01**: `scripts/bench/tracegen.py --seed N` produces deterministic agent traces (1,000 sessions, 30% WAITING_TOOL, 4 KiB–8 MiB payloads, 4 GiB working set). Same seed ⇒ same SHA-256 of trace. **Verify:** `python3 -m unittest scripts/bench/test_tracegen.py`. **Phase:** 5
- [ ] **SIM-02**: `DelayedFs` adds seek (20 or 50 ms) + bytes / 150 MiB/s per cold read; labelled simulated everywhere. **Verify:** `UT-DELAYEDFS`. **Phase:** 5
- [ ] **SIM-03**: Grid: 5 policies × budgets 10/25/50% × cold 20/50 ms × 3 seeds → `benchmarks/results/<sha>/raw.csv` + `summary.md` + `machine.txt` (`lscpu`, `free -g`, `uname -r`, `df -T`, SHA). **Verify:** `scripts/bench/run.sh --grid --check` exits 0. **Phase:** 5
- [ ] **SIM-04**: Metrics: hit rate, byte hit rate, resume stall p50/p95/p99 (HdrHistogram-style log buckets), wasted prefetch bytes, throughput, RSS. Open-loop arrivals (Poisson) to avoid coordinated omission. **Verify:** columns present in `raw.csv` schema test. **Phase:** 5
- [ ] **SIM-05**: `scripts/bench/plot.py` renders one PNG per metric + headline (S3, 25%, 50 ms) bar chart with all cells, losers included. **Verify:** `scripts/bench/plot.py --check`. **Phase:** 5
- [ ] **SIM-06**: Scenario scripts S1 crash_commit, S2 corruption, S3 toolwait, S4 noisy, S5 ambiguous_tool, S6 retry run end-to-end from a clean clone. **Verify:** `scripts/demo/all.sh` exits 0. **Phase:** 6

### SDK, ops and observability (OPS)
- [ ] **OPS-01**: Python 3.11+ stdlib-only SDK: connect/auth, create, commit, set_lifecycle, get, get_blob, health, stats; automatic retry with identical bytes; surfaces `OUTCOME_UNKNOWN`. **Verify:** `python3 -m unittest discover sdk/python`. **Phase:** 3
- [ ] **OPS-02**: `/metrics` on management listener :9100: commit latency histogram, fsync batch size, queue depth/bytes, recovery seconds, cache occupancy/quota per tenant, reload stall, wasted prefetch bytes; bounded labels. **Verify:** `IT-METRICS` (drive workload, assert counters move). **Phase:** 4
- [ ] **OPS-03**: Multi-stage Dockerfile (Ubuntu 24.04 pinned digest), non-root UID, named volume on ext4, client port on 127.0.0.1; compose profiles `monitoring`, `replication`. **Verify:** `docker compose config --quiet && scripts/verify/docker_smoke.sh` (persistence across container replace). **Phase:** 6
- [ ] **OPS-04**: Grafana dashboard JSON provisioned (8 panels from OPS-02) + Prometheus scrape config. **Verify:** `scripts/verify/grafana_smoke.sh` (API returns dashboard uid `vesta-overview`). **Phase:** 6
- [ ] **OPS-05**: GitHub Actions: matrix gcc14-debug, clang19-asan, clang19-tsan, clang19-fuzz(60 s), python-sdk, syscall-guard, format; badges in README. **Verify:** CI green on `main`. **Phase:** 0 (skeleton) → 6 (full)
- [ ] **OPS-06**: `vestactl health|stats|snapshot` admin CLI. **Verify:** `IT-VESTACTL`. **Phase:** 4

### Showcase and evidence (SHW)
- [ ] **SHW-01**: README in the order of final.md §17 (pitch + hero GIF, problem, architecture, 2-command run, results, tests table, ADRs, limits, how it was built). **Verify:** `scripts/verify/readme_check.py` (sections + every link resolves). **Phase:** 7
- [ ] **SHW-02**: Recordings via VHS tapes (`demos/*.tape`): hero crash-recovery (S1), corruption (S2), ambiguous tool (S5), cache storm (S3). GIF < 5 MB, ≤ 30 s. **Verify:** `vhs demos/hero.tape` produces `assets/hero.gif`. **Phase:** 6
- [ ] **SHW-03**: Artifacts: architecture SVG (mermaid-cli), WAL record layout SVG, Grafana screenshot (Playwright), latency CCDF, policy bar chart, crash report `docs/crash-report.md` (seeds, cuts, 0 lost acks, negative control), flamegraph of commit path (`perf` + FlameGraph). **Verify:** `scripts/verify/assets_check.sh` (all 10 files exist, sizes sane). **Phase:** 6–7
- [ ] **SHW-04**: ADR-001…ADR-015 in `docs/adr/`; `docs/invariants.md` maps each INV to code + test. **Verify:** `readme_check.py --adr`. **Phase:** 1 (ADRs) → 7
- [ ] **SHW-05**: Owner walkthrough notes for fs/wal/storage + interview Q&A rehearsal file. **Verify:** files exist, owner checkbox in STATE.md. **Phase:** 7
- [ ] **SHW-06**: LinkedIn posts 1–3 drafted per final.md §15, humanizer pass, numbers only from `benchmarks/results/<sha>/`. **Verify:** owner approval (checkpoint:human-verify). **Phase:** 7
- [ ] **SHW-07**: Tag `v1.0.0` with release notes linking evidence. **Verify:** `gh release view v1.0.0`. **Phase:** 7

## v1.1 Requirements (gated on v1.0.0)

### Replication (REP)
- [ ] **REP-01**: Primary sends WAL records only after local sync + publication. **Verify:** `INV-13`. **Phase:** 8
- [ ] **REP-02**: Peer protocol HELLO/RECORD/BLOB/ACK/NEED_SNAPSHOT/SNAP_BEGIN/CHUNK/END with store UUID + epoch on every message (§5 v1.1). **Verify:** `INV-13` + `fuzz_peer`. **Phase:** 8
- [ ] **REP-03**: Follower persists blobs before referencing record; cumulative ACK covers durable prefix only. **Verify:** `INV-13`. **Phase:** 8
- [ ] **REP-04**: Sync mode acks client only after covering follower ACK; async acks after local publish; expired wait ⇒ OUTCOME_UNKNOWN. **Verify:** `INV-13` + S7. **Phase:** 8
- [ ] **REP-05**: Catch-up history capped by bytes; follower beyond cap bootstraps from pinned snapshot + blobs into a fresh generation (atomic manifest). **Verify:** `INV-14`. **Phase:** 8
- [ ] **REP-06**: Manual fenced promotion with epoch advance; stale-epoch traffic rejected; former primary rejoins as follower from snapshot. **Verify:** `INV-15` + `scripts/demo/failover.sh` (S7). **Phase:** 8

### Deferred (v2+, not planned)
- **PERF-01**: `io_uring` WAL writer
- **PERF-02**: Perf + flamegraph soak, 24 h fuzz
- **RAFT-01**: 3-node Raft prototype with automatic failover
- **SDK-02**: LangGraph checkpointer adapter package

## Out of Scope

| Feature | Reason |
|---|---|
| Workflow execution / deterministic replay | Temporal/Restate territory; Vesta stores state |
| Exactly-once external effects | Not achievable generally; INV-16 shows reconciliation instead |
| Multi-session transactions | Keeps WAL commit unit = one record (ADR-004) |
| Automatic failover | Manual fencing only in v1.1 (ADR-011) |
| TLS, internet exposure | Loopback/private Docker only |
| Vector search, embeddings, inference | Different product |
| Windows-native / MSVC build | fsync/rename semantics (D-08) |
| "Faster than X" claims | No comparative benchmarks run (honesty rule) |

## Ambiguous-tool requirement (cross-cutting)
- [ ] **AMB-01**: Demo agent records intent → calls local SQLite "send payment" ledger with idempotency key → records result. Killed between ledger write and result commit, the restarted agent sees `intent without result`, queries the ledger by key, and records the reconciled result once (no double charge). **Verify:** `INV-16` + `scripts/demo/ambiguous_tool.py --kill-after ledger`. **Phase:** 6
- [ ] **AMB-02**: Dropped reply for a committed result + retry with identical bytes returns the original result. **Verify:** `scripts/demo/retry.py` (S6). **Phase:** 6

---

## Traceability

| Requirement | Phase | Invariant / check | Status | Evidence (SHA · artifact) |
|---|---|---|---|---|
| TST-06, OPS-05 (skeleton) | 0 | ci.sh | Pending | |
| SHW-04 (ADRs) | 1 | readme_check --adr | Pending | |
| DUR-01, DUR-02, DUR-08 | 2 | INV-8, syscall_guard | Pending | |
| NET-01, NET-04 | 2 | INV-7 | Pending | |
| TST-01, TST-02, TST-05 (wal, frame, json), TST-07 | 2 | UT-CRASHFS, UT-ORACLE, fuzz | Pending | |
| DUR-03…DUR-07 | 3 | INV-1, INV-2, INV-3, INV-4 | Pending | |
| SES-01…SES-08 | 3 | INV-2, INV-6 | Pending | |
| IDM-01, IDM-02, IDM-04 | 3 | INV-5 | Pending | |
| NET-02, NET-03, NET-05, NET-06 | 3 | INV-7, IT-OPS | Pending | |
| SEC-01…SEC-03 | 3 | INV-12 (auth subset) | Pending | |
| OPS-01, TST-03 | 3 | SDK unittest, negative_control.sh | Pending | |
| IDM-03 | 4 | INV-5 | Pending | |
| REC-01…REC-06 | 4 | INV-1, INV-9, INV-10 | Pending | |
| BLB-01…BLB-04 | 4 | INV-3, INV-11, IT-OPS | Pending | |
| TST-04, TST-05 (snapshot), OPS-02, OPS-06 | 4 | lazyfs_run.sh, IT-METRICS, IT-VESTACTL | Pending | |
| CCH-01…CCH-06 | 5 | INV-12 | Pending | |
| SIM-01…SIM-05 | 5 | bench checks | Pending | |
| SIM-06, AMB-01, AMB-02, OPS-03, OPS-04, OPS-05 (full), SHW-02, SHW-03 | 6 | demo/all.sh, INV-16, smokes | Pending | |
| SHW-01, SHW-03…SHW-07 | 7 | readme_check, release | Pending | |
| REP-01…REP-06 | 8 | INV-13…INV-15, S7 | Pending | |

**Coverage:** v1 = 66 requirements, all mapped to exactly one phase. v1.1 = 6. Unmapped: 0.

---
*Defined: 2026-12-21 from final.md §2–§10, §14, §17. Last updated: 2026-12-21.*
