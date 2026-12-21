# Vesta — Agent Guide

Vesta is a C++23 durable, deterministic, single-node embedded log/storage engine.
It enforces strict crash-safety invariants, explicit error handling (`std::expected`),
and reproducible builds across GCC 14 and Clang 19 (debug, ASan, TSan, fuzz).

## Where Truth Lives
| Area | Source of Truth |
|---|---|
| Vision, scope, requirements | `.planning/PROJECT.md`, `.planning/REQUIREMENTS.md` |
| Task packets & amendments | `.planning/ROADMAP.md`, `.planning/STATE.md` |
| Protocol & storage spec | `docs/spec.md` (cite `#anchors`) |
| Safety invariants & ADRs | `docs/invariants.md`, `docs/adr/` |

## Core Engineering Rules (Karpathy)
1. **Think before coding**: state assumptions, surface ambiguity, never guess silently.
2. **Simplicity first**: write the minimum code needed; no speculative abstractions.
3. **Surgical changes**: touch only files required by the task; no drive-by refactors.
4. **Goal-driven execution**: define verifiable checks and iterate until green.

## Worker Rules
- Read ONLY your assigned task packet(s), cited `docs/spec.md` anchors, and amendments.
- Work in your assigned WSL2 worktree (`/home/aditya/vesta-wt/<name>`) on your own branch.
- Code style (D-12): C++23, no `TODO`/`NOLINT`, comments only for file headers (`// <mod>: <purpose>`), `// SPEC: spec.md#<anchor>`, or `// WHY(ADR-NNN): <1 line>`.
- Commit format: `^(T[0-9]{3}|ops|docs): <what and why>`. Never push, touch `main`, or force.

## Never-List
- NEVER call persistence syscalls (`fsync`, `fdatasync`, `rename*`, `unlink*`, `O_CREAT`) outside `src/fs/posix_fs.cpp`.
- NEVER edit frozen paths (`include/vesta/**`, `tests/fixtures/**`) unless `ALLOW_FROZEN=1` (lead only).
- NEVER add AI attribution (`Co-Authored-By`, `Generated-by`, etc.) to commits or code.
- NEVER build or run repo commands under `/mnt/c`; always run inside WSL2 (`/home/aditya/...`).

## Build & Verify
```bash
cmake --preset debug && cmake --build --preset debug && ctest --preset debug --no-tests=error
scripts/verify/ci.sh
```
