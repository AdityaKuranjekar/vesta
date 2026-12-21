#!/usr/bin/env bash
# os_crash: S1 native LazyFS clear-cache and restart

set -euo pipefail
source "$(dirname "${BASH_SOURCE[0]}")/lib.sh"

case "$*" in
  --help|-h)
    printf 'Usage: %s [--check]\n' "$0"
    printf 'Set VESTA_LAZYFS_RUNNER to use a T154 runner from another worktree.\n'
    exit 0
    ;;
  --check|"") ;;
  *) vesta_demo_die "usage: $0 [--check]" ;;
esac

runner="${VESTA_LAZYFS_RUNNER:-$VESTA_ROOT/scripts/crash/lazyfs_run.sh}"
[[ -f "$runner" ]] || vesta_demo_die "T154 LazyFS runner not found: $runner"
if [[ "${1:-}" == --check ]]; then
  bash -n "$runner"
  exit 0
fi

vesta_demo_require_cmd python3
vestad="$(vesta_demo_find_bin vestad)" || vesta_demo_die "build vestad or set VESTA_BIN_DIR"
vestad="$(realpath -- "$vestad")"
mkdir -p "$VESTA_ROOT/build/tmp"
run_dir="$(mktemp -d "$VESTA_ROOT/build/tmp/vesta-lazyfs-XXXXXXXX")"

vesta_demo_event os_crash start "seed=1"
bash "$runner" --seeds 1 --skip-negctl --vestad "$vestad" \
  --root-dir "$run_dir/backing" --mount-dir "$run_dir/mount" --out-dir "$run_dir/evidence"

python3 - "$run_dir/evidence/summary.json" <<'PY'
import json
from pathlib import Path
import sys

path = Path(sys.argv[1])
summary = json.loads(path.read_text(encoding="utf-8"))
acked = summary["total_acked"]
if (summary["mode"] != "live" or summary["seeds_requested"] != 1
        or summary["seeds_passed"] != 1 or acked <= 0 or summary["total_lost_acks"] != 0):
    sys.exit(f"Expected one passing live LazyFS seed with zero lost acknowledgements: {path}")
print(f"0 of {acked} acknowledged writes lost (LazyFS clear-cache; seed 1)")
print(f"Evidence: {path}")
PY
vesta_demo_event os_crash complete "seed=1"
