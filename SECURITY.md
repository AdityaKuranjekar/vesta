# Security Policy

## Supported Versions

Vesta is pre-1.x in its public history; only the latest release on `main` receives security fixes.

| Version         | Supported          |
| --------------- | ------------------ |
| `main`          | :white_check_mark: |
| `v1.0.0`        | :white_check_mark: |
| anything older  | :x:                |

## Reporting a Vulnerability

Please do not open a public issue for security problems.

Report privately through GitHub's private vulnerability reporting: open the **Security** tab of this repository and choose **Report a vulnerability**. Include:

- the affected commit or release and the build preset you used (`debug`, `asan`, `release`);
- a minimal reproduction (a WAL or snapshot file, a command sequence, or a test case);
- the observed and expected behaviour, and whether data loss, corruption, or an unauthorised read or write is possible.

You can expect an initial response within 7 days. Confirmed issues are fixed on `main`, released with a changelog entry, and credited to the reporter unless they ask otherwise.

## Scope

In scope: crash-consistency or durability violations (the invariants in `docs/spec.md`), WAL or blob corruption that recovery does not detect, memory-safety defects in `src/` and `include/vesta/`, and parsing bugs in the wire protocol.

Out of scope: findings that depend on a modified build, on disabling the sanitizers or invariant checks, or on a host that is already compromised; and known limits documented in the README ("Known Limits").
