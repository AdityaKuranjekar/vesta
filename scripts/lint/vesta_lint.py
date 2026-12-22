#!/usr/bin/env python3
"""Vesta static lint checker (R39 split: VL001,002,004,006,007,010,012,014,016)."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path
import re
import subprocess
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
MESSAGES_PATH = SCRIPT_DIR / "messages.yaml"
ALLOWLIST_PATH = SCRIPT_DIR / "allowlist.txt"
CASES_DIR = SCRIPT_DIR / "cases"
EXPECTED_TESTS_PATH = REPO_ROOT / "tests" / "EXPECTED_TESTS.txt"

CPP_EXTS = {".h", ".hpp", ".hh", ".c", ".cc", ".cpp", ".cxx"}

ALLOWED_HEADER_RE = re.compile(r"^//\s+[A-Za-z0-9_./-]+:\s+\S.*$")
ALLOWED_SPEC_RE = re.compile(
    r"^//\s+SPEC:\s+(spec\.md#[A-Za-z0-9_.-]+|final\.md\s+L\d+-L\d+).*$"
)
ALLOWED_WHY_RE = re.compile(r"^//\s+WHY\(ADR-\d+\):\s+\S.*$")

TODO_RE = re.compile(r"\b(TODO|FIXME|XXX)\b")
VL002_SYSCALL_RE = re.compile(
    r"(?<![.\w>:])(?:(?:::|std::)?\b(?:fsync|fdatasync|rename|unlink|pwrite|pwrite64)\s*\(|\bO_CREAT\b)"
)
VL002_DECL_PREFIX_RE = re.compile(r"\b(?!return\b)\w+[&*]?\s+$")


def has_raw_syscall(line: str) -> bool:
    for m in VL002_SYSCALL_RE.finditer(line):
        if m.group(0).startswith("O_CREAT") or not VL002_DECL_PREFIX_RE.search(line[: m.start()]):
            return True
    return False
VL006_RE = re.compile(
    r"\b(?:std::rand\s*\(|time\s*\(\s*(?:nullptr|0|NULL)\s*\)|std::chrono::system_clock::now\s*\()"
)
VL007_RE = re.compile(r"\b(?:sleep_for|usleep)\s*\(")
VL012_RE = re.compile(
    r"\b(?:VESTA_LOG\w*|LOG\w*|log_\w+|logger\.\w+|spdlog::\w+|metric_\w+|emit_metric)\s*\([^;]*\b(?:token|payload|session_id)\b",
    re.IGNORECASE,
)
VL016_TEST_RE = re.compile(
    r"\bTEST(?:_F|_P)?\s*\(\s*([A-Za-z_]\w*)\s*,\s*([A-Za-z_]\w*)\s*\)"
)


@dataclass(frozen=True)
class Diagnostic:
    path: str
    line: int
    rule: str
    message: str

    def format(self) -> str:
        return f"{self.path}:{self.line}: {self.rule} {self.message}"


def load_messages(path: Path = MESSAGES_PATH) -> dict[str, str]:
    messages: dict[str, dict[str, str]] = {}
    current_rule: str | None = None
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.rstrip()
        if not line or line.lstrip().startswith("#"):
            continue
        if not line.startswith(" ") and line.endswith(":"):
            current_rule = line[:-1].strip()
            messages[current_rule] = {}
        elif current_rule is not None and ":" in line:
            key, val = line.strip().split(":", 1)
            val = val.strip()
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
                val = val[1:-1]
            messages[current_rule][key.strip()] = val
    formatted: dict[str, str] = {}
    for rule, fields in messages.items():
        problem = fields.get("problem", "").rstrip(".")
        root_cause = fields.get("root_cause", "").rstrip(".")
        fix = fields.get("fix", "").rstrip(".")
        formatted[rule] = (
            f"{problem}. Root cause: {root_cause}. Fix: {fix}. Do not suppress."
        )
    return formatted


def load_allowlist(path: Path = ALLOWLIST_PATH) -> set[tuple[str, str]]:
    allowed: set[tuple[str, str]] = set()
    if not path.exists():
        return allowed
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(":")
        if len(parts) >= 3 and parts[2].startswith("ADR-"):
            allowed.add((parts[0].replace("\\", "/"), parts[1]))
    return allowed


def load_expected_tests(path: Path = EXPECTED_TESTS_PATH) -> set[str]:
    if not path.exists():
        return set()
    tests: set[str] = set()
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        tests.add(line.split()[0])
    return tests


def lex_cpp(text: str) -> list[tuple[str, str, int]]:
    """Split C++ source into (kind, text, start_line) tokens."""
    tokens: list[tuple[str, str, int]] = []
    n = len(text)
    i = 0
    line = 1
    code_buf: list[str] = []
    code_start = 1

    def flush_code() -> None:
        if code_buf:
            tokens.append(("code", "".join(code_buf), code_start))
            code_buf.clear()

    while i < n:
        ch = text[i]
        nxt = text[i + 1] if i + 1 < n else ""

        if ch == "/" and nxt == "/":
            flush_code()
            start = i
            start_line = line
            while i < n and text[i] != "\n":
                i += 1
            tokens.append(("line_comment", text[start:i], start_line))
            continue

        if ch == "/" and nxt == "*":
            flush_code()
            start = i
            start_line = line
            i += 2
            while i < n and not (text[i] == "*" and i + 1 < n and text[i + 1] == "/"):
                if text[i] == "\n":
                    line += 1
                i += 1
            i = min(n, i + 2)
            tokens.append(("block_comment", text[start:i], start_line))
            continue

        if ch in ('"', "'"):
            flush_code()
            quote = ch
            start = i
            start_line = line
            i += 1
            while i < n:
                if text[i] == "\\":
                    i += 2
                    continue
                if text[i] == "\n":
                    line += 1
                if text[i] == quote:
                    i += 1
                    break
                i += 1
            tokens.append(("string", text[start:i], start_line))
            continue

        if not code_buf:
            code_start = line
        code_buf.append(ch)
        if ch == "\n":
            line += 1
        i += 1

    flush_code()
    return tokens


def strip_to_code(tokens: list[tuple[str, str, int]]) -> str:
    """Return code with comments and strings replaced by spaces (preserving newlines)."""
    out: list[str] = []
    for kind, txt, _ in tokens:
        if kind == "code":
            out.append(txt)
        elif kind == "string":
            out.append('""' + "\n" * txt.count("\n"))
        else:
            out.append(" " + "\n" * txt.count("\n"))
    return "".join(out)


def check_vl004(code_only: str, rel_path: str, messages: dict[str, str]) -> list[Diagnostic]:
    diags: list[Diagnostic] = []
    for m in re.finditer(r"\bcatch\s*\(([^)]*)\)\s*\{", code_only):
        param = m.group(1).strip()
        brace_start = m.end() - 1
        depth = 0
        end = brace_start
        for idx in range(brace_start, len(code_only)):
            if code_only[idx] == "{":
                depth += 1
            elif code_only[idx] == "}":
                depth -= 1
                if depth == 0:
                    end = idx
                    break
        body = code_only[brace_start + 1 : end].strip()
        line_no = code_only.count("\n", 0, m.start()) + 1
        if not body or (param == "..." and not re.search(r"\bthrow\b", body)):
            diags.append(Diagnostic(rel_path, line_no, "VL004", messages["VL004"]))
    return diags


def lint_file(
    rel_path: str,
    text: str,
    messages: dict[str, str],
    allowlist: set[tuple[str, str]],
    expected_tests: set[str] | None = None,
) -> list[Diagnostic]:
    norm = rel_path.replace("\\", "/")
    tokens = lex_cpp(text)
    code_only = strip_to_code(tokens)
    diags: list[Diagnostic] = []

    def add(line_no: int, rule: str) -> None:
        if (norm, rule) not in allowlist:
            diags.append(Diagnostic(norm, line_no, rule, messages[rule]))

    # VL001 and VL014 on comments
    for kind, txt, line_no in tokens:
        if kind == "line_comment":
            if TODO_RE.search(txt):
                add(line_no, "VL014")
                continue
            stripped = txt.strip()
            if line_no == 1 and ALLOWED_HEADER_RE.match(stripped):
                continue
            if ALLOWED_SPEC_RE.match(stripped) or ALLOWED_WHY_RE.match(stripped):
                continue
            add(line_no, "VL001")
        elif kind == "block_comment":
            if TODO_RE.search(txt):
                add(line_no, "VL014")
            else:
                add(line_no, "VL001")

    # Line-based checks on code_only
    is_posix_fs = norm.endswith("src/fs/posix_fs.cpp")
    is_clock = norm.endswith("clock.cpp") or norm.endswith("clock.hpp")
    is_test = norm.startswith("tests/") or "/tests/" in norm or Path(norm).name.startswith("VL007_")
    check_tests = norm.startswith("tests/") or "/tests/" in norm or Path(norm).name.startswith("VL016_")

    for idx, line in enumerate(code_only.splitlines(), start=1):
        if not is_posix_fs and has_raw_syscall(line):
            add(idx, "VL002")
        if not is_clock and VL006_RE.search(line):
            add(idx, "VL006")
        if is_test and VL007_RE.search(line):
            add(idx, "VL007")
        if VL012_RE.search(line):
            add(idx, "VL012")
        if check_tests:
            for tm in VL016_TEST_RE.finditer(line):
                full_name = f"{tm.group(1)}.{tm.group(2)}"
                exp = expected_tests if expected_tests is not None else set()
                if full_name not in exp and tm.group(1) not in exp and tm.group(2) not in exp:
                    add(idx, "VL016")

    # VL004 (multi-line aware)
    for d in check_vl004(code_only, norm, messages):
        if (norm, d.rule) not in allowlist:
            diags.append(d)

    return diags


def check_vl010(
    changed_paths: list[str],
    branch: str,
    messages: dict[str, str],
    allowlist: set[tuple[str, str]],
) -> list[Diagnostic]:
    if branch in ("main", "master", ""):
        return []
    diags: list[Diagnostic] = []
    for p in changed_paths:
        norm = p.replace("\\", "/")
        if norm.startswith("include/vesta/") or norm.startswith("tests/fixtures/"):
            if (norm, "VL010") not in allowlist:
                diags.append(Diagnostic(norm, 1, "VL010", messages["VL010"]))
    return diags


def current_branch() -> str:
    res = subprocess.run(
        ["git", "rev-parse", "--abbrev-ref", "HEAD"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    return res.stdout.strip() if res.returncode == 0 else ""


def git_changed_files() -> list[str]:
    res = subprocess.run(
        ["git", "diff", "--name-only", "main...HEAD"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    files = [line.strip() for line in res.stdout.splitlines() if line.strip()]
    staged = subprocess.run(
        ["git", "diff", "--name-only", "--cached"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
    )
    for line in staged.stdout.splitlines():
        if line.strip() and line.strip() not in files:
            files.append(line.strip())
    return files


def collect_cpp_files(paths: list[str]) -> list[Path]:
    result: list[Path] = []
    for raw in paths:
        p = Path(raw)
        if not p.is_absolute():
            p = REPO_ROOT / p
        if not p.exists():
            continue
        if p.is_file():
            if p.suffix in CPP_EXTS:
                result.append(p)
        else:
            for sub in sorted(p.rglob("*")):
                if sub.is_file() and sub.suffix in CPP_EXTS:
                    result.append(sub)
    return result


def run_selftest(messages: dict[str, str]) -> int:
    python_rules = [
        "VL001",
        "VL002",
        "VL004",
        "VL006",
        "VL007",
        "VL010",
        "VL012",
        "VL014",
        "VL016",
    ]
    failures = 0
    selftest_expected = {"WalSuite.ValidCase"}

    for rule in python_rules:
        bad_path = CASES_DIR / f"{rule}_bad.cpp"
        good_path = CASES_DIR / f"{rule}_good.cpp"
        if not bad_path.exists() or not good_path.exists():
            print(f"SELFTEST FAIL: missing case pair for {rule}", file=sys.stderr)
            failures += 1
            continue

        if rule == "VL010":
            bad_diags = check_vl010(["include/vesta/api.hpp"], "wbs/worker", messages, set())
            good_diags = check_vl010(["src/wal/wal.cpp"], "wbs/worker", messages, set())
            # Also ensure the fixture files themselves are clean of other rules
            bad_diags += lint_file(bad_path.name, bad_path.read_text(encoding="utf-8"), messages, set(), selftest_expected)
            good_diags += lint_file(good_path.name, good_path.read_text(encoding="utf-8"), messages, set(), selftest_expected)
        else:
            bad_diags = lint_file(
                bad_path.name,
                bad_path.read_text(encoding="utf-8"),
                messages,
                set(),
                selftest_expected,
            )
            good_diags = lint_file(
                good_path.name,
                good_path.read_text(encoding="utf-8"),
                messages,
                set(),
                selftest_expected,
            )

        bad_rules = {d.rule for d in bad_diags}
        if bad_rules != {rule}:
            print(
                f"SELFTEST FAIL: {bad_path.name} expected {{{rule}}}, got {bad_rules}",
                file=sys.stderr,
            )
            failures += 1
        elif not any(messages[rule] in d.format() for d in bad_diags):
            print(
                f"SELFTEST FAIL: {bad_path.name} message mismatch for {rule}",
                file=sys.stderr,
            )
            failures += 1

        if good_diags:
            print(
                f"SELFTEST FAIL: {good_path.name} expected clean, got {[d.format() for d in good_diags]}",
                file=sys.stderr,
            )
            failures += 1

    if failures == 0:
        print(f"SELFTEST PASS: {len(python_rules)} rules ({len(python_rules) * 2} cases)")
        return 0
    return 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Vesta static lint checker")
    parser.add_argument("--selftest", action="store_true", help="Run built-in lint case pairs")
    parser.add_argument("--changed", action="store_true", help="Lint files changed vs main")
    parser.add_argument("paths", nargs="*", help="Files or directories to lint")
    args = parser.parse_args(argv)

    messages = load_messages()
    if args.selftest:
        return run_selftest(messages)

    allowlist = load_allowlist()
    expected_tests = load_expected_tests()
    diags: list[Diagnostic] = []

    if args.changed:
        changed = git_changed_files()
        diags.extend(check_vl010(changed, current_branch(), messages, allowlist))
        files = [REPO_ROOT / p for p in changed if (REPO_ROOT / p).is_file() and Path(p).suffix in CPP_EXTS]
    else:
        targets = args.paths if args.paths else ["src", "tests"]
        files = collect_cpp_files(targets)

    for f in files:
        try:
            rel = str(f.resolve().relative_to(REPO_ROOT.resolve())).replace("\\", "/")
        except ValueError:
            rel = str(f).replace("\\", "/")
        diags.extend(lint_file(rel, f.read_text(encoding="utf-8"), messages, allowlist, expected_tests))

    for d in diags:
        print(d.format())
    return 1 if diags else 0


if __name__ == "__main__":
    sys.exit(main())
