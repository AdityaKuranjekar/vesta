# scripts/demo/test_demo.py: Unit tests for ledger, ambiguous_tool reconciliation, and retry

from __future__ import annotations

import io
import json
from pathlib import Path
import socket
import socketserver
import sqlite3
import subprocess
import sys
import tempfile
import threading
import unittest
from typing import Any

_DEMO_DIR = Path(__file__).resolve().parent
_SDK_DIR = _DEMO_DIR.parent.parent / "sdk" / "python"
if str(_SDK_DIR) not in sys.path:
    sys.path.insert(0, str(_SDK_DIR))
if str(_DEMO_DIR) not in sys.path:
    sys.path.insert(0, str(_DEMO_DIR))

from ambiguous_tool import INTENT_KEY, RESULT_KEY, SimulatedCrash, run_agent
from ledger import PaymentLedger
from retry import run_retry_demo
from vesta import (
    FRAME_KIND_REQUEST,
    FRAME_KIND_RESPONSE,
    HEADER_SIZE,
    VestaClient,
    decode_bytes,
    decode_frame,
    decode_header,
    decode_u64,
    encode_bytes,
    encode_frame,
    encode_u64,
)


def _recv_exact(sock: socket.socket, n: int) -> bytes | None:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


class _FakeVestaServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self.sessions: dict[str, dict[str, Any]] = {}
        self.op_cache: dict[str, tuple[str, dict[str, Any]]] = {}
        self.wal_seq = 0
        self.commit_apply_count = 0
        super().__init__(("127.0.0.1", 0), _FakeVestaHandler)

    def handle_payload(self, payload: dict[str, Any]) -> dict[str, Any]:
        op = payload.get("op")
        with self._lock:
            if op == "AUTH":
                return {"status": "OK", "result": {"authenticated": True}}
            if op == "HEALTH":
                return {"status": "OK", "result": {"healthy": True}}
            if op == "CREATE":
                return self._handle_create(payload)
            if op == "GET":
                return self._handle_get(payload)
            if op == "COMMIT":
                return self._handle_commit(payload)
            return {"status": "INVALID_ARGUMENT", "message": f"unsupported op {op}"}

    def _fingerprint(self, payload: dict[str, Any]) -> str:
        return json.dumps(payload, separators=(",", ":"), sort_keys=True)

    def _handle_create(self, payload: dict[str, Any]) -> dict[str, Any]:
        op_id = str(payload["operation_id"])
        fp = self._fingerprint(payload)
        if op_id in self.op_cache:
            cached_fp, cached_resp = self.op_cache[op_id]
            if cached_fp != fp:
                return {"status": "OP_ID_REUSED", "message": "operation_id reused"}
            return cached_resp

        session_id = str(payload["session_id"])
        if session_id in self.sessions:
            return {"status": "ALREADY_EXISTS", "message": "session already exists"}

        self.wal_seq += 1
        self.sessions[session_id] = {"version": 1, "state": {}}
        resp = {
            "status": "OK",
            "result": {
                "version": encode_u64(1),
                "wal_seq": encode_u64(self.wal_seq),
            },
        }
        self.op_cache[op_id] = (fp, resp)
        return resp

    def _handle_get(self, payload: dict[str, Any]) -> dict[str, Any]:
        session_id = str(payload["session_id"])
        sess = self.sessions.get(session_id)
        if sess is None:
            return {"status": "NOT_FOUND", "message": "session not found"}
        wire_state: dict[str, list[dict[str, Any]]] = {}
        for key, values in sess["state"].items():
            wire_state[key] = [{"inline": encode_bytes(v)} for v in values]
        return {
            "status": "OK",
            "result": {
                "version": encode_u64(sess["version"]),
                "state": wire_state,
            },
        }

    def _handle_commit(self, payload: dict[str, Any]) -> dict[str, Any]:
        op_id = str(payload["operation_id"])
        fp = self._fingerprint(payload)
        if op_id in self.op_cache:
            cached_fp, cached_resp = self.op_cache[op_id]
            if cached_fp != fp:
                return {"status": "OP_ID_REUSED", "message": "operation_id reused"}
            return cached_resp

        session_id = str(payload["session_id"])
        sess = self.sessions.get(session_id)
        if sess is None:
            return {"status": "NOT_FOUND", "message": "session not found"}
        expected_version = decode_u64(payload["expected_version"])
        if expected_version != sess["version"]:
            return {
                "status": "VERSION_CONFLICT",
                "message": "version mismatch",
                "current_version": encode_u64(sess["version"]),
            }

        for patch in payload.get("patches", []):
            kind = patch["kind"]
            key = patch["key"]
            if kind == "set":
                sess["state"][key] = [decode_bytes(patch["value"])]
            elif kind == "append":
                sess["state"].setdefault(key, []).append(decode_bytes(patch["value"]))
            elif kind == "delete-key":
                sess["state"].pop(key, None)

        sess["version"] += 1
        self.wal_seq += 1
        self.commit_apply_count += 1
        resp = {
            "status": "OK",
            "result": {
                "version": encode_u64(sess["version"]),
                "wal_seq": encode_u64(self.wal_seq),
            },
        }
        self.op_cache[op_id] = (fp, resp)
        return resp


class _FakeVestaHandler(socketserver.BaseRequestHandler):
    server: _FakeVestaServer

    def handle(self) -> None:
        sock: socket.socket = self.request
        while True:
            header = _recv_exact(sock, HEADER_SIZE)
            if header is None:
                return
            body_len, _, _, _ = decode_header(header)
            body = _recv_exact(sock, body_len)
            if body is None:
                return
            _, _, req_id, payload = decode_frame(
                header + body,
                expected_kind=FRAME_KIND_REQUEST,
            )
            response = self.server.handle_payload(payload)
            resp_body = json.dumps(response, separators=(",", ":")).encode("utf-8")
            sock.sendall(
                encode_frame(req_id, resp_body, kind=FRAME_KIND_RESPONSE)
            )


class LedgerTests(unittest.TestCase):
    def test_unique_idem_key_and_persistence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "ledger.sqlite"
            with PaymentLedger(db_path) as ledger:
                first = ledger.insert("idem-1", amount_cents=2500)
                self.assertEqual(first.idem_key, "idem-1")
                self.assertEqual(first.amount_cents, 2500)
                self.assertEqual(ledger.count(), 1)

                with self.assertRaises(sqlite3.IntegrityError):
                    ledger.insert("idem-1", amount_cents=2500)
                self.assertEqual(ledger.count(), 1)

                second = ledger.insert("idem-2", amount_cents=5000)
                self.assertEqual(second.idem_key, "idem-2")
                self.assertEqual(ledger.count(), 2)

            with PaymentLedger(db_path) as reopened:
                self.assertEqual(reopened.count(), 2)
                fetched = reopened.get_by_idem_key("idem-1")
                self.assertIsNotNone(fetched)
                assert fetched is not None
                self.assertEqual(fetched.receipt_id, first.receipt_id)
                self.assertIsNone(reopened.get_by_idem_key("missing-key"))


class DemoAgainstFakeServerTests(unittest.TestCase):
    def setUp(self) -> None:
        self.server = _FakeVestaServer()
        self.host = str(self.server.server_address[0])
        self.port = int(self.server.server_address[1])
        self.thread = threading.Thread(
            target=self.server.serve_forever,
            daemon=True,
        )
        self.thread.start()

    def tearDown(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5.0)

    def test_ambiguous_tool_kill_after_ledger_and_reconcile(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            db_path = Path(tmp) / "ledger.sqlite"
            with self.assertRaises(SimulatedCrash) as ctx:
                run_agent(
                    host=self.host,
                    port=self.port,
                    tenant_id="demo",
                    token="secret",
                    session_id="sess-ambig-1",
                    ledger_path=db_path,
                    idem_key="pay-abc-123",
                    amount_cents=4200,
                    kill_after="ledger",
                )
            self.assertEqual(ctx.exception.stage, "ledger")

            with PaymentLedger(db_path) as ledger:
                self.assertEqual(ledger.count(), 1)
                charge = ledger.get_by_idem_key("pay-abc-123")
                self.assertIsNotNone(charge)
                assert charge is not None

            with VestaClient(
                self.host,
                self.port,
                tenant_id="demo",
                token="secret",
            ) as client:
                mid_doc = client.get("sess-ambig-1")
                self.assertIn(INTENT_KEY, mid_doc["state"])
                self.assertNotIn(RESULT_KEY, mid_doc["state"])

            buf = io.StringIO()
            res = run_agent(
                host=self.host,
                port=self.port,
                tenant_id="demo",
                token="secret",
                session_id="sess-ambig-1",
                ledger_path=db_path,
                idem_key="pay-abc-123",
                amount_cents=4200,
                kill_after="none",
                out=buf,
            )
            self.assertEqual(res.outcome, "reconciled")
            self.assertEqual(res.charge_count, 1)
            self.assertEqual(res.receipt_id, charge.receipt_id)
            self.assertIn("reconciled from ledger, 1 charge", buf.getvalue())

            with PaymentLedger(db_path) as ledger:
                self.assertEqual(ledger.count(), 1)

            with VestaClient(
                self.host,
                self.port,
                tenant_id="demo",
                token="secret",
            ) as client:
                final_doc = client.get("sess-ambig-1")
                self.assertIn(RESULT_KEY, final_doc["state"])
                stored_result = json.loads(
                    final_doc["state"][RESULT_KEY][0]["inline"].decode("utf-8")
                )
                self.assertTrue(stored_result["reconciled"])
                self.assertEqual(stored_result["receipt_id"], charge.receipt_id)

    def test_ambiguous_tool_cli_kill_and_restart(self) -> None:
        script = str(_DEMO_DIR / "ambiguous_tool.py")
        with tempfile.TemporaryDirectory() as tmp:
            db_path = str(Path(tmp) / "cli_ledger.sqlite")
            base_cmd = [
                sys.executable,
                script,
                "--host",
                self.host,
                "--port",
                str(self.port),
                "--session",
                "sess-cli-1",
                "--ledger",
                db_path,
                "--idem-key",
                "pay-cli-1",
            ]
            first = subprocess.run(
                base_cmd + ["--kill-after", "ledger"],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(first.returncode, 137)

            second = subprocess.run(
                base_cmd,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(second.returncode, 0, msg=second.stderr)
            self.assertIn("reconciled from ledger, 1 charge", second.stdout)

            with PaymentLedger(db_path) as ledger:
                self.assertEqual(ledger.count(), 1)

    def test_retry_drops_reply_and_retries_identical_bytes(self) -> None:
        buf = io.StringIO()
        res = run_retry_demo(
            host=self.host,
            port=self.port,
            tenant_id="demo",
            token="secret",
            session_id="sess-retry-1",
            out=buf,
        )
        self.assertEqual(res.dropped_count, 1)
        self.assertTrue(res.identical_request_bytes)
        self.assertEqual(res.retried_version, res.dropped_version)
        self.assertEqual(res.retried_wal_seq, res.dropped_wal_seq)
        self.assertEqual(self.server.commit_apply_count, 1)
        self.assertIn("retry verified", buf.getvalue())


if __name__ == "__main__":
    unittest.main()
