# sdk/python/tests/test_client.py: Unit and wire-protocol tests for Vesta Python SDK
# SPEC: spec.md#client-wire-protocol-v1

from __future__ import annotations

import base64
import hashlib
import json
from pathlib import Path
import socketserver
import struct
import threading
import unittest
from typing import Any

from vesta import (
    FRAME_KIND_REQUEST,
    FRAME_KIND_RESPONSE,
    HEADER_SIZE,
    HEADER_STRUCT,
    PROTOCOL_VERSION,
    AlreadyExistsError,
    BadFrameError,
    BusyError,
    FrameTooLargeError,
    InvalidArgumentError,
    LimitExceededError,
    MutationResult,
    NotFoundError,
    OpIdReusedError,
    OutcomeUnknown,
    Patch,
    ProtocolError,
    UnauthenticatedError,
    UnavailableError,
    UnsupportedVersionError,
    VersionConflictError,
    VestaClient,
    VestaConnectionError,
    decode_bytes,
    decode_frame,
    decode_u64,
    encode_bytes,
    encode_frame,
    encode_u64,
    generate_operation_id,
)


_FIXTURES_DIR = Path(__file__).resolve().parents[3] / "tests" / "fixtures" / "frames"


def _recv_exact(sock: Any, n: int) -> bytes:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            raise EOFError("eof")
        buf.extend(chunk)
    return bytes(buf)


class _FakeVestaState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.valid_tokens: dict[str, str] = {"tenant-a": "secret-a"}
        self.wal_seq = 0
        self.sessions: dict[tuple[str, str], dict[str, Any]] = {}
        self.tombstones: set[tuple[str, str]] = set()
        self.retry_table: dict[tuple[str, str], tuple[bytes, dict[str, Any]]] = {}
        self.blobs: dict[str, bytes] = {}
        self.drop_next_mutations = 0
        self.drop_next_reads = 0
        self.forced_error: tuple[str, dict[str, Any]] | None = None
        self.forced_raw_response: bytes | None = None
        self.corrupt_next_response: str | None = None
        self.recorded_frames: list[bytes] = []
        self.recorded_mutation_frames: list[bytes] = []
        self.recorded_requests: list[dict[str, Any]] = []
        self.auth_count = 0


class _FakeVestaHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        state: _FakeVestaState = self.server.state  # type: ignore[attr-defined]
        authed_tenant: str | None = None
        first_frame = True

        while True:
            try:
                header = _recv_exact(self.request, HEADER_SIZE)
                body_len, version, kind, req_id = HEADER_STRUCT.unpack(header)
                body = _recv_exact(self.request, body_len)
            except (EOFError, OSError):
                return

            raw_frame = header + body
            if version != PROTOCOL_VERSION:
                self._send(req_id, {"status": "UNSUPPORTED_VERSION", "message": "bad version"})
                return
            if kind != FRAME_KIND_REQUEST:
                self._send(req_id, {"status": "BAD_FRAME", "message": "bad kind"})
                return

            req = json.loads(body.decode("utf-8"))
            op = req.get("op")
            with state.lock:
                state.recorded_frames.append(raw_frame)
                state.recorded_requests.append(req)

            if first_frame:
                first_frame = False
                if op != "AUTH":
                    self._send(req_id, {"status": "UNAUTHENTICATED", "message": "auth required"})
                    return
                tenant = req.get("tenant_id")
                token = req.get("token")
                with state.lock:
                    expected = state.valid_tokens.get(tenant)
                    if expected is None or expected != token:
                        self._send(req_id, {"status": "UNAUTHENTICATED", "message": "bad credentials"})
                        return
                    state.auth_count += 1
                    authed_tenant = tenant
                self._send(
                    req_id,
                    {
                        "status": "OK",
                        "result": {
                            "max_frame_bytes": "16777216",
                            "retry_horizon_wal_records": "1024",
                        },
                    },
                )
                continue

            if authed_tenant is None:
                self._send(req_id, {"status": "UNAUTHENTICATED", "message": "not authed"})
                return

            with state.lock:
                if state.corrupt_next_response is not None:
                    mode = state.corrupt_next_response
                    state.corrupt_next_response = None
                    if mode == "bad_version":
                        bad_hdr = HEADER_STRUCT.pack(2, 2, FRAME_KIND_RESPONSE, req_id)
                        self.request.sendall(bad_hdr + b"{}")
                        return
                    if mode == "bad_kind":
                        bad_hdr = HEADER_STRUCT.pack(2, PROTOCOL_VERSION, FRAME_KIND_REQUEST, req_id)
                        self.request.sendall(bad_hdr + b"{}")
                        return
                    if mode == "wrong_req_id":
                        bad_body = b'{"status":"OK","result":{}}'
                        bad_hdr = HEADER_STRUCT.pack(
                            len(bad_body), PROTOCOL_VERSION, FRAME_KIND_RESPONSE, req_id + 99
                        )
                        self.request.sendall(bad_hdr + bad_body)
                        return
                    if mode == "dup_json_key":
                        bad_body = b'{"status":"OK","status":"OK","result":{}}'
                        bad_hdr = HEADER_STRUCT.pack(
                            len(bad_body), PROTOCOL_VERSION, FRAME_KIND_RESPONSE, req_id
                        )
                        self.request.sendall(bad_hdr + bad_body)
                        return

                if op in ("CREATE", "COMMIT", "SET_LIFECYCLE", "DELETE"):
                    state.recorded_mutation_frames.append(raw_frame)
                    if state.drop_next_mutations > 0:
                        state.drop_next_mutations -= 1
                        return
                else:
                    if state.drop_next_reads > 0:
                        state.drop_next_reads -= 1
                        return

                if state.forced_raw_response is not None:
                    raw_resp = state.forced_raw_response
                    state.forced_raw_response = None
                    self.request.sendall(raw_resp)
                    continue

                if state.forced_error is not None:
                    err_status, extra = state.forced_error
                    state.forced_error = None
                    payload = {"status": err_status, **extra}
                    self._send(req_id, payload)
                    continue

                resp = self._dispatch(state, authed_tenant, req, body)

            self._send(req_id, resp)

    def _dispatch(
        self,
        state: _FakeVestaState,
        tenant: str,
        req: dict[str, Any],
        raw_body: bytes,
    ) -> dict[str, Any]:
        op = req["op"]
        if op == "HEALTH":
            return {"status": "OK", "result": {"ready": True}}
        if op == "STATS":
            count = sum(1 for (t, _) in state.sessions if t == tenant)
            return {
                "status": "OK",
                "result": {"tenant_id": tenant, "live_sessions": str(count)},
            }
        if op in ("CREATE", "COMMIT", "SET_LIFECYCLE", "DELETE"):
            op_id = req["operation_id"]
            retry_key = (tenant, op_id)
            if retry_key in state.retry_table:
                prev_body, prev_resp = state.retry_table[retry_key]
                if prev_body == raw_body:
                    return prev_resp
                return {"status": "OP_ID_REUSED", "message": "different payload"}
            resp = self._apply_mutation(state, tenant, req)
            if resp["status"] == "OK":
                state.retry_table[retry_key] = (raw_body, resp)
            return resp
        if op == "GET":
            sid = req["session_id"]
            key = (tenant, sid)
            if key in state.tombstones or key not in state.sessions:
                return {"status": "NOT_FOUND", "message": "session not found"}
            sess = state.sessions[key]
            if "version" in req:
                ver = int(req["version"])
            elif "checkpoint" in req:
                cp = req["checkpoint"]
                if cp not in sess["checkpoints"]:
                    return {"status": "NOT_FOUND", "message": "checkpoint not found"}
                ver = sess["checkpoints"][cp]
            else:
                ver = sess["version"]
            if ver not in sess["history"]:
                return {"status": "NOT_FOUND", "message": "version not retained"}
            snap = sess["history"][ver]
            result: dict[str, Any] = {
                "version": str(ver),
                "state": snap["state"],
                "lifecycle": snap["lifecycle"],
                "updated_at": snap["updated_at"],
            }
            if snap["expected_resume_at"] is not None:
                result["expected_resume_at"] = snap["expected_resume_at"]
            return {"status": "OK", "result": result}
        if op == "GET_BLOB":
            sid = req["session_id"]
            ver = int(req["version"])
            item_key = req["key"]
            item_index = int(req["item_index"])
            offset = int(req["offset"])
            length = int(req["length"])
            key = (tenant, sid)
            if key not in state.sessions or ver not in state.sessions[key]["history"]:
                return {"status": "NOT_FOUND", "message": "missing session/version"}
            items = state.sessions[key]["history"][ver]["state"].get(item_key, [])
            if item_index >= len(items):
                return {"status": "NOT_FOUND", "message": "missing item"}
            item = items[item_index]
            digest = item.get("blob")
            if digest is None or digest not in state.blobs:
                return {"status": "NOT_FOUND", "message": "missing blob"}
            raw = state.blobs[digest]
            if offset + length > len(raw):
                return {"status": "INVALID_ARGUMENT", "message": "range out of bounds"}
            return {
                "status": "OK",
                "result": {"data": base64.b64encode(raw[offset : offset + length]).decode("ascii")},
            }
        return {"status": "INVALID_ARGUMENT", "message": f"unknown op {op}"}

    def _apply_mutation(
        self,
        state: _FakeVestaState,
        tenant: str,
        req: dict[str, Any],
    ) -> dict[str, Any]:
        op = req["op"]
        sid = req["session_id"]
        expected = int(req["expected_version"])
        key = (tenant, sid)

        if op == "CREATE":
            if expected != 0:
                return {"status": "INVALID_ARGUMENT", "message": "expected_version must be 0"}
            if key in state.sessions or key in state.tombstones:
                return {"status": "ALREADY_EXISTS", "message": "session exists"}
            state.wal_seq += 1
            snap = {
                "state": {},
                "lifecycle": "IDLE",
                "expected_resume_at": None,
                "updated_at": 1_766_275_200_000,
            }
            state.sessions[key] = {
                "version": 1,
                "checkpoints": {},
                "history": {1: snap},
            }
            return {"status": "OK", "result": {"version": "1", "wal_seq": str(state.wal_seq)}}

        if key in state.tombstones or key not in state.sessions:
            return {"status": "NOT_FOUND", "message": "session not found"}
        sess = state.sessions[key]
        if sess["version"] != expected:
            return {
                "status": "VERSION_CONFLICT",
                "message": "version mismatch",
                "current_version": str(sess["version"]),
            }

        if op == "DELETE":
            state.wal_seq += 1
            new_ver = sess["version"] + 1
            del state.sessions[key]
            state.tombstones.add(key)
            return {
                "status": "OK",
                "result": {"version": str(new_ver), "wal_seq": str(state.wal_seq)},
            }

        prev = sess["history"][sess["version"]]
        new_state = {k: [dict(it) for it in v] for k, v in prev["state"].items()}
        new_lifecycle = prev["lifecycle"]
        new_resume = prev["expected_resume_at"]

        if op == "COMMIT":
            patches = req["patches"]
            checkpoint = req.get("checkpoint")
            if not patches and checkpoint is None:
                return {"status": "INVALID_ARGUMENT", "message": "empty commit"}
            for patch in patches:
                pkind = patch["kind"]
                pkey = patch["key"]
                if pkind == "delete-key":
                    new_state.pop(pkey, None)
                    continue
                raw_bytes = base64.b64decode(patch["value"].encode("ascii"), validate=True)
                if len(raw_bytes) > 64:
                    digest = hashlib.sha256(raw_bytes).hexdigest()
                    state.blobs[digest] = raw_bytes
                    entry = {"blob": digest, "length": str(len(raw_bytes))}
                else:
                    entry = {"inline": patch["value"], "length": str(len(raw_bytes))}
                if pkind == "set":
                    new_state[pkey] = [entry]
                elif pkind == "append":
                    new_state.setdefault(pkey, []).append(entry)
                else:
                    return {"status": "INVALID_ARGUMENT", "message": "bad patch kind"}

            new_ver = sess["version"] + 1
            if checkpoint is not None:
                action = checkpoint["action"]
                name = checkpoint["name"]
                if action == "bind":
                    if name in sess["checkpoints"]:
                        return {"status": "ALREADY_EXISTS", "message": "checkpoint exists"}
                    sess["checkpoints"][name] = new_ver
                elif action == "drop":
                    if name not in sess["checkpoints"]:
                        return {"status": "NOT_FOUND", "message": "checkpoint missing"}
                    del sess["checkpoints"][name]
                else:
                    return {"status": "INVALID_ARGUMENT", "message": "bad checkpoint action"}
        elif op == "SET_LIFECYCLE":
            new_ver = sess["version"] + 1
            new_lifecycle = req["lifecycle"]
            if "expected_resume_at" in req:
                raw_resume = req["expected_resume_at"]
                if isinstance(raw_resume, bool) or not isinstance(raw_resume, int):
                    return {
                        "status": "INVALID_ARGUMENT",
                        "message": "expected_resume_at must be a JSON integer",
                    }
                new_resume = raw_resume
            else:
                new_resume = None
        else:
            return {"status": "INVALID_ARGUMENT", "message": "unsupported mutation"}

        state.wal_seq += 1
        sess["version"] = new_ver
        sess["history"][new_ver] = {
            "state": new_state,
            "lifecycle": new_lifecycle,
            "expected_resume_at": new_resume,
            "updated_at": 1_766_275_200_000 + state.wal_seq,
        }
        return {
            "status": "OK",
            "result": {"version": str(new_ver), "wal_seq": str(state.wal_seq)},
        }

    def _send(self, req_id: int, payload: dict[str, Any]) -> None:
        body = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        frame = encode_frame(req_id, body, kind=FRAME_KIND_RESPONSE)
        self.request.sendall(frame)


class _FakeVestaServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self) -> None:
        self.state = _FakeVestaState()
        super().__init__(("127.0.0.1", 0), _FakeVestaHandler)


class TestFramingAndEncoding(unittest.TestCase):
    def test_golden_frame_roundtrip(self) -> None:
        body = b'{"op":"HEALTH"}'
        frame = encode_frame(42, body)
        expected_header = struct.pack(">IBBQ", len(body), 1, 1, 42)
        self.assertEqual(len(expected_header), 14)
        self.assertEqual(frame[:14], expected_header)
        self.assertEqual(frame[14:], body)

        version, kind, req_id, payload = decode_frame(frame, expected_kind=FRAME_KIND_REQUEST)
        self.assertEqual((version, kind, req_id), (1, 1, 42))
        self.assertEqual(payload, {"op": "HEALTH"})

    def test_u64_encoding_and_validation(self) -> None:
        self.assertEqual(encode_u64(0), "0")
        self.assertEqual(encode_u64(18446744073709551615), "18446744073709551615")
        self.assertEqual(decode_u64("0"), 0)
        self.assertEqual(decode_u64("18446744073709551615"), 18446744073709551615)

        for bad in (-1, 1 << 64, True, "1"):
            with self.assertRaises(ValueError):
                encode_u64(bad)  # type: ignore[arg-type]

        for bad_wire in ("00", "01", "-1", "18446744073709551616", "", 5, " 1"):
            with self.assertRaises(ProtocolError):
                decode_u64(bad_wire)

    def test_base64_encoding_and_validation(self) -> None:
        raw = b"\x00\x01\xffhello"
        encoded = encode_bytes(raw)
        self.assertEqual(encoded, "AAH/aGVsbG8=")
        self.assertEqual(decode_bytes(encoded), raw)

        for bad_b64 in ("AAH/aGVsbG8", "AAH_aGVsbG8=", "AAH/aGVsbG9=", "AAH/aGVsbG8=\n", 123):
            with self.assertRaises(ProtocolError):
                decode_bytes(bad_b64)

    def test_decode_frame_rejects_malformed(self) -> None:
        with self.assertRaises(ProtocolError):
            decode_frame(b"short")
        bad_ver = HEADER_STRUCT.pack(2, 9, 1, 1) + b"{}"
        with self.assertRaises(ProtocolError):
            decode_frame(bad_ver)
        bad_kind = HEADER_STRUCT.pack(2, 1, 9, 1) + b"{}"
        with self.assertRaises(ProtocolError):
            decode_frame(bad_kind)
        dup_key = HEADER_STRUCT.pack(17, 1, 1, 1) + b'{"a":"1","a":"2"}'
        with self.assertRaises(ProtocolError):
            decode_frame(dup_key)
        trailing = HEADER_STRUCT.pack(2, 1, 1, 1) + b"{}extra"
        with self.assertRaises(ProtocolError):
            decode_frame(trailing)

    def test_golden_frame_fixtures(self) -> None:
        auth_bytes = (_FIXTURES_DIR / "auth_req.bin").read_bytes()
        ver, kind, req_id, payload = decode_frame(
            auth_bytes, expected_kind=FRAME_KIND_REQUEST
        )
        self.assertEqual((ver, kind, req_id), (1, FRAME_KIND_REQUEST, 1))
        self.assertEqual(
            payload,
            {"op": "AUTH", "tenant_id": "t1", "token": "secret-token-t1"},
        )
        reencoded_auth = encode_frame(
            1,
            json.dumps(payload, separators=(",", ":")).encode("utf-8"),
            kind=FRAME_KIND_REQUEST,
        )
        self.assertEqual(reencoded_auth, auth_bytes)

        commit_bytes = (_FIXTURES_DIR / "commit_req.bin").read_bytes()
        ver, kind, req_id, payload = decode_frame(
            commit_bytes, expected_kind=FRAME_KIND_REQUEST
        )
        self.assertEqual((ver, kind, req_id), (1, FRAME_KIND_REQUEST, 2))
        self.assertEqual(payload["op"], "COMMIT")
        self.assertEqual(payload["session_id"], "s1")
        self.assertEqual(decode_u64(payload["expected_version"]), 1)
        self.assertEqual(payload["operation_id"], "2" * 32)
        self.assertEqual(decode_bytes(payload["patches"][0]["value"]), b"hello")

        err_bytes = (_FIXTURES_DIR / "err_version_conflict.bin").read_bytes()
        ver, kind, req_id, payload = decode_frame(
            err_bytes, expected_kind=FRAME_KIND_RESPONSE
        )
        self.assertEqual((ver, kind, req_id), (1, FRAME_KIND_RESPONSE, 2))
        self.assertEqual(payload["status"], "VERSION_CONFLICT")
        self.assertEqual(decode_u64(payload["current_version"]), 2)

    def test_operation_id_format(self) -> None:
        op1 = generate_operation_id()
        op2 = generate_operation_id()
        self.assertEqual(len(op1), 32)
        self.assertEqual(op1, op1.lower())
        int(op1, 16)
        self.assertNotEqual(op1, op2)


class TestVestaClient(unittest.TestCase):
    def setUp(self) -> None:
        self.server = _FakeVestaServer()
        self.port = self.server.server_address[1]
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def tearDown(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2.0)

    def test_all_operations_end_to_end(self) -> None:
        with VestaClient("127.0.0.1", self.port) as client:
            auth_res = client.auth("tenant-a", "secret-a")
            self.assertEqual(auth_res["retry_horizon_wal_records"], "1024")

            self.assertEqual(client.health(), {"ready": True})
            self.assertEqual(client.stats()["live_sessions"], "0")

            created = client.create("sess-1")
            self.assertIsInstance(created, MutationResult)
            self.assertEqual(created.version, 1)
            self.assertEqual(created.wal_seq, 1)
            self.assertEqual(len(created.operation_id), 32)

            large_blob = b"B" * 128
            c1 = client.commit(
                "sess-1",
                expected_version=1,
                patches=[
                    Patch("set", "k1", b"val-1"),
                    {"kind": "append", "key": "k1", "value": b"val-2"},
                    Patch("set", "big", large_blob),
                ],
                checkpoint={"action": "bind", "name": "cp-1"},
            )
            self.assertEqual(c1.version, 2)

            lc = client.set_lifecycle(
                "sess-1",
                expected_version=2,
                lifecycle="WAITING_TOOL",
                expected_resume_at=1_766_275_300_000,
            )
            self.assertEqual(lc.version, 3)

            c2 = client.commit(
                "sess-1",
                expected_version=3,
                patches=[Patch("delete-key", "k1")],
            )
            self.assertEqual(c2.version, 4)

            latest = client.get("sess-1")
            self.assertEqual(latest["version"], 4)
            self.assertEqual(latest["lifecycle"], "WAITING_TOOL")
            self.assertEqual(latest["expected_resume_at"], 1_766_275_300_000)
            self.assertNotIn("k1", latest["state"])
            self.assertEqual(latest["state"]["big"][0]["length"], 128)

            by_cp = client.get("sess-1", checkpoint="cp-1")
            self.assertEqual(by_cp["version"], 2)
            self.assertEqual(by_cp["state"]["k1"][0]["inline"], b"val-1")
            self.assertEqual(by_cp["state"]["k1"][1]["inline"], b"val-2")

            by_ver = client.get("sess-1", version=2)
            self.assertEqual(by_ver["version"], 2)

            blob_slice = client.get_blob("sess-1", 2, "big", 0, 10, 20)
            self.assertEqual(blob_slice, large_blob[10:30])

            c3 = client.commit(
                "sess-1",
                expected_version=4,
                patches=[],
                checkpoint={"action": "drop", "name": "cp-1"},
            )
            self.assertEqual(c3.version, 5)
            with self.assertRaises(NotFoundError):
                client.get("sess-1", checkpoint="cp-1")

            self.assertEqual(client.stats()["live_sessions"], "1")

            deleted = client.delete("sess-1", expected_version=5)
            self.assertEqual(deleted.version, 6)
            with self.assertRaises(NotFoundError):
                client.get("sess-1")

    def test_mutation_retry_uses_identical_request_bytes(self) -> None:
        self.server.state.drop_next_mutations = 3
        with VestaClient(
            "127.0.0.1", self.port, tenant_id="tenant-a", token="secret-a"
        ) as client:
            res = client.create("retry-sess")
            self.assertEqual(res.version, 1)

        frames = self.server.state.recorded_mutation_frames
        self.assertEqual(len(frames), 4)
        self.assertTrue(all(f == frames[0] for f in frames))
        self.assertEqual(self.server.state.auth_count, 4)

    def test_mutation_raises_outcome_unknown_after_3_retries(self) -> None:
        self.server.state.drop_next_mutations = 4
        with VestaClient(
            "127.0.0.1", self.port, tenant_id="tenant-a", token="secret-a"
        ) as client:
            with self.assertRaises(OutcomeUnknown) as ctx:
                client.create("unknown-sess")
            self.assertIsNotNone(ctx.exception.operation_id)
            self.assertEqual(len(ctx.exception.operation_id or ""), 32)

        frames = self.server.state.recorded_mutation_frames
        self.assertEqual(len(frames), 4)
        self.assertTrue(all(f == frames[0] for f in frames))

    def test_non_mutation_connection_loss_raises_connection_error(self) -> None:
        with VestaClient(
            "127.0.0.1", self.port, tenant_id="tenant-a", token="secret-a"
        ) as client:
            self.server.state.drop_next_reads = 1
            with self.assertRaises(VestaConnectionError):
                client.health()

    def test_error_mapping_and_conflict_version(self) -> None:
        with VestaClient(
            "127.0.0.1", self.port, tenant_id="tenant-a", token="secret-a"
        ) as client:
            client.create("err-sess")
            with self.assertRaises(AlreadyExistsError):
                client.create("err-sess")
            with self.assertRaises(VersionConflictError) as conflict:
                client.commit(
                    "err-sess",
                    expected_version=99,
                    patches=[Patch("set", "a", b"b")],
                )
            self.assertEqual(conflict.exception.current_version, 1)

            cases: list[tuple[str, type[Exception]]] = [
                ("FRAME_TOO_LARGE", FrameTooLargeError),
                ("BAD_FRAME", BadFrameError),
                ("UNSUPPORTED_VERSION", UnsupportedVersionError),
                ("UNAUTHENTICATED", UnauthenticatedError),
                ("INVALID_ARGUMENT", InvalidArgumentError),
                ("NOT_FOUND", NotFoundError),
                ("ALREADY_EXISTS", AlreadyExistsError),
                ("OP_ID_REUSED", OpIdReusedError),
                ("LIMIT_EXCEEDED", LimitExceededError),
                ("BUSY", BusyError),
                ("UNAVAILABLE", UnavailableError),
                ("OUTCOME_UNKNOWN", OutcomeUnknown),
            ]
            for status, exc_cls in cases:
                self.server.state.forced_error = (status, {"message": status.lower()})
                with self.assertRaises(exc_cls):
                    client.health()

    def test_protocol_errors_on_corrupt_server_response(self) -> None:
        for mode in ("bad_version", "bad_kind", "wrong_req_id", "dup_json_key"):
            with VestaClient(
                "127.0.0.1", self.port, tenant_id="tenant-a", token="secret-a"
            ) as client:
                self.server.state.corrupt_next_response = mode
                with self.assertRaises(ProtocolError):
                    client.health()

    def test_golden_frames_over_wire(self) -> None:
        auth_fixture = (_FIXTURES_DIR / "auth_req.bin").read_bytes()
        commit_fixture = (_FIXTURES_DIR / "commit_req.bin").read_bytes()
        conflict_fixture = (_FIXTURES_DIR / "err_version_conflict.bin").read_bytes()

        self.server.state.valid_tokens["t1"] = "secret-token-t1"
        with VestaClient("127.0.0.1", self.port) as client:
            client.auth("t1", "secret-token-t1")
            self.server.state.forced_raw_response = conflict_fixture
            with self.assertRaises(VersionConflictError) as conflict:
                client.commit(
                    "s1",
                    expected_version=1,
                    patches=[Patch("set", "k1", b"hello")],
                    operation_id="2" * 32,
                )
            self.assertEqual(conflict.exception.current_version, 2)
            self.assertEqual(
                conflict.exception.message,
                "expected version 1, current version 2",
            )

        self.assertEqual(self.server.state.recorded_frames[0], auth_fixture)
        self.assertEqual(self.server.state.recorded_frames[1], commit_fixture)

    def test_client_side_validation(self) -> None:
        client = VestaClient("127.0.0.1", self.port)
        with self.assertRaises(ValueError):
            client.get("s", version=1, checkpoint="cp")
        with self.assertRaises(ValueError):
            client.set_lifecycle("s", 1, "BOGUS")
        with self.assertRaises(ValueError):
            client.set_lifecycle("s", 1, "RUNNING", expected_resume_at=1234)
        with self.assertRaises(ValueError):
            client.create("s", operation_id="not-hex")


if __name__ == "__main__":
    unittest.main()
