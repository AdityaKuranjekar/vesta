#!/usr/bin/env python3
# fixtures/gen.py: deterministic binary fixture generator for Vesta v1 formats
# SPEC: docs/spec.md#wal-format-v1
# SPEC: docs/spec.md#client-wire-protocol-v1
# SPEC: docs/spec.md#snapshot-and-recovery

from __future__ import annotations

import argparse
import hashlib
import json
import re
import struct
import sys
from pathlib import Path

CRC32C_POLY_REFLECTED = 0x82F63B78


def _make_crc32c_table() -> tuple[int, ...]:
    table = []
    for i in range(256):
        crc = i
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ CRC32C_POLY_REFLECTED
            else:
                crc >>= 1
        table.append(crc)
    return tuple(table)


_CRC32C_TABLE = _make_crc32c_table()


def crc32c(data: bytes) -> int:
    crc = 0xFFFFFFFF
    table = _CRC32C_TABLE
    for b in data:
        crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8)
    return crc ^ 0xFFFFFFFF


def _canonical_json(obj: object) -> bytes:
    return json.dumps(obj, separators=(",", ":"), ensure_ascii=False).encode("utf-8")


def build_wal_seg_header(store_uuid: bytes, first_seq: int, epoch: int) -> bytes:
    assert len(store_uuid) == 16
    head = struct.pack("<8sHH16sQQ", b"VESTAWAL", 1, 48, store_uuid, first_seq, epoch)
    assert len(head) == 44
    return head + struct.pack("<I", crc32c(head))


def build_wal_record(epoch: int, seq: int, op_id: bytes, payload: bytes) -> bytes:
    assert len(op_id) == 16
    total_size = 52 + len(payload)
    head = struct.pack("<4sHHIQQ16s", b"VREC", 1, 1, total_size, epoch, seq, op_id)
    assert len(head) == 44
    hdr_crc = struct.pack("<I", crc32c(head))
    body = head + hdr_crc + payload
    return body + struct.pack("<I", crc32c(body))


def build_wire_frame(kind: int, request_id: int, payload: bytes) -> bytes:
    header = struct.pack(">IBBQ", len(payload), 1, kind, request_id)
    assert len(header) == 14
    return header + payload


def build_snapshot_v1(body: bytes) -> bytes:
    prefix = struct.pack("<8sHQ", b"VESTASNP", 1, len(body)) + body
    return prefix + struct.pack("<I", crc32c(prefix))


def generate_all() -> dict[str, bytes]:
    assert crc32c(b"123456789") == 0xE3069283

    store_uuid = bytes(range(16))
    op_id_1 = bytes([0x11]) * 16
    op_id_2 = bytes([0x22]) * 16

    create_wire_json = _canonical_json(
        {
            "op": "CREATE",
            "session_id": "s1",
            "expected_version": "0",
            "operation_id": op_id_1.hex(),
        }
    )
    commit_wire_json = _canonical_json(
        {
            "op": "COMMIT",
            "session_id": "s1",
            "expected_version": "1",
            "operation_id": op_id_2.hex(),
            "patches": [{"kind": "set", "key": "k1", "value": "aGVsbG8="}],
        }
    )
    auth_wire_json = _canonical_json(
        {
            "op": "AUTH",
            "tenant_id": "t1",
            "token": "secret-token-t1",
        }
    )
    err_conflict_json = _canonical_json(
        {
            "status": "VERSION_CONFLICT",
            "current_version": "2",
            "message": "expected version 1, current version 2",
        }
    )

    rec1_payload = _canonical_json(
        {
            "k": "create",
            "tenant": "t1",
            "session": "s1",
            "pre_version": "0",
            "post_version": "1",
            "updated_at": "1700000000000",
            "changes": [],
            "req_sha256": hashlib.sha256(create_wire_json).hexdigest(),
        }
    )
    rec2_payload = _canonical_json(
        {
            "k": "commit",
            "tenant": "t1",
            "session": "s1",
            "pre_version": "1",
            "post_version": "2",
            "updated_at": "1700000001000",
            "changes": [{"kind": "set", "key": "k1", "inline": "aGVsbG8="}],
            "req_sha256": hashlib.sha256(commit_wire_json).hexdigest(),
        }
    )

    seg_header = build_wal_seg_header(store_uuid, first_seq=1, epoch=1)
    rec1 = build_wal_record(epoch=1, seq=1, op_id=op_id_1, payload=rec1_payload)
    rec2 = build_wal_record(epoch=1, seq=2, op_id=op_id_2, payload=rec2_payload)
    two_records = seg_header + rec1 + rec2

    auth_req = build_wire_frame(kind=1, request_id=1, payload=auth_wire_json)
    commit_req = build_wire_frame(kind=1, request_id=2, payload=commit_wire_json)
    err_version_conflict = build_wire_frame(
        kind=2, request_id=2, payload=err_conflict_json
    )

    snap_body = _canonical_json(
        {
            "store_uuid": store_uuid.hex(),
            "cut_seq": "0",
            "epoch": "1",
            "replay_settings": {"k": "8", "retry_horizon": "1024"},
            "sessions": [],
            "tombstones": [],
            "retries": [],
        }
    )
    empty_snap = build_snapshot_v1(snap_body)

    return {
        "wal/seg_header_v1.bin": seg_header,
        "wal/record_create.bin": rec1,
        "wal/two_records.bin": two_records,
        "frames/auth_req.bin": auth_req,
        "frames/commit_req.bin": commit_req,
        "frames/err_version_conflict.bin": err_version_conflict,
        "snapshot/empty_v1.bin": empty_snap,
    }


def _format_hex(data: bytes, width: int = 16) -> str:
    lines = []
    for off in range(0, len(data), width):
        chunk = data[off : off + width]
        hex_part = " ".join(f"{b:02x}" for b in chunk)
        lines.append(f"{off:04x}: {hex_part}")
    return "\n".join(lines)


def _check_readme_hex(root: Path, fixtures: dict[str, bytes]) -> bool:
    readme = root / "README.md"
    if not readme.exists():
        print("MISSING: README.md", file=sys.stderr)
        return False
    text = readme.read_text(encoding="utf-8")
    sections = re.split(r"^## \d+\. `([^`]+)`", text, flags=re.MULTILINE)[1:]
    found: dict[str, bytes] = {}
    for i in range(0, len(sections), 2):
        rel = sections[i]
        body = sections[i + 1]
        match = re.search(r"```text\n(.*?)\n```", body, flags=re.DOTALL)
        if not match:
            print(f"README MISSING HEX BLOCK: {rel}", file=sys.stderr)
            return False
        hex_tokens = []
        for line in match.group(1).splitlines():
            hex_tokens.append(line.split(":", 1)[1].strip())
        found[rel] = bytes.fromhex(" ".join(hex_tokens))
    ok = True
    for rel, expected in fixtures.items():
        if rel not in found:
            print(f"README MISSING ENTRY: {rel}", file=sys.stderr)
            ok = False
        elif found[rel] != expected:
            print(f"README HEX MISMATCH: {rel}", file=sys.stderr)
            ok = False
    return ok


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description="Generate or verify Vesta fixtures.")
    parser.add_argument(
        "--check",
        action="store_true",
        help="Verify committed fixtures match regenerated bytes.",
    )
    parser.add_argument(
        "--dump",
        action="store_true",
        help="Print hex dumps and lengths of all fixtures.",
    )
    args = parser.parse_args(argv)

    root = Path(__file__).resolve().parent
    fixtures = generate_all()

    if args.dump:
        for rel, data in fixtures.items():
            print(f"=== {rel} ({len(data)} bytes) ===")
            print(_format_hex(data))
        return 0

    if args.check:
        failed = False
        for rel, expected in fixtures.items():
            path = root / rel
            if not path.exists():
                print(f"MISSING: {rel}", file=sys.stderr)
                failed = True
                continue
            actual = path.read_bytes()
            if actual != expected:
                print(
                    f"MISMATCH: {rel} (actual {len(actual)} B != expected {len(expected)} B)",
                    file=sys.stderr,
                )
                failed = True
        if not _check_readme_hex(root, fixtures):
            failed = True
        if failed:
            return 1
        print(f"OK: {len(fixtures)} fixtures byte-equal (bin + README.md)")
        return 0

    for rel, data in fixtures.items():
        path = root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
    print(f"Wrote {len(fixtures)} fixtures")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
