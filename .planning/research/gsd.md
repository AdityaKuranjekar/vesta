# GSD (Get Shit Done) Framework for Claude Code

- **Repo:** `https://github.com/gsd-build/get-shit-done` (formerly `glittercowboy/get-shit-done`, by Lex Christopherson / TÂCHES)
- **Install:** `npx get-shit-done-cc@latest` (supports Claude Code, OpenCode, Gemini CLI, Codex; installs slash commands & agents into `~/.claude/` or `.claude/`)
- **Core Idea:** Spec-driven development + context engineering to prevent "context rot". All persistent state lives on disk in `.planning/`; orchestrator stays lean and spawns fresh 200k-token subagents per task/plan.
- **Directory Layout:** `.planning/{PROJECT.md, REQUIREMENTS.md, ROADMAP.md, STATE.md, config.json, research/, phases/XX-slug/{XX-CONTEXT.md, XX-RESEARCH.md, XX-NN-PLAN.md, XX-NN-SUMMARY.md, XX-UAT.md, XX-VERIFICATION.md}}`

## 1. `.planning/PROJECT.md`
High-level living vision and constraints loaded by planners/executors to keep alignment.
- **Sections:**
  - `# <Project Name>` + `## What This Is` (2-3 sentence product summary)
  - `## Core Value` (single-sentence north star / primary problem solved)
  - `## Requirements` — split into `### Validated` (shipped/proven, `✓`), `### Active` (current milestone hypotheses/features), `### Out of Scope` (explicit non-goals + rationale)
  - `## Context` (domain background, technical environment, user personas)
  - `## Constraints` (tech stack, timeline, budget, compatibility, dependencies)
  - `## Key Decisions` — Markdown table: `| Decision | Rationale | Outcome |` (`Pending` / `✓ Good` / `✗ Revisit`)

## 2. `.planning/REQUIREMENTS.md`
Scoped deliverables with strict milestone boundaries and phase traceability.
- **REQ-ID Format:** Category prefix + 2-digit number (e.g., `AUTH-01`, `API-02`, `UI-03`) or sequential `REQ-01` / `REQ-001`.
- **Sections:**
  - `## v1 Requirements` — grouped by category (`### Authentication`, etc.) with checkboxes: `- [ ] **AUTH-01**: User can sign up with email/password`
  - `## v2 Requirements` — deferred features acknowledged during scoping (`- **AUTH-05**: SSO / SAML`)
  - `## Out of Scope` — table `| Feature | Reason |` to block scope creep & hallucinations
  - `## Traceability` — 1-to-1 mapping of every v1 REQ-ID to a roadmap phase:
    ```markdown
    | Requirement | Phase | Status |
    |-------------|-------|--------|
    | AUTH-01 | Phase 1 | Pending |
    ```

## 3. `.planning/ROADMAP.md`
Master execution blueprint mapping requirements to sequential phases, plans, and waves.
- **Sections:**
  - `## Overview` (1-paragraph milestone arc)
  - `## Phases` (checklist summary: `- [ ] **Phase 1: Foundation** - Auth & DB schema`)
  - `## Phase Details` — per-phase block:
    - `### Phase N: <Name>`
    - `**Goal**:` Observable outcome (what users/system can do, not a task list)
    - `**Depends on**:` `Nothing (first phase)` or `Phase N-1`
    - `**Requirements**:` `[AUTH-01, AUTH-02]`
    - `**Success Criteria** (what must be TRUE):` numbered list of verifiable behavioral truths
    - `**Plans**:` count + list of plan files (`- [ ] 01-01-PLAN.md — <summary> (Wave 1)`)
  - `## Progress` — table: `| Phase | Plans Complete | Status | Completed |`

## 4. `.planning/STATE.md`
Project short-term memory on disk; read first on every command/reset (`/clear`) for instant recovery.
- **Sections:**
  - `## Project Reference` (1-line pointer to `PROJECT.md`, core value, current focus)
  - `## Current Position` (`Phase: N of M`, `Plan: X of Y`, `Status: Executing`, `Last activity: YYYY-MM-DD`, ASCII progress bar)
  - `## Performance Metrics` — **Velocity** (`Total plans completed`, `Average duration`, `Total execution time`) + per-phase table (`| Phase | Plans | Total | Avg/Plan |`)
  - `## Accumulated Context` — `### Decisions` (key architectural choices with phase tags), `### Pending Todos`, `### Blockers/Concerns`
  - `## Session Continuity` (`Last session: <timestamp>`, `Stopped at: <exact plan/task>`, `Resume file: None | .continue-here.md`)

## 5. `XX-NN-PLAN.md` (YAML Frontmatter + XML Tasks)
Atomic execution spec (typically 2-3 tasks per plan, sized to stay under ~50% of a 200k context window).
- **YAML Frontmatter:**
  ```yaml
  ---
  phase: 01-foundation
  plan: 01
  type: execute          # execute | tdd
  wave: 1                # execution wave number (1, 2, 3...)
  depends_on: []         # prior plan IDs required before this plan runs
  files_modified: [src/validate.js, src/validate.test.js]
  autonomous: true       # false if plan contains human checkpoints
  must_haves:            # goal-backward verification criteria
    truths: ["HMAC-SHA256 signatures verified in constant time"]
    artifacts: [{ path: "src/validate.js", provides: "validateSignature" }]
    key_links: [{ from: "src/routes.js", to: "src/validate.js", via: "import" }]
  ---
  ```
- **Body Sections:** `<objective>`, `<execution_context>`, `<context>` (`@file` refs), `<tasks>`, `<verification>`, `<success_criteria>`, `<output>` (path to `XX-NN-SUMMARY.md`).
- **XML Task Format:**
  ```xml
  <task type="auto">
    <name>Task 1: Create validateSignature core function</name>
    <files>src/validate.js, src/validate.test.js</files>
    <action>Use crypto.createHmac('sha256', secret).update(rawBody).digest('hex'). Compare with crypto.timingSafeEqual() — never ===.</action>
    <verify>npm test src/validate.test.js</verify>
    <done>Signature verification passes unit tests with constant-time comparison.</done>
  </task>
  ```
- **Task Types:** `type="auto"` (autonomous code/file work), `type="tdd"` (adds `<behavior>` for Red-Green-Refactor), `type="checkpoint:human-verify"` (pauses for manual UI/functional check), `type="checkpoint:decision"` (pauses for user choice), `type="checkpoint:human-action"` (pauses for external manual step like OAuth/secrets).

## 6. Core Commands & Lifecycle
- `/gsd:new-project` (alias `/gsd-new-project`): Deep scoping interview → optional parallel domain research (`gsd-project-researcher`) → generates `PROJECT.md`, `REQUIREMENTS.md`, `ROADMAP.md`, `STATE.md`, `config.json`.
- `/gsd:discuss-phase <N>`: Captures grey-area preferences/decisions into `XX-CONTEXT.md` before planning.
- `/gsd:plan-phase <N>`: Spawns `gsd-phase-researcher` (`XX-RESEARCH.md`) → `gsd-planner` (creates `XX-NN-PLAN.md` files with `wave` & `depends_on`) → `gsd-plan-checker` (verifies plan covers `must_haves` & requirements, loops up to 3x).
- `/gsd:execute-phase <N>`: Runs all plans in phase wave-by-wave via parallel `gsd-executor` subagents, then runs `gsd-verifier` (goal-backward check against `must_haves` → `XX-VERIFICATION.md`).
- `/gsd:verify-work <N>`: Conversational UAT — extracts deliverables, asks user pass/fail per item (`XX-UAT.md`); on failure spawns `gsd-debugger` + generates gap-closure plans (`--gaps`).
- **Other key commands:** `/gsd:progress`, `/gsd:quick`, `/gsd:pause-work`, `/gsd:resume-work`, `/gsd:map-codebase`, `/gsd:complete-milestone`.

## 7. Wave-Based Parallel Subagent Execution
- **Dependency Graph → Waves:** During `plan-phase`, `gsd-planner` assigns `wave: 1` to independent plans (`depends_on: []`, disjoint `files_modified`) and `wave: k+1` to plans depending on wave `k`.
- **Fresh Context Per Plan:** In `execute-phase`, the main orchestrator (~10-15% context used) spawns one `gsd-executor` subagent per plan in Wave 1 simultaneously (parallel `Task` calls), each starting with a fresh 200k-token window.
- **Isolation & Atomic Commits:** Each executor reads only `STATE.md` + its `PLAN.md` + `@context` files, executes `<task>` blocks sequentially, runs `<verify>`, makes an atomic git commit per task (`feat(XX-NN): ...`), and writes `XX-NN-SUMMARY.md`.
- **Wave Barrier:** Orchestrator waits for all Wave 1 executors to finish, updates `STATE.md`, then launches Wave 2 in parallel. Plans with `autonomous: false` pause at checkpoints for user input before resuming.
