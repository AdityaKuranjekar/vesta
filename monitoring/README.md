# Vesta Monitoring

This directory holds the Prometheus scrape config, recording and alert rules, and Grafana provisioning and dashboards for `vestad`.

## Setup

Start Vesta with the monitoring profile from the repository root:

```bash
docker compose --profile monitoring up -d --build
```

Endpoints (bound to loopback only):

- `http://127.0.0.1:9100/metrics` — `vestad` management metrics (Prometheus text 0.0.4)
- `http://127.0.0.1:9100/health` — `vestad` readiness check
- `http://127.0.0.1:9090` — Prometheus UI and API
- `http://127.0.0.1:3000` — Grafana UI (anonymous Viewer enabled; admin default `admin` / `vesta`)

Prometheus scrapes `vesta:9100/metrics` every 5 seconds and loads rule files from `/etc/prometheus/rules/*.yml` (mounted read-only from `./monitoring/rules`).

When running the v1.1 replication profile (`docker compose --profile monitoring --profile replication up -d`), Prometheus also scrapes `vesta-follower:9100/metrics` every 5 seconds with label `role="follower"`. If the replication profile is not running, the follower target stays down without affecting primary scraping.

## Metrics

All exported metrics use bounded labels only. Credentials, tokens, session IDs, and payload bytes are never emitted in metric names, labels, or alert annotations.

| Metric | Type | Bounded Labels | Description |
|---|---|---|---|
| `vesta_commit_latency_seconds` | Histogram | `le` | End-to-end durable commit latency (WAL append, `fdatasync`, and publication) |
| `vesta_fsync_batch_records` | Gauge / Summary | — | Number of WAL records amortized per group-commit `fdatasync` |
| `vesta_queue_depth` | Gauge | — | Current number of queued mutations waiting for the writer |
| `vesta_queue_bytes` | Gauge | — | Current queued mutation payload bytes |
| `vesta_write_path_open` | Gauge | — | Write-path status (`1` open, `0` closed after a persistence error) |
| `vesta_recovery_seconds` | Gauge | — | Duration of the last startup snapshot load and WAL replay |
| `vesta_cache_bytes` | Gauge | `tenant`, `kind` (`occupied` \| `reserved`) | Per-tenant charged cache bytes vs reserved arena quota |
| `vesta_resume_stall_seconds` | Histogram | `le` | Foreground reload stall latency when resuming a paused session |
| `vesta_prefetch_wasted_bytes_total` | Counter | — | Prefetched blob bytes evicted or invalidated before foreground demand |
| `vesta_demo_event` | Counter | `event` | Demo-driver milestone counter used for Grafana timeline annotations |

## Dashboards

Grafana provisions the `Prometheus` datasource (`uid: prometheus`) and loads all JSON files from `monitoring/grafana/dashboards/` into the `Vesta` folder.

### Vesta Overview (`uid: vesta-overview`)

Default home dashboard (dark theme, 8 panels):

1. **Commit Latency (p50 / p99)** — `vesta_commit_latency_seconds_bucket`
2. **Fsync Batch Size** — `vesta_fsync_batch_records`
3. **Queue Depth & Bytes** — `vesta_queue_depth` and `vesta_queue_bytes`
4. **Write Path Open** — `vesta_write_path_open` (`OPEN` / `CLOSED` stat)
5. **Recovery Seconds** — `vesta_recovery_seconds` (stat with 1s / 5s thresholds)
6. **Cache Occupancy vs Reserved per Tenant** — `vesta_cache_bytes{kind="occupied"|"reserved"}`
7. **Resume Stall (p95)** — `vesta_resume_stall_seconds_bucket`
8. **Wasted Prefetch Bytes** — `rate(vesta_prefetch_wasted_bytes_total[1m])`

### Vesta Cache Study (`uid: vesta-cache-study`)

Focused on scenarios S3 (tool-wait eviction storm) and S4 (noisy-tenant isolation), dark theme, 5 panels:

1. **Per-Tenant Reserved vs Occupied Bytes** — `vesta_cache_bytes`
2. **Cache Utilization Ratio per Tenant** — `occupied / reserved` ratio per tenant
3. **Resume Stall Latency (p50 / p95 / p99)** — `vesta_resume_stall_seconds_bucket`
4. **Wasted Prefetch Bytes Rate** — `rate(vesta_prefetch_wasted_bytes_total[1m])`
5. **Commit vs Reload Latency (p95)** — `vesta_commit_latency_seconds_bucket` alongside `vesta_resume_stall_seconds_bucket`

## Annotations

Both dashboards subscribe to `changes(vesta_demo_event[1m]) > 0` on the `prometheus` datasource. Demo scripts increment `vesta_demo_event` at scenario boundaries (such as crash injection, restart, or phase switches) so vertical markers appear directly on the graphs.

## Recording Rules and Alerts

Defined in `monitoring/rules/vesta-alerts.yml` and evaluated every 5 seconds.

Recording rules:

- `vesta:commit_latency:p50` — 1m p50 commit latency
- `vesta:commit_latency:p99` — 1m p99 commit latency
- `vesta:resume_stall:p95` — 1m p95 resume stall latency
- `vesta:cache_utilization_ratio` — per-tenant `occupied / clamp_min(reserved, 1)`

Alert rules:

| Alert | Condition | For | Severity |
|---|---|---|---|
| `VestaWritePathClosed` | `vesta_write_path_open == 0` | `0s` | `critical` |
| `VestaCommitLatencyHigh` | `vesta:commit_latency:p99 > 0.1` | `1m` | `warning` |
| `VestaQueueBackpressure` | `vesta_queue_depth > 512 or vesta_queue_bytes > 67108864` | `30s` | `warning` |
| `VestaRecoverySlow` | `vesta_recovery_seconds > 5` | `0s` | `warning` |
| `VestaCacheQuotaNearLimit` | `vesta:cache_utilization_ratio > 0.9` | `2m` | `warning` |

## Verification

Static validation (no Docker required):

```bash
VESTA_STATIC_ONLY=1 bash scripts/verify/grafana_smoke.sh
```

Full stack smoke test (starts `vesta`, `prometheus`, and `grafana` under an isolated Compose project and tears them down on exit):

```bash
bash scripts/verify/grafana_smoke.sh
```
