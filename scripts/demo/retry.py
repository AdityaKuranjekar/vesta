# scripts/demo/retry.py: TCP proxy reply-drop and idempotent SDK retry verification

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path
import socket
import socketserver
import sys
import threading
from typing import Any

_DEMO_DIR = Path(__file__).resolve().parent
_SDK_DIR = _DEMO_DIR.parent.parent / "sdk" / "python"
if str(_SDK_DIR) not in sys.path:
    sys.path.insert(0, str(_SDK_DIR))

from vesta import (
    HEADER_SIZE,
    NotFoundError,
    Patch,
    VestaClient,
    decode_frame,
    decode_header,
    decode_u64,
    generate_operation_id,
)


def _recv_exact(sock: socket.socket, n: int) -> bytes | None:
    buf = bytearray()
    while len(buf) < n:
        chunk = sock.recv(n - len(buf))
        if not chunk:
            return None
        buf.extend(chunk)
    return bytes(buf)


def _recv_frame(sock: socket.socket) -> bytes | None:
    header = _recv_exact(sock, HEADER_SIZE)
    if header is None:
        return None
    body_len, _, _, _ = decode_header(header)
    body = _recv_exact(sock, body_len)
    if body is None:
        return None
    return header + body


@dataclass(frozen=True)
class RetryDemoResult:
    dropped_count: int
    dropped_version: int
    dropped_wal_seq: int
    retried_version: int
    retried_wal_seq: int
    identical_request_bytes: bool
    operation_id: str


class _ProxyServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(
        self,
        upstream_host: str,
        upstream_port: int,
        *,
        drop_op: str = "COMMIT",
        drops_to_inject: int = 1,
    ) -> None:
        self.upstream_host = upstream_host
        self.upstream_port = upstream_port
        self.drop_op = drop_op
        self._lock = threading.Lock()
        self._drops_remaining = drops_to_inject
        self.dropped_count = 0
        self.captured_target_frames: list[bytes] = []
        self.dropped_replies: list[tuple[int, int]] = []
        super().__init__(("127.0.0.1", 0), _ProxyHandler)

    def should_drop_and_record(self, req_frame: bytes) -> bool:
        with self._lock:
            self.captured_target_frames.append(req_frame)
            if self._drops_remaining > 0:
                self._drops_remaining -= 1
                self.dropped_count += 1
                return True
            return False

    def record_dropped_reply(self, version: int, wal_seq: int) -> None:
        with self._lock:
            self.dropped_replies.append((version, wal_seq))


class _ProxyHandler(socketserver.BaseRequestHandler):
    server: _ProxyServer

    def handle(self) -> None:
        client_sock: socket.socket = self.request
        with socket.create_connection(
            (self.server.upstream_host, self.server.upstream_port),
            timeout=10.0,
        ) as upstream_sock:
            upstream_sock.settimeout(10.0)
            while True:
                req_frame = _recv_frame(client_sock)
                if req_frame is None:
                    return
                _, _, _, req_payload = decode_frame(req_frame)
                op = req_payload.get("op")
                drop_reply = False
                if op == self.server.drop_op:
                    drop_reply = self.server.should_drop_and_record(req_frame)

                upstream_sock.sendall(req_frame)
                resp_frame = _recv_frame(upstream_sock)
                if resp_frame is None:
                    return

                if drop_reply:
                    _, _, _, resp_payload = decode_frame(resp_frame)
                    result = resp_payload.get("result", {})
                    seq_key = "wal_seq" if "wal_seq" in result else "sequence"
                    self.server.record_dropped_reply(
                        decode_u64(result["version"]),
                        decode_u64(result[seq_key]),
                    )
                    return

                client_sock.sendall(resp_frame)


class DropReplyProxy:
    def __init__(
        self,
        upstream_host: str,
        upstream_port: int,
        *,
        drop_op: str = "COMMIT",
        drops_to_inject: int = 1,
    ) -> None:
        self._server = _ProxyServer(
            upstream_host,
            upstream_port,
            drop_op=drop_op,
            drops_to_inject=drops_to_inject,
        )
        self._thread = threading.Thread(
            target=self._server.serve_forever,
            daemon=True,
        )

    @property
    def host(self) -> str:
        return str(self._server.server_address[0])

    @property
    def port(self) -> int:
        return int(self._server.server_address[1])

    @property
    def dropped_count(self) -> int:
        return self._server.dropped_count

    @property
    def captured_target_frames(self) -> list[bytes]:
        return list(self._server.captured_target_frames)

    @property
    def dropped_replies(self) -> list[tuple[int, int]]:
        return list(self._server.dropped_replies)

    def __enter__(self) -> DropReplyProxy:
        self._thread.start()
        return self

    def __exit__(self, exc_type: object, exc: object, tb: object) -> None:
        self._server.shutdown()
        self._server.server_close()
        self._thread.join(timeout=5.0)


def run_retry_demo(
    *,
    host: str,
    port: int,
    tenant_id: str = "demo",
    token: str = "demo-token",
    session_id: str = "retry-demo-session",
    key: str = "retry_key",
    value: bytes = b"retry-payload",
    out: Any = None,
) -> RetryDemoResult:
    stream = sys.stdout if out is None else out
    with DropReplyProxy(host, port, drop_op="COMMIT", drops_to_inject=1) as proxy:
        with VestaClient(
            proxy.host,
            proxy.port,
            tenant_id=tenant_id,
            token=token,
            max_retries=2,
        ) as client:
            try:
                doc = client.get(session_id)
                expected_version = int(doc["version"])
            except NotFoundError:
                created = client.create(session_id)
                expected_version = created.version

            op_id = generate_operation_id()
            result = client.commit(
                session_id,
                expected_version,
                [Patch("set", key, value)],
                operation_id=op_id,
            )

        if proxy.dropped_count != 1:
            raise AssertionError(f"expected 1 dropped reply, got {proxy.dropped_count}")
        if len(proxy.dropped_replies) != 1:
            raise AssertionError(
                f"expected 1 recorded dropped reply, got {len(proxy.dropped_replies)}"
            )
        frames = proxy.captured_target_frames
        if len(frames) != 2:
            raise AssertionError(f"expected 2 COMMIT frames, got {len(frames)}")
        identical = frames[0] == frames[1]
        if not identical:
            raise AssertionError("retried COMMIT frame bytes differed from original")

        dropped_version, dropped_wal_seq = proxy.dropped_replies[0]
        if result.version != dropped_version or result.wal_seq != dropped_wal_seq:
            raise AssertionError(
                f"retry mismatch: dropped=({dropped_version}, {dropped_wal_seq}) "
                f"retried=({result.version}, {result.wal_seq})"
            )

        print(
            f"retry verified: identical bytes, version={result.version} wal_seq={result.wal_seq}",
            file=stream,
        )
        return RetryDemoResult(
            dropped_count=proxy.dropped_count,
            dropped_version=dropped_version,
            dropped_wal_seq=dropped_wal_seq,
            retried_version=result.version,
            retried_wal_seq=result.wal_seq,
            identical_request_bytes=identical,
            operation_id=op_id,
        )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Drop a Vesta COMMIT reply via local TCP proxy and verify idempotent retry"
    )
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=7070)
    parser.add_argument("--tenant", default="demo")
    parser.add_argument("--token", default="demo-token")
    parser.add_argument("--session", default="retry-demo-session")
    args = parser.parse_args(argv)
    run_retry_demo(
        host=args.host,
        port=args.port,
        tenant_id=args.tenant,
        token=args.token,
        session_id=args.session,
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
