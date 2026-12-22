# Storage Engine Walkthrough

This walkthrough traces the end-to-end commit pipeline, copy-on-write index publication, idempotency retry table, crash recovery, snapshotting, and content-addressed blob garbage collection.

- **Public headers:** [`include/vesta/storage/engine.h`](../../include/vesta/storage/engine.h), [`include/vesta/storage/manifest.h`](../../include/vesta/storage/manifest.h), [`include/vesta/storage/retry_table.h`](../../include/vesta/storage/retry_table.h), [`include/vesta/storage/root.h`](../../include/vesta/storage/root.h)
- **Implementations:** [`src/storage/engine.cpp`](../../src/storage/engine.cpp), [`src/storage/queue.cpp`](../../src/storage/queue.cpp), [`src/storage/commit_pipeline.cpp`](../../src/storage/commit_pipeline.cpp), [`src/storage/index.cpp`](../../src/storage/index.cpp), [`src/storage/recovery.cpp`](../../src/storage/recovery.cpp), [`src/storage/snapshot.cpp`](../../src/storage/snapshot.cpp), [`src/storage/blob_store.cpp`](../../src/storage/blob_store.cpp), [`src/storage/gc.cpp`](../../src/storage/gc.cpp), [`src/storage/retry_table.cpp`](../../src/storage/retry_table.cpp), [`src/storage/manifest.cpp`](../../src/storage/manifest.cpp)
- **Invariants:** [`docs/testing/invariants.md`](../testing/invariants.md) (`INV-1` through `INV-11`)

---

## 1. End-to-End Mutation Lifecycle (Group Commit)

Vesta uses a **single-writer commit pipeline** paired with **immutable copy-on-write root snapshots** for lock-free/pinned reads.

```
client thread                writer thread (CommitPipeline::run)
-------------                -----------------------------------
Engine::submit()
  -> enqueue(Pending)  --->  collect() [up to batch_max_records or batch_max_us]
     (bounded by             for each item in batch:
      queue_max_items,         stage():
      queue_max_bytes)           1. retry lookup (RetryTable + staged_ops_)
                                 2. externalize large values -> BlobStore::stage()
                                 3. session::apply() against staged/published state
                                 4. encode WAL record; rotate segment if > segment_max_bytes
                                 5. writer_.append(encoded)
                                 6. index_.stage(key, next_state)
                                 7. record in staged_ops_, inserts_, held_
                             flush():
                                 8. writer_.sync()   <-- durability barrier (fdatasync)
                                 9. retries_->insert() + expire_through(last_seq - R)
                                10. index_.publish() <-- linearization point (readers see it here)
                                11. blob_->store.publish_commit()
                                12. invoke held_ completions (clients receive ACK)
```

### Key Ordering Guarantees

1. **Admission (`src/storage/queue.cpp`):** `Engine::submit` computes `mutation_bytes` and pushes onto `pending`. If the write path is closed (`!open || !pipeline->write_path_open()`), it immediately completes with `Code::kUnavailable`. If `pending.size() >= queue_max_items` or `item.bytes > queue_max_bytes - queued_bytes`, it fails immediately with `Code::kBusy`.
2. **Batch collection (`Impl::collect`):** Waits until at least one item is queued, then drains additional items up to `batch_max_records` or until `batch_max_us` elapses.
3. **Staging (`CommitPipeline::stage`):**
   - **Idempotency check:** Looks up `(tenant, op_id)` in `retries_` (published) and `staged_ops_` (earlier in the same batch).
     - Published `Hit::kSame`: returns the original `MutationResult` immediately.
     - Published `Hit::kReused` (different `request_fingerprint`): returns `Code::kOpIdReused` immediately.
     - Same-batch match: queues the result (or `kOpIdReused`) in `held_` so it is only delivered *after* the batch sync succeeds.
   - **Blob externalization (`INV-3`):** Any inline string patch with `size > blob_inline_threshold` (and `<= max_item_bytes`) is hashed with SHA-256 and durably installed via `BlobStore::stage` (`tmp` -> `write_all` -> `sync_all` -> `rename` -> `sync_dir`) *before* the referencing WAL record is encoded or appended.
   - **Apply and CAS:** Reads the current session state from `index_.find(key)` (which overlays the uncommitted batch `view_` on top of `root_->sessions`, so two mutations to the same session in one batch see each other sequentially). `session::apply` checks expected version CAS and limits.
   - **Dependent error holding (`INV-2`):** If `session::apply` fails (for example, a CAS conflict against an earlier staged mutation in the same batch), `reply_error(..., index_.touched(key))` holds the error in `held_` until after `writer_.sync()` and `index_.publish()`. If the batch sync fails instead, the earlier mutation never published, so the second caller receives `Code::kOutcomeUnknown` rather than observing a conflict against an uncommitted version.
   - **Segment rotation:** If `writer_.bytes() > kSegHeaderLen` and appending `encoded` would exceed `segment_max_bytes`, `CommitPipeline::rotate()` flushes the current batch, seals the active segment, creates and syncs the next segment, and then appends to the new segment.
4. **Sync, Publish, and Failure (`CommitPipeline::flush` / `fail`):**
   - Readers calling `Engine::get` or `Engine::get_blob` pin `index_.root()` (a `std::shared_ptr<const Root>`). Because `index_.stage` mutates only the private `view_` copy, **no reader can observe a version before `writer_.sync()` returns OK** (`INV-2`).
   - If `writer_.sync()` (or any earlier `append`, `rotate`, or `externalize`) fails, `CommitPipeline::fail()` permanently closes the write path (`open_.store(false)`), aborts the in-flight blob commit, discards `index_` staged state, and completes every held item with `Code::kOutcomeUnknown` (because bytes may have reached disk even though sync did not confirm). Any subsequent submission receives `Code::kUnavailable` (`INV-4`).
   - Only after `writer_.sync()` succeeds does `flush()` update `retries_`, expire entries older than `last_seq_ - R`, swap `index_.root_` via `index_.publish(...)`, update `BlobStore` live roots, and finally invoke all `held_` completion callbacks.

---

## 2. CAS Conflicts, Retries, and Expiry (`INV-2`, `INV-5`)

Consider two clients targeting `(tenant, session)` at version `v`:

- **Client A** (`op_id = X`, `expected_version = v`) and **Client B** (`op_id = Y`, `expected_version = v`) arrive in the same batch:
  - Client A stages first, advances the staged session to `v + 1` at `wal_seq = S`, and marks `key` as `touched_`.
  - Client B calls `session::apply` against the staged `v + 1`, gets `Code::kConflict`, and because `index_.touched(key)` is true, its error is placed in `held_`.
  - After `writer_.sync()` and `index_.publish()`, Client A receives `{version = v + 1, wal_seq = S}` and Client B receives `kConflict` (carrying the latest version).
- **Client C** retries with `op_id = X` and the same `request_fingerprint`:
  - If in the same batch: hits `staged_ops_`, joins `held_`, receives `{v + 1, S}` after sync.
  - If in a later batch within the retry horizon `R`: hits `retries_->lookup` (`Hit::kSame`), immediately receives `{v + 1, S}` without writing a new WAL record.
  - If `op_id = X` is reused with a *different* `request_fingerprint` within the horizon: hits `Hit::kReused` and returns `Code::kOpIdReused`.
- **Expiry (`entry_seq + R - 1`):**
  - After publishing `last_seq`, `CommitPipeline::flush` calls `retries_->expire_through(last_seq - R)` (when `last_seq >= R`). Thus an entry recorded at `entry_seq` remains live while `last_seq <= entry_seq + R - 1` and is evicted once `last_seq >= entry_seq + R`.
  - The same rule is enforced during snapshot serialization (`retry_retained(entry_seq, cut_seq, horizon)` in `src/storage/snapshot.cpp`) and startup recovery (`built.retries.expire_through(last - horizon)` in `src/storage/recovery.cpp`).

---

## 3. Startup and Crash Recovery (`recover_store`)

When `Engine::open` finds an existing `MANIFEST`, it runs `recover_store` in [`src/storage/recovery.cpp`](../../src/storage/recovery.cpp):

1. **Exclusive store lock:** `fs.lock_exclusive("<dir>/LOCK")` prevents two `vestad` processes from opening the same store directory.
2. **Manifest load & settings check:** Loads `MANIFEST`, verifies its trailing CRC32C and strict JSON schema, and checks that `keep_versions (K)`, `retry_horizon (R)`, `segment_max_bytes`, `max_record_bytes`, and `blob_inline_threshold` match the configured `RecoveryOptions`.
3. **Optional snapshot load (`INV-10`):** If `<dir>/snapshot` exists:
   - Reads the full file and verifies the `VESTASNP` v1 envelope (`8B magic + 2B version + 8B payload_len + JSON body + 4B CRC32C`).
   - Verifies `store_uuid`, `epoch`, and `replay_settings` match `MANIFEST`.
   - Loads `sessions`, `tombstones`, and `retries`, and sets `cut = cut_seq`.
4. **WAL replay from `cut + 1`:** Calls `wal::for_each_record(fs, wal_dir, cut + 1, manifest.epoch, manifest.uuid, max_record_bytes, replay_record)`.
   - Each record's JSON payload is decoded, cross-checked against `header.seq` and `header.op_id`, re-applied via `session::apply` and `session::prune(..., K)`, and inserted into `built.retries`.
5. **Torn-tail repair (`INV-9`):** If `replay->torn_tail` is true on the final active segment, opens `active_path` `kReadWrite`, calls `truncate(replay->truncate_at)`, `sync_data()`, and `sync_dir(wal_dir)`.
6. **Blob integrity check:** `verify_blobs` checks that every `BlobRef` referenced by any live session version exists under `blobs/<tenant_id>/<xx>/<sha256>` with matching file size.
7. **Post-recovery durability barrier & cleanup (`INV-1`):**
   - Re-syncs the active WAL segment (`sync_data()`), `sync_dir(wal_dir)`, and `sync_dir(dir)` so that any previously-unsynced complete WAL records that survived the crash are guaranteed durable before recovery completes.
   - Removes leftover `*.tmp` files in `dir` and `wal_dir` and syncs the directory if any were unlinked.
8. **Publish recovered root:** Expires retry entries outside `[last - R + 1, last]`, constructs the immutable `Root`, and hands `RecoveredStore` to `CommitPipeline::resume`, which resumes `SegmentWriter` at `(active_path, active_end, last + 1)` and initializes `BlobStore`.

---

## 4. Blob Storage and Mark-and-Sweep GC (`INV-3`, `INV-11`)

[`src/storage/blob_store.cpp`](../../src/storage/blob_store.cpp) and [`src/storage/gc.cpp`](../../src/storage/gc.cpp) manage immutable payloads larger than `blob_inline_threshold`.

### Content-Addressed Layout

Blobs are stored per tenant at:

```
<dir>/blobs/<tenant_dir_index>/<first_2_hex_chars>/<64_char_sha256_hex>
```

- Tenant names never appear directly in filesystem paths; `BlobStore::tenant_dir` maps each tenant string to a stable numeric index in `MANIFEST` (publishing `MANIFEST` atomically when a new tenant first writes a blob).
- `BlobStore::install` deduplicates within the tenant: if the target digest file already exists with matching size, it syncs the parent directory and reuses it; otherwise it writes `<digest>.tmp`, calls `sync_all()`, renames to `<digest>`, and calls `sync_dir()`.
- `BlobStore::read` pins the `(tenant, digest)` under `gate_` via an RAII `Unpin` guard before opening the file, verifies file size, reads all bytes, and recomputes SHA-256 on every read (`Code::kCorruption` on mismatch).

### GC Root Sets and Grace Window (`BlobStore::sweep`)

All root mutations and sweeps serialize under `gate_`. Before unlinking any file, `sweep()` computes the union of five root sets:

1. `live_`: all blobs referenced by the currently published `Root` (updated on `publish_commit`).
2. `snapshot_`: all blobs referenced by the latest durable snapshot (updated on `publish_snapshot`).
3. `segments_`: blobs referenced by every un-reclaimed WAL segment (populated on `publish_commit`, pruned for segments `<= covered_segment` on `publish_snapshot`).
4. `pins_`: blobs pinned by concurrent `BlobStore::read` / `Engine::get_blob` calls.
5. `commits_`: blobs staged by in-flight commits not yet published or aborted.

Additionally, `sweep()` computes `cutoff = min(now, min(commit.start for commit in commits_))`. A blob (or `.tmp` file) is unlinked only if it is unmarked **and** `first_seen_[path] < cutoff` **and** `cutoff - first_seen_[path] > grace_`. Each unlink is followed by `sync_dir()`.

---

## 5. Architecture Q&A

- **Why `fsync` before publishing to the in-memory index?**
  If a mutation were published to `index_` before `writer_.sync()` returned, a concurrent `GET` could read and act on a version that vanishes on power loss, violating linearizability (`INV-2`). Syncing first ensures every externally visible state is already durable.
- **What does group commit trade away?**
  Single-request latency under low concurrency (up to `batch_max_us` waiting for peers when `batch_max_us > 0`, though the first queued item starts the timer immediately) in exchange for amortizing one `fdatasync` across up to `batch_max_records` concurrent mutations and dramatically increasing commits/sec.
- **How does Vesta tell a torn tail from corruption?**
  A torn tail is accepted *only* at EOF of the final active WAL segment when the trailing bytes are a valid byte-for-byte prefix of the next expected `(epoch, seq)` record (or a valid header whose payload is truncated before `total_size`). Any invalid header field, zeroed tail, bad CRC on a complete record, or truncation in a non-final sealed segment fails startup with `Code::kCorruption` (`INV-9`).
- **Why can't `SIGKILL` alone test durability?**
  `SIGKILL` leaves the OS page cache and directory dentries intact in kernel memory, so missing `fdatasync`/`fsync` calls still appear to "recover" on restart. True power-loss testing requires dropping unsynced file and directory state (`CrashFs` and LazyFS).
- **Why per-tenant SHA-256 deduplication instead of global deduplication?**
  Per-tenant directories (`blobs/<tenant_id>/...`) prevent cross-tenant side-channel leaks (timing/existence probing of another tenant's payloads), keep GC accounting and tenant deletion isolated, and avoid cross-tenant reference-counting races.
- **What breaks with two independent primaries?**
  Split-brain: two writers without a shared consensus/fencing epoch can both accept CAS mutations against the same base version `v`, produce diverging `(v + 1)` histories at the same `wal_seq`, and acknowledge conflicting states to clients. Vesta v1 enforces single-primary ownership via `LOCK` (`flock(LOCK_EX | LOCK_NB)`) and defers replicated failover with fenced epochs to v1.1 (`INV-13`–`INV-15`).
- **When should you use Postgres or Temporal instead of Vesta?**
  Use Postgres when you need multi-row relational queries, secondary indexes, or ad-hoc SQL transactions across entities. Use Temporal when you need a full durable-execution runtime that schedules, retries, and orchestrates distributed worker tasks. Vesta is a focused, low-overhead versioned state and blob store for single-session CAS mutations, explicit intent/result checkpoints, and bounded payload caching.
