# Project State

## Project Reference
See: `.planning/PROJECT.md` (updated 2026-12-21)
**Core value:** A confirmed write is never lost, and an unconfirmed write is never silently doubled.
**Current focus:** Phase 0 — Bootstrap (not started). Planning complete; awaiting owner go.

## Current Position
Phase: 0 of 8 (Bootstrap)
Plan: 0 of 12 in current phase
Status: Ready to execute
Last activity: 2026-12-21 — GSD files created from final.md; research packets in `.planning/research/`; Astra 6.3 (Codex) review requested.

Progress: [░░░░░░░░░░░░░░░░░░░░] 0% (0 / 78 plans)

## Next Action (exact)
1. Lead opens WSL2 Ubuntu terminal in Herdr, runs T001 commands (ROADMAP Phase 0).
2. Lead executes T002–T011 serially, commits each as `T0NN: …`.
3. Lead executes Phase 1 (T020 headers) and spawns HK for T021–T023 in parallel.
4. Update this file after every merge: Current Position, the plan table row, Velocity.

## Fleet Status
| Helper | Program / model | Address | State | Current task |
|---|---|---|---|---|
| lead | Claude Opus 5.5 | t143 | active | planning |
| astra-gm | Codex gpt-6.3-astra | t144 | idle | — |
| gsd, stacks, cpp, showcase, fastexec, horsemen | Antigravity Gemini 4 Neon | t145–t149, t14b | done (research) | — |

## Budget / Quota
| Pool | Status 2026-12-21 | Rule |
|---|---|---|
| Codex (ChatGPT plan) | **< 5% of 5 h window left** | Only AX-marked tasks; if < 10% at task start ⇒ fallback CS; recheck with `/status` |
| Claude (Max) | OK | Opus = lead only; Sonnet builders; Haiku mechanical |
| Antigravity (Google AI Pro) | OK | Tooling, research, scripts, screenshots |

## Performance Metrics
**Velocity:** plans completed 0 · avg duration — · total execution —

| Phase | Plans | Done | Total time | Avg/plan | Lost to BLOCKED |
|---|---|---|---|---|---|
| 0 | 12 | 0 | — | — | — |
| 1 | 6 | 0 | — | — | — |
| 2 | 8 | 0 | — | — | — |
| 3 | 10 | 0 | — | — | — |
| 4 | 9 | 0 | — | — | — |
| 5 | 9 | 0 | — | — | — |
| 6 | 9 | 0 | — | — | — |
| 7 | 7 | 0 | — | — | — |
| 8 | 6 | 0 | — | — | — |

## Task Board (update on every state change)
States: READY → LEASED → IMPLEMENTED → REVIEW → VERIFIED → MERGED · BLOCKED · FAILED

| Task | Phase.Wave | Agent | Branch | State | SHA | Verify result |
|---|---|---|---|---|---|---|
| T001–T012 | 0 | L | main | READY | | |
| T020–T025 | 1 | L / HK | wbs/1.0-* | READY (after P0) | | |

## Gates
| Gate | Condition | State |
|---|---|---|
| G0 repo | ci.sh green, 5 presets, placeholders listed, hooks + lint selftest | open |
| G1 freeze-A | headers + fixtures + test skeletons + ADRs committed; frozen guard on | open |
| G2 foundations | INV-7 (frame/json), INV-8, UT-CRASHFS, UT-ORACLE, fuzz 60 s × 3 | open |
| G3 durable + **interface freeze** | INV-1,2,4,5,6 asan; INV-2,5 tsan; negative control caught; SDK quickstart | open |
| G4 recovery | INV-1,3,9,10,11; LazyFS 20 seeds archived | open |
| G5 cache/sim | INV-12; grid CSV + charts | open |
| G6 demos | demo/all.sh, INV-16, Grafana, GIFs | open |
| G7 release | README check, crash report, owner walkthroughs, tag v1.0.0 | open |
| G8 v1.1 | INV-13,14,15; S7 | open |

## Accumulated Context

### Decisions
- [P-] D-01 mixed fleet (Claude + Codex Astra 6.3 + Antigravity) replaces final.md ADR-014.
- [P-] D-03 Wave 0 freezes headers/fixtures before parallel work.
- [P-] D-06 fsync error ⇒ write path closed, degraded health, restart to recover.
- [P-] D-07 hand-written strict JSON parser.
- [P-] D-12 enforcement over comments: VL001–VL015 lint rules with root-cause messages; no suppressions.

### Pending Todos
- Run Astra 6.3 review after 08:37 reset (prompt queued in t144; check status bar shows gpt-6.3-astra, it showed GPT-6-Luna) → `.planning/research/astra-review.md`, merge new findings as R44+.
- Confirm repo name `vesta` is free on owner's GitHub.
- Verify pstack Claude port repo exists before install (research marked port repos; upstream is Cursor-first).
- Decide whether to install the "4th horseman" (Karpathy-style guidelines) — see `research/horsemen.md`.
- Pin ubuntu:24.04 image digest at T252.

### Blockers / Concerns
- Codex quota nearly exhausted today → AX tasks T101/T151 default to CS until quota resets.
- LazyFS cannot run on GitHub Actions (no FUSE) → local-only, documented as such.
- Owner must do walkthroughs (T302) personally; it cannot be delegated — interview credibility depends on it.

### Owner checkpoints
- [ ] Approve plan (this file set)
- [ ] Approve ADR-001…015 (end of Phase 1)
- [ ] Walkthrough fs.md · wal.md · storage.md (Phase 7)
- [ ] Approve LinkedIn post 1 (Phase 7)

## Session Continuity
Last session: 2026-12-21 (planning)
Stopped at: plan reviewed (Sonnet, R1–R43 integrated); Astra 6.3 review queued for after Codex reset 08:37
Resume file: None
