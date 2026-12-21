"""Generate the Vesta crash report from CTest JUnit XML and an optional LazyFS summary.json."""

import argparse
import json
from pathlib import Path
import re
from xml.etree import ElementTree


CRASH_SUITES = ("INV-1", "INV-3", "INV-4", "INV-9", "INV-10", "INV-11")


def sha(value):
    if not re.fullmatch(r"[0-9a-f]{7,40}", value):
        raise argparse.ArgumentTypeError("expected a git commit SHA")
    return value


def passing_cases(path):
    cases = ElementTree.parse(path).findall(".//testcase")
    return {
        case.attrib["name"]
        for case in cases
        if case.find("failure") is None
        and case.find("error") is None
        and case.find("skipped") is None
        and case.get("status", "run") == "run"
    }


def lazyfs_section(path):
    if path is None or not path.is_file():
        return "Pending: the LazyFS run has not been executed, so no `summary.json` exists to report."
    data = json.loads(path.read_text(encoding="utf-8"))
    seeds = data["seeds_requested"]
    passed = data["seeds_passed"]
    acked = data["total_acked"]
    lost = data["total_lost_acks"]
    return (
        f"Mode `{data['mode']}`: {passed} of {seeds} seeds passed with {lost} lost acks "
        f"out of {acked} acknowledged operations. The negative control was "
        f"`{data['negative_control_status']}`.\n\n"
        f"Runner commit `{sha(data['git_sha'])}`, LazyFS commit `{sha(data['lazyfs_commit'])}`."
    )


def report(args):
    passing = passing_cases(args.ctest)
    missing = set(CRASH_SUITES) - passing
    if missing:
        raise ValueError("missing passing CTest suites: " + ", ".join(sorted(missing)))
    suites = ", ".join(f"`{suite}`" for suite in CRASH_SUITES)
    return f"""# Vesta crash report

## CrashFs

At `{args.ctest_sha}` the ASan/UBSan CTest run passed {suites}. `INV-1` swept
{args.inv1_seeds} seeds with 0 failures, so there were 0 lost acks.

## LazyFS

{lazyfs_section(args.lazyfs)}

See [the crash testing guide](testing/lazyfs.md) and the
[invariant test map](invariants.md) for reproduction commands.
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ctest", required=True, type=Path)
    parser.add_argument("--ctest-sha", required=True, type=sha)
    parser.add_argument("--inv1-seeds", required=True, type=int)
    parser.add_argument("--lazyfs", type=Path)
    parser.add_argument("--output", type=Path, default=Path("docs/crash-report.md"))
    args = parser.parse_args()
    try:
        text = report(args)
    except (OSError, ValueError, KeyError, ElementTree.ParseError, argparse.ArgumentTypeError) as exc:
        parser.exit(1, f"crash_report: {exc}\n")
    args.output.write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()
