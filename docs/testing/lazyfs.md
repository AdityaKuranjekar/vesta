# LazyFS Crash-Durability Testing

Vesta verifies acknowledged durability (**INV-1**, see [spec.md](../spec.md) and [ADR-012](../design/adr/ADR-012.md)) at two layers:

1. **In-process `CrashFs` (`tests/crash/inv1_test.cpp`)** — deterministic seeded fault injection over Vesta's `fs::Fs` seam covering every write, sync, rename, and directory-sync boundary.
2. **Real POSIX/FUSE page-cache loss via LazyFS (`scripts/crash/lazyfs_run.sh`)** — exercises `PosixFs` and the full `vestad` process on a real Linux ext4-backed FUSE mount where unsynced writes can be explicitly discarded before `kill -9`.

Process-kill testing alone (`kill -9` on a regular filesystem) does **not** test `fsync`/`fdatasync` because the OS page cache retains dirty pages after a process exits. LazyFS interposes a dedicated page cache in FUSE and drops all unsynced pages on `lazyfs::clear-cache`.

## Pinned LazyFS Source

- Repository: `https://github.com/dsrhaslab/lazyfs`
- Pinned commit: `3edad01aa936b81fed9bd64e47e725fc5ef6c977`
- Local build directory: `~/.local/lazyfs` (builds `libs/libpcache/build.sh` then `lazyfs/build.sh`, producing `~/.local/lazyfs/lazyfs/build/lazyfs`)
- Configuration template: [scripts/crash/lazyfs.toml](../../scripts/crash/lazyfs.toml)

## Prerequisites (Linux / WSL2)

- `/dev/fuse` available (`ls -l /dev/fuse`)
- `fuse3`, `libfuse3-dev`, `cmake`, `ninja-build`, C++ compiler, and `python3` (3.10+)
- An ext4-backed working directory (never run under `/mnt/c`)
- A `vestad` binary supporting `--init --config <vestad.conf>` to format `MANIFEST` and store directories before startup (see `--vestad` / `VESTAD`).

## Files

| Path | Role |
|---|---|
| `scripts/crash/lazyfs.toml` | LazyFS cache and fault-FIFO configuration template |
| `scripts/crash/workload.py` | Deterministic Python SDK workload generator (`--seed`) and INV-1 recovery verifier (`--verify`) |
| `scripts/crash/lazyfs_run.sh` | End-to-end driver: builds pinned LazyFS, mounts `/tmp/lazyfs-root` -> `/tmp/vesta-lazy`, formats via `vestad --init`, runs seeded crash cycles, runs the negative control, and writes `summary.json` |

## Usage

### Dry-Run Mode (No FUSE or `vestad` Required)

Validates `lazyfs.toml`, runs `workload.py --selftest`, simulates seeded runs and verification, and writes a dry-run `summary.json`:

```bash
scripts/crash/lazyfs_run.sh --dry-run --seeds 3
```

You can also invoke `workload.py` directly in dry-run or self-test mode:

```bash
python3 scripts/crash/workload.py --selftest
python3 scripts/crash/workload.py --dry-run --seed 1 --ops 40 --acks /tmp/acks.json
python3 scripts/crash/workload.py --dry-run --verify /tmp/acks.json --report /tmp/verify.json
```

### Live Smoke Run (3 Seeds + Negative Control)

```bash
scripts/crash/lazyfs_run.sh --seeds 3
```

To point at an explicit `vestad` or negative-control binary (for example, an ASan or pre-merge build):

```bash
scripts/crash/lazyfs_run.sh --seeds 3 \
  --vestad /path/to/vestad \
  --negctl-vestad /path/to/negctl/vestad
```

Environment variables `VESTAD` and `NEGCTL_VESTAD` are also honored when `--vestad` / `--negctl-vestad` are omitted.

### Release Gate Run (20 Seeds + Negative Control)

```bash
scripts/crash/lazyfs_run.sh --seeds 20
```

## What Each Seed Cycle Does

1. Mounts `/tmp/lazyfs-root` onto `/tmp/vesta-lazy` with LazyFS in foreground mode using a per-seed rendered `lazyfs.toml`, opening `fifo_path_completed` so LazyFS's fault worker acknowledges cache drops deterministically.
2. Formats `/tmp/vesta-lazy/vesta-data` with `"$VESTAD" --init --config <vestad.conf>`.
3. Starts `vestad` with `data_dir` on `/tmp/vesta-lazy/vesta-data`.
4. Runs `workload.py --seed <n>` via `sdk/python/vesta`, durably recording every in-flight and acknowledged mutation to `acks.json` on the host filesystem (outside the LazyFS mount).
5. Injects page-cache loss (`echo lazyfs::clear-cache > fifo`), waits for `finished::clear-cache` on `fifo_path_completed`, and terminates `vestad` with `kill -9`.
6. Unmounts and remounts LazyFS on `/tmp/lazyfs-root`, restarts `vestad` (recording restart-to-ready `recovery_ms`), and runs `workload.py --verify acks.json`.
7. Verifies **INV-1**: every acknowledged session version, lifecycle, and state payload survives; any surviving version ahead of the last ack must fall within the recorded in-flight prefix.

## Negative Control

Before accepting a live LazyFS run, `lazyfs_run.sh` repeats a crash cycle against a `vestad` binary built with `-DVESTA_TEST_OMIT_SYNC=ON`. The store is formatted first with the normal `vestad --init` binary, then served by the negative-control binary (so the negative-control binary does not itself require `--init`). The verifier **must fail** (detecting lost acknowledged writes). If the negative control passes, the harness exits non-zero because the fault-injection path did not drop unsynced data.

## Artifacts

Live runs archive `summary.json`, per-seed `acks.json`, `verify.json`, `lazyfs.toml`, `lazyfs.log`, and `vestad.{init,pre,post}.log` under:

```text
benchmarks/results/<short-git-sha>/lazyfs/
```

## CI Note

GitHub Actions runners do not provide `/dev/fuse`, so live LazyFS runs are executed locally on ext4 Linux/WSL2 and archived for the release gate. CI runs `scripts/crash/lazyfs_run.sh --dry-run --seeds 3` and `python3 scripts/crash/workload.py --selftest` to keep the harness verified on every push.
