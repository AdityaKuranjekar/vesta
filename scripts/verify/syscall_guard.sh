#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

call_re='(^|[^.>:[:alnum:]_])(::)?(fsync|fdatasync|rename|unlink|pwrite|ftruncate|mkdir|open|fallocate|link)[[:space:]]*\('
inc_re='<(unistd\.h|fcntl\.h|sys/stat\.h)>'

scan() {
  local root=$1 fail=0
  while IFS= read -r f; do
    [ "$f" = "$root/fs/posix_fs.cpp" ] && continue
    if grep -nE "$call_re" "$f" | grep -vE '^[0-9]+:[[:space:]]*//|^[0-9]+:[[:space:]]*(Status|Result<[^ ]+>)[[:space:]]+(mkdir|open)\(const std::string& path(, (fs::)?OpenMode mode)?\)[[:space:]]+override[[:space:]]*\{$' ; then fail=1; fi
    if grep -nE "$inc_re" "$f"; then fail=1; fi
  done < <(find "$root" -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.hpp' \) 2>/dev/null | sort)
  return $fail
}

if [ "${1:-}" = "--selftest" ]; then
  tmp=$(mktemp -d)
  trap 'rm -rf "$tmp"' EXIT
  mkdir -p "$tmp/ok" "$tmp/bad"
  printf 'void f() { fs.rename(a, b); crash.unlink(p); CrashFs::unlink(p); }\n' > "$tmp/ok/a.cpp"
  printf 'Status mkdir(const std::string& path) override {\n  return fs_.mkdir(path);\n}\n' >> "$tmp/ok/a.cpp"
  printf 'void f() { ::fsync(fd); }\n' > "$tmp/bad/a.cpp"
  printf '#include <unistd.h>\n' > "$tmp/bad/b.cpp"
  printf 'Status mkdir(const std::string& path) override {\n  return ::mkdir(path);\n}\n' > "$tmp/bad/c.cpp"
  scan "$tmp/ok" >/dev/null || { echo "selftest: false positive"; exit 1; }
  if scan "$tmp/bad" >/dev/null; then echo "selftest: missed violation"; exit 1; fi
  echo "syscall_guard selftest ok"
  exit 0
fi

if scan src; then
  echo "syscall_guard: ok"
else
  echo "syscall_guard: raw syscalls outside src/fs/posix_fs.cpp" >&2
  exit 1
fi
