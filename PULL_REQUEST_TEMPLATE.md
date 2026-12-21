## Summary

<!-- What changed, and why. Link the issue or ADR this addresses. -->

Closes #

## Type of change

- [ ] Bug fix (no behaviour change for correct use)
- [ ] Feature (new capability, no change to existing guarantees)
- [ ] Durability, recovery, or on-disk format change (requires an ADR under `docs/adr/`)
- [ ] Refactor, performance, or tooling (no functional change)
- [ ] Documentation only

## How it was verified

<!-- Paste the commands you ran and the results. -->

- [ ] `cmake --preset asan && cmake --build --preset asan && ctest --preset asan` passes
- [ ] `python3 scripts/lint/vesta_lint.py` passes
- [ ] New or changed behaviour has a GoogleTest test (and a fuzz target or invariant check if it touches parsing or recovery)
- [ ] Benchmark numbers in the README are unchanged, or updated from the result files in the same PR

## Checklist

- [ ] One logical change in this PR; the commit message is in the form `type: summary`
- [ ] Public interfaces in `include/vesta/**` and the spec in `docs/spec.md` are updated if behaviour changed
- [ ] Documentation under `docs/` and the README are updated if behaviour changed
- [ ] No generated files, local build output, or secrets are included
