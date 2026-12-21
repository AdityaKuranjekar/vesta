#!/usr/bin/env python3
"""Update or verify the VESTA_RESULTS block in README.md from benchmark and crash artifacts."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

SCRIPT_DIR = Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
DEFAULT_README = REPO_ROOT / "README.md"
DEFAULT_RESULTS_DIR = REPO_ROOT / "benchmarks" / "results"

START_MARKER = "<!-- VESTA_RESULTS:START -->"
END_MARKER = "<!-- VESTA_RESULTS:END -->"

MARKER_RE = re.compile(
    rf"({re.escape(START_MARKER)}\n)(.*?)(\n{re.escape(END_MARKER)})",
    re.DOTALL,
)


def parse_machine_txt(path: Path) -> dict[str, str]:
    info: dict[str, str] = {}
    if not path.is_file():
        return info
    for raw in path.read_text(encoding="utf-8").splitlines():
        if ":" not in raw:
            continue
        key, val = raw.split(":", 1)
        info[key.strip()] = val.strip()
    return info


def parse_summary_table(path: Path) -> list[str]:
    if not path.is_file():
        return []
    table_lines: list[str] = []
    for raw in path.read_text(encoding="utf-8").splitlines():
        stripped = raw.strip()
        if stripped.startswith("|") and stripped.endswith("|"):
            table_lines.append(stripped)
    return table_lines


def load_json_if_exists(path: Path) -> dict | None:
    if not path.is_file():
        return None
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else None
    except (OSError, json.JSONDecodeError):
        return None


def find_result_dir(results_root: Path, sha: str | None) -> Path | None:
    if sha:
        candidate = results_root / sha
        return candidate if candidate.is_dir() else None
    if not results_root.is_dir():
        return None
    # If results_root itself contains summary.md or machine.txt, treat it as the run dir.
    if (results_root / "summary.md").is_file() or (results_root / "machine.txt").is_file():
        return results_root
    candidates: list[Path] = []
    for child in results_root.iterdir():
        if not child.is_dir() or child.name in {"tmp", "lazyfs"}:
            continue
        has_artifact = any(
            (child / name).is_file()
            for name in ("summary.md", "machine.txt", "lazyfs/summary.json")
        )
        if has_artifact:
            candidates.append(child)
    if not candidates:
        return None
    candidates.sort(key=lambda p: (p.stat().st_mtime, p.name), reverse=True)
    return candidates[0]


def format_placeholder_block() -> str:
    return "\n".join(
        [
            "*Status: pending benchmark and crash-suite artifacts (`benchmarks/results/<sha>/`). "
            "Run `scripts/bench/run.sh --grid`, `scripts/crash/lazyfs_run.sh`, and "
            "`python3 scripts/docs/fill_readme.py` to populate this section.*",
            "",
            "### Crash Durability",
            "",
            "| Suite | Scope / Seeds | Confirmed Writes Lost | Negative Control (`VESTA_TEST_OMIT_SYNC=1`) | Median Recovery | Artifact |",
            "|---|---|---:|---|---:|---|",
            "| CrashFs (`INV-1`) | pending | pending | pending | pending | pending |",
            "| LazyFS on WSL2 `ext4` | pending | pending | pending | pending | pending |",
            "",
            "### Commit Throughput",
            "",
            "| Benchmark (`bench_commit`) | Batch Size | Throughput (records/s) | Syncs / Batch | Commit p50 | Commit p99 |",
            "|---|---:|---:|---:|---:|---:|",
            "| Group-commit WAL (`fdatasync`) | pending | pending | pending | pending | pending |",
            "",
            "### S3 / S4 1,000-Agent Cache Study (Cold Tier: Simulated via `DelayedFs`)",
            "",
            "*Note: Server, WAL, blobs, and cache arenas run real `vestad` code; the slow cold storage tier is **simulated** via `DelayedFs`, "
            "and agent lifecycles come from seeded synthetic traces (`scripts/bench/tracegen.py`). "
            "All grid cells—including losing cells—are preserved verbatim once generated.*",
            "",
            "| Policy | Budget % | Cold ms (Simulated) | Hit Rate | Byte Hit | Stall p50 ms | Stall p95 ms | Stall p99 ms | Wasted Prefetch B | Throughput ops/s | RSS MiB |",
            "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
            "| `lru` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            "| `gdsf` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            "| `arc` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            "| `retention` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            "| `prefetch` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            "",
            "*Hardware & provenance: pending `benchmarks/results/<sha>/machine.txt` and `benchmarks/results/<sha>/raw.csv`.*",
        ]
    )


def render_results_block(run_dir: Path | None, repo_root: Path) -> str:
    if run_dir is None:
        return format_placeholder_block()

    machine = parse_machine_txt(run_dir / "machine.txt")
    summary_table = parse_summary_table(run_dir / "summary.md")
    lazyfs = load_json_if_exists(run_dir / "lazyfs" / "summary.json")
    if lazyfs is None:
        lazyfs = load_json_if_exists(run_dir.parent / "lazyfs" / "summary.json")
    bench_commit = load_json_if_exists(run_dir / "bench_commit.json")

    if not machine and not summary_table and lazyfs is None and bench_commit is None:
        return format_placeholder_block()

    try:
        rel_dir = run_dir.resolve().relative_to(repo_root.resolve()).as_posix()
    except ValueError:
        rel_dir = run_dir.as_posix()

    sha_label = machine.get("git_short_sha") or run_dir.name
    lines: list[str] = [
        f"*Generated by `scripts/docs/fill_readme.py` from `{rel_dir}` (commit `{sha_label}`).*",
        "",
        "### Crash Durability",
        "",
        "| Suite | Scope / Seeds | Confirmed Writes Lost | Negative Control (`VESTA_TEST_OMIT_SYNC=1`) | Median Recovery | Artifact |",
        "|---|---|---:|---|---:|---|",
    ]

    crashfs_scope = "pending"
    crashfs_lost = "pending"
    crashfs_neg = "pending"
    crashfs_rec = "pending"
    crashfs_art = "pending"
    if lazyfs and isinstance(lazyfs.get("crashfs"), dict):
        cf = lazyfs["crashfs"]
        crashfs_scope = str(cf.get("scope", cf.get("seeds", "pending")))
        crashfs_lost = str(cf.get("lost_acks", "pending"))
        crashfs_neg = str(cf.get("negative_control", "pending"))
        crashfs_rec = str(cf.get("recovery_p50_ms", "pending"))
        crashfs_art = f"`{rel_dir}/lazyfs/summary.json`"
    lines.append(
        f"| CrashFs (`INV-1`) | {crashfs_scope} | {crashfs_lost} | {crashfs_neg} | {crashfs_rec} | {crashfs_art} |"
    )

    if lazyfs is not None:
        lf_scope = str(lazyfs.get("seeds", lazyfs.get("runs", "pending")))
        lf_lost = str(lazyfs.get("lost_acks", lazyfs.get("confirmed_writes_lost", "pending")))
        lf_neg = str(lazyfs.get("negative_control", "pending"))
        lf_rec = str(lazyfs.get("recovery_p50_ms", "pending"))
        lf_art = f"`{rel_dir}/lazyfs/summary.json`"
    else:
        lf_scope = lf_lost = lf_neg = lf_rec = lf_art = "pending"
    lines.append(
        f"| LazyFS on WSL2 `ext4` | {lf_scope} | {lf_lost} | {lf_neg} | {lf_rec} | {lf_art} |"
    )

    lines.extend(
        [
            "",
            "### Commit Throughput",
            "",
            "| Benchmark (`bench_commit`) | Batch Size | Throughput (records/s) | Syncs / Batch | Commit p50 | Commit p99 |",
            "|---|---:|---:|---:|---:|---:|",
        ]
    )
    if bench_commit and isinstance(bench_commit.get("benchmarks"), list) and bench_commit["benchmarks"]:
        for entry in bench_commit["benchmarks"]:
            name = str(entry.get("name", "bench_commit"))
            batch = str(entry.get("batch_size", "—"))
            rps = entry.get("items_per_second")
            rps_str = f"{rps:,.1f}" if isinstance(rps, (int, float)) else "—"
            spb = entry.get("syncs_per_batch")
            spb_str = f"{spb:.2f}" if isinstance(spb, (int, float)) else "—"
            p50 = entry.get("p50_us")
            p50_str = f"{p50:.1f} us" if isinstance(p50, (int, float)) else "—"
            p99 = entry.get("p99_us")
            p99_str = f"{p99:.1f} us" if isinstance(p99, (int, float)) else "—"
            lines.append(f"| `{name}` | {batch} | {rps_str} | {spb_str} | {p50_str} | {p99_str} |")
    else:
        lines.append("| Group-commit WAL (`fdatasync`) | pending | pending | pending | pending | pending |")

    lines.extend(
        [
            "",
            "### S3 / S4 1,000-Agent Cache Study (Cold Tier: Simulated via `DelayedFs`)",
            "",
            "*Note: Server, WAL, blobs, and cache arenas run real `vestad` code; the slow cold storage tier is **simulated** via `DelayedFs`, "
            "and agent lifecycles come from seeded synthetic traces (`scripts/bench/tracegen.py`). "
            "All grid cells—including losing cells—are preserved verbatim.*",
            "",
        ]
    )
    if summary_table:
        lines.extend(summary_table)
    else:
        lines.extend(
            [
                "| Policy | Budget % | Cold ms (Simulated) | Hit Rate | Byte Hit | Stall p50 ms | Stall p95 ms | Stall p99 ms | Wasted Prefetch B | Throughput ops/s | RSS MiB |",
                "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
                "| `lru` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
                "| `gdsf` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
                "| `arc` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
                "| `retention` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
                "| `prefetch` | pending | pending | pending | pending | pending | pending | pending | pending | pending | pending |",
            ]
        )

    lines.append("")
    if machine:
        cpu = machine.get("cpu_model", "unknown")
        cores = machine.get("cpu_cores", "unknown")
        ram = machine.get("ram_total_gib", "unknown")
        os_name = machine.get("os", "unknown")
        fs_type = machine.get("disk_fs", "unknown")
        cold = machine.get("cold_tier", "simulated (DelayedFs)")
        lines.append(
            f"*Hardware & provenance (`{rel_dir}/machine.txt`, `{rel_dir}/raw.csv`): "
            f"{cpu} ({cores} cores), {ram} GiB RAM, {os_name}, `{fs_type}`, cold tier: {cold}.*"
        )
    else:
        lines.append(
            f"*Hardware & provenance: see `{rel_dir}/machine.txt` and `{rel_dir}/raw.csv`.*"
        )

    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Populate or verify the VESTA_RESULTS block in README.md."
    )
    parser.add_argument("--readme", type=Path, default=DEFAULT_README, help="Path to README.md")
    parser.add_argument(
        "--results-dir",
        type=Path,
        default=DEFAULT_RESULTS_DIR,
        help="Directory containing <sha>/ benchmark outputs",
    )
    parser.add_argument("--sha", default=None, help="Specific results/<sha> subdirectory to read")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Exit non-zero if README.md VESTA_RESULTS block differs from rendered output",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Print the rendered VESTA_RESULTS block without modifying README.md",
    )
    args = parser.parse_args(argv)

    if not args.readme.is_file():
        print(f"fill_readme.py: FAIL README not found: {args.readme}", file=sys.stderr)
        return 1

    original = args.readme.read_text(encoding="utf-8")
    matches = list(MARKER_RE.finditer(original))
    if len(matches) != 1:
        print(
            f"fill_readme.py: FAIL expected exactly one {START_MARKER}..{END_MARKER} block, "
            f"found {len(matches)}",
            file=sys.stderr,
        )
        return 1

    run_dir = find_result_dir(args.results_dir, args.sha)
    if args.sha and run_dir is None:
        print(
            f"fill_readme.py: FAIL requested SHA directory not found: {args.results_dir / args.sha}",
            file=sys.stderr,
        )
        return 1

    rendered = render_results_block(run_dir, REPO_ROOT)

    if args.dry_run:
        print(f"{START_MARKER}\n{rendered}\n{END_MARKER}")
        return 0

    current_inner = matches[0].group(2)
    if args.check:
        if current_inner != rendered:
            print(
                "fill_readme.py: FAIL README.md VESTA_RESULTS block is out of date. "
                "Run `python3 scripts/docs/fill_readme.py` to update it.",
                file=sys.stderr,
            )
            return 1
        source = str(run_dir) if run_dir is not None else "placeholder (no committed results yet)"
        print(f"fill_readme.py: OK ({args.readme.name} matches {source})")
        return 0

    updated = MARKER_RE.sub(lambda m: f"{m.group(1)}{rendered}{m.group(3)}", original, count=1)
    if updated != original:
        args.readme.write_text(updated, encoding="utf-8", newline="\n")
        print(f"fill_readme.py: UPDATED {args.readme}")
    else:
        print(f"fill_readme.py: OK (no changes needed in {args.readme})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
