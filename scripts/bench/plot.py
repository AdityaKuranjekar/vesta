#!/usr/bin/env python3
"""bench/plot: render 7 benchmark PNGs (including headline_s3.png) from raw.csv."""

import argparse
import csv
import os
import statistics
import struct
import sys
import tempfile
import zlib
from collections import defaultdict

POLICIES = ["lru", "gdsf", "arc", "retention", "prefetch"]
POLICY_LABELS = {
    "lru": "LRU",
    "gdsf": "GDSF",
    "arc": "ARC",
    "retention": "Retention",
    "prefetch": "Prefetch",
}
PALETTE_HEX = {
    "lru": "#64748B",
    "gdsf": "#E69F00",
    "arc": "#56B4E9",
    "retention": "#009E73",
    "prefetch": "#0072B2",
}
PALETTE_RGB = {
    k: (int(v[1:3], 16), int(v[3:5], 16), int(v[5:7], 16))
    for k, v in PALETTE_HEX.items()
}

EXPECTED_PNGS = [
    "hit_rate.png",
    "byte_hit_rate.png",
    "resume_stall.png",
    "wasted_prefetch.png",
    "throughput.png",
    "rss.png",
    "headline_s3.png",
]

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"


def load_rows(csv_path):
    rows = []
    with open(csv_path, "r", encoding="utf-8", newline="") as f:
        for row in csv.DictReader(f):
            rows.append(
                {
                    "policy": row["policy"],
                    "budget_pct": int(row["budget_pct"]),
                    "cold_ms": int(row["cold_ms"]),
                    "seed": int(row["seed"]),
                    "hit_rate": float(row["hit_rate"]),
                    "byte_hit_rate": float(row["byte_hit_rate"]),
                    "stall_p50_ms": float(row["stall_p50_ms"]),
                    "stall_p95_ms": float(row["stall_p95_ms"]),
                    "stall_p99_ms": float(row["stall_p99_ms"]),
                    "wasted_prefetch_bytes": float(row["wasted_prefetch_bytes"]),
                    "throughput_ops": float(row["throughput_ops"]),
                    "rss_mb": float(row["rss_mb"]),
                }
            )
    if not rows:
        raise ValueError(f"no data rows in {csv_path}")
    return rows


def aggregate(rows):
    grouped = defaultdict(list)
    for r in rows:
        grouped[(r["policy"], r["budget_pct"], r["cold_ms"])].append(r)
    summary = {}
    for key, items in grouped.items():
        summary[key] = {
            col: statistics.mean(it[col] for it in items)
            for col in (
                "hit_rate",
                "byte_hit_rate",
                "stall_p50_ms",
                "stall_p95_ms",
                "stall_p99_ms",
                "wasted_prefetch_bytes",
                "throughput_ops",
                "rss_mb",
            )
        }
    return summary


def _png_chunk(tag, data):
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    )


def write_fallback_bar_png(path, bars):
    width, height = 640, 360
    bg = (250, 250, 252)
    axis = (51, 65, 85)
    grid = (226, 232, 240)
    buf = bytearray([bg[0], bg[1], bg[2]] * (width * height))

    def set_rect(x0, y0, x1, y1, rgb):
        x0 = max(0, min(width, int(x0)))
        x1 = max(0, min(width, int(x1)))
        y0 = max(0, min(height, int(y0)))
        y1 = max(0, min(height, int(y1)))
        r, g, b = rgb
        for y in range(y0, y1):
            base = y * width * 3
            for x in range(x0, x1):
                i = base + x * 3
                buf[i] = r
                buf[i + 1] = g
                buf[i + 2] = b

    left, right, top, bottom = 60, width - 30, 40, height - 45
    for step in range(5):
        gy = top + int((bottom - top) * step / 4)
        set_rect(left, gy, right, gy + 1, grid)
    set_rect(left, top, left + 2, bottom, axis)
    set_rect(left, bottom, right, bottom + 2, axis)

    max_val = max((v for _, v in bars), default=1.0)
    if max_val <= 0.0:
        max_val = 1.0
    n = max(1, len(bars))
    slot = (right - left - 20) / n
    bar_w = max(8, int(slot * 0.65))
    for idx, (pol, val) in enumerate(bars):
        bx0 = int(left + 10 + idx * slot + (slot - bar_w) / 2)
        bh = int(((max(0.0, val) / max_val) * (bottom - top - 10)))
        set_rect(bx0, bottom - bh, bx0 + bar_w, bottom, PALETTE_RGB.get(pol, axis))

    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        start = y * stride
        raw.extend(buf[start : start + stride])

    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    png = (
        PNG_SIGNATURE
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", zlib.compress(bytes(raw), level=6))
        + _png_chunk(b"IEND", b"")
    )
    with open(path, "wb") as f:
        f.write(png)


def render_with_fallback(summary, out_dir):
    budgets = sorted({k[1] for k in summary})
    colds = sorted({k[2] for k in summary})
    rep_budget = 25 if 25 in budgets else budgets[0]
    rep_cold = 50 if 50 in colds else colds[-1]

    def bars_for(metric, bud=rep_budget, cold=rep_cold):
        return [
            (pol, summary[(pol, bud, cold)][metric])
            for pol in POLICIES
            if (pol, bud, cold) in summary
        ]

    write_fallback_bar_png(os.path.join(out_dir, "hit_rate.png"), bars_for("hit_rate"))
    write_fallback_bar_png(
        os.path.join(out_dir, "byte_hit_rate.png"), bars_for("byte_hit_rate")
    )
    write_fallback_bar_png(
        os.path.join(out_dir, "resume_stall.png"), bars_for("stall_p95_ms")
    )
    write_fallback_bar_png(
        os.path.join(out_dir, "wasted_prefetch.png"),
        bars_for("wasted_prefetch_bytes"),
    )
    write_fallback_bar_png(
        os.path.join(out_dir, "throughput.png"), bars_for("throughput_ops")
    )
    write_fallback_bar_png(os.path.join(out_dir, "rss.png"), bars_for("rss_mb"))
    write_fallback_bar_png(
        os.path.join(out_dir, "headline_s3.png"), bars_for("stall_p95_ms")
    )


def render_with_matplotlib(summary, out_dir):
    import matplotlib

    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    budgets = sorted({k[1] for k in summary})
    colds = sorted({k[2] for k in summary})
    rep_budget = 25 if 25 in budgets else budgets[0]
    rep_cold = 50 if 50 in colds else colds[-1]

    def plot_metric_lines(filename, metric, ylabel, title):
        fig, axes = plt.subplots(
            1, len(colds), figsize=(5.2 * len(colds), 4.2), squeeze=False, sharey=True
        )
        for ax, cold in zip(axes[0], colds):
            for pol in POLICIES:
                xs = [b for b in budgets if (pol, b, cold) in summary]
                ys = [summary[(pol, b, cold)][metric] for b in xs]
                if xs:
                    ax.plot(
                        xs,
                        ys,
                        marker="o",
                        linewidth=2.0,
                        label=POLICY_LABELS[pol],
                        color=PALETTE_HEX[pol],
                    )
            ax.set_title(f"Simulated cold tier = {cold} ms")
            ax.set_xlabel("Cache budget (% working set)")
            ax.grid(True, linestyle="--", alpha=0.35)
        axes[0][0].set_ylabel(ylabel)
        axes[0][-1].legend(frameon=False, loc="best")
        fig.suptitle(title, fontsize=12, fontweight="bold")
        fig.tight_layout()
        fig.savefig(os.path.join(out_dir, filename), dpi=150)
        plt.close(fig)

    plot_metric_lines("hit_rate.png", "hit_rate", "Hit rate", "Cache Hit Rate by Policy")
    plot_metric_lines(
        "byte_hit_rate.png", "byte_hit_rate", "Byte hit rate", "Byte Hit Rate by Policy"
    )
    plot_metric_lines(
        "resume_stall.png",
        "stall_p95_ms",
        "Resume stall p95 (ms)",
        "Resume Stall p95 (Simulated Cold Tier)",
    )
    plot_metric_lines(
        "wasted_prefetch.png",
        "wasted_prefetch_bytes",
        "Wasted prefetch (bytes)",
        "Wasted Prefetch Bytes",
    )
    plot_metric_lines(
        "throughput.png",
        "throughput_ops",
        "Throughput (ops/s)",
        "Serial Throughput (taskset -c 2-5)",
    )
    plot_metric_lines(
        "rss.png", "rss_mb", "RSS (MiB)", "Resident Set Size (taskset -c 2-5)"
    )

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.5, 4.4))
    present = [p for p in POLICIES if (p, rep_budget, rep_cold) in summary]
    labels = [POLICY_LABELS[p] for p in present]
    colors = [PALETTE_HEX[p] for p in present]

    hits = [summary[(p, rep_budget, rep_cold)]["hit_rate"] * 100.0 for p in present]
    stalls = [summary[(p, rep_budget, rep_cold)]["stall_p95_ms"] for p in present]

    ax1.bar(labels, hits, color=colors)
    ax1.set_ylabel("Hit rate (%)")
    ax1.set_title("Hit Rate")
    ax1.grid(True, axis="y", linestyle="--", alpha=0.35)

    ax2.bar(labels, stalls, color=colors)
    ax2.set_ylabel("Resume stall p95 (ms)")
    ax2.set_title("Resume Stall p95")
    ax2.grid(True, axis="y", linestyle="--", alpha=0.35)

    fig.suptitle(
        f"S3 Headline ({rep_budget}% budget, {rep_cold} ms simulated cold tier)",
        fontsize=12,
        fontweight="bold",
    )
    fig.tight_layout()
    fig.savefig(os.path.join(out_dir, "headline_s3.png"), dpi=150)
    plt.close(fig)


def generate_plots(csv_path, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    rows = load_rows(csv_path)
    summary = aggregate(rows)
    try:
        import matplotlib  # noqa: F401

        render_with_matplotlib(summary, out_dir)
        backend = "matplotlib"
    except ImportError:
        render_with_fallback(summary, out_dir)
        backend = "stdlib-png"
    return backend


def verify_pngs(out_dir):
    for name in EXPECTED_PNGS:
        path = os.path.join(out_dir, name)
        if not os.path.isfile(path):
            raise RuntimeError(f"missing PNG: {path}")
        size = os.path.getsize(path)
        if size < 64:
            raise RuntimeError(f"PNG too small ({size} B): {path}")
        with open(path, "rb") as f:
            head = f.read(24)
        if not head.startswith(PNG_SIGNATURE) or head[12:16] != b"IHDR":
            raise RuntimeError(f"invalid PNG header: {path}")
        w, h = struct.unpack(">II", head[16:24])
        if w <= 0 or h <= 0:
            raise RuntimeError(f"invalid PNG dimensions ({w}x{h}): {path}")


def write_synthetic_csv(path):
    header = [
        "policy",
        "budget_pct",
        "cold_ms",
        "seed",
        "hit_rate",
        "byte_hit_rate",
        "stall_p50_ms",
        "stall_p95_ms",
        "stall_p99_ms",
        "wasted_prefetch_bytes",
        "throughput_ops",
        "rss_mb",
    ]
    base_hit = {
        "lru": 0.45,
        "gdsf": 0.56,
        "arc": 0.53,
        "retention": 0.69,
        "prefetch": 0.76,
    }
    with open(path, "w", encoding="utf-8", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(header)
        for pol in POLICIES:
            for bud in (10, 25, 50):
                for cold in (20, 50):
                    for seed in (1, 2, 3):
                        hit = min(0.98, base_hit[pol] + 0.004 * bud + 0.005 * seed)
                        bhit = max(0.0, hit - 0.03)
                        miss = 1.0 - hit
                        p50 = round(cold * miss * 0.4, 2)
                        p95 = round(cold * miss * 1.0, 2)
                        p99 = round(cold * miss * 1.4, 2)
                        wasted = 16384 * seed if pol == "prefetch" else 0
                        tput = round(12000 + bud * 40 + seed * 10, 1)
                        rss = round(128 + bud * 8.0, 1)
                        writer.writerow(
                            [
                                pol,
                                bud,
                                cold,
                                seed,
                                f"{hit:.4f}",
                                f"{bhit:.4f}",
                                p50,
                                p95,
                                p99,
                                wasted,
                                tput,
                                rss,
                            ]
                        )


def main():
    parser = argparse.ArgumentParser(description="Generate Vesta benchmark PNGs")
    parser.add_argument("--input", dest="input_csv", help="Path to raw.csv")
    parser.add_argument("--out", dest="out_dir", help="Output directory for PNGs")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Validate generated PNGs (runs synthetic pipeline self-test if --input omitted)",
    )
    args = parser.parse_args()

    if args.check:
        if args.input_csv:
            out_dir = args.out_dir or os.path.dirname(os.path.abspath(args.input_csv))
            backend = generate_plots(args.input_csv, out_dir)
            verify_pngs(out_dir)
            print(f"plot.py: OK ({len(EXPECTED_PNGS)} PNGs via {backend} in {out_dir})")
        elif args.out_dir:
            verify_pngs(args.out_dir)
            print(f"plot.py: OK ({len(EXPECTED_PNGS)} PNGs verified in {args.out_dir})")
        else:
            with tempfile.TemporaryDirectory() as tmp:
                csv_path = os.path.join(tmp, "raw.csv")
                out_dir = os.path.join(tmp, "plots")
                write_synthetic_csv(csv_path)
                backend = generate_plots(csv_path, out_dir)
                verify_pngs(out_dir)
                print(
                    f"plot.py: OK ({len(EXPECTED_PNGS)} PNGs self-test via {backend})"
                )
        return 0

    if not args.input_csv:
        parser.error("--input RAW_CSV is required unless --check is set")
    out_dir = args.out_dir or os.path.dirname(os.path.abspath(args.input_csv))
    backend = generate_plots(args.input_csv, out_dir)
    verify_pngs(out_dir)
    print(f"plot.py: wrote {len(EXPECTED_PNGS)} PNGs via {backend} to {out_dir}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
