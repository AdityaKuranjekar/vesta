#!/usr/bin/env python3
"""Offline validator for GitHub Actions CI/Nightly workflows and status badges."""

from __future__ import annotations

import json
from pathlib import Path
import re
import sys

REPO_ROOT = Path(__file__).resolve().parent.parent.parent
CI_PATH = REPO_ROOT / ".github" / "workflows" / "ci.yml"
NIGHTLY_PATH = REPO_ROOT / ".github" / "workflows" / "nightly.yml"
BADGES_PATH = REPO_ROOT / "docs" / "badges.md"
PRESETS_PATH = REPO_ROOT / "CMakePresets.json"

try:
    import yaml  # type: ignore[import-untyped]
except ImportError:
    yaml = None


def parse_workflow_fallback(text: str) -> dict:
    """Minimal indentation-based YAML parser for GitHub Actions workflow files."""
    lines = text.splitlines()
    root: dict = {}
    section: str | None = None
    current_job: str | None = None
    current_step: dict | None = None
    in_run_block = False
    run_indent = 0
    in_env_block = False
    env_indent = 0

    for raw in lines:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            if in_run_block and current_step is not None:
                current_step["run"] += "\n"
            continue

        indent = len(raw) - len(raw.lstrip(" "))

        if in_run_block:
            if indent > run_indent:
                assert current_step is not None
                current_step["run"] += raw[run_indent:] + "\n"
                continue
            in_run_block = False

        if in_env_block:
            if indent > env_indent and ":" in stripped:
                k, v = stripped.split(":", 1)
                if current_step is not None:
                    current_step.setdefault("env", {})[k.strip()] = v.strip().strip('"\'')
                continue
            in_env_block = False

        if indent == 0:
            current_job = None
            current_step = None
            if ":" in stripped:
                k, v = stripped.split(":", 1)
                key = k.strip()
                val = v.strip().strip('"\'')
                section = key
                if key == "jobs":
                    root["jobs"] = {}
                elif key == "on":
                    root["on"] = {}
                elif val:
                    root[key] = val
                else:
                    root[key] = {}
            continue

        if section == "on" and indent == 2 and ":" in stripped:
            k, _ = stripped.split(":", 1)
            root.setdefault("on", {})[k.strip()] = {}
            continue

        if section == "jobs":
            if indent == 2 and stripped.endswith(":"):
                current_job = stripped[:-1].strip()
                current_step = None
                root["jobs"][current_job] = {"steps": []}
                continue
            if current_job is not None:
                job = root["jobs"][current_job]
                if indent == 4 and ":" in stripped:
                    k, v = stripped.split(":", 1)
                    key = k.strip()
                    val = v.strip().strip('"\'')
                    if key == "steps":
                        job["steps"] = []
                    elif val:
                        job[key] = val
                elif indent == 6 and stripped.startswith("- "):
                    current_step = {}
                    job["steps"].append(current_step)
                    rest = stripped[2:].strip()
                    if ":" in rest:
                        k, v = rest.split(":", 1)
                        current_step[k.strip()] = v.strip().strip('"\'')
                elif current_step is not None and indent == 8 and ":" in stripped:
                    k, v = stripped.split(":", 1)
                    key = k.strip()
                    val = v.strip()
                    if key == "run":
                        if val in ("|", "|-", "|+", ">", ">-"):
                            current_step["run"] = ""
                            in_run_block = True
                            run_indent = indent
                        else:
                            current_step["run"] = val
                    elif key == "env":
                        current_step["env"] = {}
                        in_env_block = True
                        env_indent = indent
                    else:
                        current_step[key] = val.strip('"\'')
    return root


def load_yaml(path: Path) -> dict:
    text = path.read_text(encoding="utf-8")
    if yaml is not None:
        data = yaml.safe_load(text)
        if not isinstance(data, dict):
            raise ValueError(f"{path} did not parse to a mapping")
        # PyYAML 1.1 parses bare `on:` as boolean True
        if True in data and "on" not in data:
            data["on"] = data.pop(True)
        return data
    return parse_workflow_fallback(text)


def job_run_text(job: dict) -> str:
    parts: list[str] = []
    for step in job.get("steps", []):
        if not isinstance(step, dict):
            continue
        env = step.get("env")
        if isinstance(env, dict):
            for k, v in env.items():
                parts.append(f"{k}={v}")
        run = step.get("run")
        if isinstance(run, str):
            parts.append(run)
    return "\n".join(parts)


def check_packages(job_name: str, text: str, packages: list[str], errors: list[str]) -> None:
    for pkg in packages:
        if not re.search(rf"(?<!\S){re.escape(pkg)}(?!\S)", text):
            errors.append(f"{job_name}: missing required apt package '{pkg}'")


def check_presets_and_scripts(
    wf_name: str, wf: dict, valid_presets: set[str], errors: list[str]
) -> None:
    for job_name, job in wf.get("jobs", {}).items():
        text = job_run_text(job)
        for m in re.finditer(r"--preset\s+([A-Za-z0-9_-]+)", text):
            preset = m.group(1)
            if preset not in valid_presets:
                errors.append(
                    f"{wf_name}:{job_name}: unknown CMake preset '{preset}' "
                    f"(valid: {sorted(valid_presets)})"
                )
        for m in re.finditer(
            r"(?<!\S)((?:scripts|tests)/[A-Za-z0-9_./-]+\.(?:sh|py))(?!\S)", text
        ):
            rel = m.group(1)
            if not (REPO_ROOT / rel).is_file():
                errors.append(f"{wf_name}:{job_name}: referenced script does not exist: {rel}")


def validate_ci(ci: dict, valid_presets: set[str], errors: list[str]) -> None:
    triggers = ci.get("on", {})
    if not isinstance(triggers, dict) or "push" not in triggers or "pull_request" not in triggers:
        errors.append("ci.yml: must trigger on both push and pull_request")

    jobs = ci.get("jobs", {})
    required_jobs = [
        "gcc14-debug",
        "gcc14-release",
        "clang19-asan",
        "clang19-tsan",
        "clang19-tidy",
        "clang19-fuzz",
        "python-and-static",
        "guards",
    ]
    for name in required_jobs:
        if name not in jobs:
            errors.append(f"ci.yml: missing required job '{name}'")

    for name, job in jobs.items():
        if job.get("runs-on") != "ubuntu-24.04":
            errors.append(f"ci.yml:{name}: expected runs-on 'ubuntu-24.04'")
        if not job.get("steps"):
            errors.append(f"ci.yml:{name}: job has no steps")

    gcc_pkgs = ["g++-14", "libssl-dev", "cmake", "ninja-build", "ccache", "pkg-config"]
    clang_pkgs = [
        "clang-19",
        "lld-19",
        "libclang-rt-19-dev",
        "libstdc++-14-dev",
        "libssl-dev",
        "cmake",
        "ninja-build",
        "ccache",
        "pkg-config",
    ]

    for job_name, preset in [("gcc14-debug", "debug"), ("gcc14-release", "release")]:
        if job_name in jobs:
            txt = job_run_text(jobs[job_name])
            check_packages(f"ci.yml:{job_name}", txt, gcc_pkgs, errors)
            for cmd in (
                f"cmake --preset {preset}",
                f"cmake --build --preset {preset}",
                f"ctest --preset {preset}",
            ):
                if cmd not in txt:
                    errors.append(f"ci.yml:{job_name}: missing '{cmd}'")

    for job_name, preset in [("clang19-asan", "asan"), ("clang19-tsan", "tsan")]:
        if job_name in jobs:
            txt = job_run_text(jobs[job_name])
            check_packages(f"ci.yml:{job_name}", txt, clang_pkgs, errors)
            for cmd in (
                f"cmake --preset {preset}",
                f"cmake --build --preset {preset}",
                f"ctest --preset {preset}",
            ):
                if cmd not in txt:
                    errors.append(f"ci.yml:{job_name}: missing '{cmd}'")

    if "clang19-tidy" in jobs:
        txt = job_run_text(jobs["clang19-tidy"])
        check_packages(
            "ci.yml:clang19-tidy",
            txt,
            [
                "clang-19",
                "clang-tidy-19",
                "libclang-rt-19-dev",
                "libstdc++-14-dev",
                "libssl-dev",
                "cmake",
                "ninja-build",
                "pkg-config",
            ],
            errors,
        )
        for needle in (
            "cmake --preset asan",
            "compile_commands.json",
            "clang-tidy-19",
            "scripts/verify/tidy_diff.sh",
        ):
            if needle not in txt:
                errors.append(f"ci.yml:clang19-tidy: missing '{needle}'")

    if "clang19-fuzz" in jobs:
        txt = job_run_text(jobs["clang19-fuzz"])
        check_packages("ci.yml:clang19-fuzz", txt, clang_pkgs, errors)
        for needle in (
            "cmake --preset fuzz",
            "cmake --build --preset fuzz",
            "scripts/fuzz/run_all.sh 15",
        ):
            if needle not in txt:
                errors.append(f"ci.yml:clang19-fuzz: missing '{needle}'")

    if "python-and-static" in jobs:
        txt = job_run_text(jobs["python-and-static"])
        for needle in (
            "sdk/python",
            "scripts/bench/test_tracegen.py",
            "scripts/demo/test_demo.py",
            "tests/fixtures/gen.py --check",
            "VESTA_STATIC_ONLY=1",
            "scripts/verify/grafana_smoke.sh",
            "scripts/demo/record_all.sh --check",
            "scripts/verify/ci_workflow_check.py",
        ):
            if needle not in txt:
                errors.append(f"ci.yml:python-and-static: missing '{needle}'")

    if "guards" in jobs:
        txt = job_run_text(jobs["guards"])
        for needle in (
            "scripts/verify/syscall_guard.sh",
            "syscall_guard.sh --selftest",
            "scripts/lint/vesta_lint.py --selftest",
            "clang-format-19",
            "scripts/lint/cases",
        ):
            if needle not in txt:
                errors.append(f"ci.yml:guards: missing '{needle}'")

    check_presets_and_scripts("ci.yml", ci, valid_presets, errors)


def validate_nightly(nightly: dict, valid_presets: set[str], errors: list[str]) -> None:
    triggers = nightly.get("on", {})
    if (
        not isinstance(triggers, dict)
        or "schedule" not in triggers
        or "workflow_dispatch" not in triggers
    ):
        errors.append("nightly.yml: must trigger on schedule and workflow_dispatch")

    jobs = nightly.get("jobs", {})
    for name in ("fuzz-nightly", "release-bench", "lazyfs-note"):
        if name not in jobs:
            errors.append(f"nightly.yml: missing required job '{name}'")

    if "fuzz-nightly" in jobs:
        txt = job_run_text(jobs["fuzz-nightly"])
        check_packages(
            "nightly.yml:fuzz-nightly",
            txt,
            [
                "clang-19",
                "lld-19",
                "libclang-rt-19-dev",
                "libstdc++-14-dev",
                "libssl-dev",
                "cmake",
                "ninja-build",
                "ccache",
                "pkg-config",
            ],
            errors,
        )
        for needle in (
            "cmake --preset fuzz",
            "cmake --build --preset fuzz",
            "scripts/fuzz/run_all.sh 1800",
        ):
            if needle not in txt:
                errors.append(f"nightly.yml:fuzz-nightly: missing '{needle}'")

    if "release-bench" in jobs:
        txt = job_run_text(jobs["release-bench"])
        check_packages(
            "nightly.yml:release-bench",
            txt,
            ["g++-14", "libssl-dev", "cmake", "ninja-build", "ccache", "pkg-config"],
            errors,
        )
        for needle in ("cmake --preset release", "cmake --build --preset release", "--benchmark_min_time"):
            if needle not in txt:
                errors.append(f"nightly.yml:release-bench: missing '{needle}'")

    if "lazyfs-note" in jobs:
        txt = job_run_text(jobs["lazyfs-note"])
        if "local-only" not in txt or "FUSE" not in txt:
            errors.append("nightly.yml:lazyfs-note: must note local-only and FUSE unavailability")

    check_presets_and_scripts("nightly.yml", nightly, valid_presets, errors)


def validate_badges(errors: list[str]) -> None:
    if not BADGES_PATH.is_file():
        errors.append("docs/badges.md: file missing")
        return

    text = BADGES_PATH.read_text(encoding="utf-8")
    if "vesta-fs/vesta" in text:
        errors.append("docs/badges.md: still references old repo 'vesta-fs/vesta'")

    required_urls = [
        "https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml/badge.svg",
        "https://github.com/AdityaKuranjekar/vesta/actions/workflows/ci.yml",
        "https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml/badge.svg",
        "https://github.com/AdityaKuranjekar/vesta/actions/workflows/nightly.yml",
        "https://github.com/AdityaKuranjekar/vesta/blob/main/LICENSE",
    ]
    for url in required_urls:
        if url not in text:
            errors.append(f"docs/badges.md: missing expected URL '{url}'")

    for label in ("[![CI]", "[![Nightly]", "[![License]"):
        if label not in text:
            errors.append(f"docs/badges.md: missing badge '{label}'")

    for m in re.finditer(r"actions/workflows/([A-Za-z0-9_.-]+\.yml)", text):
        wf_file = REPO_ROOT / ".github" / "workflows" / m.group(1)
        if not wf_file.is_file():
            errors.append(f"docs/badges.md: workflow file does not exist: {wf_file}")


def main() -> int:
    errors: list[str] = []

    presets_data = json.loads(PRESETS_PATH.read_text(encoding="utf-8"))
    valid_presets = {
        p["name"]
        for p in presets_data.get("configurePresets", [])
        if not p.get("hidden", False)
    }

    for path in (CI_PATH, NIGHTLY_PATH):
        if not path.is_file():
            errors.append(f"missing workflow file: {path}")

    if not errors:
        ci = load_yaml(CI_PATH)
        nightly = load_yaml(NIGHTLY_PATH)
        validate_ci(ci, valid_presets, errors)
        validate_nightly(nightly, valid_presets, errors)
        validate_badges(errors)

    if errors:
        for err in errors:
            print(f"FAIL: {err}", file=sys.stderr)
        return 1

    print(
        f"ci_workflow_check PASS: ci.yml ({len(ci.get('jobs', {}))} jobs), "
        f"nightly.yml ({len(nightly.get('jobs', {}))} jobs), docs/badges.md OK"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
