#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

BUILD_DIR=build/negctl

cmake --preset asan -B "$BUILD_DIR" -DVESTA_TEST_OMIT_SYNC=ON
cmake --build "$BUILD_DIR"

if ctest --test-dir "$BUILD_DIR" -R '^INV-1$' --no-tests=error --output-on-failure; then
  echo "negative control NOT caught: INV-1 passed with the batch sync omitted" >&2
  exit 1
fi

echo "negative control caught lost ack"
