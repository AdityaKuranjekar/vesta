# Commit Path CPU FlameGraph & Latency CCDF (T303)

## Artifacts

- [`assets/readme/flamegraph_commit.svg`](../../assets/readme/flamegraph_commit.svg): CPU flamegraph of `./build/release/bench_commit --benchmark_min_time=1s` captured with `perf record` (DWARF call stacks) and rendered with Brendan Gregg's `FlameGraph`.
- [`assets/readme/latency_ccdf_commit.svg`](../../assets/readme/latency_ccdf_commit.svg): Complementary cumulative distribution function (`CCDF = P(Latency > le)`) plotted at exact fixed histogram bucket bounds from `vesta_commit_latency_seconds`.
- [`assets/readme/latency_ccdf_commit.csv`](../../assets/readme/latency_ccdf_commit.csv): Machine-readable fixed-bucket increments, cumulative counts, CDF, and CCDF for both benchmark configurations.
- [`scripts/bench/generate_latency_ccdf.py`](../../scripts/bench/generate_latency_ccdf.py): Parser and standalone SVG/CSV generator that cross-checks histogram counts against Google Benchmark JSON output.

## Provenance

| Field | Value |
| --- | --- |
| Base commit | `f83415e` (`T258: Complete quick cache demos and benchmark durable commits`) |
| Source amendment | `benchmarks/bench_commit.cpp`: optional `VESTA_COMMIT_HISTOGRAM_OUT` export of pre/post timed-loop `metrics::Registry::render_prometheus()` snapshots and `latency_count == batch_count` check |
| Build preset | `cmake --preset release` (`RelWithDebInfo`, `g++-14` 14.2.0, C++23, DWARF debug symbols retained) |
| Host / kernel | `Linux 6.18.33.2-microsoft-standard-WSL2 x86_64`, 28 CPUs @ 2304 MHz, `perf_event_paranoid=2` |
| `perf` binary | `perf version 6.8.1` (`/home/aditya/vesta-wt/p-T255-ci-repair/build/tmp/cx-perf/extracted/usr/lib/linux-tools-6.8.0-31/perf`) |
| `perf` event & mode | Software event `-e cpu-clock -F 999 --call-graph dwarf,16384` (unprivileged, no `sudo`) |
| FlameGraph tool | `https://github.com/brendangregg/FlameGraph` commit `41fee1f` (`stackcollapse-perf.pl`, `flamegraph.pl`) |

### Exact Reproduction Commands

1. **Latency CCDF capture** (run without `perf` so DWARF stack unwinding does not perturb commit latency):

```bash
VESTA_COMMIT_HISTOGRAM_OUT=build/tmp/commit_histogram.prom \
  ./build/release/bench_commit --benchmark_min_time=1s \
  --benchmark_out=build/tmp/bench_commit.json --benchmark_out_format=json

python3 scripts/bench/generate_latency_ccdf.py \
  --histogram-in build/tmp/commit_histogram.prom \
  --benchmark-json build/tmp/bench_commit.json \
  --csv-out assets/readme/latency_ccdf_commit.csv \
  --svg-out assets/readme/latency_ccdf_commit.svg
```

2. **CPU FlameGraph capture**:

```bash
PERF=/home/aditya/vesta-wt/p-T255-ci-repair/build/tmp/cx-perf/extracted/usr/lib/linux-tools-6.8.0-31/perf
"$PERF" record -e cpu-clock -F 999 --call-graph dwarf,16384 \
  -o build/tmp/bench_commit.perf.data -- \
  ./build/release/bench_commit --benchmark_min_time=1s

"$PERF" script -i build/tmp/bench_commit.perf.data > build/tmp/bench_commit.script.txt
perl build/tmp/FlameGraph/stackcollapse-perf.pl build/tmp/bench_commit.script.txt > build/tmp/bench_commit.folded.txt
perl build/tmp/FlameGraph/flamegraph.pl \
  --title "Vesta bench_commit CPU FlameGraph (cpu-clock, DWARF call-graph)" \
  --subtitle "RelWithDebInfo g++-14 | perf 6.8.1 -e cpu-clock -F 999 --call-graph dwarf,16384 | --benchmark_min_time=1s" \
  --width 1400 \
  build/tmp/bench_commit.folded.txt > assets/readme/flamegraph_commit.svg
```

## Histogram Resolution & Methodology

`CommitPipeline` (`src/storage/commit_pipeline.cpp`) observes per-batch commit duration in integer microseconds (`clock_.steady_us() - started`) into `vesta_commit_latency_seconds`. In `src/metrics/metrics.cpp`, `Histogram` uses 26 fixed buckets:

- Buckets `0..23`: `2^i` µs (`0.000001 s` through `8.388608 s`, power-of-2 factor-of-2 resolution)
- Bucket `24`: `10,000,000` µs (`10 s`)
- Bucket `25`: `+Inf`

For each benchmark configuration, `generate_latency_ccdf.py` takes the final timed Google Benchmark invocation (cross-checked against `iterations` in `bench_commit.json`), subtracts the pre-loop cumulative bucket counts from the post-loop cumulative bucket counts, and computes:

- `CDF(le) = cumulative_delta(le) / total_batches`
- `CCDF(le) = P(Latency > le) = (total_batches - cumulative_delta(le)) / total_batches`

Because bucket widths double at each power-of-2 boundary (e.g., `(2.048, 4.096] ms`, `(4.096, 8.192] ms`, `(8.192, 16.384] ms`), quantiles are reported strictly as exact bucket intervals without synthetic intra-bucket interpolation.

## Measured Results

### Benchmark Throughput & Commit Latency Summary (Clean Run)

| Benchmark | Batches (`n`) | Committed Records | `syncs/batch` | Throughput (`records/s`) | Mean Wall (`real_time`) | Mean CPU (`cpu_time`) | Histogram Mean | `p50` Bucket | `p95` Bucket | `p99` Bucket | Max Bucket |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- | --- | --- | --- |
| `BM_Commit/queued_records:1/real_time` | 306 | 306 | 1.0 | 271.20/s | 3.687 ms | 0.097 ms | 3.684 ms | `(2.048, 4.096] ms` | `(4.096, 8.192] ms` | `(4.096, 8.192] ms` | `≤ 16.384 ms` |
| `BM_Commit/queued_records:64/real_time` | 263 | 16,832 | 1.0 | 12,947.26/s | 4.943 ms | 1.109 ms | 4.898 ms | `(4.096, 8.192] ms` | `(4.096, 8.192] ms` | `(4.096, 8.192] ms` | `≤ 8.192 ms` |

### Non-Zero Fixed Histogram Buckets (`vesta_commit_latency_seconds`)

| `queued_records` | Bucket Interval | `le` (ms) | Count | Cumulative | CDF | CCDF (`P(Latency > le)`) |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | `(2.048, 4.096] ms` | 4.096 | 268 | 268 | 0.875817 | 0.124183 |
| 1 | `(4.096, 8.192] ms` | 8.192 | 37 | 305 | 0.996732 | 0.003268 |
| 1 | `(8.192, 16.384] ms` | 16.384 | 1 | 306 | 1.000000 | 0.000000 |
| 64 | `(2.048, 4.096] ms` | 4.096 | 42 | 42 | 0.159696 | 0.840304 |
| 64 | `(4.096, 8.192] ms` | 8.192 | 221 | 263 | 1.000000 | 0.000000 |

### CPU FlameGraph Summary (`perf record -e cpu-clock`)

- **Captured samples**: 409 (`cpu-clock` @ 999 Hz, 8,507 `perf script` lines, 173 unique folded stacks).
- **Note on `cpu-clock` scope**: `cpu-clock` samples on-CPU execution; off-CPU time spent blocked inside `fdatasync` accounts for the gap between `real_time` and `cpu_time` (`3.687 ms` vs `0.097 ms` at `queued_records=1`; `4.943 ms` vs `1.109 ms` at `queued_records=64`).
- **Top inclusive `vesta::` frames**:
  - `vesta::storage::Engine::Impl::run_batch`: **95.4%**
  - `vesta::storage::CommitPipeline::run`: **93.6%**
  - `vesta::storage::CommitPipeline::stage`: **80.0%**
  - `vesta::session::encode_wal_payload`: **60.9%** (`vesta::net::json_quote` **30.3%**, `vesta::net::base64_encode` **21.8%**)
  - `vesta::storage::CommitPipeline::flush`: **13.4%**
  - `vesta::storage::RetryTable::insert`: **8.8%**
  - `vesta::session::apply`: **5.1%**
- **Top leaf (self) frame**: `std::string::push_back` (**34.0%**), driven by character-by-character JSON quoting and Base64 encoding during WAL payload serialization.
