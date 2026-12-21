#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/../.."

SECS="${1:-60}"
BUILD_DIR="build/fuzz"
FUZZ_BIN_DIR="${BUILD_DIR}/tests"
CRASH_DIR="tests/fuzz/crashes"
WORK_CORPUS_ROOT="${BUILD_DIR}/corpus_work"

mkdir -p "${FUZZ_BIN_DIR}" "${CRASH_DIR}" "${WORK_CORPUS_ROOT}"

export ASAN_OPTIONS="${ASAN_OPTIONS:-abort_on_error=1:detect_leaks=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:print_stacktrace=1}"

build_if_missing() {
  local target="$1"
  local src="$2"
  shift 2
  local out="${FUZZ_BIN_DIR}/${target}"
  if [ -x "${out}" ]; then
    return 0
  fi
  clang++-19 -std=c++23 -O1 -g -fno-omit-frame-pointer \
    -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=fuzzer,address,undefined \
    -Iinclude "${src}" "$@" -o "${out}"
}

CRC32C_LIB="$(find "${BUILD_DIR}" -name 'libcrc32c.a' -print -quit || true)"
if [ -z "${CRC32C_LIB}" ]; then
  echo "error: ${BUILD_DIR} not built; run 'cmake --preset fuzz && cmake --build --preset fuzz' first" >&2
  exit 1
fi

build_if_missing fuzz_wal_decode tests/fuzz/wal_fuzz.cpp \
  "${BUILD_DIR}/libvesta_wal.a" "${BUILD_DIR}/libvesta_fs.a" "${CRC32C_LIB}"
build_if_missing fuzz_frame tests/fuzz/frame_fuzz.cpp \
  "${BUILD_DIR}/libvesta_net.a" "${BUILD_DIR}/libvesta_fs.a"
build_if_missing fuzz_snapshot tests/fuzz/snapshot_fuzz.cpp \
  "${BUILD_DIR}/libvesta_storage.a" "${BUILD_DIR}/libvesta_wal.a" \
  "${BUILD_DIR}/libvesta_fs.a" "${BUILD_DIR}/libvesta_net.a" "${CRC32C_LIB}"
build_if_missing fuzz_json tests/fuzz/json_fuzz.cpp \
  "${BUILD_DIR}/libvesta_net.a" "${BUILD_DIR}/libvesta_fs.a"

run_target() {
  local target="$1"
  local seed_dir="$2"
  local work_dir="${WORK_CORPUS_ROOT}/${target}"
  mkdir -p "${work_dir}"
  echo "=== Running ${target} for ${SECS}s ==="
  "${FUZZ_BIN_DIR}/${target}" \
    -max_total_time="${SECS}" \
    -rss_limit_mb=2048 \
    -artifact_prefix="${CRASH_DIR}/${target}-" \
    -print_final_stats=1 \
    "${work_dir}" "${seed_dir}"
}

run_target fuzz_wal_decode tests/fuzz/corpus/wal
run_target fuzz_frame tests/fuzz/corpus/frame
run_target fuzz_snapshot tests/fuzz/corpus/snapshot
run_target fuzz_json tests/fuzz/corpus/json

echo "All fuzz targets completed cleanly (${SECS}s each)."
