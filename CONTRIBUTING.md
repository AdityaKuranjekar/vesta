# Contributing to Vesta

Thanks for looking at Vesta. It is a single-node, embedded storage engine written
in C++23. Its promise is narrow and strict: a confirmed write is never lost, and an
unconfirmed write is never silently doubled. Contributions that protect that
promise are welcome. Contributions that weaken it are not.

## Before you start

- Read the [documentation index](docs/README.md). The [specification](docs/spec.md)
  is the normative reference for protocol and storage behaviour, and
  [the invariants](docs/testing/invariants.md) list what the tests enforce.
- For a change to on-disk or wire formats, open an issue first. Those formats are
  frozen and need a decision record under [`docs/design/adr/`](docs/design/adr/).
- Security problems: see the security policy (SECURITY.md). Do not open a public issue.
- Participation is governed by the Code of Conduct.

## Build and verify

Use the toolchain pinned in the presets: GCC 14 or Clang 19 with CMake and Ninja.

```bash
cmake --preset asan
cmake --build --preset asan
ctest --preset asan --no-tests=error
python3 scripts/lint/vesta_lint.py
scripts/verify/ci.sh
```

The `asan` preset runs AddressSanitizer and UndefinedBehaviorSanitizer. A change
is ready for review when all of these pass locally. CI runs the same checks plus
ThreadSanitizer, clang-tidy and the fuzz smoke tests.

## Code rules

- C++23. Errors are returned as `std::expected`, not thrown across module boundaries.
- Comments are limited to file headers (`// <module>: <purpose>`), spec links
  (`// SPEC: spec.md#<anchor>`) and decision links (`// WHY(ADR-NNN): <one line>`).
  Do not leave `TODO` or `NOLINT` markers in code.
- Only the POSIX filesystem layer (`src/fs/posix_fs.cpp`) may call persistence
  syscalls such as `fsync`, `fdatasync`, `rename`, `unlink` or `O_CREAT`. The
  linter and `scripts/verify/syscall_guard.sh` enforce this.
- Public headers under `include/vesta/` and the fixtures under `tests/fixtures/`
  are frozen. Changing them needs a maintainer and a decision record.
- Keep changes focused. Do not mix refactors into a fix.

## Tests

- Every behavioural change needs a GoogleTest case. Crash-safety changes need a
  crash-sweep or invariant test, not only a unit test.
- Run `scripts/verify/readme_check.py` if you touch the README, and
  `scripts/docs/wiki.py --check` if you touch the headers or fixtures that feed
  `docs/reference/`.
- Check Markdown links with `python3 scripts/verify/check_md_links.py`.

## Commits and pull requests

- Commit subjects must match the pattern in `.githooks/commit-msg`
  (`T###`, `ops` or `docs` followed by `: `). Enable the hooks with
  `git config core.hooksPath .githooks`.
- Write the subject in the imperative and say why in the body when it is not obvious.
- Each pull request is one squash-merged change, with a description of what
  changed, how it was verified, and the test result.
- Do not force-push a branch that has review in progress.

## Documentation

- Docs live under [`docs/`](docs/README.md). Put reader-facing pages in the folder
  that matches their purpose: architecture, design, testing, operations or reference.
- Pages in `docs/reference/` and `docs/testing/crash-report.md` are generated.
  Change the generator under `scripts/docs/`, not the output.
- User-visible changes go in [CHANGELOG.md](CHANGELOG.md) under `[Unreleased]`.

## License

By contributing you agree that your contribution is licensed under the
[Apache-2.0 License](LICENSE) that covers the project.
