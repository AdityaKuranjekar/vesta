# Claude Code Skill Packs for C++20 Storage Server

Comparison of 4 Claude Code skill/plugin ecosystems mapped to building a C++20 storage server (WAL, LSM/B+Tree, io_uring/epoll, concurrency, crash recovery).

---

## 1. `gstack` (Garry Tan)
- **Repo:** https://github.com/garrytan/gstack (requires `git` + `bun`)
- **Install (local):**
  ```bash
  git clone --single-branch --depth 1 https://github.com/garrytan/gstack.git ~/.claude/skills/gstack && cd ~/.claude/skills/gstack && ./setup
  ```
- **Install (team/repo-enforced):**
  ```bash
  (cd ~/.claude/skills/gstack && ./setup --team) && ~/.claude/skills/gstack/bin/gstack-team-init required
  ```
- **Phase Mapping (C++20 Storage Server):**
  - **Plan:** `/plan-ceo-review` (challenge scope/SLOs, durability vs. throughput trade-offs), `/plan-eng-review` (Staff Eng spec review: lock-free paths, memory alignment, fsync/crash semantics, edge cases), `/autoplan` (condensed multi-review pass), `/office-hours`
  - **Implement:** No dedicated coding-loop skill (relies on base Claude Code + destructive-command guard)
  - **Test:** `/qa` (CLI/API/integration test execution & edge-case repro; web-browser checks via `/browse` are mostly unused for a headless C++ server unless testing metrics/admin UI)
  - **Review:** `/review` (deep production-bug audit: UB, lifetime/dangling refs, race conditions, error paths; fixes trivial issues inline)
  - **Ship:** `/ship` or `/gstack-ship` (sync `main`, run tests/reviews, push, open PR with audit evidence); `/retro` (post-sprint process tuning)
- **Token Cost Notes:**
  - **High.** Chaining `/plan-ceo-review` -> `/plan-eng-review` -> `/review` -> `/qa` -> `/ship` loads large `SKILL.md` prompts + state files and burns context rapidly.
  - **Mitigation:** Use `/autoplan` to collapse planning passes; install subsets via `./setup --pack <name>` instead of loading all skills.

---

## 2. `pstack` (Lauren Tan / `@poteto` — Claude Code Ports)
- **Repos:** Upstream Cursor origin by `@poteto`; Claude Code ports:
  - https://github.com/michael-denyer/pstack-claude (plugin marketplace + npm `@michael-denyer/pstack-claude`)
  - https://github.com/PickleBoxer/pstack (per-skill `skills` CLI packaging)
- **Install (`pstack-claude`, recommended):**
  ```text
  /plugin marketplace add michael-denyer/pstack-claude
  /plugin install pstack@pstack-claude
  ```
  - CLI alternative: `npm install -g @michael-denyer/pstack-claude`
- **Install (`PickleBoxer/pstack`, selective):**
  ```bash
  npx skills add PickleBoxer/pstack/skills/principle-prove-it-works
  npx skills add PickleBoxer/pstack/skills/principle-boundary-discipline
  ```
- **Phase Mapping (C++20 Storage Server):**
  - **Plan:** `/poteto-mode` (master router: selects playbook from prompt), `how` / `why` (deep codebase investigation before editing), `architect` (multi-file boundary design: storage engine vs. network layer)
  - **Implement:** `principle-boundary-discipline` (validate wire/RPC inputs at edge, keep core engine pure/invariants trusted), `principle-encode-lessons-in-structure` (turn recurring C++ bugs into `static_assert`, clang-tidy/ASAN/TSAN rules)
  - **Test:** `principle-prove-it-works` (ban "it compiles" claims; require deterministic repro/test output), `create-verification-skill` (scaffolds repo-local `verify` loop for ctest/sanitizers/fuzzers)
  - **Review:** `interrogate`, `show-me-your-work`, `reframe` (forces evidence-backed diffs and minimal changes)
  - **Ship:** No built-in PR/release automation (pair with `commit-commands` or `gstack-ship`)
- **Token Cost Notes:**
  - **Medium.** `/poteto-mode` dynamically routes to only the needed playbook/principles rather than loading a monolithic chain, but `how`/`why` investigation + strict verification loops add extra read/exec turns.

---

## 3. `obra/superpowers` (Jesse Vincent)
- **Repo:** https://github.com/obra/superpowers (15 core skills)
- **Install (Claude Code plugin, recommended):**
  ```text
  /plugin marketplace add obra/superpowers-marketplace
  /plugin install superpowers@superpowers-marketplace
  ```
  - Or official registry: `/plugin install superpowers@claude-plugins-official`
  - Or CLI / manual: `npx skills add obra/superpowers --skill superpowers --agent claude-code` or `git clone https://github.com/obra/superpowers.git ~/.claude/skills/superpowers`
- **Phase Mapping (C++20 Storage Server):**
  - **Plan:** `brainstorming` (Socratic spec refinement), `writing-plans` (bite-sized 2-5 min tasks with exact file paths, C++ signatures, and `ctest` commands), `using-git-worktrees` (clean branch/build isolation)
  - **Implement:** `executing-plans` (batched with human checkpoints), `subagent-driven-development` (fresh subagent per task in dependency-ordered parallel waves), `dispatching-parallel-agents`
  - **Test:** `test-driven-development` (strict RED-GREEN-REFACTOR; write failing GTest/Catch2 test before C++ impl), `systematic-debugging` (4-phase root-cause protocol; critical for memory corruption, deadlocks, WAL replay bugs), `verification-before-completion` (must run and pass suite before claiming done)
  - **Review:** `requesting-code-review` / `receiving-code-review` (two-stage subagent gate: spec compliance first, then code quality rated Critical/Important/Minor)
  - **Ship:** `finishing-a-development-branch` (final test verification, merge/PR, worktree cleanup)
- **Token Cost Notes:**
  - **Medium-High, but predictable.** Fresh subagents per task prevent single-session context rot (huge win for large C++ builds/logs).
  - **Key rule:** Turn count beats token price—cheap models take 2-3x more turns and cost more overall. Use mid/high-tier for prose-to-C++ and reviews; cheap tier only for pure transcription plans. Pass build/test artifacts via files, never paste raw logs into dispatch prompts.

---

## 4. Anthropic Official Skills & Plugins
- **Repos / Marketplace:**
  - Skills repo: https://github.com/anthropics/skills
  - First-party plugin marketplace: `claude-plugins-official` (built-in to Claude Code)
- **Install (plugins, inside Claude Code):**
  ```text
  /plugin install feature-dev@claude-plugins-official
  /plugin install code-review@claude-plugins-official
  /plugin install commit-commands@claude-plugins-official
  ```
- **Install (`anthropics/skills`):**
  ```text
  /plugin marketplace add anthropics/skills
  /plugin install example-skills@anthropic-agent-skills
  ```
  - Manual: `git clone https://github.com/anthropics/skills.git && cp -r skills/<name> ~/.claude/skills/`
  - CLI: `npx skills add anthropics/skills`
- **Phase Mapping (C++20 Storage Server):**
  - **Plan:** `/feature-dev` (`code-explorer` maps existing C++ modules/CMake; `code-architect` designs structural changes)
  - **Implement:** `/feature-dev` (executes planned changes step-by-step)
  - **Test:** No dedicated TDD/sanitizer skill (rely on `obra/superpowers` or project `CLAUDE.md`)
  - **Review:** `code-review@claude-plugins-official` (parallel read-only agents score diff findings by confidence to filter false positives) + `/feature-dev`'s `code-reviewer`
  - **Ship:** `commit-commands@claude-plugins-official` (conventional commits, push, PR creation)
- **Token Cost Notes:**
  - **Low-Medium.** `SKILL.md` files load on demand. `code-review` and `feature-dev` spawn parallel subagents (moderate burst cost, low main-context bloat); `commit-commands` is near-zero overhead.

---

## Recommended C++20 Storage Server Stack
- **Primary Engine:** `obra/superpowers` (TDD, `systematic-debugging`, `writing-plans`, `subagent-driven-development`, `using-git-worktrees`).
- **Design & Review Overlay:** `gstack` (`/plan-eng-review`, `/review` only—skip `/browse`) OR Anthropic `code-review@claude-plugins-official`.
- **Verification Discipline:** `pstack`'s `principle-prove-it-works` + `create-verification-skill` (wire up ASan/UBSan/TSan + crash-recovery tests).
- **Ship:** Anthropic `commit-commands@claude-plugins-official` or `gstack`'s `/ship`.
