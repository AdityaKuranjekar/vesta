# Vesta v1.0.0

Vesta is a crash-safe state engine for AI agent workflows. It is a single-node
C++23 engine with a group-commit write-ahead log, content-addressed blobs,
deterministic crash recovery, and tenant-bounded, lifecycle-aware caching.

## The promise

A confirmed write is never lost, and an unconfirmed write is never silently
doubled. Applications record intent before calling an external tool and record
the result afterward. On an ambiguous restart, Vesta surfaces the uncommitted
intent so the caller reconciles against the external system instead of guessing.

## What is in v1.0.0

- **Durable writes.** Group-commit WAL with one `fdatasync` per batch. A
  mutation becomes visible only after its sync succeeds. Any I/O or sync error
  closes the write path permanently (fail-closed).
- **Session state.** Compare-and-set versions, checkpoints, and bounded
  operation-ID retries.
- **Recovery.** Restart rebuilds from snapshot and WAL, and repairs an incomplete
  tail in the final active segment. Corruption in sealed segments stops startup.
- **Blobs.** Payloads above the inline threshold are stored as immutable,
  content-addressed blobs, with unreachable-data collection.
- **Tenant isolation and caching.** Tenant-authenticated TCP access, bounded
  frames, per-tenant cache arena quotas, and LRU, GDSF, ARC, retention and
  prefetch policies.
- **Operations.** Management HTTP metrics and readiness, `vestactl` health,
  stats and snapshot commands, and Docker Compose with optional Prometheus and
  Grafana monitoring.
- **SDK and demos.** A standard-library Python SDK with a quickstart, plus demos
  for process restart, torn-tail repair, ambiguous-tool reconciliation, and
  lost-reply retry.

The executable invariants `INV-1` to `INV-16` are mapped to their tests in
[docs/testing/invariants.md](../testing/invariants.md). `INV-13` to `INV-15` cover replication,
which is v1.1 work.

## Build and verify

Native Linux or WSL2 `ext4`:

```sh
cmake --preset asan && cmake --build --preset asan
ctest --preset asan
```

Docker path, from the README:

```sh
docker compose up -d --build
```

Setup, demos and the full test map are in the [README](../../README.md) and
[docs/testing/invariants.md](../testing/invariants.md).

## Known limits

- **Single node.** v1.0.0 runs on one Linux or WSL2 `ext4` host. Replication,
  manual fenced failover and automatic failover are not part of this release.
- **Filesystems must honor sync.** Durability depends on `fdatasync`/`fsync`
  being honored. Mounts that do not, such as `/mnt/c` 9P mounts, are out of
  scope.
- **No exactly-once external tools.** Vesta records intent and results and
  bounds retries. It cannot make an arbitrary third-party API transactional, so
  callers reconcile ambiguous executions or use idempotency keys.
- **Benchmarks are pending.** The published results tables in the README are
  placeholders until `benchmarks/results/<sha>/` artifacts are generated. No
  performance numbers are claimed for v1.0.0.
- **Simulated cold tier.** In the S3/S4 cache study, the cold-tier latency
  (`DelayedFs`) and the 1,000-agent lifecycle traces are simulated. Engine, WAL,
  blobs and cache accounting are real.

## Changes

See [CHANGELOG.md](../../CHANGELOG.md) for the full list of changes since the
initial commits.

## License

Apache License, Version 2.0. See [LICENSE](../../LICENSE).
