#!/usr/bin/env bash
# bench/machine: record host hardware, OS, toolchain versions, and git SHA
set -euo pipefail

usage() {
  echo "Usage: $0 [--out FILE] | [--check [FILE]]" >&2
}

first_line_or_missing() {
  local bin="$1"
  if command -v "$bin" >/dev/null 2>&1; then
    "$bin" --version 2>/dev/null | head -n 1
  else
    echo "missing"
  fi
}

write_machine_info() {
  local out_file="$1"
  local out_dir
  out_dir="$(dirname "$out_file")"
  mkdir -p "$out_dir"

  local ts git_sha git_short git_dirty os_pretty kernel cpu_model cpu_cores
  local ram_total ram_avail disk_fs disk_avail
  local gcc_ver clang_ver cmake_ver py_ver

  ts="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  git_sha="$(git rev-parse HEAD 2>/dev/null || echo unknown)"
  git_short="$(git rev-parse --short HEAD 2>/dev/null || echo unknown)"
  if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    if [[ -n "$(git status --porcelain 2>/dev/null)" ]]; then
      git_dirty="dirty"
    else
      git_dirty="clean"
    fi
  else
    git_dirty="unknown"
  fi

  kernel="$(uname -srmo 2>/dev/null || uname -a)"
  os_pretty="$(awk -F= '/^PRETTY_NAME=/{gsub(/"/,"",$2); print $2; exit}' /etc/os-release 2>/dev/null || echo unknown)"
  cpu_model="$(lscpu 2>/dev/null | awk -F: '/Model name:/{gsub(/^[ \t]+/,"",$2); print $2; exit}')"
  if [[ -z "$cpu_model" ]]; then
    cpu_model="$(awk -F: '/model name/{gsub(/^[ \t]+/,"",$2); print $2; exit}' /proc/cpuinfo 2>/dev/null || echo unknown)"
  fi
  cpu_cores="$(nproc 2>/dev/null || echo 1)"

  ram_total="$(free -g 2>/dev/null | awk '/^Mem:/{print $2}')"
  ram_avail="$(free -g 2>/dev/null | awk '/^Mem:/{print $7}')"
  ram_total="${ram_total:-unknown}"
  ram_avail="${ram_avail:-unknown}"

  disk_fs="$(df -Th . 2>/dev/null | awk 'NR==2{print $2}')"
  disk_avail="$(df -Th . 2>/dev/null | awk 'NR==2{print $5}')"
  disk_fs="${disk_fs:-unknown}"
  disk_avail="${disk_avail:-unknown}"

  gcc_ver="$(first_line_or_missing g++-14)"
  if [[ "$gcc_ver" == "missing" ]]; then
    gcc_ver="$(first_line_or_missing g++)"
  fi
  clang_ver="$(first_line_or_missing clang++-19)"
  if [[ "$clang_ver" == "missing" ]]; then
    clang_ver="$(first_line_or_missing clang++)"
  fi
  cmake_ver="$(first_line_or_missing cmake)"
  py_ver="$(first_line_or_missing python3)"

  cat >"$out_file" <<EOF
timestamp_utc: ${ts}
git_sha: ${git_sha}
git_short_sha: ${git_short}
git_dirty: ${git_dirty}
os: ${os_pretty} (${kernel})
cpu_model: ${cpu_model}
cpu_cores: ${cpu_cores}
ram_total_gib: ${ram_total}
ram_available_gib: ${ram_avail}
disk_fs: ${disk_fs}
disk_avail: ${disk_avail}
compiler_gcc: ${gcc_ver}
compiler_clang: ${clang_ver}
cmake_version: ${cmake_ver}
python_version: ${py_ver}
cold_tier: simulated (DelayedFs)
EOF
}

validate_machine_info() {
  local target="$1"
  if [[ ! -s "$target" ]]; then
    echo "machine.sh: FAIL missing or empty file: $target" >&2
    return 1
  fi

  local required_keys=(
    timestamp_utc
    git_sha
    os
    cpu_model
    cpu_cores
    ram_total_gib
    disk_fs
    compiler_gcc
    python_version
    cold_tier
  )
  local key val
  for key in "${required_keys[@]}"; do
    val="$(awk -F': ' -v k="$key" '$1 == k {sub(/^[^:]*: /, ""); print; exit}' "$target")"
    if [[ -z "$val" ]]; then
      echo "machine.sh: FAIL missing or empty field '${key}' in $target" >&2
      return 1
    fi
  done
  echo "machine.sh: OK ($target)"
}

main() {
  local mode="write"
  local target="machine.txt"
  local check_file=""

  while [[ $# -gt 0 ]]; do
    case "$1" in
      --out)
        [[ $# -ge 2 ]] || { usage; exit 2; }
        target="$2"
        shift 2
        ;;
      --check)
        mode="check"
        shift
        if [[ $# -gt 0 && "$1" != --* ]]; then
          check_file="$1"
          shift
        fi
        ;;
      -h|--help)
        usage
        exit 0
        ;;
      *)
        target="$1"
        shift
        ;;
    esac
  done

  if [[ "$mode" == "write" ]]; then
    write_machine_info "$target"
  else
    if [[ -n "$check_file" ]]; then
      validate_machine_info "$check_file"
    else
      CLEANUP_DIR="$(mktemp -d)"
      trap 'rm -rf -- "${CLEANUP_DIR:-}"' EXIT
      write_machine_info "$CLEANUP_DIR/machine.txt"
      validate_machine_info "$CLEANUP_DIR/machine.txt"
    fi
  fi
}

main "$@"
