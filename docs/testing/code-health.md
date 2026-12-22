# Code health report

Snapshot of static analysis and test results on main. Tracking issue: #71.

Baseline on 09a3fb8:
| tool | before | after (stacked branches) |
|---|---|---|
| vesta_lint (src include apps tests benchmarks) | 98 | 37 |
| clang-format 19, files needing changes | 40 of 122 | 41 |
| ruff 0.17.8, default rules | 43 | 38 |
| pyflakes | 1 | 1 |
| clang-tidy 19, unique repo findings | 2435 | not measured |
| gcc debug/release, clang ASan/TSan build warnings (-Werror) | 0 | not measured |
| ctest gcc debug / release | 25/25, 25/25 | not measured |
| ctest ASan+UBSan | 24/25 (INV_7.SlowConsumer, see #59) | not measured |
| ctest TSan, plain clang build | not finished | not measured |

Still to do:
- Verify and merge the five PRs.
- Re-check clang-format: one more file needs formatting than at baseline; the diff-only format check on the stack printed nothing.
- Write docs/testing/code-health.md.
- StorageIndex's 7 tests are not run by ctest on main (fixed in #66).
- include/vesta, src/cache, benchmarks, scripts, session, metrics, apps: audited only, not changed.
- VL003/005/008/009/011/013/015 have no checker. A rough manual scan found long functions (>60 lines) in several src files and src/fs/crash_fs.cpp over 500 lines.
- VL002 hits in crash_fs.cpp and delayed_fs.cpp are linter false positives (method names rename/unlink).
- ruff TRY004 (3) left in the SDK: changing ValueError to TypeError would change public behaviour.
- src/session/model.cpp is excluded from the build in CMakeLists.txt.


Fix PRs: #66 storage, #67 fs, #68 wal, #69 sdk, #70 net.
