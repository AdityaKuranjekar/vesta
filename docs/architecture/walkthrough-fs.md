# Filesystem Layer Walkthrough

This walkthrough traces Vesta's persistence seam (`vesta::fs`), showing how every file write, directory barrier, and fault model is funneled through a single narrow interface so crash consistency can be tested deterministically.

- **Public headers:** [`include/vesta/fs/fs.h`](../../include/vesta/fs/fs.h), [`include/vesta/fs/crash_fs.h`](../../include/vesta/fs/crash_fs.h)
- **Implementations:** [`src/fs/posix_fs.cpp`](../../src/fs/posix_fs.cpp), [`src/fs/fs_util.cpp`](../../src/fs/fs_util.cpp), [`src/fs/crash_fs.cpp`](../../src/fs/crash_fs.cpp)
- **Design & invariants:** [`docs/design/adr/ADR-002.md`](../design/adr/ADR-002.md), [`docs/testing/invariants.md`](../testing/invariants.md) (`INV-1`, `INV-4`), [`docs/testing/lazyfs.md`](../testing/lazyfs.md)

---

## 1. The Persistence Seam (`Fs` and `File`)

Every component in `src/wal/` and `src/storage/` is forbidden from calling POSIX filesystem syscalls directly (enforced by static lint rule `VL002` in `scripts/lint/vesta_lint.py`). All persistence passes through two abstract interfaces:

- `File`: `write_at(off, data)`, `read_at(off, out)`, `sync_data()`, `sync_all()`, `size()`, `truncate(size)`.
- `Fs`: `open(path, OpenMode)`, `rename(from, to)`, `unlink(path)`, `sync_dir(dir)`, `mkdir(path)`, `list(dir)`, `exists(path)`, `lock_exclusive(lockfile)`.

`PosixFs` and `PosixFile` in [`src/fs/posix_fs.cpp`](../../src/fs/posix_fs.cpp) map these directly onto Linux syscalls:

| Interface method | POSIX syscall | Notable behavior |
|---|---|---|
| `open(..., kCreateExcl)` | `open(..., O_RDWR \| O_CREAT \| O_EXCL \| O_CLOEXEC, 0644)` | Retries `EINTR`; fails with `EEXIST` if target already exists |
| `write_at` / `read_at` | `pwrite` / `pread` | Validates `off <= off_t::max`; retries `EINTR`; returns short byte counts to caller |
| `sync_data` / `sync_all` | `fdatasync` / `fsync` | Maps any nonzero return to `Code::kIoError` with symbolic `errno` name |
| `sync_dir` | `open(dir, O_RDONLY \| O_DIRECTORY \| O_CLOEXEC)` + `fsync` + `close` | Preserves `errno` across `close` |
| `lock_exclusive` | `open(lockfile, O_RDWR \| O_CREAT \| O_CLOEXEC, 0644)` + `flock(fd, LOCK_EX \| LOCK_NB)` | Holds open lock descriptors in `lock_fds_` for the lifetime of `PosixFs` |
| `random_uuid` | `read("/dev/urandom", ...)` | Loops until 16 bytes are read; sets RFC 4122 v4 version/variant bits |

Using `pwrite`/`pread` eliminates shared file-offset state, and keeping `fdatasync` distinct from `fsync` lets hot-path WAL appends avoid unnecessary metadata flushes when segment size/header creation has already been synced.

---

## 2. Checked Write Loop (`write_all`)

`PosixFile::write_at` intentionally returns whatever positive byte count `pwrite` accepted. Callers use `vesta::fs::write_all` in [`src/fs/fs_util.cpp`](../../src/fs/fs_util.cpp):

```cpp
size_t written = 0;
while (written < data.size()) {
  if (off > std::numeric_limits<uint64_t>::max() - written) {
    return make_status(Code::kIoError, "EOVERFLOW");
  }
  auto res = file.write_at(off + written, data.subspan(written));
  if (!res) {
    return res.error();
  }
  if (*res == 0 || *res > data.size() - written) {
    return make_status(Code::kIoError, "EIO");
  }
  written += *res;
}
```

Trace on a short write of a 4,096-byte buffer at `off = 48`:

1. First call: `write_at(48, data[0..4096))` returns `2048`. `written` becomes `2048`.
2. Second call: `write_at(48 + 2048, data[2048..4096))` returns `2048`. `written` reaches `4096`, loop exits with `Code::kOk`.
3. Termination on errors:
   - Offset wrap-around (`off > UINT64_MAX - written`) returns `Code::kIoError` (`EOVERFLOW`).
   - Any underlying write error (`EIO`, `ENOSPC`, `EBADF`, etc.) propagates immediately.
   - Zero-progress (`*res == 0`) or out-of-bounds return (`*res > remaining`) fails fast with `Code::kIoError` (`EIO`) instead of spinning or advancing past the buffer.

Under `INV-4`, a short write is retried to completion; a hard write error fails the operation and causes the storage layer to close the write path permanently.

---

## 3. Atomic File Publication (`atomic_publish`)

Metadata files (`MANIFEST` and `snapshot`) and content-addressed blobs must never be observed partially written after a crash. `atomic_publish(fs, dir, name, data)` in [`src/fs/fs_util.cpp`](../../src/fs/fs_util.cpp) executes a strict six-step sequence:

```
step  operation                     durable file bytes          durable directory entries
----  ----------------------------  --------------------------  -------------------------
1     exists/unlink(name.tmp)       old `name` untouched        stale `name.tmp` removed (volatile)
2     open(name.tmp, kCreateExcl)   empty inode (volatile)      `name.tmp` -> new inode (volatile)
3     write_all(tmp, 0, data)       full bytes (volatile)       `name.tmp` -> new inode (volatile)
4     tmp->sync_all()               full bytes DURABLE          `name.tmp` still volatile
5     close(tmp) + rename(tmp,name) full bytes DURABLE          `name` -> new inode (volatile)
6     fs.sync_dir(dir)              full bytes DURABLE          `name` -> new inode DURABLE
```

Why every barrier is required:

- **Before step 4 (`sync_all`):** A crash leaves `name` pointing to the previous durable version; `name.tmp` either vanishes or is cleaned up on next startup (`remove_temporaries` in `src/storage/recovery.cpp`).
- **Between step 4 and step 5 (`rename`):** The new inode's bytes are durable on disk, but `name` still resolves to the old inode.
- **Between step 5 and step 6 (`sync_dir`):** `rename` is atomic in the kernel page cache, but on POSIX filesystems the directory entry update is not guaranteed to survive power loss until the parent directory is `fsync`ed. Without step 6, a power loss after `rename` can revert the directory to the old `name` (or lose a newly created file altogether).
- **Failure detection:** If any step returns a non-OK `Status`, the caller propagates the error; for `MANIFEST`, `snapshot`, and `BlobStore`, `GatedFs` / `GatedFile` closes the write path immediately on any sync failure (`INV-4`).

---

## 4. Modeling Power Loss (`CrashFs`)

[`src/fs/crash_fs.cpp`](../../src/fs/crash_fs.cpp) implements `Fs` in memory with **two separate states** per file and per directory:

- **FileInode:** `durable` bytes, `live` bytes, and an ordered `pending` log of `kWrite` / `kTruncate` operations since the last `sync_data`/`sync_all`.
- **DirInode:** `durable` entry map, `live` entry map, and `pending` `kPut`/`kRemove` operations since the last `sync_dir`.

Every mutating operation increments a monotonic `op_count_` and appends an entry to `trace_`. Tests can:

- `arm_crash_at(op_index)`: throw `CrashPoint` immediately before operation `op_index` executes, simulating sudden crash at any exact syscall boundary.
- `inject(FaultKind, op_index)`: trigger `kShortWrite` (halves length), `kWriteEio`, `kSyncEio`, `kEnospc`, `kDirSyncEio`, or `kStallSync` (runs a `sync_gate_` callback before completing sync, used to test pre-sync invisibility in `INV-2`).
- `crash(CrashMode)`: clears all `locks_`, reverts every directory's `live` map to its `durable` map (dropping all unsynced creates, renames, and unlinks), and transforms each file's `pending` writes according to `CrashMode`:
  - `kPrefix`: keeps either 0 bytes or a random prefix of pending writes/truncates.
  - `kZeroTail`: extends the file to `live.size()` with trailing zero bytes after a random prefix of the unsynced growth (models extent allocation committed before data blocks).
  - `kRandomSubsetPages`: flushes a strict subset of dirty 4 KiB pages (or a 512-byte sector tail within a single dirty page), modeling out-of-order page-cache writeback.

### Why a Process Kill Cannot Prove Power-Loss Durability

Killing `vestad` with `SIGKILL` terminates the user-space process, but the Linux kernel survives and keeps all dirty page-cache buffers and directory dentries in RAM. When `vestad` restarts on the same host, it reads those buffered writes back even if the engine forgot to call `fdatasync` or `fsync` on the directory.

That is why Vesta verifies durability at three levels:

1. **`CrashFs` cut sweeps (`INV-1`, `INV-2`, `INV-4`, `INV-9`, `INV-10`):** Drops unsynced file and directory state deterministically across all three crash modes.
2. **Negative control (`scripts/verify/negative_control.sh`):** Compiles with `-DVESTA_TEST_OMIT_SYNC=1` (omitting `writer_.sync()` in `CommitPipeline::flush`) and verifies that `INV-1` fails, proving the test actually detects missing sync barriers.
3. **LazyFS (`docs/testing/lazyfs.md`):** Runs the real `vestad` binary over a FUSE layer that buffers unsynced writes and drops them on fault injection.
