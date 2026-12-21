# scripts/demo/ambiguous_tool.py: Intent-ledger-result agent loop with crash reconciliation

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import sys
from typing import Any

_DEMO_DIR = Path(__file__).resolve().parent
_SDK_DIR = _DEMO_DIR.parent.parent / "sdk" / "python"
if str(_SDK_DIR) not in sys.path:
    sys.path.insert(0, str(_SDK_DIR))
if str(_DEMO_DIR) not in sys.path:
    sys.path.insert(0, str(_DEMO_DIR))

from ledger import PaymentLedger
from vesta import NotFoundError, Patch, VestaClient

INTENT_KEY = "tool_intent"
RESULT_KEY = "tool_result"


class SimulatedCrash(RuntimeError):
    def __init__(self, stage: str) -> None:
        self.stage = stage
        super().__init__(f"simulated crash after {stage}")


@dataclass(frozen=True)
class AgentRunResult:
    outcome: str
    version: int
    wal_seq: int | None
    idem_key: str
    receipt_id: str
    charge_count: int


def _encode_json(payload: dict[str, Any]) -> bytes:
    return json.dumps(payload, separators=(",", ":"), sort_keys=True).encode("utf-8")


def _read_json_key(state: dict[str, Any], key: str) -> dict[str, Any] | None:
    items = state.get(key)
    if not isinstance(items, list) or not items:
        return None
    last = items[-1]
    if not isinstance(last, dict) or "inline" not in last:
        return None
    raw = last["inline"]
    if not isinstance(raw, (bytes, bytearray)):
        return None
    decoded = json.loads(bytes(raw).decode("utf-8"))
    return decoded if isinstance(decoded, dict) else None


def _ensure_session(client: VestaClient, session_id: str) -> dict[str, Any]:
    try:
        return client.get(session_id)
    except NotFoundError:
        client.create(session_id)
        return client.get(session_id)


def run_agent(
    *,
    host: str,
    port: int,
    tenant_id: str,
    token: str,
    session_id: str,
    ledger_path: str | Path,
    idem_key: str,
    amount_cents: int = 5000,
    kill_after: str = "none",
    out: Any = None,
) -> AgentRunResult:
    stream = sys.stdout if out is None else out
    with PaymentLedger(ledger_path) as ledger, VestaClient(
        host,
        port,
        tenant_id=tenant_id,
        token=token,
    ) as client:
        doc = _ensure_session(client, session_id)
        version = int(doc["version"])
        state = doc.get("state", {})
        intent = _read_json_key(state, INTENT_KEY)
        result = _read_json_key(state, RESULT_KEY)

        if result is not None:
            return AgentRunResult(
                outcome="already_completed",
                version=version,
                wal_seq=None,
                idem_key=str(result["idem_key"]),
                receipt_id=str(result["receipt_id"]),
                charge_count=ledger.count(),
            )

        if intent is not None:
            pending_key = str(intent["idem_key"])
            pending_tool = str(intent.get("tool", "send_payment"))
            pending_amount = int(intent.get("amount_cents", amount_cents))
            existing = ledger.get_by_idem_key(pending_key)
            if existing is not None:
                result_payload = {
                    "tool": existing.tool,
                    "idem_key": existing.idem_key,
                    "amount_cents": existing.amount_cents,
                    "receipt_id": existing.receipt_id,
                    "status": existing.status,
                    "reconciled": True,
                }
                commit_res = client.commit(
                    session_id,
                    version,
                    [Patch("set", RESULT_KEY, _encode_json(result_payload))],
                )
                count = ledger.count()
                if count != 1:
                    raise RuntimeError(f"expected 1 charge in ledger, found {count}")
                print("reconciled from ledger, 1 charge", file=stream)
                return AgentRunResult(
                    outcome="reconciled",
                    version=commit_res.version,
                    wal_seq=commit_res.wal_seq,
                    idem_key=existing.idem_key,
                    receipt_id=existing.receipt_id,
                    charge_count=count,
                )

            record = ledger.insert(
                pending_key,
                tool=pending_tool,
                amount_cents=pending_amount,
            )
            if kill_after == "ledger":
                raise SimulatedCrash("ledger")
            result_payload = {
                "tool": record.tool,
                "idem_key": record.idem_key,
                "amount_cents": record.amount_cents,
                "receipt_id": record.receipt_id,
                "status": record.status,
                "reconciled": False,
            }
            commit_res = client.commit(
                session_id,
                version,
                [Patch("set", RESULT_KEY, _encode_json(result_payload))],
            )
            return AgentRunResult(
                outcome="completed",
                version=commit_res.version,
                wal_seq=commit_res.wal_seq,
                idem_key=record.idem_key,
                receipt_id=record.receipt_id,
                charge_count=ledger.count(),
            )

        intent_payload = {
            "tool": "send_payment",
            "idem_key": idem_key,
            "amount_cents": amount_cents,
        }
        intent_res = client.commit(
            session_id,
            version,
            [Patch("set", INTENT_KEY, _encode_json(intent_payload))],
        )
        version = intent_res.version
        if kill_after == "intent":
            raise SimulatedCrash("intent")

        record = ledger.insert(
            idem_key,
            tool="send_payment",
            amount_cents=amount_cents,
        )
        if kill_after == "ledger":
            raise SimulatedCrash("ledger")

        result_payload = {
            "tool": record.tool,
            "idem_key": record.idem_key,
            "amount_cents": record.amount_cents,
            "receipt_id": record.receipt_id,
            "status": record.status,
            "reconciled": False,
        }
        result_res = client.commit(
            session_id,
            version,
            [Patch("set", RESULT_KEY, _encode_json(result_payload))],
        )
        return AgentRunResult(
            outcome="completed",
            version=result_res.version,
            wal_seq=result_res.wal_seq,
            idem_key=record.idem_key,
            receipt_id=record.receipt_id,
            charge_count=ledger.count(),
        )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Vesta ambiguous tool execution and crash reconciliation demo"
    )
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=7070)
    parser.add_argument("--tenant", default="demo")
    parser.add_argument("--token", default="demo-token")
    parser.add_argument("--session", default="payment-session-1")
    parser.add_argument("--ledger", default="ledger.sqlite")
    parser.add_argument("--idem-key", default="pay-001")
    parser.add_argument("--amount-cents", type=int, default=5000)
    parser.add_argument(
        "--kill-after",
        choices=("none", "intent", "ledger"),
        default="none",
    )
    args = parser.parse_args(argv)
    try:
        run_agent(
            host=args.host,
            port=args.port,
            tenant_id=args.tenant,
            token=args.token,
            session_id=args.session,
            ledger_path=args.ledger,
            idem_key=args.idem_key,
            amount_cents=args.amount_cents,
            kill_after=args.kill_after,
        )
    except SimulatedCrash:
        return 137
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
