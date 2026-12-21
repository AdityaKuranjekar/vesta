# The 4 Horsemen of Vibe Coding (Claude Code Setups)

## 1. gstack (Garry Tan)
- **Repo:** `https://github.com/garrytan/gstack`
- **Stars:** ~145,000+
- **Claude Code Install:**
  ```bash
  git clone https://github.com/garrytan/gstack.git ~/.claude/skills/gstack && cd ~/.claude/skills/gstack && ./setup --host claude
  ```
- **Core Rules / Skills:**
  1. `/office-hours`, `/plan-ceo-review`, `/plan-eng-review` — challenge assumptions and produce design docs before coding.
  2. `/careful`, `/freeze`, `/guard` — safety guardrails warning on destructive commands and locking edits to one directory.
  3. `/review` — adversarial edge-case and regression review.
  4. `/qa` — automated verification pass (browser/functional).
  5. `/ship` & `/land-and-deploy` — test-gated PR and release workflow.
- **C++ Storage Engine (Parallel Agents):** Use `/freeze` per worker so parallel agents cannot edit outside their assigned module (e.g., `src/wal/` vs `src/btree/`), `/careful` to block destructive `rm`/`git reset` on test data, and `/plan-eng-review` to lock header/ABI interfaces before fan-out.

## 2. pstack (Lauren Tan / `@poteto`, Cursor)
- **Repo:** `https://github.com/cursor/plugins/tree/main/pstack` (upstream) | `https://github.com/michael-denyer/pstack-claude` (Claude Code port)
- **Stars:** `cursor/plugins` ~20.6k–26.6k; `michael-denyer/pstack-claude` ~1,000+ `[unverified exact]`
- **Claude Code Install:**
  ```bash
  /plugin marketplace add cursor/plugins
  /plugin install pstack@cursor-plugins
  # Or via community port: npx open-pstack --only claude
  ```
- **Core Rules / Skills:**
  1. `poteto-mode` (`/pstack:poteto-mode`) — intent router mapping plain-language goals to structured engineering playbooks.
  2. `architect` — forces codebase inspection and architecture planning before implementation.
  3. TDD loop — enforces test-first development rather than blind code generation.
  4. `arena` — deep verification gate before marking a task complete.
- **C++ Storage Engine (Parallel Agents):** Route each parallel subsystem task through `poteto-mode` -> `architect` -> TDD so agents write GoogleTest/Catch2 unit tests (e.g., crash-recovery, page-split invariants) first and pass `arena` verification (ASan/TSan/UBSan) before merge.

## 3. "MacBook Skill" -> `mattpocock/skills` (Mishearing of "Matt Pocock Skills")
- **Resolution:** "MacBook skill" is a phonetic mishearing of **Matt Pocock's `skills`**. Nearby ~200k–350k-star skill repos: `mattpocock/skills` (~345k–353k), `obra/superpowers` (~320k–340k), `anthropics/skills` (~210k).
- **Repo:** `https://github.com/mattpocock/skills` (alt: `https://github.com/obra/superpowers`, `https://github.com/anthropics/skills`)
- **Stars:** ~345,000–353,000
- **Claude Code Install:**
  ```bash
  npx skills@latest add mattpocock/skills
  # Then in Claude Code: /setup-mattpocock-skills
  ```
- **Core Rules / Skills:**
  1. `wayfinder` — maps codebase layout and domain concepts before planning.
  2. `grill-me` / `grill-with-docs` — interrogates the design to expose edge cases before writing code.
  3. `to-spec` & `to-tickets` — converts validated plans into granular specs and tickets.
  4. `implement-spec` — executes tickets in isolated git worktrees via subagents.
  5. `retro` & `handoff` — turns repeated agent mistakes into automated checks/linters and compacts session state.
- **C++ Storage Engine (Parallel Agents):** `to-spec` + `to-tickets` + `implement-spec` directly solves parallel C++ orchestration: decompose storage subsystems into isolated git worktree tickets, and use `retro` to convert recurring C++ pitfalls (e.g., lifetime bugs, missing `fsync`, lock ordering) into clang-tidy/CI checks.

## 4. Andrej Karpathy Setup (Behavioral Rules + "Second Brain" LLM Wiki)
- **Repos:**
  - Behavioral `CLAUDE.md`: `https://github.com/forrestchang/andrej-karpathy-skills` (redirects to `multica-ai/andrej-karpathy-skills`)
  - "Second Brain" LLM Wiki Gist: `https://gist.github.com/karpathy/442a6bf555914893e9891c11519de94f`
- **Stars:** `andrej-karpathy-skills` ~242,000; LLM Wiki gist ~53,100+
- **Claude Code Install:**
  ```bash
  /plugin marketplace add forrestchang/andrej-karpathy-skills
  /plugin install andrej-karpathy-skills@karpathy-skills
  # Or per-project CLAUDE.md:
  curl -o CLAUDE.md https://raw.githubusercontent.com/forrestchang/andrej-karpathy-skills/main/CLAUDE.md
  ```
- **Core Rules / Skills:**
  1. *Think Before Coding* — surface assumptions and tradeoffs explicitly.
  2. *Simplicity First* — reject over-engineering and speculative abstractions.
  3. *Surgical Changes* — touch only files/lines strictly required by the task.
  4. *Goal-Driven Execution* — define verifiable pass/fail criteria upfront.
  5. *LLM Wiki (`raw/` -> `wiki/`)* — immutable source docs synthesized into an agent-maintained, cross-linked markdown knowledge base with routine lint/health checks.
- **C++ Storage Engine (Parallel Agents):** *Surgical Changes* prevents merge conflicts across parallel C++ workers modifying shared headers; *Simplicity First* curbs template/abstraction bloat. A shared `wiki/` second brain stores canonical on-disk formats, WAL record schemas, and lock hierarchies so every parallel agent reads one consistent truth.
