# Vesta

> GSD project file. Read this first in every session, then `STATE.md`, then the current phase in `ROADMAP.md`.
> Source of truth for *what* and *why*. `REQUIREMENTS.md` = what must be true. `ROADMAP.md` = how, in executable task packets. `STATE.md` = where we are.
> Deep spec this file condenses: `../final.md` (sections 4–7 are normative for byte formats, ordering and invariants). If this file and `final.md` disagree, this file wins; record the change in Key Decisions.

## What This Is

Vesta is a crash-safe, versioned state store for AI agent workflows, written in C++20. One server process (`vestad`) stores per-session state (keys → ordered lists of opaque bytes), large payloads as content-addressed blobs, and named checkpoints. Every mutation is written to a checksummed write-ahead log and `fsync`ed **before** the client hears "saved". After a crash, `vestad` rebuilds exactly the acknowledged state.

Second idea, tested by simulation: while an agent is paused on a tool call, should its payload **stay in RAM** (lifecycle retention) or be **prefetched just before resume**? Vesta compares both against LRU, GDSF and ARC at equal charged memory budgets on deterministic traces. Inspired by NVIDIA's Dynamo write-up on agentic inference; no affiliation or adoption claimed.

## Core Value

**A confirmed write is never lost, and an unconfirmed write is never silently doubled.** If everything else is cut, this stays: WAL + group commit + recovery + crash tests (INV-1…INV-5, INV-8, INV-9).

## Who It Is For

| Audience | What they need to see | Where they see it |
|---|---|---|
| Owner (Aditya) | A system they can explain line by line in an interview | Walkthrough notes, `docs/` |
| Senior systems engineers / tech leads | Correctness under faults, honest numbers, clean code | README hero GIF, crash report, Grafana, CI badges, ADRs |
| Recruiters (C++ / storage / infra roles) | A shipped, tested, documented v1.0.0 | GitHub release, LinkedIn posts 1–4 |
| Agent framework devs | A durable backend for checkpoints | Python SDK + LangGraph-style demo |

## Requirements Summary

Full list with IDs, acceptance and traceability: `REQUIREMENTS.md`.

### Validated
(None yet. Requirements move here only with linked evidence: test name + SHA + artifact.)

### Active (v1, single node)
- Durable WAL with group commit, CRC32C, fail-closed on I/O error (DUR-*)
- Versioned sessions with CAS, ordered patches, checkpoints, tombstones (SES-*)
- Idempotent retries by operation ID with bounded window (IDM-*)
- Length-prefixed JSON wire protocol, AUTH per tenant, strict limits (NET-*, SEC-*)
- Snapshots, recovery, torn-tail vs corruption (REC-*)
- Content-addressed blobs + mark-sweep GC (BLB-*)
- Byte-bounded tenant cache: LRU, GDSF, ARC, lifecycle retention, prefetch (CCH-*)
- Crash harness: `Fs` model + LazyFS + negative control (TST-*)
- Simulation S1–S6, benchmarks, plots (SIM-*)
- Python SDK, Docker, Prometheus/Grafana, CI, README, demo recordings (OPS-*, SHW-*)

### v1.1 (gated on v1 release)
- Primary/follower replication, sync/async ACK, snapshot catch-up, fenced promotion (REP-*)

### Out of Scope
| Not doing | Why |
|---|---|
| Workflow execution / replay engine | Temporal/Restate do this; Vesta is storage |
| Exactly-once external side effects | Impossible in general; Vesta exposes ambiguity and supports reconciliation (INV-16) |
| Multi-session transactions | One session per mutation keeps the WAL commit unit simple (ADR-004) |
| Automatic failover / Raft | v1.1 is manual fenced promotion; Raft is a month-3+ stretch |
| Vector search, inference, LLM memory editing | Different product |
| Internet-facing service, TLS | Loopback / private Docker network only |
| Windows-native build or `/mnt/c` workspace | NTFS/9P break fsync + rename semantics |

## Context

- **Hardware:** Acer Predator Helios Neo 16, i7 (28 threads in WSL2), 32 GB RAM, RTX 4060, 2 × 500 GB SSD. WSL2 Ubuntu 24.04, kernel 6.18, native ext4, `/dev/fuse` present (LazyFS OK). Docker Engine inside Ubuntu; Docker Desktop stopped.
- **Workspace:** repo lives at `~/vesta` inside WSL2. Never `/mnt/c` or `/mnt/d`. Check: `df -T ~/vesta | grep ext4`.
- **Budget:** ₹0 incremental. Free tiers only (GitHub Actions, local Prometheus/Grafana, local llama.cpp optional).
- **Build mode:** Multi-agent sprint in Herdr. Mixed fleet (Claude + Codex + Antigravity), see Key Decisions D-01 and `ROADMAP.md` §Fleet.
- **Prior art in this folder:** `final.md` (normative spec), `Vesta_Master_Plan_v2.md`, `review.md` (audit), `sections/*.md` (drafts), `inputs/brief.md`. Ops pattern borrowed from `../EY_Techathon` (`team-ops` skill: one task per branch `wbs/<wbs>-t###-slug`, tasks/decisions/handoffs folders, pre-commit path guard, commit-msg hook rejecting AI attribution).
- **Research packets** (read only the one you need): `.planning/research/gsd.md` (GSD templates), `stacks.md` (gstack / superpowers skills), `cpp.md` (toolchain, presets, CI, fsync rules), `fastexec.md` (parallel low-token execution), `showcase.md` (portfolio artifacts).

## Constraints

| Constraint | Rule | Check |
|---|---|---|
| Language | C++20, GCC 14 + Clang 19 on Ubuntu 24.04 | `cmake --preset debug` |
| Persistence syscalls | Only `src/fs/posix_fs.cpp` may call `fsync/fdatasync/rename/unlink/open(O_CREAT)` | `scripts/verify/syscall_guard.sh` (grep gate in CI) |
| fsync failure | Fatal: stop the write path, never retry fsync in place (Rebello et al., ATC '20) | INV-4 |
| Formats | WAL v1 / snapshot v1 byte layouts exactly as `final.md` §5 | INV-8 golden fixtures |
| Interfaces | `include/vesta/**` frozen after Phase 2 gate; changes need an ADR + owner OK | pre-commit path guard |
| Dependencies | Only: standalone Asio 1.30.2, GoogleTest 1.15.2, Google Benchmark 1.9.0, google/crc32c 1.1.2, OpenSSL 3 (SHA-256), nlohmann/json 3.11.3 (or hand parser, D-07). New deps need owner OK | `vcpkg.json` / FetchContent diff review |
| Honesty | No number in README/posts without a script + SHA + `machine.txt`. Simulated cold tier labelled "simulated" | SHW gate |
| Git | Branch per task `wbs/<phase>.<n>-t###-slug`; serialized merges; **no Co-Authored-By or any AI attribution** in commits/PRs | `.githooks/commit-msg` |
| Cost | Cheapest model that passes the task's verify command (see ROADMAP §Fleet). Codex quota is scarce: Codex only on tasks marked `codex` | STATE.md budget table |

## Key Decisions

| ID | Decision | Rationale | Status |
|---|---|---|---|
| D-01 | **Mixed fleet** supersedes final.md ADR-014 (Claude-only). Opus lead; Codex `gpt-6.3-astra` for hardest core + adversarial review; Claude Sonnet for core/service builders; Antigravity Gemini 4 Neon for tooling, bench, docs, research, UI screenshots; Haiku for mechanical edits | Spread token load across 3 subscriptions; independent model family as reviewer catches correlated mistakes | Accepted (owner request 21 Dec 2026) |
| D-02 | GSD layout: `.planning/{PROJECT,REQUIREMENTS,ROADMAP,STATE}.md` + `.planning/phases/NN-*/NN-MM-PLAN.md` generated from ROADMAP packets | Fresh context per task; state survives sessions | Accepted |
| D-03 | Wave 0 freezes all public headers + golden test fixtures + CTest names before any parallel builder starts | Parallel workers code against frozen contracts → no merge conflicts, no "thinking" about interfaces | Accepted |
| D-04 | Single node v1; replication v1.1 gated on v1 tag (final.md ADR-001) | Crash correctness first | Accepted |
| D-05 | Single WAL writer, post-sync publication = linearization point (ADR-005) | One durable order | Accepted |
| D-06 | fsync/fdatasync error ⇒ write path closed, process stays up read-only, `HEALTH` = degraded; restart required | fsyncgate semantics; dirty pages may be marked clean after EIO | Accepted |
| D-07 | JSON: hand-written strict parser in `src/net/json.cpp` (reject duplicates, unknown fields, bad UTF-8, noncanonical base64) instead of nlohmann | nlohmann accepts duplicate keys silently; strictness is a requirement (NET-04) and fuzz target | Accepted |
| D-08 | Build in WSL2 `~/vesta`; `.planning/` copied there in Phase 0 and from then on lives in the repo | fsync semantics | Accepted |
| D-09 | Repo public from day 1, Apache-2.0 | Verifiability for posts | Accepted |
| D-10 | Deterministic simulation: every crash/bench run takes `--seed`; failures print a one-line repro | VOPR/FoundationDB style; reproducible screenshots | Accepted |
| D-12 | **Enforcement over comments.** ~99% of code comments banned (only file header, `// SPEC:` and `// WHY(ADR-NNN):`). Every agent rule is a lint rule (`scripts/lint/vesta_lint.py` VL001–VL015 + `-Werror` + clang-tidy) whose message names the root cause and the fix. No suppressions without an ADR. Recurring review findings become new rules | Comments go stale, aren't read, aren't enforceable, and give agents an excuse to skip the hard fix (mentor's practice from her team). Lint is checked on every commit | Accepted |
| D-11 | ADR-001…ADR-014 in final.md §8 carry over (ADR-014 replaced by D-01) | Already audited | Accepted |

## Definition of Done (whole project, v1.0.0)

1. `git clone && scripts/demo/all.sh` runs S1–S6 green on a clean WSL2 box in under 10 minutes.
2. CTest lists INV-1…INV-12 and INV-16; all pass under debug, asan, tsan; CI badge green.
3. LazyFS run + negative control archived under `benchmarks/results/<sha>/`.
4. Cache grid CSV + 6 charts + `machine.txt` committed; losing cells shown.
5. README hero GIF, Grafana screenshot, architecture SVG, crash report; tag `v1.0.0` with notes.
6. Owner walkthrough notes for `src/fs`, `src/wal`, `src/storage` committed in `docs/walkthroughs/`.

---
*Last updated: 2026-12-21 — initial GSD conversion of final.md with mixed-fleet execution plan.*
