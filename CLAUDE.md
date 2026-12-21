@AGENTS.md

## Lead-Only Rules
- Frozen paths (`include/vesta/**`, `tests/fixtures/**`) may only be modified by the lead with `ALLOW_FROZEN=1`.
- Merge verified worker branches with `git merge --no-ff` inside WSL2, then remove the worktree.
- Coordinate cross-family reviews and maintain `.planning/STATE.md`.
