# Fast Parallel AI Build Execution (Low-Token Recipe)

## 1. Proven Patterns & References
- **Anthropic — Building Effective Agents** (Dec 2024, https://www.anthropic.com/research/building-effective-agents): Prefer composable workflows over autonomous loops; use **Orchestrator-Workers** for parallel file edits, **Evaluator-Optimizer** for bounded review gates, and strict tool/output contracts.
- **Anthropic — Multi-Agent Research System** (Jun 2025, https://www.anthropic.com/engineering/multi-agent-research-system): Parallel subagents with isolated contexts outperform single-agent runs (90.2% on internal evals) at ~15x token overhead *unless* constrained by explicit effort budgets, clear task boundaries, and condensed handoffs; pass file paths/artifacts, not raw transcripts.
- **GSD ("Get Shit Done") Waves** (`gsd-build/get-shit-done`, https://github.com/gsd-build/get-shit-done): Anti-"context rot" architecture. Decompose into atomic task specs; group independent tasks into **waves**; spawn fresh context per task; commit atomically per task (`--no-verify` inside workers, run hooks once per wave gate).
- **OpenAI Codex Cloud Tasks** (https://developers.openai.com/codex, https://agents.md/): Isolated sandboxes per task, pre-warmed repo environments, repo-root `AGENTS.md` with exact build/test commands, asynchronous parallel fan-out, diff-only PR review.
- **Stub-First Frozen Interfaces (Wave 0)**: Author & freeze all types, interfaces, API schemas, and header files in Wave 0 before fanning out. Workers implement *against* frozen contracts—eliminates cross-agent coordination and merge conflicts.
- **Golden Tests First (TDD Gate)**: Write failing characterization/golden tests in Wave 0 (or paired with stubs). Workers iterate against a deterministic `verify` command until exit code 0; no subjective "looks done".
- **Tiny Context Packets**: Feed each worker ONLY its YAML packet + the exact files listed in `read_only` and `owned_files`. Never paste full repo trees, chat history, or unrelated modules.
- **Git Worktrees per Task**: Zero file-lock contention; each parallel agent gets its own working tree and branch.

## 2. Wave Execution & Git Worktree Commands
```bash
# Wave 0: freeze stubs + golden tests on base branch (git >= 2.25)
git checkout -b build/wave-0 && git commit -m "chore: freeze stubs & golden tests"

# Wave N fan-out: 1 worktree + 1 branch per parallel task
git worktree add -b feat/t01 ../wt-t01 build/wave-0
git worktree add -b feat/t02 ../wt-t02 build/wave-0

# Inside each worker: atomic commit (skip slow hooks; run at wave gate)
git add <owned_files> && git commit --no-verify -m "feat(t01): implement <scope>"

# Wave N gate: merge, run full suite once, prune worktrees
git checkout build/wave-0
git merge --no-ff feat/t01 feat/t02 -m "merge: wave 1"
<full_test_and_lint_cmd>
git worktree remove ../wt-t01 ../wt-t02 && git branch -d feat/t01 feat/t02
```

## 3. Task Packet Template (YAML)
```yaml
id: t01
wave: 1
depends_on: [t00-stubs]
goal: "Implement JWT token verifier matching frozen AuthVerifier interface"
owned_files:          # EXCLUSIVE write scope; touching anything else fails gate
  - src/auth/verifier.ts
read_only:            # Minimal context to load (frozen stubs + golden test)
  - src/auth/types.ts
  - tests/auth/verifier.golden.test.ts
constraints:
  - "No new dependencies; pure Node 20 crypto"
  - "Max 120 LOC; preserve exact exported signatures in src/auth/types.ts"
done_checks:
  - "All tests in verifier.golden.test.ts pass"
  - "Zero TypeScript errors in src/auth/verifier.ts"
verify_cmd: "npx vitest run tests/auth/verifier.golden.test.ts && npx tsc --noEmit"
max_iterations: 3
token_budget: 25000
```

## 4. Prompt Templates
### Worker Prompt (Fresh Context)
```text
You are a scoped build worker. Execute ONLY the attached YAML task packet.
Rules:
1. Read ONLY `read_only` and `owned_files`. Do NOT explore the repo.
2. Edit ONLY `owned_files`. Never modify frozen stubs, tests, or lockfiles.
3. Run `verify_cmd` after edits. Stop immediately on exit 0 (max `max_iterations` tries).
4. Commit owned files with `git commit --no-verify -m "feat(<id>): <summary>"`.
5. Reply in <=5 lines: status (PASS|BLOCKED), commit SHA, verify exit code, blockers if any.
```

### Reviewer Gate Prompt (Diff-Only, Cheap/Fast Model)
```text
Review ONLY `git diff build/wave-0...HEAD` against the attached YAML task packet.
Check strictly:
1. Scope: Only `owned_files` modified?
2. Contract: Frozen types/interfaces untouched and honored?
3. Quality: No dead code, hardcoded secrets, or bypassed tests (`skip`/`only`/mocked SUT)?
4. Verify: Confirm `verify_cmd` output shows exit 0.
Output ONLY JSON: {"verdict":"APPROVE"|"REJECT","issues":["file:line - concrete fix"]}
```

## 5. Rules That Cut Tokens (50–80% Reduction)
- **Model tiering**: Strong model for Wave 0 (architecture, stubs, golden tests) + Reviewer escalations; fast/cheap model (e.g. Flash/Haiku/Mini) for Wave 1..N workers implementing against frozen stubs.
- **No repo exploration**: Pre-list exact file paths and line ranges in the packet; ban `find`/`grep`/`ls -R` in worker prompts.
- **Diff-only reviews**: Pass `git diff --unified=3` to reviewers, never whole files.
- **Truncate test output**: Pipe `verify_cmd` to last 40 lines on failure (`2>&1 | tail -n 40`); suppress passing test noise (`--reporter=dot` / `-q`).
- **Fresh context per task**: Never reuse a worker session across tasks; zero accumulated history prevents quadratic input-token growth.
- **Batch wave hooks**: Run linters, typecheck, and integration tests *once* at the wave merge gate, not inside every parallel worker.
- **Hard stop caps**: Enforce `max_iterations: 3` and `token_budget`; escalate blocked tasks to orchestrator instead of letting workers loop.

## 6. Anti-Patterns
- **Shared working directory**: Parallel agents editing the same checkout cause race conditions, corrupt git index (`.git/index.lock`), and flaky tests.
- **Unfrozen interfaces in parallel**: Two workers inventing mismatched DTOs/types guarantees merge hell and rework waves.
- **Chatty orchestrator-worker loops**: Passing full tool logs or prose summaries between agents burns tokens fast; pass commit SHAs + pass/fail JSON only.
- **Overlapping `owned_files`**: Any shared file (e.g. `index.ts`, `package.json`, `routes.ts`) in the same wave causes merge conflicts—centralize barrel/registry edits in Wave 0 or a dedicated final wave.
- **Vague done-checks**: "Make sure auth works" triggers endless exploration; every packet needs a single deterministic `verify_cmd`.
- **No reviewer gate**: Workers occasionally game tests (`.skip`, weakened assertions, `as any`); a cheap diff-only reviewer catches this before merge.
