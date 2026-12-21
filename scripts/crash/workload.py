#!/usr/bin/env python3
# scripts/crash/workload.py: Seeded Vesta SDK workload & INV-1 verifier for LazyFS crash tests (T154)
# SPEC: docs/spec.md (INV-1, ADR-012)

from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import random
import sys
import tempfile
from typing import Any

_SCRIPT_DIR = Path(__file__).resolve().parent
_SDK_DIR = _SCRIPT_DIR.parent.parent / "sdk" / "python"
if str(_SDK_DIR) not in sys.path:
    sys.path.insert(0, str(_SDK_DIR))

from vesta import (  # noqa: E402
    NotFoundError,
    OutcomeUnknown,
    Patch,
    ServerError,
    VestaClient,
    VestaConnectionError,
)

LIFECYCLES = ("RUNNING", "WAITING_TOOL", "IDLE", "COMPLETE")
KEYS = ("messages", "tool_state", "plan", "scratch")
DEFAULT_TENANT = "lazyfs-tenant"
DEFAULT_TOKEN = "lazyfs-token"
BLOB_INLINE_THRESHOLD = 16 * 1024


def _b64(data: bytes) -> str:
    return base64.b64encode(data).decode("ascii")


def _sha256_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _det_op_id(rng: random.Random) -> str:
    return rng.randbytes(16).hex()


def _atomic_write_json(path: Path, payload: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = path.with_name(f"{path.name}.tmp.{os.getpid()}")
    data = (json.dumps(payload, indent=2, sort_keys=True) + "\n").encode("utf-8")
    fd = os.open(str(tmp_path), os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
    try:
        os.write(fd, data)
        os.fsync(fd)
    finally:
        os.close(fd)
    os.replace(tmp_path, path)


@dataclass
class SessionModel:
    session_id: str
    version: int = 0
    exists: bool = False
    deleted: bool = False
    lifecycle: str = "IDLE"
    state: dict[str, list[dict[str, Any]]] | None = None
    checkpoints: dict[str, int] | None = None

    def __post_init__(self) -> None:
        if self.state is None:
            self.state = {}
        if self.checkpoints is None:
            self.checkpoints = {}

    def snapshot(self) -> dict[str, Any]:
        assert self.state is not None and self.checkpoints is not None
        return {
            "session_id": self.session_id,
            "version": self.version,
            "exists": self.exists,
            "deleted": self.deleted,
            "lifecycle": self.lifecycle,
            "state": {k: list(v) for k, v in self.state.items()},
            "checkpoints": dict(self.checkpoints),
        }


def _apply_to_model(model: SessionModel, op_spec: dict[str, Any], new_version: int) -> None:
    assert model.state is not None and model.checkpoints is not None
    kind = op_spec["op"]
    if kind == "CREATE":
        model.exists = True
        model.deleted = False
        model.version = new_version
        model.lifecycle = "IDLE"
        model.state = {}
        model.checkpoints = {}
    elif kind == "COMMIT":
        model.version = new_version
        for patch in op_spec["patches"]:
            pkind = patch["kind"]
            pkey = patch["key"]
            if pkind == "set":
                model.state[pkey] = [patch["expected_item"]]
            elif pkind == "append":
                model.state.setdefault(pkey, []).append(patch["expected_item"])
            elif pkind == "delete-key":
                model.state.pop(pkey, None)
        cp = op_spec.get("checkpoint")
        if cp is not None:
            if cp["action"] == "bind":
                model.checkpoints[cp["name"]] = new_version
            elif cp["action"] == "drop":
                model.checkpoints.pop(cp["name"], None)
    elif kind == "SET_LIFECYCLE":
        model.version = new_version
        model.lifecycle = op_spec["lifecycle"]
    elif kind == "DELETE":
        model.exists = False
        model.deleted = True
        model.version = new_version
        model.state = {}
        model.checkpoints = {}


def _build_next_op(
    rng: random.Random,
    models: dict[str, SessionModel],
    session_ids: list[str],
    op_index: int,
    include_blobs: bool,
) -> dict[str, Any]:
    op_id = _det_op_id(rng)
    live = [sid for sid in session_ids if models[sid].exists]
    uncreated = [sid for sid in session_ids if not models[sid].exists and not models[sid].deleted]

    if uncreated and (not live or rng.random() < 0.35):
        sid = uncreated[0]
        return {
            "index": op_index,
            "op": "CREATE",
            "session_id": sid,
            "expected_version": 0,
            "operation_id": op_id,
        }

    if not live:
        sid = f"s-extra-{op_index}"
        models[sid] = SessionModel(session_id=sid)
        session_ids.append(sid)
        return {
            "index": op_index,
            "op": "CREATE",
            "session_id": sid,
            "expected_version": 0,
            "operation_id": op_id,
        }

    sid = rng.choice(live)
    m = models[sid]
    roll = rng.random()

    if roll < 0.72:
        assert m.state is not None and m.checkpoints is not None
        num_patches = rng.randint(1, 3)
        patches: list[dict[str, Any]] = []
        for p_idx in range(num_patches):
            key = rng.choice(KEYS)
            if m.state.get(key) and rng.random() < 0.15:
                patches.append({"kind": "delete-key", "key": key})
                continue
            pkind = "append" if (m.state.get(key) and rng.random() < 0.45) else "set"
            if include_blobs and rng.random() < 0.15:
                raw = rng.randbytes(BLOB_INLINE_THRESHOLD + 256)
                expected_item = {
                    "kind": "blob",
                    "length": len(raw),
                    "sha256": _sha256_hex(raw),
                }
            else:
                raw = f"seed-op-{op_index}-p{p_idx}-{rng.randint(1000, 9999)}".encode("utf-8")
                expected_item = {
                    "kind": "inline",
                    "b64": _b64(raw),
                    "length": len(raw),
                }
            patches.append(
                {
                    "kind": pkind,
                    "key": key,
                    "value_b64": _b64(raw),
                    "expected_item": expected_item,
                }
            )
        checkpoint: dict[str, str] | None = None
        if rng.random() < 0.25:
            cp_name = f"cp-{op_index // 4}"
            if cp_name in m.checkpoints:
                checkpoint = {"action": "drop", "name": cp_name}
            else:
                checkpoint = {"action": "bind", "name": cp_name}
        return {
            "index": op_index,
            "op": "COMMIT",
            "session_id": sid,
            "expected_version": m.version,
            "operation_id": op_id,
            "patches": patches,
            "checkpoint": checkpoint,
        }

    if roll < 0.94 or len(live) <= 1:
        lc = rng.choice(LIFECYCLES)
        resume_at = 1_700_000_000_000 + op_index * 1000 if lc == "WAITING_TOOL" else None
        return {
            "index": op_index,
            "op": "SET_LIFECYCLE",
            "session_id": sid,
            "expected_version": m.version,
            "operation_id": op_id,
            "lifecycle": lc,
            "expected_resume_at": resume_at,
        }

    return {
        "index": op_index,
        "op": "DELETE",
        "session_id": sid,
        "expected_version": m.version,
        "operation_id": op_id,
    }


def _execute_live_op(client: VestaClient, op_spec: dict[str, Any]) -> tuple[int, int]:
    kind = op_spec["op"]
    sid = op_spec["session_id"]
    exp_v = op_spec["expected_version"]
    op_id = op_spec["operation_id"]
    if kind == "CREATE":
        res = client.create(sid, expected_version=exp_v, operation_id=op_id)
    elif kind == "COMMIT":
        wire_patches = [
            Patch(
                kind=p["kind"],
                key=p["key"],
                value=base64.b64decode(p["value_b64"]) if "value_b64" in p else None,
            )
            for p in op_spec["patches"]
        ]
        res = client.commit(
            sid,
            exp_v,
            wire_patches,
            checkpoint=op_spec.get("checkpoint"),
            operation_id=op_id,
        )
    elif kind == "SET_LIFECYCLE":
        res = client.set_lifecycle(
            sid,
            exp_v,
            op_spec["lifecycle"],
            expected_resume_at=op_spec.get("expected_resume_at"),
            operation_id=op_id,
        )
    elif kind == "DELETE":
        res = client.delete(sid, exp_v, operation_id=op_id)
    else:
        raise ValueError(f"unsupported op kind: {kind}")
    return res.version, res.wal_seq


def run_workload(
    *,
    seed: int,
    ops: int,
    sessions: int,
    host: str,
    port: int,
    tenant: str,
    token: str,
    acks_path: Path,
    include_blobs: bool,
    dry_run: bool,
    timeout: float,
) -> dict[str, Any]:
    rng = random.Random(seed)
    session_ids = [f"lazyfs-s{seed}-{i}" for i in range(sessions)]
    models = {sid: SessionModel(session_id=sid) for sid in session_ids}
    acked: list[dict[str, Any]] = []
    inflight: list[dict[str, Any]] = []

    def persist_ledger() -> dict[str, Any]:
        payload = {
            "schema_version": 1,
            "mode": "dry-run" if dry_run else "live",
            "seed": seed,
            "tenant": tenant,
            "ops_planned": ops,
            "acked_count": len(acked),
            "inflight_count": len(inflight),
            "acked": acked,
            "inflight": inflight,
            "expected_sessions": {sid: m.snapshot() for sid, m in sorted(models.items())},
        }
        _atomic_write_json(acks_path, payload)
        return payload

    client: VestaClient | None = None
    if not dry_run:
        client = VestaClient(
            host,
            port,
            tenant_id=tenant,
            token=token,
            timeout=timeout,
            max_retries=0,
        )
        client.connect()

    try:
        for idx in range(ops):
            op_spec = _build_next_op(rng, models, session_ids, idx, include_blobs)
            inflight_entry = {
                "index": idx,
                "op": op_spec["op"],
                "session_id": op_spec["session_id"],
                "expected_version": op_spec["expected_version"],
                "operation_id": op_spec["operation_id"],
            }
            inflight.append(inflight_entry)
            persist_ledger()

            if dry_run:
                new_ver = op_spec["expected_version"] + 1
                new_seq = idx + 1
            else:
                assert client is not None
                try:
                    new_ver, new_seq = _execute_live_op(client, op_spec)
                except (OutcomeUnknown, VestaConnectionError):
                    break

            inflight.pop()
            _apply_to_model(models[op_spec["session_id"]], op_spec, new_ver)
            acked.append(
                {
                    "index": idx,
                    "op": op_spec["op"],
                    "session_id": op_spec["session_id"],
                    "operation_id": op_spec["operation_id"],
                    "version": new_ver,
                    "wal_seq": new_seq,
                }
            )
            persist_ledger()
    finally:
        if client is not None:
            client.close()

    return persist_ledger()


def _compare_state(
    expected_state: dict[str, list[dict[str, Any]]],
    actual_state: dict[str, list[dict[str, Any]]],
) -> str | None:
    if set(expected_state.keys()) != set(actual_state.keys()):
        return f"state keys mismatch: expected={sorted(expected_state)} actual={sorted(actual_state)}"
    for key, exp_items in expected_state.items():
        act_items = actual_state.get(key, [])
        if len(exp_items) != len(act_items):
            return f"key {key!r} item count mismatch: expected={len(exp_items)} actual={len(act_items)}"
        for idx, (exp_it, act_it) in enumerate(zip(exp_items, act_items)):
            if exp_it["kind"] == "inline":
                raw = act_it.get("inline")
                if isinstance(raw, (bytes, bytearray)):
                    act_b64 = _b64(bytes(raw))
                elif isinstance(raw, str):
                    act_b64 = raw
                else:
                    return f"key {key!r}[{idx}] expected inline bytes, got {act_it!r}"
                if act_b64 != exp_it["b64"]:
                    return f"key {key!r}[{idx}] inline value mismatch"
            elif exp_it["kind"] == "blob":
                act_len = act_it.get("length")
                if act_len != exp_it["length"]:
                    return f"key {key!r}[{idx}] blob length mismatch: expected={exp_it['length']} actual={act_len}"
    return None


def verify_recovered_sessions(
    ledger: dict[str, Any],
    fetcher: Any,
) -> dict[str, Any]:
    expected_sessions: dict[str, dict[str, Any]] = ledger["expected_sessions"]
    inflight_by_sid: dict[str, list[dict[str, Any]]] = {}
    for entry in ledger.get("inflight", []):
        inflight_by_sid.setdefault(entry["session_id"], []).append(entry)

    mismatches: list[dict[str, Any]] = []
    verified_sessions = 0
    lost_acks = 0

    for sid, exp in sorted(expected_sessions.items()):
        if exp["version"] == 0 and not exp["exists"] and not exp["deleted"]:
            continue

        actual, err = fetcher(sid)
        if exp["deleted"]:
            if err == "NOT_FOUND":
                verified_sessions += 1
            else:
                lost_acks += 1
                mismatches.append(
                    {
                        "session_id": sid,
                        "reason": "deleted session still present after recovery",
                        "expected_version": exp["version"],
                        "actual": actual,
                        "error": err,
                    }
                )
            continue

        if err == "NOT_FOUND" or actual is None:
            lost_acks += 1
            mismatches.append(
                {
                    "session_id": sid,
                    "reason": "acknowledged session missing after crash recovery",
                    "expected_version": exp["version"],
                    "error": err,
                }
            )
            continue

        act_ver = int(actual.get("version", -1))
        exp_ver = int(exp["version"])
        if act_ver < exp_ver:
            lost_acks += exp_ver - act_ver
            mismatches.append(
                {
                    "session_id": sid,
                    "reason": "recovered version behind acknowledged version",
                    "expected_version": exp_ver,
                    "actual_version": act_ver,
                }
            )
            continue

        if act_ver == exp_ver:
            if actual.get("lifecycle") != exp["lifecycle"]:
                lost_acks += 1
                mismatches.append(
                    {
                        "session_id": sid,
                        "reason": "lifecycle mismatch at acknowledged version",
                        "expected": exp["lifecycle"],
                        "actual": actual.get("lifecycle"),
                    }
                )
                continue
            state_err = _compare_state(exp["state"], actual.get("state", {}))
            if state_err is not None:
                lost_acks += 1
                mismatches.append(
                    {
                        "session_id": sid,
                        "reason": state_err,
                        "expected_version": exp_ver,
                        "actual_version": act_ver,
                    }
                )
                continue
            verified_sessions += 1
            continue

        # act_ver > exp_ver is valid only if covered by recorded inflight ops for this session
        allowed_max = exp_ver + len(inflight_by_sid.get(sid, []))
        if act_ver > allowed_max:
            mismatches.append(
                {
                    "session_id": sid,
                    "reason": "recovered version exceeds acked + inflight upper bound",
                    "expected_max_version": allowed_max,
                    "actual_version": act_ver,
                }
            )
        else:
            verified_sessions += 1

    return {
        "schema_version": 1,
        "seed": ledger["seed"],
        "status": "PASS" if not mismatches else "FAIL",
        "acked_count": ledger["acked_count"],
        "verified_sessions": verified_sessions,
        "lost_acks": lost_acks,
        "mismatches": mismatches,
    }


def run_verify(
    *,
    acks_path: Path,
    host: str,
    port: int,
    tenant: str,
    token: str,
    dry_run: bool,
    timeout: float,
    report_path: Path | None,
) -> dict[str, Any]:
    ledger = json.loads(acks_path.read_text(encoding="utf-8"))

    if dry_run:
        def dry_fetcher(sid: str) -> tuple[dict[str, Any] | None, str | None]:
            exp = ledger["expected_sessions"][sid]
            if exp["deleted"]:
                return None, "NOT_FOUND"
            sim_state: dict[str, list[dict[str, Any]]] = {}
            for k, items in exp["state"].items():
                sim_items: list[dict[str, Any]] = []
                for it in items:
                    if it["kind"] == "inline":
                        sim_items.append({"inline": base64.b64decode(it["b64"])})
                    else:
                        sim_items.append({"length": it["length"], "sha256": it["sha256"]})
                sim_state[k] = sim_items
            return (
                {
                    "version": exp["version"],
                    "lifecycle": exp["lifecycle"],
                    "state": sim_state,
                },
                None,
            )

        report = verify_recovered_sessions(ledger, dry_fetcher)
        report["mode"] = "dry-run"
    else:
        with VestaClient(
            host,
            port,
            tenant_id=tenant,
            token=token,
            timeout=timeout,
            max_retries=1,
        ) as client:
            def live_fetcher(sid: str) -> tuple[dict[str, Any] | None, str | None]:
                try:
                    return client.get(sid), None
                except NotFoundError:
                    return None, "NOT_FOUND"
                except ServerError as exc:
                    return None, exc.status

            report = verify_recovered_sessions(ledger, live_fetcher)
            report["mode"] = "live"

    if report_path is not None:
        _atomic_write_json(report_path, report)
    return report


def run_selftest() -> int:
    with tempfile.TemporaryDirectory(prefix="vesta-lazyfs-selftest-") as tmp:
        acks_path = Path(tmp) / "acks.json"
        report_path = Path(tmp) / "verify.json"
        ledger = run_workload(
            seed=7,
            ops=24,
            sessions=3,
            host="127.0.0.1",
            port=7070,
            tenant=DEFAULT_TENANT,
            token=DEFAULT_TOKEN,
            acks_path=acks_path,
            include_blobs=True,
            dry_run=True,
            timeout=5.0,
        )
        if ledger["acked_count"] != 24:
            print(f"SELFTEST FAIL: expected 24 acked ops, got {ledger['acked_count']}", file=sys.stderr)
            return 1

        ok_report = run_verify(
            acks_path=acks_path,
            host="127.0.0.1",
            port=7070,
            tenant=DEFAULT_TENANT,
            token=DEFAULT_TOKEN,
            dry_run=True,
            timeout=5.0,
            report_path=report_path,
        )
        if ok_report["status"] != "PASS" or ok_report["lost_acks"] != 0:
            print(f"SELFTEST FAIL: clean dry-run verify failed: {ok_report}", file=sys.stderr)
            return 1

        # Negative-control check: simulate losing one acknowledged version
        def dropped_ack_fetcher(sid: str) -> tuple[dict[str, Any] | None, str | None]:
            exp = ledger["expected_sessions"][sid]
            if exp["deleted"]:
                return None, "NOT_FOUND"
            return (
                {
                    "version": max(0, exp["version"] - 1),
                    "lifecycle": exp["lifecycle"],
                    "state": {},
                },
                None,
            )

        neg_report = verify_recovered_sessions(ledger, dropped_ack_fetcher)
        if neg_report["status"] != "FAIL" or neg_report["lost_acks"] <= 0:
            print(f"SELFTEST FAIL: oracle missed dropped acks: {neg_report}", file=sys.stderr)
            return 1

    print("SELFTEST PASS: workload dry-run generation, clean verify, and lost-ack detection verified")
    return 0


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Vesta LazyFS crash workload generator and INV-1 recovery verifier."
    )
    parser.add_argument("--seed", type=int, default=1, help="Deterministic workload seed (default: 1)")
    parser.add_argument("--ops", type=int, default=40, help="Number of mutations to run (default: 40)")
    parser.add_argument("--sessions", type=int, default=4, help="Number of sessions (default: 4)")
    parser.add_argument("--host", default="127.0.0.1", help="vestad host (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=7070, help="vestad port (default: 7070)")
    parser.add_argument("--tenant", default=DEFAULT_TENANT, help="Tenant ID")
    parser.add_argument("--token", default=DEFAULT_TOKEN, help="Tenant auth token")
    parser.add_argument("--timeout", type=float, default=10.0, help="Socket timeout seconds")
    parser.add_argument("--acks", type=Path, default=Path("acks.json"), help="Path to write acks JSON")
    parser.add_argument("--include-blobs", action="store_true", help="Include >16 KiB values to exercise blob durability")
    parser.add_argument("--verify", type=Path, default=None, help="Verify recovery against the given acks JSON")
    parser.add_argument("--report", type=Path, default=None, help="Optional JSON report path for --verify")
    parser.add_argument("--dry-run", action="store_true", help="Simulate without connecting to vestad")
    parser.add_argument("--selftest", action="store_true", help="Run offline oracle self-test")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.selftest:
        return run_selftest()

    if args.verify is not None:
        report = run_verify(
            acks_path=args.verify,
            host=args.host,
            port=args.port,
            tenant=args.tenant,
            token=args.token,
            dry_run=args.dry_run,
            timeout=args.timeout,
            report_path=args.report,
        )
        print(
            f"[workload] verify seed={report['seed']} mode={report['mode']} "
            f"status={report['status']} acked={report['acked_count']} lost_acks={report['lost_acks']}"
        )
        return 0 if report["status"] == "PASS" else 1

    ledger = run_workload(
        seed=args.seed,
        ops=args.ops,
        sessions=args.sessions,
        host=args.host,
        port=args.port,
        tenant=args.tenant,
        token=args.token,
        acks_path=args.acks,
        include_blobs=args.include_blobs,
        dry_run=args.dry_run,
        timeout=args.timeout,
    )
    print(
        f"[workload] run seed={ledger['seed']} mode={ledger['mode']} "
        f"acked={ledger['acked_count']} inflight={ledger['inflight_count']} acks={args.acks}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
