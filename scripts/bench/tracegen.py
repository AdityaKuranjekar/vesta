#!/usr/bin/env python3
# tracegen: deterministic agent workload generator for Vesta benchmarks
# SPEC: spec.md#10-simulation-and-benchmark

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import heapq
import json
import math
import os
import random
import sys
from typing import TextIO

MIN_PAYLOAD_BYTES = 4 * 1024
MAX_PAYLOAD_BYTES = 8 * 1024 * 1024
LOG_MIN_PAYLOAD = math.log(MIN_PAYLOAD_BYTES)
LOG_MAX_PAYLOAD = math.log(MAX_PAYLOAD_BYTES)

TOOL_LATENCY_MEDIAN_MS = 2000.0
TOOL_LATENCY_MU = math.log(TOOL_LATENCY_MEDIAN_MS)
TOOL_LATENCY_SIGMA = 0.6
MEAN_TOOL_LATENCY_MS = math.exp(TOOL_LATENCY_MU + 0.5 * TOOL_LATENCY_SIGMA * TOOL_LATENCY_SIGMA)

P_WAIT = 0.75
TARGET_WAITING_FRACTION = 0.30
MEAN_RUN_MS = ((1.0 - TARGET_WAITING_FRACTION) / TARGET_WAITING_FRACTION) * P_WAIT * MEAN_TOOL_LATENCY_MS
MEAN_RUN_VISITS = 1.0 / (1.0 - P_WAIT)
MEAN_WAIT_VISITS = P_WAIT / (1.0 - P_WAIT)
MEAN_SESSION_LIFETIME_MS = MEAN_RUN_VISITS * MEAN_RUN_MS + MEAN_WAIT_VISITS * MEAN_TOOL_LATENCY_MS

NOISY_HINT_HORIZON_MS = 30000
TENANTS = ("tenant-a", "tenant-b")
NOISY_TENANT = "tenant-b"

EVT_ARRIVAL = 0
EVT_ACTIVE_READ = 1
EVT_RUN_END = 2
EVT_TOOL_RESUME = 3
EVT_NOISY_STEP = 4


@dataclass(frozen=True)
class TraceConfig:
    seed: int = 1
    sessions: int = 1000
    events: int | None = None
    duration_s: float | None = None
    noisy: bool = False


@dataclass(frozen=True)
class TraceSummary:
    sha256: str
    event_count: int
    session_count: int
    last_ts_ms: int


@dataclass
class _Session:
    session_id: str
    tenant: str
    version: int
    lifecycle: str
    payload_bytes: int
    payload_seed: int


def sample_payload_bytes(rng: random.Random) -> int:
    value = int(round(math.exp(rng.uniform(LOG_MIN_PAYLOAD, LOG_MAX_PAYLOAD))))
    if value < MIN_PAYLOAD_BYTES:
        return MIN_PAYLOAD_BYTES
    if value > MAX_PAYLOAD_BYTES:
        return MAX_PAYLOAD_BYTES
    return value


def sample_tool_latency_ms(rng: random.Random) -> int:
    value = int(round(rng.lognormvariate(TOOL_LATENCY_MU, TOOL_LATENCY_SIGMA)))
    return max(1, value)


def sample_exp_ms(rng: random.Random, mean_ms: float) -> int:
    value = int(round(rng.expovariate(1.0 / mean_ms)))
    return max(1, value)


def generate_trace(config: TraceConfig, out: TextIO) -> TraceSummary:
    if config.sessions <= 0:
        raise ValueError("sessions must be positive")
    if config.events is not None and config.events <= 0:
        raise ValueError("events must be positive")
    if config.duration_s is not None and config.duration_s <= 0:
        raise ValueError("duration must be positive")

    max_events = config.events
    if config.duration_s is not None:
        max_ts_ms: int | None = int(round(config.duration_s * 1000.0))
    elif max_events is None:
        max_ts_ms = 60000
    else:
        max_ts_ms = None

    rng = random.Random(config.seed)
    hasher = hashlib.sha256()
    mean_interarrival_ms = MEAN_SESSION_LIFETIME_MS / float(config.sessions)

    heap: list[tuple[int, int, int, str]] = []
    tie = 0

    def push(ts_ms: int, kind: int, sid: str) -> None:
        nonlocal tie
        tie += 1
        heapq.heappush(heap, (ts_ms, tie, kind, sid))

    active: dict[str, _Session] = {}
    event_count = 0
    session_count = 0
    last_ts_ms = 0

    def emit(record: dict[str, object]) -> bool:
        nonlocal event_count, last_ts_ms
        if max_events is not None and event_count >= max_events:
            return False
        event_count += 1
        record["seq"] = event_count
        last_ts_ms = int(record["ts_ms"])  # type: ignore[arg-type]
        line = json.dumps(record, sort_keys=True, separators=(",", ":")) + "\n"
        out.write(line)
        hasher.update(line.encode("utf-8"))
        return True

    first_arrival = sample_exp_ms(rng, mean_interarrival_ms)
    push(first_arrival, EVT_ARRIVAL, "")

    while heap:
        if max_events is not None and event_count >= max_events:
            break
        ts_ms, _, kind, sid = heapq.heappop(heap)
        if max_ts_ms is not None and ts_ms > max_ts_ms:
            break

        if kind == EVT_ARRIVAL:
            next_arrival = ts_ms + sample_exp_ms(rng, mean_interarrival_ms)
            push(next_arrival, EVT_ARRIVAL, "")

            session_count += 1
            new_sid = f"s-{session_count:06d}"
            tenant = TENANTS[rng.randrange(len(TENANTS))]
            payload_bytes = sample_payload_bytes(rng)
            payload_seed = rng.getrandbits(63)
            sess = _Session(
                session_id=new_sid,
                tenant=tenant,
                version=1,
                lifecycle="RUNNING",
                payload_bytes=payload_bytes,
                payload_seed=payload_seed,
            )
            active[new_sid] = sess

            if not emit(
                {
                    "ts_ms": ts_ms,
                    "op": "create",
                    "tenant": tenant,
                    "session": new_sid,
                    "version": 1,
                    "lifecycle": "RUNNING",
                    "payload_bytes": payload_bytes,
                    "payload_seed": payload_seed,
                }
            ):
                break

            if config.noisy and tenant == NOISY_TENANT:
                sess.lifecycle = "WAITING_TOOL"
                if not emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "set_lifecycle",
                        "tenant": tenant,
                        "session": new_sid,
                        "version": sess.version,
                        "lifecycle": "WAITING_TOOL",
                        "expected_resume_at_ms": ts_ms + NOISY_HINT_HORIZON_MS,
                    }
                ):
                    break
                run_ms = sample_exp_ms(rng, MEAN_RUN_MS)
                push(ts_ms + run_ms, EVT_NOISY_STEP, new_sid)
            else:
                run_ms = sample_exp_ms(rng, MEAN_RUN_MS)
                if run_ms >= 2:
                    push(ts_ms + (run_ms // 2), EVT_ACTIVE_READ, new_sid)
                push(ts_ms + run_ms, EVT_RUN_END, new_sid)

        elif kind == EVT_ACTIVE_READ:
            sess = active.get(sid)
            if sess is None or sess.lifecycle != "RUNNING":
                continue
            emit(
                {
                    "ts_ms": ts_ms,
                    "op": "get",
                    "tenant": sess.tenant,
                    "session": sess.session_id,
                    "version": sess.version,
                    "lifecycle": sess.lifecycle,
                    "payload_bytes": sess.payload_bytes,
                    "reason": "active",
                }
            )

        elif kind == EVT_RUN_END:
            sess = active.get(sid)
            if sess is None or sess.lifecycle != "RUNNING":
                continue
            if rng.random() < P_WAIT:
                wait_ms = sample_tool_latency_ms(rng)
                resume_at_ms = ts_ms + wait_ms
                sess.lifecycle = "WAITING_TOOL"
                if not emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "set_lifecycle",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "WAITING_TOOL",
                        "expected_resume_at_ms": resume_at_ms,
                        "tool_latency_ms": wait_ms,
                    }
                ):
                    break
                push(resume_at_ms, EVT_TOOL_RESUME, sid)
            else:
                sess.lifecycle = "COMPLETE"
                emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "set_lifecycle",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "COMPLETE",
                    }
                )
                del active[sid]

        elif kind == EVT_TOOL_RESUME:
            sess = active.get(sid)
            if sess is None or sess.lifecycle != "WAITING_TOOL":
                continue
            sess.lifecycle = "RUNNING"
            if not emit(
                {
                    "ts_ms": ts_ms,
                    "op": "set_lifecycle",
                    "tenant": sess.tenant,
                    "session": sess.session_id,
                    "version": sess.version,
                    "lifecycle": "RUNNING",
                }
            ):
                break
            if not emit(
                {
                    "ts_ms": ts_ms,
                    "op": "get",
                    "tenant": sess.tenant,
                    "session": sess.session_id,
                    "version": sess.version,
                    "lifecycle": "RUNNING",
                    "payload_bytes": sess.payload_bytes,
                    "reason": "resume",
                }
            ):
                break
            sess.version += 1
            sess.payload_bytes = sample_payload_bytes(rng)
            sess.payload_seed = rng.getrandbits(63)
            if not emit(
                {
                    "ts_ms": ts_ms,
                    "op": "commit",
                    "tenant": sess.tenant,
                    "session": sess.session_id,
                    "version": sess.version,
                    "lifecycle": "RUNNING",
                    "payload_bytes": sess.payload_bytes,
                    "payload_seed": sess.payload_seed,
                }
            ):
                break
            run_ms = sample_exp_ms(rng, MEAN_RUN_MS)
            if run_ms >= 2:
                push(ts_ms + (run_ms // 2), EVT_ACTIVE_READ, sid)
            push(ts_ms + run_ms, EVT_RUN_END, sid)

        elif kind == EVT_NOISY_STEP:
            sess = active.get(sid)
            if sess is None:
                continue
            if rng.random() < P_WAIT:
                if not emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "get",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "WAITING_TOOL",
                        "payload_bytes": sess.payload_bytes,
                        "reason": "active",
                    }
                ):
                    break
                sess.version += 1
                sess.payload_bytes = sample_payload_bytes(rng)
                sess.payload_seed = rng.getrandbits(63)
                if not emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "commit",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "WAITING_TOOL",
                        "payload_bytes": sess.payload_bytes,
                        "payload_seed": sess.payload_seed,
                    }
                ):
                    break
                if not emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "set_lifecycle",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "WAITING_TOOL",
                        "expected_resume_at_ms": ts_ms + NOISY_HINT_HORIZON_MS,
                    }
                ):
                    break
                run_ms = sample_exp_ms(rng, MEAN_RUN_MS)
                push(ts_ms + run_ms, EVT_NOISY_STEP, sid)
            else:
                sess.lifecycle = "COMPLETE"
                emit(
                    {
                        "ts_ms": ts_ms,
                        "op": "set_lifecycle",
                        "tenant": sess.tenant,
                        "session": sess.session_id,
                        "version": sess.version,
                        "lifecycle": "COMPLETE",
                    }
                )
                del active[sid]

    return TraceSummary(
        sha256=hasher.hexdigest(),
        event_count=event_count,
        session_count=session_count,
        last_ts_ms=last_ts_ms,
    )


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Deterministic agent workload generator for Vesta benchmarks."
    )
    parser.add_argument("--seed", type=int, default=1, help="PRNG seed (default: 1)")
    parser.add_argument(
        "--sessions",
        type=int,
        default=1000,
        help="Target concurrent active sessions (default: 1000)",
    )
    parser.add_argument(
        "--events",
        type=int,
        default=None,
        help="Maximum number of JSONL events to emit",
    )
    parser.add_argument(
        "--duration",
        type=float,
        default=None,
        help="Simulation duration in seconds (default: 60 when --events is omitted)",
    )
    parser.add_argument(
        "--noisy",
        action="store_true",
        help="Enable S4 noisy-tenant mode (tenant-b marks all active sessions WAITING_TOOL)",
    )
    parser.add_argument(
        "--output",
        type=str,
        default=None,
        help="Output JSONL file path (default: stdout)",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    config = TraceConfig(
        seed=args.seed,
        sessions=args.sessions,
        events=args.events,
        duration_s=args.duration,
        noisy=args.noisy,
    )

    if args.output and args.output != "-":
        parent = os.path.dirname(os.path.abspath(args.output))
        if parent:
            os.makedirs(parent, exist_ok=True)
        with open(args.output, "w", encoding="utf-8", newline="\n") as fh:
            summary = generate_trace(config, fh)
        print(summary.sha256)
    else:
        summary = generate_trace(config, sys.stdout)
        print(summary.sha256, file=sys.stderr)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
