#!/usr/bin/env python3
"""Verify README.md structure, links, ADRs, invariants, Mermaid block, markers, and prose hygiene."""

from __future__ import annotations

import argparse
from pathlib import Path
import re
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_README = REPO_ROOT / "README.md"

REQUIRED_SECTIONS = [
    "## The Problem",
    "## The Promise",
    "## Architecture",
    "## How It Is Proven",
    "## Results",
    "## Run It in 2 Commands",
    "## Tool Stack",
    "## Design Decisions",
    "## Known Limits",
    "## How This Was Built",
]

START_MARKER = "<!-- VESTA_RESULTS:START -->"
END_MARKER = "<!-- VESTA_RESULTS:END -->"

BANNED_HYPE_PATTERNS = [
    (r"\brevolutionary\b", "revolutionary"),
    (r"\bblazing[-\s]fast\b", "blazing-fast"),
    (r"\bgame[-\s]changer\b", "game-changer"),
    (r"\bproduction[-\s]ready\b", "production-ready"),
    (r"\bcutting[-\s]edge\b", "cutting-edge"),
    (r"\benterprise[-\s]grade\b", "enterprise-grade"),
    (r"\bnext[-\s]generation\b", "next-generation"),
    (r"\bseamless(?:ly)?\b", "seamless"),
    (r"\bsupercharged\b", "supercharged"),
    (r"\bunmatched\b", "unmatched"),
]

# Pending generated or sibling-task outputs allowed before their generating tasks run.
PENDING_ALLOWED_PREFIXES = ("assets/", "benchmarks/results/")
PENDING_ALLOWED_EXACT = {"docs/STORY.md"}

MD_LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)\s]+)(?:\s+\"[^\"]*\")?\)")


def strip_fenced_code_blocks(text: str) -> str:
    out: list[str] = []
    in_fence = False
    for line in text.splitlines():
        if line.lstrip().startswith("```"):
            in_fence = not in_fence
            out.append("")
            continue
        out.append("" if in_fence else line)
    return "\n".join(out)


def check_sections(text: str) -> list[str]:
    errors: list[str] = []
    lines = text.splitlines()
    positions: list[tuple[str, int]] = []
    for heading in REQUIRED_SECTIONS:
        idx = next((i for i, ln in enumerate(lines, 1) if ln.strip() == heading), None)
        if idx is None:
            errors.append(f"missing required section heading: '{heading}'")
        else:
            positions.append((heading, idx))
    for prev, curr in zip(positions, positions[1:]):
        if curr[1] <= prev[1]:
            errors.append(
                f"section out of order: '{curr[0]}' (line {curr[1]}) must appear after '{prev[0]}' (line {prev[1]})"
            )
    return errors


def check_links(text: str, repo_root: Path) -> tuple[list[str], int, int]:
    errors: list[str] = []
    prose = strip_fenced_code_blocks(text)
    checked = 0
    pending = 0
    for line_no, line in enumerate(prose.splitlines(), 1):
        for match in MD_LINK_RE.finditer(line):
            raw_target = match.group(1).strip()
            if raw_target.startswith(("http://", "https://", "mailto:", "#")):
                continue
            target = raw_target.split("#", 1)[0].split("?", 1)[0]
            if not target:
                continue
            checked += 1
            norm = target.lstrip("./")
            resolved = (repo_root / norm).resolve()
            if resolved.exists():
                continue
            if norm.startswith(PENDING_ALLOWED_PREFIXES) or norm in PENDING_ALLOWED_EXACT:
                pending += 1
                continue
            errors.append(f"broken local link at line {line_no}: '{raw_target}'")
    return errors, checked, pending


def check_adrs(text: str, repo_root: Path) -> list[str]:
    errors: list[str] = []
    for num in range(1, 17):
        rel = f"docs/design/adr/ADR-{num:03d}.md"
        if f"({rel})" not in text:
            errors.append(f"missing link to {rel}")
        if not (repo_root / rel).is_file():
            errors.append(f"ADR file missing on disk: {rel}")
    return errors


def check_invariants(text: str) -> list[str]:
    errors: list[str] = []
    for num in range(1, 17):
        pat = re.compile(rf"(?<![A-Za-z0-9-])INV-{num}(?![0-9])")
        if not pat.search(text):
            errors.append(f"missing invariant reference: INV-{num}")
    return errors


def check_mermaid(text: str) -> list[str]:
    errors: list[str] = []
    lines = text.splitlines()
    in_mermaid = False
    found = 0
    for line in lines:
        stripped = line.strip()
        if not in_mermaid and stripped == "```mermaid":
            in_mermaid = True
        elif in_mermaid and stripped == "```":
            in_mermaid = False
            found += 1
    if in_mermaid:
        errors.append("unclosed ```mermaid code block")
    if found == 0:
        errors.append("missing fenced ```mermaid architecture diagram")
    return errors


def check_markers(text: str) -> list[str]:
    errors: list[str] = []
    start_count = text.count(START_MARKER)
    end_count = text.count(END_MARKER)
    if start_count != 1:
        errors.append(f"expected exactly 1 '{START_MARKER}', found {start_count}")
    if end_count != 1:
        errors.append(f"expected exactly 1 '{END_MARKER}', found {end_count}")
    if start_count == 1 and end_count == 1:
        if text.index(START_MARKER) >= text.index(END_MARKER):
            errors.append(f"'{START_MARKER}' must appear before '{END_MARKER}'")
    return errors


def check_hype_words(text: str) -> list[str]:
    errors: list[str] = []
    for line_no, line in enumerate(text.splitlines(), 1):
        for pattern, label in BANNED_HYPE_PATTERNS:
            if re.search(pattern, line, re.IGNORECASE):
                errors.append(f"banned hype term '{label}' at line {line_no}")
    return errors


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Validate Vesta README.md.")
    parser.add_argument("--readme", type=Path, default=DEFAULT_README, help="Path to README.md")
    parser.add_argument(
        "--adr",
        action="store_true",
        help="Verify links and on-disk presence for docs/design/adr/ADR-001.md..ADR-016.md",
    )
    args = parser.parse_args(argv)

    if not args.readme.is_file():
        print(f"readme_check.py: FAIL README not found: {args.readme}", file=sys.stderr)
        return 1

    text = args.readme.read_text(encoding="utf-8")
    errors: list[str] = []

    first_heading = next((ln for ln in text.splitlines() if ln.startswith("#")), "")
    if first_heading.strip() != "# Vesta":
        errors.append("README's first heading must be '# Vesta'")

    errors.extend(check_sections(text))
    link_errors, link_count, pending_count = check_links(text, REPO_ROOT)
    errors.extend(link_errors)
    if args.adr:
        errors.extend(check_adrs(text, REPO_ROOT))
    errors.extend(check_invariants(text))
    errors.extend(check_mermaid(text))
    errors.extend(check_markers(text))
    errors.extend(check_hype_words(text))

    if errors:
        for err in errors:
            print(f"readme_check.py: FAIL {err}", file=sys.stderr)
        return 1

    adr_note = ", ADR-001..016" if args.adr else ""
    print(
        f"readme_check.py: OK ({len(REQUIRED_SECTIONS)} sections, "
        f"{link_count} local links [{pending_count} pending], "
        f"INV-1..16{adr_note}, mermaid, results markers, 0 hype words)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
