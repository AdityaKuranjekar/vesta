# Crash-Safe C++20 KV/State Server — Engineering Reference

## 1. Toolchain & Dependencies (Pinned)
- **Compilers:** Windows Dev: MSVC 19.40+ (VS 2022 17.10+) or Clang-CL 19; Linux CI: `gcc-14` / `clang-19` (`-std=c++20`, `-Wall -Wextra -Wpedantic -Werror`).
- **Build:** CMake `3.28+` (`>=3.30` recommended), Ninja `1.12+`, `ccache` `4.9+`.
- **Deps via `vcpkg.json` (manifest mode, `VCPKG_ROOT` + `CMAKE_TOOLCHAIN_FILE`) or `FetchContent`:**
  - **Standalone Asio:** `1.30.2` (`asio` / `https://github.com/chriskohlhoff/asio/archive/refs/tags/asio-1-30-2.tar.gz`, `-DASIO_STANDALONE -DASIO_NO_DEPRECATED`).
  - **GoogleTest:** `1.15.2` (`gtest` / `https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz`) or **Catch2:** `3.7.1`.
  - **Google Benchmark:** `1.9.0` (`benchmark` / `https://github.com/google/benchmark/archive/refs/tags/v1.9.0.tar.gz`, `-DBENCHMARK_ENABLE_TESTING=OFF`).
  - **CRC32C:** `google/crc32c` `1.1.2` (`crc32c` / `https://github.com/google/crc32c/archive/refs/tags/1.1.2.tar.gz`, HW SSE4.2/ARMv8 CRC32C).
  - **fmt:** `11.0.2` (`fmt` / `https://github.com/fmtlib/fmt/archive/refs/tags/11.0.2.tar.gz`).
  - **spdlog:** `1.14.1` (`spdlog` / `https://github.com/gabime/spdlog/archive/refs/tags/v1.14.1.tar.gz`, `-DSPDLOG_FMT_EXTERNAL=ON`).

## 2. `CMakePresets.json` (CMake 3.28+, Schema v8)
```json
{
  "version": 8,
  "cmakeMinimumRequired": { "major": 3, "minor": 28, "patch": 0 },
  "configurePresets": [
    {
      "name": "base", "hidden": true, "generator": "Ninja",
      "binaryDir": "${sourceDir}/build/${presetName}",
      "cacheVariables": {
        "CMAKE_CXX_STANDARD": "20", "CMAKE_CXX_EXTENSIONS": "OFF",
        "CMAKE_EXPORT_COMPILE_COMMANDS": "ON",
        "CMAKE_TOOLCHAIN_FILE": "$env{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake"
      }
    },
    {
      "name": "win-debug", "inherits": "base",
      "condition": { "type": "equals", "lhs": "${hostSystemName}", "rhs": "Windows" },
      "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug", "VCPKG_TARGET_TRIPLET": "x64-windows" }
    },
    { "name": "linux-gcc14-rel", "inherits": "base", "cacheVariables": { "CMAKE_BUILD_TYPE": "RelWithDebInfo", "CMAKE_CXX_COMPILER": "g++-14" } },
    { "name": "linux-clang19-asan", "inherits": "base", "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug", "CMAKE_CXX_COMPILER": "clang++-19", "ENABLE_ASAN_UBSAN": "ON" } },
    { "name": "linux-clang19-tsan", "inherits": "base", "cacheVariables": { "CMAKE_BUILD_TYPE": "Debug", "CMAKE_CXX_COMPILER": "clang++-19", "ENABLE_TSAN": "ON" } },
    { "name": "linux-clang19-fuzz", "inherits": "base", "cacheVariables": { "CMAKE_BUILD_TYPE": "RelWithDebInfo", "CMAKE_CXX_COMPILER": "clang++-19", "ENABLE_FUZZER": "ON" } }
  ],
  "buildPresets": [
    { "name": "win-debug", "configurePreset": "win-debug" },
    { "name": "linux-gcc14-rel", "configurePreset": "linux-gcc14-rel" },
    { "name": "linux-clang19-asan", "configurePreset": "linux-clang19-asan" },
    { "name": "linux-clang19-tsan", "configurePreset": "linux-clang19-tsan" },
    { "name": "linux-clang19-fuzz", "configurePreset": "linux-clang19-fuzz" }
  ],
  "testPresets": [
    { "name": "linux-clang19-asan", "configurePreset": "linux-clang19-asan", "output": { "outputOnFailure": true } },
    { "name": "linux-clang19-tsan", "configurePreset": "linux-clang19-tsan", "output": { "outputOnFailure": true } }
  ]
}
```

## 3. Formatting, Linting, Sanitizers & libFuzzer
- **`.clang-format`:** `BasedOnStyle: Google`, `ColumnLimit: 100`, `Standard: c++20`, `SortIncludes: CaseSensitive`. Check: `clang-format --dry-run --Werror src/*.cpp include/*.hpp`.
- **`.clang-tidy`:** `Checks: '-*,bugprone-*,clang-analyzer-*,concurrency-*,cppcoreguidelines-*,modernize-*,performance-*,readability-*,-modernize-use-trailing-return-type,-cppcoreguidelines-pro-bounds-pointer-arithmetic'`, `WarningsAsErrors: '*'`. Run: `run-clang-tidy -p build/linux-clang19-asan -j $(nproc)`.
- **ASan+UBSan flags:** `-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all -g`. Env: `ASAN_OPTIONS=detect_leaks=1:strict_string_checks=1:abort_on_error=1`, `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`.
- **TSan flags (never combine with ASan):** `-fsanitize=thread -fno-omit-frame-pointer -g`. Env: `TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1`.
- **libFuzzer WAL decode target:** Compile with `-fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer -g`. Entrypoint:
  `extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) { (void)wal::decode_frame(std::span<const uint8_t>(data, size)); return 0; }`
  Run in CI: `./build/linux-clang19-fuzz/fuzz_wal_decode corpus/ -max_total_time=60 -rss_limit_mb=2048 -error_exitcode=1`.

## 4. Crash-Safety, Durability & Power-Loss Testing (Linux ext4/xfs)
- **fsync / fdatasync / directory fsync rules:**
  - `fdatasync(fd)` flushes data + metadata required to retrieve it (size changes); safe for preallocated/appended WAL segments. Use `fsync(fd)` when creating/replacing files or changing non-essential metadata.
  - **Directory `fsync(dir_fd)` is mandatory** after `open(O_CREAT)`, `rename()`, or `unlink()` on ext4/xfs; without it, a power loss can revert directory entries even if the file itself was fsynced.
  - **Atomic file replace:** write `tmp` -> `fsync(tmp_fd)` -> `close(tmp_fd)` -> `rename(tmp, target)` -> `fsync(parent_dir_fd)`.
  - **Preallocate WAL:** `fallocate(fd, 0, 0, seg_size)` + zero-fill/sync once; write length + payload + CRC32C; on recovery, truncate at first invalid CRC/incomplete tail frame.
  - **Check `close(fd)`** return value (NFS/writeback errors), though primary durability errors surface on `fsync`/`fdatasync`.
- **ALICE (Pillai et al., OSDI 2014, `https://www.usenix.org/conference/osdi14/technical-sessions/presentation/pillai`):**
  - Filesystems reorder un-fsynced writes across files, split `write()` into 512B/4KB sectors, and leave uninitialized/zeroed blocks on crash.
  - Never assume POSIX `write()` atomicity or cross-file ordering without `fsync()` barriers; always checksum WAL records + include monotonic LSNs.
- **"Can Applications Recover from fsync Failures?" (Rebello et al., USENIX ATC 2020, `https://www.usenix.org/conference/atc20/presentation/rebello`):**
  - Linux (`>=4.13`, `errseq_t`) marks dirty pages **clean** after a failed `fsync()` (writeback error) and returns `EIO` **only once** per fd; a naive retry of `fsync()` succeeds falsely while data is lost!
  - **Rule:** Treat any `fsync()`/`fdatasync()` error (`EIO`/`ENOSPC`) as **fatal**—abort/halt the node immediately (crash-stop), never retry `fsync()` in-place or continue serving writes.
- **LazyFS (`https://github.com/dsrhaslab/lazyfs`, FUSE user-space crash injector):**
  - Simulates un-fsynced page cache drops (power loss) via FIFO commands (`echo "lazyfs::clear-cache" > /tmp/lazyfs.fifo`) without VMs/root.
  - Workflow: mount data dir on LazyFS (`lazyfs /mnt/kv --config-file lazyfs.toml`), run workload, trigger `clear-cache` + `SIGKILL` server, remount/restart, assert committed KV state matches oracle and no torn/phantom keys exist.

## 5. GitHub Actions CI (`.github/workflows/ci.yml`)
```yaml
name: ci
on: [push, pull_request]
jobs:
  build-test:
    runs-on: ubuntu-24.04
    strategy:
      fail-fast: false
      matrix:
        include:
          - { name: gcc14-rel,    compiler: g++-14,    preset: linux-gcc14-rel,    test: true,  fuzz: false }
          - { name: clang19-asan, compiler: clang++-19, preset: linux-clang19-asan, test: true,  fuzz: false }
          - { name: clang19-tsan, compiler: clang++-19, preset: linux-clang19-tsan, test: true,  fuzz: false }
          - { name: clang19-fuzz, compiler: clang++-19, preset: linux-clang19-fuzz, test: false, fuzz: true  }
    steps:
      - uses: actions/checkout@v4
      - name: Install toolchain
        run: |
          sudo apt-get update && sudo apt-get install -y ninja-build ccache pkg-config curl zip unzip tar
          if [[ "${{ matrix.compiler }}" == "clang++-19" ]]; then
            wget -qO- https://apt.llvm.org/llvm.sh | sudo bash -s -- 19
            sudo apt-get install -y clang-19 clang-tidy-19 clang-format-19
          else
            sudo apt-get install -y g++-14
          fi
      - uses: lukka/run-vcpkg@v11
        with: { vcpkgGitCommitId: '2024.10.21' }
      - name: Configure & Build
        env: { VCPKG_ROOT: '${{ env.VCPKG_ROOT }}' }
        run: |
          cmake --preset ${{ matrix.preset }}
          cmake --build --preset ${{ matrix.preset }} -j $(nproc)
      - name: Test
        if: matrix.test
        env:
          ASAN_OPTIONS: detect_leaks=1:abort_on_error=1
          UBSAN_OPTIONS: print_stacktrace=1:halt_on_error=1
          TSAN_OPTIONS: halt_on_error=1
        run: ctest --preset ${{ matrix.preset }} --output-on-failure
      - name: Fuzz WAL Decode (60s)
        if: matrix.fuzz
        run: ./build/${{ matrix.preset }}/fuzz_wal_decode tests/fuzz_corpus -max_total_time=60 -error_exitcode=1
```
