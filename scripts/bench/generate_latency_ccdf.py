#!/usr/bin/env python3
"""Generate exact fixed-bucket commit latency CCDF CSV and SVG from bench_commit output."""

from __future__ import annotations

import argparse
import csv
import json
import math
import re
from pathlib import Path

HEADER_RE = re.compile(r"^# VESTA_BENCH_HISTOGRAM\s+(.*)$")
BUCKET_RE = re.compile(r'^vesta_commit_latency_seconds_bucket\{le="([^"]+)"\}\s+(\d+)$')
SUM_RE = re.compile(r"^vesta_commit_latency_seconds_sum\s+([0-9.eE+-]+)$")
COUNT_RE = re.compile(r"^vesta_commit_latency_seconds_count\s+(\d+)$")


def parse_kv(text: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for token in text.strip().split():
        if "=" in token:
            k, v = token.split("=", 1)
            out[k] = v
    return out


def parse_histogram_file(path: Path) -> dict[int, dict]:
    runs: dict[int, dict] = {}
    current_meta: dict[str, str] | None = None
    current_phase: str | None = None
    pending_before: dict[int, tuple[dict[str, str], dict[str, int], float, int]] = {}

    buckets: dict[str, int] = {}
    bucket_order: list[str] = []
    hist_sum = 0.0
    hist_count = 0

    def flush() -> None:
        nonlocal buckets, bucket_order, hist_sum, hist_count
        if current_meta is None or current_phase is None:
            return
        qr = int(current_meta["queued_records"])
        if current_phase == "before":
            pending_before[qr] = (dict(current_meta), dict(buckets), hist_sum, hist_count)
        elif current_phase == "after":
            meta, b_buckets, b_sum, b_count = pending_before.pop(qr)
            deltas = []
            prev_cum = 0
            for le in bucket_order:
                cum = buckets[le] - b_buckets[le]
                inc = cum - prev_cum
                if inc < 0:
                    raise ValueError(f"Negative bucket increment for queued_records={qr} le={le}: {inc}")
                deltas.append({"le": le, "bucket_increment": inc, "cumulative": cum})
                prev_cum = cum
            total = hist_count - b_count
            if total != int(meta["latency_count"]) or total != prev_cum:
                raise ValueError(
                    f"Count mismatch for queued_records={qr}: total={total}, "
                    f"meta={meta['latency_count']}, cum={prev_cum}"
                )
            runs[qr] = {
                "queued_records": qr,
                "iterations": int(meta["iterations"]),
                "committed_records": int(meta["committed_records"]),
                "batches": int(meta["batches"]),
                "wal_syncs": int(meta["wal_syncs"]),
                "latency_count": total,
                "latency_sum_us": int(meta["latency_sum_us"]),
                "latency_sum_s": hist_sum - b_sum,
                "buckets": deltas,
            }
        buckets = {}
        bucket_order = []
        hist_sum = 0.0
        hist_count = 0

    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        m = HEADER_RE.match(line)
        if m:
            flush()
            kv = parse_kv(m.group(1))
            current_meta = kv
            current_phase = kv["phase"]
            continue
        bm = BUCKET_RE.match(line)
        if bm:
            le, val = bm.group(1), int(bm.group(2))
            if le not in buckets:
                bucket_order.append(le)
            buckets[le] = val
            continue
        sm = SUM_RE.match(line)
        if sm:
            hist_sum = float(sm.group(1))
            continue
        cm = COUNT_RE.match(line)
        if cm:
            hist_count = int(cm.group(1))
            continue
    flush()
    return runs


def percentile_bucket(buckets: list[dict], total: int, q: float) -> tuple[float, float | None]:
    prev_ms = 0.0
    for b in buckets:
        le = b["le"]
        le_ms = None if le == "+Inf" else float(le) * 1000.0
        if b["cumulative"] / total >= q:
            return (prev_ms, le_ms)
        if le_ms is not None:
            prev_ms = le_ms
    return (prev_ms, None)


def fmt_ms(v: float | None) -> str:
    if v is None:
        return "+Inf"
    if v >= 100:
        return f"{v:.1f}"
    if v >= 1:
        return f"{v:.3f}".rstrip("0").rstrip(".")
    return f"{v:.4f}".rstrip("0").rstrip(".")


def write_csv(runs: dict[int, dict], out_path: Path) -> None:
    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("w", encoding="utf-8", newline="") as f:
        w = csv.writer(f)
        w.writerow([
            "queued_records",
            "le_seconds",
            "le_ms",
            "bucket_increment",
            "cumulative_count",
            "total_batches",
            "cdf",
            "ccdf",
        ])
        for qr in sorted(runs):
            run = runs[qr]
            total = run["latency_count"]
            for b in run["buckets"]:
                le = b["le"]
                le_ms = "+Inf" if le == "+Inf" else f"{float(le) * 1000.0:.6f}".rstrip("0").rstrip(".")
                cdf = b["cumulative"] / total
                ccdf = (total - b["cumulative"]) / total
                w.writerow([
                    qr,
                    le,
                    le_ms,
                    b["bucket_increment"],
                    b["cumulative"],
                    total,
                    f"{cdf:.6f}",
                    f"{ccdf:.6f}",
                ])


def render_svg(runs: dict[int, dict], summaries: dict[int, dict], out_path: Path) -> None:
    width, height = 980, 560
    ml, mr, mt, mb = 88, 40, 84, 120
    pw = width - ml - mr
    ph = height - mt - mb

    # Determine observed finite x-range in ms across all series
    nonzero_bounds: list[float] = []
    max_total = max(r["latency_count"] for r in runs.values())
    for run in runs.values():
        prev_le = None
        for b in run["buckets"]:
            le = b["le"]
            if le == "+Inf":
                continue
            le_ms = float(le) * 1000.0
            if b["bucket_increment"] > 0:
                if prev_le is not None:
                    nonzero_bounds.append(prev_le)
                nonzero_bounds.append(le_ms)
            prev_le = le_ms

    min_obs = min(nonzero_bounds) if nonzero_bounds else 0.1
    max_obs = max(nonzero_bounds) if nonzero_bounds else 100.0
    x_min = 2.0 ** (math.floor(math.log2(min_obs)) - 1)
    x_max = 2.0 ** (math.ceil(math.log2(max_obs)) + 1)

    y_min = 10.0 ** (math.floor(math.log10(1.0 / max_total)) - 0.3)
    y_min = min(y_min, 1e-3)
    y_max = 1.0

    def sx(x_ms: float) -> float:
        return ml + pw * (math.log10(x_ms) - math.log10(x_min)) / (math.log10(x_max) - math.log10(x_min))

    def sy(y: float) -> float:
        yc = max(y, y_min)
        return mt + ph * (math.log10(y_max) - math.log10(yc)) / (math.log10(y_max) - math.log10(y_min))

    colors = {1: "#2563eb", 64: "#dc2626"}
    lines: list[str] = []
    lines.append(f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" viewBox="0 0 {width} {height}">')
    lines.append("  <style>")
    lines.append("    .bg { fill: #ffffff; }")
    lines.append("    .title { font: 700 18px/1.2 -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; fill: #0f172a; }")
    lines.append("    .subtitle { font: 400 12px/1.3 -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; fill: #475569; }")
    lines.append("    .axis-label { font: 600 12px -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; fill: #1e293b; }")
    lines.append("    .tick { font: 400 11px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; fill: #334155; }")
    lines.append("    .grid { stroke: #e2e8f0; stroke-width: 1; }")
    lines.append("    .axis { stroke: #64748b; stroke-width: 1.25; }")
    lines.append("    .legend { font: 600 12px -apple-system, BlinkMacSystemFont, 'Segoe UI', Roboto, sans-serif; fill: #0f172a; }")
    lines.append("    .note { font: 400 11px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace; fill: #334155; }")
    lines.append("  </style>")
    lines.append(f'  <rect class="bg" x="0" y="0" width="{width}" height="{height}"/>')

    # Titles
    lines.append(f'  <text class="title" x="{ml}" y="34">Vesta Durable Commit Latency CCDF (bench_commit)</text>')
    lines.append(
        f'  <text class="subtitle" x="{ml}" y="54">'
        f'Exact P(Latency &gt; x) at fixed power-of-2 µs histogram bounds (vesta_commit_latency_seconds); no interpolation'
        f'</text>'
    )

    # Plot background
    lines.append(f'  <rect x="{ml}" y="{mt}" width="{pw}" height="{ph}" fill="#f8fafc" stroke="#cbd5e1" stroke-width="1"/>')

    # Y gridlines & ticks (decades + 0.5, 0.05)
    y_ticks = [1.0, 0.5, 0.1, 0.05, 0.01, 0.005, 0.001]
    for yt in y_ticks:
        if yt < y_min:
            continue
        yy = sy(yt)
        lines.append(f'  <line class="grid" x1="{ml}" y1="{yy:.1f}" x2="{ml + pw}" y2="{yy:.1f}"/>')
        label = f"{yt:g}"
        lines.append(f'  <text class="tick" x="{ml - 10}" y="{yy + 4:.1f}" text-anchor="end">{label}</text>')

    # X gridlines & ticks at powers of 2 ms
    exp = math.floor(math.log2(x_min))
    while True:
        xv = 2.0 ** exp
        if xv > x_max * 1.001:
            break
        if xv >= x_min * 0.999:
            xx = sx(xv)
            lines.append(f'  <line class="grid" x1="{xx:.1f}" y1="{mt}" x2="{xx:.1f}" y2="{mt + ph}"/>')
            lines.append(f'  <text class="tick" x="{xx:.1f}" y="{mt + ph + 18}" text-anchor="middle">{fmt_ms(xv)}</text>')
        exp += 1

    # Axes
    lines.append(f'  <line class="axis" x1="{ml}" y1="{mt}" x2="{ml}" y2="{mt + ph}"/>')
    lines.append(f'  <line class="axis" x1="{ml}" y1="{mt + ph}" x2="{ml + pw}" y2="{mt + ph}"/>')

    # Axis labels
    lines.append(f'  <text class="axis-label" x="{ml + pw / 2:.1f}" y="{mt + ph + 40}" text-anchor="middle">Commit Batch Latency Bound le (ms, log scale)</text>')
    lines.append(f'  <text class="axis-label" transform="translate(24, {mt + ph / 2:.1f}) rotate(-90)" text-anchor="middle">CCDF = P(Latency &gt; le) (log scale)</text>')

    # Plot step curves for each series
    for qr in sorted(runs):
        run = runs[qr]
        total = run["latency_count"]
        color = colors.get(qr, "#059669")
        pts: list[tuple[float, float, int]] = []
        for b in run["buckets"]:
            if b["le"] == "+Inf":
                continue
            le_ms = float(b["le"]) * 1000.0
            if le_ms < x_min or le_ms > x_max:
                continue
            ccdf = (total - b["cumulative"]) / total
            pts.append((le_ms, ccdf, b["bucket_increment"]))

        # Build step polyline: from (x_min, 1.0) across each bucket boundary
        path_cmds: list[str] = []
        prev_y = 1.0
        started = False
        zero_drop_x: float | None = None
        for le_ms, ccdf, _inc in pts:
            xx = sx(le_ms)
            if not started:
                path_cmds.append(f"M {sx(x_min):.1f} {sy(1.0):.1f}")
                started = True
            path_cmds.append(f"L {xx:.1f} {sy(prev_y):.1f}")
            if ccdf > 0.0:
                path_cmds.append(f"L {xx:.1f} {sy(ccdf):.1f}")
                prev_y = ccdf
            else:
                path_cmds.append(f"L {xx:.1f} {sy(y_min):.1f}")
                zero_drop_x = xx
                break
        if path_cmds:
            lines.append(f'  <path d="{" ".join(path_cmds)}" fill="none" stroke="{color}" stroke-width="2.5"/>')

        # Markers at observed bucket boundaries where CCDF > 0
        for le_ms, ccdf, inc in pts:
            if ccdf > 0.0 and (inc > 0 or ccdf < 1.0):
                xx = sx(le_ms)
                yy = sy(ccdf)
                lines.append(f'  <circle cx="{xx:.1f}" cy="{yy:.1f}" r="4" fill="{color}" stroke="#ffffff" stroke-width="1.2"/>')
        if zero_drop_x is not None:
            lines.append(f'  <circle cx="{zero_drop_x:.1f}" cy="{sy(y_min):.1f}" r="4" fill="#ffffff" stroke="{color}" stroke-width="2"/>')

    # Legend box
    lx, ly = ml + pw - 330, mt + 14
    lines.append(f'  <rect x="{lx}" y="{ly}" width="316" height="66" rx="6" fill="#ffffff" fill-opacity="0.94" stroke="#cbd5e1" stroke-width="1"/>')
    for idx, qr in enumerate(sorted(runs)):
        color = colors.get(qr, "#059669")
        s = summaries[qr]
        ry = ly + 22 + idx * 24
        lines.append(f'  <line x1="{lx + 12}" y1="{ry}" x2="{lx + 36}" y2="{ry}" stroke="{color}" stroke-width="2.5"/>')
        lines.append(f'  <circle cx="{lx + 24}" cy="{ry}" r="3.5" fill="{color}"/>')
        lines.append(
            f'  <text class="legend" x="{lx + 44}" y="{ry + 4}">'
            f'queued_records={qr} (n={s["batches"]}, mean={s["mean_ms"]:.2f} ms)'
            f'</text>'
        )

    # Footer summary with exact bucket intervals
    fy = mt + ph + 66
    for idx, qr in enumerate(sorted(runs)):
        s = summaries[qr]
        lines.append(
            f'  <text class="note" x="{ml}" y="{fy + idx * 18}">'
            f'queued_records={qr}: p50∈({fmt_ms(s["p50_ms"][0])},{fmt_ms(s["p50_ms"][1])}]ms  '
            f'p95∈({fmt_ms(s["p95_ms"][0])},{fmt_ms(s["p95_ms"][1])}]ms  '
            f'p99∈({fmt_ms(s["p99_ms"][0])},{fmt_ms(s["p99_ms"][1])}]ms  '
            f'max≤{fmt_ms(s["max_le_ms"])}ms  (open circle = CCDF reaches 0)'
            f'</text>'
        )

    lines.append("</svg>\n")
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--histogram-in", type=Path, required=True)
    ap.add_argument("--benchmark-json", type=Path, required=True)
    ap.add_argument("--csv-out", type=Path, required=True)
    ap.add_argument("--svg-out", type=Path, required=True)
    ap.add_argument("--summary-out", type=Path, required=False)
    args = ap.parse_args()

    runs = parse_histogram_file(args.histogram_in)
    bench_data = json.loads(args.benchmark_json.read_text(encoding="utf-8"))

    # Cross-check against Google Benchmark JSON
    bench_by_qr: dict[int, dict] = {}
    for entry in bench_data.get("benchmarks", []):
        m = re.search(r"queued_records:(\d+)", entry["name"])
        if m:
            bench_by_qr[int(m.group(1))] = entry

    summaries: dict[int, dict] = {}
    for qr, run in sorted(runs.items()):
        if qr in bench_by_qr:
            bj = bench_by_qr[qr]
            if int(bj["iterations"]) != run["iterations"]:
                raise ValueError(
                    f"Iteration mismatch for queued_records={qr}: "
                    f"json={bj['iterations']} histogram={run['iterations']}"
                )
        total = run["latency_count"]
        max_le_ms = None
        nonzero = []
        for b in run["buckets"]:
            if b["bucket_increment"] > 0:
                le_ms = None if b["le"] == "+Inf" else float(b["le"]) * 1000.0
                max_le_ms = le_ms
                nonzero.append({
                    "le_s": b["le"],
                    "le_ms": le_ms,
                    "count": b["bucket_increment"],
                    "cumulative": b["cumulative"],
                    "ccdf": (total - b["cumulative"]) / total,
                })
        summaries[qr] = {
            "queued_records": qr,
            "iterations": run["iterations"],
            "committed_records": run["committed_records"],
            "batches": run["batches"],
            "wal_syncs": run["wal_syncs"],
            "mean_ms": (run["latency_sum_us"] / total) / 1000.0,
            "p50_ms": percentile_bucket(run["buckets"], total, 0.50),
            "p90_ms": percentile_bucket(run["buckets"], total, 0.90),
            "p95_ms": percentile_bucket(run["buckets"], total, 0.95),
            "p99_ms": percentile_bucket(run["buckets"], total, 0.99),
            "max_le_ms": max_le_ms,
            "nonzero_buckets": nonzero,
            "benchmark_json": bench_by_qr.get(qr),
        }

    write_csv(runs, args.csv_out)
    render_svg(runs, summaries, args.svg_out)
    if args.summary_out:
        args.summary_out.parent.mkdir(parents=True, exist_ok=True)
        args.summary_out.write_text(json.dumps(summaries, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(summaries, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
