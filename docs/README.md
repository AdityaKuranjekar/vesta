# Vesta documentation

Start with the [root README](../README.md) for what Vesta is and how to build it.
The pages below are grouped by what you are trying to do.

## Architecture

How the engine is put together, and why.

- [Architecture diagram](architecture/architecture.mmd) (Mermaid source)
- [WAL layout diagram](architecture/wal_layout.mmd) (Mermaid source)
- [Filesystem walkthrough](architecture/walkthrough-fs.md): the `Fs` boundary and what is persisted where
- [Storage walkthrough](architecture/walkthrough-storage.md): sessions, snapshots, blobs and the cache
- [WAL walkthrough](architecture/walkthrough-wal.md): group commit, sync and publication
- [Engineering story](STORY.md): how the project was built and what was learned

## Design

Decisions and the normative specification.

- [Specification](spec.md): protocol, storage and recovery rules. Frozen; packets cite its `#anchors`.
- [Architecture decision records](design/adr/): `ADR-001` to `ADR-016`, one decision each.

## Testing

How correctness is checked.

- [Invariants](testing/invariants.md): each `INV-n` mapped to the code and the test that enforces it
- [Crash report](testing/crash-report.md): crash-sweep seeds, cuts, lost acknowledgements and negative controls
- [LazyFS crash harness](testing/lazyfs.md): OS-level crash testing with FUSE, and how to run it

## Operations

Running, measuring and releasing Vesta.

- [Commit path profile](operations/perf-commit-profile.md): flamegraph and method for the write path
- [v1.0.0 release notes](operations/release-v1.0.0.md)
- [Badges](badges.md): the CI and license badges shown on the README and how they are wired

## Reference

Formats and generated tables. Pages under `reference/` are generated from the
headers and fixtures by `scripts/docs/wiki.py`; do not edit them by hand.

- [Wire protocol framing](reference/frame_format.md): length-prefixed frames and their limits. The full message set is in the [specification](spec.md#client-wire-protocol-v1).
- [WAL format](reference/wal_format.md): record layout, CRC32C, and segment rules. The normative definition is in the [specification](spec.md#wal-format-v1).
- [Lock order](reference/lock_order.md): the lock hierarchy that code must respect
- [Error codes](reference/error_codes.md): every error the protocol and API can return
- [Metrics](reference/metrics.md): Prometheus metric names, labels and meaning

## Contributing

The contributor guide is [CONTRIBUTING.md](../CONTRIBUTING.md). Changes are listed in [CHANGELOG.md](../CHANGELOG.md).
