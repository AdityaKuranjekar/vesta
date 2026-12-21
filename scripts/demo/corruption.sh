#!/usr/bin/env bash
# corruption: S2 torn-tail repair and sealed WAL corruption

set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

driver="$VESTA_ROOT/scripts/demo/crash_demo.py"
vesta_demo_require_cmd python3
if [[ "${1:-}" == --check ]]; then
  python3 "$driver" --help >/dev/null
  exit 0
fi
if [[ "${1:-}" == --help || "${1:-}" == -h ]]; then
  printf 'Usage: %s [--check] [--out DIR]\n' "$0"
  exit 0
fi
vestad="$(vesta_demo_find_bin vestad)" || vesta_demo_die "build vestad or set VESTA_BIN_DIR"
vesta_demo_event s2 start
python3 -u "$driver" corruption --vestad "$vestad" "$@"
vesta_demo_event s2 complete
