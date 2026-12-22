# Changelog

All notable changes to Vesta are recorded here.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.0.0] - 2026-12-21


### Added

- **Durable write path.** Group-commit WAL v1 with CRC32C records, one
  `fdatasync` per batch, and atomic publication of the new root only after sync
  succeeds (T101a, T101b, T101c, T051, T052, T053, T056, T059).
- **Recovery.** Restart rebuilds from the latest snapshot and WAL, repairs an
  incomplete tail in the final active segment, and refuses to start on sealed
  segment corruption (T151, T105, T060).
- **Snapshots and manifests.** Durable `VESTASNP` snapshots with store manifests
  (T150).
- **Session state.** Pure session transitions, canonical WAL payloads, the
  bounded retry table, and checkpoint/version pruning (T100, T102).
- **Tenant blobs.** Content-addressed blob persistence, unreachable-data
  collection, and `Engine::get_blob` with a blob read path (T152, T155).
- **Tenant-authenticated TCP server.** Bounded request handling, wire schema
  tables and response encoders, and a TCP test client with integration tests for
  limits and slow consumers (T103, T059, T106).
- **Operations surface.** Management HTTP endpoints for metrics and readiness,
  an engine metrics registry option, and `vestactl` `health`, `stats` and
  `snapshot` commands (T153, T158, T156).
- **Cache policies.** Per-tenant cache arena quotas, byte-weighted ARC, LRU and
  GDSF eviction, lifecycle retention, and a fake-clock prefetcher (T200, T202,
  T201, T203).
- **Python SDK.** Standard-library client with a quickstart example (T104).
- **Demos and simulation.** Ambiguous-tool SQLite ledger with a TCP drop-reply
  retry demo, demo event emitter, VHS tapes, deterministic workload generator,
  benchmark runner skeletons, `DelayedFs` seek and bandwidth delay, and a
  deterministic virtual-clock `sim_runner` (T251, T254, T204, T207, T205, T206).
- **Fault injection and verification.** `PosixFs`, `CrashFs`, a durability
  oracle, LazyFS crash-durability harness, snapshot envelope fuzzing, and
  libFuzzer targets for the WAL, frame and JSON codecs (T050, T051, T054, T154,
  T157, T055).
- **Packaging and monitoring.** Docker packaging, Compose profiles, Prometheus
  configuration with alert rules, and Grafana dashboards (T252, T253).
- **Documentation.** Architecture decision records ADR-001 to ADR-016, an
  invariants table, the storytelling README with automated results and link
  checkers, `docs/STORY.md`, and Mermaid diagrams (T023, T300, T256).
- **CI and tooling.** GitHub Actions CI matrix, nightly workflows, clang-tidy,
  fuzz smoke runs, status badges, git hooks, `vesta_lint.py`, and a wiki
  generator with a `--check` mode (T009, T255, T007, T011, T012).

### Changed

- The release CI checks were restored after an earlier regression (T255, commit
  `458a9b7`).

### Fixed

- Authorized blob reads are cached per tenant, and committed lifecycle hints are
  published with the root (T208, #38).
- WAL review findings from the storage review were addressed (T060, #19).
- The `SlowConsumer` integration test now idles without draining, removing a
  race in the test itself (T106, #30).

[1.0.0]: https://github.com/AdityaKuranjekar/vesta/releases/tag/v1.0.0

[Unreleased]: https://github.com/AdityaKuranjekar/vesta/compare/v1.0.0...HEAD
[1.0.0]: https://github.com/AdityaKuranjekar/vesta/releases/tag/v1.0.0
