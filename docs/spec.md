# Vesta — Final Plan

## 0. Summary
Vesta will store versioned application state for agent workflows and recover acknowledged changes after a crash. A single C++20 server will combine a write-ahead log, immutable blobs and tenant-bounded payload caching. A reproducible simulation will show whether retaining a paused session or prefetching its payload before resume will reduce foreground stalls.

**Status** — Proposed implementation. Owner Aditya Kuranjekar. Target C++ systems/storage roles. ₹0 incremental budget. Acer Predator Helios Neo 16 (Intel i7, 28 threads visible to WSL2, 32 GB RAM, RTX 4060, 2 × 500 GB SSD with 100+ GB free each), WSL2 Ubuntu (kernel 6.18) on native ext4, Docker Engine inside Ubuntu. Build mode: Claude-only agent sprint measured in hours. Proposal backed by simulation, with real tests on real tools. All gates and measurements are prospective until run.

## 1. Storyline and inspiration
A tool can finish just before its caller crashes. The next worker will need the recorded intent, the last durable state and a way to reconcile what actually happened. During the pause, useful payloads can also occupy scarce RAM. NVIDIA Dynamo's inference-cache work inspired this second question. Vesta will investigate application payloads independently. No NVIDIA product requirement, adoption or affiliation is claimed. [Inspiration](https://developer.nvidia.com/blog/full-stack-optimizations-for-agentic-inference-with-nvidia-dynamo/)

## 2. Product, scope, non-goals and guarantees
Vesta will be a C++20 storage layer for explicit agent workflow state, messages, tool results and resumable checkpoints. The namespace will be `vesta`, public headers will live under `include/vesta/`, and the server binary will be `vestad`. v1 will run on one Linux/WSL2 node. v1.1 will add one primary and one follower. Local containers will share a physical failure domain.

Each mutation will atomically update one session under version compare-and-swap (CAS). Primary reads will be linearizable against publication of the durable index. Successful v1 mutations will survive process or machine crashes when the filesystem and device honor successful sync calls. A request whose result is unknown may have committed, including when complete WAL bytes survive ahead of a sync that never returned. Cache eviction will affect only residency. Applications will record intent before a tool call and its result afterward. After an ambiguous resume they will reconcile the side effect or use the tool's own idempotency mechanism. INV-1 through INV-5 and INV-16 will verify these guarantees.

v1 will include the Python SDK, metrics, local demo, crash harness and cache study. Workflow execution, exactly-once external effects, multi-session transactions, vector search, inference, internet-facing service and automatic failover are outside scope.

## 3. Why not X?
The following product descriptions are [unverified] research notes for positioning. Check primary documentation before public comparisons. No integration or comparative performance result is assumed.

| System | What it does | How Vesta differs | Source |
| :--- | :--- | :--- | :--- |
| **Temporal** | Server-worker durable execution via deterministic event-sourcing replay. | Vesta will store versioned state/blobs with CAS + WAL; no workflow replay or determinism requirement. | [temporal.io](https://docs.temporal.io/) |
| **Restate** | Virtual-object durable execution with an append-only execution journal. | Vesta will be a pure storage engine (CRUD, blobs, lifecycle cache), not an RPC/invocation runtime. | [restate.dev](https://docs.restate.dev/) |
| **DBOS** | Postgres-native library checkpointing workflows/steps into SQL tables. | Vesta will be a standalone C++ engine with custom WAL/blob/cache tiers; no Postgres dependency. | [dbos.dev](https://docs.dbos.dev/) |
| **Inngest** | Serverless/HTTP-webhook orchestrator using step memoization. | Vesta will provide TCP state persistence and lifecycle-aware RAM caching, not HTTP step orchestration. | [inngest.com](https://www.inngest.com/docs) |
| **LangGraph checkpointers** | Framework-level Python graph state savers (SQLite/Postgres/Memory). | Vesta can serve as the durable storage backend underneath checkpointers, adding dedup and lifecycle caching. | [langchain.com](https://docs.langchain.com/oss/python/langgraph/persistence) |
| **Letta (MemGPT)** | Agent-managed OS where the LLM edits its own context/archival memory. | Vesta will manage raw durable session/blob state deterministically; it does not run LLM memory-editing loops. | [docs.letta.com](https://docs.letta.com/) |
| **Zep** | Bi-temporal knowledge graph (`Graphiti`) extracting facts/entities. | Vesta will store opaque versioned payloads and SHA-256 blobs; no entity extraction or graph queries. | [help.getzep.com](https://help.getzep.com/) |
| **SQLite WAL** | Embedded relational DB with single-writer WAL and page-level cache. | Vesta will be networked (Asio), content-addressed for large blobs, and uses lifecycle-aware eviction. | [sqlite.org](https://www.sqlite.org/wal.html) |
| **RocksDB** | Embedded LSM-tree key-value store optimized for high write throughput. | Vesta will add networked session CAS, idempotent operation IDs, and agent-lifecycle cache retention. | [github.com/facebook/rocksdb](https://github.com/facebook/rocksdb/wiki) |
| **Redis AOF** | In-memory data structure store with append-only log persistence. | Vesta will be disk-first durable (fsync before publish) with byte-bounded RAM cache and blob dedup. | [redis.io](https://redis.io/docs/management/persistence/) |

## 4. Architecture and core design

```mermaid
flowchart LR
 SDK[Client] --> A[Asio and tenant auth]
 A --> Q[Bounded mutation queue]
 Q --> W[Single writer and striped CAS]
 W --> B[Durable immutable blobs]
 B --> L[Group WAL sync]
 L --> P[Publish index]
 A --> R[Pinned reads]
 P --> R
 R --> C[Tenant payload cache]
 C --> B
 P --> S[Snapshot worker]
 P -. v1.1 .-> F[Peer stream and follower ACK]
```

The writer will stage a private index while readers pin the published generation. Disk I/O will occur outside the publication lock.

### Repository layout

Decision: single C++20 CMake repository living on the native WSL2 `ext4` filesystem (`~/vesta`), not `/mnt/c/`. Reason: NTFS/9P mounts break POSIX `fsync` and atomic rename semantics. Rejected: Windows-native MSVC build or `/mnt/c/` workspace. Check: `df -T .` reports `ext4`.

```text
vesta/
  LICENSE                       # Apache-2.0
  AGENTS.md                     # shared agent rules & invariants
  CLAUDE.md                     # coordinator instructions
  README.md
  CMakeLists.txt
  CMakePresets.json             # debug, release, asan, tsan, fuzz
  include/vesta/                # frozen ~Day 10 after single-node commit works
    fs/                         # File/Fs durability interface
    wal/                        # WAL v1 record format (epoch/term, CRC32C, op-ID)
    storage/                    # commit engine, snapshots, blob store, GC
    session/                    # versioned state, patch ops, auth, quotas
    cache/                      # byte-bounded cache & lifecycle policies
    net/                        # TCP framing, backpressure
    metrics/                    # Prometheus counters & histograms
  src/
    fs/                         # POSIX File/Fs impl (core builder, lead-reviewed)
    wal/                        # WAL codec & replay (core builder, lead-reviewed)
    storage/                    # group commit, fsync ordering, recovery (core builder, lead-reviewed)
    session/                    # striped locks, CAS, auth tokens, op-ID table
    cache/                      # LRU, GDSF, ARC, lifecycle-retention/prefetch
    net/                        # standalone Asio network loop
    metrics/                    # /metrics exposition
    replication/                # v1.1 primary sender & follower receiver
  apps/
    vestad/                     # main server binary
    vestactl/                   # minimal admin/health CLI
  sdk/python/                   # zero-dependency Python 3.11+ client
  tests/
    unit/                       # codec, CAS, cache accounting, quotas
    integration/                # real TCP CRUD, auth, idempotent retry
    crash/                      # mock-Fs crash drop + LazyFS fault scripts
    concurrency/                # TSan contention & shutdown tests
    fuzz/                       # libFuzzer targets for protocol & WAL
    replication/                # v1.1 2-node failure matrix
  benchmarks/
    workloads/                  # deterministic synthetic traces + slow cold tier
    results/                    # raw CSVs + hardware/SHA metadata
  docs/
    spec.md
    architecture.md
    invariants.md
    testing.md
    runbook.md
    adr/
  tasks/
    backlog/                    # READY task YAML files
    active/                     # LEASED/IMPLEMENTED/REVIEW task YAMLs (1 per worktree)
    done/                       # VERIFIED/MERGED task YAMLs + review evidence
  scripts/
    verify/                     # local CI gate (build, sanitizers, clang-tidy, tests)
    demo/                       # intent -> tool -> result + ambiguous-resume demo
    bench/                      # reproducible benchmark runner
  docker/
    Dockerfile                  # multi-stage pinned Ubuntu 24.04, non-root
  compose.yaml                  # vesta (+ profiles: monitoring, replication)
  monitoring/
    prometheus.yml
    grafana/
  .github/workflows/ci.yml
```


### Free stack (₹0 incremental)

| Layer | Decision | Reason | Rejected Alternative | Verification Check |
|---|---|---|---|---|
| Language / Compiler | C++20, GCC 13+ & Clang 17+ | Modern RAII/spans, TSan/ASan/libFuzzer support | C++17 / MSVC | `cmake --preset debug && cmake --build --preset debug` |
| Build System | CMake + Ninja + `CMakePresets.json` | Fast incremental builds, identical local/CI presets | Make / Bazel | `cmake --list-presets` lists all 5 presets |
| Networking | Standalone Asio (header-only) | Zero Boost dependency, clean async I/O | Boost.Asio / raw `epoll` | `tests/integration` TCP framing passes |
| Hashing / Checksums | OpenSSL SHA-256 + CRC32C | Hardware-accelerated, standard C++ ecosystem | Custom SHA-256 / Adler32 | Unit tests verify SHA-256 & CRC32C vectors |
| Durability / Faults | POSIX `fsync`/`fdatasync` + own `File`/`Fs` + LazyFS | Mock `Fs` drops unsynced bytes; LazyFS tests real POSIX | Process-kill only (misses page cache) | `tests/crash` fails if `fsync` is removed |
| Testing / Quality | GoogleTest, Google Benchmark, ASan/UBSan, TSan, libFuzzer, `clang-tidy` | Catches UB, races, parser bugs pre-merge | Ad-hoc assert scripts | `scripts/verify/ci.sh` exits 0 |
| SDK & Demo | Python 3.11+ stdlib only | Zero pip/cloud dependency, trivial setup | gRPC / PyBind11 | `python3 -m unittest discover sdk/python` |
| Containers / Metrics | WSL2 Ubuntu, Docker Engine + Compose, Prometheus, Grafana | Free local deployment & observability | Kubernetes | `docker compose config --quiet` exits 0 |
| VCS / CI / License | Git, GitHub Actions free tier + local fallback, Apache-2.0 | Standard OSS license, no cloud spend | Self-hosted Jenkins / MIT | `LICENSE` matches Apache-2.0; CI green |

## 5. Data, protocol and persistence
### Data model

- The authoritative key will be `(tenant_id, session_id)`. Identifiers and keys will be nonempty UTF-8 strings compared by exact bytes. Identifiers will never form filesystem path components directly.
- A live session will have a positive u64 version, a map of keys to ordered lists of opaque byte strings, lifecycle, optional `expected_resume_at`, server `updated_at`, and named checkpoint bindings. The version history will hold immutable state and lifecycle metadata. Timestamps will be UTC Unix milliseconds. A timestamp will have no role in CAS or replay ordering.
- CREATE will require expected version 0 and an unused ID, producing version 1 with empty state and IDLE lifecycle. Every subsequent mutation will require the current live version and increment it once. DELETE will leave a permanent tombstone and drop the session's history and checkpoint bindings. A reused ID will require a new session identifier. Version and sequence exhaustion will fail closed before wraparound.
- COMMIT will apply patches in request order. `set` will replace a key's list with one item. `append` will add one item, creating the list if absent. `delete-key` will remove a key and will accept an absent key. An empty patch list will require a checkpoint action. A checkpoint bind will require a new name and point to the resulting version. A drop will require an existing name. Checkpoint actions will run after patches and before version pruning.
- The index will retain the last configured K live versions (K positive) plus all named versions. GET will resolve the latest, a retained version, or a checkpoint name. SET_LIFECYCLE will accept RUNNING, WAITING_TOOL, IDLE and COMPLETE. A WAITING_TOOL cache hint will expire at `expected_resume_at`, or at server `updated_at + hint_ttl` if omitted. Expiry will affect cache scoring only. Cache admission will enforce per-tenant quotas and the global byte budget, including metadata and allocator overhead. INV-6 and INV-12 will cover these rules.

### Client wire protocol v1

All wire integers outside JSON will be unsigned big-endian. Each frame will be a u32 body length, then u8 protocol version (1), u8 kind (1 request, 2 response), u64 request ID, and one UTF-8 JSON object with no trailing bytes. No compression will be negotiated. IDs will be echoed. Each connection will process one request at a time in wire order. Mutations will use operation IDs for retries across connections.

The JSON parser will reject duplicate fields, unknown fields, invalid UTF-8, unpaired surrogates, invalid types and noncanonical base64. Byte strings will use padded standard base64. u64 quantities in JSON will use decimal strings without leading zeroes, except `"0"`. Every request will carry `op`. Every response will carry `status` and, on success, `result`. Mutation successes will return version and WAL sequence. Error payloads may include the current version on conflict. Error messages will exclude token values, paths and payload bytes.

| Request | Fields after `op` and result |
|---|---|
| AUTH | `tenant_id, token`. First frame only. Will return effective client limits and the advertised retry horizon in WAL records. |
| CREATE, DELETE | `session_id, expected_version, operation_id`. Will return mutation success metadata. |
| COMMIT | The same mutation fields, plus `patches` (objects with `kind,key`, and `value` for set/append) and optional `checkpoint` (object with `action,name`). Will return mutation success metadata. |
| SET_LIFECYCLE | The same mutation fields, plus `lifecycle` and optional `expected_resume_at` for WAITING_TOOL. Will return mutation success metadata. |
| GET | `session_id` and at most one of `version, checkpoint`. Will return selected version, state, lifecycle, hint and update time. State items will carry either `inline` (base64) or `blob` (lowercase SHA-256 hex) and `length`. |
| GET_BLOB | `session_id, version, key, item_index, offset, length`. Will return the requested slice as base64, with range checked against the referenced item's length. Item indices will start at zero. |
| HEALTH, STATS | No extra fields. HEALTH will return readiness. STATS will return authenticated tenant counters, with no other tenant's data. |

Bad lengths, partial-frame timeout, unsupported versions, invalid kind or failed authentication will close the connection. When the header is decodable and a bounded response is possible, the server will return `FRAME_TOO_LARGE`, `BAD_FRAME`, `UNSUPPORTED_VERSION` or `UNAUTHENTICATED` before closing. Other errors will use `INVALID_ARGUMENT`, `NOT_FOUND` (including a pruned version or tombstoned read), `ALREADY_EXISTS`, `VERSION_CONFLICT`, `OP_ID_REUSED`, `LIMIT_EXCEEDED`, `BUSY` (rejected before mutation admission), `UNAVAILABLE` (write service closed before admission), or `OUTCOME_UNKNOWN` (an admitted mutation may survive). A disconnected caller with an outstanding mutation will treat its outcome as unknown.

Startup configuration will supply positive finite caps for frame and response bytes, connections, queued work by count and bytes, queue/request and partial-frame timeouts, outbound bytes, identifier/key length, JSON depth, patch count, checkpoint count, item bytes, session bytes and encoded GET size, blob chunk bytes, WAL record and segment bytes, K, retry horizon, blob inline threshold, cache quotas and hint TTL. Startup will reject inconsistent limits. A maximum-sized accepted record will fit an empty segment, every allowed blob slice will fit its encoded response, and admitting state will require its GET projection to fit the response cap. The gateway will check lengths before allocation, enforce cumulative queue budgets and disconnect stalled consumers. Reopening an existing store will require its persisted format and replay-affecting settings, including K and the retry horizon. INV-7 will exercise boundaries and malformed input.

### WAL format v1

On-disk integers will be unsigned little-endian. UUID and operation ID fields will be opaque bytes. Operation IDs on the wire will be 32 lowercase hex digits representing 16 bytes. No native structs or padding will be serialized. Each file will begin with the following segment header, followed by zero or more records. Sequence numbers will start at 1 and increase by one. Epoch will start at 1 and will increase on fenced promotion. Sequence, epoch and segment headers will bind replay to the store and position.

| Object | Byte offset | Size | Field |
|---|---:|---:|---|
| Segment header | 0 | 8 | ASCII `VESTAWAL` |
| | 8 | 2 | Format version 1 |
| | 10 | 2 | Header length 48 |
| | 12 | 16 | Store UUID |
| | 28 | 8 | First sequence |
| | 36 | 8 | Segment epoch |
| | 44 | 4 | CRC32C of bytes 0–43 |
| Record | 0 | 4 | ASCII `VREC` |
| | 4 | 2 | Format version 1 |
| | 6 | 2 | Kind 1 (session mutation) |
| | 8 | 4 | Total size in bytes, including trailing CRC |
| | 12 | 8 | Epoch, equal to segment epoch |
| | 20 | 8 | Sequence |
| | 28 | 16 | Operation ID |
| | 44 | 4 | Header CRC32C of bytes 0–43 |
| | 48 | P | UTF-8 JSON mutation, P = total size minus 52 |
| | 48 + P | 4 | CRC32C of bytes 0 through 47 + P |

CRC32C will use the Castagnoli polynomial with reflected processing, all-ones initial state and all-ones final XOR. The record payload will contain tenant, session, mutation kind, pre-version, post-version, server timestamp, normalized changes, and SHA-256 of the exact wire JSON bytes. Changes will carry inline values or tenant-local digest and length references. The operation ID, version, sequence and fingerprint will reconstruct the success response and retry entry. Replay will validate both codec and transition semantics. A complete verified record will be the commit unit. A batch will be a sync unit and may recover as a prefix of complete records. No transaction will span records. INV-8 and INV-9 will check the format and replay rules.

Segment names will be `<first-sequence>.wal` in canonical decimal, sorted numerically. Segments will rotate before a record would exceed the cap, on epoch changes, and at snapshot cuts. An empty active segment at the required boundary will be reused if its epoch matches. A record will never cross a segment boundary. Creation will be write a fresh temporary header → fsync file → rename to the final name → fsync WAL directory. Appends will begin after that barrier. Rotation will finish syncing and publishing the old segment before creating its successor. A published successor will imply that all preceding segments are sealed.

### Commit path and threading (B1, B2, B13)

1. Asio threads will handle network I/O, framing and bounded handoff. Storage read workers will take a committed generation view under a short publication lock and pin the referenced data through response construction. Disk I/O will take place after releasing that lock.
2. One WAL writer will consume mutation work. Under the session's striped lock it will check the retry table before CAS, then validate and stage the next immutable version against the batch's private view. The staged view will include previous accepted writes in the batch. The writer will release the stripe before disk I/O. Pending duplicates with the same fingerprint will share the original result and publication barrier. Checks whose result depends on an unpublished predecessor will wait for that barrier, or return unknown if the barrier fails.
3. The writer will reserve blob digests against GC before lookup. It will write each new blob to a temporary file in its final directory, fsync the file, rename to the final name and fsync that directory before WAL append. A new directory will be made durable by syncing its parent before publishing children. Existing blobs will be eligible for reuse after verification of their durable installation and length.
4. The writer will finish batch collection at the configured count N or time budget (roughly 1 ms by default per B1), whichever comes first. It may stop earlier for byte caps or segment rotation. The time budget will bound collection, independently of I/O latency. The writer will prepare the publication state and assign consecutive sequences, then append encoded records in order using checked write loops. After the last append it will fsync the active WAL file once for the batch. The segment's creation barrier will already have completed.
5. After successful sync, the writer will publish the new committed view, including versions and retry entries, under the publication lock in WAL order. A batch root swap will expose all its records together, with increasing sequence as the order inside the swap. The swap will be the linearization point. The writer will release staging pins after the published roots take ownership. It will post v1 success to Asio only after publication. v1.1 will apply its acknowledgment policy below.
6. A persistence failure will stop new mutations, prevent publication of the failed batch and complete affected admitted requests as unknown where possible. Recovery will resolve surviving outcomes. The writer will never continue appending after an uncertain write or sync.

The core builder (Claude Sonnet, high effort) will write the WAL codec, commit/sync ordering and recovery; the lead reviews every diff and the owner does a walkthrough after merge. The test harness will inject failures through Vesta's `File`/`Fs` interface, including loss of file bytes and directory updates that were unsynced. LazyFS runs will supplement that model on Linux. Process-kill tests will check restart behavior. Interfaces will freeze after the single-node commit path works. INV-1 through INV-4 will gate the storage path.

### Snapshot and recovery

1. At a writer barrier after publication of S, the snapshot worker will pin an immutable metadata root and the writer will establish a WAL boundary at S+1. The worker will serialize outside the publication lock. The snapshot body will contain only metadata, including store UUID, cut S, the epoch of the WAL boundary after S, replay settings, live versions, checkpoint bindings, tombstones, blob references and retained operation results. Snapshots will contain inline metadata values and references to external immutable payloads.
2. The snapshot envelope will be ASCII `VESTASNP`, u16 version 1, u64 body length, body as UTF-8 JSON, and a u32 CRC32C over the preceding bytes. Scalars and byte encodings in the body will follow client JSON conventions. The worker will stream bounded entries to `snapshot.tmp`, fsync it, atomically rename over `snapshot`, and fsync the snapshot directory. One snapshot publisher will serialize replacement. The old snapshot's blob roots and WAL dependencies will remain pinned until this barrier completes.
3. After the barrier, the writer may unlink sealed segments covered by S, subject to replication retention. It will fsync the WAL directory after unlinking. A durable store manifest will identify the store, generation and replay settings. Initial directory and file publication will fsync each file and each parent directory carrying a new entry, before readiness.
4. Startup will take an exclusive store lock and validate the manifest, snapshot and relevant WAL before opening the listener. With no snapshot, replay will start at 1; otherwise it will start at S+1. An initialized store will require at least the durable active segment at or after that start. A missing manifest in a nonempty store will fail startup. Files starting at or below S will be obsolete because snapshots cut only at segment boundaries. The final snapshot filename will be authoritative. Invalid final metadata, missing required segments, unexpected epochs, sequence gaps and semantic or checksum errors will stop startup. Temporary files will be ignored and cleaned only once authoritative state validates.
5. From the first required segment, recovery will validate file headers and contiguous records, reapply mutations, rebuild the version and retry indexes, and verify lengths and hashes of external blob refs needed by the snapshot and replay. A short record header at physical EOF, or an intact, valid fixed header whose declared body or trailer runs past EOF, will qualify as a torn tail **only in the final active segment**, starting at an otherwise valid record boundary. A full header that fails validation, a complete record with a bad CRC or payload, damage in a sealed segment, and a short segment header will be corruption. The torn-tail rule assumes append interruption; externally truncating the final file to such a boundary can produce the same evidence.
6. Recovery will truncate a tolerated suffix to the last verified boundary and fsync the repaired WAL before serving. It will also fsync any accepted active WAL and the relevant directories before serving, so surviving data from an interrupted sync will become durable. Recovery will publish the rebuilt index only after these checks and repairs. INV-8 through INV-10 will verify the cut, repair and fail-closed behavior.

### Blob store and GC

Blob files will contain raw immutable bytes under a store-generated tenant directory and canonical SHA-256 hex name. The server will compute digests with the established SHA-256 API and use digest identity for deduplication within a tenant (B8). Metadata will hold the digest and exact length. Digest verification will cover newly received bytes and recovery. Large values crossing the configured inline threshold will become blob references. GET_BLOB will authorize and resolve the reference through the authenticated tenant's retained session version, and pin it before releasing the view.

A background collector will mark from live retained versions, checkpoint versions, the durable snapshot, replayable WAL, retained replication history and in-flight reads, commits and snapshot builds or transfers. Sweep will delete only an unmarked blob whose age exceeds the oldest in-flight commit boundary plus the configured grace. For an explicit testable clock rule, the blob's eligibility timestamp plus grace must precede both the sweep time and the oldest in-flight commit start, using sweep time when no commit is in flight. An eligibility timestamp will be its first observation in the current process on a monotonic clock. Restart will conservatively restart the grace period. One GC gate will serialize staging reservations, root handoffs and sweep's final reachability check plus unlink. Durable roots will be dropped only after the corresponding metadata barrier. Sweep will fsync affected blob directories after unlink. INV-11 will check reachability and dedup races.

### Idempotency, authentication and tenancy

The retry key will be `(tenant_id, operation_id)`. The original result will be returned for a matching fingerprint before session lookup or CAS. The SDK will retry with identical request JSON bytes and may choose a different frame request ID. A differing fingerprint for a retained ID will return `OP_ID_REUSED`. Only successful mutations will enter the table. Entries will be kept for the configured last R committed WAL records across the store; each entry will remain eligible through sequence `entry_sequence + R - 1`. Replay and snapshots will enforce the same window. After expiry, a retry will undergo ordinary CAS, and callers will reconcile against state before resubmitting. INV-5 will cover crash, concurrency and expiry.

AUTH will bind the socket to the configured tenant via a per-tenant pre-shared token checked with an established constant-time comparison API. All storage lookups, retry keys, checkpoint resolution, blob reads, statistics and tenant cache charging will derive the tenant from the socket. The client listener will bind to loopback by default and use the local/private Docker deployment boundary. Replication will use a separate configured peer credential and private listener. Logs will omit credentials. INV-12 will test tenant isolation and cache behavior.

### v1.1 replication (B5–B7, B12)

- The primary will be the sole client-serving node. It will send records only after WAL sync and local publication (B5). Async mode will acknowledge clients after local publication. Sync mode will acknowledge a mutation or its retained retry only when the follower has durably acknowledged a prefix covering it in the active epoch. Local reads may observe a published mutation while its client waits for that replication barrier. Sync mode will bound pending waits and apply backpressure when replication stalls. An expired admitted wait will return unknown. Async promotion may lose the old primary's unreplicated suffix.
- The peer channel will use the same length framing and resource limits, with a separate peer message namespace. Each message will carry store UUID and current stream epoch (B6). HELLO will authenticate the peer and exchange epoch, generation base and durable frontier. RECORD will carry sequence and base64-encoded original WAL record bytes. BLOB will carry digest, tenant, total length, offset and bounded bytes. ACK will carry the cumulative durable sequence. NEED_SNAPSHOT will identify the earliest available sequence. SNAP_BEGIN, SNAP_CHUNK and SNAP_END will carry the cut, total length and ordered byte offsets as applicable and stream the snapshot envelope. The snapshot bytes will carry the cut epoch. Record bytes will retain their original WAL epoch. The peer codec will reject wrong store IDs, stream epochs, noncontiguous offsets and bounds violations.
- A follower will persist the source epoch with its generation manifest. HELLO will report the installed cut, durable frontier and SHA-256 of the original record at that frontier, or the installed snapshot envelope digest if the frontier equals the cut. The primary will resume at the next sequence only after matching that proof against its own retained record or snapshot, and only if the needed suffix remains available. An empty follower will start with snapshot installation, including at cut 0. A follower will stage partial blobs away from final names and verify full length and digest. It will fsync each file, rename and fsync its directory before appending a referencing record (B7). It will apply the WAL codec, sequence, epoch and mutation checks, use the same segment creation and batch sync barriers, publish the index, then ACK. A repeated record in the active receive history will be acknowledged only after matching its durable bytes. An unprovable replay or divergent prefix will require generation replacement. Lower stream epochs and records from unauthorized peers will be rejected.
- The primary will configure a byte cap for WAL history retained solely for follower catch-up (B12). It will prune covered whole segments with oldest-first retention bounded by the cap, regardless of follower lag. WAL needed for local crash recovery will remain protected; snapshot progress will be requested under pressure, and stalled local reclamation will backpressure mutation admission. A follower behind the retained range will bootstrap from a pinned durable snapshot and all its referenced blobs, then receive WAL after the cut. The sender will transmit the snapshot envelope followed by its referenced blobs and SNAP_END. It will wait for the installation ACK before resuming RECORD frames. If that tail falls out of range before installation and catch-up, the primary will cancel the transfer, release its pins and restart from a newer durable cut.
- The follower will install snapshot catch-up into a fresh local generation, with complete verified blob files durable before publishing the generation. It will fsync the snapshot, initial segment and generation directory, fsync the parent carrying the generation entry, then write and fsync a temporary manifest, atomically rename it over the authoritative manifest and fsync its parent directory. It will ACK the cut only after the manifest barrier. Previous generation roots will remain pinned through the barrier. Recovery will select the generation named by the manifest, and replay will begin at cut+1. INV-13 through INV-15 will exercise transport, install and restart.
- Promotion will require the operator to stop and fence the old primary from client traffic and from write access to its store before enabling the new primary. The operator will advance the epoch beyond both nodes' last assigned epoch and activate only the fenced survivor. The promotion command will persist the new epoch, role and cut at the survivor's durable frontier using atomic manifest replacement and parent fsync before accepting traffic. It will first create and sync the new-epoch WAL boundary at cut+1. If a prior-epoch segment there is empty, it will atomically replace its header by the same file and directory barriers. With an old manifest, recovery will discard a staged future-epoch boundary only if its header validates, it is the empty final segment and its first sequence is exactly after the recovered frontier. Recovery will fsync that unlink and restore a manifest-epoch active segment before serving. With the new manifest, recovery will require the matching durable boundary. The manifest will preserve epoch transition cuts needed to validate replay. On promotion, the new primary will publish a snapshot at or after the promotion cut before it bootstraps any follower. A former primary will rejoin only as a follower from that history. Client retries from an abandoned history will require state reconciliation. Epochs will reject stale peer traffic; operator fencing will prevent concurrent client writers. INV-15 will test promotion and rejoin.

## 6. Cache policy
GET will return blob references. GET_BLOB will cache immutable backing payloads by tenant, session, version and digest and serve the requested slice. Historical versions will have neutral lifecycle weights. Version change, deletion and expiry will invalidate queued prefetch jobs. Revalidate the committed version before insertion.

Reserve a fixed arena per tenant. Charge allocator headers, alignment, payloads, keys, maps, heaps, ARC ghost entries and prefetch metadata. Reserve shared bookkeeping first and reject quotas whose sum exceeds remaining capacity. Evict locally until allocation succeeds; bypass admission for oversized objects. Count reserved and occupied bytes separately from whole-process RSS. INV-12 will exercise fragmentation, rehash and noisy-tenant churn.

Evict minimum H = Lbase + W × C / allocated_bytes, breaking ties by canonical key. C will equal seek latency per backing read plus bytes / calibrated bandwidth. Start frequency at one, increment on demand up to 256 and set Lbase to the tenant eviction clock on demand. Advance that clock to max(clock, victim H) on eviction. W = frequency × lifecycle multiplier. GDSF will use multiplier 1 for every session. Retention will use ×2 for RUNNING, ×4 for unexpired WAITING_TOOL, ×1 for IDLE and ×0.05 for COMPLETE. These are starting values, tuned only on separate calibration seeds and frozen before any comparison run. Grant waiting bonuses in admission order up to half the tenant quota. At expected_resume_at or the default TTL drop the bonus. Lifecycle hints will never count as demand. Verify GDSF victim order with modifiers disabled.

Prefetch will instead halve the waiting weight and schedule the last demanded blob at explicit resume time minus twice its predicted read cost. On SET_LIFECYCLE carry the last-demand locator forward only if the resulting version still references that blob. One low-priority worker will yield to queued demand and use the same quota. Count unused fills on eviction or invalidation. Fake-clock tests will check trigger, cancellation, expiry and zero foreground reads on a successful prefetch. Reads and timers will never mutate durable lifecycle.

## 7. Invariants and executable tests
Register each ID below verbatim as one CTest name. Each test will execute all scenarios on its line. INV-13 through INV-15 will enter the release suite in v1.1.

1. **INV-1 — Acknowledged durability.** Crash the `Fs` model at every append, sync, publish and reply boundary. Verify every acknowledged v1 write and its result survives, and surviving unknown writes form a valid prefix. Repeat representative cases with LazyFS.
2. **INV-2 — Publication and CAS.** Race clients at the same expected version, stall WAL sync and poll readers. Verify exactly one winner at a shared version and no pre-sync visibility. Run independent-session load under TSan.
3. **INV-3 — Dependencies precede WAL.** Trace file and directory operations on first writes and rotation. Drop unsynced directory entries in the crash model. Verify replay never accepts a durable record missing its segment or blob.
4. **INV-4 — Fail closed on I/O errors.** Inject short writes, write errors and failed file/directory sync calls. Verify checked retries for short writes, no success from a failed batch and no further appends after uncertain persistence.
5. **INV-5 — Bounded retry identity.** Race identical operation IDs, change payload bytes and retry across crash, snapshot, later versions and expiration. Verify one execution, stable success, conflict on reuse and ordinary CAS after expiry.
6. **INV-6 — Version and patch semantics.** Replay ordered patches, checkpoint bind/drop, lifecycle expiry and deletion against a reference model. Verify retention and monotonic versions at pruning boundaries.
7. **INV-7 — Wire and resource bounds.** Run binary fixtures for frames and errors, fragment reads, fuzz codecs and drive each limit at and above its boundary. Verify queue budgets, timeout behavior and bounded responses.
8. **INV-8 — Codec integrity.** Compare exact segment and record bytes with golden fixtures and a known CRC32C vector. Flip complete header, payload and trailer bytes and verify rejection. Test length and sequence overflow.
9. **INV-9 — Tail versus corruption.** Cut the last record at each byte offset and repeat in a sealed segment. Verify only allowed active-EOF cuts recover. Inject a bad full CRC, missing blob, missing segment and wrong epoch; verify startup stops.
10. **INV-10 — Snapshot cut.** Crash around rotation, file sync, rename, directory sync and WAL unlink. Verify recovery selects a consistent durable cut and replays later writes once.
11. **INV-11 — Reachability under GC.** Race dedup, commit, read, checkpoint pruning and snapshot transfer with sweep. Verify pinned and crash-reachable blobs survive, tenant files remain separate and eligible unreferenced blobs are eventually removed.
12. **INV-12 — Tenant isolation and cache budgets.** Try bad tokens and cross-tenant operations with identical IDs, digests and checkpoints. Verify all access stays tenant-scoped, stale hints expire, quotas hold with overhead, and disk reload returns the same bytes after eviction.
13. **INV-13 — Ordered replication.** Delay primary WAL sync and verify no send. Crash the follower at each blob/WAL dependency boundary, then reconnect with duplicate and gapped messages. Verify cumulative ACKs cover durable prefixes only and sync responses follow a covering ACK.
14. **INV-14 — Bounded catch-up.** Stall a follower beyond the cap, crash at every install step and resume writes during transfer. Verify cap enforcement, atomic generation choice, transfer restart when needed and final state equality.
15. **INV-15 — Fenced promotion.** Fence the old primary, interrupt promotion at each barrier, inject stale-epoch messages and rejoin from snapshot. Verify one writable node, survival of sync-acknowledged writes on promotion and possible loss of only the unreplicated async suffix.
16. **INV-16 — Ambiguous tools.** Interrupt the demo after recorded intent and before recorded result. Verify the client exposes ambiguity and uses reconciliation or tool idempotency before it records a result.

## 8. Architecture decision records

| ADR and title | Decision and reason | Rejected alternative |
|---|---|---|
| ADR-001 · Release boundary | v1 will be single node so crash correctness can gate v1.1 replication. | Two-node v1. |
| ADR-002 · State updates | Versioned patches and named checkpoints will preserve bounded recent history and explicit recovery points. | Full-session overwrite on every update. |
| ADR-003 · Client framing | Bounded length-prefixed JSON will simplify SDK interoperability and permit early admission checks. | Delimiter-only framing. |
| ADR-004 · WAL commit unit | Complete checksummed records will define recoverable mutations and batches will amortize sync. | Multi-record transactions with commit markers. |
| ADR-005 · Writer and publication | One writer and post-sync publication will give the index one durable ordering. | Concurrent writers or pre-sync visibility. |
| ADR-006 · Snapshot cut | Metadata snapshots at segment boundaries will permit whole-segment reclamation. | Full blob copies and in-place WAL truncation at checkpoints. |
| ADR-007 · Blob lifecycle | Tenant-local digest identity and pinned mark-sweep will handle dedup and transient readers together. | Global dedup and eager reference-count deletion. |
| ADR-008 · Durable retry window | WAL-sequence retention will keep replay deterministic and bound the table. | Infinite history or wall-clock expiry during replay. |
| ADR-009 · Local authentication | Per-tenant connect tokens will bind resource ownership to an authenticated connection. | Caller-supplied tenant IDs on ordinary requests. |
| ADR-010 · Replication order | The primary will persist first and the follower will persist blobs before records, preserving durable prefixes. | Sending before the primary WAL sync. |
| ADR-011 · Fencing and catch-up | Manual fencing with epoch advancement and snapshot fallback will bound retained history and control writer ownership. | Automatic promotion and indefinite WAL retention. |
| ADR-012 · Durability testing | Simulated loss of unsynced data plus LazyFS will test persistence ordering. | Process-kill-only durability tests. |
| ADR-013 · Cache comparison | Equal charged budgets and paired traces will isolate the value of hints. | Payload-only budgets and LRU-only comparison. |
| ADR-014 · Work allocation | Claude-only subagents, one task per worktree, serialized merges. | Mixed Codex/Antigravity fleet or a custom orchestrator. |

## 9. Test strategy and CI
Use CMake/Ninja presets debug, asan (with UBSan), tsan, fuzz and release. For each candidate run formatting, clang-tidy, configure/build/test debug, asan and tsan separately, and exercise the Python SDK against the candidate server. Check release inventory with ctest -N. Select targeted cases by exact name with --no-tests=error. Fail on sanitizer reports, missing required tests, unexpected exits or oracle differences. Use free CI within quota and identical scripts locally otherwise.

Model volatile and durable inode bytes separately from directory entries. Inject cuts at write, sync, rename, publication and reply. Drop unsynced writes, retain prefixes and inject full-record corruption as distinct cases. Compare recovered sessions, sequence and retry results with an independent acknowledged-plus-in-flight prefix oracle. A test-only omitted sync must lose an acknowledged change in a targeted fixture. Inject short writes and ENOSPC. Only src/fs/posix_fs.cpp will issue persistence syscalls.

Nightly and pre-release, exercise LazyFS cache loss on an ext4-backed Linux test mount and verify the negative control before accepting the normal-build trace. Archive config, seed and oracle output. A skipped mount will leave the release gate open. Run protocol and WAL libFuzzer campaigns under ASan/UBSan, archive iteration counts and minimized failures, and repeat TCP CAS, GC/read races and snapshot restarts under TSan. Kill the demo caller after the external ledger changes but before result commit; reconcile on restart. Separately drop a committed result's reply and retry identical bytes.

## 10. Simulation and benchmark (proposal-grade, not a research study)
Goal: show people a convincing, reproducible demonstration of the problem and the proposed fix. Everything that can run on real tools does; only the slow storage tier and the agent workload are simulated, and the README says so.

| Part | Real or simulated | Tool |
|---|---|---|
| Server, WAL, fsync, recovery, blobs | Real | `vestad` on WSL2 ext4 |
| Crash and lost unsynced writes | Real fault injection | `Fs` crash model + LazyFS |
| Process kill and restart | Real | `docker compose kill` / `kill -9` |
| Agent traffic | Simulated, deterministic | `scripts/bench/tracegen.py --seed N` |
| Slow cold tier (object storage) | Simulated | `DelayedFs`: 20 or 50 ms per read + bytes / 150 MiB/s |
| Metrics and dashboard | Real | Prometheus + Grafana |
| Fuzzing, sanitizers | Real | libFuzzer, ASan/UBSan, TSan |

### Simulation scenarios (each one is a demo you can run live)
| # | Scenario | What it shows | Command (to be created) |
|---|---|---|---|
| S1 | Crash in the middle of a commit batch | Every acknowledged write survives; unacknowledged ones are a clean prefix | `scripts/demo/crash_commit.sh` |
| S2 | Torn last record vs flipped byte in the middle | Tail is repaired, real corruption stops startup | `scripts/demo/corruption.sh` |
| S3 | Tool-wait eviction storm: 1,000 sessions, 30% waiting on a tool, cache at 25% of working set | LRU evicts waiting sessions; lifecycle retention / prefetch avoid the reload stall | `scripts/bench/run.sh --scenario toolwait` |
| S4 | Noisy tenant marks every session WAITING_TOOL | Per-tenant quota protects the other tenant | `scripts/bench/run.sh --scenario noisy` |
| S5 | Agent crashes after the tool ran but before the result was saved | The demo flags the ambiguous step and reconciles instead of re-running | `scripts/demo/ambiguous_tool.py` |
| S6 | Retry after a lost reply | Same operation ID returns the original result, no double write | `scripts/demo/retry.py` |
| S7 (v1.1) | Follower paused, then primary killed and follower promoted | Sync mode keeps acknowledged writes; async mode can lose the unreplicated tail | `scripts/demo/failover.sh` |

### Cache comparison (simplified)
- Policies: LRU, GDSF, ARC, lifecycle retention, lifecycle prefetch, all at the same charged memory budget.
- Sizing for this laptop: give WSL2 20 GB in `%UserProfile%\.wslconfig` (`memory=20GB`, `processors=20`); the simulated working set is 4 GiB (1,000 sessions, mixed 4 KiB–8 MiB payloads), so budgets are about 0.4 / 1 / 2 GiB and everything fits in RAM and the ext4 disk with room to spare.
- Grid: budgets 10% / 25% / 50% of working set × cold tier 20 ms / 50 ms × 3 seeds. One headline cell: S3 at 25%, 50 ms.
- Metrics: hit rate, byte hit rate, resume stall p50/p95/p99, wasted prefetch bytes, throughput, RSS.
- Output: `benchmarks/results/<sha>/raw.csv`, `summary.md`, and one chart per metric (`scripts/bench/plot.py`, matplotlib).
- Honesty rules: publish the hardware and commit SHA, show every cell including ones where GDSF or LRU wins, and label the cold tier "simulated".
- Belady (perfect-knowledge) bound: optional, offline, uniform-size only.

## 11. Agent build system (Claude only)
No Codex or Antigravity workers. Claude Code runs the whole build in Herdr: one Opus lead and Sonnet/Haiku subagents, each in its own git worktree.

### Roles
| Role | Model | Owns | Checked by |
|---|---|---|---|
| Lead / integrator | Claude Opus (main session) | DAG, task files, interfaces, merges, final review of every core diff | Owner signs off on ADRs |
| Core builder | Claude Sonnet, high effort | `src/fs`, `src/wal`, `src/storage` (commit, recovery, snapshot, blobs, GC) | Lead + separate Sonnet reviewer |
| Service builder | Claude Sonnet, medium | `src/session`, `src/net`, `src/cache`, `src/metrics`, `apps/` | Sonnet reviewer |
| Harness builder | Claude Sonnet, medium | `tests/crash`, `tests/fuzz`, `scripts/bench`, `scripts/demo`, LazyFS driver | Lead |
| Tooling builder | Claude Haiku / Sonnet low | `sdk/python`, Docker, Compose, Grafana, CI, README drafts | Sonnet reviewer |
| Reviewer | Claude Sonnet, high (fresh context) | Never the author; runs `test_commands` itself | Lead |
| Owner (you) | — | ADR approval, running the demos, a 30-minute walkthrough of each core module after merge, public claims | Evidence checklist (section 14) |

Max 4 builders at once. The core builder starts first because everything depends on the `Fs` and WAL interfaces.

### Task contract
```yaml
id: T-014
title: "Byte-bounded LRU and GDSF cache"
objective: "Enforce real memory cap (incl. map/node overhead) and per-tenant quotas."
owner: claude-sonnet-service-1
reviewer: claude-sonnet-reviewer
model: sonnet
effort: medium
requires: [T-008, T-010]
allowed_paths: [src/cache/, include/vesta/cache/, tests/unit/cache/, tasks/active/T-014.yaml]
forbidden_paths: [src/fs/, src/wal/, src/storage/]
invariants: [INV-12]
acceptance:
  - "Unit tests verify LRU and GDSF eviction order under equal byte budget"
  - "Allocator/map overhead included in byte accounting"
  - "TSan concurrent read/evict test passes"
test_commands:
  - "ctest --preset debug -R ^INV-12$ --no-tests=error --output-on-failure"
  - "ctest --preset tsan -R ^INV-12$ --no-tests=error --output-on-failure"
retry_budget: 2
status: READY   # READY | LEASED | IMPLEMENTED | REVIEW | VERIFIED | MERGED | BLOCKED | FAILED
worktree: "../vesta-T-014"
commit_sha: ""
evidence_log: ""
```

### States, review and merge gate
- States: `READY → LEASED → IMPLEMENTED → REVIEW → VERIFIED → MERGED`; `BLOCKED`/`FAILED` keep evidence. Two repair cycles, then the lead takes over or escalates to the owner. No agent edits its own `acceptance` or `invariants`.
- Reviewer is a different subagent with fresh context. Review evidence goes in `tasks/done/T-NNN.yaml`.
- Merge gate (one merge at a time onto `main`): diff stays inside `allowed_paths`; `scripts/verify/ci.sh` passes on the candidate merge commit (debug, ASan+UBSan, TSan, clang-tidy with zero new warnings); reviewer ran `test_commands`; post-merge smoke test; revert on regression.
- Owner approval needed for: ADR or invariant changes, header changes after the interface freeze, WAL format or sync ordering, new dependencies, credentials, destructive git/volume commands, public posts.
- Git: no AI attribution trailers in commits or PRs.

### Prompts
**Lead (Opus):**
> You are the Vesta lead. Read `AGENTS.md`, `docs/spec.md`, `docs/invariants.md`, `docs/adr/`. Keep a small-task DAG in `tasks/backlog/` with disjoint `allowed_paths`. Dispatch at most 4 Claude subagents, each in its own worktree, using the model and effort in the task file. Start the core builder first. Review every `src/fs`, `src/wal`, `src/storage` diff yourself. Merge one branch at a time through the gate. Escalate ADR, invariant, format or credential changes to the owner.

**Builder (Sonnet/Haiku):**
> Do only your task file in `tasks/active/`, inside your worktree. Read `AGENTS.md` and `docs/invariants.md` first. Edit only `allowed_paths`. Write the tests named in the task, run every `test_commands` entry, commit on your branch, and record exact outputs, `commit_sha` and risks in the task file. Never merge, never weaken acceptance, never claim a check you did not run.

**Reviewer (Sonnet, fresh context):**
> Audit the branch diff against `allowed_paths`, `invariants`, `acceptance`. Check races, lifetimes, bounds, crash and fsync ordering, idempotency, error paths, auth and quotas. Run `test_commands` yourself. Return blocking findings with `file:line`, or set `status: VERIFIED` with your own command output.

## 12. Build sprint plan (hours, not weeks)
Target: v1 in one long day of agent time (about 10–14 hours wall clock), v1.1 replication in a second session (about 4–6 hours). These are estimates; the gates decide, not the clock. If a gate fails, fix it before moving on.

| Phase | Hours (est.) | Parallel work | Exit gate (must pass) |
|---|---|---|---|
| P0 Setup | 0:00–0:45 | Lead: repo, `AGENTS.md`, presets, CI script, ADRs 001–014, headers for `Fs`/WAL/storage/cache. Tooling: Dockerfile, Compose skeleton. | `cmake --preset debug` builds; `ctest -N` lists INV-1…INV-12 as placeholders; `df -T .` = ext4 |
| P1 Foundations | 0:45–3:00 | Core: `Fs` (POSIX + crash model), WAL codec, CRC32C. Service: framing, JSON parser, AUTH. Harness: crash oracle, negative control. Tooling: Python SDK skeleton. | INV-7, INV-8 pass; negative control (sync removed) fails as expected |
| P2 Durable commit | 3:00–5:30 | Core: group commit, CAS, publication, retry table. Service: CREATE/COMMIT/GET/SET_LIFECYCLE. Harness: crash cuts at append/sync/publish/reply. | INV-1, 2, 4, 5, 6 pass; TSan clean. **Interface freeze.** |
| P3 Recovery and blobs | 5:30–8:00 | Core: blobs, snapshot, recovery, GC. Harness: directory-loss cases, LazyFS driver, torn-tail fuzz. Service: GET_BLOB, metrics. | INV-1…INV-11 pass; LazyFS run archived |
| P4 Cache and simulation | 8:00–10:30 | Service: LRU, GDSF, ARC, retention, prefetch, quotas. Harness: tracegen, DelayedFs, bench runner, plots. Tooling: Grafana dashboard. | INV-12 passes; S3 and S4 produce CSV + charts |
| P5 Demo and polish | 10:30–13:00 | Harness: S1, S2, S5, S6 scripts. Tooling: README, asciinema recording, CI green, LICENSE. Lead: final review, tag v1. | INV-16 passes; all v1 scenarios run from a clean clone with one command |
| P6 v1.1 (second session) | +4–6 h | Peer stream, sync/async ACK, retention cap, snapshot catch-up, fencing, S7. | INV-13…INV-15 pass on two volumes |

Critical path: `Fs` + WAL codec → durable commit → interface freeze → recovery/blobs → cache simulation → demo. If time runs short, cut in this order: Grafana styling, ARC, prefetch variant, Belady bound, then v1.1. Never cut crash tests.

### After the sprint (owner study)
- Do one walkthrough per core module: Opus explains the diff, then you re-derive the commit path and recovery on paper.
- Re-run S1–S6 yourself until you can explain every line of output.
- Months 2–6, optional: perf and flamegraphs, soak and fuzz runs, `io_uring`, a 3-node Raft prototype.

## 13. Deployment and dashboards
Build vestad in a multi-stage Ubuntu 24.04 image; pin the digest during setup. Run as an unprivileged UID. Compose will mount a named volume backed by native Linux storage, set a memory limit and publish client ports on 127.0.0.1. Inside containers bind listeners on the private Compose network. Load tenant tokens from a local read-only secret file. Keep scrape and readiness endpoints on the management listener.

Run `docker compose up -d --build vesta`; verify readiness, authenticated create/commit/get and persistence after container replacement using the same volume. Run destructive drills under a separate Compose project on disposable volumes. The monitoring profile will scrape vesta:9100/metrics and provision Grafana panels for commit latency, fsync batches, queue pressure, recovery time, cache occupancy/quota, reload stall and wasted prefetch. Use bounded labels and omit credentials, session IDs and payloads. Drive a known workload and verify each relevant counter changes. The v1.1 replication profile will use separate volumes and a private peer credential; pause the follower to demonstrate lag and the last durable ACK.

## 14. Portfolio evidence checklist and interview preparation

| Claim | Evidence required before publication |
|---|---|
| Owner understands the durable path | Walkthrough notes, WAL fixture and sync/publish trace from one SHA; owner can redraw the commit path unaided. |
| Acknowledged commits survive modeled loss | Oracle report with seed and cut, failing negative control and LazyFS run. |
| CAS and retries preserve identity | Transcript of shared expected version, winning sequence, conflict and retry after restart. |
| Checkpoints and blobs survive pruning | Snapshot/GC listing and verified GET_BLOB bytes. |
| Paused workflow can resume safely | Recording of intent, tool ledger, interruption, reconciliation and single recorded result. |
| Cache results respect tenant budgets | Dashboard screenshot, allocation trace, policy plots and raw CSVs including losses. |
| Reproducible local build | Clean-checkout commands, health output, CI SHA, presets and license. |
| Replicated durability in v1.1 | After sign-off, promotion transcript with both frontiers and sync versus async outcomes. |

I will trace one acknowledged write through directory sync, WAL sync and publication. I will explain how recovery will distinguish an incomplete tail from corruption, why a retry will check identity before CAS, and when a tool outcome will remain unknown. I will use paired traces to explain the cost of unused prefetches.

## 15. LinkedIn plan
### What works (from guides we could open; LinkedIn posts themselves are login-walled)

1. **Concrete first line, not a launch headline.** Open with a specific problem, admission or number. Examples from the Slategit guide: "Our staging deploys kept timing out. I blamed the CI config for two days." Why it works: a phone reader stops for a specific story, not "excited to announce". Source: https://slategit.com/blog/building-in-public-on-linkedin-for-engineers (opened)
2. **Short posts, under about 150 words.** The same guide says most posts should run under 150 words, with white space between lines. Why: the phone screen is the real format. Source: same URL (opened)
3. **"We built the wrong thing" posts.** Taplio's example hook is "We built the wrong feature for six weeks." Failures and decisions get more replies than wins. Why: it shows judgement, which is what recruiters and engineers look for. Source: https://taplio.com/blog/building-in-public (opened)
4. **One idea per post, with a clear next step.** Split a two-point draft into two posts. End with one question you want answered, not "Agree?". Why: one question gets replies; generic closers read as bait. Source: Taplio (opened); Slategit on engagement-bait closers (opened)
5. **Image of the work, not a link-only post.** Progress posts get one screenshot or code snippet. Metric posts put the key figure in the first lines. Why: the reader sees the thing before clicking. Source: Taplio format list and Slategit "one screenshot or code snippet" (opened)
6. **Steady cadence, batched.** Two posts a week, or one if that is too much. Batch the writing in about 30 minutes, post Tuesday and Thursday mornings, and reply to every comment in the first ten minutes. Why: reach follows early replies. Source: Slategit (opened)
7. **Link the repo in the post, and make the repo match the story.** Slategit says to link the repo or live demo in the post itself, so a reader who clicks can verify the claim. Why: a verifiable claim gets trust from engineers. Source: Slategit (opened)
8. **Count conversations, not views.** Slategit: "200 views with one recruiter message beats 2,000 views with none." Why: this is the metric to design for. Source: Slategit (opened)

Not verified (I did not open these, so do not rely on them as facts): a real post about a C++ key-value store with WAL https://dev.to/pie-314/how-i-built-a-crash-safe-database-engine-in-c-with-write-ahead-logging-and-snapshots-jpk (opened via search snippet only, dev.to is a blog, not LinkedIn); a LinkedIn profile for a C++20 inference engine https://in.linkedin.com/in/ps662 [unverified: profile seen in search snippet, post not opened]. The Leanpub and GitHub projects (alechos/inference-engine, edge-llm-cpp) were seen in search results only [unverified].

### What to avoid

- **Overclaiming.** Do not say "production ready" or "faster than X" without your own numbers and the setup. Use "on my laptop, one workload, [X ms]". [Slategit: proof links for claims, opened]
- **Generic AI tone.** Long bullet lists with bold labels, "Excited to announce", "game changer". [Taplio "vague openings read as marketing", opened]
- **Emoji walls and hashtag stacks.** Hashtag count was not covered by any source I could open, so I give no number. Keep emoji to none or one. [No source gives a count: unverified]
- **Engagement bait.** "Agree?" or "thoughts?" closers. [Slategit, opened]
- **Launch-only posts.** A single launch post with no follow-ups. Taplio and Slategit both recommend a build log over time. [opened]
- **Leaking employer or proprietary details.** Keep work-project details out of side-project posts. [Slategit, opened]

Rules for Vesta posts:
- Two posts a week at most, under about 150 words each.
- One image per post, and the repo link in the post body.
- No numbers until measured, and no "Dynamo uses X" claims. NVIDIA is credited as inspiration only.
- Run every post through a humanizer pass before posting.

### Post 1: kickoff (can go out today)
> An AI agent calls a tool. The tool finishes. Then the server crashes before the result is saved.
>
> When the agent restarts, does it run the tool again? Charge the card twice? Send the email twice?
>
> I'm building Vesta, a small C++20 engine that stores agent state safely. Every change goes to a log on disk before the agent hears "saved", and a restart rebuilds state from that log.
>
> NVIDIA's write-up on agentic inference with Dynamo gave me a second question: while an agent waits on a tool, should its data stay in memory or be fetched back just before the tool returns? I'll test both against LRU, GDSF and ARC on the same simulated workload.
>
> I'm building it with Claude Code subagents in a short sprint, with real crash tests.
>
> Repo: [link]. If you run agents in production, how do you handle a crash mid-tool-call?

Image: the architecture diagram (client → log → index → cache → cold tier). No logos.

### Post 2: the demo (after S1–S6 have run)
> I crashed Vesta [N] times on purpose. Here's what survived.
>
> The test layer throws away every write the disk never confirmed, the way a power cut would. Then the server restarts.
>
> - Confirmed writes lost: [0] of [N]
> - Recovery time: [X ms] median
> - A half-written last record was repaired; a flipped byte in the middle stopped startup, as designed
>
> Cache test, 1,000 simulated agents, 30% waiting on tools, memory at 25% of what they need:
> - Resume stall p95: LRU [A ms], GDSF [B ms], keep-while-waiting [C ms], fetch-before-resume [D ms]
>
> What surprised me: [one sentence from the data].
>
> Every number has a script in the repo: [link]

Images: (1) Grafana during the crash drill, (2) bar chart of p95 resume stall by policy.

### Post 3: deep dive (one engineering decision)
> Why Vesta never shows you data the disk hasn't confirmed.
>
> One writer thread collects commits for up to about 1 ms, writes them to the log, calls fsync once, and only then makes the new versions visible. That swap is the exact moment a write "happens".
>
> Two things I learned:
> - Killing the process doesn't test fsync. The OS still has the data. You need a test layer that drops unsynced bytes, or LazyFS.
> - A record cut off at the very end of the log is a crash. The same damage in the middle is corruption. Treating them differently is the whole recovery design.
>
> Trade-off: each batch waits for one fsync, [X µs] on my laptop.
>
> What didn't work with AI agents: [one honest problem].
>
> Code and crash tests: [link]

Image: the 13-line log record layout and a crash-then-recover timeline.

## 16. Decisions (owner questions resolved)
| Question | Decision | Why |
|---|---|---|
| Hardware | Recorded in the status line; every benchmark run also writes `lscpu`, `free -g`, `uname -r`, `df -T` and the commit SHA into `benchmarks/results/<sha>/machine.txt` | Senior engineers trust numbers that come with their setup |
| LazyFS | **In v1.** `/dev/fuse` is present in this WSL2 kernel (checked 21 Dec 2026) | Real filesystem-level crash testing, not just a mock |
| Demo tool | A local "send payment" ledger (SQLite file in the demo folder) with an idempotency key | Everyone instantly understands "don't charge twice"; shows INV-16 and S5 clearly |
| Demo agent | A scripted Python agent by default; optional local model through llama.cpp on the RTX 4060 (small 3–8B GGUF) for the video | Still ₹0, no API calls, and it shows a real model pausing on tools |
| Docker | Docker Engine inside Ubuntu; Docker Desktop is left stopped | Volumes on native ext4, so fsync behaves like Linux |
| Disk | Keep the repo and volumes inside WSL2 (`~/vesta`), never `/mnt/c` or `/mnt/d` | NTFS mounts break fsync and rename guarantees |
| Replication in posts | Post 2 shows v1 only; replication gets its own post 4 after S7 passes | One idea per post, and v1 stays honest |
| Repo visibility | Public from day one, Apache-2.0, CI badge in the README | Recruiters and engineers can verify the work |

## 17. Presenting it to senior engineers and recruiters
**README, top to bottom** (each part links to evidence):
1. One-line pitch and a 90-second demo GIF (asciinema → GIF) of S1: crash, restart, nothing confirmed is lost.
2. "The problem" in 3 lines, with the NVIDIA inspiration link.
3. Architecture diagram and the guarantees table (what Vesta promises, and what it doesn't).
4. "Run it in 2 commands": `docker compose up -d --build` and `scripts/demo/crash_commit.sh`.
5. Results: the S3 chart and a link to the raw CSVs plus `machine.txt`. Losing cells shown.
6. "How it's tested": a table of the 16 rules, each linked to its CTest name, plus sanitizers, fuzzing and LazyFS.
7. Design decisions: links to the ADRs.
8. Known limits: no automatic failover, no exactly-once tool calls, laptop-only numbers.
9. "How this was built": Claude Code subagents wrote the code to my specs; I designed the architecture and the tests, reviewed every core change, and can walk through any line.

**GitHub hygiene that signals a real engineer:**
- Small commits with clear messages.
- Pull requests with test evidence.
- A green CI badge.
- A tagged `v1.0.0` release with notes.
- Issues for known limits.
- No secrets and no generated junk files.

**The 60-second spoken pitch:**
> "Agents call tools, and servers crash. I built Vesta, a C++20 state engine that writes every change to a log and syncs it to disk before saying 'saved', so a restart never loses a confirmed step. I tested that with a fault layer that throws away unsynced writes, plus LazyFS, not just by killing the process. The second idea came from NVIDIA's Dynamo write-up: while an agent waits on a tool, should its data stay in memory or be fetched back just before it resumes? I simulated 1,000 agents and compared that against LRU, GDSF and ARC at the same memory budget. Everything is reproducible from the repo with one command."

Use the past tense only after the matching evidence exists (section 14).

**Résumé bullet (fill in only with measured values):**
> Built Vesta, a C++20 crash-safe state engine for AI agents (WAL, group commit, snapshot recovery, content-addressed blobs); verified with 16 invariant tests, LazyFS fault injection, fuzzing and sanitizers; lifecycle-aware cache cut p95 resume stall by [X]% vs GDSF in a 1,000-agent simulation.

If the lifecycle policy doesn't win, swap the last clause for "benchmarked five cache policies at equal memory budgets." That's still a strong line.

**Interview questions to rehearse:**
- Why fsync and then publish?
- What does group commit trade away?
- How do you tell a torn tail from corruption?
- Why can't a process kill test durability?
- Why per-tenant SHA-256 dedup instead of global?
- What breaks with two primaries?
- Why not just use Postgres or Temporal?
- What did the AI agents get wrong, and how did you catch it?
