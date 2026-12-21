#!/usr/bin/env python3
# docs/charts: render README benchmark charts and the crash-testing proof card from result files.

import argparse
import csv
import json
import sys
from collections import defaultdict
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


DPI = 200
FIG_SIZE = (8, 4.5)
BG = "#0d1117"
INK = "#c9d1d9"
MUTED = "#8b949e"
GRID = "#21262d"
ACCENT = "#58a6ff"
PASS = "#3fb950"
FAIL = "#f0883e"
POLICY_ORDER = ["lru", "gdsf", "arc", "retention", "prefetch"]
POLICY_LABEL = {"lru": "LRU", "gdsf": "GDSF", "arc": "ARC", "retention": "Retention", "prefetch": "Prefetch"}
POLICY_COLOR = {"lru": "#8b949e", "gdsf": "#6e7681", "arc": "#484f58", "retention": "#c9d1d9", "prefetch": ACCENT}
POLICY_STYLE = {"lru": "-", "gdsf": "--", "arc": ":", "retention": "-.", "prefetch": "-"}

plt.rcParams.update({
    "font.family": "monospace",
    "font.monospace": ["DejaVu Sans Mono"],
    "text.color": INK,
    "axes.labelcolor": INK,
    "axes.edgecolor": MUTED,
    "xtick.color": MUTED,
    "ytick.color": MUTED,
    "axes.linewidth": 0.8,
    "figure.facecolor": BG,
    "axes.facecolor": BG,
    "savefig.facecolor": BG,
})
CACHE_HEADER = [
    "policy", "budget_pct", "cold_ms", "seed", "hit_rate", "byte_hit_rate",
    "stall_p50_ms", "stall_p95_ms", "stall_p99_ms", "wasted_prefetch_bytes", "throughput_ops", "rss_mb",
]


def style_axes(ax):
    ax.spines["top"].set_visible(False)
    ax.spines["right"].set_visible(False)
    ax.spines["left"].set_color(MUTED)
    ax.spines["bottom"].set_color(MUTED)
    ax.tick_params(labelsize=9)
    ax.yaxis.grid(True, color=GRID, linewidth=0.6)
    ax.set_axisbelow(True)


def save(fig, out_dir, name):
    path = out_dir / name
    fig.savefig(path, dpi=DPI, facecolor=BG)
    plt.close(fig)
    if path.stat().st_size >= 300 * 1024:
        raise RuntimeError(f"{name} is {path.stat().st_size} bytes, over the 300 KB limit")
    return path


def read_csv(path, header):
    with open(path, "r", encoding="utf-8", newline="") as f:
        reader = csv.reader(f)
        found = next(reader, None)
        if found != header:
            raise RuntimeError(f"{path}: header {found} does not match expected {header}")
        return [dict(zip(header, row)) for row in reader]


def mean(values):
    return sum(values) / len(values)


def render_cache_hit(raw_csv, out_dir):
    rows = read_csv(raw_csv, CACHE_HEADER)
    cells = defaultdict(list)
    budgets = set()
    for r in rows:
        key = (r["policy"], int(r["budget_pct"]))
        cells[key].append(float(r["hit_rate"]) * 100.0)
        budgets.add(int(r["budget_pct"]))
    budgets = sorted(budgets)
    policies = [p for p in POLICY_ORDER if any((p, b) in cells for b in budgets)]
    if not policies:
        raise RuntimeError(f"{raw_csv}: no policy rows")

    fig, ax = plt.subplots(figsize=FIG_SIZE)
    for p in policies:
        xs, ys = [], []
        for b in budgets:
            if (p, b) in cells:
                xs.append(b)
                ys.append(mean(cells[(p, b)]))
        ax.plot(xs, ys, marker="o", markersize=4, color=POLICY_COLOR[p], linestyle=POLICY_STYLE[p], linewidth=1.2, label=POLICY_LABEL[p])
    ax.set_xlabel("Cache budget (% of working set)", color=INK, fontsize=11)
    ax.set_ylabel("Hit rate (%, mean over seeds)", color=INK, fontsize=11)
    ax.set_xticks(budgets)
    ax.set_ylim(0, 100)
    style_axes(ax)
    ax.legend(frameon=False, fontsize=9, loc="lower right", labelcolor=INK)
    ax.set_title("Cache hit rate by eviction policy", loc="left", color=INK, fontsize=12)
    fig.tight_layout()
    return save(fig, out_dir, "cache_hit.png")


def load_commit_bench(bench_json):
    with open(bench_json, "r", encoding="utf-8") as f:
        data = json.load(f)
    by_batch = defaultdict(list)
    for row in data.get("benchmarks", []):
        if row.get("run_type") != "iteration":
            continue
        name = row["name"]
        if "queued_records:" not in name:
            continue
        batch = int(name.split("queued_records:")[1].split("/")[0])
        by_batch[batch].append(float(row["records/s"]))
    if not by_batch:
        raise RuntimeError(f"{bench_json}: no BM_Commit iteration rows")
    return by_batch, data.get("context", {})


def median(values):
    vals = sorted(values)
    mid = len(vals) // 2
    return vals[mid] if len(vals) % 2 else (vals[mid - 1] + vals[mid]) / 2


def render_commit_throughput(bench_json, out_dir):
    by_batch, host = load_commit_bench(bench_json)
    batches = sorted(by_batch)
    reps = len(by_batch[batches[0]])
    fig, ax = plt.subplots(figsize=FIG_SIZE)
    for i, b in enumerate(batches):
        vals = by_batch[b]
        med = median(vals)
        ax.bar(i, med, width=0.5, color="none", edgecolor=ACCENT, linewidth=1.2)
        ax.plot([i, i], [min(vals), max(vals)], color=MUTED, linewidth=0.8, zorder=2)
        ax.scatter([i] * len(vals), vals, s=14, color=MUTED, zorder=3)
        ax.text(i + 0.3, med, f"{med:,.0f}", va="center", fontsize=9, color=INK)
    ax.set_xticks(range(len(batches)))
    ax.set_xticklabels([f"{b} record{'s' if b > 1 else ''} per batch" for b in batches], fontsize=9)
    ax.set_xlim(-0.6, len(batches) - 0.4)
    ax.set_ylim(0, max(max(v) for v in by_batch.values()) * 1.15)
    ax.set_ylabel("Committed records per second", color=INK, fontsize=9)
    style_axes(ax)
    ax.set_title("Commit throughput by batch size", loc="left", color=INK, fontsize=12)
    cpus = host.get("num_cpus", "?")
    mhz = host.get("mhz_per_cpu", "?")
    fig.text(
        0.01,
        0.02,
        f"bar: median of {reps} repetitions; dots: each repetition; line: min to max. "
        f"{cpus} CPUs at {mhz} MHz, WSL2, Release build.",
        fontsize=7,
        color=MUTED,
        ha="left",
    )
    fig.tight_layout(rect=(0, 0.06, 1, 1))
    return save(fig, out_dir, "commit_throughput.png")


def load_crash_summary(summary_json):
    with open(summary_json, "r", encoding="utf-8") as f:
        data = json.load(f)
    per_seed = data.get("per_seed", [])
    if not per_seed:
        raise RuntimeError(f"{summary_json}: no per_seed entries")
    return data, per_seed


def render_proof_card(summary_json, out_dir):
    data, per_seed = load_crash_summary(summary_json)
    seeds = len(per_seed)
    passed = sum(1 for s in per_seed if s.get("status") == "PASS")
    acked = sum(int(s["acked_count"]) for s in per_seed)
    lost = int(data["lost_acks"])
    sessions = sorted({int(s["verified_sessions"]) for s in per_seed})
    recovery = [int(s["recovery_ms"]) for s in per_seed]
    neg = data.get("negative_control_status", "not run")
    neg_caught = neg == "caught"

    fig = plt.figure(figsize=FIG_SIZE)
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_axis_off()
    ax.set_xlim(0, 1)
    ax.set_ylim(0, 1)

    ax.text(0.06, 0.88, "Crash testing", fontsize=20, color=INK, weight="bold", va="center")
    ax.text(0.06, 0.80, f"LazyFS power-loss injection, {seeds} seeds", fontsize=12, color=MUTED, va="center")
    ax.text(0.06, 0.035, "CrashFs INV-1 sweep (200 seeds) is reported separately.", fontsize=10, color=MUTED, va="center")

    rows = [
        ("Seeds passed", f"{passed} / {seeds}", PASS if passed == seeds else FAIL),
        ("Acknowledged writes checked", f"{acked:,}", INK),
        ("Lost acknowledged writes", f"{lost}", PASS if lost == 0 else FAIL),
        ("Recovery time", f"{min(recovery)} to {max(recovery)} ms", INK),
        ("Verified sessions per seed", ", ".join(str(s) for s in sessions), INK),
        ("Negative control (injected fault)", "caught" if neg_caught else neg, PASS if neg_caught else FAIL),
    ]
    y = 0.68
    for label, value, color in rows:
        ax.text(0.06, y, label, fontsize=13, color=INK, va="center")
        ax.text(0.94, y, value, fontsize=13, color=color, va="center", ha="right", weight="bold")
        ax.plot([0.06, 0.94], [y - 0.05, y - 0.05], color=GRID, linewidth=0.6)
        y -= 0.104

    return save(fig, out_dir, "proof_card.png")


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache-csv", type=Path, help="cache sweep raw.csv (omit to skip cache chart)")
    parser.add_argument("--crash-summary", required=True, type=Path, help="lazyfs summary.json")
    parser.add_argument("--commit-json", type=Path, help="bench_commit.json (omit to skip throughput chart)")
    parser.add_argument("--out", required=True, type=Path, help="output directory for PNGs")
    args = parser.parse_args(argv)
    args.out.mkdir(parents=True, exist_ok=True)

    written = []
    if args.commit_json:
        written.append(render_commit_throughput(args.commit_json, args.out))
    if args.cache_csv:
        written.append(render_cache_hit(args.cache_csv, args.out))
    written.append(render_proof_card(args.crash_summary, args.out))
    for path in written:
        print(path)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
