# test_tracegen: unit tests for deterministic workload generator

from __future__ import annotations

import hashlib
import io
import json
import math
import os
import statistics
import subprocess
import sys
import tempfile
import unittest

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import tracegen


def _run_in_memory(config: tracegen.TraceConfig) -> tuple[list[dict[str, object]], tracegen.TraceSummary, str]:
    buf = io.StringIO()
    summary = tracegen.generate_trace(config, buf)
    raw = buf.getvalue()
    events = [json.loads(line) for line in raw.splitlines()]
    return events, summary, raw


class TracegenTest(unittest.TestCase):
    def test_determinism_same_and_different_seeds(self) -> None:
        cfg_a = tracegen.TraceConfig(seed=42, sessions=50, events=500)
        cfg_b = tracegen.TraceConfig(seed=42, sessions=50, events=500)
        cfg_c = tracegen.TraceConfig(seed=43, sessions=50, events=500)

        _, sum_a, raw_a = _run_in_memory(cfg_a)
        _, sum_b, raw_b = _run_in_memory(cfg_b)
        _, sum_c, raw_c = _run_in_memory(cfg_c)

        self.assertEqual(raw_a, raw_b)
        self.assertEqual(sum_a.sha256, sum_b.sha256)
        self.assertEqual(sum_a.sha256, hashlib.sha256(raw_a.encode("utf-8")).hexdigest())
        self.assertNotEqual(sum_a.sha256, sum_c.sha256)
        self.assertNotEqual(raw_a, raw_c)

    def test_schema_ordering_and_lifecycle_transitions(self) -> None:
        events, summary, _ = _run_in_memory(
            tracegen.TraceConfig(seed=7, sessions=40, events=1500)
        )
        self.assertEqual(len(events), 1500)
        self.assertEqual(summary.event_count, 1500)

        prev_ts = 0
        state: dict[str, tuple[str, int]] = {}
        completed: set[str] = set()

        for idx, evt in enumerate(events, start=1):
            self.assertEqual(evt["seq"], idx)
            ts_ms = evt["ts_ms"]
            self.assertIsInstance(ts_ms, int)
            self.assertGreaterEqual(ts_ms, prev_ts)
            prev_ts = ts_ms

            for val in evt.values():
                self.assertNotIsInstance(val, float)

            sid = str(evt["session"])
            op = str(evt["op"])
            lc = str(evt["lifecycle"])
            ver = int(evt["version"])  # type: ignore[arg-type]

            self.assertIn(evt["tenant"], tracegen.TENANTS)
            self.assertNotIn(sid, completed)

            if op == "create":
                self.assertNotIn(sid, state)
                self.assertEqual(ver, 1)
                self.assertEqual(lc, "RUNNING")
                self.assertIn("payload_bytes", evt)
                self.assertIn("payload_seed", evt)
                state[sid] = (lc, ver)
            else:
                self.assertIn(sid, state)
                prev_lc, prev_ver = state[sid]
                if op == "commit":
                    self.assertEqual(prev_lc, "RUNNING")
                    self.assertEqual(lc, "RUNNING")
                    self.assertEqual(ver, prev_ver + 1)
                    self.assertIn("payload_bytes", evt)
                    self.assertIn("payload_seed", evt)
                    state[sid] = (lc, ver)
                elif op == "get":
                    self.assertEqual(ver, prev_ver)
                    self.assertIn(evt["reason"], ("active", "resume"))
                    self.assertIn("payload_bytes", evt)
                elif op == "set_lifecycle":
                    self.assertEqual(ver, prev_ver)
                    if lc == "WAITING_TOOL":
                        self.assertEqual(prev_lc, "RUNNING")
                        self.assertGreater(int(evt["expected_resume_at_ms"]), ts_ms)  # type: ignore[arg-type]
                        self.assertGreater(int(evt["tool_latency_ms"]), 0)  # type: ignore[arg-type]
                        state[sid] = (lc, ver)
                    elif lc == "RUNNING":
                        self.assertEqual(prev_lc, "WAITING_TOOL")
                        state[sid] = (lc, ver)
                    elif lc == "COMPLETE":
                        self.assertEqual(prev_lc, "RUNNING")
                        completed.add(sid)
                        del state[sid]
                    else:
                        self.fail(f"unexpected lifecycle {lc}")
                else:
                    self.fail(f"unexpected op {op}")

        self.assertGreater(len(completed), 0)

    def test_payload_log_uniform_and_working_set_scale(self) -> None:
        events, _, _ = _run_in_memory(
            tracegen.TraceConfig(seed=101, sessions=100, events=8000)
        )
        sizes = [
            int(e["payload_bytes"])  # type: ignore[arg-type]
            for e in events
            if e["op"] in ("create", "commit")
        ]
        self.assertGreater(len(sizes), 1000)
        self.assertGreaterEqual(min(sizes), tracegen.MIN_PAYLOAD_BYTES)
        self.assertLessEqual(max(sizes), tracegen.MAX_PAYLOAD_BYTES)

        log2_mean = statistics.mean(math.log2(s) for s in sizes)
        self.assertAlmostEqual(log2_mean, 17.5, delta=0.35)

        mean_bytes = statistics.mean(sizes)
        expected_working_set_gib = (1000.0 * tracegen.MEAN_RUN_VISITS * mean_bytes) / (1024.0 ** 3)
        self.assertGreater(expected_working_set_gib, 3.2)
        self.assertLess(expected_working_set_gib, 5.2)

    def test_tool_latency_median_and_steady_state_waiting_fraction(self) -> None:
        events, _, _ = _run_in_memory(
            tracegen.TraceConfig(seed=202, sessions=80, duration_s=120.0)
        )
        latencies = [
            int(e["tool_latency_ms"])  # type: ignore[arg-type]
            for e in events
            if e["op"] == "set_lifecycle" and e["lifecycle"] == "WAITING_TOOL"
        ]
        self.assertGreater(len(latencies), 500)
        median_ms = statistics.median(latencies)
        self.assertGreater(median_ms, 1750.0)
        self.assertLess(median_ms, 2250.0)

        window_start = 40000
        window_end = 120000
        cur_state: dict[str, str] = {}
        run_count = 0
        wait_count = 0
        prev_t = 0
        run_time = 0
        wait_time = 0

        for e in events:
            t = int(e["ts_ms"])  # type: ignore[arg-type]
            if t > prev_t:
                seg_start = max(prev_t, window_start)
                seg_end = min(t, window_end)
                if seg_end > seg_start:
                    dt = seg_end - seg_start
                    run_time += run_count * dt
                    wait_time += wait_count * dt
                prev_t = t

            sid = str(e["session"])
            op = str(e["op"])
            lc = str(e["lifecycle"])
            if op == "create":
                cur_state[sid] = "RUNNING"
                run_count += 1
            elif op == "set_lifecycle":
                old = cur_state.get(sid)
                if old == "RUNNING":
                    run_count -= 1
                elif old == "WAITING_TOOL":
                    wait_count -= 1
                if lc == "RUNNING":
                    cur_state[sid] = "RUNNING"
                    run_count += 1
                elif lc == "WAITING_TOOL":
                    cur_state[sid] = "WAITING_TOOL"
                    wait_count += 1
                elif lc == "COMPLETE":
                    cur_state.pop(sid, None)

        total_time = run_time + wait_time
        self.assertGreater(total_time, 0)
        waiting_fraction = wait_time / total_time
        self.assertGreater(waiting_fraction, 0.25)
        self.assertLess(waiting_fraction, 0.35)

    def test_poisson_arrivals(self) -> None:
        sessions = 60
        events, _, _ = _run_in_memory(
            tracegen.TraceConfig(seed=303, sessions=sessions, duration_s=120.0)
        )
        arrival_ts = [int(e["ts_ms"]) for e in events if e["op"] == "create"]  # type: ignore[arg-type]
        self.assertGreater(len(arrival_ts), 200)
        deltas = [arrival_ts[i] - arrival_ts[i - 1] for i in range(1, len(arrival_ts))]
        mean_delta = statistics.mean(deltas)
        std_delta = statistics.stdev(deltas)
        expected_mean = tracegen.MEAN_SESSION_LIFETIME_MS / float(sessions)
        self.assertAlmostEqual(mean_delta, expected_mean, delta=expected_mean * 0.2)
        cv = std_delta / mean_delta
        self.assertGreater(cv, 0.8)
        self.assertLess(cv, 1.2)

    def test_noisy_tenant_marks_all_sessions_waiting_tool(self) -> None:
        events, _, _ = _run_in_memory(
            tracegen.TraceConfig(seed=404, sessions=60, events=3000, noisy=True)
        )
        tenant_creates: dict[str, int] = {"tenant-a": 0, "tenant-b": 0}
        noisy_sessions: set[str] = set()
        noisy_marked_waiting: set[str] = set()
        normal_waiting = 0
        normal_resumes = 0

        for e in events:
            tenant = str(e["tenant"])
            op = str(e["op"])
            sid = str(e["session"])
            lc = str(e["lifecycle"])
            if op == "create":
                tenant_creates[tenant] += 1
                if tenant == tracegen.NOISY_TENANT:
                    noisy_sessions.add(sid)
            elif op == "set_lifecycle":
                if tenant == tracegen.NOISY_TENANT:
                    if lc == "WAITING_TOOL":
                        noisy_marked_waiting.add(sid)
                    else:
                        self.assertEqual(lc, "COMPLETE")
                else:
                    if lc == "WAITING_TOOL":
                        normal_waiting += 1
                    elif lc == "RUNNING":
                        normal_resumes += 1

        self.assertGreater(tenant_creates["tenant-a"], 50)
        self.assertGreater(tenant_creates["tenant-b"], 50)
        self.assertGreater(len(noisy_marked_waiting), 0)
        self.assertTrue(noisy_sessions.issubset(noisy_marked_waiting | {str(events[-1]["session"])}))
        self.assertGreater(normal_waiting, 0)
        self.assertGreater(normal_resumes, 0)

    def test_cli_output_file_and_sha256(self) -> None:
        script_path = os.path.join(SCRIPT_DIR, "tracegen.py")
        with tempfile.TemporaryDirectory() as tmpdir:
            out_path = os.path.join(tmpdir, "trace.jsonl")
            proc = subprocess.run(
                [
                    sys.executable,
                    script_path,
                    "--seed",
                    "99",
                    "--sessions",
                    "40",
                    "--events",
                    "250",
                    "--output",
                    out_path,
                ],
                check=True,
                capture_output=True,
                text=True,
            )
            printed_sha = proc.stdout.strip()
            with open(out_path, "rb") as fh:
                raw = fh.read()
            self.assertEqual(len(raw.splitlines()), 250)
            self.assertEqual(printed_sha, hashlib.sha256(raw).hexdigest())

    def test_cli_duration_and_stdout_mode(self) -> None:
        script_path = os.path.join(SCRIPT_DIR, "tracegen.py")
        proc = subprocess.run(
            [
                sys.executable,
                script_path,
                "--seed",
                "12",
                "--sessions",
                "20",
                "--duration",
                "5",
            ],
            check=True,
            capture_output=True,
            text=True,
        )
        lines = proc.stdout.splitlines()
        self.assertGreater(len(lines), 0)
        for line in lines:
            evt = json.loads(line)
            self.assertLessEqual(evt["ts_ms"], 5000)
        printed_sha = proc.stderr.strip()
        self.assertEqual(printed_sha, hashlib.sha256(proc.stdout.encode("utf-8")).hexdigest())


if __name__ == "__main__":
    unittest.main()
