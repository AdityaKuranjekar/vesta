# Solo Systems-Engineering Portfolio Showcase (2025–2026)

What makes senior tech leaders (VP Eng, Principal/Staff, CTOs) pause on LinkedIn & GitHub: **verifiable correctness under faults**, **honest tail-latency telemetry**, and **zero-setup visual proof** in the first 10 seconds.

## 1. Core Pillars That Signal Seniority

- **Crash-Consistency & Fault-Injection Demos**
  - **Jepsen-style reports** (`jepsen.io/analyses`): publish a reproducible `Nemesis` timeline (kill -9, `tc netem` partition, clock skew, fsync drop) + linearizability checker (Knossos/Porcupine) showing 0 violations across $N$ seeds.
  - **Deterministic Simulation Testing (DST)**: follow **TigerBeetle VOPR** (`github.com/tigerbeetle/tigerbeetle/blob/main/docs/internals/vopr.md`, `sim.tigerbeetle.com`, `tigerbeetle.com/blog/2026-08-20-protocol-aware-deterministic-simulation-testing/`) and **FoundationDB** (`apple.github.io/foundationdb/testing.html`) — single PRNG seed replays entire cluster history + disk/network faults deterministically.
  - **LinkedIn hook**: 15s clip of `kill -9` mid-transaction → automatic WAL replay → invariant checksums match (`0 lost commits`).
- **Live Dashboards (Prometheus + Grafana JSON)**
  - Ship `docker compose up` with Prometheus (`prom/prometheus:v3.x`) + Grafana (`grafana/grafana:11.x`) + versioned `dashboards/overview.json` provisioned via `provisioning/dashboards/`.
  - Use **Prometheus native histograms** (`histogram_quantile(0.99, sum by (le) (rate(req_duration_seconds_bucket[1m])))`) showing **p50, p95, p99, p99.9** alongside throughput, WAL fsync latency, and active fault-injection annotations.
- **Terminal Recordings (`vhs`, `asciinema`, `agg`)**
  - **Charmbracelet VHS v2.0.1** (`github.com/charmbracelet/vhs`): declarative `.tape` files in CI (v2 built-in terminal emulator, no Chrome/ttyd needed); outputs `.gif`/`.mp4`/`.webm` deterministically.
  - **asciinema v3.x + agg v1.9.0** (`github.com/asciinema/agg`): lossless `.cast` recordings converted to crisp GIFs for GitHub READMEs (keep < 5 MB, 800–1000px wide, 20–30s max).
- **Simulation & Fault-Recovery Plots (Matplotlib / Vega-Lite)**
  - Plot **latency CDF/CCDF (log-scale)**, **throughput vs. fault-injection timeline**, and **seed-sweep invariant pass rates**.
  - **Matplotlib 3.9+** (`matplotlib.org`) for publication-grade PNG/SVG; **Vega-Lite 5.x** (`vega.github.io/vega-lite`) via `vl2svg`/`vl2png` for JSON-driven, Git-diffable charts.
- **README Structure & Badges**
  - **Above-the-fold formula** (first screen): 1-line value prop → 15s hero GIF/MP4 → 4–6 **Shields.io** (`shields.io`) badges (CI status, DST seeds passed, license, language version, benchmark p99) → `make demo` (1-command run) → Architecture diagram → Benchmarks + Methodology → Fault-injection report link.
  - Include a **"What Breaks / Known Limitations"** section — leaders trust engineers who document failure modes.
- **Architecture Diagrams (Mermaid / Excalidraw)**
  - **Mermaid CLI v12.2.0** (`@mermaid-js/mermaid-cli`, `mmdc`): inline GitHub-rendered diagrams + exported high-DPI SVG/PNG for LinkedIn carousels; show data path vs. control path + persistence boundaries (`fsync`).
  - **Excalidraw** (`excalidraw.com`): commit `.excalidraw` JSON + exported `.svg` (light/dark) for system topology and state-machine walkthroughs.
- **Benchmark Honesty (HdrHistogram & Coordinated Omission)**
  - Follow Gil Tene's **"How NOT to Measure Latency"** (`infoq.com/presentations/latency-response-time/`, `github.com/HdrHistogram/HdrHistogram`).
  - Use **open-loop** fixed-rate load generators (`wrk2` `github.com/giltene/wrk2`, `oha`, `goose`, or custom Poisson arrival) with **coordinated-omission correction** enabled.
  - Report **p50 / p95 / p99 / p99.9 / max**, hardware specs (CPU, NVMe, kernel, `fio` baseline), warmup duration, and raw `.hgrm` files so anyone can verify.

## 2. Checklist: 14 Concrete Showcase Artifacts

| # | Artifact (Format) | Audience / Placement | Tool & Version | Exact Command |
|---|---|---|---|---|
| 1 | **Hero crash-recovery demo** (`hero.mp4` / `.gif`) | GitHub README top, LinkedIn video | `vhs` v2.0.1 | `vhs demos/hero.tape` (Set Output `assets/hero.mp4`, Width 1200, Height 650) |
| 2 | **Interactive CLI fault-injection cast** (`faults.gif`) | GitHub README / Blog | `asciinema` 3.x + `agg` v1.9.0 | `asciinema rec faults.cast -c "./bin/demo-faults" && agg --font-size 16 --theme monokai faults.cast assets/faults.gif` |
| 3 | **Deterministic Simulation (VOPR-style) seed replay** (`dst-replay.gif`) | GitHub DST section, LinkedIn | `vhs` v2.0.1 | `vhs demos/dst-seed.tape` (runs `./sim --seed 0x5EED1234 --fault-rate 0.05 --verify`) |
| 4 | **Jepsen-style linearizability timeline** (`history.svg`) | Crash-consistency report | Porcupine (`github.com/anishathalye/porcupine`) | `go test -run TestLinearizability -v ./... -viz-out assets/history.svg` |
| 5 | **Live Grafana p50/p99 + fault overlay** (`grafana-p99.png`) | README Observability, LinkedIn | Grafana 11.x + Playwright/headless | `npx playwright screenshot --viewport-size=1440,800 "http://localhost:3000/d/sys-ov?kiosk&from=now-15m&to=now" assets/grafana-p99.png` |
| 6 | **Exported Grafana Dashboard JSON** (`dashboards/overview.json`) | Repo reproducibility | `curl` + `jq` | `curl -s -u admin:admin http://localhost:3000/api/dashboards/uid/sys-ov \| jq '.dashboard' > dashboards/overview.json` |
| 7 | **Tail-latency CCDF (HdrHistogram, log-scale)** (`latency-ccdf.png`) | Benchmarks section, LinkedIn | `hdrhistogram` + `matplotlib` 3.9+ | `python scripts/plot_hdr.py --in bench/open_loop.hgrm --out assets/latency-ccdf.png --dpi 200` |
| 8 | **Coordinated Omission comparison plot** (`co-vs-corrected.svg`) | Benchmark Honesty callout | `vega-lite` 5.x (`vl2svg`) | `npx -p vega-lite vl2svg plots/co_comparison.vl.json assets/co-vs-corrected.svg` |
| 9 | **Open-loop benchmark raw run** (`wrk2-openloop.txt` + `.png`) | Benchmarks verification | `wrk2` (giltene/wrk2) | `wrk2 -t4 -c100 -d60s -R50000 --latency http://127.0.0.1:8080/kv > bench/wrk2-openloop.txt` |
| 10 | **Architecture & fsync boundary diagram** (`arch.svg`) | README Architecture, LinkedIn slide 2 | `@mermaid-js/mermaid-cli` v12.2.0 | `npx @mermaid-js/mermaid-cli -i docs/arch.mmd -o assets/arch.svg -t dark -b transparent` |
| 11 | **State-machine / Raft-VSR protocol diagram** (`protocol.svg`) | Deep-dive docs, LinkedIn carousel | Excalidraw (`excalidraw-brute-export-cli`) | `npx excalidraw-brute-export-cli -i docs/protocol.excalidraw -o assets/protocol.svg -f svg --dark` |
| 12 | **Throughput under network partition plot** (`partition-recovery.png`) | Fault-tolerance section | `matplotlib` 3.9+ | `python scripts/plot_partition.py --csv bench/partition.csv --out assets/partition-recovery.png` |
| 13 | **Flamegraph of hot path** (`flamegraph.svg`) | Performance engineering proof | `cargo-flamegraph` 0.6+ / `perf` | `cargo flamegraph --bench engine_bench -o assets/flamegraph.svg -- --bench` |
| 14 | **CI-verified README badge strip** (`README.md`) | Repo top fold | Shields.io (`shields.io`) | `[![DST Seeds](https://img.shields.io/badge/DST_Seeds-100k_Passed-brightgreen)](./docs/dst.md)` |

## 3. Distribution Playbook (LinkedIn + GitHub)

- **LinkedIn post structure**: 15s native MP4 (Artifact #1 or #3) → 3-sentence problem/invariant hook → 1 surprising bug DST caught (with exact seed) → honest p99.9 number + link to GitHub in comments/body.
- **GitHub polish**: Keep `assets/` under 10 MB total; auto-regenerate Mermaid/Vega/VHS artifacts in GitHub Actions so visuals never rot; pin exact tool versions in `Makefile` / `flake.nix`.
