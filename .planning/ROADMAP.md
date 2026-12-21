# Roadmap: Vesta

> **Execution rule:** an agent never designs here. Every task below is a packet: exact files, exact signatures, exact verify command, exact done line. If a packet is ambiguous, the worker stops and reports `BLOCKED: <question>`; it does not guess. The lead fixes the packet, not the worker.
> Normative byte/ordering detail: `../final.md` §5–§7 (cite lines, never re-derive).

## Overview

Nine phases. Phase 0–1 are serial and done by the lead (they freeze everything parallel work depends on). Phases 2–6 run in **waves** of 3–6 parallel workers in separate git worktrees. Phase 7 ships v1.0.0 and the LinkedIn evidence. Phase 8 is v1.1 replication. Target wall clock: **v1 ≈ 12–16 h of agent time across 2 sittings; v1.1 ≈ 5 h**. Gates decide, not the clock.

Critical path: `P0 repo` → `P1 headers+fixtures` → `P2 Fs+WAL codec` → `P3 writer/commit` → `P4 recovery/blobs` → `P5 cache+sim` → `P6 demos` → `P7 release`. Never cut crash tests. Cut order if late: Grafana styling → ARC → prefetch variant → flamegraph → v1.1.

## Phases

- [ ] **Phase 0: Bootstrap** — repo, toolchain, hooks, skills, CI skeleton, CTest placeholders
- [ ] **Phase 1: Contracts freeze (Wave 0)** — all public headers, golden fixtures, test skeletons, ADRs
- [ ] **Phase 2: Foundations** — PosixFs, CrashFs, CRC32C, WAL codec, frame + strict JSON, oracle, fuzzers
- [ ] **Phase 3: Durable commit** — writer, group commit, CAS, publication, retry table, server ops, SDK ⇒ **interface freeze gate**
- [ ] **Phase 4: Recovery & blobs** — snapshot, recovery, blob store, GC, GET_BLOB, metrics, LazyFS
- [ ] **Phase 5: Cache & simulation** — counting allocator, 5 policies, quotas, tracegen, DelayedFs, bench grid, plots
- [ ] **Phase 6: Demos & observability** — S1–S6 scripts, ambiguous-tool demo, Docker, Grafana, full CI, recordings
- [ ] **Phase 7: Release v1.0.0** — README, assets, crash report, walkthroughs, LinkedIn drafts, tag
- [ ] **Phase 8: v1.1 Replication** — peer stream, sync/async ACK, catch-up, fenced promotion, S7

---

## Fleet (who runs what)

Run in Herdr from the lead session (Claude Opus = **lead**, address `$HC_TERMINAL_ID`). Launch with the `team` skill commands. Model ids verified on this PC 21 Dec 2026 (`~/.codex/models_cache.json`, `agy models`).

| Code | Program + exact launch | Use for | Never use for |
|---|---|---|---|
| **L** | Claude Opus 5.5 (this session) | Phase 0–1, merges, core diff review, packet fixes, STATE.md | Bulk code |
| **CS** | `claude --model sonnet --effort high --permission-mode auto` | Core: `src/fs`, `src/wal`, `src/storage` | Docs, scripts |
| **SM** | `claude --model sonnet --effort medium --permission-mode auto` | Service: `src/session`, `src/net`, `src/cache`, `src/metrics`, `apps/`; harness | — |
| **HK** | Agent subagent `model: haiku` or `claude --model haiku` | Mechanical: fixtures to files, CMake target lists, renames, README tables | Anything with concurrency |
| **AX** | `codex --no-daemon -a on-request -m gpt-6.3-astra -c model_reasoning_effort=high` | Hardest core (writer batch/publish, recovery torn-tail) **or** adversarial review of every `src/wal` `src/storage` merge | Routine work (quota is scarce; fall back to CS if quota < 10%) |
| **AN** | `agy.exe --model "Gemini 4 Neon (Medium)" -i="<packet>"` (`--mode auto` when owner said auto) | Tooling: Docker, compose, Grafana JSON, CI YAML, Python SDK, tracegen, plots, VHS tapes, Playwright screenshots, web research | `src/fs`, `src/wal`, `src/storage` |
| **AH** | `agy.exe --model "Gemini 4 Hydrogen (Low)" -i="<packet>"` | Lint fixes, format, small doc edits | Logic |
| **RV** | `claude --model sonnet --effort high` fresh context, or AX | Reviewer of a branch it did not write | Writing code |

Concurrency cap: **≤ 6 workers per wave** (28 threads; each build uses `-j4`: set `CMAKE_BUILD_PARALLEL_LEVEL=4` in every worker env).

### Skills to install in Phase 0 (once)
| Pack | Command | Used in |
|---|---|---|
| GSD | `npx get-shit-done-cc@latest` (choose Claude Code, local) | `/gsd:progress`, `/gsd:execute-phase N`, `/gsd:verify-work N` |
| superpowers | `/plugin marketplace add obra/superpowers-marketplace` then `/plugin install superpowers@superpowers-marketplace` | `test-driven-development`, `systematic-debugging`, `verification-before-completion`, `using-git-worktrees` |
| gstack (horseman 1) | `git clone --depth 1 https://github.com/garrytan/gstack.git ~/.claude/skills/gstack && cd ~/.claude/skills/gstack && ./setup --host claude` | `/plan-eng-review` once at end of Phase 1; `/freeze <dir>` at the start of every Claude worker (locks edits to its packet's directory); `/careful` for all workers; `/review` on core merges; `/retro` after Phase 7 |
| pstack (horseman 2) | `/plugin marketplace add cursor/plugins` then `/plugin install pstack@cursor-plugins` (fallback port: `michael-denyer/pstack-claude`) | `principle-prove-it-works` for every worker; `arena` as a pre-review self-check on core tasks |
| Matt Pocock skills (horseman 3, the "MacBook skill") | `npx skills@latest add mattpocock/skills` then `/setup-mattpocock-skills` | `grill-me` on the Phase 1 headers (with gstack review); `to-tickets` to turn a phase table into PLAN.md files when L doesn't hand-copy; `retro` after each phase **turns repeated mistakes into new VL lint rules** (pairs with D-12) |
| Karpathy guidelines + LLM Wiki (horseman 4) | `curl -o docs/karpathy-rules.md https://raw.githubusercontent.com/forrestchang/andrej-karpathy-skills/main/CLAUDE.md`; fold its 4 rules into AGENTS.md (≤ 8 lines) | *Think before coding*, *simplicity first*, *surgical changes*, *goal-driven execution* = the worker contract. "Second brain" = `.planning/` (GSD) plus `docs/wiki/` (formats, lock order, ordering rules): **generated** from headers/fixtures by `scripts/docs/wiki.py` so it can't go stale (D-12) |
| Anthropic | `/plugin install code-review@claude-plugins-official commit-commands@claude-plugins-official` | Reviewer gate |
| Local (already here) | `systematic-debugging`, `verification-before-completion`, `team`, `orchestrate`, `dataviz`, `humanizer`, `hyperframes`/`brag` | Debug, done-claims, fleet, charts, posts, launch video |

Token rule for skills: workers load **only** the skill named in their packet `skills:` field.

---

## Execution protocol (applies to every task)

### Packet → PLAN.md
For each phase the lead runs `/gsd:plan-phase N` **or** (faster, no planner tokens) copies each packet below into `.planning/phases/NN-<slug>/NN-MM-PLAN.md` using this exact template:

```markdown
---
phase: 02-foundations
plan: 03
type: tdd                     # execute | tdd
wave: 1
depends_on: [01-02]
files_modified: [src/wal/codec.cpp, tests/unit/wal/codec_test.cpp]
autonomous: true
agent: CS                     # fleet code
skills: [test-driven-development]
must_haves:
  truths: ["INV-8 passes under debug and asan"]
  artifacts: [{path: src/wal/codec.cpp, provides: "vesta::wal::encode_record, decode_record"}]
---
<objective>one line from packet</objective>
<context>@include/vesta/wal/codec.h @tests/fixtures/wal/ @../final.md#L165-L191</context>
<tasks>
<task type="tdd"><name>…</name><files>…</files><behavior>…</behavior><action>…</action><verify>…</verify><done>…</done></task>
</tasks>
<output>.planning/phases/02-foundations/02-03-SUMMARY.md</output>
```

### Worker prompt (paste verbatim, then the PLAN.md path)
```
You are a Vesta build worker. Read AGENTS.md, then ONLY the files in your PLAN's <context> and files_modified.
Do not explore the repo (no ls -R, find, broad grep). Do not edit anything outside files_modified.
Do not change include/vesta/** or tests/fixtures/** (frozen) — if they are wrong, stop: BLOCKED: <why>.
Loop: write/adjust test → implement → run <verify> and `scripts/lint/vesta_lint.py --changed` (pipe through `2>&1 | tail -40`) → max 3 failed loops, then BLOCKED.
A lint error is the rule: fix the root cause its message names. Never suppress it, never add an explanatory comment instead.
Commit on your branch: `T###: <what and why>` — no Co-Authored-By, no AI attribution lines.
Write NN-MM-SUMMARY.md: status PASS|BLOCKED, commit SHA, verify command + last 10 lines of output, risks (≤3 lines).
Report: hc send <lead> "T### PASS <sha>" or "T### BLOCKED <reason>". Reply ≤ 5 lines. Do not start agents.
```

### Reviewer prompt
```
Review ONLY `git diff main...<branch>` against <PLAN path>. Check in order:
1 scope (only files_modified), 2 frozen headers untouched, 3 must_haves truths, 4 races/lifetimes/bounds,
5 fsync + publication ordering (core only, cite final.md lines), 6 error paths and fail-closed, 7 tests not weakened (no skip, no loosened asserts).
Run the <verify> command yourself. Output JSON only:
{"verdict":"APPROVE"|"REJECT","issues":["file:line — fix"],"verify_exit":0}
```

### Merge gate (lead, one branch at a time)
1. `scripts/verify/scope.sh <branch> <PLAN>` — diff ⊆ files_modified.
2. Reviewer verdict APPROVE (core paths: RV **and** AX, or L if AX quota low).
3. `git merge --no-ff <branch>` on `main` in the lead checkout → `scripts/verify/ci.sh` (full: debug, asan, tsan, tidy, sdk).
4. Fail ⇒ `git reset --hard ORIG_HEAD` (lead only, own merge), packet back to worker with the failing tail.
5. Pass ⇒ update STATE.md row, tick REQUIREMENTS traceability with SHA.
6. `git worktree remove ../vesta-T###` after merge.

### Branch, worktree, ID conventions
- Task IDs `T001…T999` (phase ranges: P0 T001–T019, P1 T020–T049, P2 T050–T099, P3 T100–T149, P4 T150–T199, P5 T200–T249, P6 T250–T299, P7 T300–T329, P8 T330–T399).
- Branch `wbs/<phase>.<wave>-t###-<slug>`; worktree `~/vesta-wt/T###` (`git worktree add ~/vesta-wt/T### -b <branch> main`).
- Build dir inside worktree `build/<preset>`; ccache shared at `~/.cache/ccache` (`CCACHE_DIR`), so parallel builds reuse objects.

### Enforcement over comments (rules live in lint, not prose)
Comments go stale, nobody reads them, and they let an agent explain away doing the hard thing. Prose can't be enforced. So Vesta **bans ~99% of code comments**, and every rule an agent must follow is a **lint rule whose error message names the root cause and the right fix**. AGENTS.md stays short because the linters carry the rules.

- **Allowed comments only:** (a) one-line file header `// <module>: <purpose>`; (b) `// SPEC: final.md L<from>-L<to>` linking code to the normative spec; (c) `// WHY(ADR-NNN): <≤ 1 line>` for a decision with an ADR. Everything else fails `VL001`.
- **Tool:** `scripts/lint/vesta_lint.py` (stdlib Python, < 400 lines, runs in < 2 s) + compiler-enforced rules. It runs in `ci.sh`, in the pre-commit hook on staged files, and in the worker's verify loop (`scripts/lint/vesta_lint.py --changed`). Output format: `file:line: VLnnn <problem>. Root cause: <why this is wrong here>. Fix: <the right change>. Do not suppress.`
- **No suppressions:** `NOLINT`, `// NOLINT`, `#pragma GCC diagnostic ignored`, `GTEST_SKIP` after the task that owns it (tracked in `tests/EXPECTED_TESTS.txt`), `[[maybe_unused]]` on a Status are all lint errors. Only L can add an entry to `scripts/lint/allowlist.txt`, and only with an ADR id.

| Rule | Detects | Message (root-cause oriented) |
|---|---|---|
| VL001 | Comment other than the 3 allowed forms | "Comments go stale and aren't enforced. If this explains *what*, rename/extract so the code says it. If it is a rule, add a lint rule or a test. If it is a decision, write an ADR and use `// WHY(ADR-NNN)`." |
| VL002 | `fsync/fdatasync/rename/unlink/O_CREAT/pwrite` outside `src/fs/posix_fs.cpp` | "Persistence must go through `fs::Fs` so CrashFs can model loss. Call `File::sync_data`/`Fs::rename` instead. A direct syscall makes INV-1 blind to this path." |
| VL003 | Discarded `Status`/`Result` (also `[[nodiscard]]` on both types + `-Werror=unused-result`) | "An ignored I/O error turns a failed write into an acknowledged one. Propagate it, or close the write path (D-06)." |
| VL004 | `catch (...)` without rethrow, or empty catch | "Swallowed errors hide fail-closed bugs. Catch the specific type and convert to `Status`." |
| VL005 | Retry loop around `sync_data`/`sync_all` | "Linux may mark pages clean after EIO; a retried fsync can falsely succeed (Rebello et al., ATC '20). Fail closed instead." |
| VL006 | `std::rand`, `time(nullptr)`, `std::chrono::system_clock::now()` outside `Clock` | "Untestable time and randomness break seeded repro (D-10). Inject `Clock&` / seeded `std::mt19937_64`." |
| VL007 | `sleep_for` / `usleep` in `tests/` | "Sleeps make flaky tests. Use FakeClock or a CrashFs hook to reach the state deterministically." |
| VL008 | Raw `new`/`delete`, `malloc` outside `src/cache/arena.cpp` | "Use RAII (`std::make_unique`). Cache memory must go through the counting arena or CCH-01 accounting is wrong." |
| VL009 | Native struct `memcpy`/`reinterpret_cast` in `src/wal`, `src/net` | "On-disk/wire formats are byte-defined (final.md §5). Encode with explicit LE/BE shifts so layout can't depend on padding or endianness." |
| VL010 | Edits to `include/vesta/**` or `tests/fixtures/**` on a worker branch | "Interfaces and fixtures are frozen (D-03). If the contract is wrong, stop and report BLOCKED with the failing case; the lead amends it with an ADR." |
| VL011 | Test weakened: assertion removed or changed `EXPECT_EQ`→`EXPECT_NE/TRUE`, `DISABLED_` prefix, tolerance widened (diff-aware) | "Tests encode invariants. Fix the code so the original assertion holds." |
| VL012 | Log/metric call containing `token`, `payload`, `session_id` args | "Secrets and payloads must never reach logs (SEC-03). Log the tenant-dir id and sizes only." |
| VL013 | Mutex held across `Fs`/`File` call (heuristic: `lock_guard`/`unique_lock` scope contains `->sync`/`write_at`) | "Disk I/O under the publication lock stalls every reader (final.md L195). Stage, release, then do I/O." |
| VL014 | `TODO`/`FIXME`/`XXX` | "TODOs are unenforced promises. Open a task in ROADMAP (T###) or finish it now." |
| VL015 | Function > 60 lines or file > 500 lines in `src/` | "Long units hide ordering bugs and cost agents tokens to read. Extract named steps that mirror the spec's numbered list." |

Compiler-side: `-Wall -Wextra -Wpedantic -Werror -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Wold-style-cast -Werror=unused-result`; clang-tidy checks `bugprone-unused-return-value`, `bugprone-unchecked-optional-access`, `concurrency-mt-unsafe`, `cppcoreguidelines-owning-memory`. Each new recurring review finding becomes a new VL rule within the same phase (the review loop turns lessons into lint, never into comments).

### Token-saving rules (enforced by the prompt)
- Packets list files; workers never search. Test output piped to `tail -40`. Reviewers get diffs, not files.
- Fresh session per task. No worker reads `final.md` whole; only cited line ranges.
- Lint/format/tidy run once at the merge gate, not inside workers (workers run only their `verify`).
- Hard cap 3 failed verify loops → BLOCKED (cheaper than flailing). Lead escalates effort one notch on retry.

---

## Phase Details

### Phase 0: Bootstrap
**Goal:** An empty but buildable repo in `~/vesta` on ext4 where `scripts/verify/ci.sh` passes and CTest lists every invariant as a placeholder.
**Depends on:** Nothing. **Executor:** L (serial; ~45 min). **Requirements:** TST-06, OPS-05 (skeleton)
**Success Criteria:**
1. `df -T ~/vesta` shows ext4; `git log` has an initial commit without AI trailers.
2. `cmake --list-presets` shows debug, asan, tsan, fuzz, release; all five configure and build.
3. `ctest --preset debug -N` lists `INV-1 … INV-12`, `INV-16`, each a GoogleTest that currently `GTEST_SKIP()`s with "placeholder".
4. `.githooks/commit-msg` rejects a message containing `Co-Authored-By` (test: `scripts/verify/hook_selftest.sh`).
5. GitHub repo `vesta` public, CI workflow runs (skips allowed), Apache-2.0 LICENSE.

**Tasks (L, serial):**
| ID | Do exactly | Verify |
|---|---|---|
| T001 | WSL2: `sudo apt-get install -y build-essential g++-14 ninja-build cmake ccache pkg-config libssl-dev python3.12 python3-pip git curl fuse3 libfuse3-dev` + LLVM 19 via `wget -qO- https://apt.llvm.org/llvm.sh \| sudo bash -s -- 19` + `sudo apt-get install -y clang-19 clang-tidy-19 clang-format-19 lld-19 libclang-rt-19-dev`. Check `.wslconfig` has `memory=20GB processors=20`. | `g++-14 --version && clang++-19 --version && cmake --version` (≥3.28) |
| T002 | `mkdir ~/vesta && cd ~/vesta && git init -b main`; copy `.planning/` from `/mnt/d/Professional Work/Business/Vesta/.planning` and `final.md` → `docs/spec.md`. Create tree exactly as final.md §4 "Repository layout" (empty dirs get `.gitkeep`). | `df -T . \| grep ext4 && test -f docs/spec.md` |
| T003 | Top-level `CMakeLists.txt`: project(vesta CXX), **C++23** (`CMAKE_CXX_STANDARD 23`, needed for `std::expected`; we use a C++23 subset: `<expected>`, `std::span`, `std::byteswap`), `-Wall -Wextra -Wpedantic -Werror`, options `VESTA_ASAN`, `VESTA_TSAN`, `VESTA_FUZZ`, `VESTA_TEST_OMIT_SYNC`; FetchContent pinned: googletest v1.15.2, benchmark v1.9.0, google/crc32c 1.1.2, asio asio-1-30-2 (header-only INTERFACE target `asio::asio` with `ASIO_STANDALONE ASIO_NO_DEPRECATED`); `find_package(OpenSSL 3 REQUIRED)`. Libraries (empty sources OK): `vesta_fs vesta_wal vesta_storage vesta_session vesta_net vesta_cache vesta_metrics` + `vestad` + `vestactl`. `enable_testing()`; `tests/CMakeLists.txt` with helper `vesta_inv_test(N)` that registers CTest name `INV-N` running gtest filter `INV_N.*`. | `cmake --preset debug && cmake --build --preset debug` |
| T004 | `CMakePresets.json` v8 with presets debug (gcc-14), asan (clang-19, `-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer`), tsan (clang-19, `-fsanitize=thread`), fuzz (clang-19, `-fsanitize=fuzzer-no-link,address,undefined`), release (gcc-14, RelWithDebInfo); build + test presets for each; test presets set `ASAN_OPTIONS=abort_on_error=1:detect_leaks=1`, `UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1`, `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`, `output.outputOnFailure=true`. Base on `.planning/research/cpp.md` §2 but names as listed here. | `cmake --list-presets` shows 5 |
| T005 | `.clang-format` (Google, ColumnLimit 100, Standard c++20); `.clang-tidy` from cpp.md §3 but `WarningsAsErrors: ''` (gate counts *new* warnings via `scripts/verify/tidy_diff.sh`); `.editorconfig`; `.gitignore` (`build/`, `*.cast`, `benchmarks/results/*/tmp`). | `clang-format-19 --dry-run --Werror` on empty set |
| T006 | `scripts/verify/ci.sh`: `set -euo pipefail`; format check; for p in debug asan tsan: configure, build, `ctest --preset $p --no-tests=error`; `scripts/verify/tidy_diff.sh`; `scripts/verify/syscall_guard.sh` (grep `\b(fsync|fdatasync|rename|renameat|unlink|unlinkat|O_CREAT)\b` in `src/` excluding `src/fs/posix_fs.cpp` ⇒ fail); `python3 -m unittest discover sdk/python` if dir non-empty. Also `scripts/verify/scope.sh <branch> <plan>` (parse `files_modified` from PLAN frontmatter, compare to `git diff --name-only main...<branch>`). | `scripts/verify/ci.sh` exits 0 |
| T007 | Hooks from EY_Techathon pattern: `.githooks/commit-msg` rejects `/co-authored-by\|generated with claude\|anthropic\|🤖/i` and requires `^(T[0-9]{3}\|ops\|docs): `; `.githooks/pre-commit` blocks edits to `include/vesta/**` and `tests/fixtures/**` unless `ALLOW_FROZEN=1` (set only by L); `git config core.hooksPath .githooks`. | `scripts/verify/hook_selftest.sh` |
| T008 | `AGENTS.md` (≤ 60 lines): what Vesta is (3 lines), where truth lives table (PROJECT/REQUIREMENTS/ROADMAP/STATE, docs/spec.md, docs/invariants.md, docs/adr/), worker rules (copy of Worker prompt), never-list (no persistence syscalls outside posix_fs.cpp, no frozen edits, no AI attribution, no `/mnt/c`), build commands. `CLAUDE.md` = `@AGENTS.md` + lead-only section. | file exists, ≤ 60 lines |
| T009 | `.github/workflows/ci.yml` from cpp.md §5, adapted: jobs `gcc14-debug`, `clang19-asan`, `clang19-tsan`, `clang19-fuzz` (runs each `fuzz_*` 60 s if built), `python-sdk`, `guards` (syscall_guard + format); FetchContent cache via `actions/cache` on `build/_deps` keyed by `hashFiles('CMakeLists.txt')`; ccache. | push → Actions run green |
| T012 | `scripts/docs/wiki.py`: generates `docs/wiki/{wal_format,frame_format,lock_order,error_codes,metrics}.md` from `include/vesta/**` constants and `tests/fixtures/README.md`; `--check` fails if committed wiki differs from generated output (wired into ci.sh). It is the agents' shared knowledge base, and stays correct because it is generated. | `scripts/docs/wiki.py --check` |
| T011 (**run before T006**; R42) | `scripts/lint/vesta_lint.py` (no line cap; R39) implements VL001, VL002, VL004, VL006, VL007, VL010, VL012, VL014; VL003/VL008/VL015 are clang-tidy checks (`bugprone-unused-return-value`, `cppcoreguidelines-owning-memory`, `readability-function-size` LineThreshold 60) with the same root-cause text in `scripts/lint/messages.yaml` printed by `tidy_diff.sh`; VL011 is diff-aware in `scope.sh`; VL013 = review checklist item until a clang-tidy custom matcher exists. Original VL001–VL015 (see "Enforcement over comments"), `--changed` mode (git diff vs main), `--selftest` running `scripts/lint/cases/VLnnn_{bad,good}.cpp` pairs (each bad case must fire exactly its rule with its message; each good case must be clean). Wire into `ci.sh` and pre-commit. Add `[[nodiscard]]` to `Status`/`Result` in T020. | `scripts/lint/vesta_lint.py --selftest && scripts/lint/vesta_lint.py src tests` |
| T010 | Install skills (table above). `gh repo create vesta --public --source . --push`; LICENSE Apache-2.0; README stub (1 line + "under construction"). | `gh repo view vesta` |

---

### Phase 1: Contracts freeze (Wave 0)
**Goal:** Every interface and every byte-level expectation exists as a compiled header or a committed fixture, so parallel workers never decide an API.
**Depends on:** Phase 0. **Executor:** L writes headers (serial, ~90 min); HK generates fixture files in parallel from L's hex specs; one `/plan-eng-review` (gstack) pass at the end. **Requirements:** SHW-04 (ADRs)
**Success Criteria:**
1. `include/vesta/**` compiles with stub `.cpp` files that `throw std::logic_error("unimplemented")`; `ctest -N` unchanged.
2. `tests/fixtures/wal/*.bin`, `tests/fixtures/frames/*.bin`, `tests/fixtures/snapshot/*.bin` exist with a `README.md` giving each file's hex and meaning.
3. Every GoogleTest case named in REQUIREMENTS.md exists as an empty `TEST(INV_n, Case) { GTEST_SKIP() << "T###"; }` naming the task that will fill it.
4. ADR-001…ADR-015 in `docs/adr/` (ADR-001…013 from final.md §8, ADR-014 = mixed fleet (D-01), ADR-015 = hand strict JSON (D-07)).
5. Pre-commit hook now blocks `include/vesta/**` and `tests/fixtures/**`.

**Frozen interfaces (L writes these verbatim; workers implement them):**

```cpp
// include/vesta/common/status.h
namespace vesta {
enum class Code : uint8_t { kOk, kInvalidArgument, kNotFound, kAlreadyExists, kVersionConflict,
  kOpIdReused, kLimitExceeded, kBusy, kUnavailable, kOutcomeUnknown, kUnauthenticated,
  kFrameTooLarge, kBadFrame, kUnsupportedVersion, kCorruption, kIoError };
struct Status { Code code = Code::kOk; std::string msg; uint64_t current_version = 0;
  bool ok() const { return code == Code::kOk; } };
template <class T> using Result = std::expected<T, Status>;   // C++23 (R1)
[[nodiscard]] on Status and on every function returning Result
std::string_view code_name(Code);                              // "VERSION_CONFLICT" etc. (wire strings)
}
// include/vesta/fs/fs.h — the ONLY persistence seam
namespace vesta::fs {
class File { public: virtual ~File() = default;
  virtual Result<size_t> write_at(uint64_t off, std::span<const std::byte>) = 0; // may be short
  virtual Result<size_t> read_at(uint64_t off, std::span<std::byte>) = 0;
  virtual Status sync_data() = 0;      // fdatasync
  virtual Status sync_all() = 0;       // fsync
  virtual Result<uint64_t> size() = 0;
  virtual Status truncate(uint64_t) = 0; };
class Fs { public: virtual ~Fs() = default;
  virtual Result<std::unique_ptr<File>> open(const std::string& path, OpenMode) = 0; // kRead, kCreateExcl, kReadWrite
  virtual Status rename(const std::string& from, const std::string& to) = 0;
  virtual Status unlink(const std::string&) = 0;
  virtual Status sync_dir(const std::string& dir) = 0;
  virtual Status mkdir(const std::string&) = 0;
  virtual Result<std::vector<std::string>> list(const std::string& dir) = 0;
  virtual Result<bool> exists(const std::string&) = 0;
  virtual Status lock_exclusive(const std::string& lockfile) = 0; };
Status write_all(File&, uint64_t off, std::span<const std::byte>);   // loops short writes; error ⇒ return
Status atomic_publish(Fs&, const std::string& dir, const std::string& name,
                      std::span<const std::byte>);                    // tmp→sync_all→rename→sync_dir
std::unique_ptr<Fs> make_posix_fs();
}
// include/vesta/fs/crash_fs.h (test lib vesta_testfs)
namespace vesta::fs { class CrashFs final : public Fs { public:
  explicit CrashFs(uint64_t seed);
  void crash();                 // drop volatile bytes (keep random prefix per file, per seed) + volatile dir entries
  void arm_crash_at(uint64_t op_index);   // throw CrashPoint at the Nth persistence op
  void inject(FaultKind, uint64_t op_index);  // kShortWrite, kWriteEio, kSyncEio, kEnospc, kDirSyncEio
  uint64_t op_count() const;
  std::vector<std::string> trace() const;  // "write f 0 52", "sync_data f", "rename a b", "sync_dir d"
  /* Fs overrides */ }; }
// include/vesta/fs/delayed_fs.h — wraps Fs; read_at sleeps seek_ms + bytes/bw (fake or real clock)
// include/vesta/wal/format.h
namespace vesta::wal {
inline constexpr std::array<char,8> kSegMagic{'V','E','S','T','A','W','A','L'};
inline constexpr std::array<char,4> kRecMagic{'V','R','E','C'};
inline constexpr uint16_t kVersion = 1; inline constexpr uint16_t kSegHeaderLen = 48;
inline constexpr size_t kRecOverhead = 52;
struct SegmentHeader { std::array<std::byte,16> store_uuid; uint64_t first_seq; uint64_t epoch; };
struct RecordHeader { uint16_t kind; uint32_t total_size; uint64_t epoch; uint64_t seq;
                      std::array<std::byte,16> op_id; };
std::array<std::byte,48> encode_segment_header(const SegmentHeader&);
Result<SegmentHeader> decode_segment_header(std::span<const std::byte>);
std::vector<std::byte> encode_record(const RecordHeader&, std::string_view json_payload); // sets total_size
enum class DecodeOutcome { kOk, kNeedMore /*torn: short at EOF*/, kCorrupt };
struct Decoded { DecodeOutcome outcome; RecordHeader hdr; std::string_view payload; size_t consumed; };
Decoded decode_record(std::span<const std::byte> buf, bool at_eof, uint32_t max_record);
uint32_t crc32c(std::span<const std::byte>);                          // wraps google/crc32c
}
// include/vesta/wal/segment_writer.h  /  segment_reader.h
namespace vesta::wal {
class SegmentWriter { public:   // owns the active segment; all syscalls through fs::Fs
  static Result<SegmentWriter> create(fs::Fs&, std::string dir, SegmentHeader); // tmp→sync→rename→sync_dir
  Status append(std::span<const std::byte> encoded_record);   // write_all; no sync
  Status sync();                                              // File::sync_data
  uint64_t bytes() const; uint64_t next_seq() const; Status seal(); };
struct ReplayItem { RecordHeader hdr; std::string payload; };
struct ReplayResult { std::vector<ReplayItem> items; uint64_t truncate_at = 0; bool torn_tail = false; };
Result<ReplayResult> read_segments(fs::Fs&, const std::string& dir, uint64_t from_seq,
                                   uint64_t expect_epoch, const std::array<std::byte,16>& uuid);
}
// include/vesta/session/model.h
namespace vesta::session {
enum class Lifecycle : uint8_t { kIdle, kRunning, kWaitingTool, kComplete };
struct BlobRef { std::array<std::byte,32> sha256; uint64_t length; };
struct Item { std::variant<std::string, BlobRef> v; };
struct Version { uint64_t version; std::map<std::string, std::vector<Item>> state;
  Lifecycle lifecycle = Lifecycle::kIdle; std::optional<int64_t> expected_resume_at_ms; int64_t updated_at_ms; };
struct Patch { enum Kind { kSet, kAppend, kDeleteKey } kind; std::string key; std::optional<Item> value; };
struct CheckpointAction { enum Kind { kBind, kDrop } kind; std::string name; };
struct Mutation { enum Kind { kCreate, kCommit, kSetLifecycle, kDelete } kind;
  std::string tenant, session; uint64_t expected_version; std::array<std::byte,16> op_id;
  std::vector<Patch> patches; std::optional<CheckpointAction> checkpoint;
  std::optional<Lifecycle> lifecycle; std::optional<int64_t> expected_resume_at_ms;
  std::array<std::byte,32> request_fingerprint; };
struct MutationResult { uint64_t version; uint64_t wal_seq; };
// Pure function: the ONLY place transition rules live (used by writer AND replay AND reference model)
struct SessionState { std::deque<std::shared_ptr<const Version>> versions;   // newest last (R3)
  std::map<std::string, uint64_t> checkpoints; };
Result<SessionState> apply(const std::optional<SessionState>& current, bool tombstoned,
                           const Mutation&, int64_t now_ms, const Limits&);
SessionState prune(SessionState, uint32_t K);   // keep last K + all checkpointed; shared by engine, replay, ref model
std::string encode_wal_payload(const Mutation&, const MutationResult&, int64_t now_ms); // canonical JSON
struct WalEntry { Mutation m; MutationResult r; int64_t now_ms; };   // replay uses now_ms, never a clock (R4)
Result<WalEntry> decode_wal_payload(std::string_view);
}
// include/vesta/storage/engine.h
namespace vesta::storage {
struct Options { std::string dir; uint32_t batch_max_records = 64; uint32_t batch_max_us = 1000;
  uint32_t K = 8; uint64_t retry_horizon_R = 100000; uint64_t segment_max_bytes = 64 << 20;
  uint64_t blob_inline_threshold = 16 << 10; session::Limits limits; };
class Engine { public:
  static Result<std::unique_ptr<Engine>> open(fs::Fs&, Options);   // lock, validate, recover, publish
  // Async: completion called exactly once, after publication (or with error / kOutcomeUnknown)
  void submit(session::Mutation, std::function<void(Result<session::MutationResult>)> done);
  Result<session::Version> get(const std::string& tenant, const std::string& session,
                               std::optional<uint64_t> version, std::optional<std::string> checkpoint);
  Result<std::string> get_blob(const std::string& tenant, const std::string& session,
                               uint64_t version, const std::string& key, uint32_t item,
                               uint64_t off, uint64_t len);
  Status snapshot_now();            // used by tests and vestactl
  bool write_path_open() const;     // false after fail-closed
  Stats stats(const std::string& tenant) const;
  void shutdown(); };
}
// include/vesta/net/frame.h, json.h, server.h
namespace vesta::net {
struct Frame { uint8_t version; uint8_t kind; uint64_t request_id; std::string json; };
enum class FrameStatus { kOk, kNeedMore, kTooLarge, kBad, kUnsupported };
std::pair<FrameStatus, Frame> parse_frame(std::span<const std::byte>, size_t max_body, size_t* consumed);
std::vector<std::byte> encode_frame(const Frame&);
// Strict JSON: object of known fields only
struct JsonValue; Result<JsonValue> parse_strict(std::string_view, const JsonLimits&); // dup/unknown checked by schema
Result<session::Mutation> request_to_mutation(const JsonValue&, std::string_view tenant,
                                              std::string_view raw_bytes);
class Server { public: Server(storage::Engine&, cache::Cache&, Config); void run(); void stop(); };
}
// include/vesta/cache/cache.h
namespace vesta::cache {
struct Key { std::string tenant, session; uint64_t version; std::array<std::byte,32> digest; };
struct Hint { session::Lifecycle lifecycle; std::optional<int64_t> resume_at_ms; };
class CachePolicy { public: virtual ~CachePolicy() = default;
  virtual void on_insert(const Key&, uint64_t charged, double cost) = 0;
  virtual void on_hit(const Key&) = 0;
  virtual void on_hint(const std::string& tenant, const std::string& session, Hint, int64_t now) = 0;
  virtual std::optional<Key> victim(const std::string& tenant, int64_t now) = 0;
  virtual void on_erase(const Key&) = 0; };
std::unique_ptr<CachePolicy> make_lru(); std::unique_ptr<CachePolicy> make_gdsf();
std::unique_ptr<CachePolicy> make_arc(uint64_t cap); std::unique_ptr<CachePolicy> make_retention(RetentionParams);
class Cache { public: Cache(CacheConfig, std::unique_ptr<CachePolicy>, Loader, Clock&);
  Result<std::shared_ptr<const std::string>> get(const Key&);  // loads via Loader on miss
  void hint(const std::string& tenant, const std::string& session, Hint);
  CacheStats stats(const std::string& tenant) const; };
class Prefetcher { /* one low-priority thread; schedule(key, at_ms); cancel(session) */ };
}
// include/vesta/metrics/metrics.h — Counter, Gauge, Histogram(log buckets); Registry::render_prometheus()
```

**Phase 1 tasks:**
| ID | Agent | Do exactly | Verify |
|---|---|---|---|
| T020 | L | Write all headers above (+ `Limits`, `JsonLimits`, `Config`, `Stats`, `CacheConfig`, `RetentionParams`, `Clock` with `RealClock`/`FakeClock`, `OpenMode`, `FaultKind`) and stub `.cpp`s. | `cmake --build --preset debug` |
| T021 | L→HK | L writes hex specs in `tests/fixtures/README.md`: `wal/seg_header_v1.bin` (uuid 00..0f, first_seq 1, epoch 1), `wal/record_create.bin` (seq 1, op_id 0x11×16, payload `{"k":"create",...}` given verbatim), `wal/two_records.bin`, `frames/auth_req.bin`, `frames/commit_req.bin`, `frames/err_version_conflict.bin`, `snapshot/empty_v1.bin`. HK writes a Python generator `tests/fixtures/gen.py` (stdlib `struct` + `crc32c` pure-python table) that emits exactly those bytes. | `python3 tests/fixtures/gen.py --check` (regenerates, byte-equal) |
| T022 | HK | Create test skeleton files `tests/unit/{fs,wal,session,net,cache,metrics}/*_test.cpp`, `tests/crash/inv1_test.cpp … inv11`, `tests/integration/ops_test.cpp`, `tests/fuzz/{wal,frame,json,snapshot}_fuzz.cpp` with every GoogleTest case name from REQUIREMENTS.md as `GTEST_SKIP() << "T###"`; register via `vesta_inv_test`. | `ctest --preset debug -N` count == expected list in `tests/EXPECTED_TESTS.txt` |
| T023 | HK | `docs/adr/ADR-001.md…ADR-015.md` (Context/Decision/Consequences/Rejected, ≤ 25 lines each) from final.md §8 + D-01/D-07. `docs/invariants.md`: table INV → requirement IDs → test file → owning task. | `ls docs/adr \| wc -l` == 15 |
| T024 | L | Run gstack `/plan-eng-review` on `include/vesta/**` once; apply only fixes that change correctness; commit `T024: freeze interfaces`; enable frozen guard. | review notes in `.planning/phases/01-contracts/01-REVIEW.md` |

---

### Phase 2: Foundations
**Goal:** The storage seam, codec, wire parser and crash harness work in isolation and are fuzzed.
**Depends on:** Phase 1. **Requirements:** DUR-01, DUR-02, DUR-08, NET-01, NET-04, TST-01, TST-02, TST-05 (wal/frame/json), TST-07
**Success Criteria:**
1. `ctest --preset asan -R '^INV-(7|8)$'` passes (INV-7 only the frame/JSON cases; others still skip).
2. `UT-CRASHFS` and `UT-ORACLE` pass; CrashFs trace for "create segment" equals the golden op list.
3. `fuzz_wal_decode`, `fuzz_frame`, `fuzz_json` each run 60 s with 0 crashes; seed corpora committed.
4. `syscall_guard.sh` passes with real `posix_fs.cpp`.

**Wave 1 (5 parallel; T055 moved to wave 2 per R26):**
| ID | Agent | Files (exclusive) | Action | Verify |
|---|---|---|---|---|
| T050 | CS | `src/fs/posix_fs.cpp`, `src/fs/fs_util.cpp`, `tests/unit/fs/posix_fs_test.cpp` | Implement `make_posix_fs`: `open` with `O_CLOEXEC` (+`O_CREAT\|O_EXCL` for kCreateExcl, mode 0644); `write_at`=`pwrite` (EINTR retry, return short count); `sync_data`=`fdatasync`; `sync_all`=`fsync`; `sync_dir`=open dir `O_RDONLY\|O_DIRECTORY` + `fsync`; `lock_exclusive`=`flock(LOCK_EX\|LOCK_NB)` held for process life; errno→`kIoError` with errno name only (no path in msg). `write_all` loops until done or error. `atomic_publish` = `<name>.tmp` kCreateExcl (unlink stale tmp first) → write_all → sync_all → rename → sync_dir. | `ctest --preset asan -R UT-POSIXFS` |
| T051 | CS | `src/fs/crash_fs.cpp`, `tests/unit/fs/crash_fs_test.cpp` | Inode table: `durable` bytes + `volatile` overlay (map offset→bytes); dir table: durable entries + volatile ops log. `sync_data/sync_all` promote that inode's bytes (sync_all also size); `sync_dir` promotes that dir's pending create/rename/unlink in order. `crash()`: for each inode keep durable + a seed-chosen prefix of volatile writes in order (models partial persistence); dir entries revert to durable. `arm_crash_at(n)` throws `CrashPoint` before op n executes. Faults per `inject`. `trace()` strings exactly `"<op> <args>"`. Deterministic via `std::mt19937_64(seed)`. | `ctest --preset asan -R UT-CRASHFS` (cases: unsynced write lost, synced kept, rename without dir sync reverts, seed determinism) |
| T052 | CS | `src/wal/format.cpp`, `src/wal/crc.cpp`, `tests/unit/wal/format_test.cpp` (fills `INV_8.*`) | Encode/decode per final.md L165–L189 (LE via explicit byte shifts, no structs). `decode_record(buf, at_eof, max_record)` checks in this **exact order** (R2): (1) `buf.size() < 48` ⇒ kNeedMore only if the bytes present are a prefix-consistent header (magic bytes so far match), else kCorrupt; (2) magic, version, kind, header CRC32C over bytes 0–43 ⇒ fail = kCorrupt; (3) `total_size < 52 \|\| total_size > max_record` ⇒ kCorrupt; (4) `total_size > buf.size()` ⇒ kNeedMore; (5) body CRC ⇒ fail = kCorrupt. A corrupted `total_size` in a mid-file record must therefore be kCorrupt, never torn. Add cases `INV_8.SizeFieldFlipIsCorrupt`, `INV_9.SizeFlipMidFileStopsStartup`. | `ctest --preset asan -R '^INV-8$'` all 5 cases pass vs fixtures |
| T053 | SM | `src/net/frame.cpp`, `src/net/json.cpp`, `src/net/base64.cpp`, `tests/unit/net/*_test.cpp` (fills `INV_7.GoldenFrames`, `INV_7.StrictJson`) | Frame per final.md L147. Strict JSON recursive descent: objects/arrays/strings/`true`/`false`/`null`/integers only (no floats), depth ≤ limit, reject duplicate keys, invalid UTF-8 (overlong, surrogates D800–DFFF unpaired), control chars; u64 = canonical decimal string regex `^(0\|[1-9][0-9]{0,19})$` and ≤ 2^64−1; base64 padded std, reject non-canonical trailing bits. | `ctest --preset asan -R '^INV-7$'` (frame + JSON cases) |
| T054 | SM | `tests/support/oracle.{h,cpp}`, `tests/support/repro.{h,cpp}`, `tests/unit/support/oracle_test.cpp` | Oracle records `ack(op_id, version, seq)`, `inflight(op_id)`; `check(recovered)` ⇒ every acked present with same result; recovered extra ops ⊆ inflight and form a prefix by seq; message lists first diff. `repro.h`: `VESTA_SEED` env / `--seed=` flag parsing, `ReproGuard` printing `REPRO: ctest --preset <p> -R '<name>' -- --seed=<n>` on failure (gtest listener). | `ctest --preset debug -R 'UT-ORACLE\|UT-REPRO-LINE'` |
| T055 | AN | `tests/fuzz/*.cpp`, `tests/fuzz/corpus/**`, `scripts/fuzz/run_all.sh` | libFuzzer entry points calling `wal::decode_record(span, true)`, `net::parse_frame`, `net::parse_strict`; seed corpus = fixture files + 20 hand mutations each; `run_all.sh <secs>` runs each target with `-max_total_time`, `-rss_limit_mb=2048`, artifacts to `tests/fuzz/crashes/`. | `cmake --preset fuzz && cmake --build --preset fuzz && scripts/fuzz/run_all.sh 60` |

**Wave 2 (after T050, T051, T052, T053; R26):** T055 (fuzz) runs here, then:
| T056 | CS | `src/wal/segment_writer.cpp`, `src/wal/segment_reader.cpp`, `tests/unit/wal/segment_test.cpp` (fills `INV_3.SegmentCreateOrder`) | `create`: name `<first_seq>.wal`; tmp → write header → sync_all → rename → sync_dir (assert CrashFs trace equals `["open d/1.wal.tmp","write ... 0 48","sync_all","rename d/1.wal.tmp d/1.wal","sync_dir d"]`). `read_segments`: list, parse decimal names, sort numerically, validate headers (uuid, epoch, first_seq contiguity), decode records; kNeedMore only allowed in the last file ⇒ `torn_tail=true, truncate_at=offset`; else kCorruption with segment name. | `ctest --preset asan -R '^INV-3$'` (segment cases) |

Gate: L merges; AX reviews T050–T052, T056 (one Codex session, diff of all four, effort high).

---

### Phase 3: Durable commit
**Goal:** A client can CREATE/COMMIT/SET_LIFECYCLE/DELETE/GET over TCP with CAS and idempotent retries, and every acknowledged write survives any crash point in CrashFs.
**Depends on:** Phase 2. **Requirements:** DUR-03…07, SES-01…08, IDM-01, 02, 04, NET-02, 03, 05, 06, SEC-01…03, OPS-01, TST-03
**Success Criteria:**
1. `ctest --preset asan -R '^INV-(1|2|4|5|6)$'` pass; `ctest --preset tsan -R '^INV-(2|5)$'` clean.
2. `INV_1.CrashAtEveryBoundary` runs seeds 1..200 × every op index with 0 lost acks.
3. `scripts/verify/negative_control.sh` builds with `VESTA_TEST_OMIT_SYNC=ON` and confirms INV-1 **fails** (exit 0 = bug caught).
4. `python3 sdk/python/examples/quickstart.py` against a running `vestad` prints version 1→2→3.
5. **Interface freeze declared** in STATE.md; after this, header edits need ADR + owner OK.

**Wave 1 (5 parallel):**
| ID | Agent | Files | Action | Verify |
|---|---|---|---|---|
| T100 | SM (tdd) | `src/session/apply.cpp`, `src/session/wal_payload.cpp`, `tests/unit/session/apply_test.cpp`, `tests/support/ref_model.{h,cpp}` | Implement pure `apply` per final.md L139–L143 (all rules incl. tombstone, K pruning is engine's job — apply only produces next Version), canonical WAL payload JSON with sorted keys, base64 values, decimal u64 strings. Reference model = naive map replaying the same rules; property test 10k random ops seeded vs `apply`. | `ctest --preset asan -R '^INV-6$'` |
| T101 | **AX** (fallback CS) | `src/storage/writer.cpp`, `src/storage/writer.h` (private), `src/storage/index.cpp`, `tests/crash/inv1_test.cpp`, `tests/crash/inv4_test.cpp` | Single writer thread: bounded MPSC queue (count + bytes caps ⇒ `kBusy` at admission); batch collect until `batch_max_records` or `batch_max_us` since first item; per item: retry-table check (fingerprint) → striped lock → `apply` against batch-private view → stage; assign consecutive seq; `encode_record` → `SegmentWriter::append` each → one `sync()`; on success swap published root (`std::atomic<std::shared_ptr<const Root>>`, root = persistent map of sessions + retry table) under publication mutex in seq order, then complete callbacks; on any I/O error: set `write_path_open=false`, complete all admitted with `kOutcomeUnknown`, reject new with `kUnavailable`; never append after error. Rotation when next record would exceed `segment_max_bytes`. INV_1 test: for seed in 1..200, for crash_at in 0..op_count: run 50-op workload on CrashFs, crash, reopen via replay-only helper, `oracle.check`. | `ctest --preset asan -R '^INV-(1\|4)$'` |
| T102 | SM | `src/storage/retry_table.cpp`, `tests/unit/storage/retry_table_test.cpp` (fills `INV_5.*` except snapshot) | Map `(tenant, op_id) → {fingerprint, result, seq}`; `lookup` returns hit/reuse/miss; expiry when `current_seq > entry_seq + R - 1`; pending-duplicate join list keyed by op_id (waiters complete with the original's outcome). | `ctest --preset tsan -R '^INV-5$'` |
| T103 | SM | `src/net/server.cpp`, `src/net/connection.cpp`, `src/net/dispatch.cpp`, `src/net/auth.cpp`, `apps/vestad/main.cpp`, `apps/vestad/config.cpp` | Asio `io_context` with N threads; per connection: read header (partial-frame timer), check length ≤ cap before alloc, one request at a time, AUTH first (token file `tenants.toml`-style simple `tenant=token` lines; `CRYPTO_memcmp`), dispatch to Engine (`submit` callback posts reply back on strand), error mapping to wire codes, outbound byte cap ⇒ disconnect. Config: CLI `--config vestad.conf` key=value; startup validation of every cap relationship (final.md L163). Listener 127.0.0.1:7070, mgmt 127.0.0.1:9100. | `ctest --preset asan -R 'IT-OPS\|^INV-7$'` |
| T104 | AN | `sdk/python/vesta/__init__.py`, `client.py`, `errors.py`, `sdk/python/tests/test_client.py`, `sdk/python/examples/quickstart.py` | Stdlib socket client: frame encode/decode, AUTH, methods for every op, `operation_id = os.urandom(16).hex()`, retry on connection loss with **identical request bytes** up to 3 times, raise `OutcomeUnknown` when unsure; tests against a fake server (socketserver) with golden frames from `tests/fixtures/frames`. | `python3 -m unittest discover sdk/python` |

**Wave 2 (after T100–T103; T101 split into T101a/b/c per R19 — run a→b→c serially, T102–T104 parallel to them):**
| T105 | SM | `src/storage/engine.cpp`, `tests/integration/engine_test.cpp`, `tests/crash/inv2_test.cpp` (fills `INV_2.*`), `tests/crash/inv5_concurrency_test.cpp` | Glue: `Engine::open` (lock, replay via `read_segments` + `apply`, truncate torn tail + sync, publish), `submit`→writer, `get` reads pinned root, K-pruning on publish. INV_2: 16 threads CAS same session; stalled-sync CrashFs hook ⇒ readers never see staged version. | `ctest --preset tsan -R '^INV-(2\|5)$' && ctest --preset asan -R '^INV-(1\|2\|4\|5\|6)$'` |
| T106 (**wave 3**, after T105; R27) | SM | `tests/support/client.{h,cpp}` (C++ test client, R20/R36), `tests/integration/ops_test.cpp`, `tests/integration/limits_test.cpp` (fills `INV_7.EveryLimitAtAndAbove`, `ErrorTable`, `SlowConsumer`, `INV_12.BadToken`, `CrossTenant`, `NoSecretsInLogs`) | Spin `vestad` in-process on ephemeral port; table-driven: every op happy path, every error code, each limit at N and N+1. | `ctest --preset asan -R 'IT-OPS\|^INV-7$\|^INV-12$'` |
| T107 | HK | `scripts/verify/negative_control.sh`, `scripts/verify/log_scan.sh` | negative_control: configure preset `asan` + `-DVESTA_TEST_OMIT_SYNC=ON` into `build/negctl`, run INV-1, **expect non-zero**, print "negative control caught lost ack". log_scan: run IT-OPS with logs to file, grep for test tokens/session IDs ⇒ fail. | both scripts exit 0 |

Gate: AX adversarial review of T101 + T105 (prompt: "find any path where a client gets OK but a crash loses the write, or a reader sees unsynced data; cite final.md L193–L201"). L merges. **Declare interface freeze.**

---

### Phase 4: Recovery & blobs
**Goal:** Snapshots bound replay, torn tails repair, corruption stops startup, large values live in durable blobs collected safely, and LazyFS confirms durability on a real filesystem.
**Depends on:** Phase 3. **Requirements:** IDM-03, REC-01…06, BLB-01…04, TST-04, TST-05 (snapshot), OPS-02, OPS-06
**Success Criteria:**
1. `ctest --preset asan -R '^INV-(1|3|9|10|11)$'` pass; `ctest --preset tsan -R '^INV-11$'` clean.
2. `INV_9.CutEveryOffsetActive` truncates last record at every byte offset: all recover; same in sealed segment: all fail with `kCorruption`.
3. `scripts/crash/lazyfs_run.sh --seeds 20` reports 0 lost acks and the LazyFS negative control catches the omitted sync; artifacts under `benchmarks/results/<sha>/lazyfs/`.
4. `curl -s localhost:9100/metrics | grep vesta_commit_latency_seconds_bucket` non-empty after workload.

**Wave 1 (5 parallel):**
| ID | Agent | Files | Action | Verify |
|---|---|---|---|---|
| T150 | CS | `src/storage/snapshot.cpp`, `src/storage/manifest.cpp`, `tests/crash/inv10_test.cpp` | Writer barrier after publish S → rotate segment at S+1 → snapshot worker serializes pinned root (sessions, checkpoints, tombstones, blob refs, retry entries, settings) into envelope (final.md L206–L207) via streaming to `snapshot.tmp` → sync_all → rename `snapshot` → sync_dir; then unlink covered sealed segments + sync_dir. Manifest (`MANIFEST`, JSON+CRC) via `atomic_publish`. INV_10: crash at each op index of a snapshot cycle × 50 seeds ⇒ recovered == oracle, replay applies post-S records once. | `ctest --preset asan -R '^INV-10$'` |
| T151 | **AX** (fallback CS) | `src/storage/recovery.cpp`, `tests/crash/inv9_test.cpp` | Startup sequence final.md L209–L211 exactly: lock → manifest → snapshot (CRC, settings match options else fail) → required segments from S+1 → `read_segments` → torn tail only in final active segment ⇒ truncate + sync_data + sync_dir; any other anomaly ⇒ named `kCorruption`; verify blob refs exist with right length; fsync active WAL + dirs; publish. INV_9 cases as in success criterion 2 + bad CRC mid-file, missing segment, wrong epoch, missing blob. | `ctest --preset asan -R '^INV-9$'` |
| T152 | CS | `src/storage/blob_store.cpp`, `src/storage/gc.cpp`, `tests/crash/inv3_blob_test.cpp`, `tests/crash/inv11_test.cpp` | Layout `blobs/<tenant-dir-id>/<aa>/<sha256hex>` (tenant-dir-id = store-assigned u64 from manifest map, never the raw tenant string). Write: GC-gate reserve digest → exists && length ok ⇒ reuse; else tmp in final dir → write_all → sync_all → rename → sync_dir (+ parent dirs on first create) → return ref; writer calls this **before** WAL append. GC: mark from published root + snapshot root + pinned set + reservations; sweep candidates older than grace (monotonic first-seen) under gate; unlink + sync_dir. SHA-256 via OpenSSL EVP. | `ctest --preset tsan -R '^INV-11$' && ctest --preset asan -R '^INV-3$'` |
| T153 | SM | `src/metrics/*.cpp`, `src/net/mgmt_http.cpp`, `tests/integration/metrics_test.cpp` | Lock-free counters (atomic), histogram with fixed log buckets 1µs…10s (×2), registry render Prometheus text 0.0.4; tiny HTTP/1.0 GET `/metrics` and `/health` on mgmt port (Asio). Metric names: `vesta_commit_latency_seconds`, `vesta_fsync_batch_records`, `vesta_queue_depth`, `vesta_queue_bytes`, `vesta_recovery_seconds`, `vesta_cache_bytes{tenant,kind=reserved|occupied}`, `vesta_resume_stall_seconds`, `vesta_prefetch_wasted_bytes_total`, `vesta_write_path_open`. | `ctest --preset asan -R IT-METRICS` |
| T154 (**wave 2**, after T150–T151 + T158; R31) | AN | `scripts/crash/lazyfs_run.sh`, `scripts/crash/lazyfs.toml`, `scripts/crash/workload.py`, `docs/testing/lazyfs.md` | Build LazyFS from `https://github.com/dsrhaslab/lazyfs` (pinned commit recorded) into `~/.local/lazyfs`; mount `/tmp/lazyfs-root`→`/tmp/vesta-lazy`; per seed: start vestad on mount, `workload.py --seed n` (SDK, records acks to JSON), `echo lazyfs::clear-cache > fifo`, `kill -9`, remount, restart, `workload.py --verify acks.json`. Repeat once with negative-control build. Write `summary.json` + logs to `benchmarks/results/$(git rev-parse --short HEAD)/lazyfs/`. | `scripts/crash/lazyfs_run.sh --seeds 3` (full 20 at gate) |

**Wave 2 (T158 first, serial — it owns `engine.cpp`/`writer.cpp`; R28):**
| T158 | CS | `src/storage/engine.cpp`, `src/storage/writer.cpp`, `src/storage/commit_pipeline.cpp` | Integrate T150 snapshot barrier + rotation, T151 recovery in `Engine::open` (replaces replay-only helper), T152 blob-before-WAL in the commit pipeline, T153 metrics hooks via `Engine::Options::metrics`. All background mutators check `write_path_open()` before each persistence op; any blob/snapshot/manifest sync error closes the whole write path (R11). | `ctest --preset asan -R '^INV-(1\|3\|4\|9\|10\|11)$'` |
| T155 | SM | `src/net/dispatch_blob.cpp`, `tests/integration/blob_ops_test.cpp`, `tests/crash/inv5_snapshot_test.cpp` | GET returns refs for blob items; GET_BLOB range-check + pin version during read; IDM-03 cases across snapshot+crash. | `ctest --preset asan -R 'IT-OPS\|^INV-5$'` |
| T156 | AN | `apps/vestactl/main.cpp`, `tests/integration/vestactl_test.cpp` | `vestactl health|stats|snapshot --addr --tenant --token-file`, using the C++ client helper in `tests/support/client.h` (move to `src/client/` if needed — packet amendment by L). | `ctest -R IT-VESTACTL` |
| T157 | AN | `tests/fuzz/snapshot_fuzz.cpp`, corpus | Fuzz snapshot envelope decoder. | `scripts/fuzz/run_all.sh 60` |

Gate: AX reviews T150–T152 together; L runs `lazyfs_run.sh --seeds 20`, commits artifacts.

---

### Phase 5: Cache & simulation
**Goal:** Five policies at equal charged budgets produce a reproducible grid of results and charts, with tenant isolation enforced.
**Depends on:** Phase 4 (needs GET_BLOB + DelayedFs). T200–T203 may start after Phase 3 gate if workers are idle (they only touch `src/cache`). **Requirements:** CCH-01…06, SIM-01…05
**Success Criteria:**
1. `ctest --preset asan -R '^INV-12$'` all cache cases pass; TSan clean on concurrent get/evict.
2. `scripts/bench/run.sh --grid` completes in < 90 min on the laptop, writing `raw.csv`, `summary.md`, `machine.txt`.
3. `scripts/bench/plot.py` writes 7 PNGs; headline chart shows all 5 policies.
4. Re-running one cell with the same seed reproduces identical hit counts.

**Wave 1 (6 parallel):**
| ID | Agent | Files | Action | Verify |
|---|---|---|---|---|
| T200 | SM | `src/cache/arena.cpp`, `src/cache/cache.cpp`, `tests/unit/cache/cache_test.cpp` | Counting allocator (`std::pmr::memory_resource` wrapper adding header 16 B + align) per tenant arena; quotas; shared bookkeeping reserved first; evict via policy until fits; oversize bypass; stats reserved vs occupied. | `ctest --preset asan -R '^INV-12$' --  --gtest_filter='INV_12.Overhead*:INV_12.Noisy*:INV_12.Reload*'` |
| T201 | SM | `src/cache/lru.cpp`, `src/cache/gdsf.cpp`, `tests/unit/cache/policy_ref_test.cpp` | LRU list; GDSF H = L + freq×C/size, L clock advance on eviction, freq cap 256, tie by canonical key; reference implementations in test (naive O(n)) vs real over 10k seeded ops ⇒ identical victim sequence. | `…--gtest_filter='INV_12.LruOrder:INV_12.GdsfReferenceOrder'` |
| T202 | SM | `src/cache/arc.cpp`, `tests/unit/cache/arc_test.cpp` | ARC (Megiddo & Modha 2003) byte-adapted: T1/T2/B1/B2, ghost entries charged; reference trace from paper's example. | `…--gtest_filter='INV_12.ArcReference'` |
| T203 | SM | `src/cache/retention.cpp`, `src/cache/prefetch.cpp`, `tests/unit/cache/retention_test.cpp` | Retention multipliers + bonus cap ½ quota + expiry (final.md L239); Prefetcher thread with FakeClock injection, schedule at resume − 2×cost, cancel on version change/delete/expiry, wasted-fill counter. | `…--gtest_filter='INV_12.Retention*:INV_12.Bonus*:INV_12.Hint*:INV_12.Prefetch*:INV_12.ZeroForeground*'` |
| T204 | AN | `scripts/bench/tracegen.py`, `scripts/bench/test_tracegen.py`, `benchmarks/workloads/README.md` | Seeded generator: 1,000 sessions; lifecycle Markov chain RUNNING→WAITING_TOOL (30% steady state, tool latency lognormal median 2 s)→RUNNING→…→COMPLETE; payload sizes log-uniform 4 KiB–8 MiB (working set ≈ 4 GiB); Poisson arrivals; 2 tenants (noisy flag for S4). Output JSONL events; print SHA-256. | `python3 -m unittest scripts/bench/test_tracegen.py` |
| T205 | CS | `src/fs/delayed_fs.cpp`, `tests/unit/fs/delayed_fs_test.cpp` | Wrap `Fs`; `read_at` adds `seek_ms + bytes/(bw)`; FakeClock mode advances virtual time (for fast sims) and RealClock mode sleeps (for live demo). | `ctest -R UT-DELAYEDFS` |

**Wave 2:**
| T208 | SM | `src/net/dispatch_blob.cpp`, `src/net/dispatch_hint.cpp` | Wire `cache::Cache` into GET_BLOB (via `Engine::read_blob_for_cache`) and SET_LIFECYCLE hints (R29). | `ctest -R 'IT-OPS\|^INV-12$'` |
| T206 | SM | `benchmarks/sim_runner.cpp`, `benchmarks/CMakeLists.txt` | Drive Engine+Cache in-process from a trace with virtual clock (DelayedFs FakeClock) ⇒ deterministic; per event record stall; output one CSV row per cell with columns `policy,budget_pct,cold_ms,seed,hit_rate,byte_hit_rate,stall_p50_ms,stall_p95_ms,stall_p99_ms,wasted_prefetch_bytes,throughput_ops,rss_mb`. | `./build/release/sim_runner --trace t.jsonl --policy gdsf --budget 25 --cold 50 --seed 1` prints 1 row |
| T207 (**wave 3**, after T206; R30) | AN | `scripts/bench/run.sh`, `scripts/bench/plot.py`, `scripts/bench/machine.sh` | `run.sh --grid` = 5×3×2×3 cells; hit/stall columns may run parallel (`xargs -P $(( $(free -g | awk '/Mem/{print $7}') / 3 ))`, max 6); throughput + RSS columns re-run **serially** under `taskset -c 2-5` (R41), `--check` validates schema + 90 rows; `machine.sh` writes machine.txt; `plot.py` (matplotlib, follow local `dataviz` skill palette) one PNG per metric + `headline_s3.png`; `--check` asserts files exist. | `scripts/bench/run.sh --grid --quick && scripts/bench/plot.py --check` |

Gate: L reviews numbers for sanity (losing cells kept). Commit `benchmarks/results/<sha>/`.

---

### Phase 6: Demos & observability
**Goal:** Every scenario S1–S6 runs from a clean clone with one command, visible on a Grafana dashboard and recorded as GIFs.
**Depends on:** Phase 5. **Requirements:** SIM-06, AMB-01, AMB-02, OPS-03, OPS-04, OPS-05 (full), SHW-02, SHW-03 (partial)
**Success Criteria:**
1. `scripts/demo/all.sh` exits 0 in < 10 min, printing a PASS line per scenario.
2. `docker compose --profile monitoring up -d` → Grafana `http://127.0.0.1:3000/d/vesta-overview` shows 8 live panels during S1.
3. `ctest -R '^INV-16$'` passes; S5 output shows "reconciled from ledger, 1 charge".
4. `assets/hero.gif`, `assets/s2_corruption.gif`, `assets/s5_ambiguous.gif`, `assets/s3_cache.gif` exist, each < 5 MB.

**Wave 1 (6 parallel):**
| ID | Agent | Files | Action | Verify |
|---|---|---|---|---|
| T250 | SM | `scripts/demo/crash_commit.sh`, `scripts/demo/corruption.sh` | S1 (labelled **process crash**; R16): start vestad, 500 commits with acks logged, `kill -9` mid-batch, restart, verify acks, print `0 of N acknowledged writes lost (process crash; OS-crash evidence = CrashFs + LazyFS)`. Also add `scripts/demo/os_crash.sh` = 1-seed LazyFS clear-cache run, used for the hero GIF instead of kill -9. S2: (a) truncate last record mid-way ⇒ restart repairs; (b) flip a byte in the middle of sealed segment ⇒ startup fails with `CORRUPTION segment=…`; both print explanation lines. | both exit 0 |
| T251 | AN | `scripts/demo/ambiguous_tool.py`, `scripts/demo/ledger.py`, `scripts/demo/retry.py`, `tests/integration/inv16_test.py` + CTest wrapper `INV-16` | Agent loop: commit intent `{tool:"send_payment", idem_key}` → ledger (SQLite) insert with UNIQUE idem_key → commit result. `--kill-after ledger` exits after ledger write. Restart: finds intent without result ⇒ query ledger by key ⇒ commit reconciled result; assert ledger has 1 row. retry.py: drop reply via local TCP proxy, retry identical bytes ⇒ same version/seq. | `ctest -R '^INV-16$' && python3 scripts/demo/retry.py` |
| T252 | AN | `docker/Dockerfile`, `compose.yaml`, `docker/vestad.conf`, `docker/tenants.example`, `scripts/verify/docker_smoke.sh` | Multi-stage (builder ubuntu:24.04@sha256:<pin at task time>, runtime same digest, `useradd -u 10001 vesta`), volume `vesta-data`, ports `127.0.0.1:7070:7070`, `127.0.0.1:9100:9100`, `mem_limit: 2g`; profiles `monitoring` (prom/prometheus:v3.1.0, grafana/grafana:11.4.0) and `replication` (placeholder). Smoke: up → SDK create/commit → `docker compose rm -sf vesta` → up → get returns version. | `docker compose config --quiet && scripts/verify/docker_smoke.sh` |
| T253 | AN | `monitoring/prometheus.yml`, `monitoring/grafana/provisioning/**`, `monitoring/grafana/dashboards/vesta-overview.json`, `scripts/verify/grafana_smoke.sh` | 8 panels: commit p50/p99 (histogram_quantile), fsync batch size, queue depth, write path open, recovery seconds (stat), cache occupancy vs quota per tenant, resume stall p95, wasted prefetch bytes; uid `vesta-overview`; dark theme; annotations from a `vesta_demo_event` counter. | `scripts/verify/grafana_smoke.sh` |
| T254 | AN | `demos/*.tape`, `scripts/demo/record_all.sh` | VHS v2 tapes (1200×650, FontSize 18, Theme "Catppuccin Mocha", ≤ 30 s): hero (S1), s2_corruption, s5_ambiguous, s3_cache (runs quick grid cell + opens headline PNG via `chafa` fallback). Output to `assets/`. | `scripts/demo/record_all.sh && du -m assets/*.gif` all < 5 |
| T255 | AN | `.github/workflows/ci.yml`, `.github/workflows/nightly.yml` | Full CI per OPS-05; nightly: fuzz 30 min each, LazyFS skipped on GH (no FUSE) with explicit "local-only" note, bench `--quick`. Badges markdown into `docs/badges.md`. | CI green on branch |

**Wave 2:**
| T258 | AN | `scripts/demo/toolwait.sh`, `scripts/demo/noisy.sh`, `benchmarks/bench_commit.cpp`, emitter for `vesta_demo_event` in `scripts/demo/lib.sh` (R36) | S3/S4 quick runs printing headline numbers; Google Benchmark for commit path (records/s, syncs/batch). | scripts exit 0; `bench_commit --benchmark_min_time=1s` runs |
| T256 | HK | `scripts/demo/all.sh` | Runs S1, S2, S5, S6, quick S3, quick S4 sequentially; prints PASS/FAIL table; exit non-zero on any fail. | `scripts/demo/all.sh` |
| T257 | AN | `scripts/demo/screens.sh` | Playwright headless screenshot of Grafana during S1 (`npx playwright screenshot --viewport-size=1440,900 "http://127.0.0.1:3000/d/vesta-overview?kiosk&from=now-5m" assets/grafana.png`); mermaid-cli `docs/architecture.mmd` → `assets/architecture.svg`; WAL layout `docs/wal_layout.mmd` → `assets/wal_layout.svg`. | files exist |

---

### Phase 7: Release v1.0.0
**Goal:** A stranger can verify every claim from the README in two commands, and the owner can explain every core line.
**Depends on:** Phase 6. **Requirements:** SHW-01, SHW-03…SHW-07
**Success Criteria:**
1. `scripts/verify/readme_check.py` passes (all sections, all links, all asset paths, ADR links).
2. `docs/crash-report.md` lists seeds, cut counts, LazyFS runs, negative controls, 0 lost acks, with SHA.
3. Owner ticks walkthrough boxes in STATE.md (checkpoint:human-verify).
4. `gh release view v1.0.0` shows notes with evidence links; CI badge green on tag.
5. LinkedIn post 1 approved by owner (human-verify); posts 2–3 drafted with real numbers only.

| ID | Agent | Do exactly | Verify |
|---|---|---|---|
| T300 | AN | README per final.md §17 order using assets; numbers pulled from `benchmarks/results/<sha>/summary.md` by `scripts/docs/fill_readme.py` (no hand-typed numbers). | `readme_check.py` |
| T301 | SM | `docs/crash-report.md` generated by `scripts/docs/crash_report.py` from CTest JUnit XML + lazyfs summary.json. | file has 0 lost acks line + SHA |
| T302 | L + owner | `docs/walkthroughs/{fs,wal,storage}.md`: Opus explains each diff; owner re-derives commit path & recovery on paper; Q&A from final.md §17 interview list answered in owner's words. | checkpoint:human-verify |
| T303 | AN | `perf record -g ./build/release/bench_commit` → FlameGraph → `assets/flamegraph_commit.svg`; latency CCDF from bench histogram. | files exist |
| T304 | L | LinkedIn posts 1–3 from final.md §15 templates; run local `humanizer` skill; fill numbers from results only; optional 45 s launch video with `brag` skill. | owner approval |
| T305 | L | `git tag -a v1.0.0 -m "Vesta v1.0.0"` (no AI lines), `gh release create v1.0.0 --notes-file docs/release-v1.0.0.md`. | `gh release view v1.0.0` |
| T306 | L | gstack `/retro`; update STATE.md velocity; move validated requirements in PROJECT.md. | STATE updated |

---

### Phase 8: v1.1 Replication
**Goal:** A follower stays durably in sync; sync mode never loses an acknowledged write across fenced promotion.
**Depends on:** Phase 7 (v1.0.0 tag). **Requirements:** REP-01…06
**Success Criteria:**
1. `ctest --preset asan -R '^INV-(13|14|15)$'` pass (two CrashFs instances, simulated network with drop/dup/reorder by seed).
2. `scripts/demo/failover.sh` (S7) shows sync mode 0 lost acks, async mode loses only unreplicated tail, both printed.
3. Grafana panel "replication lag (seq)" live during S7.

| ID | Agent | Files | Action | Verify |
|---|---|---|---|---|
| T330 | L | `include/vesta/replication/*.h` (ADR-016 amendment) | Freeze peer message structs + `Replicator`/`Follower` interfaces per final.md L225–L232. | build |
| T331 | AX | `src/replication/sender.cpp`, `tests/replication/inv13_test.cpp` | Send after sync+publish; HELLO proof check; RECORD/BLOB; ACK tracking; sync-mode waiters with timeout ⇒ OUTCOME_UNKNOWN. | `ctest -R '^INV-13$'` |
| T332 | CS | `src/replication/follower.cpp`, `tests/replication/inv13_follower_test.cpp` | Blob-before-record, same segment barriers, cumulative ACK of durable prefix, duplicate/gap handling. | `ctest -R '^INV-13$'` |
| T333 | CS | `src/replication/catchup.cpp`, `tests/replication/inv14_test.cpp` | Byte-capped history; snapshot + blobs transfer into fresh generation; atomic manifest; restart on tail loss. | `ctest -R '^INV-14$'` |
| T334 | AX | `src/replication/promote.cpp`, `apps/vestactl/promote.cpp`, `tests/replication/inv15_test.cpp` | Fenced promotion with epoch advance + boundary barriers; stale-epoch rejection; rejoin as follower. | `ctest -R '^INV-15$'` |
| T335 | AN | `compose.yaml` replication profile, `scripts/demo/failover.sh`, `demos/s7_failover.tape`, Grafana lag panel | Two services on separate volumes, `docker compose pause follower`, kill primary, promote, verify. | `scripts/demo/failover.sh` |

---

## Review amendments (binding)

From the adversarial review `.planning/research/review-sonnet.md` (R1–R43, 21 Dec 2026). Blockers R1–R4, wave fixes R26–R31, R16, R36, R39, R41, R42 are already applied in the tables above. The items below are **binding**: T025 applies the header ones in Phase 1, and L applies the packet ones when copying a packet into its PLAN.md. A PLAN.md that ignores an amendment fails plan check.

| # | Applies to | Binding change |
|---|---|---|
| R5 | T101b | Any reply whose value depends on a staged, unpublished predecessor (VERSION_CONFLICT with version, ALREADY_EXISTS, NOT_FOUND after staged DELETE) is held until that batch publishes; if the batch fails it completes `kOutcomeUnknown`. Add `INV_2.ConflictNeverNamesUnpublished`. |
| R6 | T101b | Rotation: a batch never spans segments. Close the batch at the rotation boundary → sync → publish → seal → create successor → continue. Owns `INV_3.RotationSeal`. |
| R7 | T020, T051 | CrashFs: `sync_data` persists bytes **and** size growth covering them; `mkdir` is a volatile dir op until parent `sync_dir`; add `FaultKind::kStallSync` + `set_sync_gate(std::function<void()>)`; trace grammar fixed: `open <path> <mode>`, `write <path> <off> <len>`, `sync_data <path>`, `sync_all <path>`, `rename <from> <to>`, `unlink <path>`, `mkdir <path>`, `sync_dir <path>`. Golden lists written literally (no ellipsis; R24). Add modes `kZeroTail`, `kRandomSubsetPages` (R15) with documented outcome = corruption stop (ADR-016). |
| R8 | T020, T101a | Determinism: `storage::Options{ Clock* clock; bool manual_writer; TestHooks hooks; }` where `TestHooks{after_append, after_sync, after_publish, before_reply}` (empty in prod). Tests use `manual_writer` + `Engine::step_batch()` so batch composition is seed-fixed. Ack = completion callback fired with OK. `CrashPoint` is caught **only** in the writer loop's top frame → engine marked dead (allowlisted in VL004 by ADR-016). |
| R9 | T101b, T003, T107 | `#if VESTA_TEST_OMIT_SYNC` wraps the batch `sync()` in T101b. `INV_1.NegativeControl*` compiled only when the flag is ON (absent from EXPECTED_TESTS in normal builds, not skipped). T107 asserts `INV_1.CrashAtEveryBoundary` **fails** under the flag. |
| R10 | T152 | GC roots add: per-segment blob-ref sets kept by the writer until the snapshot barrier covering that segment; in-flight commit reservations. Sweep iff `first_seen_mono + grace < min(now_mono, oldest_inflight_commit_start)`. Add `INV_11.PrunedVersionBlobSurvivesCrash`. |
| R11 | T150, T152, T158 | Every background mutator checks `write_path_open()` before each persistence op; blob/snapshot/manifest sync failure closes the write path. INV_4 cases per file kind. |
| R12 | T020, T105 | Freeze `include/vesta/storage/manifest.h` (`Manifest{uuid, epoch, generation, settings, tenant_dirs}`, `load`, `publish`). Add `storage::format_store(Fs&, dir, std::array<std::byte,16> uuid)`; `vestad --init` generates uuid from `/dev/urandom` in `posix_fs.cpp`. New tenant → manifest publish before its first blob. |
| R13 | T020, T056 | `ReplayResult += {truncate_file, active_path, active_first_seq}`; `SegmentWriter::resume(fs, path, header, end_offset)`; `seal()` = `sync_data` + mark immutable in memory (no on-disk marker). Add `for_each_record(visitor)` streaming variant; `read_segments` uses it. Empty active segment with matching epoch is reused. |
| R17 | T020 | Freeze `src/storage/retry_table.h` → move to `include/vesta/storage/retry_table.h`: `enum class Hit{kMiss,kSame,kReused}; lookup(tenant, op_id, fp) -> pair<Hit, optional<MutationResult>>; insert(tenant, op_id, fp, result, seq); join_pending(op_id, cb); expire_through(seq)`. Freeze `Root{ shared_ptr<const SessionMap> sessions; shared_ptr<const RetryTable> retries; uint64_t last_seq; }`, `SessionMap = std::map<Key, shared_ptr<const SessionState>>` (copy-on-write per touched session; R19). K-pruning owner = T101c (index). |
| R18 | T020, T053, T103 | Freeze `JsonValue{ kind(); get(string_view) -> const JsonValue*; as_string(); as_u64_string(); as_bytes(); as_array(); fields(); }`. New task **T059 (P2 wave 2, SM)** owns `src/net/schema.cpp` (per-op field table copied from final.md §5 request table: required/optional/type) + `request_to_mutation` + response/error encoders. T053 tests unknown-field rejection with a 2-field test schema. |
| R19 | T101 | Split: **T101a** queue + batcher + `step_batch` (`src/storage/queue.cpp`), **T101b** commit pipeline (retry check → lock → apply → encode → append → sync → publish → complete; fail-closed; rotation), **T101c** index/root + pruning (`src/storage/index.cpp`). Each its own test file; INV_1 crash loop lives in T101b. |
| R20 | T103 | Error map: `kIoError` on an admitted mutation ⇒ `OUTCOME_UNKNOWN`; on a not-yet-admitted one ⇒ `UNAVAILABLE`; `kCorruption` never reaches the wire (startup only). T103 verify = `IT-SMOKE` (AUTH + HEALTH over TCP) which it owns. |
| R21 | T020 | Freeze `Loader = std::function<Result<std::string>(const Key&)>`, `CacheStats{reserved, occupied, hits, misses, evictions, wasted_prefetch}`, `CacheConfig{capacity, per_tenant_quota map, shared_reserve}`, `RetentionParams{mult_running=2, mult_waiting=4, mult_idle=1, mult_complete=0.05, bonus_cap_frac=0.5, hint_ttl_ms}`, `make_prefetch(RetentionParams)`; policies are per tenant (factory called per arena); cost `C = seek_ms + bytes/bw_bytes_per_ms` from `CostModel` passed to Cache. Add `Engine::read_blob_for_cache(tenant, digest, length)`. |
| R22 | T020 | `Clock{ virtual int64_t now_ms(); virtual int64_t steady_us(); }` injected into `Engine::open` (via Options), `Server`, `Cache`, GC. |
| R23 | T100, T059 | In Phase 3, an item larger than `blob_inline_threshold` ⇒ `LIMIT_EXCEEDED`; T158 switches it to blob-ref creation in the commit pipeline. |
| R25 | T022 | `tests/EXPECTED_TESTS.txt` is the single list: `<suite.case> <owning task>`. Adds INV-4 cases `ShortWriteRetried, WriteEioClosesPath, SyncEioClosesPath, DirSyncEio, EnospcClosesPath, NoAppendAfterError` (T101b), `INV_7.Pipelining, InconsistentConfig, NoSecretsInErrors` (T106), `INV_1.GroupCommitOneSyncPerBatch` (T101b), `INV_1.RecoveryResyncs` (T151). T022 fails if any REQUIREMENTS case lacks an owner. Only L edits this file. |
| R32 | T003, T251 | INV-16 registered as `add_test(NAME INV-16 COMMAND python3 tests/integration/inv16_test.py)`, not via `vesta_inv_test`. |
| R33 | T003 | CMake ownership: L only. Each library `file(GLOB_RECURSE … CONFIGURE_DEPENDS src/<lib>/*.cpp)`; one `vesta_tests` gtest binary globbing `tests/**/*_test.cpp`; `vesta_ctest(NAME FILTER)` registers INV-N, UT-*, IT-* names from `EXPECTED_TESTS.txt`; `add_subdirectory(benchmarks)`. New lint rule VL016: TEST suite/case not in EXPECTED_TESTS ⇒ "ask L to register it; unregistered tests never gate anything". Phase 0 criterion 3 placeholders come from T003; `ci.sh` uses `--no-tests=ignore` until G1. |
| R34 | T006, VL002 | Syscall guard regex: `(^\|[^.>:\w])(::)?(fsync\|fdatasync\|rename\|unlink\|pwrite\|ftruncate\|mkdir\|open\|fallocate\|link)\s*\(` plus includes `<unistd.h>\|<fcntl.h>\|<sys/stat.h>` outside `posix_fs.cpp`. Selftest: `fs.rename(...)` and `CrashFs::unlink` must pass. |
| R35 | T003 | Warnings on INTERFACE target `vesta_warnings` linked by Vesta targets only. Dep options: `CRC32C_BUILD_TESTS=OFF CRC32C_BUILD_BENCHMARKS=OFF CRC32C_USE_GLOG=OFF BENCHMARK_ENABLE_TESTING=OFF INSTALL_GTEST=OFF`. |
| R37 | T020 | List all `Limits`/`Config` fields from final.md §5 "Startup configuration" by name (incl. `hint_ttl_ms`, `outbound_bytes_cap`, `partial_frame_timeout_ms`, `max_record_bytes`). `parse_frame` returns request id whenever the 14-byte header decoded. `Engine::shutdown` completes queued-unadmitted with `UNAVAILABLE`, admitted with their real outcome. Publication uses mutex-guarded `shared_ptr` swap (not `std::atomic<shared_ptr>`; avoids TSan false positives). |
| R38 | T020, VL001 | Frozen headers carry no comments except allowed forms. `docs/spec.md` is frozen with SHA in `docs/spec.sha256` (VL017 checks); packets cite **section anchors** (`spec.md#wal-format-v1`), not line numbers, when copied into PLAN.md. |
| R40 | Fleet, D-01 | When AX quota is out: core reviews use **AN read-only** (different family) + RV. Codex reserved for review of T101b, T105, T151 when quota resets (08:37 daily window). README "How it was built" states which reviews were cross-family. |
| R42 | T007 | commit-msg regex limited to trailer lines: `^(Co-Authored-By\|Generated-by\|Signed-off-by: .*(Claude\|Anthropic\|Codex\|Gemini))`. |
| R43 | T102, T105 | `INV_5.ExpiryWindow` moves to T102 (P3). T105: replay rebuilds the retry table with the same `entry_seq + R - 1` rule; snapshot restore likewise (IDM-03 stays P4 for the snapshot case only). |

New Phase 1 task: **T025 (L)** applies R7, R8, R12, R13, R17, R18, R21, R22, R37, R38 to `include/vesta/**` before the freeze commit (T024). Phase 1 plan count → 6.

---

## Progress

| Phase | Plans | Complete | Status | Completed |
|---|---|---|---|---|
| 0. Bootstrap | 12 | 0 | Not started | — |
| 1. Contracts freeze | 6 | 0 | Not started | — |
| 2. Foundations | 8 | 0 | Not started | — |
| 3. Durable commit | 10 | 0 | Not started | — |
| 4. Recovery & blobs | 9 | 0 | Not started | — |
| 5. Cache & simulation | 9 | 0 | Not started | — |
| 6. Demos & observability | 9 | 0 | Not started | — |
| 7. Release v1.0.0 | 7 | 0 | Not started | — |
| 8. v1.1 Replication | 6 | 0 | Not started | — |

---
*Created 2026-12-21 from final.md + research packets (gsd, stacks, cpp, fastexec, showcase).*
