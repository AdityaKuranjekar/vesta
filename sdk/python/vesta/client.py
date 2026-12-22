# sdk/python/vesta/client.py: Stdlib Vesta wire protocol v1 client
# SPEC: spec.md#client-wire-protocol-v1

from __future__ import annotations

import base64
import json
import os
import re
import socket
import struct
from dataclasses import dataclass
from types import TracebackType
from typing import TYPE_CHECKING, Any

from .errors import (
    OutcomeUnknown,
    ProtocolError,
    VestaConnectionError,
    error_from_response,
)

if TYPE_CHECKING:
    from typing import Self

HEADER_STRUCT = struct.Struct(">IBBQ")
HEADER_SIZE = HEADER_STRUCT.size
PROTOCOL_VERSION = 1
FRAME_KIND_REQUEST = 1
FRAME_KIND_RESPONSE = 2
MAX_U64 = (1 << 64) - 1
MIN_I64 = -(1 << 63)
MAX_I64 = (1 << 63) - 1
DEFAULT_MAX_FRAME_BYTES = 16 * 1024 * 1024
DEFAULT_TIMEOUT = 10.0
DEFAULT_MAX_RETRIES = 3

_U64_RE = re.compile(r"^(?:0|[1-9][0-9]*)$")
_OP_ID_RE = re.compile(r"^[0-9a-f]{32}$")
_LIFECYCLES = frozenset({"RUNNING", "WAITING_TOOL", "IDLE", "COMPLETE"})
_PATCH_KINDS = frozenset({"set", "append", "delete-key"})
_CHECKPOINT_ACTIONS = frozenset({"bind", "drop"})


def encode_u64(value: int) -> str:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError("u64 value must be an integer")
    if value < 0 or value > MAX_U64:
        raise ValueError(f"u64 value out of range: {value}")
    return str(value)


def decode_u64(value: Any) -> int:
    if not isinstance(value, str) or not _U64_RE.match(value):
        raise ProtocolError(f"invalid u64 decimal string: {value!r}")
    parsed = int(value)
    if parsed > MAX_U64:
        raise ProtocolError(f"u64 value exceeds uint64 max: {value!r}")
    return parsed


def _validate_i64(value: int, field_name: str) -> int:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{field_name} must be an integer")
    if value < MIN_I64 or value > MAX_I64:
        raise ValueError(f"{field_name} out of int64 range: {value}")
    return value


def _decode_timestamp_ms(value: Any, field_name: str) -> int:
    if isinstance(value, bool):
        raise ProtocolError(f"invalid {field_name}: {value!r}")
    if isinstance(value, int):
        if value < MIN_I64 or value > MAX_I64:
            raise ProtocolError(f"{field_name} out of int64 range: {value!r}")
        return value
    if isinstance(value, str):
        return decode_u64(value)
    raise ProtocolError(f"invalid {field_name}: {value!r}")


def encode_bytes(data: bytes | bytearray | memoryview) -> str:
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError("byte value must be bytes-like")
    return base64.b64encode(bytes(data)).decode("ascii")


def decode_bytes(value: Any) -> bytes:
    if not isinstance(value, str):
        raise ProtocolError("base64 value must be a string")
    try:
        raw_ascii = value.encode("ascii")
        decoded = base64.b64decode(raw_ascii, validate=True)
    except Exception as exc:
        raise ProtocolError(f"invalid base64 value: {exc}") from exc
    if base64.b64encode(decoded).decode("ascii") != value:
        raise ProtocolError("noncanonical base64 value")
    return decoded


def generate_operation_id() -> str:
    return os.urandom(16).hex()


def _validate_operation_id(operation_id: str) -> str:
    if not isinstance(operation_id, str) or not _OP_ID_RE.match(operation_id):
        raise ValueError("operation_id must be 32 lowercase hex characters")
    return operation_id


def _strict_object_pairs_hook(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for key, val in pairs:
        if key in obj:
            raise ProtocolError(f"duplicate JSON key: {key!r}")
        obj[key] = val
    return obj


def encode_json_body(payload: dict[str, Any]) -> bytes:
    return json.dumps(
        payload,
        ensure_ascii=False,
        separators=(",", ":"),
        allow_nan=False,
    ).encode("utf-8")


def decode_json_body(body: bytes) -> dict[str, Any]:
    try:
        text = body.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise ProtocolError(f"invalid UTF-8 in frame body: {exc}") from exc
    try:
        parsed = json.loads(text, object_pairs_hook=_strict_object_pairs_hook)
    except ProtocolError:
        raise
    except Exception as exc:
        raise ProtocolError(f"invalid JSON in frame body: {exc}") from exc
    if not isinstance(parsed, dict):
        raise ProtocolError("frame body must be a JSON object")
    return parsed


def encode_frame(
    req_id: int,
    body: bytes,
    *,
    version: int = PROTOCOL_VERSION,
    kind: int = FRAME_KIND_REQUEST,
) -> bytes:
    if len(body) > 0xFFFFFFFF:
        raise ValueError("frame body exceeds u32 max length")
    header = HEADER_STRUCT.pack(len(body), version, kind, req_id)
    return header + body


def decode_header(header_bytes: bytes) -> tuple[int, int, int, int]:
    if len(header_bytes) != HEADER_SIZE:
        raise ProtocolError(
            f"expected {HEADER_SIZE}-byte header, got {len(header_bytes)}"
        )
    return HEADER_STRUCT.unpack(header_bytes)


def decode_frame(
    frame_bytes: bytes,
    *,
    expected_kind: int | None = None,
    max_frame_bytes: int = DEFAULT_MAX_FRAME_BYTES,
) -> tuple[int, int, int, dict[str, Any]]:
    if len(frame_bytes) < HEADER_SIZE:
        raise ProtocolError("truncated frame header")
    body_len, version, kind, req_id = decode_header(frame_bytes[:HEADER_SIZE])
    if version != PROTOCOL_VERSION:
        raise ProtocolError(f"unsupported protocol version: {version}")
    if kind not in (FRAME_KIND_REQUEST, FRAME_KIND_RESPONSE):
        raise ProtocolError(f"invalid frame kind: {kind}")
    if expected_kind is not None and kind != expected_kind:
        raise ProtocolError(f"unexpected frame kind: {kind}")
    if body_len == 0:
        raise ProtocolError("empty frame body")
    if body_len > max_frame_bytes:
        raise ProtocolError(f"frame body length {body_len} exceeds limit {max_frame_bytes}")
    actual_len = len(frame_bytes) - HEADER_SIZE
    if actual_len != body_len:
        raise ProtocolError(
            f"frame body length mismatch: header={body_len}, actual={actual_len}"
        )
    payload = decode_json_body(frame_bytes[HEADER_SIZE:])
    return version, kind, req_id, payload


@dataclass(frozen=True)
class MutationResult:
    version: int
    wal_seq: int
    operation_id: str
    raw: dict[str, Any]


@dataclass(frozen=True)
class Patch:
    kind: str
    key: str
    value: bytes | None = None

    def to_wire(self) -> dict[str, Any]:
        if self.kind not in _PATCH_KINDS:
            raise ValueError(f"unsupported patch kind: {self.kind!r}")
        if not isinstance(self.key, str) or not self.key:
            raise ValueError("patch key must be a non-empty string")
        entry: dict[str, Any] = {"kind": self.kind, "key": self.key}
        if self.kind in ("set", "append"):
            if self.value is None:
                raise ValueError(f"patch kind {self.kind!r} requires value")
            entry["value"] = encode_bytes(self.value)
        elif self.value is not None:
            raise ValueError("delete-key patch must not carry a value")
        return entry


class VestaClient:
    def __init__(
        self,
        host: str,
        port: int,
        *,
        tenant_id: str | None = None,
        token: str | None = None,
        timeout: float = DEFAULT_TIMEOUT,
        max_frame_bytes: int = DEFAULT_MAX_FRAME_BYTES,
        max_retries: int = DEFAULT_MAX_RETRIES,
    ) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout
        self.max_frame_bytes = max_frame_bytes
        self.max_retries = max_retries
        self._tenant_id = tenant_id
        self._token = token
        self._sock: socket.socket | None = None
        self._next_req_id = 1
        self._authenticated = False

    def __enter__(self) -> Self:
        self.connect()
        return self

    def __exit__(
        self,
        exc_type: type[BaseException] | None,
        exc: BaseException | None,
        tb: TracebackType | None,
    ) -> None:
        self.close()

    def connect(self) -> None:
        self.close()
        try:
            sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
            sock.settimeout(self.timeout)
        except OSError as exc:
            raise VestaConnectionError(f"failed to connect to {self.host}:{self.port}: {exc}") from exc
        self._sock = sock
        self._authenticated = False
        if self._tenant_id is not None and self._token is not None:
            self.auth(self._tenant_id, self._token)

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        self._authenticated = False

    def _alloc_req_id(self) -> int:
        req_id = self._next_req_id
        self._next_req_id += 1
        return req_id

    def _ensure_connected(self) -> None:
        if self._sock is None:
            self.connect()

    def _recv_exact(self, n: int) -> bytes:
        assert self._sock is not None
        chunks = bytearray()
        while len(chunks) < n:
            chunk = self._sock.recv(n - len(chunks))
            if not chunk:
                raise VestaConnectionError("connection closed by peer")
            chunks.extend(chunk)
        return bytes(chunks)

    def _exchange_frame(self, frame_bytes: bytes, expected_req_id: int) -> dict[str, Any]:
        assert self._sock is not None
        try:
            self._sock.sendall(frame_bytes)
            header = self._recv_exact(HEADER_SIZE)
            body_len, version, kind, resp_req_id = decode_header(header)
            if version != PROTOCOL_VERSION:
                raise ProtocolError(f"unsupported response version: {version}")
            if kind != FRAME_KIND_RESPONSE:
                raise ProtocolError(f"unexpected response kind: {kind}")
            if body_len == 0:
                raise ProtocolError("empty response frame body")
            if body_len > self.max_frame_bytes:
                raise ProtocolError(
                    f"response body length {body_len} exceeds max_frame_bytes {self.max_frame_bytes}"
                )
            body = self._recv_exact(body_len)
        except OSError as exc:
            self.close()
            raise VestaConnectionError(f"socket error: {exc}") from exc
        except (VestaConnectionError, ProtocolError):
            self.close()
            raise
        if resp_req_id != expected_req_id:
            self.close()
            raise ProtocolError(
                f"response req_id mismatch: expected {expected_req_id}, got {resp_req_id}"
            )
        return decode_json_body(body)

    def _parse_response(
        self,
        response: dict[str, Any],
        *,
        operation_id: str | None = None,
    ) -> dict[str, Any]:
        status = response.get("status")
        if not isinstance(status, str):
            raise ProtocolError("response missing string 'status'")
        if status == "OK":
            result = response.get("result")
            if not isinstance(result, dict):
                raise ProtocolError("OK response missing object 'result'")
            return result
        current_version: int | None = None
        if "current_version" in response and response["current_version"] is not None:
            current_version = decode_u64(response["current_version"])
        raise error_from_response(
            status,
            response,
            current_version=current_version,
            operation_id=operation_id,
        )

    def _send_non_mutation(self, payload: dict[str, Any]) -> dict[str, Any]:
        self._ensure_connected()
        req_id = self._alloc_req_id()
        frame = encode_frame(req_id, encode_json_body(payload))
        response = self._exchange_frame(frame, req_id)
        return self._parse_response(response)

    def _send_mutation(
        self,
        payload: dict[str, Any],
        operation_id: str,
    ) -> MutationResult:
        req_id = self._alloc_req_id()
        frame = encode_frame(req_id, encode_json_body(payload))
        last_exc: Exception | None = None
        sent_once = False

        for attempt in range(self.max_retries + 1):
            try:
                if self._sock is None:
                    self.connect()
                sent_once = True
                response = self._exchange_frame(frame, req_id)
            except VestaConnectionError as exc:
                last_exc = exc
                self.close()
                if attempt >= self.max_retries:
                    break
                continue
            result = self._parse_response(response, operation_id=operation_id)
            if "version" not in result:
                raise ProtocolError("mutation result missing 'version'")
            seq_key = "wal_seq" if "wal_seq" in result else "sequence"
            if seq_key not in result:
                raise ProtocolError("mutation result missing 'wal_seq'")
            return MutationResult(
                version=decode_u64(result["version"]),
                wal_seq=decode_u64(result[seq_key]),
                operation_id=operation_id,
                raw=result,
            )

        if sent_once:
            raise OutcomeUnknown(
                f"connection lost during mutation after {self.max_retries} retries: {last_exc}",
                operation_id=operation_id,
            ) from last_exc
        raise VestaConnectionError(f"failed to send mutation: {last_exc}") from last_exc

    def auth(self, tenant_id: str, token: str) -> dict[str, Any]:
        if not tenant_id or not token:
            raise ValueError("tenant_id and token must be non-empty strings")
        self._tenant_id = tenant_id
        self._token = token
        if self._sock is None:
            try:
                sock = socket.create_connection((self.host, self.port), timeout=self.timeout)
                sock.settimeout(self.timeout)
            except OSError as exc:
                raise VestaConnectionError(
                    f"failed to connect to {self.host}:{self.port}: {exc}"
                ) from exc
            self._sock = sock
        req_id = self._alloc_req_id()
        frame = encode_frame(
            req_id,
            encode_json_body({"op": "AUTH", "tenant_id": tenant_id, "token": token}),
        )
        response = self._exchange_frame(frame, req_id)
        result = self._parse_response(response)
        self._authenticated = True
        return result

    def create(
        self,
        session_id: str,
        *,
        expected_version: int = 0,
        operation_id: str | None = None,
    ) -> MutationResult:
        op_id = (
            generate_operation_id()
            if operation_id is None
            else _validate_operation_id(operation_id)
        )
        payload = {
            "op": "CREATE",
            "session_id": session_id,
            "expected_version": encode_u64(expected_version),
            "operation_id": op_id,
        }
        return self._send_mutation(payload, op_id)

    def delete(
        self,
        session_id: str,
        expected_version: int,
        *,
        operation_id: str | None = None,
    ) -> MutationResult:
        op_id = (
            generate_operation_id()
            if operation_id is None
            else _validate_operation_id(operation_id)
        )
        payload = {
            "op": "DELETE",
            "session_id": session_id,
            "expected_version": encode_u64(expected_version),
            "operation_id": op_id,
        }
        return self._send_mutation(payload, op_id)

    def commit(
        self,
        session_id: str,
        expected_version: int,
        patches: list[Patch | dict[str, Any]],
        *,
        checkpoint: dict[str, str] | None = None,
        operation_id: str | None = None,
    ) -> MutationResult:
        op_id = (
            generate_operation_id()
            if operation_id is None
            else _validate_operation_id(operation_id)
        )
        wire_patches: list[dict[str, Any]] = []
        for patch in patches:
            if isinstance(patch, Patch):
                wire_patches.append(patch.to_wire())
            elif isinstance(patch, dict):
                kind = patch.get("kind")
                key = patch.get("key")
                val = patch.get("value")
                if not isinstance(kind, str) or not isinstance(key, str):
                    raise ValueError("patch dict must contain string 'kind' and 'key'")
                wire_patches.append(Patch(kind=kind, key=key, value=val).to_wire())
            else:
                raise TypeError("each patch must be a Patch or dict")

        payload: dict[str, Any] = {
            "op": "COMMIT",
            "session_id": session_id,
            "expected_version": encode_u64(expected_version),
            "operation_id": op_id,
            "patches": wire_patches,
        }
        if checkpoint is not None:
            action = checkpoint.get("action")
            name = checkpoint.get("name")
            if action not in _CHECKPOINT_ACTIONS or not isinstance(name, str) or not name:
                raise ValueError("checkpoint must have valid 'action' and non-empty 'name'")
            payload["checkpoint"] = {"action": action, "name": name}
        return self._send_mutation(payload, op_id)

    def set_lifecycle(
        self,
        session_id: str,
        expected_version: int,
        lifecycle: str,
        *,
        expected_resume_at: int | None = None,
        operation_id: str | None = None,
    ) -> MutationResult:
        if lifecycle not in _LIFECYCLES:
            raise ValueError(f"invalid lifecycle: {lifecycle!r}")
        op_id = (
            generate_operation_id()
            if operation_id is None
            else _validate_operation_id(operation_id)
        )
        payload: dict[str, Any] = {
            "op": "SET_LIFECYCLE",
            "session_id": session_id,
            "expected_version": encode_u64(expected_version),
            "operation_id": op_id,
            "lifecycle": lifecycle,
        }
        if expected_resume_at is not None:
            if lifecycle != "WAITING_TOOL":
                raise ValueError("expected_resume_at is only valid for WAITING_TOOL")
            payload["expected_resume_at"] = _validate_i64(
                expected_resume_at, "expected_resume_at"
            )
        return self._send_mutation(payload, op_id)

    def get(
        self,
        session_id: str,
        *,
        version: int | None = None,
        checkpoint: str | None = None,
    ) -> dict[str, Any]:
        if version is not None and checkpoint is not None:
            raise ValueError("specify at most one of version or checkpoint")
        payload: dict[str, Any] = {"op": "GET", "session_id": session_id}
        if version is not None:
            payload["version"] = encode_u64(version)
        elif checkpoint is not None:
            payload["checkpoint"] = checkpoint
        result = self._send_non_mutation(payload)
        decoded = dict(result)
        if "version" in decoded:
            decoded["version"] = decode_u64(decoded["version"])
        if "updated_at" in decoded and decoded["updated_at"] is not None:
            decoded["updated_at"] = _decode_timestamp_ms(decoded["updated_at"], "updated_at")
        if "expected_resume_at" in decoded and decoded["expected_resume_at"] is not None:
            decoded["expected_resume_at"] = _decode_timestamp_ms(
                decoded["expected_resume_at"], "expected_resume_at"
            )
        if "state" in decoded and isinstance(decoded["state"], dict):
            state_out: dict[str, list[dict[str, Any]]] = {}
            for key, items in decoded["state"].items():
                if not isinstance(items, list):
                    raise ProtocolError("GET state key value must be a list")
                out_items: list[dict[str, Any]] = []
                for item in items:
                    if not isinstance(item, dict):
                        raise ProtocolError("GET state item must be an object")
                    item_copy = dict(item)
                    if "inline" in item_copy:
                        item_copy["inline"] = decode_bytes(item_copy["inline"])
                    if "length" in item_copy and isinstance(item_copy["length"], str):
                        item_copy["length"] = decode_u64(item_copy["length"])
                    out_items.append(item_copy)
                state_out[key] = out_items
            decoded["state"] = state_out
        return decoded

    def get_blob(
        self,
        session_id: str,
        version: int,
        key: str,
        item_index: int,
        offset: int,
        length: int,
    ) -> bytes:
        payload = {
            "op": "GET_BLOB",
            "session_id": session_id,
            "version": encode_u64(version),
            "key": key,
            "item_index": encode_u64(item_index),
            "offset": encode_u64(offset),
            "length": encode_u64(length),
        }
        result = self._send_non_mutation(payload)
        for field in ("data", "slice", "bytes"):
            if field in result:
                return decode_bytes(result[field])
        raise ProtocolError("GET_BLOB result missing base64 data field")

    def health(self) -> dict[str, Any]:
        return self._send_non_mutation({"op": "HEALTH"})

    def stats(self) -> dict[str, Any]:
        return self._send_non_mutation({"op": "STATS"})
