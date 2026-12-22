# Interface review of `include/vesta/**` (T024)

Reviewed at `09a3fb8`. Each public header was read against its implementation and callers.

"Probed" means a temporary test reproduced the behaviour. "Read" means it follows from the code
and was not executed.

## Open findings

Severity: **high** can stop a healthy store from opening or make admitted data unreadable;
**medium** breaks a documented contract; **low** is a sharp edge for new callers.

| # | Severity | Finding | Evidence |
|---|---|---|---|
| 1 | high | `session::Limits` affect WAL replay but are not stored in the manifest. Lowering one makes an existing store fail to open with `CORRUPTION`. `vestactl snapshot` uses default limits for every field except `max_record_bytes`, so it can fail the same way on a store written with raised limits. | Probed: write a 100-byte item, reopen with `max_item_bytes = 10`. `recovery.cpp` `replay_record` calls `session::apply` with the current limits. |
| 2 | high | `Limits::max_get_bytes` is validated but never enforced. With default limits a session may grow to 16 MiB while a response is capped at 8 MiB, so `GET` on a large inline session returns `LIMIT_EXCEEDED` until a later commit shrinks it. `spec.md` requires admission to check the `GET` projection. | Read: `apply.cpp` never uses `max_get_bytes`. |
| 3 | medium | `fs::Fs` does not say which code a missing file returns. The POSIX implementation returns `IO_ERROR`, `CrashFs` returns `NOT_FOUND`. Branches on `kNotFound` in `Engine::open` and recovery behave differently in tests and in production. | Probed. |
| 4 | medium | When the manifest is absent, `Engine::open` creates a store with no manifest, no blob store and no lock. It cannot be reopened (`ALREADY_EXISTS`). On a formatted store that lost its manifest it opens as empty. Both are reachable only on `CrashFs` today, because of finding 3. | Probed on `CrashFs`. |
| 5 | medium | Several crash and unit suites open the engine without `format_store`, so they exercise the path in finding 4 and not the production store layout: `inv1`, `inv2`, `inv2_conflict`, `inv3_rotation`, `inv4`, `inv5_concurrency`, `commit_pipeline_test`, `queue_test`. | Read. |
| 6 | medium | `RetryTable::join_pending(op_id, callback)` takes no tenant and no fingerprint. It returns another tenant's `version` and `wal_seq` for the same operation id. The engine does not call it; only `retry_table_test` does. | Probed. |
| 7 | medium | `Stats::commits`, `conflicts`, `retry_hits`, `wal_bytes`, `blobs` and `blob_bytes` are never assigned, so `STATS` reports zero for them. | Probed for `commits` and `wal_bytes`; read for the rest. |
| 8 | medium | `vestad` creates its `metrics::Registry` after opening the engine and never sets `Options::metrics`. The management endpoint never sees engine values. `Registry` pre-registers `vesta_write_path_open` at 0, so a healthy daemon reports a closed write path for its whole life. | Read: `apps/vestad/main.cpp`, `metrics.cpp`. |
| 9 | medium | `Engine::shutdown` commits queued mutations. Amendment R37 says queued, unadmitted mutations complete with `UNAVAILABLE`. It does not define "admitted": if entering the queue counts, the current behaviour conforms. | Probed on `CrashFs`: the callback of a queued mutation got `OK`. |
| 10 | medium | `Root` is described as an immutable published view, but `Root::retries` is the pipeline's live, mutable table. A pinned root sees later inserts and expiry. | Read: `CommitPipeline::flush`, `Index::publish`. |
| 11 | medium | Amendment R8 says `CrashPoint` is caught in the writer loop and marks the engine dead. The writer thread has no handler, so an exception there terminates the process. With `manual_writer` it propagates to the `step_batch` caller. | Read: `queue.cpp`. |
| 12 | medium | Only `vestactl snapshot` calls `Engine::snapshot_now`. `vestad` never does, so a running daemon does not reclaim WAL segments or sweep blobs. | Read. |
| 13 | low | Blob GC uses `std::chrono::steady_clock` directly and ignores the injected `Clock` (amendment R22). | Read: `CommitPipeline::BlobState`. |
| 14 | low | The store lock belongs to the `Fs` object. Destroying the `Engine` does not release it, so the directory cannot be reopened until that `Fs` is destroyed. `CrashFs` suites reopen on the same object. | Probed through a second `PosixFs` (`EAGAIN`); read for reopening on the same one, which calls `flock` on a new descriptor. |
| 15 | low | `validate_options` does not check that `Options::blob_inline_threshold` equals `Options::limits.blob_inline_threshold`. Only `net::validate_config` does, so embedders are unprotected. | Read. |

### Proposed changes

None of these were applied: each needs `src/` or test changes, or alters behaviour.

| Finding | Change |
|---|---|
| 1 | Persist replay-affecting limits in `ManifestSettings`, or make replay skip admission limits and rely on the record checksum. |
| 2 | Enforce the encoded `GET` size in `session::apply`, the one function both admission and replay use; settle finding 1 first. |
| 3, 4, 5 | Make `Engine::open` require a manifest and move the suites to `format_store` first, then map `ENOENT` to `kNotFound` in `PosixFs::open` and document it in `fs.h`. Doing the mapping first makes finding 4 reachable in production. |
| 6 | Remove `join_pending`, its two internal maps and its tests. |
| 7 | Count in the pipeline, or remove the fields from `Stats` and the wire response. |
| 8 | Declare the registry before `Engine::open` and assign `settings.storage.metrics`. |
| 9, 11 | Change the code, or record the current behaviour as the decision and amend R37 and R8. |

## Caller contracts not visible in the headers

The project style keeps comments out of headers, so these are recorded here.

| Interface | Contract |
|---|---|
| `Engine::submit` | `Completion` runs on the caller's thread when admission fails, otherwise on the thread that runs the batch. It runs while the pipeline lock is held for batched mutations: calling `snapshot_now`, `step_batch` or `shutdown` from it can deadlock or leave the writer unjoined. |
| `Completion` | Not invoked for the current batch if an exception escapes the pipeline (finding 11). |
| `Engine::get` | Passing both `version` and `checkpoint` is `INVALID_ARGUMENT`. |
| `net::request_to_mutation` | The request fingerprint is SHA-256 of the raw bytes, so a retry must be byte-identical. |
| `net::JsonValue::make_object` | `names` and `values` must have equal length; `get` indexes `values` by name position. |
| `wal::Decoded::payload` | Views the buffer passed to `decode_record`. |
| `wal::decode_record` | `at_eof` is ignored. |
| `wal::SegmentWriter`, `storage::RetryTable` | A moved-from object may only be destroyed or assigned to. |
| `cache::Cache` | The constructor throws `std::invalid_argument` on bad quotas or a null policy. `CachePolicy` methods run under the cache mutex and must not call back into the cache. Loaders run without it, so two misses on one key can both load. |
| `cache::CostModel` | `bw_bytes_per_ms` must be positive; nothing validates it. |
| `cache::Prefetcher` | Calling `cancel` for a job from inside that job's loader deadlocks. Nothing in `vestad` constructs a `Prefetcher`. |
| `metrics::Histogram` | `_seconds` histograms take microseconds. `bucket(i)` requires `i < kHistogramBuckets`. Labelled histogram names render incorrectly. |

## Review amendments

| Amendment | State in the headers |
|---|---|
| R7 (`CrashFs` faults and crash modes) | Declared. |
| R8 (`Options`, `TestHooks`, `step_batch`) | Declared; exception handling differs (finding 11). |
| R12 (manifest, `format_store`) | Applied. The settings overload was missing from the public header and is added by this review. |
| R13 (replay result, resume, `for_each_record`) | Applied. `resume` also takes `next_seq`. |
| R17 (`RetryTable`, `Root`) | Declared as written; see findings 6 and 10. |
| R18 (`JsonValue`) | Applied. |
| R21 (cache types) | Applied. |
| R22 (`Clock`) | Declared; blob GC bypasses it (finding 13). |
| R37 (limits, `parse_frame`, shutdown) | Limits and request id applied; shutdown depends on the meaning of "admitted" (finding 9). |
| R38 (header comments) | Not met. `vesta_lint.py` checks only `src` and `tests` by default. Run on `include`, it reports 26 diagnostics: 19 comments outside the allowed forms (`VL001`), 6 `VL002` and 1 `VL006`. |

## Header fixes applied

| Header | Fix |
|---|---|
| `storage/manifest.h` | Declare the existing `format_store` overload that takes `ManifestSettings`. Without it an embedder could only format a store with default settings, and `Engine::open` rejects any other `Options`. |
| `storage/engine.h` | Include `<array>` and `<cstddef>`. |
| `metrics/metrics.h` | Include `<cstddef>`. |
| `cache/cache.h` | Include `<compare>`. |
| `fs/crash_fs.h` | Include `<cstddef>`. |

No signature, default or behaviour changed. Every header compiles on its own with GCC 14.

Smaller cleanups left for later: `vesta::unimplemented` in `common/status.h` is used only by
`src/session/model.cpp`, which the build excludes; `ReplayResult::torn_tail` and `truncate_file`
are always equal.
