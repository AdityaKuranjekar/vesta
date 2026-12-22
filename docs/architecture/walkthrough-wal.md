# Write-Ahead Log (WAL) Walkthrough

This walkthrough traces Vesta's WAL v1 byte layout, CRC32C framing, segment lifecycle, and torn-tail versus corruption classification.

- **Public headers:** [`include/vesta/wal/format.h`](../../include/vesta/wal/format.h), [`include/vesta/wal/segment_writer.h`](../../include/vesta/wal/segment_writer.h), [`include/vesta/wal/segment_reader.h`](../../include/vesta/wal/segment_reader.h)
- **Implementations:** [`src/wal/format.cpp`](../../src/wal/format.cpp), [`src/wal/crc.cpp`](../../src/wal/crc.cpp), [`src/wal/segment_writer.cpp`](../../src/wal/segment_writer.cpp), [`src/wal/segment_reader.cpp`](../../src/wal/segment_reader.cpp)
- **Diagrams & invariants:** [`docs/architecture/wal_layout.mmd`](wal_layout.mmd), [`docs/testing/invariants.md`](../testing/invariants.md) (`INV-3`, `INV-8`, `INV-9`)

---

## 1. Binary Layout (WAL v1)

All multi-byte integers are little-endian. All checksums use CRC32C (`vesta::wal::crc32c`).

### Segment Header (48 bytes, `kSegHeaderLen = 48`)

```
Offset  Size  Field        Value / Constraint
------  ----  -----------  -------------------------------------------------
 0       8    magic        "VESTAWAL" (kSegMagic)
 8       2    version      1 (kVersion)
10       2    header_len   48 (kSegHeaderLen)
12      16    store_uuid   16-byte store UUID (must match MANIFEST)
28       8    first_seq    >= 1 and != UINT64_MAX; matches <first_seq>.wal
36       8    epoch        >= 1; matches MANIFEST epoch
44       4    header_crc   CRC32C(bytes[0..44))
```

`decode_segment_header` in [`src/wal/format.cpp`](../../src/wal/format.cpp) rejects any segment with fewer than 48 bytes, mismatched magic/version/header_len, CRC32C mismatch, `first_seq == 0` or `UINT64_MAX`, or `epoch == 0` with `Code::kCorruption`.

### Record Frame (48-byte header + payload + 4-byte trailer, `kRecOverhead = 52`)

```
Offset          Size  Field        Value / Constraint
--------------  ----  -----------  -------------------------------------------
 0               4    magic        "VREC" (kRecMagic)
 4               2    version      1 (kVersion)
 6               2    kind         1 (kRecKindMutation)
 8               4    total_size   52 + payload.size(); in [52, max_record]
12               8    epoch        >= 1; must match expected epoch
20               8    seq          >= 1, != UINT64_MAX; strictly contiguous
28              16    op_id        16-byte client operation ID
44               4    header_crc   CRC32C(bytes[0..44))
48               N    payload      JSON mutation + result + timestamp
48 + N           4    record_crc   CRC32C(bytes[0..48 + N))
```

Having **two** CRCs is deliberate:

1. `header_crc` protects `total_size`, `epoch`, `seq`, and `op_id` before the reader trusts `total_size` to allocate or read the payload.
2. `record_crc` covers the entire record (header + payload), catching any bit flip, stale page, or zero-filled tail inside the payload.

---

## 2. Segment Creation, Append, Sync, and Seal (`SegmentWriter`)

[`src/wal/segment_writer.cpp`](../../src/wal/segment_writer.cpp) owns the active WAL file `<dir>/<first_seq>.wal`.

### Segment Creation (`SegmentWriter::create`)

Creating a new segment follows `INV-3` so no record can ever reference an unsynced or non-durable segment:

1. Validate `first_seq` (`!= 0`, `!= UINT64_MAX`) and `epoch` (`!= 0`).
2. Reject if `<first_seq>.wal` already exists (`Code::kAlreadyExists`).
3. If a stale `<first_seq>.wal.tmp` exists from a prior crashed rotation, unlink it.
4. `open(tmp, kCreateExcl)` -> `write_all(tmp, 0, encode_segment_header(header))` -> `tmp->sync_all()`.
5. `fs.rename(tmp, path)` -> `fs.sync_dir(dir)`.
6. Return the `SegmentWriter` positioned at `end_offset = 48`, `next_seq = header.first_seq`.

Notice that the file handle opened for `tmp` is retained across `rename` and becomes the active write handle. Only after `sync_dir(dir)` succeeds does the filename and 48-byte header become durable and eligible to accept records.

### Append, Sticky Failure, and Seal

- **`append(encoded_record)`:**
  - If `failure_` is already non-OK, returns `failure_` immediately without touching disk (`INV-4`).
  - Rejects writes if `sealed_ == true` (`Code::kInvalidArgument`) or if `end_offset + encoded_record.size()` overflows (`Code::kLimitExceeded`).
  - Re-validates the encoded record with `decode_record` and verifies `hdr.seq == next_seq_` and `hdr.epoch == header_.epoch`.
  - Calls `fs::write_all(*file_, end_offset_, encoded_record)`. On success, advances `end_offset_` and increments `next_seq_`. On failure, latches `failure_`.
- **`sync()`:** Calls `file_->sync_data()` (`fdatasync`) and latches any error into `failure_`.
- **`seal()`:** Calls `sync()`, and only if `sync()` returns OK sets `sealed_ = true`.

### Resume After Recovery (`SegmentWriter::resume`)

After `recover_store` validates and (if needed) truncates the active segment, `SegmentWriter::resume` opens it `kReadWrite`, verifies `file->size() == end_offset` (catching any mismatch with recovery), and continues appending from `end_offset` at `next_seq`.

---

## 3. Replay, Torn-Tail Detection, and Corruption (`SegmentReader`)

[`src/wal/segment_reader.cpp`](../../src/wal/segment_reader.cpp) exposes `for_each_record` (streaming) and `read_segments` (buffered).

### Segment Discovery and Continuity

1. Lists `wal/` and collects all `*.wal` files. Every `.wal` filename must parse as a canonical positive decimal `first_seq` with no leading zeros; otherwise startup fails with `Code::kCorruption`.
2. Filters segments with `first_seq >= from_seq` (where `from_seq = snapshot_cut + 1`). If none exist, fails with `Code::kCorruption` (`missing required WAL segment`).
3. Sorts segments numerically by `first_seq` and initializes `next_seq = from_seq`.
4. For each segment:
   - Requires `first_seq == next_seq` (catches any missing or overlapping segment boundary).
   - Reads and decodes the 48-byte segment header; requires `header.first_seq == first_seq`, `header.epoch == expect_epoch`, and `header.store_uuid == uuid`.

### How `decode_record` Distinguishes a Torn Tail from Corruption (`INV-9`)

For every record at `offset < file_size`, `read_record` passes `expected = {expect_epoch, next_seq}` and `max_record` to `decode_record`:

1. **Short header (`remaining < 48` bytes):**
   `is_valid_short_record_prefix` checks every byte present against what a valid header for `(expect_epoch, next_seq)` must contain:
   - Prefix of `"VREC"`, version `1`, kind `1`.
   - `total_size` prefix must be consistent with `[52, max_record]`.
   - `epoch` and `seq` byte prefixes must match `expected->epoch` and `expected->seq` little-endian bytes.
   - If bytes extend into `header_crc` (`> 44` bytes), those prefix bytes must match `crc32c(buf[0..44))`.
   - If all present bytes match -> `DecodeOutcome::kNeedMore`.
   - If any byte disagrees (for example, a zeroed tail `0x00 0x00 ...` or a bit flip) -> `DecodeOutcome::kCorrupt`.
2. **Full header present (`remaining >= 48` bytes):**
   - Validates magic, version, kind, `header_crc`, `total_size` bounds, and exact `epoch`/`seq` match. Any mismatch -> `DecodeOutcome::kCorrupt`.
   - If `total_size > remaining` (the record header is intact, but the file ended before the payload/trailer finished writing) -> `DecodeOutcome::kNeedMore`.
   - Otherwise reads the full `total_size` bytes and checks `record_crc`. A mismatch on a complete record -> `DecodeOutcome::kCorrupt`.

### Startup Decision Matrix

| Condition | Location | `decode_record` outcome | `for_each_record` result |
|---|---|---|---|
| Valid prefix or truncated payload | Final active segment at EOF | `kNeedMore` | Stops loop; sets `torn_tail = true`, `truncate_at = offset` |
| Truncated record | Non-final (sealed) segment | `kNeedMore` | Fails startup with `Code::kCorruption` |
| Zeroed tail (`0x00...`) | Final or sealed segment | `kCorrupt` | Fails startup with `Code::kCorruption` |
| Bad `header_crc` or `record_crc` | Final or sealed segment | `kCorrupt` | Fails startup with `Code::kCorruption` |
| Wrong `epoch`, `seq`, or `store_uuid` | Any segment | `kCorrupt` | Fails startup with `Code::kCorruption` |

When `torn_tail == true`, `recover_store` in [`src/storage/recovery.cpp`](../../src/storage/recovery.cpp) truncates the active segment to `truncate_at`, calls `sync_data()` on the file, and calls `sync_dir(wal_dir)` before accepting new writes.

---

## 4. Segment Boundaries and Snapshot Cuts

When a snapshot is taken at sequence `S` (`CommitPipeline::snapshot` -> `rotate_snapshot_boundary` in [`src/storage/snapshot.cpp`](../../src/storage/snapshot.cpp)):

1. The current active segment (which has `next_seq == S + 1`) is sealed via `active.seal()`.
2. A brand-new active segment `(S + 1).wal` is created and directory-synced before the snapshot file is published.
3. `snapshot` is written to `snapshot.tmp`, synced, renamed to `snapshot`, and directory-synced.
4. Only after `snapshot` is durable does `reclaim_snapshot_wal` unlink sealed segments whose successor starts at `<= S + 1`, followed by `sync_dir(wal_dir)`.

On restart:
- Recovery loads `snapshot` (`cut_seq = S`) and calls `for_each_record(..., from_seq = S + 1, ...)`.
- Segment `(S + 1).wal` must exist (even if it currently holds 0 records, i.e., only its 48-byte header). If it is missing, startup halts with `Code::kCorruption` rather than silently skipping records.
- Every sequence `<= S` comes from the snapshot; every sequence `>= S + 1` is replayed exactly once from the WAL (`INV-10`).
